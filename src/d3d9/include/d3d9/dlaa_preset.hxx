/// @file dlaa_preset.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Which model of DLAA belongs to the anti-aliasing setting of the game
/// @version 0.1
/// @date 2026-12-28

#ifndef SWVK_D3D9_DLAA_PRESET_HXX
#define SWVK_D3D9_DLAA_PRESET_HXX

#include <core/config>

#include <optional>
#include <string>

#include <swtor-vk/options.hxx>

// Knows nothing of the device, so that tests can play settings to it. What the levels of the menu
// ask for, and how that was found out, is in docs/DLAA_HANDOFF.md, "The game's menu selects the
// model".

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief What the calls of the game tell about its anti-aliasing
struct DlaaGameSetting {
    /// Samples of the back buffer that the game asks for, 1 for no multisampling
    uint32t samples                      = 1U;
    /// Whether the last pass over the whole picture blurs edges with FXAA
    bool                         hasFxaa = false;

    [[nodiscard]] constexpr auto operator==(const DlaaGameSetting&) const noexcept
      -> bool = default;
};

/// @brief Chooses the model for a setting of the game
///
/// This is the place to change which level of the menu gets which model.
/// @param setting What the game asks for
/// @param option The model from the options, @ref SwvkNgxPreset::kDefault for the one of the level
/// @returns The model, or nothing if the game wants no anti-aliasing at all
[[nodiscard]] auto selectDlaaPreset(const DlaaGameSetting& setting, SwvkNgxPreset option) noexcept
  -> dakt::optional<SwvkNgxPreset>;

/// @returns A setting for the log, such as "4x + FXAA"
[[nodiscard]] auto describe(const DlaaGameSetting& setting) -> dakt::string;

/// @brief Finds out the setting of the game from its calls
///
/// The game calls @c Reset for every change of an option. That tells the number of samples, but
/// FXAA only shows in the first frame after it: it is a part of the shader of the last pass. Until
/// then, what was true before the reset counts, since most resets are for something else.
class DlaaSettingTracker {

  public:
    /// @brief Notes that the back buffer is created
    /// @param samples Number of samples that the game asks for
    void reset(uint32t samples) noexcept;

    /// @brief Notes a pass over the whole picture into the back buffer
    /// @param hasFxaa Whether its shader has FXAA
    void addPass(bool hasFxaa) noexcept;

    /// @brief Ends the frame
    /// @returns Whether the setting is another one now
    ///
    /// Happens at most twice after a reset, whatever the game draws, because a change is expensive.
    [[nodiscard]] auto endFrame() noexcept -> bool;

    [[nodiscard]] auto setting() const noexcept -> const DlaaGameSetting& { return m_setting; }

  private:
    DlaaGameSetting m_setting;
    /// Whether a frame since the last reset has told about FXAA
    bool m_is_known = false;
    /// About the current frame
    bool m_has_pass = false;
    bool m_has_fxaa = false;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DLAA_PRESET_HXX
