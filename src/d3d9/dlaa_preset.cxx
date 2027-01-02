/// @file dlaa_preset.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Which model of DLAA belongs to the anti-aliasing setting of the game
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <format>
#include <optional>
#include <string>

#include <d3d9/dlaa_preset.hxx>
#include <swtor-vk/options.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// For "Medium" in the menu
constexpr SwvkNgxPreset kMediumPreset = SwvkNgxPreset::kK;
/// For "High" and "Very High", which only differ in FXAA
constexpr SwvkNgxPreset kHighPreset   = SwvkNgxPreset::kM;

/// Samples from "High" on
constexpr uint32t kHighSamples        = 4U;

} // namespace

auto selectDlaaPreset(const DlaaGameSetting& setting, SwvkNgxPreset option) noexcept
  -> dakt::optional<SwvkNgxPreset> {
  if (setting.samples <= 1U && !setting.hasFxaa) {
    return dakt::nullopt;
  }

  if (option != SwvkNgxPreset::kDefault) {
    return option;
  }

  return setting.samples < kHighSamples ? kMediumPreset : kHighPreset;
}

auto describe(const DlaaGameSetting& setting) -> dakt::string {
  if (setting.samples <= 1U) {
    return setting.hasFxaa ? "FXAA" : "no anti-aliasing";
  }

  return dakt::format("{}x{}", setting.samples, setting.hasFxaa ? " + FXAA" : "");
}

void DlaaSettingTracker::reset(uint32t samples) noexcept {
  m_setting.samples = samples;
  m_is_known        = false;
  m_has_pass        = false;
  m_has_fxaa        = false;
}

void DlaaSettingTracker::addPass(bool hasFxaa) noexcept {
  m_has_pass = true;
  m_has_fxaa = m_has_fxaa || hasFxaa;
}

auto DlaaSettingTracker::endFrame() noexcept -> bool {
  // Later on, only FXAA itself is evidence: its pass may be missing in a frame
  const bool bTells   = m_has_fxaa || (m_has_pass && !m_is_known);
  const bool bChanged = bTells && m_has_fxaa != m_setting.hasFxaa;

  if (bTells) {
    m_setting.hasFxaa = m_has_fxaa;
    m_is_known        = true;
  }

  m_has_pass = false;
  m_has_fxaa = false;
  return bChanged;
}

DAKTLIB_END_NAMESPACE_SWVK
