/// @file options.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Command line of the demo
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <charconv>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>

#include <d3d9_window/options.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

constexpr dakt::string_view kHelp = R"(swvk_d3d9_demo [options]

  --size WxH            size of the client area (1280x720)
  --msaa N              samples: 0, 2, 4 or 8 (4)
  --vsync               start with vertical synchronization
  --frames N            end after N frames; the animation then depends on the frame number only.
                        The exit code is 1 if any call failed.
  --reset-every N       reset the device to another size and sample count every N frames
  --screenshot F.bmp    save the back buffer of the last frame (with --frames)
  --window-shot F.bmp   save what the window shows after the last frame (with --frames)
  --dll PATH            load this d3d9.dll instead of the one that was built with the demo
  --system-d3d9         load Microsoft's d3d9.dll of the system

Keys: V vertical synchronization, M samples (0, 2, 4, 8), H SWVK's HUD, B borderless window,
F11 or Alt+Enter exclusive full screen, Esc quit. The window can be resized.
)";

namespace {

[[nodiscard]] auto parseNumber(dakt::string_view text, uint32t& number) -> bool {
  const dakt::span<const char> Text(text);
  const auto                   Result =
    dakt::from_chars(dakt::to_address(Text.begin()), dakt::to_address(Text.end()), number);
  return Result.ec == dakt::errc() && Result.ptr == dakt::to_address(Text.end());
}

[[nodiscard]] auto parseSize(dakt::string_view text, Extent& size) -> bool {
  const usize Separator = text.find('x');

  return Separator
         != dakt::string_view::npos
         && parseNumber(text.substr(0U, Separator), size.width)
         && parseNumber(text.substr(Separator + 1U), size.height)
         && size.width
         != 0U
         && size.height
         != 0U;
}

/// @returns Whether @p name is an option without a value
[[nodiscard]] auto parseSwitch(dakt::string_view name, Options& options) -> bool {
  if (name == "--vsync") {
    options.useVsync = true;
  } else if (name == "--system-d3d9") {
    options.useSystemD3D9 = true;
  } else {
    return false;
  }

  return true;
}

/// @returns Whether @p name is an option and @p value a value for it
[[nodiscard]] auto parseValue(dakt::string_view name, dakt::string_view value, Options& options)
  -> bool {
  if (name == "--size") {
    return parseSize(value, options.size);
  }
  if (name == "--msaa") {
    return parseNumber(value, options.samples);
  }
  if (name == "--frames") {
    return parseNumber(value, options.frames);
  }
  if (name == "--reset-every") {
    return parseNumber(value, options.resetEvery);
  }
  if (name == "--screenshot") {
    options.screenshot = value;
  } else if (name == "--window-shot") {
    options.windowShot = value;
  } else if (name == "--dll") {
    options.dll = value;
  } else {
    return false;
  }

  return !value.empty();
}

} // namespace

auto parseOptions(dakt::span<const char* const> arguments) -> dakt::optional<Options> {
  Options options;

  for (usize i = 0U; i < arguments.size(); i++) {
    const dakt::string_view Name = arguments[i];

    if (parseSwitch(Name, options)) {
      continue;
    }

    i += 1U;

    if (i == arguments.size() || !parseValue(Name, arguments[i], options)) {
      return dakt::nullopt;
    }
  }

  return options;
}

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK
