/// @file hidden_window.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief A window that is never shown, for tests that present to one
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TESTS_SUPPORT_HIDDEN_WINDOW_HXX
#define SWVK_TESTS_SUPPORT_HIDDEN_WINDOW_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <iostream>
#include <string>
#include <string_view>

#include <com/include.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test {

/// @brief A window without a frame that is never shown
class HiddenWindow {

  public:
    explicit HiddenWindow(VkExtent2D extent)
        : m_window(::CreateWindowExW(0U,
                                     L"STATIC",
                                     L"SWVK test",
                                     WS_POPUP,
                                     0,
                                     0,
                                     static_cast<int>(extent.width),
                                     static_cast<int>(extent.height),
                                     nullptr,
                                     nullptr,
                                     ::GetModuleHandleW(nullptr),
                                     nullptr)) {
      if (m_window == nullptr) {
        throw SwvkError("Failed to create a window");
      }
    }

    ~HiddenWindow() { ::DestroyWindow(m_window); }

    HiddenWindow(const HiddenWindow&)                                  = delete;
    HiddenWindow(HiddenWindow&&)                                       = delete;
    auto               operator=(const HiddenWindow&) -> HiddenWindow& = delete;
    auto               operator=(HiddenWindow&&) -> HiddenWindow&      = delete;

    [[nodiscard]] auto handle() const noexcept -> HWND { return m_window; }

    void               resize(VkExtent2D extent) const noexcept {
      ::SetWindowPos(m_window,
                     nullptr,
                     0,
                     0,
                     static_cast<int>(extent.width),
                     static_cast<int>(extent.height),
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
      processMessages();
    }

    /// @brief Handles the messages of the window, as every application has to
    static void processMessages() noexcept {
      MSG message = {};

      while (::PeekMessageW(&message, nullptr, 0U, 0U, PM_REMOVE) != 0) {
        ::DispatchMessageW(&message);
      }
    }

  private:
    HWND m_window = nullptr;
};

/// @returns Whether a message is a known mistake of the validation layer
///
/// The same as in tests/real/presenter_real_test.cxx, which explains it: layers up to at least SDK
/// 1.4.350 do not know that waiting for a present may overlap acquiring and presenting.
[[nodiscard]] inline auto isPresentWaitMessage(dakt::string_view message) -> bool {
  constexpr auto kFunctions = dakt::to_array<dakt::string_view>({
   "vkAcquireNextImageKHR():",
   "vkQueuePresentKHR():",
   "vkWaitForPresentKHR():",
   "vkWaitForPresent2KHR():",
  });

  return message.starts_with("UNASSIGNED-Threading-MultipleThreads")
         && message.contains("VkSwapchainKHR")
         && dakt::ranges::any_of(kFunctions, [message](dakt::string_view name) -> bool {
              return message.contains(name);
            });
}

/// @brief Checks the messages of the validation layer except for that mistake
inline void checkPresentMessages(Checker& checker, real::RealDevice& real) {
  usize ignored = 0U;

  for (const dakt::string& message : real.takeMessages()) {
    if (isPresentWaitMessage(message)) {
      ignored += 1U;
    } else {
      real::totals().messages += 1U;
      dakt::cerr << "validation message: " << message << '\n';
      checker.check(false, "no validation messages");
    }
  }

  if (ignored != 0U) {
    dakt::cout << "  ignored " << ignored << " threading messages about waiting for a present\n";
  }
}

} // namespace test

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_HIDDEN_WINDOW_HXX
