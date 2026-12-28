/// @file shader_key.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Identifies a shader by stage, size and code hash
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <span>
#include <string>
#include <string_view>

#include <swtor-vk/hash.hxx>
#include <swtor-vk/shader_key.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

SwvkShaderHash::SwvkShaderHash(VkShaderStageFlagBits    stage,
                               uint32t                  codeSize,
                               dakt::span<const uint8t> hash,
                               dakt::span<const uint8t> metaHash) noexcept
    : m_stage(static_cast<uint16t>(stage))
    , m_size(codeSize) {
  fold(metaHash, fold(hash, 0U));
}

auto SwvkShaderHash::fold(dakt::span<const uint8t> bytes, usize index) noexcept -> usize {
  const dakt::span Words(m_hash);

  for (usize i = 0U; i < bytes.size(); i += sizeof(uint32t)) {
    // Little-endian 32-bit value
    uint32t dword = 0U;
    uint32t shift = 0U;

    for (const uint8t Byte : bytes.subspan(i, sizeof(uint32t))) {
      dword |= uint32t{Byte} << shift;
      shift += bit::kBitsPerByte;
    }

    Words[index] ^= dword;
    index         = (index + 1U) % Words.size();
  }

  return index;
}

auto SwvkShaderHash::toString() const -> dakt::string {
  constexpr dakt::string_view kDigits     = "0123456789abcdef";
  constexpr uint32t           kNibbleMask = 0xFU;
  constexpr usize             kNameSize   = 48U;

  dakt::string                name;
  name.reserve(kNameSize);

  switch (m_stage) {
    case VK_SHADER_STAGE_VERTEX_BIT                 : name = "vs"; break;
    case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT   : name = "tcs"; break;
    case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT: name = "tes"; break;
    case VK_SHADER_STAGE_GEOMETRY_BIT               : name = "gs"; break;
    case VK_SHADER_STAGE_FRAGMENT_BIT               : name = "fs"; break;
    case VK_SHADER_STAGE_COMPUTE_BIT                : name = "cs"; break;
    default                                         : name = "shdr"; break;
  }

  name += '.';

  // Each word byte by byte, lowest byte first, high digit before low digit
  for (const uint32t Word : m_hash) {
    for (uint32t shift = 0U; shift < bit::kBitsPerDword; shift += bit::kBitsPerByte) {
      name += kDigits[(Word >> (shift + bit::kBitsPerNibble)) & kNibbleMask];
      name += kDigits[(Word >> shift) & kNibbleMask];
    }
  }

  return name;
}

auto SwvkShaderHash::eq(const SwvkShaderHash& other) const noexcept -> bool {
  return m_stage == other.m_stage && m_size == other.m_size && m_hash == other.m_hash;
}

auto SwvkShaderHash::hash() const noexcept -> usize {
  SwvkHashState state;
  state.add(m_stage);
  state.add(m_size);

  for (const uint32t Word : m_hash) {
    state.add(Word);
  }

  return state.value();
}

DAKTLIB_END_NAMESPACE_SWVK
