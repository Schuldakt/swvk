/// @file window.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Handles messages of full-screen windows before the application does
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <bit>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <d3d9/window.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief A window with our procedure
struct HookedWindow {
    HWND window              = nullptr;
    bool unicode             = false;
    bool filter              = false;
    bool activateProcessed   = false;
    bool deactivateProcessed = false;
    /// The procedure that was there before
    WNDPROC proc             = nullptr;
    /// Null if our procedure is only left because somebody else has put another one on top of it.
    /// It then passes all messages on.
    D3D9WindowOwner* owner   = nullptr;
};

/// @brief All windows with our procedure, of which there are rarely more than one
class HookedWindows {

  public:
    /// @returns Guard that holds the lock. The same thread can take it more than once.
    [[nodiscard]] auto lock() -> dakt::unique_lock<RecursiveMutex> {
      return dakt::unique_lock(m_mutex);
    }

    /// @returns The window, or @c nullptr if it is not hooked. Only valid with the lock.
    [[nodiscard]] auto find(HWND window) noexcept -> HookedWindow* {
      const auto Iter = dakt::ranges::find(m_windows, window, &HookedWindow::window);
      return Iter != m_windows.end() ? &*Iter : nullptr;
    }

    void add(const HookedWindow& window) { m_windows.push_back(window); }

    void remove(HWND window) {
      dakt::erase_if(m_windows,
                     [window](const HookedWindow& item) -> bool { return item.window == window; });
    }

    [[nodiscard]] static auto instance() noexcept -> HookedWindows& {
      static HookedWindows windows;
      return windows;
    }

  private:
    RecursiveMutex             m_mutex;
    dakt::vector<HookedWindow> m_windows;
};

/// What our procedure answers to the message of @ref getProbeMessage
constexpr LRESULT kProbeAnswer = 0x5357'564B;

/// @returns A message that asks a window whether our procedure gets its messages
auto getProbeMessage() noexcept -> UINT {
  static const UINT kMessage = ::RegisterWindowMessageW(L"SWVK window procedure");
  return kMessage;
}

auto getWindowProc(HWND window, bool unicode) noexcept -> WNDPROC {
  return dakt::bit_cast<WNDPROC>(unicode ? ::GetWindowLongPtrW(window, GWLP_WNDPROC)
                                         : ::GetWindowLongPtrA(window, GWLP_WNDPROC));
}

/// @returns The previous procedure
auto setWindowProc(HWND window, bool unicode, WNDPROC proc) noexcept -> WNDPROC {
  const auto Value = dakt::bit_cast<LONG_PTR>(proc);

  return dakt::bit_cast<WNDPROC>(unicode ? ::SetWindowLongPtrW(window, GWLP_WNDPROC, Value)
                                         : ::SetWindowLongPtrA(window, GWLP_WNDPROC, Value));
}

/// @brief Puts a window back to its place, or minimizes it
void moveWindow(HWND window, const HookedWindow& hooked, bool activated) {
  const D3D9WindowMessageFilter Filter(window);

  if (activated && !hooked.activateProcessed) {
    // Heroes of Might and Magic V needs this to resume drawing after a focus loss
    const RECT Rect = hooked.owner->getActiveRect();

    // The user only activates one head's window, so restore the others here
    if (hooked.owner->hasOtherHeads() && ::IsIconic(window) != FALSE) {
      ::ShowWindow(window, SW_SHOWNOACTIVATE);
    }

    ::SetWindowPos(window,
                   nullptr,
                   Rect.left,
                   Rect.top,
                   Rect.right - Rect.left,
                   Rect.bottom - Rect.top,
                   SWP_NOACTIVATE | SWP_NOZORDER);
  } else if (!activated && ::IsWindowVisible(window) != FALSE) {
    ::ShowWindow(window, SW_MINIMIZE);
  }
}

void handleActivation(HWND window, const HookedWindow& hooked, bool activated) {
  if (hooked.owner->allowsWindowChanges()) {
    moveWindow(window, hooked, activated);
  }

  if (activated ? !hooked.activateProcessed : !hooked.deactivateProcessed) {
    hooked.owner->notifyWindowActivated(window, activated);
  }

  setActivateProcessed(window, activated);
}

/// @brief Passes a message on to the procedure that was there before
auto callProc(const HookedWindow& hooked, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
  return hooked.unicode ? ::CallWindowProcW(hooked.proc, hooked.window, message, wparam, lparam)
                        : ::CallWindowProcA(hooked.proc, hooked.window, message, wparam, lparam);
}

auto CALLBACK windowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
  if (message == getProbeMessage()) {
    return kProbeAnswer;
  }

  // A copy, because the application gets the message without the lock
  dakt::optional<HookedWindow> hooked;

  {
    HookedWindows&      windows = HookedWindows::instance();
    const auto          Lock    = windows.lock();
    const HookedWindow* pHooked = windows.find(window);

    if (pHooked != nullptr) {
      hooked = *pHooked;
    }
  }

  if (hooked && hooked->proc != nullptr && hooked->owner == nullptr) {
    // The last message of a window. Another one can get the same handle.
    if (message == WM_NCDESTROY) {
      HookedWindows& windows = HookedWindows::instance();
      const auto     Lock    = windows.lock();
      windows.remove(window);
    }

    return callProc(*hooked, message, wparam, lparam);
  }

  // A full-screen window has no frame
  if (message == WM_NCCALCSIZE && wparam == TRUE) {
    return 0;
  }

  if (!hooked || hooked->proc == nullptr || hooked->filter) {
    const bool bUnicode =
      hooked && hooked->proc != nullptr ? hooked->unicode : ::IsWindowUnicode(window) != FALSE;

    return bUnicode ? ::DefWindowProcW(window, message, wparam, lparam)
                    : ::DefWindowProcA(window, message, wparam, lparam);
  }

  if (message == WM_DESTROY) {
    resetWindowProc(window);
  } else if (message == WM_ACTIVATEAPP) {
    handleActivation(window, *hooked, wparam != 0U);
  } else if (message == WM_SIZE) {
    if (hooked->owner->allowsWindowChanges() && ::IsIconic(window) == FALSE) {
      ::PostMessageW(window, WM_ACTIVATEAPP, 1U, LPARAM{::GetCurrentThreadId()});
    }
  }

  return callProc(*hooked, message, wparam, lparam);
}

/// @brief Keeps the library in memory for as long as the process runs
void pinModule() noexcept {
  HMODULE Module = nullptr;
  ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       dakt::bit_cast<LPCWSTR>(dakt::bit_cast<LONG_PTR>(&windowProc)),
                       &Module);
}

} // namespace

D3D9WindowMessageFilter::D3D9WindowMessageFilter(HWND window, bool filter)
    : m_window(window) {
  HookedWindows& windows = HookedWindows::instance();
  const auto     Lock    = windows.lock();

  if (HookedWindow* pHooked = windows.find(m_window);
      pHooked != nullptr && pHooked->owner != nullptr) {
    m_filter = dakt::exchange(pHooked->filter, filter);
  }
}

D3D9WindowMessageFilter::~D3D9WindowMessageFilter() {
  HookedWindows& windows = HookedWindows::instance();
  const auto     Lock    = windows.lock();

  if (HookedWindow* pHooked = windows.find(m_window);
      pHooked != nullptr && pHooked->owner != nullptr) {
    pHooked->filter = m_filter;
  }
}

void resetWindowProc(HWND window) {
  HookedWindows& windows = HookedWindows::instance();
  const auto     Lock    = windows.lock();
  HookedWindow*  pHooked = windows.find(window);

  if (pHooked == nullptr) {
    return;
  }

  // The graphics driver of Nvidia replaces the procedure when it creates a surface. It calls ours,
  // so ours has to go on calling the one of the application. Upstream forgets that one.
  if (getWindowProc(window, pHooked->unicode) != &windowProc && ::IsWindow(window) != FALSE) {
    pHooked->owner  = nullptr;
    pHooked->filter = false;
    pinModule();
    return;
  }

  setWindowProc(window, pHooked->unicode, pHooked->proc);
  windows.remove(window);
}

void hookWindowProc(HWND window, D3D9WindowOwner& owner) {
  resetWindowProc(window);

  HookedWindows& windows = HookedWindows::instance();

  // Without the lock, because the window may belong to another thread. If our procedure is still
  // there, below another one, it must not be put on top as well: the two would call each other
  // forever.
  const bool bInstalled  = ::SendMessageW(window, getProbeMessage(), 0U, 0) == kProbeAnswer;
  const auto Lock        = windows.lock();

  if (HookedWindow* pHooked = windows.find(window); pHooked != nullptr && bInstalled) {
    pHooked->owner               = &owner;
    pHooked->activateProcessed   = false;
    pHooked->deactivateProcessed = false;
    return;
  }

  windows.remove(window);

  const bool bUnicode = ::IsWindowUnicode(window) != FALSE;

  windows.add({
   .window  = window,
   .unicode = bUnicode,
   .proc    = setWindowProc(window, bUnicode, &windowProc),
   .owner   = &owner,
  });
}

void setActivateProcessed(HWND window, bool processed) {
  HookedWindows& windows = HookedWindows::instance();
  const auto     Lock    = windows.lock();

  if (HookedWindow* pHooked = windows.find(window); pHooked != nullptr) {
    pHooked->activateProcessed   = processed;
    pHooked->deactivateProcessed = !processed;
  }
}

void activateFocusWindow(HWND window) {
  ::SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE);
}

DAKTLIB_END_NAMESPACE_SWVK
