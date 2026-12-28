/// @file constant_copy.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Packs the shader constants a shader uses into constant buffers
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <emmintrin.h>
#include <xmmintrin.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_set>
#include <utility>

#include <d3d9/constant_copy.hxx>
#include <swtor-vk/hash.hxx>
#include <util/bit.hxx>
#include <util/math.hxx>
#include <util/small_vector.hxx>
#include <util/thread.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Size of a float or integer constant, and of an SSE register
constexpr usize kVectorSize = 16U;

static_assert(sizeof(Vector4) == kVectorSize && sizeof(Vector4i) == kVectorSize);

/// @brief A run of consecutive set bits
struct BitRun {
    uint32t index = 0U;
    uint32t count = 0U;
};

/// @brief Removes the lowest run of set bits from a mask
/// @param mask The mask, not 0
auto takeBitRun(uint32t& mask) noexcept -> BitRun {
  const uint32t Index = bit::tzCnt(mask);
  // Adding the lowest bit carries through the whole run
  const uint32t Rest  = mask + (1U << Index);
  const uint32t Count = bit::tzCnt(Rest) - Index;

  // The carry lands in the clear bit above the run, which has to stay clear
  mask                = mask & Rest;
  return {.index = Index, .count = Count};
}

/// @returns The components of a constant as raw bits, which compare and hash exactly
auto rawBits(const Vector4& value) noexcept -> dakt::array<uint32t, Vector4::kSize> {
  return dakt::bit_cast<dakt::array<uint32t, Vector4::kSize>>(value);
}

/// @brief Writes 16 bytes past the cache. The buffers are write-combined memory.
void streamVector(dakt::span<dakt::byte> dst, __m128i value) noexcept {
  void* pDst = dst.first(kVectorSize).data();
  _mm_stream_si128(static_cast<__m128i*>(pDst), value);
}

/// @brief Fills a buffer with zeroes from a given offset on
void padBuffer(dakt::span<dakt::byte> buffer, usize start) noexcept {
  if (start >= buffer.size()) {
    return;
  }

  // Streaming needs full, aligned vectors. Anything else can only be around boolean constants.
  const usize AlignedStart = dakt::min(align(start, kVectorSize), buffer.size());
  dakt::ranges::fill(buffer.subspan(start, AlignedStart - start), dakt::byte{0U});

  dakt::span<dakt::byte> rest = buffer.subspan(AlignedStart);

  for (; rest.size() >= kVectorSize; rest = rest.subspan(kVectorSize)) {
    streamVector(rest, _mm_setzero_si128());
  }

  dakt::ranges::fill(rest, dakt::byte{0U});
}

/// @brief Copies float constants
/// @tparam FlushNan Whether NaN components are replaced with 0.0
template <bool FlushNan>
void copyFloats(dakt::span<dakt::byte> dst, dakt::span<const Vector4> src) noexcept {
  for (const Vector4& constant : src) {
    __m128 value = _mm_loadu_ps(constant.data.data());

    if constexpr (FlushNan) {
      // Only NaN is not equal to itself
      value = _mm_and_ps(value, _mm_cmpeq_ps(value, value));
    }

    streamVector(dst, _mm_castps_si128(value));
    dst = dst.subspan(kVectorSize);
  }
}

void writeIntBuffer(const D3D9ConstantBufferLayout&   layout,
                    const D3D9ConstantBufferCopyArgs& args) noexcept {
  for (const D3D9ConstantRange& range : layout.getRanges()) {
    dakt::span<dakt::byte> dst = args.intBuffer.subspan(range.dstIndex * kVectorSize);

    for (const Vector4i& constant : args.constIntApi.subspan(range.srcIndex, range.count)) {
      streamVector(dst, dakt::bit_cast<__m128i>(constant));
      dst = dst.subspan(kVectorSize);
    }
  }

  padBuffer(args.intBuffer, layout.computeConstantCount(0U) * sizeof(Vector4i));
}

void writeBoolBuffer(const D3D9ConstantBufferLayout&   layout,
                     const D3D9ConstantBufferCopyArgs& args) noexcept {
  for (const D3D9ConstantRange& range : layout.getRanges()) {
    dakt::ranges::copy(dakt::as_bytes(args.constBoolApi.subspan(range.srcIndex, range.count)),
                       args.boolBuffer.subspan(range.dstIndex * sizeof(uint32t)).begin());
  }

  padBuffer(args.boolBuffer, layout.computeConstantCount(0U) * sizeof(uint32t));
}

/// @brief Every layout that was ever asked for
struct LayoutRegistry {
    Mutex                                                         mutex;
    dakt::unordered_set<D3D9ConstantBufferCopy, SwvkHash, SwvkEq> layouts;
};

} // namespace

auto D3D9ConstantRange::eq(const D3D9ConstantRange& other) const noexcept -> bool {
  return dstIndex
         == other.dstIndex
         && srcIndex
         == other.srcIndex
         && count
         == other.count
         && isDynamicallyIndexed
         == other.isDynamicallyIndexed
         && isShaderDefined
         == other.isShaderDefined;
}

auto D3D9ConstantRange::hash() const noexcept -> usize {
  SwvkHashState state;
  state.add(dstIndex);
  state.add(srcIndex);
  state.add(count);
  state.add(isDynamicallyIndexed ? 1U : 0U);
  state.add(isShaderDefined ? 1U : 0U);
  return state.value();
}

D3D9ConstantBufferLayout::D3D9ConstantBufferLayout(uint32t maxCount)
    : m_min_count(maxCount)
    , m_max_count(maxCount) {
  addRange({.count = static_cast<uint16t>(maxCount)});
}

D3D9ConstantBufferLayout::D3D9ConstantBufferLayout(dakt::span<const uint32t> useMask) {
  // Tightly pack accessed constants
  uint32t dstIndex  = 0U;
  uint32t baseIndex = 0U;

  for (uint32t mask : useMask) {
    while (mask != 0U) {
      const BitRun Run = takeBitRun(mask);

      addRange({
       .dstIndex = static_cast<uint16t>(dstIndex),
       .srcIndex = static_cast<uint16t>(baseIndex + Run.index),
       .count    = static_cast<uint16t>(Run.count),
      });

      dstIndex += Run.count;
    }

    baseIndex += bit::kBitsPerDword;
  }

  m_min_count = dstIndex;
  m_max_count = dstIndex;
}

D3D9ConstantBufferLayout::D3D9ConstantBufferLayout(
  uint32t                                      maxCount,
  dakt::span<const uint32t>                    useMask,
  dakt::span<const D3D9ImmediateFloatConstant> defData)
    : m_max_count(maxCount)
    , m_dynamic_indexing(true) {
  constexpr usize kEmbeddedDwords = 64U;

  // Build mask of shader-defined constants
  SmallVector<uint32t, kEmbeddedDwords> defMask(align(maxCount, bit::kBitsPerDword)
                                                / bit::kBitsPerDword);

  for (const D3D9ImmediateFloatConstant& constant : defData) {
    if (constant.index < maxCount) {
      defMask[constant.index / bit::kBitsPerDword] |= 1U << (constant.index % bit::kBitsPerDword);
    }
  }

  // Find the last dword with a statically indexed constant. As upstream, this counts up to the
  // lowest constant in it, not the highest one.
  for (usize i = useMask.size(); i != 0U; i--) {
    if (const uint32t Mask = useMask[i - 1U]; Mask != 0U) {
      const auto Base = static_cast<uint32t>(i - 1U) * bit::kBitsPerDword;
      m_min_count     = dakt::min(Base + bit::tzCnt(Mask) + 1U, maxCount);
      break;
    }
  }

  // More or less the inverse of the static layout. Keep all constants intact, but insert ranges
  // for any constants that are shader-defined.
  uint32t defIndex  = 0U;
  uint32t dstIndex  = 0U;
  uint32t baseIndex = 0U;

  for (uint32t mask : defMask) {
    while (mask != 0U) {
      const BitRun  Run      = takeBitRun(mask);
      const uint32t DefStart = baseIndex + Run.index;

      addRange({
       .dstIndex             = static_cast<uint16t>(dstIndex),
       .srcIndex             = static_cast<uint16t>(dstIndex),
       .count                = static_cast<uint16t>(DefStart - dstIndex),
       .isDynamicallyIndexed = true,
      });

      const D3D9ConstantRange DefRange = {
       .dstIndex             = static_cast<uint16t>(DefStart),
       .srcIndex             = static_cast<uint16t>(defIndex),
       .count                = static_cast<uint16t>(Run.count),
       .isDynamicallyIndexed = true,
       .isShaderDefined      = true,
      };
      addRange(DefRange);
      addConstantData(DefRange, defData);

      dstIndex     = DefStart + Run.count;
      defIndex    += Run.count;
      m_min_count  = dakt::max(m_min_count, dstIndex);
    }

    baseIndex += bit::kBitsPerDword;
  }

  // Insert final range of constants
  addRange({
   .dstIndex             = static_cast<uint16t>(dstIndex),
   .srcIndex             = static_cast<uint16t>(dstIndex),
   .count                = static_cast<uint16t>(maxCount - dstIndex),
   .isDynamicallyIndexed = true,
  });
}

auto D3D9ConstantBufferLayout::findConstant(uint32t srcIndex) const noexcept
  -> dakt::optional<uint32t> {
  if (m_dynamic_indexing) {
    return dakt::nullopt;
  }

  for (const D3D9ConstantRange& range : m_ranges) {
    if (srcIndex >= range.srcIndex && srcIndex - range.srcIndex < range.count) {
      return range.dstIndex + (srcIndex - range.srcIndex);
    }
  }

  return dakt::nullopt;
}

void D3D9ConstantBufferLayout::addRange(const D3D9ConstantRange& range) {
  if (range.count == 0U) {
    return;
  }

  // Merge with previous range if possible
  if (!m_ranges.empty()) {
    D3D9ConstantRange& last = m_ranges.back();

    if (range.dstIndex
        == last.dstIndex
        + last.count
        && range.srcIndex
        == last.srcIndex
        + last.count
        && range.isDynamicallyIndexed
        == last.isDynamicallyIndexed
        && range.isShaderDefined
        == last.isShaderDefined) {
      last.count = static_cast<uint16t>(last.count + range.count);
      return;
    }
  }

  m_ranges.push_back(range);
}

void D3D9ConstantBufferLayout::addConstantData(
  const D3D9ConstantRange& range, dakt::span<const D3D9ImmediateFloatConstant> defData) {
  for (uint32t i = 0U; i < range.count; i++) {
    // The first definition of a constant wins
    for (const D3D9ImmediateFloatConstant& constant : defData) {
      if (constant.index == range.dstIndex + i) {
        m_constant_data.push_back(constant.value);
        break;
      }
    }
  }
}

auto D3D9ConstantBufferLayout::eq(const D3D9ConstantBufferLayout& other) const noexcept -> bool {
  return m_min_count
         == other.m_min_count
         && m_max_count
         == other.m_max_count
         && m_dynamic_indexing
         == other.m_dynamic_indexing
         && dakt::ranges::equal(
           getRanges(),
           other.getRanges(),
           [](const D3D9ConstantRange& a, const D3D9ConstantRange& b) -> bool { return a.eq(b); })
         && dakt::ranges::equal(
           getShaderDefinedConstants(),
           other.getShaderDefinedConstants(),
           [](const Vector4& a, const Vector4& b) -> bool { return rawBits(a) == rawBits(b); });
}

auto D3D9ConstantBufferLayout::hash() const noexcept -> usize {
  SwvkHashState state;

  for (const D3D9ConstantRange& range : m_ranges) {
    state.add(range.hash());
  }

  for (const Vector4& constant : m_constant_data) {
    for (const uint32t Component : rawBits(constant)) {
      state.add(Component);
    }
  }

  state.add(m_min_count);
  state.add(m_max_count);
  state.add(m_dynamic_indexing ? 1U : 0U);
  return state.value();
}

D3D9ConstantBufferCopy::D3D9ConstantBufferCopy(D3D9ConstantBufferLayout floats,
                                               D3D9ConstantBufferLayout ints,
                                               D3D9ConstantBufferLayout bools) noexcept
    : m_float_layout(dakt::move(floats))
    , m_int_layout(dakt::move(ints))
    , m_bool_layout(dakt::move(bools)) {
}

auto D3D9ConstantBufferCopy::getLayout(D3D9ConstantType type) const noexcept
  -> const D3D9ConstantBufferLayout& {
  switch (type) {
    case D3D9ConstantType::kFloat: return m_float_layout;
    case D3D9ConstantType::kInt  : return m_int_layout;
    default                      : return m_bool_layout;
  }
}

auto D3D9ConstantBufferCopy::getAllocationSizes(uint32t floatCount) const noexcept
  -> D3D9ConstantBufferSizes {
  return {
   .floatBufferSize =
     static_cast<uint32t>(m_float_layout.computeConstantCount(floatCount) * sizeof(Vector4)),
   .intBufferSize  = static_cast<uint32t>(m_int_layout.computeConstantCount(0U) * sizeof(Vector4i)),
   .boolBufferSize = static_cast<uint32t>(m_bool_layout.computeConstantCount(0U) * sizeof(uint32t)),
  };
}

void D3D9ConstantBufferCopy::copyConstantData(
  const D3D9ConstantBufferCopyArgs& args) const noexcept {
  if (!args.floatBuffer.empty()) {
    if (args.flushNan) [[unlikely]] {
      writeFloatBuffer<true>(args);
    } else {
      writeFloatBuffer<false>(args);
    }
  }

  if (!args.intBuffer.empty()) {
    writeIntBuffer(m_int_layout, args);
  }

  if (!args.boolBuffer.empty()) {
    writeBoolBuffer(m_bool_layout, args);
  }
}

template <bool FlushNan>
void D3D9ConstantBufferCopy::writeFloatBuffer(
  const D3D9ConstantBufferCopyArgs& args) const noexcept {
  const uint32t WriteCount = m_float_layout.computeConstantCount(args.floatConstantCount);

  for (const D3D9ConstantRange& range : m_float_layout.getRanges()) {
    // Need to clamp constant count for the last dynamically indexed range
    if (range.dstIndex >= WriteCount) {
      break;
    }

    const usize Count = dakt::min<usize>(range.count, WriteCount - range.dstIndex);
    const auto  Source =
      range.isShaderDefined ? m_float_layout.getShaderDefinedConstants() : args.constFloatApi;

    copyFloats<FlushNan>(args.floatBuffer.subspan(range.dstIndex * sizeof(Vector4)),
                         Source.subspan(range.srcIndex, Count));
  }

  padBuffer(args.floatBuffer, WriteCount * sizeof(Vector4));
}

auto D3D9ConstantBufferCopy::eq(const D3D9ConstantBufferCopy& other) const noexcept -> bool {
  return m_float_layout.eq(other.m_float_layout)
         && m_int_layout.eq(other.m_int_layout)
         && m_bool_layout.eq(other.m_bool_layout);
}

auto D3D9ConstantBufferCopy::hash() const noexcept -> usize {
  SwvkHashState state;
  state.add(m_float_layout.hash());
  state.add(m_int_layout.hash());
  state.add(m_bool_layout.hash());
  return state.value();
}

auto D3D9ConstantBufferCopy::getOrCreate(D3D9ConstantBufferLayout floats,
                                         D3D9ConstantBufferLayout ints,
                                         D3D9ConstantBufferLayout bools)
  -> const D3D9ConstantBufferCopy* {
  // Created on first use, because creating a hash set can throw
  static LayoutRegistry   registry;

  const dakt::scoped_lock Lock(registry.mutex);

  // References to the elements of a hash set stay valid when others are added
  return &*registry.layouts.emplace(dakt::move(floats), dakt::move(ints), dakt::move(bools)).first;
}

DAKTLIB_END_NAMESPACE_SWVK
