/// @file gdi.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The few GDI kernel-mode thunks that Direct3D 9 needs
/// @version 0.1
/// @date 2026-12-23

#ifndef SWVK_UTIL_GDI_HXX
#define SWVK_UTIL_GDI_HXX

#include <core/config>
#include <core/result>

// d3d9types.h declares D3DFORMAT but is not self-contained, so d3d9.h comes first
#include <d3d9.h>      // IWYU pragma: keep
#include <d3d9types.h> // IWYU pragma: export

#include <com/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace gdi {

/// @brief A GDI device context that draws into application memory
struct MemoryDc {
    HDC    dc     = nullptr;
    HANDLE bitmap = nullptr;
};

/// @brief Creates a GDI device context that draws into a block of pixels
///
/// Used for @c IDirect3DSurface9::GetDC. The memory has to stay valid until the device context
/// is destroyed with @ref destroyDcFromMemory.
/// @param memory The pixels
/// @param format Pixel format
/// @param width Width in pixels
/// @param height Height in pixels
/// @param pitch Size of one row in bytes
/// @returns The device context, or @c kUnsupported if the system has no such service, or
///          @c kUnknown if the system refused to create it
[[nodiscard]] auto
createDcFromMemory(void* memory, D3DFORMAT format, UINT width, UINT height, UINT pitch)
  -> dakt::Result<MemoryDc>;

/// @brief Destroys a device context made by @ref createDcFromMemory
void destroyDcFromMemory(const MemoryDc& memoryDc) noexcept;

/// @brief Tells Wine which screen rectangle a fullscreen window presents to
///
/// Does nothing on Windows itself, where the system rejects the request.
/// @param window The window
/// @param rect The rectangle in desktop coordinates. An empty rectangle resets it.
void setPresentRect(HWND window, const RECT& rect) noexcept;

} // namespace gdi

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_GDI_HXX
