/// @file vle.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Variable-length encoding of 64-bit integers
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_UTIL_VLE_HXX
#define SWVK_DXBC_SPIRV_UTIL_VLE_HXX

#include <core/config>

#include <algorithm>
#include <bit>
#include <span>

#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Variable-length encoding
///
/// Symbols are treated as signed integers. The first byte is a header: the number of leading one
/// bits is the number of bytes that follow, and the bits after the first zero bit are the top bits
/// of the symbol. The other bytes are stored most significant byte first.
namespace dxbc_spv::util::vle {

/// Largest size of an encoded symbol: a header with eight leading ones and eight bytes
inline constexpr usize kMaxEncodedSize = 9U;
/// Number of bits every byte adds to a symbol: one bit of each byte goes to the header
inline constexpr uint32t kBitsPerByte  = 7U;

/// @returns Number of bytes that @ref encode writes for a symbol
[[nodiscard]] constexpr auto encodedSize(uint64t sym) noexcept -> usize {
  constexpr uint32t kSignShift = 63U;

  // Symbols are symmetrical, so -64 needs two bytes even though one byte has room for it
  const uint64t Magnitude      = (sym >> kSignShift) != 0U ? 0U - sym : sym;

  // One bit is needed for the sign
  const auto Bits              = static_cast<usize>(dakt::bit_width(Magnitude)) + 1U;
  return dakt::min((Bits + kBitsPerByte - 1U) / kBitsPerByte, kMaxEncodedSize);
}

/// @brief Encodes a symbol
/// @returns Number of bytes written, or 0 if @p data is too small
[[nodiscard]] constexpr auto encode(uint64t sym, dakt::span<uint8t> data) noexcept -> usize {
  constexpr uint32t kHeaderOnes = 0xFF00U;
  constexpr uint32t kHeaderMask = 0x7FU;
  constexpr uint32t kSymMask    = 0xFFU;

  const usize       Size        = encodedSize(sym);

  if (data.size() < Size) {
    return 0U;
  }

  const auto Length  = static_cast<uint32t>(Size - 1U);

  // A nine byte symbol has no bits in the header
  const uint64t Top  = Size < kMaxEncodedSize ? sym >> (bit::kBitsPerByte * Length) : 0U;
  const uint64t Lead = (kHeaderOnes >> Length) & kSymMask;

  data[0U]           = static_cast<uint8t>(Lead | (Top & (kHeaderMask >> Length)));

  for (uint32t i = 1U; i <= Length; i++) {
    data[i] = static_cast<uint8t>((sym >> (bit::kBitsPerByte * (Length - i))) & kSymMask);
  }

  return Size;
}

/// @brief Decodes a symbol
/// @param [out] sym The symbol. Unchanged if there is not enough data.
/// @returns Number of bytes read, or 0 if @p data ends before the symbol does
[[nodiscard]] constexpr auto decode(uint64t& sym, dakt::span<const uint8t> data) noexcept -> usize {
  constexpr uint32t kHeaderSignBit = 0x40U;
  constexpr uint32t kByteSignShift = 7U;

  if (data.empty()) {
    return 0U;
  }

  const uint8t Header = data[0U];
  const auto   Length = static_cast<uint32t>(dakt::countl_one(Header));

  if (data.size() <= Length) {
    return 0U;
  }

  uint64t value = 0U;

  if (Length < kByteSignShift) {
    // Keep the bits below the sign bit and sign-extend them
    const uint64t Sign = kHeaderSignBit >> Length;
    value              = (Header & (Sign - 1U)) - (Header & Sign);
  } else if (Length == kByteSignShift) {
    // The header has no room for the sign, which is the top bit of the next byte
    value = 0U - uint64t{static_cast<uint32t>(data[1U]) >> kByteSignShift};
  }

  for (const uint8t Byte : data.subspan(1U, Length)) {
    value = (value << bit::kBitsPerByte) | Byte;
  }

  sym = value;
  return usize{Length} + 1U;
}

} // namespace dxbc_spv::util::vle

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_UTIL_VLE_HXX
