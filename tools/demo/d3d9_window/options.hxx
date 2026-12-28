/// @file options.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Command line of the demo
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TOOLS_DEMO_D3D9_WINDOW_OPTIONS_HXX
#define SWVK_TOOLS_DEMO_D3D9_WINDOW_OPTIONS_HXX

#include <core/config>

#include <filesystem>
#include <optional>
#include <span>
#include <string_view>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

/// @brief Size in pixels
struct Extent {
    uint32t            width                                            = 0U;
    uint32t            height                                           = 0U;

    [[nodiscard]] auto operator==(const Extent&) const noexcept -> bool = default;
};

struct Options {
    static constexpr Extent kDefaultSize = {.width = 1'280U, .height = 720U};

    Extent                  size         = kDefaultSize;
    uint32t                 samples      = 4U;
    /// Number of frames until the demo ends by itself, 0 for no end
    uint32t frames                       = 0U;
    /// Every how many frames the device is reset to other parameters, 0 for never
    uint32t resetEvery                   = 0U;
    bool    useVsync                     = false;
    bool    useSystemD3D9                = false;
    /// The DLL to load instead of the one that was built with the demo
    dakt::filesystem::path dll           = {};
    /// Where to save the back buffer of the last frame
    dakt::filesystem::path screenshot    = {};
    /// Where to save what the window shows after the last frame
    dakt::filesystem::path windowShot    = {};
};

/// The command line and the keys
extern const dakt::string_view kHelp;

/// @param arguments The command line without the name of the program
/// @returns Nothing if the command line is wrong or asks for help
[[nodiscard]] auto parseOptions(dakt::span<const char* const> arguments) -> dakt::optional<Options>;

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TOOLS_DEMO_D3D9_WINDOW_OPTIONS_HXX
