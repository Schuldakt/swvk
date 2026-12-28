/// @file window.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Handles messages of full-screen windows before the application does
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_WINDOW_HXX
#define SWVK_D3D9_WINDOW_HXX

#include <core/config>

#include <com/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief What the window procedure needs from the swap chain that a window belongs to
///
/// Called from the thread of the window, without a lock.
class D3D9WindowOwner {

  public:
    /// @returns Whether the device may move and minimize the window, that is, whether it was
    /// created
    ///          without @c D3DCREATE_NOWINDOWCHANGES
    [[nodiscard]] virtual auto allowsWindowChanges() const -> bool  = 0;

    /// @returns Whether the device has a swap chain for each display of the graphics card
    [[nodiscard]] virtual auto hasOtherHeads() const -> bool        = 0;

    /// @returns Where the window belongs: at the corner of its monitor, as large as the back
    /// buffer. The
    ///          other heads of a device cover their monitor.
    [[nodiscard]] virtual auto getActiveRect() const -> RECT        = 0;

    /// @brief Tells the device that the application gained or lost the focus
    virtual void notifyWindowActivated(HWND window, bool activated) = 0;

  protected:
    D3D9WindowOwner()                                          = default;
    D3D9WindowOwner(const D3D9WindowOwner&)                    = default;
    D3D9WindowOwner(D3D9WindowOwner&&)                         = default;
    auto operator=(const D3D9WindowOwner&) -> D3D9WindowOwner& = default;
    auto operator=(D3D9WindowOwner&&) -> D3D9WindowOwner&      = default;
    /// Nobody deletes a swap chain through this class
    ~D3D9WindowOwner()                                         = default;
};

/// @brief Keeps messages from the application while the device changes a window
///
/// Does nothing if the window is not hooked.
class D3D9WindowMessageFilter {

  public:
    /// @param window The window
    /// @param filter @c false lets messages through again, inside of another filter
    explicit D3D9WindowMessageFilter(HWND window, bool filter = true);

    /// @brief Restores what was set before
    ~D3D9WindowMessageFilter();

    D3D9WindowMessageFilter(const D3D9WindowMessageFilter&)                    = delete;
    D3D9WindowMessageFilter(D3D9WindowMessageFilter&&)                         = delete;
    auto operator=(const D3D9WindowMessageFilter&) -> D3D9WindowMessageFilter& = delete;
    auto operator=(D3D9WindowMessageFilter&&) -> D3D9WindowMessageFilter&      = delete;

  private:
    HWND m_window;
    bool m_filter = false;
};

/// @brief Gives a window its own procedure back
///
/// If somebody else has replaced ours in the meantime, both stay, and ours only passes messages on
/// from then on. Call it again when the other one may be gone.
void resetWindowProc(HWND window);

/// @brief Puts our window procedure in front of the one of a window
/// @param window The window
/// @param owner The swap chain. Has to call @ref resetWindowProc before it goes away.
void hookWindowProc(HWND window, D3D9WindowOwner& owner);

/// @brief Notes that a window has handled that it was activated or deactivated
void setActivateProcessed(HWND window, bool processed);

/// @brief Shows the window of a full-screen device in front
void activateFocusWindow(HWND window);

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_WINDOW_HXX
