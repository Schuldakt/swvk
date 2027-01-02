/// @file surface.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Direct3D 9 surfaces
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <memory>
#include <utility>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/object_lookup.hxx>
#include <d3d9/subresource.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture_object.hxx>
#include <log/log.hxx>
#include <swtor-vk/frame_calls.hxx>
#include <util/gdi.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Checks whether a rectangle is inside of a surface
/// @param allowEmpty Whether the rectangle may be empty
auto isValidRect(const RECT& rect, VkExtent2D extent, bool allowEmpty) noexcept -> bool {
  if (rect.left < 0 || rect.top < 0 || rect.right < 0 || rect.bottom < 0) {
    return false;
  }

  const LONG lWidth  = rect.right - rect.left;
  const LONG lHeight = rect.bottom - rect.top;
  const LONG lMin    = allowEmpty ? 0 : 1;

  return lWidth
         >= lMin
         && lHeight
         >= lMin
         && dakt::cmp_less_equal(rect.right, extent.width)
         && dakt::cmp_less_equal(rect.bottom, extent.height);
}

} // namespace

D3D9Surface::D3D9Surface(D3D9DeviceEx*                device,
                         const D3D9CommonTextureDesc& desc,
                         bool                         isExtended,
                         IUnknown*                    container,
                         void*                        importedPointer)
    : D3D9Subresource(
        device,
        isExtended,
        dakt::make_unique<D3D9CommonTexture>(device, desc, D3DRTYPE_SURFACE, importedPointer),
        container) {
}

D3D9Surface::D3D9Surface(D3D9DeviceEx*          device,
                         bool                   isExtended,
                         D3D9CommonTexture&     texture,
                         UINT                   face,
                         UINT                   mipLevel,
                         D3D9TextureObject& baseTexture)
    : D3D9Subresource(device, isExtended, texture, face, mipLevel, baseTexture) {
}

void D3D9Surface::addRefPrivate() noexcept {
  if (getBaseTexture() != nullptr) {
    getBaseObject()->addTextureRef();
  } else {
    D3D9Subresource::addRefPrivate();
  }
}

void D3D9Surface::releasePrivate() {
  if (getBaseTexture() != nullptr) {
    getBaseObject()->releaseTextureRef();
  } else {
    D3D9Subresource::releasePrivate();
  }
}

auto STDMETHODCALLTYPE D3D9Surface::QueryInterface(REFIID riid, void** ppvObject) -> HRESULT {
  // The device asks for this with every call that takes the object
  if (isObjectQuery(riid, kObjectId) && ppvObject != nullptr) [[likely]] {
    *ppvObject = this;
    return S_OK;
  }

  if (ppvObject == nullptr) [[unlikely]] {
    return E_POINTER;
  }

  *ppvObject = nullptr;

  if (riid
      == __uuidof(IUnknown)
      || riid
      == __uuidof(IDirect3DResource9)
      || riid
      == __uuidof(IDirect3DSurface9)) {
    *ppvObject = ref<IDirect3DSurface9>(this);
    return S_OK;
  }

  if (logQueryInterfaceError(__uuidof(IDirect3DSurface9), riid)) {
    Logger::warn("D3D9Surface::QueryInterface: Unknown interface query");
    Logger::warn(str::format(riid));
  }

  return E_NOINTERFACE;
}

auto STDMETHODCALLTYPE D3D9Surface::GetType() -> D3DRESOURCETYPE {
  return D3DRTYPE_SURFACE;
}

void STDMETHODCALLTYPE D3D9Surface::PreLoad() {
  getCommonTexture()->preLoadSubresource(getSubresource());
}

auto STDMETHODCALLTYPE D3D9Surface::GetDesc(D3DSURFACE_DESC* pDesc) -> HRESULT {
  if (pDesc == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const D3D9CommonTextureDesc& desc   = getCommonTexture()->desc();
  const VkExtent2D             Extent = getSurfaceExtent();

  pDesc->Format                       = static_cast<D3DFORMAT>(desc.format);
  pDesc->Type                         = D3DRTYPE_SURFACE;
  pDesc->Usage                        = desc.usage;
  pDesc->Pool                         = desc.pool;

  pDesc->MultiSampleType              = desc.multiSample;
  pDesc->MultiSampleQuality           = desc.multisampleQuality;
  pDesc->Width                        = Extent.width;
  pDesc->Height                       = Extent.height;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9Surface::LockRect(D3DLOCKED_RECT* pLockedRect,
                                             const RECT*     pRect,
                                             DWORD           flags) -> HRESULT {
  if (pLockedRect == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  D3D9CommonTexture&           texture = *getCommonTexture();
  const D3D9CommonTextureDesc& desc    = texture.desc();

  // LockRect clears any existing content present in the locked rectangle, for surfaces in
  // D3DPOOL_DEFAULT
  if (desc.pool == D3DPOOL_DEFAULT) {
    *pLockedRect = {};
  }

  D3DBOX box = {};

  if (pRect != nullptr) [[unlikely]] {
    const D3D9FormatBlockSize BlockSize     = getFormatAlignedBlockSize(desc.format);

    const bool                bBlockAligned = BlockSize.width > 0U && BlockSize.height > 0U;
    const bool                bSystemMemSurface =
      desc.pool == D3DPOOL_SYSTEMMEM && texture.getType() == D3DRTYPE_SURFACE;

    // The boundaries of the rectangle are validated for D3DPOOL_DEFAULT surfaces with formats which
    // need to be block aligned, and for offscreen plain surfaces in system memory. The latter may
    // be empty, as Legends of Eisenwald tries to lock and unlock a zero-length rectangle and
    // crashes if this fails.
    if (((bBlockAligned && desc.pool == D3DPOOL_DEFAULT) || bSystemMemSurface)
        && !isValidRect(*pRect, getSurfaceExtent(), bSystemMemSurface)) {
      return D3DERR_INVALIDCALL;
    }

    box = {
     .Left   = static_cast<UINT>(pRect->left),
     .Top    = static_cast<UINT>(pRect->top),
     .Right  = static_cast<UINT>(pRect->right),
     .Bottom = static_cast<UINT>(pRect->bottom),
     .Front  = 0U,
     .Back   = 1U,
    };
  }

  D3DLOCKED_BOX lockedBox = {};
  const HRESULT Result    = parent()->lockImage(
    texture, getFace(), getMipLevel(), lockedBox, pRect != nullptr ? &box : nullptr, flags);

  if (FAILED(Result)) {
    return Result;
  }

  pLockedRect->pBits = lockedBox.pBits;
  pLockedRect->Pitch = lockedBox.RowPitch;
  return Result;
}

auto STDMETHODCALLTYPE D3D9Surface::UnlockRect() -> HRESULT {
  return parent()->unlockImage(*getCommonTexture(), getFace(), getMipLevel());
}

auto STDMETHODCALLTYPE D3D9Surface::GetDC(HDC* phDC) -> HRESULT {
  const auto Timer = parent()->timeCall(SwvkFrameCall::kGetSurfaceDc);

  if (phDC == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const D3D9CommonTextureDesc& desc = getCommonTexture()->desc();

  if (!isSurfaceGetDcCompatibleFormat(desc.format)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  D3DLOCKED_RECT lockedRect = {};
  const HRESULT  Result     = LockRect(&lockedRect, nullptr, 0U);

  if (FAILED(Result)) {
    return Result;
  }

  // The size of the level. Upstream takes the one of the first level, so that GDI could write past
  // the end of a smaller one.
  const VkExtent2D Extent   = getSurfaceExtent();
  const auto       MemoryDc = gdi::createDcFromMemory(lockedRect.pBits,
                                                      static_cast<D3DFORMAT>(desc.format),
                                                      Extent.width,
                                                      Extent.height,
                                                      static_cast<UINT>(lockedRect.Pitch));

  if (!MemoryDc.has_value()) {
    Logger::error("D3D9: Failed to create GDI DC");
  }

  m_memory_dc = MemoryDc.value_or(gdi::MemoryDc());
  *phDC       = m_memory_dc.dc;
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9Surface::ReleaseDC(HDC hdc) -> HRESULT {
  const auto Timer = parent()->timeCall(SwvkFrameCall::kReleaseSurfaceDc);

  if (m_memory_dc.dc == nullptr || m_memory_dc.dc != hdc) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  gdi::destroyDcFromMemory(dakt::exchange(m_memory_dc, {}));
  return UnlockRect();
}

DAKTLIB_END_NAMESPACE_SWVK
