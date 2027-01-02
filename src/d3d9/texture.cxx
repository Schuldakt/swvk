/// @file texture.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief 2D, cube and volume texture objects
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <com/object.hxx>
#include <com/pointer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/include.hxx>
#include <d3d9/object_lookup.hxx>
#include <d3d9/resource.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture.hxx>
#include <d3d9/texture_object.hxx>
#include <d3d9/volume.hxx>
#include <log/log.hxx>
#include <swtor-vk/frame_calls.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Converts a rectangle to a box. Negative coordinates become very large ones.
auto rectToBox(const RECT& rect) noexcept -> D3DBOX {
  return {
   .Left   = static_cast<UINT>(rect.left),
   .Top    = static_cast<UINT>(rect.top),
   .Right  = static_cast<UINT>(rect.right),
   .Bottom = static_cast<UINT>(rect.bottom),
   .Front  = 0U,
   .Back   = 1U,
  };
}

/// @brief Adds a rectangle to the dirty box of a layer
/// @param rect The rectangle, or @c nullptr for everything
void addDirtyRect(D3D9CommonTexture& texture, const RECT* rect, UINT layer) noexcept {
  if (rect != nullptr) {
    const D3DBOX Box = rectToBox(*rect);
    texture.addDirtyBox(&Box, layer);
  } else {
    texture.addDirtyBox(nullptr, layer);
  }
}

} // namespace

template <typename SubresourceType, typename Base>
D3D9BaseTexture<SubresourceType, Base>::D3D9BaseTexture(D3D9DeviceEx*                device,
                                                        const D3D9CommonTextureDesc& desc,
                                                        bool                         isExtended,
                                                        D3DRESOURCETYPE              resourceType,
                                                        void* importedPointer)
    : D3D9Resource<Base>(device, desc.pool, isExtended)
    , D3D9TextureObject(*this, m_texture)
    , m_texture(device, desc, resourceType, importedPointer)
    , m_subresources(m_texture.countSubresources()) {
  for (UINT face = 0U; face < m_texture.desc().arraySize; ++face) {
    for (UINT mipLevel = 0U; mipLevel < m_texture.desc().mipLevels; ++mipLevel) {
      m_subresources.emplaceBack(device, isExtended, m_texture, face, mipLevel, *this);
    }
  }
}

template <typename SubresourceType, typename Base>
auto STDMETHODCALLTYPE D3D9BaseTexture<SubresourceType, Base>::QueryInterface(REFIID riid,
                                                                              void** ppvObject)
  -> HRESULT {
  // The device asks for this with every call that takes the texture
  if (isObjectQuery(riid, D3D9TextureObject::kObjectId) && ppvObject != nullptr) [[likely]] {
    *ppvObject = static_cast<D3D9TextureObject*>(this);
    return S_OK;
  }

  if (ppvObject == nullptr) {
    return E_POINTER;
  }

  *ppvObject = nullptr;

  if (riid
      == __uuidof(IUnknown)
      || riid
      == __uuidof(IDirect3DResource9)
      || riid
      == __uuidof(IDirect3DBaseTexture9)
      || riid
      == __uuidof(Base)) {
    *ppvObject = ref<Base>(this);
    return S_OK;
  }

  if (logQueryInterfaceError(__uuidof(Base), riid)) {
    Logger::warn("D3D9BaseTexture::QueryInterface: Unknown interface query");
    Logger::warn(str::format(riid));
  }

  return E_NOINTERFACE;
}

template <typename SubresourceType, typename Base>
auto STDMETHODCALLTYPE D3D9BaseTexture<SubresourceType, Base>::GetType() -> D3DRESOURCETYPE {
  return m_texture.getType();
}

template <typename SubresourceType, typename Base>
auto STDMETHODCALLTYPE D3D9BaseTexture<SubresourceType, Base>::SetLOD(DWORD lodNew) -> DWORD {
  const DWORD dwOldLod = m_lod;

  if (m_texture.getPool() == D3DPOOL_MANAGED) [[likely]] {
    m_lod = dakt::min<DWORD>(lodNew, m_texture.desc().mipLevels - 1U);

    if (m_lod != dwOldLod) {
      m_texture.createSampleView(m_lod);

      if (this->privateRefCount() > 0U) {
        this->parent()->markTextureBindingDirty(this);
      }
    }
  }

  return dwOldLod;
}

template <typename SubresourceType, typename Base>
auto STDMETHODCALLTYPE D3D9BaseTexture<SubresourceType, Base>::GetLOD() -> DWORD {
  return m_lod;
}

template <typename SubresourceType, typename Base>
auto STDMETHODCALLTYPE D3D9BaseTexture<SubresourceType, Base>::GetLevelCount() -> DWORD {
  return m_texture.exposedMipLevels();
}

template <typename SubresourceType, typename Base>
auto STDMETHODCALLTYPE
D3D9BaseTexture<SubresourceType, Base>::SetAutoGenFilterType(D3DTEXTUREFILTERTYPE filterType)
  -> HRESULT {
  if (filterType == D3DTEXF_NONE) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const auto Lock = this->parent()->lockDevice();

  m_texture.setMipFilter(filterType);

  if (m_texture.isAutomaticMip()) {
    this->parent()->markTextureMipsDirty(m_texture);
  }

  return D3D_OK;
}

template <typename SubresourceType, typename Base>
auto STDMETHODCALLTYPE D3D9BaseTexture<SubresourceType, Base>::GetAutoGenFilterType()
  -> D3DTEXTUREFILTERTYPE {
  return m_texture.getMipFilter();
}

template <typename SubresourceType, typename Base>
void STDMETHODCALLTYPE D3D9BaseTexture<SubresourceType, Base>::GenerateMipSubLevels() {
  const auto Timer = this->parent()->timeCall(SwvkFrameCall::kGenerateMipSubLevels);

  if (!m_texture.needsMipGen()) {
    return;
  }

  const auto Lock = this->parent()->lockDevice();

  this->parent()->markTextureMipsUnDirty(m_texture);
  this->parent()->emitGenerateMips(m_texture);
}

template <typename SubresourceType, typename Base>
void STDMETHODCALLTYPE D3D9BaseTexture<SubresourceType, Base>::PreLoad() {
  const auto Timer = this->parent()->timeCall(SwvkFrameCall::kPreLoad);
  m_texture.preLoadAll();
}

template <typename SubresourceType, typename Base>
void D3D9BaseTexture<SubresourceType, Base>::addTextureRef() noexcept {
  D3D9Resource<Base>::addRefPrivate();
}

template <typename SubresourceType, typename Base>
void D3D9BaseTexture<SubresourceType, Base>::releaseTextureRef() {
  D3D9Resource<Base>::releasePrivate();
}

template class D3D9BaseTexture<D3D9Surface, IDirect3DTexture9>;
template class D3D9BaseTexture<D3D9Volume, IDirect3DVolumeTexture9>;
template class D3D9BaseTexture<D3D9Surface, IDirect3DCubeTexture9>;

// 2D textures

D3D9Texture2D::D3D9Texture2D(D3D9DeviceEx*                device,
                             const D3D9CommonTextureDesc& desc,
                             bool                         isExtended,
                             void*                        importedPointer)
    : D3D9BaseTexture(device, desc, isExtended, D3DRTYPE_TEXTURE, importedPointer) {
}

auto STDMETHODCALLTYPE D3D9Texture2D::GetLevelDesc(UINT level, D3DSURFACE_DESC* pDesc) -> HRESULT {
  if (level >= getCommonTexture()->exposedMipLevels()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return getSubresource(level).GetDesc(pDesc);
}

auto STDMETHODCALLTYPE D3D9Texture2D::GetSurfaceLevel(UINT                level,
                                                      IDirect3DSurface9** ppSurfaceLevel)
  -> HRESULT {
  initReturnPtr(ppSurfaceLevel);

  if (level >= getCommonTexture()->exposedMipLevels() || ppSurfaceLevel == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *ppSurfaceLevel = ref<IDirect3DSurface9>(&getSubresource(level));
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9Texture2D::LockRect(UINT            level,
                                               D3DLOCKED_RECT* pLockedRect,
                                               const RECT*     pRect,
                                               DWORD           flags) -> HRESULT {
  if (level >= getCommonTexture()->exposedMipLevels()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return getSubresource(level).LockRect(pLockedRect, pRect, flags);
}

auto STDMETHODCALLTYPE D3D9Texture2D::UnlockRect(UINT level) -> HRESULT {
  if (level >= getCommonTexture()->exposedMipLevels()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return getSubresource(level).UnlockRect();
}

auto STDMETHODCALLTYPE D3D9Texture2D::AddDirtyRect(const RECT* pDirtyRect) -> HRESULT {
  D3D9CommonTexture& texture = *getCommonTexture();
  addDirtyRect(texture, pDirtyRect, 0U);

  // Some games keep using the pointer returned in LockRect() after calling Unlock() and purely rely
  // on AddDirtyRect to notify D3D9 that contents have changed. We have no way of knowing which mip
  // levels were actually changed.
  if (texture.isManaged()) {
    texture.setAllNeedUpload();
  }

  return D3D_OK;
}

// Volume textures

D3D9Texture3D::D3D9Texture3D(D3D9DeviceEx*                device,
                             const D3D9CommonTextureDesc& desc,
                             bool                         isExtended)
    : D3D9BaseTexture(device, desc, isExtended, D3DRTYPE_VOLUMETEXTURE, nullptr) {
}

auto STDMETHODCALLTYPE D3D9Texture3D::GetLevelDesc(UINT level, D3DVOLUME_DESC* pDesc) -> HRESULT {
  if (level >= getCommonTexture()->exposedMipLevels()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return getSubresource(level).GetDesc(pDesc);
}

auto STDMETHODCALLTYPE D3D9Texture3D::GetVolumeLevel(UINT level, IDirect3DVolume9** ppVolumeLevel)
  -> HRESULT {
  initReturnPtr(ppVolumeLevel);

  if (level >= getCommonTexture()->exposedMipLevels() || ppVolumeLevel == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *ppVolumeLevel = ref<IDirect3DVolume9>(&getSubresource(level));
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9Texture3D::LockBox(UINT           level,
                                              D3DLOCKED_BOX* pLockedVolume,
                                              const D3DBOX*  pBox,
                                              DWORD          flags) -> HRESULT {
  if (level >= getCommonTexture()->exposedMipLevels()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return getSubresource(level).LockBox(pLockedVolume, pBox, flags);
}

auto STDMETHODCALLTYPE D3D9Texture3D::UnlockBox(UINT level) -> HRESULT {
  if (level >= getCommonTexture()->exposedMipLevels()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return getSubresource(level).UnlockBox();
}

auto STDMETHODCALLTYPE D3D9Texture3D::AddDirtyBox(const D3DBOX* pDirtyBox) -> HRESULT {
  D3D9CommonTexture& texture = *getCommonTexture();
  texture.addDirtyBox(pDirtyBox, 0U);

  // See D3D9Texture2D::AddDirtyRect
  if (texture.isManaged()) {
    texture.setAllNeedUpload();
  }

  return D3D_OK;
}

// Cube textures

D3D9TextureCube::D3D9TextureCube(D3D9DeviceEx*                device,
                                 const D3D9CommonTextureDesc& desc,
                                 bool                         isExtended)
    : D3D9BaseTexture(device, desc, isExtended, D3DRTYPE_CUBETEXTURE, nullptr) {
}

auto STDMETHODCALLTYPE D3D9TextureCube::GetLevelDesc(UINT level, D3DSURFACE_DESC* pDesc)
  -> HRESULT {
  if (level >= getCommonTexture()->exposedMipLevels()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return getSubresource(level).GetDesc(pDesc);
}

auto STDMETHODCALLTYPE D3D9TextureCube::GetCubeMapSurface(D3DCUBEMAP_FACES    faceType,
                                                          UINT                level,
                                                          IDirect3DSurface9** ppCubeMapSurface)
  -> HRESULT {
  initReturnPtr(ppCubeMapSurface);

  if (!isValidLevel(faceType, level) || ppCubeMapSurface == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *ppCubeMapSurface = ref<IDirect3DSurface9>(
    &getSubresource(getCommonTexture()->calcSubresource(static_cast<UINT>(faceType), level)));
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9TextureCube::LockRect(D3DCUBEMAP_FACES faceType,
                                                 UINT             level,
                                                 D3DLOCKED_RECT*  pLockedRect,
                                                 const RECT*      pRect,
                                                 DWORD            flags) -> HRESULT {
  if (!isValidLevel(faceType, level)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return getSubresource(getCommonTexture()->calcSubresource(static_cast<UINT>(faceType), level))
    .LockRect(pLockedRect, pRect, flags);
}

auto STDMETHODCALLTYPE D3D9TextureCube::UnlockRect(D3DCUBEMAP_FACES faceType, UINT level)
  -> HRESULT {
  if (!isValidLevel(faceType, level)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return getSubresource(getCommonTexture()->calcSubresource(static_cast<UINT>(faceType), level))
    .UnlockRect();
}

auto STDMETHODCALLTYPE D3D9TextureCube::AddDirtyRect(D3DCUBEMAP_FACES faceType,
                                                     const RECT*      pDirtyRect) -> HRESULT {
  // Upstream writes past the end of the dirty boxes
  if (!isValidLevel(faceType, 0U)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  D3D9CommonTexture& texture = *getCommonTexture();
  const auto         Face    = static_cast<UINT>(faceType);
  addDirtyRect(texture, pDirtyRect, Face);

  // See D3D9Texture2D::AddDirtyRect
  if (texture.isManaged()) {
    for (UINT mipLevel = 0U; mipLevel < texture.exposedMipLevels(); ++mipLevel) {
      texture.setNeedsUpload(texture.calcSubresource(Face, mipLevel), true);
    }
  }

  return D3D_OK;
}

auto D3D9TextureCube::isValidLevel(D3DCUBEMAP_FACES faceType, UINT level) noexcept -> bool {
  return static_cast<UINT>(faceType)
         <= static_cast<UINT>(D3DCUBEMAP_FACE_NEGATIVE_Z)
         && level
         < getCommonTexture()->exposedMipLevels();
}

// Objects from interfaces

auto getCommonTexture(IDirect3DBaseTexture9* texture) -> D3D9CommonTexture* {
  const auto* pObject = findObject<D3D9TextureObject>(texture);
  return pObject != nullptr ? pObject->getCommonTexture() : nullptr;
}

auto getSurface(IDirect3DSurface9* surface) -> D3D9Surface* {
  return findObject<D3D9Surface>(surface);
}

DAKTLIB_END_NAMESPACE_SWVK
