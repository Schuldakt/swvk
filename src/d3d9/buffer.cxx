/// @file buffer.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Vertex and index buffer objects
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/include.hxx>
#include <d3d9/object_lookup.hxx>
#include <log/log.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

auto STDMETHODCALLTYPE D3D9VertexBuffer::QueryInterface(REFIID riid, void** ppvObject) -> HRESULT {
  // The device asks for this with every call that takes the object
  if (isObjectQuery(riid, kObjectId) && ppvObject != nullptr) [[likely]] {
    *ppvObject = this;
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
      == __uuidof(IDirect3DVertexBuffer9)) {
    *ppvObject = ref<IDirect3DVertexBuffer9>(this);
    return S_OK;
  }

  if (logQueryInterfaceError(__uuidof(IDirect3DVertexBuffer9), riid)) {
    Logger::warn("D3D9VertexBuffer::QueryInterface: Unknown interface query");
    Logger::warn(str::format(riid));
  }

  return E_NOINTERFACE;
}

auto STDMETHODCALLTYPE D3D9VertexBuffer::GetType() -> D3DRESOURCETYPE {
  return D3DRTYPE_VERTEXBUFFER;
}

auto STDMETHODCALLTYPE D3D9VertexBuffer::GetDesc(D3DVERTEXBUFFER_DESC* pDesc) -> HRESULT {
  if (pDesc == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  const D3D9BufferDesc& desc = getCommonBuffer().desc();

  pDesc->Format              = static_cast<D3DFORMAT>(desc.format);
  pDesc->Type                = desc.type;
  pDesc->Usage               = desc.usage;
  pDesc->Pool                = desc.pool;
  pDesc->Size                = desc.size;
  pDesc->FVF                 = desc.fvf;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9IndexBuffer::QueryInterface(REFIID riid, void** ppvObject) -> HRESULT {
  // The device asks for this with every call that takes the object
  if (isObjectQuery(riid, kObjectId) && ppvObject != nullptr) [[likely]] {
    *ppvObject = this;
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
      == __uuidof(IDirect3DIndexBuffer9)) {
    *ppvObject = ref<IDirect3DIndexBuffer9>(this);
    return S_OK;
  }

  if (logQueryInterfaceError(__uuidof(IDirect3DIndexBuffer9), riid)) {
    Logger::warn("D3D9IndexBuffer::QueryInterface: Unknown interface query");
    Logger::warn(str::format(riid));
  }

  return E_NOINTERFACE;
}

auto STDMETHODCALLTYPE D3D9IndexBuffer::GetType() -> D3DRESOURCETYPE {
  return D3DRTYPE_INDEXBUFFER;
}

auto STDMETHODCALLTYPE D3D9IndexBuffer::GetDesc(D3DINDEXBUFFER_DESC* pDesc) -> HRESULT {
  if (pDesc == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  const D3D9BufferDesc& desc = getCommonBuffer().desc();

  pDesc->Format              = static_cast<D3DFORMAT>(desc.format);
  pDesc->Type                = desc.type;
  pDesc->Usage               = desc.usage;
  pDesc->Pool                = desc.pool;
  pDesc->Size                = desc.size;

  return D3D_OK;
}

DAKTLIB_END_NAMESPACE_SWVK
