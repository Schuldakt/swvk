/// @file bit.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief
/// @version 0.1
/// @date 2026-12-22

#ifndef SWVK_UTIL_BIT_HXX
#define SWVK_UTIL_BIT_HXX

#include <core/config>

#if DAKTLIB_COMPILER_GCC || DAKTLIB_COMPILER_CLANG
  // DAKTLIB_ARCH_AVX is also set when AVX2 is
  #if !DAKTLIB_COMPILER_CLANG && DAKTLIB_ARCH_AVX
    #error "AVX-enabled builds not supported due to stack alignment issues."
  #endif
  #include <x86intrin.h>
#elif DAKTLIB_COMPILER_MSVC
  #include <intrin.h>
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstring>
#include <iterator>
#include <limits>
#include <span>
#include <type_traits>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace bit {

inline constexpr uint32t kBitsPerPair   = 2U;
inline constexpr uint32t kBitsPerNibble = 4U;
inline constexpr uint32t kBitsPerByte   = 8U;
inline constexpr uint32t kBitsPerWord   = 16U;
inline constexpr uint32t kBitsPerDword  = 32U;

/// @brief Number of bits in an object of type @c T
template <typename T>
inline constexpr uint32t kBitsOf = static_cast<uint32t>(kBitsPerByte * sizeof(T));

/// @brief Every other bit set (0b...01010101)
template <dakt::unsigned_integral T>
inline constexpr T kEvenBits = static_cast<T>(0x5555555555555555ULL);
/// @brief Every other 2-bit pair set (0b...00110011)
template <dakt::unsigned_integral T>
inline constexpr T kEvenPairs = static_cast<T>(0x3333333333333333ULL);
/// @brief Low nibble of every byte set
template <dakt::unsigned_integral T>
inline constexpr T kEvenNibbles = static_cast<T>(0x0F0F0F0F0F0F0F0FULL);
/// @brief Every other byte set
template <dakt::unsigned_integral T>
inline constexpr T kEvenBytes = static_cast<T>(0x00FF00FF00FF00FFULL);

/// @brief Reinterprets the bits of an object as another type of the same size
template <typename T, typename J> [[nodiscard]] constexpr auto cast(const J& src) noexcept -> T {
  return dakt::bit_cast<T>(src);
}

/// @brief Extracts the bit range [fst, lst] from a value
template <typename T> [[nodiscard]] constexpr auto extract(T value, uint32t fst, uint32t lst) -> T {
  return static_cast<T>((value >> fst) & ~(~T{0} << (lst - fst + 1U)));
}

/// @brief Counts set bits
template <dakt::integral T> [[nodiscard]] constexpr auto popCnt(T n) noexcept -> T {
  return static_cast<T>(dakt::popcount(static_cast<dakt::make_unsigned_t<T>>(n)));
}

/// @brief Counts trailing zero bits
/// @returns Index of the lowest set bit, or the bit width of @c T if @c n is 0
template <dakt::unsigned_integral T> [[nodiscard]] constexpr auto tzCnt(T n) noexcept -> uint32t {
  return static_cast<uint32t>(dakt::countr_zero(n));
}

/// @brief Finds the lowest set bit
///
/// Callers must not rely on the result for a zero input.
template <dakt::unsigned_integral T> [[nodiscard]] constexpr auto bsf(T n) noexcept -> uint32t {
  return static_cast<uint32t>(dakt::countr_zero(n));
}

/// @brief Counts leading zero bits
/// @returns Number of zero bits above the highest set bit, or the bit width of @c T if @c n is 0
template <dakt::unsigned_integral T> [[nodiscard]] constexpr auto lzCnt(T n) noexcept -> uint32t {
  return static_cast<uint32t>(dakt::countl_zero(n));
}

/// @brief Packs bits into a value at the given shift
/// @returns Number of bits that did not fit
template <typename T> constexpr auto pack(T& dst, uint32t& shift, T src, uint32t count) -> uint32t {
  if (shift < kBitsOf<T>) [[likely]] {
    dst = static_cast<T>(dst | (src << shift));
  }
  shift += count;
  return shift > kBitsOf<T> ? shift - kBitsOf<T> : 0U;
}

/// @brief Unpacks bits from a value at the given shift
/// @returns Number of bits that were not available
template <typename T>
constexpr auto unpack(T& dst, T src, uint32t& shift, uint32t count) -> uint32t {
  if (shift < kBitsOf<T>) [[likely]] {
    dst = static_cast<T>((src >> shift) & ((T{1} << count) - 1));
  }
  shift += count;
  return shift > kBitsOf<T> ? shift - kBitsOf<T> : 0U;
}

/// @brief Clears cache lines of memory
///
/// Uses non-temporal stores. The memory region offset and size are assumed to be aligned to 64
/// bytes.
/// @param [in] mem Memory region to clear
/// @param [in] size Number of bytes to clear
inline void bClear(void* mem, usize size) {
  constexpr usize kCacheLineSize = 64U;

#if DAKTLIB_COMPILER_GCC || DAKTLIB_COMPILER_CLANG || DAKTLIB_COMPILER_MSVC
  const __m128i          Zero = _mm_setzero_si128();
  const dakt::span<char> Bytes(static_cast<char*>(mem), size);

  // A span of __m128i would drop the type's alignment attribute, so the bytes are converted where
  // they are stored
  const auto Store = [Zero](dakt::span<char> line, usize vectorIndex) -> void {
    void* pVector = line.subspan(vectorIndex * sizeof(Zero)).data();
    _mm_stream_si128(static_cast<__m128i*>(pVector), Zero);
  };

  #if DAKTLIB_COMPILER_CLANG
    #pragma nounroll
  #elif DAKTLIB_COMPILER_GCC
    #pragma GCC unroll 0
  #endif
  for (usize i = 0; i < size; i += kCacheLineSize) {
    const auto Line = Bytes.subspan(i);
    Store(Line, 0U);
    Store(Line, 1U);
    Store(Line, 2U);
    Store(Line, 3U);
  }
#else
  dakt::memset(mem, 0, size);
#endif
}

/// @brief Compares two aligned structs bit by bit
/// @param [in] a First struct
/// @param [in] b Second struct
/// @returns @c true if the structs are equal
template <typename T> [[nodiscard]] auto bcmpeq(const T* a, const T* b) -> bool {
  constexpr usize kVectorSize = 16U;
  static_assert(alignof(T) >= kVectorSize);

#if DAKTLIB_COMPILER_GCC || DAKTLIB_COMPILER_CLANG || DAKTLIB_COMPILER_MSVC
  constexpr int   kAllBytesEqual = 0xFFFF;
  constexpr usize kVectors       = sizeof(T) / kVectorSize;
  constexpr usize kVectorPairs   = kVectors / 2U;

  // A span of __m128i would drop the type's alignment attribute, so the bytes are converted where
  // they are loaded
  const dakt::span<const char, sizeof(T)> Ai(static_cast<const char*>(static_cast<const void*>(a)),
                                             sizeof(T));
  const dakt::span<const char, sizeof(T)> Bi(static_cast<const char*>(static_cast<const void*>(b)),
                                             sizeof(T));

  const auto                              Equal = [Ai, Bi](usize vectorIndex) -> __m128i {
    const void* pA = Ai.subspan(vectorIndex * kVectorSize).data();
    const void* pB = Bi.subspan(vectorIndex * kVectorSize).data();
    return _mm_cmpeq_epi8(_mm_load_si128(static_cast<const __m128i*>(pA)),
                          _mm_load_si128(static_cast<const __m128i*>(pB)));
  };

  usize i = 0;

  #if DAKTLIB_COMPILER_CLANG
    #pragma nounroll
  #elif DAKTLIB_COMPILER_GCC
    #pragma GCC unroll 0
  #endif
  for (; i < 2U * kVectorPairs; i += 2U) {
    const __m128i Eq = _mm_and_si128(Equal(i), Equal(i + 1U));

    if (_mm_movemask_epi8(Eq) != kAllBytesEqual) {
      return false;
    }
  }

  for (; i < kVectors; i++) {
    const __m128i Eq = Equal(i);

    if (_mm_movemask_epi8(Eq) != kAllBytesEqual) {
      return false;
    }
  }

  return true;
#else
  return dakt::memcmp(a, b, sizeof(T)) == 0;
#endif
}

/// @brief Compares and copies dwords and returns dirty mask
/// @param [in] dstData Destination data
/// @param [in] srcData Source data
/// @param [in] count Number of dwords to compare and copy
/// @returns Mask of dwords actually changed and copied
inline auto bcdncmy(void* dstData, const void* srcData, uint32t count) -> uint32t {
  const usize                  ByteCount = usize{count} * sizeof(uint32t);
  const dakt::span<const char> SrcBytes(static_cast<const char*>(srcData), ByteCount);
  const dakt::span<char>       DstBytes(static_cast<char*>(dstData), ByteCount);

  uint32t                      mask  = 0U;
  uint32t                      index = 0U;

#if DAKTLIB_COMPILER_GCC || DAKTLIB_COMPILER_CLANG || DAKTLIB_COMPILER_MSVC
  constexpr uint32t kDwordsPerVector = 4U;
  constexpr uint32t kAllLanes        = 0xFU;

  while (index + kDwordsPerVector <= count) {
    const void*   pSrc    = SrcBytes.subspan(index * sizeof(uint32t)).data();
    void*         pDst    = DstBytes.subspan(index * sizeof(uint32t)).data();

    const __m128i SrcVec  = _mm_loadu_si128(static_cast<const __m128i*>(pSrc));
    const __m128i DstVec  = _mm_loadu_si128(static_cast<const __m128i*>(pDst));

    const __m128i EqMask  = _mm_cmpeq_epi32(DstVec, SrcVec);
    const auto    Equal   = static_cast<uint32t>(_mm_movemask_ps(_mm_castsi128_ps(EqMask)));
    mask                 |= (Equal ^ kAllLanes) << index;

    _mm_storeu_si128(static_cast<__m128i*>(pDst), SrcVec);

    index += kDwordsPerVector;
  }
#endif

  while (index < count) {
    const char* szSrc   = SrcBytes.subspan(index * sizeof(uint32t)).data();
    char*       szDst   = DstBytes.subspan(index * sizeof(uint32t)).data();

    const bool  bDirty  = dakt::memcmp(szDst, szSrc, sizeof(uint32t)) != 0;
    mask               |= bDirty ? 1U << index : 0U;

    dakt::memcpy(szDst, szSrc, sizeof(uint32t));
    index += 1U;
  }

  return mask;
}

/// @brief Fixed-size bit set backed by 32-bit dwords
/// @tparam Bits Number of bits
template <usize Bits> class Bitset {
    static constexpr usize kDwords = (Bits + kBitsPerDword - 1U) / kBitsPerDword;

  public:
    constexpr Bitset() = default;

    [[nodiscard]] constexpr auto get(uint32t idx) const -> bool {
      return (dwords()[dwordIndex(idx)] & bitMask(idx)) != 0U;
    }

    constexpr void set(uint32t idx, bool value) {
      if (value) {
        dwords()[dwordIndex(idx)] |= bitMask(idx);
      } else {
        dwords()[dwordIndex(idx)] &= ~bitMask(idx);
      }
    }

    constexpr auto exchange(uint32t idx, bool value) -> bool {
      const bool bBoldValue = get(idx);
      set(idx, value);
      return bBoldValue;
    }

    constexpr void flip(uint32t idx) { dwords()[dwordIndex(idx)] ^= bitMask(idx); }

    constexpr void setAll() {
      m_dwords.fill(kAllBits);

      if constexpr (Bits % kBitsPerDword != 0U) {
        dwords()[kDwords - 1U] = (1U << (Bits % kBitsPerDword)) - 1U;
      }
    }

    constexpr void               clearAll() { m_dwords.fill(0U); }

    [[nodiscard]] constexpr auto any() const -> bool {
      return dakt::ranges::any_of(m_dwords, [](uint32t dword) -> auto { return dword != 0U; });
    }

    [[nodiscard]] constexpr auto dword(uint32t idx) -> uint32t& { return dwords()[idx]; }

    [[nodiscard]] constexpr auto bitCount() const -> usize { return Bits; }

    [[nodiscard]] constexpr auto dwordCount() const -> usize { return kDwords; }

    [[nodiscard]] constexpr auto operator[](uint32t idx) const -> bool { return get(idx); }

    /// @brief Sets the lowest @c bits bits
    ///
    /// Bits above that in the last touched dword are cleared, dwords after it are left alone.
    constexpr void setN(uint32t bits) {
      const uint32t FullDwords = bits / kBitsPerDword;
      const uint32t Offset     = bits % kBitsPerDword;

      for (usize i = 0; i < FullDwords; i++) {
        dwords()[i] = kAllBits;
      }

      if (Offset > 0U) {
        dwords()[FullDwords] = (1U << Offset) - 1U;
      }
    }

  private:
    static constexpr uint32t      kAllBits = dakt::numeric_limits<uint32t>::max();

    dakt::array<uint32t, kDwords> m_dwords = {};

    // Runtime indices go through a span: indexing the array directly is reserved for constants
    [[nodiscard]] constexpr auto dwords() noexcept -> dakt::span<uint32t, kDwords> {
      return m_dwords;
    }

    [[nodiscard]] constexpr auto dwords() const noexcept -> dakt::span<const uint32t, kDwords> {
      return m_dwords;
    }

    // With a single dword the index is always 0, which the compiler doesn't work out by itself.
    [[nodiscard]] static constexpr auto dwordIndex(uint32t idx) -> uint32t {
      if constexpr (kDwords > 1U) {
        return idx / kBitsPerDword;
      } else {
        return 0U;
      }
    }

    [[nodiscard]] static constexpr auto bitMask(uint32t idx) -> uint32t {
      if constexpr (kDwords > 1U) {
        return 1U << (idx % kBitsPerDword);
      } else {
        return 1U << idx;
      }
    }
};

/// @brief Range over the indices of the set bits of a mask, lowest first
/// @tparam T Mask type
template <dakt::unsigned_integral T> class BitMask {
  public:
    class Iterator {
      public:
        using IteratorCategory = dakt::input_iterator_tag;
        using ValueType        = T;
        using DifferenceType   = ptrdifft;
        using Pointer          = const T*;
        using Reference        = T;

        constexpr Iterator()   = default;

        constexpr explicit Iterator(T flags)
            : m_mask(flags) {}

        constexpr auto operator++() -> Iterator& {
          m_mask &= static_cast<T>(m_mask - 1U);
          return *this;
        }

        constexpr auto operator++(int) -> Iterator {
          const Iterator Retval = *this;
          ++(*this);
          return Retval;
        }

        [[nodiscard]] constexpr auto operator*() const -> T { return static_cast<T>(bsf(m_mask)); }

        [[nodiscard]] constexpr auto operator==(const Iterator&) const -> bool = default;

      private:
        T m_mask = 0;
    };

    constexpr BitMask() = default;

    constexpr explicit BitMask(T n)
        : m_mask(n) {}

    [[nodiscard]] constexpr auto begin() const -> Iterator { return Iterator(m_mask); }
    [[nodiscard]] constexpr auto end() const -> Iterator { return Iterator(0); }

  private:
    T m_mask = 0;
};

/// @brief Encodes float as fixed point
///
/// Rounds away from zero. If this is not suitable for certain use cases, implement round to
/// nearest even.
/// @tparam T Integer type, may be signed
/// @tparam I Integer bits
/// @tparam F Fractional bits
/// @param n Float to encode
/// @returns Encoded fixed-point value
template <typename T, int32t I, int32t F> [[nodiscard]] auto encodeFixed(float n) -> T {
  constexpr float kHalf      = 0.5F;
  constexpr auto  kFracBits  = static_cast<uint32t>(F);
  constexpr auto  kTotalBits = static_cast<uint32t>(I + F);

  if (dakt::isnan(n)) {
    return T{0};
  }

  n *= static_cast<float>(1U << kFracBits);

  if constexpr (dakt::is_signed_v<T>) {
    const auto Limit  = static_cast<float>(1U << (kTotalBits - 1U));
    n                 = dakt::min(dakt::max(n, -Limit), Limit - 1.0F);
    n                += n < 0.0F ? -kHalf : kHalf;
  } else {
    const auto Limit  = static_cast<float>(1U << kTotalBits);
    n                 = dakt::min(dakt::max(n, 0.0F), Limit - 1.0F);
    n                += kHalf;
  }

  auto result = static_cast<T>(n);

  if constexpr (dakt::is_signed_v<T>) {
    // Mask in the unsigned type so that I + F one below the bit width doesn't overflow
    using U         = dakt::make_unsigned_t<T>;
    const auto Mask = static_cast<U>((U{1} << kTotalBits) - U{1});
    result          = static_cast<T>(static_cast<U>(result) & Mask);
  }

  return result;
}

/// @brief Decodes fixed-point integer to float
/// @tparam T Integer type, may be signed
/// @tparam I Integer bits
/// @tparam F Fractional bits
/// @param n Number to decode
/// @returns Decoded number
template <typename T, int32t I, int32t F> [[nodiscard]] auto decodeFixed(T n) -> float {
  constexpr auto kFracBits  = static_cast<uint32t>(F);
  constexpr auto kTotalBits = static_cast<uint32t>(I + F);

  // Sign-extend as necessary, in the unsigned type so that it can't overflow
  if constexpr (dakt::is_signed_v<T>) {
    // At least 32 bits wide, so that a narrow type is not promoted to a signed int
    using U      = dakt::make_unsigned_t<T>;
    using W      = dakt::common_type_t<U, uint32t>;
    const W Bits = static_cast<U>(n);
    const W Sign = Bits & (W{1} << (kTotalBits - 1U));
    n            = static_cast<T>(static_cast<U>(Bits - (Sign << 1U)));
  }

  return static_cast<float>(n) / static_cast<float>(1U << kFracBits);
}

/// @brief Inserts one null bit after each bit
[[nodiscard]] constexpr auto split2(uint32t c) noexcept -> uint32t {
  using U32 = uint32t;

  c         = (c ^ (c << kBitsPerByte)) & kEvenBytes<U32>;
  c         = (c ^ (c << kBitsPerNibble)) & kEvenNibbles<U32>;
  c         = (c ^ (c << kBitsPerPair)) & kEvenPairs<U32>;
  c         = (c ^ (c << 1U)) & kEvenBits<U32>;
  return c;
}

/// @brief Inserts two null bits after each bit
[[nodiscard]] constexpr auto split3(uint64t c) noexcept -> uint64t {
  // Each mask keeps the bit groups that are in place after spreading by that step's shift
  constexpr uint64t kSpreadDwordMask  = 0x001F00000000FFFFULL;
  constexpr uint64t kSpreadWordMask   = 0x001F0000FF0000FFULL;
  constexpr uint64t kSpreadByteMask   = 0x100F00F00F00F00FULL;
  constexpr uint64t kSpreadNibbleMask = 0x10C30C30C30C30C3ULL;
  constexpr uint64t kSpreadPairMask   = 0x1249249249249249ULL;

  c                                   = (c | (c << kBitsPerDword)) & kSpreadDwordMask;
  c                                   = (c | (c << kBitsPerWord)) & kSpreadWordMask;
  c                                   = (c | (c << kBitsPerByte)) & kSpreadByteMask;
  c                                   = (c | (c << kBitsPerNibble)) & kSpreadNibbleMask;
  c                                   = (c | (c << kBitsPerPair)) & kSpreadPairMask;
  return c;
}

/// @brief Interleaves bits from two integers
///
/// Both numbers must fit into 16 bits.
/// @param [in] x X coordinate
/// @param [in] y Y coordinate
/// @returns Morton code of x and y
[[nodiscard]] constexpr auto interleave(uint16t x, uint16t y) noexcept -> uint32t {
  return split2(x) | (split2(y) << 1U);
}

/// @brief Interleaves bits from three integers
///
/// All three numbers must fit into 16 bits.
[[nodiscard]] constexpr auto interleave(uint16t x, uint16t y, uint16t z) noexcept -> uint64t {
  return split3(x) | (split3(y) << 1U) | (split3(z) << 2U);
}

/// @brief 48-bit integer storage type
struct Uint48T {
    constexpr explicit Uint48T(uint64t n)
        : a(static_cast<uint16t>(n))
        , b(static_cast<uint16t>(n >> kBitsPerWord))
        , c(static_cast<uint16t>(n >> kBitsPerDword)) {}

    uint16t            a;
    uint16t            b;
    uint16t            c;

    constexpr explicit operator uint64t() const {
      // GCC generates worse code if we promote to uint64 directly
      const uint32t Lo = uint32t{a} | (uint32t{b} << kBitsPerWord);
      return uint64t{Lo} | (uint64t{c} << kBitsPerDword);
    }
};

inline constexpr uint64t kFnv1aOffsetBasis = 0xCBF29CE484222325ULL;
inline constexpr uint64t kFnv1aPrime       = 0x100000001B3ULL;

/// @brief Initial value for an FNV-1a hash
[[nodiscard]] constexpr auto fnv1aInit() noexcept -> uint64t {
  return kFnv1aOffsetBasis;
}

/// @brief Mixes one integer into an FNV-1a hash
template <dakt::integral T>
[[nodiscard]] constexpr auto fnv1aIter(uint64t hash, T value) noexcept -> uint64t {
  return (hash ^ static_cast<uint64t>(value)) * kFnv1aPrime;
}

/// @brief FNV-1a hash of a byte buffer
///
/// Consumes the data in little-endian 64-bit chunks, then mixes in the size.
[[nodiscard]] constexpr auto fnv1aHash(const unsigned char* data, usize size) -> uint64t {
  const dakt::span<const unsigned char> Bytes(data, size);

  uint64t                               hash = fnv1aInit();
  usize                                 idx  = 0U;

  while (idx + sizeof(hash) <= size) {
    uint64t v = 0U;
    usize   i = 0U;

    for (unsigned char byte : Bytes.subspan(idx, sizeof(v))) {
      v |= uint64t{byte} << (kBitsPerByte * i);
      i++;
    }

    hash  = fnv1aIter(hash, v);
    idx  += sizeof(hash);
  }

  if (idx < size) {
    uint64t v = 0U;

    for (unsigned char byte : Bytes.subspan(idx)) {
      v |= uint64t{byte} << (kBitsPerByte * (idx % sizeof(hash)));
      idx++;
    }

    hash = fnv1aIter(hash, v);
  }

  hash = fnv1aIter(hash, size);
  return hash;
}

/// @copydoc fnv1aHash(const unsigned char*, std::size_t)
[[nodiscard]] inline auto fnv1aHash(const char* data, usize size) -> uint64t {
  return fnv1aHash(static_cast<const unsigned char*>(static_cast<const void*>(data)), size);
}

} // namespace bit

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_BIT_HXX