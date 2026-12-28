/// @file input_layout.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Vertex layouts for the backend, made from a vertex declaration and the inputs of a shader
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <ranges>
#include <span>

#include <com/include.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/include.hxx>
#include <d3d9/input_layout.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/util.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/hash.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// An element as one number. It has no padding, so equal numbers mean equal elements.
auto toNumber(const D3DVERTEXELEMENT9& element) noexcept -> uint64t {
  return dakt::bit_cast<uint64t>(element);
}

/// @returns For each input of the shader the last element with its semantic, or nothing
auto mapElements(dakt::span<const D3DVERTEXELEMENT9> elements, const D3D9InputSignature& signature)
  -> dakt::array<const D3DVERTEXELEMENT9*, D3D9InputLayout::kMaxAttributes> {
  using dxbc_spv::sm3::Semantic;
  using dxbc_spv::sm3::SemanticUsage;

  dakt::array<const D3DVERTEXELEMENT9*, D3D9InputLayout::kMaxAttributes> result = {};

  for (const D3DVERTEXELEMENT9& element : elements) {
    const auto Usage = dakt::bit_cast<SemanticUsage>(element.Usage);
    const auto Index = signature.find(Semantic{
     .usage = Usage == SemanticUsage::kPositionT ? SemanticUsage::kPosition : Usage,
     .index = element.UsageIndex,
    });

    if (Index.has_value()) {
      result[*Index] = &element;
    }
  }

  return result;
}

auto makeAttribute(uint32t location, const D3DVERTEXELEMENT9* element) noexcept
  -> SwvkVertexAttribute {
  if (element == nullptr) [[unlikely]] {
    return {
     .location = location,
     .binding  = D3D9InputLayout::kNullStream,
     .format   = VK_FORMAT_R32G32B32A32_SFLOAT,
     .offset   = 0U,
    };
  }

  return {
   .location = location,
   .binding  = element->Stream,
   .format   = decodeDecltype(static_cast<D3DDECLTYPE>(element->Type)),
   .offset   = element->Offset,
  };
}

/// @param stream The stream, or @ref D3D9InputLayout::kNullStream
/// @param extent Number of bytes that the attributes read
/// @param frequencies The stream frequencies
auto makeBinding(uint32t                                   stream,
                 uint32t                                   extent,
                 dakt::span<const UINT, caps::kMaxStreams> frequencies) noexcept
  -> SwvkVertexBinding {
  if (stream == D3D9InputLayout::kNullStream) [[unlikely]] {
    // Dummy binding, just fetch the same null value
    return {
     .binding   = stream,
     .extent    = extent,
     .inputRate = VK_VERTEX_INPUT_RATE_INSTANCE,
     .divisor   = 0U,
    };
  }

  // Remove instance packed-in flags in the data
  constexpr UINT kDivisorMask = 0x7F'FFFFU;
  const UINT     uiFrequency  = frequencies[stream];
  const bool     bInstanced   = (uiFrequency & D3DSTREAMSOURCE_INSTANCEDATA) != 0U;

  return {
   .binding   = stream,
   .extent    = extent,
   .inputRate = bInstanced ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX,
   .divisor   = bInstanced ? uiFrequency & kDivisorMask : 0U,
  };
}

} // namespace

auto makeInputLayout(dakt::span<const D3DVERTEXELEMENT9>       elements,
                     const D3D9InputSignature&                 signature,
                     dakt::span<const UINT, caps::kMaxStreams> frequencies) -> D3D9InputLayout {
  D3D9InputLayout result;
  const auto      Mapping = mapElements(elements, signature);
  dakt::array<uint32t, D3D9InputLayout::kNullStream + 1U> extents = {};

  result.attributeCount                                           = signature.size();

  for (uint32t i = 0U; i < result.attributeCount; i++) {
    const SwvkVertexAttribute Attribute  = makeAttribute(i, Mapping[i]);
    const uint32t             Size       = lookupFormatInfo(Attribute.format)->elementSize;

    result.attributes[i]                 = SwvkVertexInput(Attribute);
    uint32t& extent                      = extents[Attribute.binding];
    extent                               = dakt::max(extent, Attribute.offset + Size);
    result.streamMask                   |= 1U << Attribute.binding;
  }

  // Set up compacted bindings for all streams referenced by the attributes, including a dummy null
  // binding if necessary
  for (const uint32t Stream : bit::BitMask(result.streamMask)) {
    result.bindings[result.bindingCount++] =
      SwvkVertexInput(makeBinding(Stream, extents[Stream], frequencies));
  }

  return result;
}

auto D3D9InputLayoutCache::makeObjectId() noexcept -> uint32t {
  static dakt::atomic<uint32t> lastId = {0U};
  return lastId.fetch_add(1U) + 1U;
}

auto D3D9InputLayoutCache::get(dakt::span<const D3DVERTEXELEMENT9>       elements,
                               const D3D9InputSignature&                 signature,
                               dakt::span<const UINT, caps::kMaxStreams> frequencies,
                               uint32t instanced) -> const D3D9InputLayout& {
  Frequencies   divisors = {};
  SwvkHashState state;
  state.add(signature.hash());

  for (const D3DVERTEXELEMENT9& element : elements) {
    state.add(toNumber(element));
  }

  for (const uint32t Stream : bit::BitMask(instanced)) {
    divisors[Stream] = frequencies[Stream];
    state.add(divisors[Stream]);
  }

  const usize Hash         = state.value();
  const auto [First, Last] = m_layouts.equal_range(Hash);

  for (const auto& [hash, entry] : dakt::ranges::subrange(First, Last)) {
    if (entry.signature
        == signature
        && entry.frequencies
        == divisors
        && dakt::ranges::equal(entry.elements, elements, {}, toNumber, toNumber)) [[likely]] {
      return entry.layout;
    }
  }

  return m_layouts
    .emplace(Hash,
             Entry{
              .elements    = D3D9VertexElements(elements.begin(), elements.end()),
              .signature   = signature,
              .frequencies = divisors,
              .layout      = makeInputLayout(elements, signature, divisors),
             })
    ->second.layout;
}

DAKTLIB_END_NAMESPACE_SWVK
