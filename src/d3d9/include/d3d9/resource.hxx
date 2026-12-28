/// @file resource.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Base class of the Direct3D 9 resources
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_RESOURCE_HXX
#define SWVK_D3D9_RESOURCE_HXX

#include <core/config>

#include <concepts>
#include <utility>

#include <com/include.hxx>
#include <com/private_data.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Gets the interface that an application attaches to a resource
/// @param data The data passed to @c SetPrivateData with @c D3DSPD_IUNKNOWN: the interface pointer
///             itself, not the address of one
/// @returns The interface, which may be @c nullptr
[[nodiscard]] inline auto privateDataInterface(const void* data) noexcept -> IUnknown* {
  const auto* pInterface = static_cast<const IUnknown*>(data);
  // Direct3D 9 passes the interface as a pointer to constant data, but taking a reference to it
  // changes the object
  return const_cast<IUnknown*>(pInterface); // NOLINT(cppcoreguidelines-pro-type-const-cast)
}

/// @brief Object of a device that stores private data for the application
/// @tparam Base COM interface the object implements
template <typename Base> class D3D9PrivateDataObject : public D3D9DeviceChild<Base> {

  public:
    using D3D9DeviceChild<Base>::D3D9DeviceChild;

    auto STDMETHODCALLTYPE SetPrivateData(REFGUID     refguid,
                                          const void* pData,
                                          DWORD       sizeOfData,
                                          DWORD       flags) -> HRESULT override {
      HRESULT result = S_OK;

      if ((flags & D3DSPD_IUNKNOWN) != 0U) {
        if (sizeOfData != sizeof(IUnknown*)) [[unlikely]] {
          return D3DERR_INVALIDCALL;
        }

        result = m_private_data.setInterface(refguid, privateDataInterface(pData));
      } else {
        result = m_private_data.setData(refguid, sizeOfData, pData);
      }

      return FAILED(result) ? D3DERR_INVALIDCALL : D3D_OK;
    }

    auto STDMETHODCALLTYPE GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData)
      -> HRESULT override {
      if (pSizeOfData == nullptr) [[unlikely]] {
        return pData == nullptr ? D3DERR_NOTFOUND : D3DERR_INVALIDCALL;
      }

      UINT          size   = *pSizeOfData;
      const HRESULT Result = m_private_data.getData(refguid, &size, pData);
      // Written after an error as well: the size that is needed, or 0 if there is no such data
      *pSizeOfData         = size;

      if (Result == DXGI_ERROR_MORE_DATA) [[unlikely]] {
        return D3DERR_MOREDATA;
      }

      if (Result == DXGI_ERROR_NOT_FOUND) [[unlikely]] {
        return D3DERR_NOTFOUND;
      }

      return FAILED(Result) ? D3DERR_INVALIDCALL : D3D_OK;
    }

    /// @returns @c D3D_OK, also if there is nothing to free
    auto STDMETHODCALLTYPE FreePrivateData(REFGUID refguid) -> HRESULT override {
      const HRESULT Result = m_private_data.setData(refguid, 0U, nullptr);
      return FAILED(Result) ? D3DERR_INVALIDCALL : D3D_OK;
    }

  private:
    ComPrivateData m_private_data;
};

/// @brief Resource that belongs to a device
///
/// The base of every buffer, texture, surface and volume. This is the version for volumes, whose
/// interface does not derive from @c IDirect3DResource9 and has no priority.
/// @tparam Base COM interface the object implements
template <typename Base> class D3D9Resource : public D3D9PrivateDataObject<Base> {

  public:
    D3D9Resource(D3D9DeviceEx* device, D3DPOOL /*pool*/, bool /*isExtended*/) noexcept
        : D3D9PrivateDataObject<Base>(device) {}
};

/// @brief Resource whose interface derives from @c IDirect3DResource9
/// @tparam Base COM interface the object implements
template <typename Base>
  requires dakt::derived_from<Base, IDirect3DResource9>
class D3D9Resource<Base> : public D3D9PrivateDataObject<Base> {

  public:
    /// @param device The device
    /// @param pool Memory pool of the resource
    /// @param isExtended Whether the interface is a D3D9Ex one
    D3D9Resource(D3D9DeviceEx* device, D3DPOOL pool, bool isExtended) noexcept
        : D3D9PrivateDataObject<Base>(device)
        , m_has_priority(pool == (isExtended ? D3DPOOL_DEFAULT : D3DPOOL_MANAGED)) {}

    /// @brief Sets the priority if the resource has one, and does nothing otherwise
    /// @returns The previous priority
    auto STDMETHODCALLTYPE SetPriority(DWORD priorityNew) -> DWORD override {
      return m_has_priority ? dakt::exchange(m_priority, priorityNew) : m_priority;
    }

    auto STDMETHODCALLTYPE GetPriority() -> DWORD override { return m_priority; }

  private:
    DWORD m_priority = 0U;
    /// Only D3DPOOL_MANAGED resources on D3D9 interfaces and D3DPOOL_DEFAULT ones on D3D9Ex
    /// interfaces have a priority
    bool m_has_priority;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_RESOURCE_HXX
