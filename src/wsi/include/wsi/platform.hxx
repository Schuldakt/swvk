/// @file platform.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the window system needs from Vulkan
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_WSI_PLATFORM_HXX
#define SWVK_WSI_PLATFORM_HXX

#include <core/config>

#include <vector>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Window system integration. Backed by Win32, the only window system a Direct3D 9 DLL runs on.
namespace wsi {

/// @returns Names of the Vulkan instance extensions that presenting to a window requires
[[nodiscard]] auto getInstanceExtensions() -> dakt::vector<const char*>;

} // namespace wsi

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_WSI_PLATFORM_HXX
