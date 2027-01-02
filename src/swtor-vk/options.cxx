/// @file options.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Configuration options of the rendering backend
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <string>
#include <string_view>

#include <config/config.hxx>
#include <log/log.hxx>
#include <swtor-vk/options.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

auto readDlaaPreset(const Config& config) -> SwvkNgxPreset {
  const dakt::string Value =
    str::toLower(config.getOption<dakt::string>("swvk.dlaaPreset", "default"));

  for (const SwvkNgxPreset Preset : {SwvkNgxPreset::kDefault,
                                     SwvkNgxPreset::kJ,
                                     SwvkNgxPreset::kK,
                                     SwvkNgxPreset::kL,
                                     SwvkNgxPreset::kM}) {
    if (Value == str::toLower(dakt::string(presetName(Preset)))) {
      return Preset;
    }
  }

  Logger::warn(str::format("Unknown value of swvk.dlaaPreset, using the default: ", Value));
  return SwvkNgxPreset::kDefault;
}

} // namespace

auto presetName(SwvkNgxPreset preset) noexcept -> dakt::string_view {
  switch (preset) {
    case SwvkNgxPreset::kJ: return "J";
    case SwvkNgxPreset::kK: return "K";
    case SwvkNgxPreset::kL: return "L";
    case SwvkNgxPreset::kM: return "M";
    default               : return "default";
  }
}

SwvkOptions::SwvkOptions(const Config& config)
    : enableDebugUtils(config.getOption<bool>("swvk.enableDebugUtils", false))
    , enableMemoryDefrag(config.getOption<Tristate>("swvk.enableMemoryDefrag", Tristate::kAuto))
    , numCompilerThreads(config.getOption<int32t>("swvk.numCompilerThreads", 0))
    , enableGraphicsPipelineLibrary(
        config.getOption<Tristate>("swvk.enableGraphicsPipelineLibrary", Tristate::kAuto))
    , enableDescriptorHeap(config.getOption<Tristate>("swvk.enableDescriptorHeap", Tristate::kAuto))
    , enableDescriptorBuffer(
        config.getOption<Tristate>("swvk.enableDescriptorBuffer", Tristate::kAuto))
    , enableUnifiedImageLayout(config.getOption<bool>("swvk.enableUnifiedImageLayouts", true))
    , trackPipelineLifetime(
        config.getOption<Tristate>("swvk.trackPipelineLifetime", Tristate::kAuto))
    , keepUnusedLibraries(config.getOption<bool>("swvk.keepUnusedLibraries", false))
    , useRawSsbo(config.getOption<Tristate>("swvk.useRawSsbo", Tristate::kAuto))
    , hud(config.getOption<dakt::string>("swvk.hud", ""))
    , tearFree(config.getOption<Tristate>("swvk.tearFree", Tristate::kAuto))
    , enableNvLowLatency2(config.getOption<Tristate>("swvk.enableNvLowLatency2", Tristate::kAuto))
    , hideIntegratedGraphics(config.getOption<bool>("swvk.hideIntegratedGraphics", false))
    , zeroMappedMemory(config.getOption<bool>("swvk.zeroMappedMemory", false))
    , allowFse(config.getOption<bool>("swvk.allowFse", false))
    , timerPeriod(dakt::max(config.getOption<int32t>("swvk.timerPeriod", 0), 0))
    , tilerMode(config.getOption<Tristate>("swvk.tilerMode", Tristate::kAuto))
    , lowerSinCos(config.getOption<Tristate>("swvk.lowerSinCos", Tristate::kAuto))
    , enableImplicitResolves(config.getOption<bool>("swvk.enableImplicitResolves", true))
    , enableNvRawAccessChains(config.getOption<bool>("swvk.enableNvRawAccessChains", true))
    , enableNvCudaInterop(config.getOption<bool>("swvk.enableNvCudaInterop", true))
    , enablePresentTiming(config.getOption<bool>("swvk.enablePresentTiming", true))
    , enableDescriptorUpdateTemplates(
        config.getOption<bool>("swvk.enableDescriptorUpdateTemplates", false))
    , zeroShaderScratchMemory(config.getOption<bool>("swvk.zeroShaderScratchMemory", false))
    , deviceFilter(config.getOption<dakt::string>("swvk.deviceFilter", ""))
    , enableNgx(config.getOption<Tristate>("d3d9.dlaa", Tristate::kAuto))
    , ngxPath(config.getOption<dakt::string>("swvk.ngxPath", ""))
    , dlaaPreset(readDlaaPreset(config)) {
  // The budget is given in MiB; a negative value means no budget
  constexpr uint32t kMibShift = 20U;

  const auto        Budget    = config.getOption<int32t>("swvk.maxMemoryBudget", 0);
  maxMemoryBudget             = static_cast<VkDeviceSize>(dakt::max(Budget, 0)) << kMibShift;
}

DAKTLIB_END_NAMESPACE_SWVK
