/// @file ngx_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks everything about DLAA that does not need NVIDIA's runtime
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <config/config.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_ngx.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_sampler.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/ngx.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <swtor-vk/ngx_library.hxx>
#include <swtor-vk/options.hxx>
#include <util/env.hxx>
#include <util/library.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace cmd        = test::fake::cmd;
namespace descriptor = test::fake::descriptor;
namespace sampler    = test::fake::sampler;

using descriptor::Model;
using test::fake::driver;
using test::fake::ngx::FakeApi;
using test::fake::ngx::kExtensions;
using test::fake::ngx::LibraryFolder;
using test::fake::ngx::Names;
using test::fake::ngx::Script;

constexpr VkExtent2D kSize      = {.width = 128U, .height = 64U};
constexpr VkExtent2D kTooSmall  = {.width  = SwvkNgx::kMinExtent.width - 1U,
                                   .height = SwvkNgx::kMinExtent.height};
constexpr VkExtent2D kOtherSize = {.width = 256U, .height = 128U};

/// The core features as a list, for comparison
using FeatureFlags = dakt::array<VkBool32, sizeof(VkPhysicalDeviceFeatures) / sizeof(VkBool32)>;

/// Any jitter
constexpr float kJitter = 0.25F;

void            checkOptions(test::Checker& checker) {
  const auto Preset = [](const char* value) -> SwvkNgxPreset {
    Config config;
    config.setOption("swvk.dlaaPreset", value);
    return SwvkOptions(config).dlaaPreset;
  };

  const SwvkOptions Defaults{Config()};
  checker.check(Defaults.enableNgx
                  == Tristate::kAuto
                  && Defaults.ngxPath.empty()
                  && Defaults.dlaaPreset
                  == SwvkNgxPreset::kDefault,
                "the DLL decides by default");
  checker.check(Preset("J")
                  == SwvkNgxPreset::kJ
                  && Preset("k")
                  == SwvkNgxPreset::kK
                  && Preset("L")
                  == SwvkNgxPreset::kL
                  && Preset("m")
                  == SwvkNgxPreset::kM
                  && Preset("Default")
                  == SwvkNgxPreset::kDefault,
                "presets");
  checker.check(Preset("F") == SwvkNgxPreset::kDefault && Preset("") == SwvkNgxPreset::kDefault,
                "anything else is the default");

  Config config;
  config.setOption("d3d9.dlaa", "True");
  config.setOption("swvk.ngxPath", "somewhere");
  const SwvkOptions Options(config);
  checker.check(Options.enableNgx == Tristate::kTrue && Options.ngxPath == "somewhere",
                "options are read");
}

void checkLibrary(test::Checker& checker, const LibraryFolder& folder) {
  const dakt::filesystem::path Program = str::toPath(env::getExePath()).parent_path();

  checker.check(getNgxDirectories("") == dakt::vector{Program}, "only the program's folder");
  checker.check(getNgxDirectories("a/b") == dakt::vector{Program / "a" / "b", Program},
                "a relative folder counts from the program");
  checker.check(getNgxDirectories(str::fromWs(folder.path().native())).front() == folder.path(),
                "an absolute folder comes first");

  const auto Found = findNgxLibrary(dakt::array{Program / "missing", folder.path()});
  checker.check(Found && Found->directory == folder.path() && !Found->version,
                "found, without a version");
  checker.check(!findNgxLibrary(dakt::array{Program / "missing"}), "nothing is found");
  checker.check(!findNgxLibrary(getNgxDirectories("")),
                "no DLL next to this test, which would turn DLAA on");

  dakt::array<wchar_t, MAX_PATH> system   = {};
  const UINT                     uiLength = ::GetSystemDirectoryW(system.data(), MAX_PATH);
  const dakt::filesystem::path   System(dakt::wstring_view(system.data(), uiLength));
  checker.check(static_cast<bool>(readFileVersion(System / "kernel32.dll")), "a version is read");
  checker.check(!readFileVersion(System / "no such file.dll"), "no file, no version");
  checker.check(getLoadedNgxLibraries().empty(), "NGX is not loaded");
}

/// @brief What to create a fake device with
struct Request {
    const char* config  = "";
    Model       model   = Model::kLegacy;
    VkDriverId  driver  = VK_DRIVER_ID_NVIDIA_PROPRIETARY;
    /// An extension that the driver does not have
    const char* missing = "";
    /// Whether the first attempt at a device fails
    bool isFirstRefused = false;
    /// Whether the driver can report the address of a fault
    bool reportsFaults  = false;
};

VKAPI_ATTR void VKAPI_CALL pushDescriptorSet(VkCommandBuffer commands,
                                             const VkPushDescriptorSetInfoKHR* /*info*/) {
  cmd::detail::record(commands, "PushDescriptorSet2KHR");
}

[[nodiscard]] auto createDevice(const Request& request) -> Rc<SwvkDevice> {
  constexpr VkDeviceSize kHeap = VkDeviceSize{256U} << 20U;

  cmd::reset();

  test::fake::Device device;
  descriptor::useModel(device, request.model, false);
  device.driverId         = request.driver;
  device.adjustFeatures   = &sampler::detail::adjustFeatures;
  device.adjustProperties = &sampler::detail::adjustProperties;

  for (VkMemoryHeap& heap : device.heaps) {
    heap.size = kHeap;
  }

  for (const char* szName : kExtensions) {
    if (dakt::string_view(szName) != request.missing) {
      device.extensions.emplace_back(szName);
    }
  }

  if (request.reportsFaults) {
    device.extensions.emplace_back(VK_KHR_DEVICE_FAULT_EXTENSION_NAME);
    device.adjustFeatures = [](VkPhysicalDeviceFeatures2& features) -> void {
      sampler::detail::adjustFeatures(features);

      if (auto* pFault = test::fake::findStruct<VkPhysicalDeviceFaultFeaturesKHR>(
            features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_KHR);
          pFault != nullptr) {
        pFault->deviceFault             = VK_TRUE;
        pFault->deviceFaultVendorBinary = VK_TRUE;
      }
    };
  }

  ::SetEnvironmentVariableA("SWVK_CONFIG", request.config);
  ::SetEnvironmentVariableA("SWVK_DEBUG", "");
  driver().devices              = {device};
  driver().instanceExtensions   = {VK_KHR_SURFACE_EXTENSION_NAME,
                                   VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
  driver().deviceCreateFailures = request.isFirstRefused ? 1 : 0;

  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &cmd::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @brief Everything that the fake driver was asked for
struct Created {
    Names                         instanceExtensions;
    Names                         extensions;
    dakt::vector<VkStructureType> features;
    VkPhysicalDeviceFeatures      core = {};

    [[nodiscard]] auto            operator==(const Created& other) const -> bool {
      const auto Flags = [](const VkPhysicalDeviceFeatures& features) -> FeatureFlags {
        return dakt::bit_cast<FeatureFlags>(features);
      };

      return instanceExtensions
             == other.instanceExtensions
             && extensions
             == other.extensions
             && features
             == other.features
             && Flags(core)
             == Flags(other.core);
    }
};

[[nodiscard]] auto askFor(const Request& request) -> Created {
  static_cast<void>(createDevice(request));
  const auto& device = *driver().logicalDevices.back();
  return {
   .instanceExtensions = driver().enabledInstanceExtensions,
   .extensions         = device.enabledExtensions,
   .features           = device.featureChain,
   .core               = device.enabledFeatures,
  };
}

void checkDeviceCreation(test::Checker& checker, const LibraryFolder& folder) {
  const Created Off = askFor({});

  // Names and order as they were before there was DLAA
  checker.check(Off.extensions
                  == Names{VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME,
                           VK_EXT_ROBUSTNESS_2_EXTENSION_NAME,
                           VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME,
                           VK_KHR_MAINTENANCE_5_EXTENSION_NAME,
                           VK_KHR_MAINTENANCE_6_EXTENSION_NAME,
                           VK_KHR_SWAPCHAIN_EXTENSION_NAME},
                "without DLAA, the device gets the extensions that it always had");
  checker.check(!dakt::ranges::contains(Off.instanceExtensions,
                                        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME),
                "and so does the instance");

  checker.check(askFor({.config = ("d3d9.dlaa = False;" + folder.pathConfig()).c_str()}) == Off,
                "a DLL changes nothing if DLAA is turned off");
  checker.check(askFor({.config = "d3d9.dlaa = True"}) == Off, "nor does the option without a DLL");
  checker.check(
    askFor({.config = folder.config().c_str(), .driver = VK_DRIVER_ID_MESA_NVK}).extensions
      == Off.extensions,
    "nor both with another driver");

  for (const char* szMissing : kExtensions) {
    checker.check(askFor({.config = folder.config().c_str(), .missing = szMissing}).extensions
                    == Off.extensions,
                  "all extensions or none");
  }

  checker.check(askFor({.config = folder.config().c_str(), .isFirstRefused = true}).extensions
                  == Off.extensions,
                "safe mode goes without them");

  const Created On = askFor({.config = folder.config().c_str()});
  checker.check(askFor({.config = folder.pathConfig().c_str()}) == On, "the DLL alone is enough");

  if (!hasNgxApi()) {
    checker.check(On == Off, "a build without the SDK never changes anything");
    return;
  }

  Names extensions = On.extensions;
  dakt::erase_if(extensions, [](const dakt::string& name) -> bool {
    return dakt::ranges::contains(kExtensions, name);
  });
  checker.check(extensions
                  == Off.extensions
                  && On.extensions.size()
                  == Off.extensions.size()
                  + kExtensions.size()
                  && On.features
                  == Off.features,
                "with DLAA there are four more extensions, and the same features");

  Names instanceExtensions = On.instanceExtensions;
  checker.check(
    dakt::erase(instanceExtensions, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME)
      == 1U
      && instanceExtensions
      == Off.instanceExtensions,
    "and one for the instance");
}

/// @brief With NGX, the driver has to say why a device is lost. Without it, nothing changes.
void checkFaultReports(test::Checker& checker, const LibraryFolder& folder) {
  checker.check(askFor({.reportsFaults = true}) == askFor({}),
                "without DLAA, no faults are asked for");

  const dakt::string Config = folder.config();
  const auto         Device = createDevice({.config = Config.c_str(), .reportsFaults = true});
  const auto&        fault  = Device->features().khrDeviceFault;

  checker.check((fault.deviceFault != VK_FALSE) == hasNgxApi(), "with DLAA, they are");
  checker.check(fault.deviceFaultVendorBinary == VK_FALSE, "but not the large report");
  checker.check(Device->getCheckpointBuffer() == nullptr, "and no command is marked");
}

[[nodiscard]] auto createImage(SwvkDevice& device, VkFormat format, VkExtent2D size)
  -> Rc<SwvkImage> {
  SwvkImageCreateInfo info;
  info.format      = format;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = {.width = size.width, .height = size.height, .depth = 1U};
  info.numLayers   = 1U;
  info.mipLevels   = 1U;
  info.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
  info.stages      = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  info.access      = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  info.layout      = VK_IMAGE_LAYOUT_GENERAL;
  return device.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

/// @brief A device with a context that is recording
struct Setup {
    explicit Setup(const Request& request)
        : device(createDevice(request))
        , context(device->createContext()) {
      context->beginRecording(device->createCommandList());
    }

    ~Setup() {
      context->flushCommandList(nullptr, 0U);
      device->waitForIdle();
    }

    Setup(const Setup&)                                  = delete;
    Setup(Setup&&)                                       = delete;
    auto               operator=(const Setup&) -> Setup& = delete;
    auto               operator=(Setup&&) -> Setup&      = delete;

    [[nodiscard]] auto createNgx(Script& script) const -> Rc<SwvkNgx> {
      return makeRc<SwvkNgx>(device, dakt::make_unique<FakeApi>(script));
    }

    [[nodiscard]] auto createInputs(VkExtent2D size = kSize) const -> SwvkNgxInputs {
      return {
       .color         = createImage(*device, VK_FORMAT_B8G8R8A8_UNORM, size),
       .depth         = createImage(*device, VK_FORMAT_R32_SFLOAT, size),
       .motionVectors = createImage(*device, VK_FORMAT_R16G16_SFLOAT, size),
       .output        = createImage(*device, VK_FORMAT_R8G8B8A8_UNORM, size),
      };
    }

    Rc<SwvkDevice>  device;
    Rc<SwvkContext> context;
};

/// @returns The error of a result, or nothing
template <typename T>
[[nodiscard]] auto errorOf(const SwvkNgxResult<T>& result) -> dakt::optional<SwvkNgxError> {
  return result ? dakt::nullopt : dakt::optional(result.error());
}

/// @brief Everything that is found out before NGX is called
void checkSupport(test::Checker& checker, const LibraryFolder& folder) {
  const auto Check =
    [&checker](const Request& request, SwvkNgxError expected, dakt::string_view what) -> void {
    const Setup       Fake(request);
    Script            script;
    const Rc<SwvkNgx> Ngx = Fake.createNgx(script);
    checker.check(errorOf(Ngx->checkSupport()) == expected && errorOf(Ngx->init()) == expected,
                  what);
    checker.check(errorOf(Ngx->setFeature(*Fake.context, {.extent = kSize}))
                    == SwvkNgxError::kNotReady
                    && errorOf(Ngx->evaluate(*Fake.context, Fake.createInputs()))
                    == SwvkNgxError::kNotReady
                    && !Ngx->isReady(),
                  "nothing works after that");
    checker.check(script.calls.empty(), "NGX is never called");
  };

  Check({.config = ("d3d9.dlaa = False;" + folder.pathConfig()).c_str()},
        SwvkNgxError::kNotRequested,
        "the option is off");
  Check({}, SwvkNgxError::kLibraryNotFound, "no option and no DLL");
  Check({.config = folder.config().c_str(), .driver = VK_DRIVER_ID_MESA_NVK},
        SwvkNgxError::kNotNvidia,
        "another driver");
  Check({.config = "d3d9.dlaa = True"}, SwvkNgxError::kLibraryNotFound, "no DLL");

  if (hasNgxApi()) {
    Check({.config = folder.config().c_str(), .missing = kExtensions.front()},
          SwvkNgxError::kExtensionsMissing,
          "an extension is missing");
    Check({.config = folder.config().c_str(), .isFirstRefused = true},
          SwvkNgxError::kExtensionsMissing,
          "safe mode");
  }

  const Setup   Fake({.config = folder.config().c_str()});
  const SwvkNgx Without(Fake.device, nullptr);
  checker.check(errorOf(Without.checkSupport()) == SwvkNgxError::kNotBuilt,
                "built without the SDK");
  checker.check(hasNgxApi() == (createNgxApi() != nullptr), "there is an API or a stand-in");
}

void checkInit(test::Checker& checker, const LibraryFolder& folder) {
  const Setup Fake({.config = folder.config().c_str()});

  {
    Script script;

    {
      const Rc<SwvkNgx> Ngx = Fake.createNgx(script);
      checker.check(script.calls.empty(), "nothing happens before init");
      checker.check(Ngx->init().has_value() && Ngx->init().has_value(), "NGX is started once");
      checker.check(script.info.libraryPath
                      == folder.path()
                      && script.info.device
                      == Fake.device->handle()
                      && script.info.getInstanceProcAddr
                      != nullptr
                      && dakt::filesystem::is_directory(script.info.dataPath),
                    "with everything it needs");
    }

    checker.check(script.calls == Names{"init", "query", "shutdown"}, "and ended once");
  }

  // Whatever NGX answers is passed on, and nothing is tried twice
  for (const SwvkNgxError Error : {SwvkNgxError::kNotSupported,
                                   SwvkNgxError::kPlatformError,
                                   SwvkNgxError::kInvalidParameter,
                                   SwvkNgxError::kDataPathUnwritable,
                                   SwvkNgxError::kFailed}) {
    Script script;
    script.initError = Error;

    {
      const Rc<SwvkNgx> Ngx = Fake.createNgx(script);
      checker.check(errorOf(Ngx->init()) == Error && errorOf(Ngx->init()) == Error, "init fails");
    }

    checker.check(script.calls == Names{"init"}, "what was not started is not ended");
  }

  for (const SwvkNgxError Error :
       {SwvkNgxError::kLibraryNotLoaded, SwvkNgxError::kPlatformError, SwvkNgxError::kDenied}) {
    Script script;
    script.capabilities = {.reason = Error};

    {
      const Rc<SwvkNgx> Ngx = Fake.createNgx(script);
      checker.check(errorOf(Ngx->init()) == Error, "NGX has no DLSS");
      checker.check(!Ngx->setFeature(*Fake.context, {.extent = kSize}), "so there is no feature");
    }

    checker.check(script.calls == Names{"init", "query", "shutdown"}, "it is ended right away");
  }

  Script script;
  script.capabilities = {.needsUpdatedDriver = true};
  checker.check(errorOf(Fake.createNgx(script)->init()) == SwvkNgxError::kDriverTooOld,
                "the driver is too old");

  script            = {};
  script.queryError = SwvkNgxError::kOutOfMemory;
  checker.check(errorOf(Fake.createNgx(script)->init()) == SwvkNgxError::kOutOfMemory,
                "the query fails");
}

void checkFeature(test::Checker& checker, const LibraryFolder& folder) {
  const Setup Fake({.config = folder.config().c_str()});
  Script      script;
  Names       expected = {"init", "query"};

  const auto  Expect   = [&](const Names& calls, dakt::string_view what) -> void {
    expected.append_range(calls);
    checker.check(script.calls == expected, what);
  };

  {
    const Rc<SwvkNgx> Ngx     = Fake.createNgx(script);
    SwvkContext&      context = *Fake.context;
    SwvkNgxInputs     inputs  = Fake.createInputs();
    checker.check(Ngx->init().has_value(), "started");

    checker.check(errorOf(Ngx->setFeature(context, {.extent = kTooSmall}))
                    == SwvkNgxError::kInvalidSize,
                  "too small");
    Expect({}, "NGX is not asked for a size it does not have");

    checker.check(Ngx->setFeature(context, {.extent = kSize}).has_value()
                    && Ngx->setFeature(context, {.extent = kSize}).has_value(),
                  "a feature");
    Expect({"create 128x64"}, "the same one is kept");

    inputs.jitterX = kJitter;
    inputs.jitterY = -kJitter;
    inputs.reset   = true;
    checker.check(Ngx->evaluate(context, inputs).has_value(), "a frame");
    checker.check(script.frame.jitterX
                    == inputs.jitterX
                    && script.frame.jitterY
                    == inputs.jitterY
                    && script.frame.reset
                    && script.frame.motionScaleX
                    == 1.0F
                    && script.frame.color.image
                    == inputs.color->handle()
                    && script.frame.output.image
                    == inputs.output->handle()
                    && script.frame.color.view
                    != VK_NULL_HANDLE,
                  "NGX gets what it was given");

    const VkImageView View = script.frame.color.view;
    checker.check(Ngx->evaluate(context, inputs) && script.frame.color.view == View,
                  "views are kept");
    Expect({"evaluate", "evaluate"}, "one call for each frame");

    checker.check(Ngx->setFeature(context, {.extent = kOtherSize}).has_value(), "another size");
    Expect({"release", "create 256x128"}, "the old one is released first");

    checker.check(
      errorOf(Ngx->evaluate(context, inputs)) == SwvkNgxError::kInvalidSize && !Ngx->isReady(),
      "images of another size turn it off");
    checker.check(errorOf(Ngx->evaluate(context, inputs)) == SwvkNgxError::kNotReady, "for good");
    Expect({}, "without a call");

    checker.check(Ngx->setFeature(context, {.extent = kSize}).has_value(), "it can be tried again");
    Expect({"release", "create 128x64"}, "with a new feature");

    SwvkNgxInputs same = inputs;
    same.output        = same.color;
    checker.check(errorOf(Ngx->evaluate(context, same)) == SwvkNgxError::kImageUnusable,
                  "input and output have to be different");

    checker.check(Ngx->setFeature(context, {.extent = kSize}).has_value(), "again");
    Expect({"release", "create 128x64"}, "after that failure as well");

    script.evaluateError = SwvkNgxError::kUnsupportedFormat;
    checker.check(errorOf(Ngx->evaluate(context, inputs))
                    == SwvkNgxError::kUnsupportedFormat
                    && errorOf(Ngx->evaluate(context, inputs))
                    == SwvkNgxError::kNotReady,
                  "a frame fails, and there is no other one");
    Expect({"evaluate"}, "NGX is called once");
    script.evaluateError.reset();

    script.createError = SwvkNgxError::kOutOfMemory;
    checker.check(errorOf(Ngx->setFeature(context, {.extent = kSize}))
                    == SwvkNgxError::kOutOfMemory
                    && !Ngx->isReady(),
                  "a feature fails");
    Expect({"release", "create 128x64"}, "after the release of the old one");
    script.createError.reset();

    script.releaseError = SwvkNgxError::kFailed;
    checker.check(Ngx->setFeature(context, {.extent = kSize}).has_value(),
                  "a release that fails does no harm");
    Expect({"release", "create 128x64"}, "and is not repeated");

    Fake.context->flushCommandList(nullptr, 0U);
  }

  Expect({"release", "shutdown"}, "everything is released at the end");
}

/// @brief The commands around those of NGX, which leaves the state undefined
void checkCommands(test::Checker& checker, const LibraryFolder& folder, Model model) {
  // The backend has reasons to avoid both with some of NVIDIA's drivers
  const Setup       Fake({
   .config =
     (folder.config() + ";swvk.enableDescriptorHeap = True;swvk.enableDescriptorBuffer = True")
       .c_str(),
   .model = model,
  });
  Script            script;
  const Rc<SwvkNgx> Ngx = Fake.createNgx(script);

  script.onCreate       = [](VkCommandBuffer commands) -> void {
    cmd::detail::record(commands, "NgxCreate");
  };
  script.onEvaluate = [](VkCommandBuffer commands, const SwvkNgxFrame& /*frame*/) -> void {
    cmd::detail::record(commands, "NgxEvaluate");
  };

  checker.check(Fake.device->canUseDescriptorHeap()
                  == (model == Model::kHeap)
                  && Fake.device->canUseDescriptorBuffer()
                  == (model == Model::kBuffer),
                "the right descriptor model");
  checker.check(Ngx->init()
                  && Ngx->setFeature(*Fake.context, {.extent = kSize})
                  && Ngx->evaluate(*Fake.context, Fake.createInputs()),
                "a frame");

  Names lines;

  for (const auto& pool : cmd::state().pools) {
    for (const auto& buffer : pool->buffers) {
      if (dakt::ranges::any_of(buffer->commands, [](const dakt::string& line) -> bool {
            return line.starts_with("NgxEvaluate");
          })) {
        lines = buffer->commands;
      }
    }
  }

  const auto At = [&lines](usize index) -> dakt::string_view {
    return index < lines.size() ? dakt::string_view(lines[index]) : dakt::string_view();
  };

  for (const dakt::string_view Call : {"NgxCreate", "NgxEvaluate"}) {
    const auto Entry = dakt::ranges::find_if(
      lines, [Call](const dakt::string& line) -> bool { return line.starts_with(Call); });
    const auto Index = static_cast<usize>(dakt::distance(lines.begin(), Entry));
    usize      next  = Index + 1U;

    if (model == Model::kHeap) {
      checker.check(At(next).starts_with("BindSamplerHeapEXT")
                      && At(next + 1U).starts_with("BindResourceHeapEXT"),
                    "descriptor heaps are bound again");
      next += 2U;

      checker.check(Call
                      != "NgxEvaluate"
                      || (Index > 0U && At(Index - 1U).starts_with("PushDescriptorSet2KHR")),
                    "NGX does not see our descriptor heaps");
    } else if (model == Model::kBuffer) {
      checker.check(At(next).starts_with("BindDescriptorBuffersEXT"),
                    "descriptor buffers are bound again");
      next += 1U;
    }

    checker.check(At(next).starts_with("PipelineBarrier2"), "everything after waits for NGX");
  }

  Fake.context->flushCommandList(nullptr, 0U);
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  using namespace dakt::swvk;

  try {
    test::Checker checker;
    cmd::install();
    test::fake::addDeviceFunctions(dakt::to_array<test::fake::FunctionEntry>({
     {"vkCmdPushDescriptorSet2KHR", util::functionCast<PFN_vkVoidFunction>(&pushDescriptorSet)},
    }));

    const LibraryFolder Folder;

    checkOptions(checker);
    checkLibrary(checker, Folder);
    checkDeviceCreation(checker, Folder);
    checkFaultReports(checker, Folder);
    checkSupport(checker, Folder);

    // Without the SDK, no device ever gets this far
    if (hasNgxApi()) {
      checkInit(checker, Folder);
      checkFeature(checker, Folder);

      for (const Model Used : {Model::kLegacy, Model::kBuffer, Model::kHeap}) {
        checkCommands(checker, Folder, Used);
      }
    } else {
      dakt::cout << "Built without NVIDIA's SDK\n";
    }

    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
