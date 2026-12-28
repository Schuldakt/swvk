/// @file volume.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Direct3D 9 volumes
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/include.hxx>
#include <d3d9/subresource.hxx>
#include <d3d9/texture_object.hxx>
#include <d3d9/volume.hxx>
#include <log/log.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns Whether a box is not empty and inside of a volume
auto isValidBox(const D3DBOX& box, VkExtent3D extent) noexcept -> bool {
  // The differences are signed, as upstream, so that very large coordinates count as negative
  return static_cast<LONG>(box.Right)
         - static_cast<LONG>(box.Left)
         > 0
         && static_cast<LONG>(box.Bottom)
         - static_cast<LONG>(box.Top)
         > 0
         && static_cast<LONG>(box.Back)
         - static_cast<LONG>(box.Front)
         > 0
         && box.Right
         <= extent.width
         && box.Bottom
         <= extent.height
         && box.Back
         <= extent.depth;
}

} // namespace

D3D9Volume::D3D9Volume(D3D9DeviceEx*          device,
                       bool                   isExtended,
                       D3D9CommonTexture&     texture,
                       UINT                   face,
                       UINT                   mipLevel,
                       D3D9TextureObject& baseTexture)
    : D3D9Subresource(device, isExtended, texture, face, mipLevel, baseTexture) {
}

void D3D9Volume::addRefPrivate() noexcept {
  getBaseObject()->addTextureRef();
}

void D3D9Volume::releasePrivate() {
  getBaseObject()->releaseTextureRef();
}

auto STDMETHODCALLTYPE D3D9Volume::QueryInterface(REFIID riid, void** ppvObject) -> HRESULT {
  if (ppvObject == nullptr) {
    return E_POINTER;
  }

  *ppvObject = nullptr;

  if (riid
      == __uuidof(IUnknown)
      || riid
      == __uuidof(IDirect3DResource9)
      || riid
      == __uuidof(IDirect3DVolume9)) {
    *ppvObject = ref<IDirect3DVolume9>(this);
    return S_OK;
  }

  if (logQueryInterfaceError(__uuidof(IDirect3DVolume9), riid)) {
    Logger::warn("D3D9Volume::QueryInterface: Unknown interface query");
    Logger::warn(str::format(riid));
  }

  return E_NOINTERFACE;
}

auto STDMETHODCALLTYPE D3D9Volume::GetDesc(D3DVOLUME_DESC* pDesc) -> HRESULT {
  if (pDesc == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  const D3D9CommonTextureDesc& desc   = getCommonTexture()->desc();
  const VkExtent3D             Extent = getCommonTexture()->getExtentMip(getSubresource());

  pDesc->Format                       = static_cast<D3DFORMAT>(desc.format);
  pDesc->Type                         = D3DRTYPE_VOLUME;
  pDesc->Usage                        = desc.usage;
  pDesc->Pool                         = desc.pool;

  pDesc->Width                        = Extent.width;
  pDesc->Height                       = Extent.height;
  pDesc->Depth                        = Extent.depth;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9Volume::LockBox(D3DLOCKED_BOX* pLockedVolume,
                                           const D3DBOX*  pBox,
                                           DWORD          flags) -> HRESULT {
  if (pLockedVolume == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // LockBox clears any existing content present in the locked box
  *pLockedVolume = {};

  if (pBox != nullptr && !isValidBox(*pBox, getCommonTexture()->getExtentMip(getSubresource())))
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return parent()->lockImage(
    *getCommonTexture(), getFace(), getMipLevel(), *pLockedVolume, pBox, flags);
}

auto STDMETHODCALLTYPE D3D9Volume::UnlockBox() -> HRESULT {
  return parent()->unlockImage(*getCommonTexture(), getFace(), getMipLevel());
}

DAKTLIB_END_NAMESPACE_SWVK
