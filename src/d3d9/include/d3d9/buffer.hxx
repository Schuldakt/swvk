/// @file buffer.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Vertex and index buffer objects
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_BUFFER_HXX
#define SWVK_D3D9_BUFFER_HXX

#include <core/config>

#include <com/include.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/include.hxx>
#include <d3d9/resource.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief The methods that the interfaces of both kinds of buffers have
/// @tparam Base COM interface the object implements
template <typename Base> class D3D9Buffer : public D3D9Resource<Base> {

  public:
    /// @param device The device
    /// @param desc Buffer description, checked with @c D3D9CommonBuffer::validateBufferProperties
    /// @param isExtended Whether the interface is a D3D9Ex one
    D3D9Buffer(D3D9DeviceEx* device, const D3D9BufferDesc& desc, bool isExtended)
        : D3D9Resource<Base>(device, desc.pool, isExtended)
        , m_buffer(device, desc) {}

    auto STDMETHODCALLTYPE Lock(UINT offsetToLock, UINT sizeToLock, void** ppbData, DWORD flags)
      -> HRESULT override {
      return m_buffer.lock(offsetToLock, sizeToLock, ppbData, flags);
    }

    auto STDMETHODCALLTYPE Unlock() -> HRESULT override { return m_buffer.unlock(); }

    void STDMETHODCALLTYPE PreLoad() override { m_buffer.preLoad(); }

    [[nodiscard]] auto     getCommonBuffer() noexcept -> D3D9CommonBuffer& { return m_buffer; }

  private:
    D3D9CommonBuffer m_buffer;
};

/// @brief Vertex buffer
class D3D9VertexBuffer final : public D3D9Buffer<IDirect3DVertexBuffer9> {

  public:
    /// ID for @ref findObject
    static constexpr GUID kObjectId = {
     .Data1 = 0x5B0E'71D4U,
     .Data2 = 0x3C62U,
     .Data3 = 0x4F18U,
     .Data4 = {0xA9U, 0x07U, 0x2EU, 0xD1U, 0x64U, 0x8BU, 0xF3U, 0x02U},
    };

    using D3D9Buffer::D3D9Buffer;

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override;

    auto STDMETHODCALLTYPE GetType() -> D3DRESOURCETYPE override;

    auto STDMETHODCALLTYPE GetDesc(D3DVERTEXBUFFER_DESC* pDesc) -> HRESULT override;
};

/// @brief Index buffer
class D3D9IndexBuffer final : public D3D9Buffer<IDirect3DIndexBuffer9> {

  public:
    /// ID for @ref findObject
    static constexpr GUID kObjectId = {
     .Data1 = 0x5B0E'71D4U,
     .Data2 = 0x3C62U,
     .Data3 = 0x4F18U,
     .Data4 = {0xA9U, 0x07U, 0x2EU, 0xD1U, 0x64U, 0x8BU, 0xF3U, 0x03U},
    };

    using D3D9Buffer::D3D9Buffer;

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override;

    auto STDMETHODCALLTYPE GetType() -> D3DRESOURCETYPE override;

    auto STDMETHODCALLTYPE GetDesc(D3DINDEXBUFFER_DESC* pDesc) -> HRESULT override;
};

/// @param buffer Pointer to a buffer object
/// @returns The common part of a buffer object, or null if there is no object
template <typename T>
[[nodiscard]] auto getCommonBuffer(const T& buffer) noexcept -> D3D9CommonBuffer* {
  return buffer != nullptr ? &buffer->getCommonBuffer() : nullptr;
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_BUFFER_HXX
