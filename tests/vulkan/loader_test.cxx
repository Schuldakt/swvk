/// @file loader_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the Vulkan function tables against a fake vkGetInstanceProcAddr
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string_view>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

/// @brief What the fake driver was asked to do
struct Calls {
    int        createInstance  = 0;
    int        destroyInstance = 0;
    int        destroyDevice   = 0;
    VkInstance lastInstance    = VK_NULL_HANDLE;
    VkDevice   lastDevice      = VK_NULL_HANDLE;
};

auto calls() noexcept -> Calls& {
  static Calls recorded;
  return recorded;
}

VKAPI_ATTR auto VKAPI_CALL fakeCreateInstance(const VkInstanceCreateInfo* /*info*/,
                                              const VkAllocationCallbacks* /*allocator*/,
                                              VkInstance* /*instance*/) -> VkResult {
  calls().createInstance += 1;
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL fakeDestroyInstance(VkInstance instance,
                                               const VkAllocationCallbacks* /*allocator*/) {
  calls().destroyInstance += 1;
  calls().lastInstance     = instance;
}

VKAPI_ATTR void VKAPI_CALL fakeDestroyDevice(VkDevice device,
                                             const VkAllocationCallbacks* /*allocator*/) {
  calls().destroyDevice += 1;
  calls().lastDevice     = device;
}

VKAPI_ATTR auto VKAPI_CALL fakeGetDeviceProcAddr(VkDevice /*device*/, const char* name)
  -> PFN_vkVoidFunction {
  return dakt::string_view(name) == "vkDestroyDevice"
           ? util::functionCast<PFN_vkVoidFunction>(&fakeDestroyDevice)
           : nullptr;
}

VKAPI_ATTR auto VKAPI_CALL fakeGetInstanceProcAddr(VkInstance /*instance*/, const char* name)
  -> PFN_vkVoidFunction {
  const dakt::string_view Name = name;

  if (Name == "vkCreateInstance") {
    return util::functionCast<PFN_vkVoidFunction>(&fakeCreateInstance);
  }

  if (Name == "vkDestroyInstance") {
    return util::functionCast<PFN_vkVoidFunction>(&fakeDestroyInstance);
  }

  if (Name == "vkGetDeviceProcAddr") {
    return util::functionCast<PFN_vkVoidFunction>(&fakeGetDeviceProcAddr);
  }

  return nullptr;
}

/// @brief Storage whose addresses stand in for the opaque Vulkan handles
struct Handles {
    int instance = 0;
    int device   = 0;
};

auto run() -> int {
  test::Checker checker;
  Handles       handles;

  // Vulkan handles are opaque pointers; the fake driver only compares them
  auto* const pInstance           = static_cast<VkInstance>(static_cast<void*>(&handles.instance));
  auto* const pDevice             = static_cast<VkDevice>(static_cast<void*>(&handles.device));

  const Rc<vk::LibraryFn> Library = makeRc<vk::LibraryFn>(&fakeGetInstanceProcAddr);

  checker.check(Library->getLoaderProc() == &fakeGetInstanceProcAddr, "loader entry point");
  checker.check(Library->vkCreateInstance != nullptr, "provided function is loaded");
  checker.check(Library->vkEnumerateInstanceLayerProperties == nullptr, "missing function is null");
  checker.check(Library->vkCreateInstance(nullptr, nullptr, nullptr)
                  == VK_SUCCESS
                  && calls().createInstance
                  == 1,
                "loaded function is callable with its real signature");

  {
    const Rc<vk::InstanceFn> Borrowed = makeRc<vk::InstanceFn>(Library, false, pInstance);
    checker.check(Borrowed->instance() == pInstance && Borrowed->vkDestroyInstance != nullptr,
                  "instance functions");
  }
  checker.check(calls().destroyInstance == 0, "a borrowed instance is not destroyed");

  {
    const Rc<vk::InstanceFn> Instance = makeRc<vk::InstanceFn>(Library, true, pInstance);

    {
      const Rc<vk::DeviceFn> Device = makeRc<vk::DeviceFn>(Instance, true, pDevice);
      checker.check(Device->device() == pDevice && Device->vkDestroyDevice != nullptr,
                    "device functions come from vkGetDeviceProcAddr");
      checker.check(Device->vkCreateBuffer == nullptr, "missing device function is null");
    }

    checker.check(calls().destroyDevice == 1 && calls().lastDevice == pDevice,
                  "an owned device is destroyed with its table");
    checker.check(calls().destroyInstance == 0, "the instance outlives the device");
  }
  checker.check(calls().destroyInstance == 1 && calls().lastInstance == pInstance,
                "an owned instance is destroyed with its table");

  const Rc<vk::LibraryFn> Empty = makeRc<vk::LibraryFn>(nullptr);
  checker.check(Empty->sym("vkCreateInstance") == nullptr && Empty->vkCreateInstance == nullptr,
                "without an entry point every function is null");

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
