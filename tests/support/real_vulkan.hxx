/// @file real_vulkan.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Devices on the Vulkan driver of the machine, checked by the validation layer
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_REAL_VULKAN_HXX
#define SWVK_TESTS_SUPPORT_REAL_VULKAN_HXX

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <format>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <util/error.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test::real {

/// Exit code of a test that cannot run on this machine. CTest reports it as skipped.
inline constexpr int               kSkipCode        = 77;

inline constexpr dakt::string_view kValidationLayer = "VK_LAYER_KHRONOS_validation";

/// @brief Thrown when the machine has no Vulkan driver that the backend can use
class SkipError : public dakt::exception {

  public:
    explicit SkipError(dakt::string reason) noexcept
        : m_reason(dakt::move(reason)) {}

    [[nodiscard]] auto what() const noexcept -> const char* override { return m_reason.c_str(); }

  private:
    dakt::string m_reason;
};

/// @brief How descriptors are bound
enum class Model : uint8t {
  kDefault = 0U, ///< Whatever the backend picks for the driver
  kLegacy  = 1U,
  kBuffer  = 2U,
  kHeap    = 3U,
};

[[nodiscard]] constexpr auto modelName(Model model) noexcept -> dakt::string_view {
  switch (model) {
    case Model::kLegacy: return "legacy";
    case Model::kBuffer: return "descriptor buffer";
    case Model::kHeap  : return "descriptor heap";
    default            : return "default";
  }
}

/// @returns The descriptor model that a device uses
[[nodiscard]] inline auto modelOf(const SwvkDevice& device) noexcept -> Model {
  if (device.canUseDescriptorHeap()) {
    return Model::kHeap;
  }

  return device.canUseDescriptorBuffer() ? Model::kBuffer : Model::kLegacy;
}

/// @brief Collects warnings and errors of the validation layer. Any thread may add to it.
class MessageLog {

  public:
    void add(dakt::string message) {
      const dakt::scoped_lock Lock(m_mutex);
      m_messages.push_back(dakt::move(message));
    }

    /// @returns The messages since the last call
    [[nodiscard]] auto take() -> dakt::vector<dakt::string> {
      const dakt::scoped_lock Lock(m_mutex);
      return dakt::exchange(m_messages, {});
    }

  private:
    Mutex                      m_mutex;
    dakt::vector<dakt::string> m_messages;
};

/// @brief What a test program did, for the summary it prints
struct Totals {
    usize devices  = 0U;
    usize messages = 0U;
};

[[nodiscard]] inline auto totals() noexcept -> Totals& {
  static Totals instance;
  return instance;
}

namespace detail {

VKAPI_ATTR inline auto VKAPI_CALL recordMessage(VkDebugUtilsMessageSeverityFlagBitsEXT /*severity*/,
                                                VkDebugUtilsMessageTypeFlagsEXT /*types*/,
                                                const VkDebugUtilsMessengerCallbackDataEXT* data,
                                                void* userData) -> VkBool32 {
  // Vulkan calls this, so nothing may be thrown
  try {
    static_cast<MessageLog*>(userData)->add(
      dakt::format("{} (0x{:x}): {}",
                   data->pMessageIdName != nullptr ? data->pMessageIdName : "no ID",
                   static_cast<uint32t>(data->messageIdNumber),
                   data->pMessage));
  } catch (...) {
    dakt::terminate();
  }

  return VK_FALSE;
}

/// @brief Looks for a Vulkan driver without using the backend
///
/// Whatever fails after this has succeeded is a defect of the backend and no reason to skip.
/// @throws SkipError if there is no driver with the required Vulkan version
inline void requireDriver(const Rc<vk::LibraryFn>& library) {
  if (library->getLoaderProc() == nullptr) {
    throw SkipError("the Vulkan runtime (vulkan-1.dll) is not installed");
  }

  auto appInfo       = vk::makeStruct<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
  appInfo.apiVersion = kVulkanApiVersion;

  auto info          = vk::makeStruct<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
  info.pApplicationInfo = &appInfo;

  VkInstance Instance   = VK_NULL_HANDLE;

  if (library->vkCreateInstance(&info, nullptr, &Instance) != VK_SUCCESS) {
    throw SkipError("no Vulkan driver is installed");
  }

  const vk::InstanceFn Vki(library, true, Instance);

  uint32t              count = 0U;
  Vki.vkEnumeratePhysicalDevices(Instance, &count, nullptr);

  dakt::vector<VkPhysicalDevice> devices(count);

  if (count
      == 0U
      || Vki.vkEnumeratePhysicalDevices(Instance, &count, devices.data())
      != VK_SUCCESS) {
    throw SkipError("there is no Vulkan device");
  }

  if (dakt::ranges::none_of(devices, [&Vki](VkPhysicalDevice device) -> bool {
        VkPhysicalDeviceProperties properties = {};
        Vki.vkGetPhysicalDeviceProperties(device, &properties);
        return properties.apiVersion >= kVulkanApiVersion;
      })) {
    throw SkipError("no Vulkan device supports the required Vulkan version");
  }
}

/// @returns Whether the validation layer is installed
[[nodiscard]] inline auto hasValidationLayer(const vk::LibraryFn& library) -> bool {
  uint32t count = 0U;
  library.vkEnumerateInstanceLayerProperties(&count, nullptr);

  dakt::vector<VkLayerProperties> layers(count);
  library.vkEnumerateInstanceLayerProperties(&count, layers.data());

  return dakt::ranges::any_of(layers, [](const VkLayerProperties& layer) -> bool {
    return vk::fixedString(layer.layerName) == kValidationLayer;
  });
}

} // namespace detail

/// The value of @c SWVK_DEBUG for which the backend loads the validation layer
inline constexpr dakt::string_view kValidation = "validation";

/// @brief What to create a device with
struct DeviceOptions {
    Model model             = Model::kDefault;
    /// Options for @c SWVK_CONFIG, apart from those that select the model
    const char* config      = "";
    /// Value of @c SWVK_DEBUG. The backend only names objects with "capture", "markers" or
    /// "hang", and then does not load the validation layer itself.
    dakt::string_view debug = kValidation;
    /// Whether to load the validation layer if there is one. Only for work that is checked on
    /// another device as well, and that the layer cannot judge. Say why where it is turned off.
    bool validate           = true;
};

/// @brief An instance, its first adapter and a device on the driver of the machine
///
/// Every warning and error of the validation layer fails the test, from the creation of the
/// device until after its destruction, where the layer reports objects that are left. Call
/// @ref finish at the end.
class RealDevice {

  public:
    /// @throws SkipError if the machine has no driver that the backend can use
    explicit RealDevice(Checker& checker, const DeviceOptions& options = {})
        : m_checker(&checker) {
      // Overlays and capture tools install layers that are loaded into every program. Without
      // them, results do not depend on what else is installed.
      ::SetEnvironmentVariableA("VK_LOADER_LAYERS_DISABLE", "~implicit~");

      const Rc<vk::LibraryFn> Library = makeRc<vk::LibraryFn>();
      detail::requireDriver(Library);
      takeKeptInstance();
      m_validated = options.validate && detail::hasValidationLayer(*Library);

      setEnvironment(options);

      m_instance = makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9);

      // Without the layer, the backend does not load the extension for it either
      if (options.validate) {
        createMessenger();
      }

      m_adapter = m_instance->enumAdapters(0U);

      if (const auto Problem = m_adapter->checkCompatibility()) {
        destroyMessenger();
        throw SkipError(dakt::format("{}: {}", m_adapter->info().deviceName, *Problem));
      }

      try {
        m_device = m_adapter->createDevice();
      } catch (...) {
        checkMessages("creating the device");
        destroyMessenger();
        throw;
      }

      totals().devices += 1U;
      Checker::phase(
        dakt::format("device {} created: {}", totals().devices, modelName(modelOf(*m_device))));
    }

    ~RealDevice() {
      // Only does something if a test was left by an exception
      m_device = nullptr;
      destroyMessenger();
    }

    RealDevice(const RealDevice&)                                  = delete;
    RealDevice(RealDevice&&)                                       = delete;
    auto               operator=(const RealDevice&) -> RealDevice& = delete;
    auto               operator=(RealDevice&&) -> RealDevice&      = delete;

    [[nodiscard]] auto instance() const noexcept -> const Rc<SwvkInstance>& { return m_instance; }

    [[nodiscard]] auto adapter() const noexcept -> const Rc<SwvkAdapter>& { return m_adapter; }

    [[nodiscard]] auto device() const noexcept -> const Rc<SwvkDevice>& { return m_device; }

    /// @returns Whether the validation layer is active
    [[nodiscard]] auto isValidated() const noexcept -> bool { return m_validated; }

    /// @returns The messages since the last call, which then do not fail the test
    [[nodiscard]] auto takeMessages() -> dakt::vector<dakt::string> { return m_log.take(); }

    /// @brief Fails the test for every message since the last call
    /// @param when What the test was doing, for the output
    void checkMessages(dakt::string_view when) {
      const dakt::vector<dakt::string> Messages  = m_log.take();
      totals().messages                         += Messages.size();

      // Written here, since the checker stops after a few failures
      for (const dakt::string& message : Messages) {
        dakt::cerr << "validation message while " << when << ": " << message << '\n';
      }

      m_checker->check(Messages.empty(), "no validation messages");
    }

    /// @brief Destroys the device
    ///
    /// Everything that was created with it has to be gone already.
    void destroyDevice() {
      m_device = nullptr;

      // The device has a reference to the instance
      m_instance->incRef();
      m_checker->check(m_instance->decRef() == 1U, "nothing keeps the device alive");
    }

    /// @brief Destroys the device and checks that nothing was leaked or misused
    void finish() {
      // The test may have destroyed it already
      const VkResult Status = m_device != nullptr ? m_device->getDeviceStatus() : VK_SUCCESS;

      if (Status != VK_SUCCESS) {
        // Nothing reaches the driver after an error, so contents are wrong from then on. It also
        // happens without a defect if other programs keep the GPU busy for longer than the timeout
        // of the submission queue.
        dakt::cerr
          << "The device was lost or did not answer in time ("
          << static_cast<int>(Status)
          << "). Checks that fail after that say nothing.\n";
      }

      checkMessages("using the device");
      destroyDevice();
      checkMessages("destroying the device");
      destroyMessenger();
      Checker::phase("device destroyed");
    }

  private:
    Checker*                 m_checker = nullptr;
    MessageLog               m_log;
    bool                     m_validated = false;

    Rc<SwvkInstance>         m_instance;
    Rc<SwvkAdapter>          m_adapter;
    Rc<SwvkDevice>           m_device;

    VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;

    /// @brief Creates a device on an instance that nothing else uses, once per process
    ///
    /// With Nvidia's driver, the first instance with a device is never destroyed, see
    /// @ref SwvkInstance::keepDriverThreads. This way it is none that a test uses: those are all
    /// destroyed, as with any other driver.
    void takeKeptInstance() const {
      static bool taken = false;

      if (dakt::exchange(taken, true)) {
        return;
      }

      setEnvironment({.validate = false});

      const auto            Instance = makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9);
      const Rc<SwvkAdapter> Adapter  = Instance->enumAdapters(0U);

      if (!Adapter->checkCompatibility()) {
        static_cast<void>(Adapter->createDevice());
      }
    }

    /// @brief Sets the environment variables that the instance and the Vulkan loader read
    void setEnvironment(const DeviceOptions& options) const {
      dakt::string config(options.config);

      if (options.model != Model::kDefault) {
        config += dakt::format(";swvk.enableDescriptorHeap = {};swvk.enableDescriptorBuffer = {}",
                               options.model == Model::kHeap ? "True" : "False",
                               options.model == Model::kBuffer ? "True" : "False");
      }

      ::SetEnvironmentVariableA("SWVK_CONFIG", config.c_str());

      // Keeps devices away from the shader cache of the user. A test of the cache sets the
      // variable, and SWVK_SHADER_CACHE_PATH, before it creates a device.
      if (::GetEnvironmentVariableA("SWVK_SHADER_CACHE", nullptr, 0U) == 0U) {
        ::SetEnvironmentVariableA("SWVK_SHADER_CACHE", "0");
      }

      // Without the layer from the backend, the Vulkan loader is told to add it
      const bool         bLoaderAddsLayer = options.debug != kValidation && m_validated;
      const dakt::string Debug(options.validate ? options.debug : dakt::string_view());

      ::SetEnvironmentVariableA("SWVK_DEBUG", Debug.c_str());
      ::SetEnvironmentVariableA("VK_INSTANCE_LAYERS",
                                bLoaderAddsLayer ? kValidationLayer.data() : nullptr);
    }

    void createMessenger() {
      auto info = vk::makeStruct<VkDebugUtilsMessengerCreateInfoEXT>(
        VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
      info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT
                             | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
      info.messageType     = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT
                             | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
                             | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
      info.pfnUserCallback = &detail::recordMessage;
      info.pUserData       = &m_log;

      const auto&    vki   = m_instance->vki();
      const VkResult Status =
        vki->vkCreateDebugUtilsMessengerEXT(vki->instance(), &info, nullptr, &m_messenger);
      m_checker->check(Status == VK_SUCCESS, "the messenger of the test is created");
    }

    void destroyMessenger() noexcept {
      if (m_messenger != VK_NULL_HANDLE) {
        const auto& vki = m_instance->vki();
        vki->vkDestroyDebugUtilsMessengerEXT(vki->instance(), m_messenger, nullptr);
        m_messenger = VK_NULL_HANDLE;
      }
    }
};

/// @brief Runs a check once for every descriptor model that the driver supports
/// @param checker Counts the checks
/// @param fn Called with a @ref RealDevice, whose messages and leaks are checked afterwards
/// @param options Further options. The model is ignored.
template <typename Fn>
void forEachModel(Checker& checker, const Fn& fn, DeviceOptions options = {}) {
  for (const Model Requested : {Model::kLegacy, Model::kBuffer, Model::kHeap}) {
    options.model = Requested;
    RealDevice real(checker, options);

    if (modelOf(*real.device()) == Requested) {
      fn(real);
    } else {
      dakt::cout << "  not supported by the driver: " << modelName(Requested) << '\n';
    }

    real.finish();
  }
}

/// @brief Records commands, runs them on the graphics queue and waits for them
/// @param device The device
/// @param record Called with the Vulkan functions and the command buffer
/// @throws SwvkError if the commands cannot be run
template <typename Fn> void execute(const SwvkDevice& device, const Fn& record) {
  const auto& vkd     = device.vkd();
  const auto  Require = [](VkResult status) -> void {
    if (status != VK_SUCCESS) {
      throw SwvkError(dakt::format("Failed to run commands: {}", static_cast<int>(status)));
    }
  };

  auto poolInfo =
    vk::makeStruct<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
  poolInfo.queueFamilyIndex = device.queues().graphics.queueFamily;

  VkCommandPool Pool        = VK_NULL_HANDLE;
  Require(vkd->vkCreateCommandPool(vkd->device(), &poolInfo, nullptr, &Pool));

  auto allocateInfo =
    vk::makeStruct<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
  allocateInfo.commandPool        = Pool;
  allocateInfo.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  allocateInfo.commandBufferCount = 1U;

  VkCommandBuffer Commands        = VK_NULL_HANDLE;
  Require(vkd->vkAllocateCommandBuffers(vkd->device(), &allocateInfo, &Commands));

  auto beginInfo =
    vk::makeStruct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
  beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  Require(vkd->vkBeginCommandBuffer(Commands, &beginInfo));

  record(*vkd, Commands);

  Require(vkd->vkEndCommandBuffer(Commands));

  auto submitInfo               = vk::makeStruct<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
  submitInfo.commandBufferCount = 1U;
  submitInfo.pCommandBuffers    = &Commands;

  const VkQueue Queue           = device.queues().graphics.queueHandle;
  Require(vkd->vkQueueSubmit(Queue, 1U, &submitInfo, VK_NULL_HANDLE));
  Require(vkd->vkQueueWaitIdle(Queue));

  vkd->vkDestroyCommandPool(vkd->device(), Pool, nullptr);
}

/// @brief Makes earlier writes visible to everything that follows, on the device and the host
inline void fullBarrier(const vk::DeviceFn& vkd, VkCommandBuffer commands) {
  auto barrier          = vk::makeStruct<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
  barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
  barrier.dstAccessMask =
    VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;

  vkd.vkCmdPipelineBarrier(commands,
                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                           0U,
                           1U,
                           &barrier,
                           0U,
                           nullptr,
                           0U,
                           nullptr);
}

/// @brief Runs a test program
/// @param run Called with the checker that counts the checks
/// @returns The exit code for @c main
template <typename Fn> [[nodiscard]] auto runTest(const Fn& run) -> int {
  Checker checker;

  try {
    // Asked once here, so that a run without the layer says so in one place
    const Rc<vk::LibraryFn> Library = makeRc<vk::LibraryFn>();
    const bool              bValidated =
      Library->getLoaderProc() != nullptr && detail::hasValidationLayer(*Library);

    run(checker);

    dakt::cout
      << totals().devices
      << " devices, "
      << totals().messages
      << " validation messages"
      << (bValidated ? "\n" : " (the validation layer is NOT installed, nothing was validated)\n");
    return checker.exitCode();
  } catch (const SkipError& reason) {
    dakt::cout << "SKIPPED: " << reason.what() << '\n';
    return kSkipCode;
  } catch (const dakt::exception& error) {
    dakt::cerr << "Unexpected exception: " << error.what() << '\n';
    return EXIT_FAILURE;
  }
}

} // namespace test::real

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_REAL_VULKAN_HXX
