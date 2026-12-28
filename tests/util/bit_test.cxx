/// @file bit_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the bit helpers against straightforward reference implementations
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

#include <limits>
#include <string>
#include <string_view>
#include <type_traits>

#include <support/check.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr uint32t kBitsInDword = 32U;

constexpr auto    kSamples     = dakt::to_array<uint32t>({
 0x00000000U,
 0x00000001U,
 0x00000002U,
 0x80000000U,
 0xFFFFFFFFU,
 0x0000FFFFU,
 0xFFFF0000U,
 0x12345678U,
 0xDEADBEEFU,
 0x00010000U,
 0x7FFFFFFFU,
 0x55555555U,
 0xAAAAAAAAU,
 0x00000100U,
});

/// @brief Deterministic pseudo-random sequence for the buffer tests
class Lcg {
  public:
    [[nodiscard]] constexpr auto next() noexcept -> uint32t {
      constexpr uint32t kMultiplier = 1'664'525U;
      constexpr uint32t kIncrement  = 1'013'904'223U;
      constexpr uint32t kShift      = 8U;

      m_state                       = (m_state * kMultiplier) + kIncrement;
      return m_state >> kShift;
    }

  private:
    uint32t m_state = 1U;
};

void checkCounts(test::Checker& checker) {
  for (const uint32t Value : kSamples) {
    uint32t setBits  = 0U;
    uint32t trailing = kBitsInDword;
    uint32t leading  = kBitsInDword;

    for (uint32t i = 0U; i < kBitsInDword; i++) {
      if ((Value & (1U << i)) != 0U) {
        setBits += 1U;
        leading  = kBitsInDword - 1U - i;

        if (trailing == kBitsInDword) {
          trailing = i;
        }
      }
    }

    checker.check(bit::popCnt(Value) == setBits, "popCnt");
    checker.check(bit::tzCnt(Value) == trailing, "tzCnt");
    checker.check(bit::lzCnt(Value) == leading, "lzCnt");

    if (Value != 0U) {
      checker.check(bit::bsf(Value) == trailing, "bsf");
    }

    // BitMask visits the set bits lowest first
    uint32t rebuilt = 0U;
    uint32t last    = 0U;
    bool    ordered = true;

    for (const uint32t Index : bit::BitMask<uint32t>(Value)) {
      ordered  = ordered && (rebuilt == 0U || Index > last);
      rebuilt |= 1U << Index;
      last     = Index;
    }

    checker.check(rebuilt == Value && ordered, "BitMask");
  }

  constexpr uint32t kExtractSource = 0xDEADBEEFU;
  constexpr uint32t kExtractFirst  = 8U;
  constexpr uint32t kExtractLast   = 15U;
  constexpr uint32t kExtracted     = 0xBEU;
  constexpr uint32t kExtractedLow  = 0xFU;
  checker.check(bit::extract(kExtractSource, kExtractFirst, kExtractLast) == kExtracted, "extract");
  checker.check(bit::extract(kExtractSource, 0U, 3U) == kExtractedLow, "extract low");
}

void checkPack(test::Checker& checker) {
  constexpr uint32t kFieldBits = 12U;
  constexpr uint32t kFirst     = 0xABCU;
  constexpr uint32t kSecond    = 0x123U;
  constexpr uint32t kThird     = 0xFFFU;
  // Only the low 8 bits of the third field fit into the 32-bit value
  constexpr uint32t kThirdKept = 0xFFU;

  uint32t           packed     = 0U;
  uint32t           shift      = 0U;

  checker.check(bit::pack(packed, shift, kFirst, kFieldBits) == 0U, "pack fits");
  checker.check(bit::pack(packed, shift, kSecond, kFieldBits) == 0U, "pack fits twice");
  checker.check(bit::pack(packed, shift, kThird, kFieldBits) == 4U, "pack overflows by 4 bits");
  checker.check(shift == 3U * kFieldBits, "pack advances the shift");

  uint32t value   = 0U;
  uint32t unshift = 0U;
  checker.check(bit::unpack(value, packed, unshift, kFieldBits) == 0U && value == kFirst, "unpack");
  checker.check(bit::unpack(value, packed, unshift, kFieldBits) == 0U && value == kSecond,
                "unpack second");
  checker.check(bit::unpack(value, packed, unshift, kFieldBits) == 4U && value == kThirdKept,
                "unpack past the end");
}

constexpr usize kBlockAlignment = 16U;
constexpr usize kBlockSize      = 192U;

struct alignas(kBlockAlignment) Block {
    dakt::array<uint8t, kBlockSize> bytes{};
};

void checkBuffers(test::Checker& checker) {
  Lcg   lcg;
  Block a;
  Block b;

  for (auto& byte : a.bytes) {
    byte = static_cast<uint8t>(lcg.next());
  }

  b = a;
  checker.check(bit::bcmpeq(&a, &b), "bcmpeq equal");

  for (auto& byte : b.bytes) {
    byte ^= 1U;
    checker.check(!bit::bcmpeq(&a, &b), "bcmpeq finds a difference in every byte");
    byte ^= 1U;
  }

  bit::bClear(&a, sizeof(a));
  checker.check(!bit::bcmpeq(&a, &b), "bClear changes the block");
  checker.check(dakt::ranges::all_of(a.bytes, [](uint8t byte) -> bool { return byte == 0U; }),
                "bClear zeroes every byte");

  constexpr uint32t             kDwords = 23U;
  dakt::array<uint32t, kDwords> src{};
  dakt::array<uint32t, kDwords> dst{};
  uint32t                       expected = 0U;
  uint32t                       index    = 0U;

  for (uint32t& value : src) {
    value = lcg.next();
  }

  dst = src;

  for (uint32t& value : dst) {
    if (index % 3U != 0U) {
      value     = ~value;
      expected |= 1U << index;
    }

    index += 1U;
  }

  checker.check(bit::bcdncmy(dst.data(), src.data(), kDwords) == expected, "bcdncmy dirty mask");
  checker.check(dst == src, "bcdncmy copies");
  checker.check(bit::bcdncmy(dst.data(), src.data(), kDwords) == 0U, "bcdncmy clean second pass");
}

void checkBitset(test::Checker& checker) {
  constexpr usize    kBits       = 70U;
  constexpr uint32t  kProbe      = 65U;
  constexpr uint32t  kAllBits    = dakt::numeric_limits<uint32t>::max();
  constexpr uint32t  kLastDword  = 0x3FU;
  constexpr uint32t  kFourBits   = 0xFU;
  constexpr uint32t  kHighestBit = 0x80000000U;

  bit::Bitset<kBits> set;
  checker.check(!set.any() && set.bitCount() == kBits && set.dwordCount() == 3U, "empty Bitset");

  set.set(kProbe, true);
  checker.check(set.get(kProbe) && set[kProbe] && set.any() && set.dword(2U) == 2U, "Bitset set");
  checker.check(set.exchange(kProbe, false) && !set.get(kProbe), "Bitset exchange");

  set.flip(1U);
  checker.check(set.dword(0U) == 2U, "Bitset flip");

  set.setAll();
  checker.check(set.dword(0U) == kAllBits && set.dword(2U) == kLastDword,
                "Bitset setAll masks the last dword");

  set.clearAll();
  set.setN(kBitsInDword + 4U);
  checker.check(set.dword(0U) == kAllBits && set.dword(1U) == kFourBits, "Bitset setN");

  bit::Bitset<kBitsInDword> single;
  single.set(kBitsInDword - 1U, true);
  checker.check(single.dword(0U) == kHighestBit && single.dwordCount() == 1U,
                "single-dword Bitset");
}

/// @brief The upstream encodeFixed, as the reference
template <typename T, int32t I, int32t F> auto upstreamEncodeFixed(float n) -> T {
  constexpr float kHalf = 0.5F;

  if (dakt::isnan(n)) {
    return T{0};
  }

  n *= static_cast<float>(1U << static_cast<uint32t>(F));

  if constexpr (dakt::is_signed_v<T>) {
    n  = dakt::max(n, -static_cast<float>(1U << static_cast<uint32t>(I + F - 1)));
    n  = dakt::min(n, static_cast<float>(1U << static_cast<uint32t>(I + F - 1)) - 1.0F);
    n += n < 0.0F ? -kHalf : kHalf;
  } else {
    n  = dakt::max(n, 0.0F);
    n  = dakt::min(n, static_cast<float>(1U << static_cast<uint32t>(I + F)) - 1.0F);
    n += kHalf;
  }

  auto result = static_cast<T>(n);

  if constexpr (dakt::is_signed_v<T>) {
    using U            = dakt::make_unsigned_t<T>;
    const uint32t Mask = (1U << static_cast<uint32t>(I + F)) - 1U;
    result             = static_cast<T>(static_cast<U>(uint32t{static_cast<U>(result)} & Mask));
  }

  return result;
}

// Fixed-point layouts under test: a signed 6.5 and an unsigned 4.8 format
constexpr int32t kSignedInt    = 6;
constexpr int32t kSignedFrac   = 5;
constexpr int32t kUnsignedInt  = 4;
constexpr int32t kUnsignedFrac = 8;

void             checkFixed(test::Checker& checker) {
  constexpr float  kStep  = 0.03125F;
  constexpr int32t kSteps = 1'280;

  for (int32t step = -kSteps; step <= kSteps; step++) {
    const float fValue = static_cast<float>(step) * kStep;

    checker.check(bit::encodeFixed<int16t, kSignedInt, kSignedFrac>(fValue)
                    == upstreamEncodeFixed<int16t, kSignedInt, kSignedFrac>(fValue),
                  "encodeFixed signed");
    checker.check(bit::encodeFixed<uint16t, kUnsignedInt, kUnsignedFrac>(fValue)
                    == upstreamEncodeFixed<uint16t, kUnsignedInt, kUnsignedFrac>(fValue),
                  "encodeFixed unsigned");
  }

  constexpr float kNan = dakt::numeric_limits<float>::quiet_NaN();
  checker.check(bit::encodeFixed<int16t, kSignedInt, kSignedFrac>(kNan) == 0, "encodeFixed of NaN");

  constexpr float kExact = -3.25F;
  checker.check(bit::decodeFixed<int16t, kSignedInt, kSignedFrac>(
                  bit::encodeFixed<int16t, kSignedInt, kSignedFrac>(kExact))
                  == kExact,
                "signed fixed point round trip");
  checker.check(bit::decodeFixed<uint16t, kUnsignedInt, kUnsignedFrac>(
                  bit::encodeFixed<uint16t, kUnsignedInt, kUnsignedFrac>(-kExact))
                  == -kExact,
                "unsigned fixed point round trip");
}

void checkInterleave(test::Checker& checker) {
  constexpr uint32t kCoordBits = 16U;

  constexpr auto kCoords = dakt::to_array<uint16t>({0x0000U, 0x0001U, 0xFFFFU, 0x1234U, 0x8001U});

  for (const uint16t X : kCoords) {
    for (const uint16t Y : kCoords) {
      uint64t morton2 = 0U;
      uint64t morton3 = 0U;

      for (uint32t i = 0U; i < kCoordBits; i++) {
        const uint64t BitX  = (uint64t{X} >> i) & 1U;
        const uint64t BitY  = (uint64t{Y} >> i) & 1U;

        morton2            |= (BitX << (2U * i)) | (BitY << ((2U * i) + 1U));
        morton3 |= (BitX << (3U * i)) | (BitY << ((3U * i) + 1U)) | (BitX << ((3U * i) + 2U));
      }

      checker.check(bit::interleave(X, Y) == morton2, "interleave 2");
      checker.check(bit::interleave(X, Y, X) == morton3, "interleave 3");
    }
  }

  constexpr uint64t kWide       = 0x0000ABCD12345678ULL;
  constexpr usize   kUint48Size = 6U;
  checker.check(static_cast<uint64t>(bit::Uint48T(kWide)) == kWide, "Uint48T round trip");
  checker.check(sizeof(bit::Uint48T) == kUint48Size, "Uint48T size");
}

void checkHash(test::Checker& checker) {
  constexpr uint64t  kOffsetBasis = 0xCBF29CE484222325ULL;
  constexpr uint64t  kPrime       = 0x100000001B3ULL;
  constexpr uint32t  kChunk       = 8U;

  const dakt::string Text         = "The quick brown fox jumps over the lazy dog";

  for (usize size = 0U; size <= Text.size(); size++) {
    // The upstream algorithm: little-endian 64-bit chunks, a partial tail, then the size
    uint64t hash = kOffsetBasis;

    for (usize offset = 0U; offset < size; offset += kChunk) {
      uint64t chunk = 0U;

      for (usize i = 0U; i < kChunk && offset + i < size; i++) {
        chunk |= uint64t{static_cast<unsigned char>(Text[offset + i])} << (kChunk * i);
      }

      hash = (hash ^ chunk) * kPrime;
    }

    hash = (hash ^ size) * kPrime;

    checker.check(bit::fnv1aHash(Text.c_str(), size) == hash, "fnv1aHash");
  }
}

auto run() -> int {
  test::Checker checker;

  checkCounts(checker);
  checkPack(checker);
  checkBuffers(checker);
  checkBitset(checker);
  checkFixed(checker);
  checkInterleave(checker);
  checkHash(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
