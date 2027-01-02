/// @file options.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Configuration options of the Direct3D 9 frontend
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <string>
#include <string_view>

#include <config/config.hxx>
#include <d3d9/options.hxx>
#include <swtor-vk/adapter.hxx>
#include <util/math.hxx>
#include <util/string.hxx>
#include <util/version.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Parses a PCI ID, which is written as four hexadecimal digits
/// @returns The ID, or -1 if the string is anything else
auto parsePciId(dakt::string_view string) -> int32t {
  constexpr usize  kDigits      = 4U;
  constexpr int32t kBase        = 16;
  constexpr int32t kFirstLetter = 10;
  constexpr int32t kInvalid     = -1;

  if (string.size() != kDigits) {
    return kInvalid;
  }

  int32t id = 0;

  for (const char cCharacter : string) {
    const char cDigit  = str::toLower(cCharacter);
    id                *= kBase;

    if (cDigit >= '0' && cDigit <= '9') {
      id += cDigit - '0';
    } else if (cDigit >= 'a' && cDigit <= 'f') {
      id += cDigit - 'a' + kFirstLetter;
    } else {
      return kInvalid;
    }
  }

  return id;
}

/// @brief Whether the driver has a fast multiplication where anything times zero is zero
auto hasMulz(const SwvkAdapter* adapter) -> bool {
  constexpr Version kAmdVersion(2U, 0U, 316U);
  constexpr Version kNvidiaVersion(565U, 57U, 1U);

  return adapter
         != nullptr
         && (adapter->matchesDriver(VK_DRIVER_ID_MESA_RADV)
             || adapter->matchesDriver(VK_DRIVER_ID_MESA_NVK)
             || adapter->matchesDriver(VK_DRIVER_ID_AMD_OPEN_SOURCE, kAmdVersion, Version())
             || adapter->matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY, kNvidiaVersion, Version()));
}

/// @returns Whether a tristate option is explicitly enabled, or is @p fallback and that is true
auto isTrue(const Config& config, const dakt::string& option, Tristate fallback) -> bool {
  return config.getOption<Tristate>(option, fallback) == Tristate::kTrue;
}

auto readShaderModel(const Config& config) -> uint32t {
  constexpr int32t kMaxShaderModel = 3;

  // Compared as unsigned: a negative number selects the highest shader model
  return dakt::min(
    static_cast<uint32t>(config.getOption<int32t>("d3d9.shaderModel", kMaxShaderModel)),
    static_cast<uint32t>(kMaxShaderModel));
}

/// @returns A bias of the level of detail, limited so that nobody uses it in unintended ways
auto readLodBias(const Config& config, const dakt::string& option, float fallback) -> float {
  constexpr float kMinLodBias = -2.0F;
  constexpr float kMaxLodBias = 1.0F;

  return fClamp(config.getOption<float>(option, fallback), kMinLodBias, kMaxLodBias);
}

/// @brief What anisotropic samplers need to take the same mips as Microsoft's Direct3D 9
auto getAnisotropyLodBias(const SwvkAdapter* adapter) -> float {
  // Measured with driver 621.47. There is no range of versions, because no other was tested.
  constexpr float kNvidiaLodBias = -0.25F;

  return adapter != nullptr && adapter->matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY)
           ? kNvidiaLodBias
           : 0.0F;
}

auto readMaxAvailableMemory(const Config& config) -> uint32t {
  constexpr int32t kDefault = 4'096;
  return static_cast<uint32t>(config.getOption<int32t>("d3d9.maxAvailableMemory", kDefault));
}

auto readFloatEmulation(const Config& config, bool mulz) -> D3D9FloatEmulation {
  const dakt::string Value =
    str::toLower(config.getOption<dakt::string>("d3d9.floatEmulation", "auto"));

  if (Value == "strict") {
    return D3D9FloatEmulation::kStrict;
  }

  if (Value == "false") {
    return D3D9FloatEmulation::kDisabled;
  }

  if (Value == "true") {
    return D3D9FloatEmulation::kEnabled;
  }

  return mulz ? D3D9FloatEmulation::kStrict : D3D9FloatEmulation::kEnabled;
}

auto readUseFp16(const Config& config, bool mulz) -> bool {
  const auto Value = config.getOption<Tristate>("d3d9.useFP16", Tristate::kFalse);
  return Value == Tristate::kAuto ? !mulz : Value == Tristate::kTrue;
}

auto readDlaaDebug(const Config& config) -> D3D9DlaaDebug {
  const dakt::string Value = str::toLower(config.getOption<dakt::string>("d3d9.dlaaDebug"));

  if (Value == "depth") {
    return D3D9DlaaDebug::kDepth;
  }

  if (Value == "camera") {
    return D3D9DlaaDebug::kCamera;
  }

  if (Value == "motion") {
    return D3D9DlaaDebug::kMotion;
  }

  return Value == "state" ? D3D9DlaaDebug::kState : D3D9DlaaDebug::kNone;
}

auto readDlaaJitterPhases(const Config& config) -> uint32t {
  constexpr int32t kDefault = 16;
  constexpr int32t kMaximum = 1'024;

  return static_cast<uint32t>(
    dakt::clamp(config.getOption<int32t>("d3d9.dlaaJitterPhases", kDefault), 0, kMaximum));
}

/// Halfway between what NVIDIA recommends and none
constexpr float kDefaultDlaaLodBias = -0.5F;

} // namespace

D3D9Options::D3D9Options(const SwvkAdapter* adapter, const Config& config)
    : customVendorId(parsePciId(config.getOption<dakt::string>("d3d9.customVendorId")))
    , customDeviceId(parsePciId(config.getOption<dakt::string>("d3d9.customDeviceId")))
    , customDeviceDesc(config.getOption<dakt::string>("d3d9.customDeviceDesc"))
    , forceAspectRatio(config.getOption<dakt::string>("d3d9.forceAspectRatio"))
    , presentInterval(config.getOption<int32t>("d3d9.presentInterval", -1))
    , maxFrameLatency(config.getOption<int32t>("d3d9.maxFrameLatency", 0))
    , maxFrameRate(config.getOption<int32t>("swvk.maxFrameRate",
                                            config.getOption<int32t>("d3d9.maxFrameRate", 0)))
    , shaderModel(readShaderModel(config))
    , samplerAnisotropy(config.getOption<int32t>("d3d9.samplerAnisotropy", 0))
    , samplerLodBias(readLodBias(config, "d3d9.samplerLodBias", 0.0F))
    , anisotropyLodBias(
        readLodBias(config, "d3d9.anisotropyLodBias", getAnisotropyLodBias(adapter)))
    , dlaaLodBias(readLodBias(config, "d3d9.dlaaLodBias", kDefaultDlaaLodBias))
    , maxAvailableMemory(readMaxAvailableMemory(config))
    , forceRefreshRate(static_cast<uint32t>(config.getOption<int32t>("d3d9.forceRefreshRate", 0)))
    , deviceLocalConstantBuffers(
        config.getOption<Tristate>("d3d9.deviceLocalConstantBuffers", Tristate::kAuto))
    , d3d9FloatEmulation(readFloatEmulation(config, hasMulz(adapter)))
    , useFp16(readUseFp16(config, hasMulz(adapter)))
    , hideNvidiaGpu(isTrue(config, "d3d9.hideNvidiaGpu", Tristate::kAuto))
    , hideNvkGpu(isTrue(config, "d3d9.hideNvkGpu", Tristate::kAuto))
    , hideAmdGpu(isTrue(config, "d3d9.hideAmdGpu", Tristate::kAuto))
    , hideIntelGpu(isTrue(config, "d3d9.hideIntelGpu", Tristate::kTrue))
    , dpiAware(config.getOption<bool>("d3d9.dpiAware", true))
    , lenientClear(config.getOption<bool>("d3d9.lenientClear", false))
    , deferSurfaceCreation(config.getOption<bool>("d3d9.deferSurfaceCreation", false))
    , supportCubeDepthFormats(config.getOption<bool>("d3d9.supportCubeDepthFormats", false))
    , supportDfFormats(config.getOption<bool>("d3d9.supportDFFormats", true))
    , supportX4R4G4B4(config.getOption<bool>("d3d9.supportX4R4G4B4", true))
    , useD32forD24(config.getOption<bool>("d3d9.useD32forD24", false))
    , disableA8Rt(config.getOption<bool>("d3d9.disableA8RT", false))
    , memoryTrackTest(config.getOption<bool>("d3d9.memoryTrackTest", false))
    , modeCountCompatibility(config.getOption<bool>("d3d9.modeCountCompatibility", false))
    , forceSamplerTypeSpecConstants(
        config.getOption<bool>("d3d9.forceSamplerTypeSpecConstants", false))
    , forceSampleRateShading(config.getOption<bool>("d3d9.forceSampleRateShading", false))
    , allowDiscard(config.getOption<bool>("d3d9.allowDiscard", true))
    , enumerateByDisplays(config.getOption<bool>("d3d9.enumerateByDisplays", true))
    , adapterGroups(config.getOption<bool>("d3d9.adapterGroups", true))
    , cachedWriteOnlyBuffers(config.getOption<bool>("d3d9.cachedWriteOnlyBuffers", false))
    , allowDirectBufferMapping(config.getOption<bool>("d3d9.allowDirectBufferMapping", true))
    , forceDrawTimeBufferUpload(config.getOption<bool>("d3d9.forceDrawTimeBufferUpload", false))
    , releaseBufferCopies(config.getOption<bool>("d3d9.releaseBufferCopies", true))
    , ignoreDefaultBufferLockRange(
        config.getOption<bool>("d3d9.ignoreDefaultBufferLockRange", false))
    , seamlessCubes(config.getOption<bool>("d3d9.seamlessCubes", false))
    , clampNegativeLodBias(config.getOption<bool>("d3d9.clampNegativeLodBias", false))
    , deviceLossOnFocusLoss(config.getOption<bool>("d3d9.deviceLossOnFocusLoss", false))
    , countLosableResources(config.getOption<bool>("d3d9.countLosableResources", true))
    , reproducibleCommandStream(config.getOption<bool>("d3d9.reproducibleCommandStream", false))
    , extraFrontbuffer(config.getOption<bool>("d3d9.extraFrontbuffer", false))
    , dlaa(config.getOption<Tristate>("d3d9.dlaa", Tristate::kAuto))
    , dlaaEvaluate(config.getOption<bool>("d3d9.dlaaEvaluate", true))
    , dlaaDebug(readDlaaDebug(config))
    , dlaaJitterPhases(readDlaaJitterPhases(config)) {
}

DAKTLIB_END_NAMESPACE_SWVK
