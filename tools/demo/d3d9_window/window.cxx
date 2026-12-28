/// @file window.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The window of the demo and its keys
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <bit>
#include <utility>

#include <com/include.hxx>
#include <core/flags>
#include <d3d9_window/options.hxx>
#include <d3d9_window/window.hxx>
#include <util/error.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

namespace {

constexpr DWORD kStyle     = WS_OVERLAPPEDWINDOW;
constexpr auto* kClassName = L"SwvkD3D9Demo";

/// @returns The size of a window with this client area
[[nodiscard]] auto getOuterSize(Extent size) noexcept -> SIZE {
  RECT rect = {.left   = 0,
               .top    = 0,
               .right  = static_cast<LONG>(size.width),
               .bottom = static_cast<LONG>(size.height)};
  ::AdjustWindowRectEx(&rect, kStyle, FALSE, 0U);
  return {.cx = rect.right - rect.left, .cy = rect.bottom - rect.top};
}

} // namespace

Window::Window(Extent clientSize) {
  // IDC_ARROW, whose macro casts
  constexpr uintptrt kArrow = 32'512U;

  WNDCLASSEXW        info   = {};
  info.cbSize               = sizeof(info);
  info.lpfnWndProc          = &procedure;
  info.hInstance            = ::GetModuleHandleW(nullptr);
  info.hCursor              = ::LoadCursorW(nullptr, dakt::bit_cast<const wchar_t*>(kArrow));
  info.lpszClassName        = kClassName;
  ::RegisterClassExW(&info);

  const SIZE Outer = getOuterSize(clientSize);

  m_window         = ::CreateWindowExW(0U,
                                       kClassName,
                                       L"SWVK Direct3D 9 demo",
                                       kStyle,
                                       CW_USEDEFAULT,
                                       CW_USEDEFAULT,
                                       Outer.cx,
                                       Outer.cy,
                                       nullptr,
                                       nullptr,
                                       info.hInstance,
                                       nullptr);

  if (m_window == nullptr) {
    throw SwvkError("Failed to create the window");
  }

  ::SetWindowLongPtrW(m_window, GWLP_USERDATA, dakt::bit_cast<LONG_PTR>(this));
  ::ShowWindow(m_window, SW_SHOWNORMAL);
}

Window::~Window() {
  ::SetWindowLongPtrW(m_window, GWLP_USERDATA, 0);
  ::DestroyWindow(m_window);
}

auto Window::processMessages() noexcept -> dakt::Flags<Command> {
  MSG message = {};

  while (::PeekMessageW(&message, nullptr, 0U, 0U, PM_REMOVE) != FALSE) {
    ::TranslateMessage(&message);
    ::DispatchMessageW(&message);
  }

  return dakt::exchange(m_commands, {});
}

auto Window::clientSize() const noexcept -> Extent {
  RECT rect = {};

  if (::IsIconic(m_window) != FALSE || ::GetClientRect(m_window, &rect) == FALSE) {
    return {};
  }

  return {.width = static_cast<uint32t>(rect.right), .height = static_cast<uint32t>(rect.bottom)};
}

void Window::setClientSize(Extent size) const noexcept {
  const SIZE Outer = getOuterSize(size);
  ::SetWindowPos(
    m_window, nullptr, 0, 0, Outer.cx, Outer.cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void Window::savePlacement() noexcept {
  m_placement.length = sizeof(m_placement);
  ::GetWindowPlacement(m_window, &m_placement);
  m_style = ::GetWindowLongPtrW(m_window, GWL_STYLE);
}

void Window::restorePlacement() const noexcept {
  ::SetWindowLongPtrW(m_window, GWL_STYLE, m_style);
  ::SetWindowPlacement(m_window, &m_placement);
  // Applies the style, and takes back a place above all others
  ::SetWindowPos(m_window,
                 HWND_NOTOPMOST,
                 0,
                 0,
                 0,
                 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOACTIVATE);
}

void Window::coverMonitor() const noexcept {
  MONITORINFO info = {};
  info.cbSize      = sizeof(info);
  ::GetMonitorInfoW(::MonitorFromWindow(m_window, MONITOR_DEFAULTTONEAREST), &info);

  ::SetWindowLongPtrW(m_window, GWL_STYLE, LONG_PTR{WS_POPUP | WS_VISIBLE});
  ::SetWindowPos(m_window,
                 nullptr,
                 info.rcMonitor.left,
                 info.rcMonitor.top,
                 info.rcMonitor.right - info.rcMonitor.left,
                 info.rcMonitor.bottom - info.rcMonitor.top,
                 SWP_NOZORDER | SWP_FRAMECHANGED);
}

auto CALLBACK Window::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept
  -> LRESULT {
  auto* pSelf = dakt::bit_cast<Window*>(::GetWindowLongPtrW(window, GWLP_USERDATA));

  if (pSelf != nullptr && pSelf->handleMessage(message, wparam, lparam)) {
    return 0;
  }

  return ::DefWindowProcW(window, message, wparam, lparam);
}

auto Window::handleMessage(UINT message, WPARAM wparam, LPARAM lparam) noexcept -> bool {
  constexpr LPARAM kWasDown = LPARAM{1} << 30U;
  constexpr LPARAM kAltDown = LPARAM{1} << 29U;

  switch (message) {
    case WM_CLOSE        : m_commands.set(Command::kQuit); return true;
    case WM_ENTERSIZEMOVE: m_sizing = true; return true;
    case WM_EXITSIZEMOVE : m_sizing = false; return true;
    case WM_ERASEBKGND   : return true;
    // Alt+Enter would beep
    case WM_SYSCHAR      : return wparam == VK_RETURN;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
      return (lparam & kWasDown) == 0 && handleKey(wparam, (lparam & kAltDown) != 0);
    default: return false;
  }
}

auto Window::handleKey(WPARAM key, bool isAltDown) noexcept -> bool {
  switch (key) {
    case VK_ESCAPE: m_commands.set(Command::kQuit); return true;
    case VK_F11   : m_commands.set(Command::kToggleFullscreen); return true;
    case VK_RETURN:
      if (isAltDown) {
        m_commands.set(Command::kToggleFullscreen);
      }
      return isAltDown;
    case 'V': m_commands.set(Command::kToggleVsync); return true;
    case 'M': m_commands.set(Command::kNextSampleCount); return true;
    case 'H': m_commands.set(Command::kToggleHud); return true;
    case 'B': m_commands.set(Command::kToggleBorderless); return true;
    default : return false;
  }
}

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK
