/// @file surface.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Direct3D 9 surfaces
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_SURFACE_HXX
#define SWVK_D3D9_SURFACE_HXX

#include <core/config>

#include <com/include.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/include.hxx>
#include <d3d9/subresource.hxx>
#include <d3d9/texture_object.hxx>
#include <util/gdi.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Level of a 2D or cube texture, render target, depth-stencil surface, back buffer or
///        surface in system memory
class D3D9Surface final : public D3D9Subresource<IDirect3DSurface9> {

  public:
    /// ID for @ref findObject
    static constexpr GUID kObjectId = {
     .Data1 = 0x5B0E'71D4U,
     .Data2 = 0x3C62U,
     .Data3 = 0x4F18U,
     .Data4 = {0xA9U, 0x07U, 0x2EU, 0xD1U, 0x64U, 0x8BU, 0xF3U, 0x07U},
    };

    /// @brief Creates a surface with an image of its own
    /// @param device The device
    /// @param desc Description of the image
    /// @param isExtended Whether the interface is a D3D9Ex one
    /// @param container The swap chain of a back buffer, otherwise @c nullptr
    /// @param importedPointer Memory of the application to use, or @c nullptr
    D3D9Surface(D3D9DeviceEx*                device,
                const D3D9CommonTextureDesc& desc,
                bool                         isExtended,
                IUnknown*                    container       = nullptr,
                void*                        importedPointer = nullptr);

    /// @brief Creates the surface of a texture level
    D3D9Surface(D3D9DeviceEx*          device,
                bool                   isExtended,
                D3D9CommonTexture&     texture,
                UINT                   face,
                UINT                   mipLevel,
                D3D9TextureObject& baseTexture);

    /// @brief Takes a private reference, to the texture if this is a part of one
    void addRefPrivate() noexcept override;

    /// @brief Releases a private reference, of the texture if this is a part of one
    void                   releasePrivate() override;

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override;

    auto STDMETHODCALLTYPE GetType() -> D3DRESOURCETYPE override;

    void STDMETHODCALLTYPE PreLoad() override;

    auto STDMETHODCALLTYPE GetDesc(D3DSURFACE_DESC* pDesc) -> HRESULT override;

    auto STDMETHODCALLTYPE LockRect(D3DLOCKED_RECT* pLockedRect, const RECT* pRect, DWORD flags)
      -> HRESULT override;

    auto STDMETHODCALLTYPE UnlockRect() -> HRESULT override;

    auto STDMETHODCALLTYPE GetDC(HDC* phDC) -> HRESULT override;

    auto STDMETHODCALLTYPE ReleaseDC(HDC hdc) -> HRESULT override;

    /// @returns Size of the mip level
    [[nodiscard]] auto getSurfaceExtent() const noexcept -> VkExtent2D {
      const VkExtent3D Extent = getCommonTexture()->getExtentMip(getSubresource());
      return {.width = Extent.width, .height = Extent.height};
    }

  private:
    /// The device context that @c GetDC handed out
    gdi::MemoryDc m_memory_dc;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_SURFACE_HXX
