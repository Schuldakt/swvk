/// @file util.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief SHA-1 hash value with comparison and formatting
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <span>
#include <string>
#include <string_view>

#include <sha1/sha1.hxx>
#include <sha1/util.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

auto Sha1Hash::toString() const -> dakt::string {
  constexpr dakt::string_view kDigits     = "0123456789abcdef";
  constexpr uint32t           kNibbleMask = 0xFU;

  dakt::string                result;
  result.reserve(2U * m_digest.size());

  for (const uint32t Value : m_digest) {
    result += kDigits[(Value >> bit::kBitsPerNibble) & kNibbleMask];
    result += kDigits[Value & kNibbleMask];
  }

  return result;
}

auto Sha1Hash::compute(const void* data, usize size) noexcept -> Sha1Hash {
  const Sha1Data Chunk = {.data = data, .size = size};
  return compute(dakt::span(&Chunk, 1U));
}

auto Sha1Hash::compute(dakt::span<const Sha1Data> chunks) noexcept -> Sha1Hash {
  Sha1Context context;

  for (const Sha1Data& chunk : chunks) {
    context.update({static_cast<const uint8t*>(chunk.data), chunk.size});
  }

  return Sha1Hash(context.finish());
}

DAKTLIB_END_NAMESPACE_SWVK
