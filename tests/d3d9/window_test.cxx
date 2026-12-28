/// @file window_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the window procedure of full-screen devices on hidden windows
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <d3d9/window.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <util/error.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

/// What the procedure of the application got
auto received() -> dakt::vector<UINT>& {
  static dakt::vector<UINT> messages;
  return messages;
}

/// @brief What the application's procedure answers to this message
constexpr UINT    kMessage = WM_APP + 1U;
constexpr LRESULT kAnswer  = 1'234;

auto CALLBACK applicationProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
  received().push_back(message);
  return message == kMessage ? kAnswer : ::DefWindowProcW(window, message, wparam, lparam);
}

auto gotMessage(UINT message) -> bool {
  return dakt::ranges::contains(received(), message);
}

/// @brief A hidden window of the application
class TestWindow {

  public:
    explicit TestWindow(bool unicode = true) {
      constexpr int kSize = 100;

      if (unicode) {
        m_window = ::CreateWindowExW(
          0U, L"STATIC", L"", WS_POPUP, 0, 0, kSize, kSize, nullptr, nullptr, nullptr, nullptr);
      } else {
        m_window = ::CreateWindowExA(
          0U, "STATIC", "", WS_POPUP, 0, 0, kSize, kSize, nullptr, nullptr, nullptr, nullptr);
      }

      if (m_window == nullptr) {
        throw SwvkError("Failed to create a window");
      }

      setProc(&applicationProc);
      received().clear();
    }

    ~TestWindow() { destroy(); }

    TestWindow(const TestWindow&)                                  = delete;
    TestWindow(TestWindow&&)                                       = delete;
    auto               operator=(const TestWindow&) -> TestWindow& = delete;
    auto               operator=(TestWindow&&) -> TestWindow&      = delete;

    [[nodiscard]] auto handle() const noexcept -> HWND { return m_window; }

    void               destroy() {
      if (m_window != nullptr) {
        ::DestroyWindow(m_window);
        m_window = nullptr;
      }
    }

    void setProc(WNDPROC proc) const noexcept {
      ::SetWindowLongPtrW(m_window, GWLP_WNDPROC, dakt::bit_cast<LONG_PTR>(proc));
    }

    /// @returns Whether the window has the given procedure. Only for a Unicode one.
    [[nodiscard]] auto hasProc(WNDPROC proc) const noexcept -> bool {
      return ::GetWindowLongPtrW(m_window, GWLP_WNDPROC) == dakt::bit_cast<LONG_PTR>(proc);
    }

    /// @returns The answer of the window
    [[nodiscard]] auto ask(UINT message, WPARAM wparam = 0U) const noexcept -> LRESULT {
      return ::SendMessageW(m_window, message, wparam, 0);
    }

    void send(UINT message, WPARAM wparam = 0U) const noexcept {
      ::SendMessageW(m_window, message, wparam, 0);
    }

    [[nodiscard]] auto rect() const noexcept -> RECT {
      RECT result = {};
      ::GetWindowRect(m_window, &result);
      return result;
    }

  private:
    HWND m_window = nullptr;
};

/// @brief Stands in for the swap chain
class Owner final : public D3D9WindowOwner {

  public:
    bool allowChanges = true;
    bool otherHeads   = false;
    RECT rect         = {.left = 10, .top = 20, .right = 310, .bottom = 220};
    /// What the device was told
    dakt::vector<bool> notifications;

    [[nodiscard]] auto allowsWindowChanges() const -> bool override { return allowChanges; }
    [[nodiscard]] auto hasOtherHeads() const -> bool override { return otherHeads; }
    [[nodiscard]] auto getActiveRect() const -> RECT override { return rect; }

    void               notifyWindowActivated(HWND /*window*/, bool activated) override {
      notifications.push_back(activated);
    }
};

auto equals(const RECT& a, const RECT& b) -> bool {
  return ::EqualRect(&a, &b) != FALSE;
}

void checkHook(test::Checker& checker) {
  const TestWindow Window;
  Owner            owner;

  hookWindowProc(Window.handle(), owner);
  checker.check(!Window.hasProc(&applicationProc), "the window has another procedure");
  checker.check(Window.ask(kMessage) == kAnswer && gotMessage(kMessage),
                "messages still reach the application");
  checker.check(Window.ask(WM_NCCALCSIZE, TRUE) == 0 && !gotMessage(WM_NCCALCSIZE),
                "a full-screen window has no frame");

  // Once more, as with every Reset
  hookWindowProc(Window.handle(), owner);
  checker.check(Window.ask(kMessage) == kAnswer, "hooked twice");

  resetWindowProc(Window.handle());
  checker.check(Window.hasProc(&applicationProc), "the procedure is back");
  resetWindowProc(Window.handle());
  checker.check(Window.hasProc(&applicationProc), "nothing to restore");
}

/// @brief The other one that changes the procedure of a window
struct Foreign {
    /// The procedure that was there before
    WNDPROC                   below = nullptr;

    [[nodiscard]] static auto instance() noexcept -> Foreign& {
      static Foreign foreign;
      return foreign;
    }
};

/// @brief Stands in for the graphics driver, which puts a procedure of its own on top
auto CALLBACK foreignProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
  return ::CallWindowProcW(Foreign::instance().below, window, message, wparam, lparam);
}

void installForeign(const TestWindow& window) {
  Foreign::instance().below =
    dakt::bit_cast<WNDPROC>(::GetWindowLongPtrW(window.handle(), GWLP_WNDPROC));
  window.setProc(&foreignProc);
}

void checkForeignHook(test::Checker& checker) {
  constexpr int    kRounds = 3;

  const TestWindow Window;
  Owner            owner;

  hookWindowProc(Window.handle(), owner);
  installForeign(Window);

  // Full screen mode is left and entered again several times
  for (int i = 0; i < kRounds; i++) {
    owner.notifications.clear();
    Window.send(WM_ACTIVATEAPP, TRUE);
    checker.check(owner.notifications.size() == 1U && Window.ask(kMessage) == kAnswer,
                  "ours is called by the other one");

    resetWindowProc(Window.handle());
    checker.check(Window.hasProc(&foreignProc), "the procedure of somebody else stays");

    received().clear();
    Window.send(WM_ACTIVATEAPP, FALSE);
    Window.send(WM_NCCALCSIZE, TRUE);
    checker.check(Window.ask(kMessage) == kAnswer, "the application gets its messages");
    checker.check(
      gotMessage(WM_ACTIVATEAPP) && gotMessage(WM_NCCALCSIZE) && owner.notifications.size() == 1U,
      "all of them, and nobody else");

    {
      const D3D9WindowMessageFilter Filter(Window.handle());
      checker.check(Window.ask(kMessage) == kAnswer, "no filter for such a window");
    }

    hookWindowProc(Window.handle(), owner);
    checker.check(Window.hasProc(&foreignProc) && Window.ask(kMessage) == kAnswer,
                  "ours is not put on top as well");
  }

  // The other one goes away
  resetWindowProc(Window.handle());
  Window.setProc(Foreign::instance().below);
  resetWindowProc(Window.handle());
  checker.check(Window.hasProc(&applicationProc), "now ours can go as well");

  // Somebody replaces ours without calling it
  hookWindowProc(Window.handle(), owner);
  Window.setProc(&applicationProc);
  resetWindowProc(Window.handle());
  owner.notifications.clear();
  hookWindowProc(Window.handle(), owner);
  Window.send(WM_ACTIVATEAPP, TRUE);
  checker.check(owner.notifications.size() == 1U && Window.ask(kMessage) == kAnswer,
                "ours is installed again");
  resetWindowProc(Window.handle());
}

/// @brief A window that is destroyed with both procedures
void checkForeignDestroy(test::Checker& checker) {
  TestWindow window;
  Owner      owner;
  const HWND Handle = window.handle();

  hookWindowProc(Handle, owner);
  installForeign(window);
  window.destroy();
  checker.check(gotMessage(WM_DESTROY) && gotMessage(WM_NCDESTROY), "the application gets both");
  resetWindowProc(Handle);
  checker.check(owner.notifications.empty(), "nothing is left");
}

void checkAnsi(test::Checker& checker) {
  const TestWindow Window(false);
  Owner            owner;

  ::SetWindowLongPtrA(Window.handle(), GWLP_WNDPROC, dakt::bit_cast<LONG_PTR>(&applicationProc));
  checker.check(::IsWindowUnicode(Window.handle()) == FALSE, "the window is an ANSI one");

  hookWindowProc(Window.handle(), owner);
  checker.check(::IsWindowUnicode(Window.handle()) == FALSE, "it still is with our procedure");
  checker.check(Window.ask(kMessage) == kAnswer, "messages reach the application");

  resetWindowProc(Window.handle());
  checker.check(::GetWindowLongPtrA(Window.handle(), GWLP_WNDPROC)
                  == dakt::bit_cast<LONG_PTR>(&applicationProc),
                "the procedure is back");
}

void checkFilter(test::Checker& checker) {
  const TestWindow Window;
  Owner            owner;
  hookWindowProc(Window.handle(), owner);

  {
    const D3D9WindowMessageFilter Filter(Window.handle());
    checker.check(Window.ask(kMessage) == 0 && !gotMessage(kMessage), "filtered");

    {
      const D3D9WindowMessageFilter Inner(Window.handle(), false);
      checker.check(Window.ask(kMessage) == kAnswer, "not filtered inside");
    }

    checker.check(Window.ask(kMessage) == 0, "filtered again");
    checker.check(Window.ask(WM_ACTIVATEAPP, TRUE) == 0 && owner.notifications.empty(),
                  "the device does not see messages that it causes");
  }

  checker.check(Window.ask(kMessage) == kAnswer, "not filtered anymore");
  resetWindowProc(Window.handle());

  // Upstream reads past the end of its map here
  const D3D9WindowMessageFilter Filter(Window.handle());
  checker.check(Window.ask(kMessage) == kAnswer, "no filter for other windows");
}

void checkActivation(test::Checker& checker) {
  const TestWindow Window;
  Owner            owner;
  hookWindowProc(Window.handle(), owner);

  Window.send(WM_ACTIVATEAPP, TRUE);
  checker.check(equals(Window.rect(), owner.rect), "the window is put to its place");
  checker.check(owner.notifications == dakt::vector<bool>{true}, "the device was told");
  checker.check(gotMessage(WM_ACTIVATEAPP) && !gotMessage(WM_WINDOWPOSCHANGED),
                "the application only sees the activation");

  // The size that our own change posted is not a second activation
  const RECT First  = owner.rect;
  owner.rect.right += 1;
  Window.send(WM_ACTIVATEAPP, TRUE);
  checker.check(equals(Window.rect(), First) && owner.notifications.size() == 1U,
                "only the first activation counts");

  Window.send(WM_ACTIVATEAPP, FALSE);
  Window.send(WM_ACTIVATEAPP, FALSE);
  checker.check(owner.notifications == dakt::vector<bool>{true, false}, "deactivated once");
  checker.check(::IsIconic(Window.handle()) == FALSE, "a hidden window is not minimized");

  Window.send(WM_ACTIVATEAPP, TRUE);
  checker.check(equals(Window.rect(), owner.rect) && owner.notifications.size() == 3U,
                "activated again");

  setActivateProcessed(Window.handle(), false);
  Window.send(WM_ACTIVATEAPP, FALSE);
  checker.check(owner.notifications.size() == 3U, "already handled by the swap chain");

  resetWindowProc(Window.handle());
  Window.send(WM_ACTIVATEAPP, TRUE);
  checker.check(owner.notifications.size() == 3U, "not told without a hook");
}

void checkNoWindowChanges(test::Checker& checker) {
  const TestWindow Window;
  Owner            owner;
  owner.allowChanges = false;
  hookWindowProc(Window.handle(), owner);

  const RECT Before = Window.rect();
  Window.send(WM_ACTIVATEAPP, TRUE);
  checker.check(equals(Window.rect(), Before) && owner.notifications.size() == 1U,
                "the device was told, but the window stays");

  Window.send(WM_SIZE);
  MSG message = {};
  checker.check(::PeekMessageW(&message, Window.handle(), WM_ACTIVATEAPP, WM_ACTIVATEAPP, PM_REMOVE)
                  == FALSE,
                "nothing posted for a new size");

  resetWindowProc(Window.handle());
}

void checkSize(test::Checker& checker) {
  const TestWindow Window;
  Owner            owner;
  hookWindowProc(Window.handle(), owner);

  Window.send(WM_SIZE);

  MSG message = {};
  checker.check(::PeekMessageW(&message, Window.handle(), WM_ACTIVATEAPP, WM_ACTIVATEAPP, PM_REMOVE)
                  != FALSE
                  && message.wParam
                  == 1U
                  && message.lParam
                  == LPARAM{::GetCurrentThreadId()},
                "a new size is followed by an activation");
  checker.check(gotMessage(WM_SIZE), "the application gets the size");

  resetWindowProc(Window.handle());
}

void checkDestroy(test::Checker& checker) {
  TestWindow window;
  Owner      owner;
  const HWND Handle = window.handle();

  hookWindowProc(Handle, owner);
  window.destroy();
  checker.check(gotMessage(WM_DESTROY), "the application gets the last message");
  checker.check(gotMessage(WM_NCDESTROY), "and the ones after it, without our procedure");

  // Without an entry, these do nothing
  setActivateProcessed(Handle, true);
  resetWindowProc(Handle);
}

void checkFocusWindow(test::Checker& checker) {
  const TestWindow Window;
  const RECT       Before = Window.rect();
  activateFocusWindow(Window.handle());
  checker.check(equals(Window.rect(), Before), "size and position stay");
}

auto run() -> int {
  test::Checker checker;

  checkHook(checker);
  checkForeignHook(checker);
  checkForeignDestroy(checker);
  checkAnsi(checker);
  checkFilter(checker);
  checkActivation(checker);
  checkNoWindowChanges(checker);
  checkSize(checker);
  checkDestroy(checker);
  checkFocusWindow(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
