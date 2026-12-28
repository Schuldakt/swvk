/// @file loader.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Loads the Vulkan library and its library, instance and device level functions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <format>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace vk {

namespace {

/// @brief A loaded Vulkan library and its entry point
struct VulkanLibrary {
    HMODULE                   library             = nullptr;
    PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
};

auto loadVulkanLibrary() -> VulkanLibrary {
  // Tried in this order
  static constexpr auto kLibraryNames = dakt::to_array<const char*>({
   "winevulkan.dll",
   "vulkan-1.dll",
  });

  for (const char* szName : kLibraryNames) {
    const HMODULE Library = util::loadLibrary(szName);

    if (Library == nullptr) {
      continue;
    }

    const VulkanLibrary Loaded = {
     .library = Library,
     .getInstanceProcAddr =
       util::procAddress<PFN_vkGetInstanceProcAddr>(Library, "vkGetInstanceProcAddr"),
    };

    if (Loaded.getInstanceProcAddr == nullptr) {
      util::freeLibrary(Library);
      continue;
    }

    Logger::info(dakt::format("Vulkan: Found vkGetInstanceProcAddr in {}", szName));
    return Loaded;
  }

  Logger::error("Vulkan: vkGetInstanceProcAddr not found");
  return {};
}

} // namespace

LibraryLoader::LibraryLoader() {
  const VulkanLibrary Loaded = loadVulkanLibrary();

  m_library                  = Loaded.library;
  m_get_instance_proc_addr   = Loaded.getInstanceProcAddr;
}

LibraryLoader::LibraryLoader(PFN_vkGetInstanceProcAddr loaderProc) noexcept
    : m_get_instance_proc_addr(loaderProc) {
}

LibraryLoader::~LibraryLoader() {
  if (m_library != nullptr) {
    util::freeLibrary(m_library);
  }
}

auto LibraryLoader::sym(VkInstance instance, const char* name) const -> PFN_vkVoidFunction {
  // Without a library every lookup fails, so that callers see missing functions instead of a crash
  return m_get_instance_proc_addr != nullptr ? m_get_instance_proc_addr(instance, name) : nullptr;
}

auto LibraryLoader::sym(const char* name) const -> PFN_vkVoidFunction {
  return sym(VK_NULL_HANDLE, name);
}

InstanceLoader::InstanceLoader(const Rc<LibraryLoader>& library,
                               bool                     owned,
                               VkInstance               instance) noexcept
    : m_library(library)
    , m_instance(instance)
    , m_owned(owned) {
}

auto InstanceLoader::sym(const char* name) const -> PFN_vkVoidFunction {
  return m_library->sym(m_instance, name);
}

DeviceLoader::DeviceLoader(const Rc<InstanceLoader>& library, bool owned, VkDevice device)
    : m_library(library)
    , m_get_device_proc_addr(
        util::functionCast<PFN_vkGetDeviceProcAddr>(m_library->sym("vkGetDeviceProcAddr")))
    , m_device(device)
    , m_owned(owned) {
}

auto DeviceLoader::sym(const char* name) const -> PFN_vkVoidFunction {
  return m_get_device_proc_addr != nullptr ? m_get_device_proc_addr(m_device, name) : nullptr;
}

InstanceFn::InstanceFn(const Rc<LibraryLoader>& library, bool owned, VkInstance instance)
    : InstanceLoader(library, owned, instance) {
}

InstanceFn::~InstanceFn() {
  if (owned() && vkDestroyInstance != nullptr) {
    vkDestroyInstance(instance(), nullptr);
  }
}

DeviceFn::DeviceFn(const Rc<InstanceLoader>& library, bool owned, VkDevice device)
    : DeviceLoader(library, owned, device) {
}

DeviceFn::~DeviceFn() {
  if (owned() && vkDestroyDevice != nullptr) {
    vkDestroyDevice(device(), nullptr);
  }
}

} // namespace vk

DAKTLIB_END_NAMESPACE_SWVK
