/// @file device_draw.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws and clears of the Direct3D 9 device
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <span>
#include <utility>

#include <com/include.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/constant_set.hxx>
#include <d3d9/device.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <d3d9/shader.hxx>
#include <d3d9/spec_data.hxx>
#include <d3d9/state.hxx>
#include <d3d9/stencil_bits.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/util.hxx>
#include <d3d9/vertex_declaration.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <util/bit.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

using enum D3D9DeviceDirtyFlag;

/// Where data of different kinds starts in a piece of the buffer. Enough for every index and for
/// every component of a vertex.
constexpr uint32t kUpDataAlignment = 4U;

constexpr auto    isEnabled(DWORD value) noexcept -> bool {
  return value != 0U;
}

// Rectangles

constexpr auto isEmpty(const RECT& rect) noexcept -> bool {
  return rect.left >= rect.right || rect.top >= rect.bottom;
}

/// @brief Takes note of the stencil bits that are set after a clear
/// @param area What is cleared, which can be larger than the surface
void noteStencilClear(D3D9Surface& surface, const RECT& area, uint32t value) noexcept {
  D3D9CommonTexture& texture = *surface.getCommonTexture();
  const VkExtent2D   Extent  = surface.getSurfaceExtent();

  const bool         bWhole  = area.left
                               <= 0
                               && area.top
                               <= 0
                               && dakt::cmp_greater_equal(area.right, Extent.width)
                               && dakt::cmp_greater_equal(area.bottom, Extent.height)
                               && texture.desc().mipLevels
                               == 1U
                               && texture.desc().arraySize
                               == 1U;

  if (bWhole) {
    texture.setStencilBits(value);
  } else {
    texture.addStencilBits(value);
  }
}

auto intersect(const RECT& a, const RECT& b) noexcept -> RECT {
  return {
   .left   = dakt::max(a.left, b.left),
   .top    = dakt::max(a.top, b.top),
   .right  = dakt::min(a.right, b.right),
   .bottom = dakt::min(a.bottom, b.bottom),
  };
}

/// @returns Whether all of a rectangle is inside of another one
constexpr auto contains(const RECT& outer, const RECT& inner) noexcept -> bool {
  return outer.left
         <= inner.left
         && outer.top
         <= inner.top
         && outer.right
         >= inner.right
         && outer.bottom
         >= inner.bottom;
}

auto toRect(const D3DRECT& rect) noexcept -> RECT {
  return {.left = rect.x1, .top = rect.y1, .right = rect.x2, .bottom = rect.y2};
}

auto toRect(const D3DVIEWPORT9& viewport) noexcept -> RECT {
  const auto Clamp = [](uint64t value) -> LONG {
    return static_cast<LONG>(dakt::min(value, uint64t{dakt::numeric_limits<int32t>::max()}));
  };

  return {
   .left   = Clamp(viewport.X),
   .top    = Clamp(viewport.Y),
   .right  = Clamp(uint64t{viewport.X} + viewport.Width),
   .bottom = Clamp(uint64t{viewport.Y} + viewport.Height),
  };
}

// Data of the application

auto toBytes(const void* data, usize size) noexcept -> dakt::span<const dakt::byte> {
  return {static_cast<const dakt::byte*>(data), size};
}

auto toBytes(const D3D9BufferSlice& slice) noexcept -> dakt::span<dakt::byte> {
  return {static_cast<dakt::byte*>(slice.mapPtr), slice.slice.length()};
}

/// @returns The memory that the application writes to when it locks a buffer
auto getMappedBytes(const D3D9CommonBuffer& buffer) noexcept -> dakt::span<const dakt::byte> {
  return toBytes(buffer.getMappedSlice()->mapPtr(), buffer.desc().size);
}

void copyBytes(dakt::span<dakt::byte> dst, dakt::span<const dakt::byte> src) noexcept {
  if (!src.empty()) {
    dakt::memcpy(dst.first(src.size()).data(), src.data(), src.size());
  }
}

constexpr auto getIndexSize(D3D9Format format) noexcept -> uint32t {
  return format == D3D9Format::kIndex16 ? sizeof(uint16t) : sizeof(uint32t);
}

/// @brief The vertices for a draw with data of the application
struct UpVertices {
    /// What the application has
    usize dataSize   = 0U;
    /// What the vertex declaration reads, which can be more
    usize bufferSize = 0U;
};

auto computeUpVertices(uint32t vertexCount, uint32t stride, uint32t declSize) noexcept
  -> UpVertices {
  return {
   .dataSize   = usize{vertexCount} * stride,
   .bufferSize = (usize{vertexCount - 1U} * stride) + dakt::max(declSize, stride),
  };
}

/// @brief Copies vertices, and zeroes any access buffer space
void fillUpVertices(dakt::span<dakt::byte> buffer, const void* data, const UpVertices& vertices) {
  // Pad out with 0 to make buffer range checks happy. Some games have components out of range in
  // the vertex decl that they don't read from the shader. My tests show that these are read back as
  // 0 always if out of range of the data size.
  copyBytes(buffer, toBytes(data, vertices.dataSize));
  dakt::ranges::fill(buffer.subspan(vertices.dataSize), dakt::byte{0U});
}

/// @brief The vertices of a stream that a draw copies
struct StreamCopy {
    dakt::span<const dakt::byte> source;
    /// Distance of the vertices in the source
    uint32t stride      = 0U;
    /// Distance of the vertices in the copy, and what is copied of each
    uint32t elementSize = 0U;
    /// Size of the copy, and where it starts
    uint32t size        = 0U;
    uint32t offset      = 0U;
};

/// @param state The state of the device
/// @param stream The stream
/// @param range The parameters of the draw
/// @param instanceCount Number of instances
auto computeStreamCopy(const D3D9DeviceState& state,
                       uint32t                stream,
                       const D3D9DrawRange&   range,
                       uint32t                instanceCount) noexcept -> StreamCopy {
  const D3D9VertexBufferBinding& binding = state.vertexBuffers[stream];

  if (binding.vertexBuffer == nullptr) [[unlikely]] {
    return {};
  }

  // Data for instances starts with the first one, whatever the first vertex is
  const bool    bInstanced = (state.streamFreq[stream] & D3DSTREAMSOURCE_INSTANCEDATA) != 0U;
  const int64t  First      = bInstanced ? 0 : int64t{range.firstVertex} + range.baseVertex;
  const uint32t Count      = bInstanced ? instanceCount : range.vertexCount;

  // This can be before the start of the buffer
  const auto   Memory      = getMappedBytes(binding.vertexBuffer->getCommonBuffer());
  const int64t Start       = int64t{binding.offset} + (First * binding.stride);

  StreamCopy   result;
  result.stride      = binding.stride;
  result.elementSize = dakt::min(binding.stride, state.vertexDecl->getSize(stream));

  // All vertices are out of bounds, or there is nothing to copy
  if (Start < 0 || dakt::cmp_greater_equal(Start, Memory.size()) || result.elementSize == 0U)
    [[unlikely]] {
    return result;
  }

  result.source           = Memory.subspan(static_cast<usize>(Start));

  // Copy all complete vertices, and what there is of the next one
  const uint64t Complete  = dakt::min(uint64t{Count}, result.source.size() / result.stride);
  const uint64t Remainder = Complete < Count ? result.source.size() % result.stride : 0U;

  result.size = static_cast<uint32t>((Complete * result.elementSize)
                                     + dakt::min(uint64t{result.elementSize}, Remainder));
  return result;
}

void copyStream(dakt::span<dakt::byte> dst, const StreamCopy& copy) noexcept {
  if (copy.stride == copy.elementSize) [[likely]] {
    copyBytes(dst, copy.source.first(copy.size));
    return;
  }

  usize source = 0U;

  for (usize offset = 0U; offset < copy.size; offset += copy.elementSize) {
    const usize Size = dakt::min(usize{copy.elementSize}, copy.size - offset);
    copyBytes(dst.subspan(offset), copy.source.subspan(source, Size));
    source += copy.stride;
  }
}

} // namespace

// Clears

auto STDMETHODCALLTYPE D3D9DeviceEx::Clear(
  DWORD count, const D3DRECT* pRects, DWORD flags, D3DCOLOR color, float z, DWORD stencil)
  -> HRESULT {
  constexpr DWORD kDepthStencil = D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL;

  if (count == 0U && pRects != nullptr) [[unlikely]] {
    return D3D_OK;
  }

  const auto Lock = lockDevice();
  bindFramebuffer();

  // D3DCLEAR_ZBUFFER and D3DCLEAR_STENCIL are invalid flags if there is no currently bound DS
  // (which can be the autoDS)
  if (m_state.depthStencil == nullptr && (flags & kDepthStencil) != 0U) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // Clear our viewport & scissor minified region
  RECT area = toRect(m_state.viewport);

  if (isEnabled(m_state.renderStates[D3DRS_SCISSORTESTENABLE])) {
    area = intersect(area, m_state.scissorRect);
  }

  if (isEmpty(area)) {
    return D3D_OK;
  }

  if (m_dlaa != nullptr) [[unlikely]] {
    observeDlaaClear(flags);
  }

  const ClearValues Values = {
   .color = dakt::bit_cast<VkClearValue>(unpackColor(color)),
   .depth = dakt::bit_cast<VkClearValue>(
     dakt::array<uint32t, 4>{dakt::bit_cast<uint32t>(z), stencil, 0U, 0U}),
  };

  const dakt::span<const D3DRECT> Rects(pRects, pRects != nullptr ? count : 0U);

  // No rectangles, or the first one encompasses everything
  if (Rects.empty() || contains(toRect(Rects.front()), area)) {
    clearTargets(area, flags, Values);
    return D3D_OK;
  }

  // Clear the application provided rects
  for (const D3DRECT& rect : Rects) {
    const RECT Part = intersect(toRect(rect), area);

    if (!isEmpty(Part)) {
      clearTargets(Part, flags, Values);
    }
  }

  return D3D_OK;
}

void D3D9DeviceEx::clearTargets(const RECT& area, DWORD flags, const ClearValues& values) {
  if (D3D9Surface* pDepth = m_state.depthStencil.ptr(); pDepth != nullptr) {
    VkImageAspectFlags aspects  = 0U;
    aspects                    |= (flags & D3DCLEAR_ZBUFFER) != 0U ? VK_IMAGE_ASPECT_DEPTH_BIT : 0U;
    aspects |= (flags & D3DCLEAR_STENCIL) != 0U ? VK_IMAGE_ASPECT_STENCIL_BIT : 0U;
    aspects &=
      lookupFormatInfo(pDepth->getCommonTexture()->getFormatMapping().format())->aspectMask;

    if (aspects != 0U) {
      clearView(pDepth->getDepthStencilView(true), area, aspects, values.depth);
    }

    if ((aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
      // The second word is the stencil value
      const auto Words = dakt::bit_cast<dakt::array<uint32t, 4>>(values.depth);
      noteStencilClear(*pDepth, area, Words[1U] & kAllStencilBits);
      m_dirty.set(kStencilBits);
    }
  }

  if ((flags & D3DCLEAR_TARGET) == 0U) {
    return;
  }

  const bool bSrgb = isEnabled(m_state.renderStates[D3DRS_SRGBWRITEENABLE]);

  for (uint32t i = 0U; i < caps::kMaxSimultaneousRenderTargets; i++) {
    if (!hasRenderTargetBound(i)) {
      continue;
    }

    D3D9Surface&             surface = *m_state.renderTargets[i].ptr();
    const Rc<SwvkImageView>& view    = surface.getRenderTargetView(bSrgb);

    if (view != nullptr) [[likely]] {
      clearView(view, area, VK_IMAGE_ASPECT_COLOR_BIT, values.color);

      if (surface.getCommonTexture()->isAutomaticMip()) {
        markTextureMipsDirty(*surface.getCommonTexture());
      }
    }
  }
}

void D3D9DeviceEx::clearView(const Rc<SwvkImageView>& view,
                             const RECT&              area,
                             VkImageAspectFlags       aspects,
                             const VkClearValue&      value) {
  // A Hat in Time and other UE3 games only gets partial clears here because of an oversized rt
  // height due to their weird alignment... This works around that.
  constexpr uint32t kLenientAlignment = 8U;

  // Targets can be smaller than the viewport
  const VkExtent3D Size               = view->mipLevelExtent(0U);
  const RECT       Part               = intersect(area,
                                                  {.left   = 0,
                                                   .top    = 0,
                                                   .right  = static_cast<LONG>(Size.width),
                                                   .bottom = static_cast<LONG>(Size.height)});

  if (isEmpty(Part)) [[unlikely]] {
    return;
  }

  const VkOffset3D Offset    = {.x = Part.left, .y = Part.top, .z = 0};
  const VkExtent3D Extent    = {.width  = static_cast<uint32t>(Part.right - Part.left),
                                .height = static_cast<uint32t>(Part.bottom - Part.top),
                                .depth  = 1U};

  const uint32t    Alignment = m_options.lenientClear ? kLenientAlignment : 1U;

  if (Offset.x
      == 0
      && Offset.y
      == 0
      && align(Extent.width, Alignment)
      == align(Size.width, Alignment)
      && align(Extent.height, Alignment)
      == align(Size.height, Alignment)) {
    emitCs([cView = view, cAspects = aspects, cValue = value](SwvkContext* context) -> void {
      context->clearRenderTarget(SwvkAttachment{.view = cView}, cAspects, cValue, 0U);
    });
  } else {
    emitCs([cView = view, cOffset = Offset, cExtent = Extent, cAspects = aspects, cValue = value](
             SwvkContext* context) -> void {
      context->clearImageView(cView, cOffset, cExtent, cAspects, cValue);
    });
  }
}

// Draws

auto STDMETHODCALLTYPE D3D9DeviceEx::DrawPrimitive(D3DPRIMITIVETYPE primitiveType,
                                                   UINT             startVertex,
                                                   UINT             primitiveCount) -> HRESULT {
  const auto Lock = lockDevice();

  if (m_state.vertexDecl == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (primitiveCount == 0U) [[unlikely]] {
    return D3D_OK;
  }

  D3D9DrawRange range;
  range.firstVertex                = startVertex;
  range.vertexCount                = getVertexCount(primitiveType, primitiveCount);

  const D3D9PerDrawUpload Uploaded = uploadPerDrawData(range);
  prepareDraw(primitiveType, !Uploaded.vertices, false);

  // Tests on Windows show that D3D9 does not do non-indexed instanced draws
  const VkDrawIndirectCommand Draw = {
   .vertexCount   = range.vertexCount,
   .instanceCount = 1U,
   .firstVertex   = range.firstVertex,
   .firstInstance = 0U,
  };

  void* pStorage = nullptr;

  // Batch draws without state changes if possible
  if (m_cs_data_type == D3D9CmdType::kDraw) {
    pStorage = m_cs_chunk->pushData(*m_cs_data, 1U);
  }

  if (pStorage == nullptr) {
    pStorage = emitCsCmd<VkDrawIndirectCommand>(
                 D3D9CmdType::kDraw,
                 1U,
                 [](SwvkContext* context, dakt::span<const VkDrawIndirectCommand> draws) -> void {
                   context->draw(draws);
                 })
                 ->first();
  }

  dakt::construct_at(static_cast<VkDrawIndirectCommand*>(pStorage), Draw);
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::DrawIndexedPrimitive(D3DPRIMITIVETYPE type,
                                                          INT              baseVertexIndex,
                                                          UINT             minVertexIndex,
                                                          UINT             numVertices,
                                                          UINT             startIndex,
                                                          UINT             primCount) -> HRESULT {
  const auto    Lock  = lockDevice();
  SwvkFrameLog& log   = m_device->frameLog();
  const int64t  Start = log.timesDraws() ? SwvkFrameLog::now() : 0;

  if (m_state.vertexDecl == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (primCount == 0U || numVertices == 0U) [[unlikely]] {
    return D3D_OK;
  }

  D3D9DrawRange range = {
   .firstVertex = minVertexIndex,
   .vertexCount = numVertices,
   .firstIndex  = startIndex,
   .indexCount  = getVertexCount(type, primCount),
   .baseVertex  = baseVertexIndex,
  };

  const D3D9PerDrawUpload Uploaded = uploadPerDrawData(range);
  prepareDraw(type, !Uploaded.vertices, !Uploaded.indices);

  if (m_dlaa != nullptr && m_dlaa->isObject && !Uploaded.vertices && !Uploaded.indices)
    [[unlikely]] {
    observeDlaaObject(type, range);
  }

  const VkDrawIndexedIndirectCommand Draw = {
   .indexCount    = range.indexCount,
   .instanceCount = getInstanceCount(),
   .firstIndex    = range.firstIndex,
   .vertexOffset  = range.baseVertex,
   .firstInstance = 0U,
  };

  void* pStorage = nullptr;

  // Batch draws without state changes if possible
  if (m_cs_data_type == D3D9CmdType::kDrawIndexed) {
    pStorage = m_cs_chunk->pushData(*m_cs_data, 1U);
  }

  if (pStorage == nullptr) {
    pStorage =
      emitCsCmd<VkDrawIndexedIndirectCommand>(
        D3D9CmdType::kDrawIndexed,
        1U,
        [this](SwvkContext* context, dakt::span<VkDrawIndexedIndirectCommand> draws) -> void {
          // If instancing is enabled for any vertex binding, but none of the instanced bindings are
          // actually used, make sure to only draw a single instance anyway. If instancing is
          // disabled, we don't need to do anything because getInstanceCount will have returned 1
          // anyway. It is not possible for instancing state of any bindings to change without also
          // issuing extra CS commands, so this is safe.
          if (m_ia_state.streamsInstanced
              != 0U
              && (m_ia_state.streamsInstanced & m_ia_state.streamsUsed)
              == 0U) [[unlikely]] {
            for (VkDrawIndexedIndirectCommand& draw : draws) {
              draw.instanceCount = 1U;
            }
          }

          context->drawIndexed(draws);
        })
        ->first();
  }

  dakt::construct_at(static_cast<VkDrawIndexedIndirectCommand*>(pStorage), Draw);

  if (Start != 0) [[unlikely]] {
    log.addDraw(Start);
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::DrawPrimitiveUP(D3DPRIMITIVETYPE primitiveType,
                                                     UINT             primitiveCount,
                                                     const void*      pVertexStreamZeroData,
                                                     UINT vertexStreamZeroStride) -> HRESULT {
  const auto Lock = lockDevice();

  if (vertexStreamZeroStride == 0U || m_state.vertexDecl == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (primitiveCount == 0U) [[unlikely]] {
    return D3D_OK;
  }

  prepareDraw(primitiveType, false, false);

  const uint32t    VertexCount = getVertexCount(primitiveType, primitiveCount);
  const UpVertices Vertices =
    computeUpVertices(VertexCount, vertexStreamZeroStride, m_state.vertexDecl->getSize(0U));

  const D3D9BufferSlice Memory = allocUpBuffer(Vertices.bufferSize);
  fillUpVertices(toBytes(Memory), pVertexStreamZeroData, Vertices);

  emitCs([cSlice = Memory.slice, cStride = vertexStreamZeroStride, cVertexCount = VertexCount](
           SwvkContext* context) mutable -> void {
    // Tests on Windows show that D3D9 does not do non-indexed instanced draws
    const VkDrawIndirectCommand Draw = {
     .vertexCount = cVertexCount, .instanceCount = 1U, .firstVertex = 0U, .firstInstance = 0U};

    context->bindVertexBuffer(0U, dakt::move(cSlice), cStride);
    context->draw(dakt::span(&Draw, 1U));
    context->bindVertexBuffer(0U, SwvkBufferSlice(), 0U);
  });

  resetFirstStream();
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE primitiveType,
                                                            UINT             minVertexIndex,
                                                            UINT             numVertices,
                                                            UINT             primitiveCount,
                                                            const void*      pIndexData,
                                                            D3DFORMAT        indexDataFormat,
                                                            const void*      pVertexStreamZeroData,
                                                            UINT             vertexStreamZeroStride)
  -> HRESULT {
  const auto Lock = lockDevice();

  if (vertexStreamZeroStride == 0U || m_state.vertexDecl == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (primitiveCount == 0U || numVertices == 0U) [[unlikely]] {
    return D3D_OK;
  }

  prepareDraw(primitiveType, false, false);

  const auto       IndexFormat = static_cast<D3D9Format>(indexDataFormat);
  const uint32t    IndexCount  = getVertexCount(primitiveType, primitiveCount);
  const usize      IndicesSize = usize{IndexCount} * getIndexSize(IndexFormat);

  const UpVertices Vertices    = computeUpVertices(
    minVertexIndex + numVertices, vertexStreamZeroStride, m_state.vertexDecl->getSize(0U));

  // The indices have to be aligned, whatever the size of the vertices is
  const usize                  IndexOffset = align(Vertices.bufferSize, usize{kUpDataAlignment});

  const D3D9BufferSlice        Memory      = allocUpBuffer(IndexOffset + IndicesSize);
  const dakt::span<dakt::byte> Bytes       = toBytes(Memory);
  fillUpVertices(Bytes.first(IndexOffset), pVertexStreamZeroData, Vertices);
  copyBytes(Bytes.subspan(IndexOffset), toBytes(pIndexData, IndicesSize));

  emitCs([this,
          cVertices      = Memory.slice.subSlice(0U, Vertices.bufferSize),
          cIndices       = Memory.slice.subSlice(IndexOffset, IndicesSize),
          cStride        = vertexStreamZeroStride,
          cIndexType     = decodeIndexType(IndexFormat),
          cIndexCount    = IndexCount,
          cInstanceCount = getInstanceCount()](SwvkContext* context) mutable -> void {
    const bool bInstanced = (m_ia_state.streamsInstanced & m_ia_state.streamsUsed) != 0U;

    const VkDrawIndexedIndirectCommand Draw = {
     .indexCount    = cIndexCount,
     .instanceCount = bInstanced ? cInstanceCount : 1U,
     .firstIndex    = 0U,
     .vertexOffset  = 0,
     .firstInstance = 0U,
    };

    context->bindVertexBuffer(0U, dakt::move(cVertices), cStride);
    context->bindIndexBuffer(dakt::move(cIndices), cIndexType);
    context->drawIndexed(dakt::span(&Draw, 1U));
    context->bindVertexBuffer(0U, SwvkBufferSlice(), 0U);
    context->bindIndexBuffer(SwvkBufferSlice(), VK_INDEX_TYPE_UINT32);
  });

  resetFirstStream();
  m_state.indices = nullptr;
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::ProcessVertices(UINT /*srcStartIndex*/,
                                                     UINT /*destIndex*/,
                                                     UINT /*vertexCount*/,
                                                     IDirect3DVertexBuffer9*      pDestBuffer,
                                                     IDirect3DVertexDeclaration9* pVertexDecl,
                                                     DWORD /*flags*/) -> HRESULT {
  constexpr uint32t kModel3 = 3U;

  const auto        Lock    = lockDevice();

  if (pDestBuffer == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // When vertex shader 3.0 or above is set as the current vertex shader, the output vertex
  // declaration must be present.
  if (useProgrammableVs()
      && pVertexDecl
      == nullptr
      && m_state.vertexShader->getCommonShader().getInfo().getVersion().major
      >= kModel3) {
    return D3DERR_INVALIDCALL;
  }

  // Software vertex processing is not ported. This is what upstream does on a graphics card that
  // cannot write to buffers in vertex shaders.
  static bool errorShown = false;

  if (!dakt::exchange(errorShown, true)) {
    Logger::error("D3D9DeviceEx::ProcessVertices: Software vertex processing is not supported");
  }

  return D3D_OK;
}

void D3D9DeviceEx::resetFirstStream() {
  D3D9VertexBufferBinding& binding = m_state.vertexBuffers[0U];
  binding.vertexBuffer             = nullptr;
  binding.offset                   = 0U;
  binding.length                   = 0U;
  binding.stride                   = 0U;
}

auto D3D9DeviceEx::getInstanceCount() const noexcept -> uint32t {
  constexpr UINT kCountMask = 0x7F'FFFFU;
  return m_vb_slot_tracking.instanced != 0U ? dakt::max(m_state.streamFreq[0U] & kCountMask, 1U)
                                            : 1U;
}

// Data that comes with a draw

auto D3D9DeviceEx::allocUpBuffer(VkDeviceSize size) -> D3D9BufferSlice {
  if (m_up_buffer == nullptr || size > kUpBufferSize) [[unlikely]] {
    Rc<SwvkBuffer> buffer = m_device->createBuffer(
      {
       .size      = dakt::max(kUpBufferSize, size),
       .usage     = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
       .stages    = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
       .access    = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT,
       .debugName = "UP buffer",
      },
      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
        | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
        | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    void* pMemory = buffer->mapPtr(0U);

    if (size > kUpBufferSize) {
      // Temporary buffer
      return {.slice = SwvkBufferSlice(dakt::move(buffer), 0U, size), .mapPtr = pMemory};
    }

    m_up_buffer         = dakt::move(buffer);
    m_up_buffer_map_ptr = pMemory;
  }

  const VkDeviceSize AlignedSize = align(size, VkDeviceSize{kCacheLineSize});

  if (m_up_buffer_offset + AlignedSize > kUpBufferSize) [[unlikely]] {
    m_up_buffer_offset               = 0U;
    Rc<SwvkResourceAllocation> slice = m_up_buffer->allocateStorage();

    if (slice != nullptr) [[likely]] {
      m_up_buffer_map_ptr = slice->mapPtr();

      emitCs(
        [cBuffer = m_up_buffer, cSlice = dakt::move(slice)](SwvkContext* context) mutable -> void {
          context->invalidateBuffer(cBuffer, dakt::move(cSlice));
        });
    } else {
      // Without memory, the only way to write to the buffer is to wait until nobody reads it
      (void)waitForResource(*m_up_buffer, getCurrentSequenceNumber(), 0U);
    }
  }

  const D3D9BufferSlice Result = {
   .slice = SwvkBufferSlice(m_up_buffer, m_up_buffer_offset, size),
   .mapPtr =
     dakt::next(static_cast<char*>(m_up_buffer_map_ptr), static_cast<ptrdifft>(m_up_buffer_offset)),
  };

  m_up_buffer_offset += AlignedSize;
  return Result;
}

auto D3D9DeviceEx::uploadPerDrawData(D3D9DrawRange& range) -> D3D9PerDrawUpload {
  const uint32t UsedStreams = m_state.vertexDecl->getStreamMask() & m_vb_slot_tracking.bound;
  const D3D9CommonBuffer* pIndices =
    m_state.indices != nullptr ? &m_state.indices->getCommonBuffer() : nullptr;

  D3D9PerDrawUpload result = {
   .vertices = UsedStreams == m_vb_slot_tracking.uploadPerDraw,
   .indices  = range.indexCount != 0U && pIndices != nullptr && pIndices->doPerDrawUpload(),
  };

  if (!result.vertices && !result.indices) [[likely]] {
    return result;
  }

  // The UP buffer allocator will invalidate, so we can only use 1 UP buffer slice per draw. First
  // we calculate the size of that UP buffer slice and store all sizes and offsets into it.
  dakt::array<StreamCopy, caps::kMaxStreams> copies    = {};
  const uint32t                              Streams   = result.vertices ? UsedStreams : 0U;
  uint32t                                    totalSize = 0U;

  for (const uint32t Stream : bit::BitMask(Streams)) {
    StreamCopy& copy = copies[Stream];
    copy             = computeStreamCopy(m_state, Stream, range, getInstanceCount());
    copy.offset      = align(totalSize, kUpDataAlignment);
    totalSize        = copy.offset + copy.size;
  }

  dakt::span<const dakt::byte> indices;
  uint32t                      indexOffset = 0U;

  if (result.indices) {
    const uint32t IndexSize = getIndexSize(pIndices->desc().format);
    const auto    Memory    = getMappedBytes(*pIndices);
    const usize   Offset    = usize{range.firstIndex} * IndexSize;

    if (Offset < Memory.size()) {
      indices     = Memory.subspan(Offset);
      indices     = indices.first(dakt::min(indices.size(), usize{range.indexCount} * IndexSize));
      indexOffset = align(totalSize, kUpDataAlignment);
      totalSize   = indexOffset + static_cast<uint32t>(indices.size());
    }
  }

  if (totalSize == 0U) [[unlikely]] {
    return {};
  }

  const D3D9BufferSlice        Memory = allocUpBuffer(totalSize);
  const dakt::span<dakt::byte> Bytes  = toBytes(Memory);

  // Now copy the actual data and bind it
  if (result.vertices) {
    for (const uint32t Stream : bit::BitMask(Streams)) {
      const StreamCopy& copy = copies[Stream];
      copyStream(Bytes.subspan(copy.offset, copy.size), copy);

      emitCs([cStream = Stream,
              cSlice  = Memory.slice.subSlice(copy.offset, copy.size),
              cStride = copy.elementSize](SwvkContext* context) mutable -> void {
        context->bindVertexBuffer(cStream, dakt::move(cSlice), cStride);
      });

      m_dirty.set(kVertexBuffers);
    }

    // Change the draw call parameters to reflect the changed vertex buffers
    if (range.indexCount != 0U) {
      range.baseVertex = static_cast<int32t>(0U - range.firstVertex);
    } else {
      range.firstVertex = 0U;
    }
  }

  if (result.indices) {
    copyBytes(Bytes.subspan(indexOffset), indices);

    emitCs([cSlice = indices.empty() ? SwvkBufferSlice()
                                     : Memory.slice.subSlice(indexOffset, indices.size()),
            cIndexType =
              indices.empty() ? VK_INDEX_TYPE_UINT32 : decodeIndexType(pIndices->desc().format)](
             SwvkContext* context) mutable -> void {
      context->bindIndexBuffer(dakt::move(cSlice), cIndexType);
    });

    m_dirty.set(kIndexBuffer);

    // Change the draw call parameters to reflect the changed index buffer
    range.firstIndex = 0U;
  }

  return result;
}

// State

void D3D9DeviceEx::prepareDraw(D3DPRIMITIVETYPE primitiveType,
                               bool             uploadVertices,
                               bool             uploadIndices) {
  if (m_dlaa != nullptr) [[unlikely]] {
    observeDlaaDraw();
  }

  // Need to update texture masks for FFPS early so that we properly track hazards
  if (!useProgrammablePs() && m_dirty.test(kFfPixelShader)) [[unlikely]] {
    updateFixedFunctionPs();
  }

  if ((m_texture_slot_tracking.unresolvableHazardRt | m_texture_slot_tracking.unresolvableHazardDs)
      != 0U) [[unlikely]] {
    emitFeedbackLoopBarriers();
  }

  const D3D9ShaderMasks PsMasks      = psShaderMasks();
  const D3D9ShaderMasks VsMasks      = vsShaderMasks();
  const uint32t         UsedSamplers = PsMasks.samplerMask | VsMasks.samplerMask;
  const uint32t         UsedTextures = m_texture_slot_tracking.bound & UsedSamplers;

  if (m_dlaa_lod_bias != 0.0F) [[unlikely]] {
    trackExplicitLod(PsMasks.explicitLodMask | VsMasks.explicitLodMask, UsedTextures);
  }

  prepareResources(UsedTextures, uploadVertices, uploadIndices);
  prepareState(UsedSamplers);

  updatePointMode(primitiveType == D3DPT_POINTLIST);

  prepareShaders(UsedTextures);

  if (m_dirty.test(kDepthBounds)) [[unlikely]] {
    bindDepthBounds();
  }

  // These depend on what all of the above has changed

  if (m_dirty.test(kSpecializationEntries)) {
    bindSpecConstants();
  }

  if (uploadVertices && m_dirty.test(kVertexBuffers)) [[unlikely]] {
    m_dirty.clr(kVertexBuffers);

    for (uint32t i = 0U; i < caps::kMaxStreams; i++) {
      bindVertexBuffer(i);
    }
  }

  if (uploadIndices && m_dirty.test(kIndexBuffer)) [[unlikely]] {
    m_dirty.clr(kIndexBuffer);
    bindIndices();
  }

  if (m_dirty.any(kPushDataShared, kPushDataVs, kPushDataFfvs, kPushDataFfps)) {
    bindPushData();
  }

  bindPrimitiveType(primitiveType);
}

void D3D9DeviceEx::prepareResources(uint32t usedTextures, bool uploadVertices, bool uploadIndices) {
  if (uploadVertices) [[likely]] {
    const uint32t Streams = m_vb_slot_tracking.needsUpload & m_state.vertexDecl->getStreamMask();

    for (const uint32t Stream : bit::BitMask(Streams)) {
      D3D9VertexBuffer* pBuffer = m_state.vertexBuffers[Stream].vertexBuffer.ptr();

      if (pBuffer != nullptr && pBuffer->getCommonBuffer().needsUpload()) [[likely]] {
        flushBuffer(pBuffer->getCommonBuffer());
      }
    }

    m_vb_slot_tracking.needsUpload =
      static_cast<uint16t>(m_vb_slot_tracking.needsUpload & ~Streams);
  }

  if (const uint32t Slots = m_texture_slot_tracking.needsUpload & usedTextures; Slots != 0U)
    [[unlikely]] {
    uploadManagedTextures(Slots);
  }

  if (const uint32t Slots = m_texture_slot_tracking.needsMipGen & usedTextures; Slots != 0U)
    [[unlikely]] {
    generateTextureMips(Slots);
  }

  if (uploadIndices
      && m_state.indices
      != nullptr
      && m_state.indices->getCommonBuffer().needsUpload()) [[unlikely]] {
    flushBuffer(m_state.indices->getCommonBuffer());
  }
}

void D3D9DeviceEx::prepareState(uint32t usedSamplers) {
  if (m_dirty.test(kFog)) [[unlikely]] {
    updateFog();
  }

  if (m_dirty.test(kFramebuffer)) [[unlikely]] {
    bindFramebuffer();
  }

  if (m_dirty.test(kViewportScissor)) [[unlikely]] {
    bindViewportAndScissor();
  }

  // A sampler without a texture stays dirty
  if (const uint32t Slots =
        m_texture_slot_tracking.samplerStateDirty & m_texture_slot_tracking.bound & usedSamplers;
      Slots != 0U) [[unlikely]] {
    undirtySamplers(Slots);
  }

  if (const uint32t Slots = m_texture_slot_tracking.textureDirty & usedSamplers; Slots != 0U)
    [[likely]] {
    undirtyTextures(Slots);
  }

  if (m_dirty.test(kBlendState)) [[unlikely]] {
    bindBlendState();
  }

  if (m_dirty.test(kDepthStencilState)) [[unlikely]] {
    bindDepthStencilState();
  }

  if (m_dirty.test(kStencilBits)) [[unlikely]] {
    trackStencilBits();
  }

  if (m_dirty.test(kRasterizerState)) [[unlikely]] {
    bindRasterizerState();
  }

  if (m_dirty.test(kDepthBias)) [[unlikely]] {
    bindDepthBias();
  }

  if (m_dirty.test(kMultiSampleState)) [[unlikely]] {
    bindMultiSampleState();
  }

  if (m_dirty.test(kAlphaTestState)) [[unlikely]] {
    bindAlphaTestState();
  }

  if (m_dirty.test(kClipPlanes)) [[unlikely]] {
    updateClipPlanes();
  }
}

void D3D9DeviceEx::prepareShaders(uint32t usedTextures) {
  bool dirty = false;

  if (useProgrammableVs()) [[likely]] {
    updateShaderConstants(D3D9ShaderType::kVertexShader);

    dirty = m_spec_data.setVsBoolConstants(
      m_state.vsConsts->bConsts[0U]
      & getConstantSet(D3D9ShaderType::kVertexShader).shaderConstantsInfo.boolMask);
  } else {
    updateFixedFunctionVs();
  }

  if (m_dirty.test(kInputLayout)) [[unlikely]] {
    bindInputLayout();
  }

  if (useProgrammablePs()) [[likely]] {
    updatePixelShaderConstants();

    dirty = m_spec_data.setPsBoolConstants(
              m_state.psConsts->bConsts[0U]
              & getConstantSet(D3D9ShaderType::kPixelShader).shaderConstantsInfo.boolMask)
            || dirty;
  }

  const D3D9TextureSlotTracking& tracking = m_texture_slot_tracking;
  // Slots without a texture, and those that no shader uses
  const uint32t Unused                    = ~usedTextures;

  dirty = m_spec_data.setSamplerProjectionMask(tracking.projected & usedTextures) || dirty;
  dirty = m_spec_data.setPsSamplers(tracking.textureType,
                                    Unused,
                                    useProgrammablePs() ? tracking.fetch4 : 0U,
                                    tracking.depth,
                                    tracking.drefClamp)
          || dirty;
  dirty = m_spec_data.setVsSamplers(Unused, tracking.depth, tracking.drefClamp) || dirty;

  if (dirty) {
    m_dirty.set(kSpecializationEntries);
  }

  if (m_dirty.test(kSharedPixelShaderData)) [[unlikely]] {
    bindSharedPixelShaderData();
  }
}

DAKTLIB_END_NAMESPACE_SWVK
