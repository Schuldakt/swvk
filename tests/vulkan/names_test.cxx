/// @file names_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the text output of Vulkan enumerations and structures
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <sstream>
#include <string>

#include <support/check.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operators, used through a template)

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns What the stream operator writes for @p value
template <typename T> auto text(T value) -> dakt::string {
  dakt::ostringstream stream;
  stream << value;
  return stream.str();
}

auto run() -> int {
  constexpr int32t kUnknown = 0x7FFF0000;

  test::Checker    checker;

  checker.check(text(VK_SUCCESS) == "VK_SUCCESS", "VkResult");
  checker.check(text(VK_ERROR_DEVICE_LOST) == "VK_ERROR_DEVICE_LOST", "negative VkResult");
  checker.check(text(VK_FORMAT_R8G8B8A8_UNORM) == "VK_FORMAT_R8G8B8A8_UNORM", "VkFormat");
  checker.check(text(VK_FORMAT_BC7_SRGB_BLOCK) == "VK_FORMAT_BC7_SRGB_BLOCK", "block format");
  checker.check(text(VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
                  == "VK_PIPELINE_CACHE_HEADER_VERSION_ONE",
                "single-value enumeration");
  checker.check(text(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) == "VK_IMAGE_LAYOUT_PRESENT_SRC_KHR",
                "extension value");
  checker.check(text(VK_PRESENT_MODE_MAILBOX_KHR) == "VK_PRESENT_MODE_MAILBOX_KHR",
                "VkPresentModeKHR");
  checker.check(text(VK_COMPARE_OP_LESS_OR_EQUAL) == "VK_COMPARE_OP_LESS_OR_EQUAL", "VkCompareOp");
  checker.check(text(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP)
                  == "VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP",
                "VkPrimitiveTopology");

  // A value without a name is written as a number, as upstream does
  checker.check(text(static_cast<VkFormat>(kUnknown)) == dakt::to_string(kUnknown),
                "unknown value");

  checker.check(text(VkOffset2D{.x = -1, .y = 2}) == "(-1,2)", "VkOffset2D");
  checker.check(text(VkOffset3D{.x = 1, .y = 2, .z = 3}) == "(1,2,3)", "VkOffset3D");
  checker.check(text(VkExtent2D{.width = 1, .height = 2}) == "(1,2)", "VkExtent2D");
  checker.check(text(VkExtent3D{.width = 1, .height = 2, .depth = 3}) == "(1,2,3)", "VkExtent3D");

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
