/// @file instance.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The Vulkan instance and its adapters
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <format>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <config/config.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device_filter.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <swtor-vk/ngx_library.hxx>
#include <swtor-vk/options.hxx>
#include <util/env.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>
#include <wsi/platform.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr dakt::string_view kValidationLayer = "VK_LAYER_KHRONOS_validation";

/// Drivers recognize the engine by this name and version and apply their DXVK tuning
constexpr dakt::string_view kEngineName      = "DXVK";
constexpr uint32t           kEngineVersion   = VK_MAKE_API_VERSION(0, 3, 2, 1);

/// Validation messages that are known to be wrong or irrelevant
constexpr auto kIgnoredMessageIds            = dakt::to_array<uint32t>({
 0x23259A0DU,
 0x4B9D1597U,
 0x534C50ADU,
 0x9750B479U,
 0x46877E3EU,
 0x9367B2C1U,
});

/// @brief Writes validation messages to the log
VKAPI_ATTR auto VKAPI_CALL debugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
                                         VkDebugUtilsMessageTypeFlagsEXT /*messageTypes*/,
                                         const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
                                         void* /*userData*/) -> VkBool32 {
  LogLevel level = LogLevel::kInfo;

  switch (messageSeverity) {
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT: level = LogLevel::kDebug; break;
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT: level = LogLevel::kWarn; break;
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT  : level = LogLevel::kError; break;
    default                                             : break;
  }

  const auto MessageId = static_cast<uint32t>(callbackData->messageIdNumber);

  if (dakt::ranges::contains(kIgnoredMessageIds, MessageId)) {
    return VK_FALSE;
  }

  dakt::string text;

  if (callbackData->pMessageIdName != nullptr) {
    dakt::format_to(
      dakt::back_inserter(text), "{} (0x{:x})\n", callbackData->pMessageIdName, MessageId);
  }

  text += callbackData->pMessage;

  Logger::log(level, text);
  return VK_FALSE;
}

} // namespace

SwvkInstance::SwvkInstance(SwvkInstanceFlags flags, PFN_vkGetInstanceProcAddr loaderProc) {
  Logger::info(str::format("Game: ", env::getExeName()));
  Logger::info(str::format("SWVK: ", SWVK_VERSION));

  m_config = Config::getUserConfig();
  m_config.logOptions();

  m_options = SwvkOptions(m_config);
  initNgxLibrary();

  if (!initVulkanLoader(loaderProc)) {
    throw SwvkError("Failed to load vulkan-1 library.");
  }

  if (!initVulkanInstance(flags)) {
    throw SwvkError("Failed to initialize SWVK.");
  }

  if (!initAdapters()) {
    throw SwvkError("Failed to initialize SWVK.");
  }
}

SwvkInstance::~SwvkInstance() {
  if (m_messenger != VK_NULL_HANDLE) {
    m_vki->vkDestroyDebugUtilsMessengerEXT(m_vki->instance(), m_messenger, nullptr);
  }
}

void SwvkInstance::keepDriverThreads() const noexcept {
  static dakt::atomic<bool> kept = {false};

  if (!kept.exchange(true)) {
    // Nothing ever releases this reference
    m_vki->incRef();
  }
}

auto SwvkInstance::enumAdapters(uint32t index) const -> Rc<SwvkAdapter> {
  return index < m_adapters.size() ? m_adapters[index] : nullptr;
}

auto SwvkInstance::initVulkanLoader(PFN_vkGetInstanceProcAddr loaderProc) -> bool {
  m_vkl = loaderProc != nullptr ? makeRc<vk::LibraryFn>(loaderProc) : makeRc<vk::LibraryFn>();
  return m_vkl->getLoaderProc() != nullptr;
}

void SwvkInstance::initNgxLibrary() {
  if (m_options.enableNgx == Tristate::kFalse || !hasNgxApi()) {
    return;
  }

  const auto Directories = getNgxDirectories(m_options.ngxPath);
  m_ngx_library          = findNgxLibrary(Directories);

  if (m_ngx_library) {
    Logger::info(str::format("DLAA: Found ",
                             kNgxLibraryName,
                             " ",
                             m_ngx_library->version.toString(),
                             " in ",
                             str::fromWs(m_ngx_library->directory.native())));
    return;
  }

  // Most players do not have it, so this is no reason for a warning
  dakt::string places;

  for (const dakt::filesystem::path& directory : Directories) {
    places += (places.empty() ? "" : " or ") + str::fromWs(directory.native());
  }

  Logger::info(str::format("DLAA: No ", kNgxLibraryName, " in ", places));
}

void SwvkInstance::initSupportedExtensions() {
  uint32t extensionCount = 0U;
  m_vkl->vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, nullptr);

  dakt::vector<VkExtensionProperties> supported(extensionCount);
  m_vkl->vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, supported.data());
  supported.resize(dakt::min<usize>(supported.size(), extensionCount));

  // The spec version marks an extension as supported
  for (VkExtensionProperties* pExtension : getExtensionList()) {
    const auto Entry =
      dakt::ranges::find(supported, vk::extensionName(*pExtension), &vk::extensionName);

    if (Entry != supported.end()) {
      pExtension->specVersion = Entry->specVersion;
    }
  }

  // Prefer the KHR version of the surface maintenance extension
  if (m_extension_info.khrSurfaceMaintenance1.specVersion != 0U) {
    m_extension_info.extSurfaceMaintenance1.specVersion = 0U;
  }

  if (!m_ngx_library) {
    m_extension_info.khrGetPhysicalDeviceProperties2.specVersion = 0U;
  }
}

void SwvkInstance::initDebugFlags() {
  const dakt::string DebugEnv = env::getEnvVar("SWVK_DEBUG");

  // Capture tools announce themselves through the environment
  const bool bCapture         = DebugEnv.empty()
                                && (env::getEnvVar("ENABLE_VULKAN_RENDERDOC_CAPTURE")
                                    == "1"
                                    || !env::getEnvVar("MESA_VK_TRACE").empty());

  if (DebugEnv == "validation") {
    m_debug_flags.set(SwvkDebugFlag::kValidation);
  } else if (DebugEnv == "markers") {
    m_debug_flags.set(SwvkDebugFlag::kCapture, SwvkDebugFlag::kMarkers);
  } else if (DebugEnv == "capture" || m_options.enableDebugUtils || bCapture) {
    m_debug_flags.set(SwvkDebugFlag::kCapture);
  } else if (DebugEnv == "hang") {
    m_debug_flags.set(SwvkDebugFlag::kCapture, SwvkDebugFlag::kHang);
  }

  if (m_debug_flags.isClear()) {
    // Disable debug utils
    m_extension_info.extDebugUtils.specVersion = 0U;
  } else {
    Logger::warn("Debug Utils are enabled. May affect performance.");
  }
}

auto SwvkInstance::getLayerList() const -> dakt::vector<const char*> {
  dakt::vector<const char*> layerNames;

  if (!m_debug_flags.test(SwvkDebugFlag::kValidation)) {
    return layerNames;
  }

  uint32t layerCount = 0U;
  m_vkl->vkEnumerateInstanceLayerProperties(&layerCount, nullptr);

  dakt::vector<VkLayerProperties> layers(layerCount);
  m_vkl->vkEnumerateInstanceLayerProperties(&layerCount, layers.data());
  layers.resize(dakt::min<usize>(layers.size(), layerCount));

  const bool bSupported =
    dakt::ranges::any_of(layers, [](const VkLayerProperties& layer) noexcept -> bool {
      return vk::fixedString(layer.layerName) == kValidationLayer;
    });

  if (bSupported) {
    layerNames.push_back(kValidationLayer.data());

    Logger::info("Enabled instance layers:");
    Logger::info(str::format("  ", kValidationLayer));
  } else {
    Logger::warn(
      str::format("Validation layers not found, set VK_INSTANCE_LAYERS=", kValidationLayer));
  }

  return layerNames;
}

auto SwvkInstance::initVulkanInstance(SwvkInstanceFlags flags) -> bool {
  initSupportedExtensions();
  initDebugFlags();

  const dakt::vector<const char*> LayerNames = getLayerList();

  // The known extensions that are supported, and whatever the window system needs
  dakt::set<VkExtensionProperties, vk::SortExtension> extensionsEnabled;

  for (const VkExtensionProperties* pExtension : getExtensionList()) {
    if (pExtension->specVersion != 0U) {
      extensionsEnabled.insert(*pExtension);
    }
  }

  for (const char* szName : wsi::getInstanceExtensions()) {
    extensionsEnabled.insert(vk::makeExtension(szName));
  }

  dakt::vector<const char*> extensionNames;

  Logger::info("Enabled instance extensions:");

  for (const VkExtensionProperties& extension : extensionsEnabled) {
    Logger::info(str::format("  ", vk::extensionName(extension)));
    extensionNames.push_back(dakt::data(extension.extensionName));
  }

  const dakt::string AppName = env::getExeName();

  auto appInfo             = vk::makeStruct<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
  appInfo.pApplicationName = AppName.c_str();
  appInfo.applicationVersion = flags.raw();
  appInfo.pEngineName        = kEngineName.data();
  appInfo.engineVersion      = kEngineVersion;
  appInfo.apiVersion         = kVulkanApiVersion;

  auto info = vk::makeStruct<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
  info.pApplicationInfo        = &appInfo;
  info.enabledLayerCount       = static_cast<uint32t>(LayerNames.size());
  info.ppEnabledLayerNames     = LayerNames.data();
  info.enabledExtensionCount   = static_cast<uint32t>(extensionNames.size());
  info.ppEnabledExtensionNames = extensionNames.data();

  VkInstance Instance          = VK_NULL_HANDLE;

  if (m_vkl->vkCreateInstance(&info, nullptr, &Instance) != VK_SUCCESS) {
    Logger::error("SwvkInstance::createInstance: Failed to create Vulkan instance");
    return false;
  }

  m_vki = makeRc<vk::InstanceFn>(m_vkl, true, Instance);

  initDebugMessenger();
  return true;
}

void SwvkInstance::initDebugMessenger() {
  if (!m_debug_flags.test(SwvkDebugFlag::kValidation)) {
    return;
  }

  auto messengerInfo = vk::makeStruct<VkDebugUtilsMessengerCreateInfoEXT>(
    VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
  messengerInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT
                                  | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT
                                  | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
  messengerInfo.messageType =
    VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
  messengerInfo.pfnUserCallback = &debugCallback;

  if (m_vki->vkCreateDebugUtilsMessengerEXT(
        m_vki->instance(), &messengerInfo, nullptr, &m_messenger)
      != VK_SUCCESS) {
    Logger::error(
      "SwvkInstance::createInstance: Failed to create debug messenger, proceeding without.");
  }
}

auto SwvkInstance::initAdapters() -> bool {
  uint32t numAdapters = 0U;

  if (m_vki->vkEnumeratePhysicalDevices(m_vki->instance(), &numAdapters, nullptr) != VK_SUCCESS) {
    throw SwvkError("SwvkInstance::enumAdapters: Failed to enumerate adapters");
  }

  dakt::vector<VkPhysicalDevice> adapters(numAdapters);

  if (m_vki->vkEnumeratePhysicalDevices(m_vki->instance(), &numAdapters, adapters.data())
      != VK_SUCCESS) {
    throw SwvkError("SwvkInstance::enumAdapters: Failed to enumerate adapters");
  }

  adapters.resize(dakt::min<usize>(adapters.size(), numAdapters));

  // Software devices are only used if there is nothing else
  dakt::vector<VkPhysicalDeviceProperties> deviceProperties(adapters.size());
  SwvkDeviceFilterFlags                    filterFlags;

  for (usize i = 0U; i < adapters.size(); i++) {
    m_vki->vkGetPhysicalDeviceProperties(adapters[i], &deviceProperties[i]);

    if (deviceProperties[i].deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) {
      filterFlags.set(SwvkDeviceFilterFlag::kSkipCpuDevices);
    }
  }

  const SwvkDeviceFilter Filter(filterFlags, m_options);

  usize                  numDgpu = 0U;
  usize                  numIgpu = 0U;

  for (usize i = 0U; i < adapters.size(); i++) {
    Rc<SwvkAdapter> adapter = makeRc<SwvkAdapter>(*this, adapters[i]);

    if (!Filter.testAdapter(*adapter)) {
      continue;
    }

    if (deviceProperties[i].deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
      numDgpu += 1U;
    } else if (deviceProperties[i].deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
      numIgpu += 1U;
    }

    m_adapters.push_back(dakt::move(adapter));
  }

  // Discrete first, then integrated, then virtual, then everything else
  dakt::ranges::stable_sort(m_adapters, {}, [](const Rc<SwvkAdapter>& adapter) -> usize {
    static constexpr auto kDeviceTypes = dakt::to_array<VkPhysicalDeviceType>({
     VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
     VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU,
     VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU,
    });

    return static_cast<usize>(dakt::ranges::distance(
      kDeviceTypes.begin(), dakt::ranges::find(kDeviceTypes, adapter->info().deviceType)));
  });

  if (m_options.hideIntegratedGraphics && numDgpu > 0U && numIgpu > 0U) {
    m_adapters.resize(numDgpu);
  }

  if (m_adapters.empty()) {
    Logger::warn(str::format("SWVK: No adapters found. Please check your device filter settings\n"
                             "and Vulkan drivers. A Vulkan ",
                             kVulkanApiVersionMajor,
                             ".",
                             kVulkanApiVersionMinor,
                             " capable setup is required."));
    return false;
  }

  return true;
}

auto SwvkInstance::getExtensionList() noexcept
  -> dakt::array<VkExtensionProperties*, kInstanceExtensionCount> {
  return {
   &m_extension_info.extDebugUtils,
   &m_extension_info.extSurfaceMaintenance1,
   &m_extension_info.extSwapchainColorSpace,
   &m_extension_info.khrGetPhysicalDeviceProperties2,
   &m_extension_info.khrGetSurfaceCapabilities2,
   &m_extension_info.khrSurface,
   &m_extension_info.khrSurfaceMaintenance1,
  };
}

DAKTLIB_END_NAMESPACE_SWVK
