/// @file device_setup.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Creates the Direct3D 9 device for tests of what belongs to it
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_D3D9_DEVICE_SETUP_HXX
#define SWVK_TESTS_D3D9_DEVICE_SETUP_HXX

#include <core/config>

#include <memory>
#include <utility>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/ngx_api.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test {

/// @brief What the interface would hold, and a device
///
/// Works on any device of the backend, a fake or a real one. All buffers have to be gone before it.
class DeviceSetup {

  public:
    /// @param device The device of the backend
    /// @param isExtended Whether to act as a D3D9Ex interface
    /// @param behaviorFlags The @c D3DCREATE flags
    /// @param ngxApi The runtime for DLAA
    explicit DeviceSetup(const Rc<SwvkDevice>&        device,
                         bool                         isExtended = false,
                         DWORD                        behaviorFlags = D3DCREATE_HARDWARE_VERTEXPROCESSING,
                         dakt::unique_ptr<SwvkNgxApi> ngxApi        = createNgxApi())
        : m_options(device->adapter().ptr(), device->instance()->config())
        , m_adapter(
            makeRc<D3D9Adapter>(*device->instance(), device->adapter(), m_options, isExtended, 0U))
        , m_device(
            makeCom<D3D9DeviceEx>(*m_adapter,
                                  D3DDEVTYPE_HAL,
                                  HWND{},
                                  behaviorFlags,
                                  device,
                                  dakt::move(ngxApi))) {}

    ~DeviceSetup()                                                   = default;

    DeviceSetup(const DeviceSetup&)                                  = delete;
    DeviceSetup(DeviceSetup&&)                                       = delete;
    auto               operator=(const DeviceSetup&) -> DeviceSetup& = delete;
    auto               operator=(DeviceSetup&&) -> DeviceSetup&      = delete;

    [[nodiscard]] auto operator->() const noexcept -> D3D9DeviceEx* { return m_device.ptr(); }

    [[nodiscard]] auto device() const noexcept -> D3D9DeviceEx* { return m_device.ptr(); }

    /// @returns The public reference count of the device
    [[nodiscard]] auto countReferences() const -> ULONG {
      m_device->AddRef();
      return m_device->Release();
    }

    /// @brief Creates a buffer the way that the device will do it
    /// @tparam Buffer @ref D3D9VertexBuffer or @ref D3D9IndexBuffer
    template <typename Buffer>
    [[nodiscard]] auto createBuffer(const D3D9BufferDesc& desc) const -> Com<Buffer> {
      Com<Buffer> buffer = makeCom<Buffer>(m_device.ptr(), desc, m_device->isExtended());

      if (desc.pool == D3DPOOL_DEFAULT) {
        m_device->incrementLosableCounter();
      }

      return buffer;
    }

    /// @brief Creates a vertex buffer
    [[nodiscard]] auto createBuffer(UINT size, DWORD usage, D3DPOOL pool = D3DPOOL_DEFAULT) const
      -> Com<D3D9VertexBuffer> {
      return createBuffer<D3D9VertexBuffer>({.type   = D3DRTYPE_VERTEXBUFFER,
                                             .size   = size,
                                             .usage  = usage,
                                             .format = D3D9Format::kVertexData,
                                             .pool   = pool});
    }

  private:
    D3D9Options       m_options;
    Rc<D3D9Adapter>   m_adapter;
    Com<D3D9DeviceEx> m_device;
};

} // namespace test

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_D3D9_DEVICE_SETUP_HXX
