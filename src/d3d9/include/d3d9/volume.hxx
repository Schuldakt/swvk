/// @file volume.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Direct3D 9 volumes
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_VOLUME_HXX
#define SWVK_D3D9_VOLUME_HXX

#include <core/config>

#include <com/include.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/include.hxx>
#include <d3d9/subresource.hxx>
#include <d3d9/texture_object.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Level of a volume texture
class D3D9Volume final : public D3D9Subresource<IDirect3DVolume9> {

  public:
    /// @brief Creates the volume of a texture level
    D3D9Volume(D3D9DeviceEx*          device,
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

    auto STDMETHODCALLTYPE GetDesc(D3DVOLUME_DESC* pDesc) -> HRESULT override;

    auto STDMETHODCALLTYPE LockBox(D3DLOCKED_BOX* pLockedVolume, const D3DBOX* pBox, DWORD flags)
      -> HRESULT override;

    auto STDMETHODCALLTYPE UnlockBox() -> HRESULT override;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_VOLUME_HXX
