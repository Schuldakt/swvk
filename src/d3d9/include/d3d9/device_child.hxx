/// @file device_child.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Base class of the objects a Direct3D 9 device creates
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_DEVICE_CHILD_HXX
#define SWVK_D3D9_DEVICE_CHILD_HXX

#include <core/config>

#include <com/include.hxx>
#include <com/object.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <swtor-vk/frame_calls.hxx>
#include <swtor-vk/frame_diagnostics.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class D3D9DeviceEx;

/// @brief Converts a device to its interface
///
/// The device includes the headers of everything it creates, so its children only know its name
/// and cannot convert the pointer themselves. Defined with the device.
[[nodiscard]] auto getDeviceInterface(D3D9DeviceEx* device) noexcept -> IDirect3DDevice9Ex*;

/// @returns What records the calls to a device and its objects, or null. Defined with the device.
[[nodiscard]] auto getFrameDiagnostics(const D3D9DeviceEx* device) noexcept
  -> SwvkFrameDiagnostics*;

/// @brief Object that belongs to a device
///
/// While the application holds references to the object, the object holds one to the device.
/// @tparam Base COM interface the object implements
template <typename Base> class D3D9DeviceChild : public ComObjectClamp<Base> {

  public:
    explicit D3D9DeviceChild(D3D9DeviceEx* device) noexcept
        : m_parent(device) {}

    auto STDMETHODCALLTYPE AddRef() -> ULONG override {
      const uint32t RefCount = this->refCount()++;

      if (RefCount == 0U) [[unlikely]] {
        this->addRefPrivate();
        device()->AddRef();
      }

      return RefCount + 1U;
    }

    auto STDMETHODCALLTYPE Release() -> ULONG override {
      uint32t refCount = this->refCount().load();

      // Clamp value to 0 to prevent underruns. A failed exchange loads the current value.
      while (refCount != 0U && !this->refCount().compare_exchange_weak(refCount, refCount - 1U)) {
      }

      if (refCount == 0U) [[unlikely]] {
        return 0U;
      }

      if (refCount == 1U) [[unlikely]] {
        // This may destroy the object
        IDirect3DDevice9Ex* pDevice = device();

        {
          const SwvkFrameCallTimer Timer(getFrameDiagnostics(m_parent),
                                         SwvkFrameCall::kDestroyObject);
          this->releasePrivate();
        }

        pDevice->Release();
      }

      return refCount - 1U;
    }

    auto STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** ppDevice) -> HRESULT override {
      if (ppDevice == nullptr) {
        return D3DERR_INVALIDCALL;
      }

      *ppDevice = ref(device());
      return D3D_OK;
    }

    /// @returns The interface of the device
    [[nodiscard]] auto device() const noexcept -> IDirect3DDevice9Ex* {
      return getDeviceInterface(m_parent);
    }

    /// @returns The device
    [[nodiscard]] auto parent() const noexcept -> D3D9DeviceEx* { return m_parent; }

  private:
    D3D9DeviceEx* m_parent;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DEVICE_CHILD_HXX
