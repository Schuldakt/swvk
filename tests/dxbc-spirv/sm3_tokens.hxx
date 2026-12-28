/// @file sm3_tokens.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Assembles Direct3D 9 shader bytecode for tests
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_DXBC_SPIRV_SM3_TOKENS_HXX
#define SWVK_TESTS_DXBC_SPIRV_SM3_TOKENS_HXX

#include <core/config>

#include <array>
#include <bit>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <vector>

#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3::test {

using util::Component;
using util::ComponentBit;
using util::Swizzle;
using util::WriteMask;

inline constexpr uint32t kVersionMajor3 = 3U;

/// @returns Token of a register, without the fields that depend on the kind of the operand
constexpr auto makeRegister(RegisterType type, uint32t index) -> uint32t {
  const uint32t Token = token::setRegisterType(token::kIsRegister.set(0U, 1U), type);
  return token::kRegisterIndex.set(Token, index);
}

/// @returns Token of a destination operand
constexpr auto makeDst(RegisterType type, uint32t index, WriteMask mask = ComponentBit::kAll)
  -> uint32t {
  return token::kWriteMask.set(makeRegister(type, index), mask.raw());
}

/// @returns Token of a source operand
constexpr auto makeSrc(RegisterType    type,
                       uint32t         index,
                       Swizzle         swizzle  = Swizzle::identity(),
                       OperandModifier modifier = OperandModifier::kNone) -> uint32t {
  const uint32t Token = token::kSwizzle.set(makeRegister(type, index), swizzle.raw());
  return token::kSrcModifier.set(Token, dakt::to_underlying(modifier));
}

/// @returns Declaration token of a shader input or output
constexpr auto makeSemantic(SemanticUsage usage, uint32t index) -> uint32t {
  const uint32t Token = token::kIsRegister.set(0U, 1U);
  return token::kSemanticIndex.set(token::kSemanticUsage.set(Token, dakt::to_underlying(usage)),
                                   index);
}

/// @returns Declaration token of a sampler
constexpr auto makeTextureType(TextureType type) -> uint32t {
  return token::kTextureType.set(token::kIsRegister.set(0U, 1U), dakt::to_underlying(type));
}

/// @returns Instruction token without a length
constexpr auto makeOp(OpCode opCode, uint32t control = 0U) -> uint32t {
  return token::kOpControl.set(token::kOpCode.set(0U, dakt::to_underlying(opCode)), control);
}

/// @returns Bits of a float
constexpr auto bits(float value) -> uint32t {
  return dakt::bit_cast<uint32t>(value);
}

/// @brief Bytecode of a shader
class Bytecode {
  public:
    Bytecode(ShaderType type, uint32t major, uint32t minor)
        : m_major(major) {
      uint32t version = token::kVersionMarker.set(0U, token::kVersionMarkerValue);
      version         = token::kShaderType.set(version, dakt::to_underlying(type));
      version         = token::kMajorVersion.set(version, major);
      addToken(token::kMinorVersion.set(version, minor));
    }

    /// @brief Appends an instruction, with its length if the shader model has one
    auto add(uint32t op, dakt::initializer_list<uint32t> operands = {}) -> Bytecode& {
      const auto Length = static_cast<uint32t>(operands.size());
      addToken(m_major >= 2U ? token::kOpLength.set(op, Length) : op);

      for (const uint32t Operand : operands) {
        addToken(Operand);
      }

      return *this;
    }

    auto add(OpCode opCode, dakt::initializer_list<uint32t> operands = {}) -> Bytecode& {
      return add(makeOp(opCode), operands);
    }

    /// @brief Appends a comment, padded with null characters to whole tokens
    auto addComment(dakt::string_view data) -> Bytecode& {
      const usize Tokens = (data.size() + sizeof(uint32t) - 1U) / sizeof(uint32t);
      addToken(token::kCommentLength.set(makeOp(OpCode::kComment), static_cast<uint32t>(Tokens)));
      const usize End = m_bytes.size() + (Tokens * sizeof(uint32t));
      m_bytes.insert(m_bytes.end(), data.begin(), data.end());
      m_bytes.resize(End);
      return *this;
    }

    /// @brief Appends the end token
    auto end() -> Bytecode& {
      addToken(dakt::to_underlying(OpCode::kEnd));
      return *this;
    }

    /// @returns Reader for the bytecode, which must outlive the reader
    [[nodiscard]] auto reader() const -> util::ByteReader { return util::ByteReader(m_bytes); }

    [[nodiscard]] auto size() const noexcept -> usize { return m_bytes.size(); }

  private:
    dakt::vector<uint8t> m_bytes;
    uint32t              m_major = 0U;

    void                 addToken(uint32t token) {
      const auto Bytes = dakt::bit_cast<dakt::array<uint8t, sizeof(token)>>(token);
      m_bytes.insert(m_bytes.end(), Bytes.begin(), Bytes.end());
    }
};

/// @brief An entry of a constant table
struct TableEntry {
    dakt::string_view name;
    uint32t           registerSet = 0U;
    uint32t           index       = 0U;
    uint32t           count       = 0U;
};

/// @returns Data of a comment with a constant table, as Microsoft's compiler writes it
inline auto makeConstantTable(dakt::initializer_list<TableEntry> entries,
                              dakt::string_view creator = "Microsoft (R) HLSL Shader Compiler")
  -> dakt::string {
  constexpr uint32t kHeaderSize = 28U;
  constexpr uint32t kEntrySize  = 20U;

  dakt::string      header;
  dakt::string      strings;

  const auto        Append = [&header](auto value) -> void {
    const auto Bytes = dakt::bit_cast<dakt::array<char, sizeof(value)>>(value);
    header.append(Bytes.begin(), Bytes.end());
  };

  const auto StringOffset =
    static_cast<uint32t>(kHeaderSize + (static_cast<uint32t>(entries.size()) * kEntrySize));

  strings.append(creator).push_back('\0');

  header.append("CTAB");
  Append(kHeaderSize);
  Append(StringOffset);
  Append(uint32t{0U}); // Shader version
  Append(static_cast<uint32t>(entries.size()));
  Append(kHeaderSize);
  Append(uint32t{0U}); // Flags
  Append(StringOffset);

  for (const TableEntry& entry : entries) {
    Append(StringOffset + static_cast<uint32t>(strings.size()));
    Append(static_cast<uint16t>(entry.registerSet));
    Append(static_cast<uint16t>(entry.index));
    Append(static_cast<uint16t>(entry.count));
    Append(uint16t{0U}); // Reserved
    Append(uint32t{0U}); // Type
    Append(uint32t{0U}); // Default value
    strings.append(entry.name).push_back('\0');
  }

  return header + strings;
}

} // namespace dxbc_spv::sm3::test

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_DXBC_SPIRV_SM3_TOKENS_HXX
