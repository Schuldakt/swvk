/// @file texture.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief 2D, cube and volume texture objects
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_TEXTURE_HXX
#define SWVK_D3D9_TEXTURE_HXX

#include <core/config>

#include <memory>
#include <span>
#include <utility>

#include <com/include.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/include.hxx>
#include <d3d9/resource.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture_object.hxx>
#include <d3d9/volume.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief The surfaces or volumes of a texture, in one piece of memory
///
/// They have references to their texture and cannot be moved, which rules out a vector.
/// @tparam T Type of the objects
template <typename T> class D3D9SubresourceStorage {

  public:
    /// @param capacity Largest number of objects
    explicit D3D9SubresourceStorage(usize capacity)
        : m_memory(m_allocator.allocate(capacity), capacity) {}

    ~D3D9SubresourceStorage() {
      dakt::destroy_n(m_memory.data(), m_size);
      m_allocator.deallocate(m_memory.data(), m_memory.size());
    }

    D3D9SubresourceStorage(const D3D9SubresourceStorage&)                    = delete;
    D3D9SubresourceStorage(D3D9SubresourceStorage&&)                         = delete;
    auto operator=(const D3D9SubresourceStorage&) -> D3D9SubresourceStorage& = delete;
    auto operator=(D3D9SubresourceStorage&&) -> D3D9SubresourceStorage&      = delete;

    /// @brief Creates the next object. There must be room for it.
    template <typename... Args> void emplaceBack(Args&&... args) {
      dakt::construct_at(&m_memory[m_size], dakt::forward<Args>(args)...);
      ++m_size;
    }

    [[nodiscard]] auto operator[](usize index) const noexcept -> T& { return m_memory[index]; }

  private:
    dakt::allocator<T> m_allocator;
    dakt::span<T>      m_memory;
    usize              m_size = 0U;
};

/// @brief What the three types of textures have in common
///
/// The bodies are in texture.cxx, where the device is complete.
/// @tparam SubresourceType Type of a level: @ref D3D9Surface or @ref D3D9Volume
/// @tparam Base COM interface the object implements
template <typename SubresourceType, typename Base>
class D3D9BaseTexture
    : public D3D9Resource<Base>
    , public D3D9TextureObject {

  public:
    /// @param device The device
    /// @param desc Description, normalized by @c D3D9CommonTexture::normalizeTextureProperties
    /// @param isExtended Whether the interface is a D3D9Ex one
    /// @param resourceType Type of the texture
    /// @param importedPointer Memory of the application to use, or @c nullptr
    /// @throws SwvkError if the image cannot be created
    D3D9BaseTexture(D3D9DeviceEx*                device,
                    const D3D9CommonTextureDesc& desc,
                    bool                         isExtended,
                    D3DRESOURCETYPE              resourceType,
                    void*                        importedPointer);

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override;

    auto STDMETHODCALLTYPE GetType() -> D3DRESOURCETYPE override;

    /// @brief Sets the most detailed level that is sampled. Only does something in
    ///        @c D3DPOOL_MANAGED.
    /// @returns The previous level
    auto STDMETHODCALLTYPE SetLOD(DWORD lodNew) -> DWORD override;

    auto STDMETHODCALLTYPE GetLOD() -> DWORD override;

    auto STDMETHODCALLTYPE GetLevelCount() -> DWORD override;

    auto STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE filterType)
      -> HRESULT override;

    auto STDMETHODCALLTYPE GetAutoGenFilterType() -> D3DTEXTUREFILTERTYPE override;

    void STDMETHODCALLTYPE GenerateMipSubLevels() override;

    void STDMETHODCALLTYPE PreLoad() override;

    void addTextureRef() noexcept override;

    void releaseTextureRef() override;

    /// @param subresource Subresource index
    /// @returns The surface or volume, which shares the reference count of the texture
    [[nodiscard]] auto getSubresource(UINT subresource) const noexcept -> SubresourceType& {
      return m_subresources[subresource];
    }

  private:
    D3D9CommonTexture                       m_texture;

    D3D9SubresourceStorage<SubresourceType> m_subresources;

    DWORD                                   m_lod = 0U;
};

extern template class D3D9BaseTexture<D3D9Surface, IDirect3DTexture9>;
extern template class D3D9BaseTexture<D3D9Volume, IDirect3DVolumeTexture9>;
extern template class D3D9BaseTexture<D3D9Surface, IDirect3DCubeTexture9>;

/// @brief 2D texture
class D3D9Texture2D final : public D3D9BaseTexture<D3D9Surface, IDirect3DTexture9> {

  public:
    /// @copydoc D3D9BaseTexture::D3D9BaseTexture
    D3D9Texture2D(D3D9DeviceEx*                device,
                  const D3D9CommonTextureDesc& desc,
                  bool                         isExtended,
                  void*                        importedPointer = nullptr);

    auto STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DSURFACE_DESC* pDesc) -> HRESULT override;

    auto STDMETHODCALLTYPE GetSurfaceLevel(UINT level, IDirect3DSurface9** ppSurfaceLevel)
      -> HRESULT override;

    auto STDMETHODCALLTYPE LockRect(UINT            level,
                                    D3DLOCKED_RECT* pLockedRect,
                                    const RECT*     pRect,
                                    DWORD           flags) -> HRESULT override;

    auto STDMETHODCALLTYPE UnlockRect(UINT level) -> HRESULT override;

    auto STDMETHODCALLTYPE AddDirtyRect(const RECT* pDirtyRect) -> HRESULT override;
};

/// @brief Volume texture
class D3D9Texture3D final : public D3D9BaseTexture<D3D9Volume, IDirect3DVolumeTexture9> {

  public:
    /// @copydoc D3D9BaseTexture::D3D9BaseTexture
    D3D9Texture3D(D3D9DeviceEx* device, const D3D9CommonTextureDesc& desc, bool isExtended);

    auto STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DVOLUME_DESC* pDesc) -> HRESULT override;

    auto STDMETHODCALLTYPE GetVolumeLevel(UINT level, IDirect3DVolume9** ppVolumeLevel)
      -> HRESULT override;

    auto STDMETHODCALLTYPE LockBox(UINT           level,
                                   D3DLOCKED_BOX* pLockedVolume,
                                   const D3DBOX*  pBox,
                                   DWORD          flags) -> HRESULT override;

    auto STDMETHODCALLTYPE UnlockBox(UINT level) -> HRESULT override;

    auto STDMETHODCALLTYPE AddDirtyBox(const D3DBOX* pDirtyBox) -> HRESULT override;
};

/// @brief Cube texture
class D3D9TextureCube final : public D3D9BaseTexture<D3D9Surface, IDirect3DCubeTexture9> {

  public:
    /// @copydoc D3D9BaseTexture::D3D9BaseTexture
    D3D9TextureCube(D3D9DeviceEx* device, const D3D9CommonTextureDesc& desc, bool isExtended);

    auto STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DSURFACE_DESC* pDesc) -> HRESULT override;

    auto STDMETHODCALLTYPE GetCubeMapSurface(D3DCUBEMAP_FACES    faceType,
                                             UINT                level,
                                             IDirect3DSurface9** ppCubeMapSurface)
      -> HRESULT override;

    auto STDMETHODCALLTYPE LockRect(D3DCUBEMAP_FACES faceType,
                                    UINT             level,
                                    D3DLOCKED_RECT*  pLockedRect,
                                    const RECT*      pRect,
                                    DWORD            flags) -> HRESULT override;

    auto STDMETHODCALLTYPE UnlockRect(D3DCUBEMAP_FACES faceType, UINT level) -> HRESULT override;

    auto STDMETHODCALLTYPE AddDirtyRect(D3DCUBEMAP_FACES faceType, const RECT* pDirtyRect)
      -> HRESULT override;

  private:
    /// @returns Whether a face and a level that the application can see exist
    [[nodiscard]] auto isValidLevel(D3DCUBEMAP_FACES faceType, UINT level) noexcept -> bool;
};

/// @param texture A texture of any type, or @c nullptr
/// @returns The common part of the texture, or @c nullptr if there is no texture
[[nodiscard]] auto getCommonTexture(IDirect3DBaseTexture9* texture) -> D3D9CommonTexture*;

/// @param surface The surface as the application knows it, or @c nullptr
/// @returns The object, or @c nullptr if there is none
[[nodiscard]] auto getSurface(IDirect3DSurface9* surface) -> D3D9Surface*;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_TEXTURE_HXX
