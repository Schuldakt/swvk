/// @file options_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the defaults, names and parsing of the frontend options
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <string>
#include <string_view>

#include <config/config.hxx>
#include <d3d9/options.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <swtor-vk/instance.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::fake::Device;
using test::fake::driver;

/// @returns Options read from a configuration with one entry
auto withOption(const dakt::string& key, const dakt::string& value) -> D3D9Options {
  Config config;
  config.setOption(key, value);
  return {nullptr, config};
}

void checkDefaults(test::Checker& checker) {
  constexpr uint32t kDefaultMemory      = 4'096U;
  constexpr uint32t kDefaultShaderModel = 3U;
  constexpr float   kDefaultDlaaBias    = -0.5F;

  const D3D9Options Options(nullptr, Config());

  checker.check(Options.customVendorId == -1 && Options.customDeviceId == -1, "no custom IDs");
  checker.check(Options.customDeviceDesc.empty() && Options.forceAspectRatio.empty(), "strings");
  checker.check(!Options.hideNvidiaGpu && !Options.hideNvkGpu && !Options.hideAmdGpu, "hide GPU");
  checker.check(Options.hideIntelGpu, "Intel GPUs are hidden");
  checker.check(Options.maxFrameLatency == 0 && Options.maxFrameRate == 0, "frame limits");
  checker.check(Options.presentInterval == -1, "overrides");
  checker.check(Options.samplerAnisotropy == 0, "the game chooses the anisotropic filtering");
  checker.check(Options.shaderModel == kDefaultShaderModel, "shader model");
  checker.check(Options.maxAvailableMemory == kDefaultMemory, "available memory");
  checker.check(Options.forceRefreshRate == 0U && Options.samplerLodBias == 0.0F, "numbers");
  checker.check(Options.anisotropyLodBias == 0.0F, "no bias without an adapter");
  checker.check(Options.dlaaLodBias == kDefaultDlaaBias, "the bias for DLAA");
  checker.check(Options.deviceLocalConstantBuffers == Tristate::kAuto, "constant buffers");
  checker.check(Options.dlaa == Tristate::kAuto, "the DLL decides whether there is DLAA");
  checker.check(Options.d3d9FloatEmulation == D3D9FloatEmulation::kEnabled && !Options.useFp16,
                "float emulation without an adapter");

  checker.check(Options.dpiAware
                  && Options.supportDfFormats
                  && Options.supportX4R4G4B4
                  && Options.allowDiscard
                  && Options.enumerateByDisplays
                  && Options.adapterGroups
                  && Options.allowDirectBufferMapping
                  && Options.releaseBufferCopies
                  && Options.countLosableResources
                  && Options.dlaaEvaluate,
                "options that are on");
  checker.check(!Options.lenientClear
                  && !Options.deferSurfaceCreation
                  && !Options.supportCubeDepthFormats
                  && !Options.useD32forD24
                  && !Options.disableA8Rt
                  && !Options.memoryTrackTest
                  && !Options.modeCountCompatibility
                  && !Options.forceSamplerTypeSpecConstants
                  && !Options.forceSampleRateShading
                  && !Options.cachedWriteOnlyBuffers
                  && !Options.forceDrawTimeBufferUpload
                  && !Options.ignoreDefaultBufferLockRange
                  && !Options.seamlessCubes
                  && !Options.clampNegativeLodBias
                  && !Options.deviceLossOnFocusLoss
                  && !Options.reproducibleCommandStream
                  && !Options.extraFrontbuffer,
                "options that are off");
}

void checkSwitches(test::Checker& checker) {
  /// @brief The configuration name of a switch, and the member it sets
  struct Switch {
      const char* name           = nullptr;
      bool D3D9Options::* member = nullptr;
  };

  static constexpr auto kSwitches = dakt::to_array<Switch>({
   {                  .name = "d3d9.hideNvidiaGpu",.member = &D3D9Options::hideNvidiaGpu                                                   },
   {                     .name = "d3d9.hideNvkGpu",                .member = &D3D9Options::hideNvkGpu},
   {                     .name = "d3d9.hideAmdGpu",                .member = &D3D9Options::hideAmdGpu},
   {                   .name = "d3d9.hideIntelGpu",              .member = &D3D9Options::hideIntelGpu},
   {                       .name = "d3d9.dpiAware",                  .member = &D3D9Options::dpiAware},
   {                   .name = "d3d9.lenientClear",              .member = &D3D9Options::lenientClear},
   {           .name = "d3d9.deferSurfaceCreation",      .member = &D3D9Options::deferSurfaceCreation},
   {        .name = "d3d9.supportCubeDepthFormats",   .member = &D3D9Options::supportCubeDepthFormats},
   {               .name = "d3d9.supportDFFormats",          .member = &D3D9Options::supportDfFormats},
   {                .name = "d3d9.supportX4R4G4B4",           .member = &D3D9Options::supportX4R4G4B4},
   {                   .name = "d3d9.useD32forD24",              .member = &D3D9Options::useD32forD24},
   {                    .name = "d3d9.disableA8RT",               .member = &D3D9Options::disableA8Rt},
   {                .name = "d3d9.memoryTrackTest",           .member = &D3D9Options::memoryTrackTest},
   {.name   = "d3d9.forceSamplerTypeSpecConstants",
    .member = &D3D9Options::forceSamplerTypeSpecConstants                                            },
   {         .name = "d3d9.forceSampleRateShading",    .member = &D3D9Options::forceSampleRateShading},
   {         .name = "d3d9.modeCountCompatibility",    .member = &D3D9Options::modeCountCompatibility},
   {                   .name = "d3d9.allowDiscard",              .member = &D3D9Options::allowDiscard},
   {            .name = "d3d9.enumerateByDisplays",       .member = &D3D9Options::enumerateByDisplays},
   {                  .name = "d3d9.adapterGroups",             .member = &D3D9Options::adapterGroups},
   {         .name = "d3d9.cachedWriteOnlyBuffers",    .member = &D3D9Options::cachedWriteOnlyBuffers},
   {       .name = "d3d9.allowDirectBufferMapping",  .member = &D3D9Options::allowDirectBufferMapping},
   {            .name = "d3d9.releaseBufferCopies",       .member = &D3D9Options::releaseBufferCopies},
   {      .name = "d3d9.forceDrawTimeBufferUpload", .member = &D3D9Options::forceDrawTimeBufferUpload},
   { .name   = "d3d9.ignoreDefaultBufferLockRange",
    .member = &D3D9Options::ignoreDefaultBufferLockRange                                             },
   {                  .name = "d3d9.seamlessCubes",             .member = &D3D9Options::seamlessCubes},
   {           .name = "d3d9.clampNegativeLodBias",      .member = &D3D9Options::clampNegativeLodBias},
   {          .name = "d3d9.deviceLossOnFocusLoss",     .member = &D3D9Options::deviceLossOnFocusLoss},
   {          .name = "d3d9.countLosableResources",     .member = &D3D9Options::countLosableResources},
   {      .name = "d3d9.reproducibleCommandStream", .member = &D3D9Options::reproducibleCommandStream},
   {               .name = "d3d9.extraFrontbuffer",          .member = &D3D9Options::extraFrontbuffer},
   {                        .name = "d3d9.useFP16",                   .member = &D3D9Options::useFp16},
   {                   .name = "d3d9.dlaaEvaluate",              .member = &D3D9Options::dlaaEvaluate},
  });

  for (const Switch& entry : kSwitches) {
    checker.check(withOption(entry.name, "True").*entry.member, entry.name);
    checker.check(!(withOption(entry.name, "False").*entry.member), entry.name);
  }
}

void checkNumbers(test::Checker& checker) {
  constexpr int32t kVendorId = 0x10DE;
  constexpr int32t kDeviceId = 0xAbCd;
  constexpr int32t kNumber   = 60;
  constexpr float  kBias     = -0.5F;
  constexpr float  kMinBias  = -2.0F;

  checker.check(withOption("d3d9.customVendorId", "10de").customVendorId == kVendorId, "vendor ID");
  checker.check(withOption("d3d9.customDeviceId", "AbCd").customDeviceId == kDeviceId, "device ID");
  checker.check(withOption("d3d9.customDeviceId", "10d").customDeviceId == -1, "ID too short");
  checker.check(withOption("d3d9.customDeviceId", "10de0").customDeviceId == -1, "ID too long");
  checker.check(withOption("d3d9.customDeviceId", "10dg").customDeviceId == -1, "ID not a number");
  checker.check(withOption("d3d9.customDeviceDesc", "Name").customDeviceDesc == "Name", "name");
  checker.check(withOption("d3d9.forceAspectRatio", "16:9").forceAspectRatio == "16:9", "ratio");

  checker.check(withOption("d3d9.presentInterval", "0").presentInterval == 0, "present interval");
  checker.check(withOption("d3d9.maxFrameLatency", "60").maxFrameLatency == kNumber, "latency");
  checker.check(withOption("d3d9.maxFrameRate", "60").maxFrameRate == kNumber, "frame rate");
  checker.check(withOption("d3d9.samplerAnisotropy", "60").samplerAnisotropy == kNumber, "filter");
  checker.check(withOption("d3d9.maxAvailableMemory", "60").maxAvailableMemory == kNumber,
                "memory");
  checker.check(withOption("d3d9.forceRefreshRate", "60").forceRefreshRate == kNumber, "refresh");
  checker.check(withOption("d3d9.deviceLocalConstantBuffers", "True").deviceLocalConstantBuffers
                  == Tristate::kTrue,
                "constant buffers");
  checker.check(withOption("d3d9.dlaa", "True").dlaa
                  == Tristate::kTrue
                  && withOption("d3d9.dlaa", "False").dlaa
                  == Tristate::kFalse
                  && withOption("d3d9.dlaa", "Auto").dlaa
                  == Tristate::kAuto
                  && withOption("d3d9.dlaa", "?").dlaa
                  == Tristate::kAuto,
                "DLAA can be forced on or off");

  Config config;
  config.setOption("d3d9.maxFrameRate", "30");
  config.setOption("swvk.maxFrameRate", "60");
  checker.check(D3D9Options(nullptr, config).maxFrameRate == kNumber,
                "the backend option for the frame rate takes precedence");

  checker.check(withOption("d3d9.shaderModel", "0").shaderModel
                  == 0U
                  && withOption("d3d9.shaderModel", "2").shaderModel
                  == 2U
                  && withOption("d3d9.shaderModel", "4").shaderModel
                  == 3U
                  && withOption("d3d9.shaderModel", "-1").shaderModel
                  == 3U,
                "shader model is limited to 3");
  checker.check(withOption("d3d9.samplerLodBias", "-0.5").samplerLodBias
                  == kBias
                  && withOption("d3d9.samplerLodBias", "-3").samplerLodBias
                  == kMinBias
                  && withOption("d3d9.samplerLodBias", "3").samplerLodBias
                  == 1.0F,
                "LOD bias is limited to -2 to 1");
  checker.check(withOption("d3d9.dlaaLodBias", "0.0").dlaaLodBias
                  == 0.0F
                  && withOption("d3d9.dlaaLodBias", "-1").dlaaLodBias
                  == -1.0F
                  && withOption("d3d9.dlaaLodBias", "-3").dlaaLodBias
                  == kMinBias
                  && withOption("d3d9.dlaaLodBias", "3").dlaaLodBias
                  == 1.0F,
                "and so is the one for DLAA");
}

/// @returns The options for the first adapter of the fake driver
auto optionsFor(VkDriverId driverId, uint32t driverVersion, const Config& config) -> D3D9Options {
  Device device;
  device.driverId      = driverId;
  device.driverVersion = driverVersion;
  driver().devices     = {device};

  const Rc<SwvkInstance> Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &test::fake::getInstanceProcAddr);
  return {Instance->enumAdapters(0U).ptr(), config};
}

void checkFloatEmulation(test::Checker& checker) {
  using enum D3D9FloatEmulation;

  constexpr uint32t kAmdOld    = VK_MAKE_API_VERSION(0U, 2U, 0U, 315U);
  constexpr uint32t kAmdNew    = VK_MAKE_API_VERSION(0U, 2U, 0U, 316U);
  // The Nvidia driver packs 565.57.0 and 565.57.1 like this
  constexpr uint32t kNvidiaOld = (565U << 22U) | (57U << 14U);
  constexpr uint32t kNvidiaNew = kNvidiaOld | (1U << 6U);

  const Config      Default;
  Config            automatic;
  automatic.setOption("d3d9.useFP16", "Auto");

  checker.check(withOption("d3d9.floatEmulation", "Strict").d3d9FloatEmulation == kStrict,
                "strict");
  checker.check(withOption("d3d9.floatEmulation", "True").d3d9FloatEmulation == kEnabled, "true");
  checker.check(withOption("d3d9.floatEmulation", "False").d3d9FloatEmulation == kDisabled,
                "false");
  checker.check(withOption("d3d9.floatEmulation", "?").d3d9FloatEmulation == kEnabled, "other");

  checker.check(optionsFor(VK_DRIVER_ID_MESA_RADV, 0U, Default).d3d9FloatEmulation == kStrict,
                "RADV");
  checker.check(optionsFor(VK_DRIVER_ID_MESA_NVK, 0U, Default).d3d9FloatEmulation == kStrict,
                "NVK");
  checker.check(optionsFor(VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, 0U, Default).d3d9FloatEmulation
                  == kEnabled,
                "Intel");
  checker.check(optionsFor(VK_DRIVER_ID_AMD_OPEN_SOURCE, kAmdOld, Default).d3d9FloatEmulation
                  == kEnabled
                  && optionsFor(VK_DRIVER_ID_AMD_OPEN_SOURCE, kAmdNew, Default).d3d9FloatEmulation
                  == kStrict,
                "AMD from driver version 2.0.316");
  checker.check(
    optionsFor(VK_DRIVER_ID_NVIDIA_PROPRIETARY, kNvidiaOld, Default).d3d9FloatEmulation
      == kEnabled
      && optionsFor(VK_DRIVER_ID_NVIDIA_PROPRIETARY, kNvidiaNew, Default).d3d9FloatEmulation
      == kStrict,
    "Nvidia from driver version 565.57.1");

  checker.check(D3D9Options(nullptr, automatic).useFp16
                  && !optionsFor(VK_DRIVER_ID_MESA_RADV, 0U, automatic).useFp16,
                "automatic FP16 is for drivers without the fast multiplication");
}

void checkAnisotropyBias(test::Checker& checker) {
  constexpr float kNvidiaBias = -0.25F;
  constexpr float kOtherBias  = -0.5F;
  constexpr float kLimit      = -2.0F;
  // 621.47, which it was measured with
  constexpr uint32t kNvidia   = (621U << 22U) | (47U << 14U);

  const Config      Default;
  Config            off;
  Config            other;
  off.setOption("d3d9.anisotropyLodBias", "0.0");
  other.setOption("d3d9.anisotropyLodBias", "-0.5");

  const auto BiasOf = [](VkDriverId driverId, const Config& config) -> float {
    return optionsFor(driverId, kNvidia, config).anisotropyLodBias;
  };

  checker.check(BiasOf(VK_DRIVER_ID_NVIDIA_PROPRIETARY, Default) == kNvidiaBias, "Nvidia");
  checker.check(BiasOf(VK_DRIVER_ID_NVIDIA_PROPRIETARY, off) == 0.0F, "turned off");
  checker.check(BiasOf(VK_DRIVER_ID_NVIDIA_PROPRIETARY, other) == kOtherBias, "another value");
  checker.check(BiasOf(VK_DRIVER_ID_MESA_NVK, Default) == 0.0F, "not for NVK");
  checker.check(BiasOf(VK_DRIVER_ID_AMD_PROPRIETARY, Default) == 0.0F, "not for AMD");
  checker.check(BiasOf(VK_DRIVER_ID_AMD_PROPRIETARY, other) == kOtherBias, "unless it is set");
  checker.check(withOption("d3d9.anisotropyLodBias", "-3").anisotropyLodBias == kLimit, "limited");
}

auto run() -> int {
  test::Checker checker;

  checkDefaults(checker);
  checkSwitches(checker);
  checkNumbers(checker);
  checkFloatEmulation(checker);
  checkAnisotropyBias(checker);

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
