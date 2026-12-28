/// @file window.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The window of the demo and its keys
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TOOLS_DEMO_D3D9_WINDOW_WINDOW_HXX
#define SWVK_TOOLS_DEMO_D3D9_WINDOW_WINDOW_HXX

#include <core/config>

#include <utility>

#include <com/include.hxx>
#include <core/flags>
#include <d3d9_window/options.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

/// @brief What the user asked for
enum class Command : uint8t {
  kQuit             = 1U << 0U,
  kToggleVsync      = 1U << 1U,
  kNextSampleCount  = 1U << 2U,
  kToggleHud        = 1U << 3U,
  kToggleBorderless = 1U << 4U,
  kToggleFullscreen = 1U << 5U,
};

/// @brief A resizable window. It stays where it is in memory, because its procedure knows it.
class Window {

  public:
    /// @throws SwvkError if the window cannot be created
    explicit Window(Extent clientSize);
    ~Window();

    Window(const Window&)                                  = delete;
    Window(Window&&)                                       = delete;
    auto               operator=(const Window&) -> Window& = delete;
    auto               operator=(Window&&) -> Window&      = delete;

    [[nodiscard]] auto handle() const noexcept -> HWND { return m_window; }

    /// @brief Handles all waiting messages
    /// @returns What the user asked for since the last call
    [[nodiscard]] auto processMessages() noexcept -> dakt::Flags<Command>;

    /// @returns The size of the client area, zero while the window is minimized
    [[nodiscard]] auto clientSize() const noexcept -> Extent;

    /// @returns Whether the user is moving or resizing the window
    [[nodiscard]] auto isSizing() const noexcept -> bool { return m_sizing; }

    void               setClientSize(Extent size) const noexcept;

    /// @brief Remembers position and style, to restore them after another mode
    void savePlacement() noexcept;
    void restorePlacement() const noexcept;

    /// @brief Covers the monitor without a frame. The display mode stays as it is.
    void coverMonitor() const noexcept;

  private:
    HWND                 m_window = nullptr;
    dakt::Flags<Command> m_commands;
    bool                 m_sizing    = false;
    LONG_PTR             m_style     = 0;
    WINDOWPLACEMENT      m_placement = {};

    static auto CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept
      -> LRESULT;

    /// @returns Whether the message needs nothing else
    auto handleMessage(UINT message, WPARAM wparam, LPARAM lparam) noexcept -> bool;
    auto handleKey(WPARAM key, bool isAltDown) noexcept -> bool;
};

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TOOLS_DEMO_D3D9_WINDOW_WINDOW_HXX
