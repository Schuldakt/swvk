/// @file platform.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the window system needs from Vulkan
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <vector>

#include <vulkan/loader.hxx>
#include <wsi/platform.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace wsi {

auto getInstanceExtensions() -> dakt::vector<const char*> {
  return {VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
}

} // namespace wsi

DAKTLIB_END_NAMESPACE_SWVK
