/// @file serialize.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compact binary form of a shader
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>
#include <span>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/util/bit.hxx>
#include <dxbc-spirv/util/vle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

// A shader is the number of instructions followed by the instructions. Each instruction is a token
// with the opcode and flags, the operand count, the type and the operands. A type is a token with
// the number of array dimensions and struct members, the array sizes and one byte per member. All
// numbers other than that byte use the variable-length encoding.

namespace {

/// Number of bits in the header of a type that hold the array dimensions
constexpr uint32t kDimensionBits = 2U;
static_assert(Type::kMaxArrayDimensions < (1U << kDimensionBits));

/// @brief Counts the bytes of a serialized shader
class SizeWriter {
  public:
    auto writeVle(uint64t sym) noexcept -> bool {
      m_size += util::vle::encodedSize(sym);
      return true;
    }

    auto writeByte(uint8t /*byte*/) noexcept -> bool {
      m_size += 1U;
      return true;
    }

    [[nodiscard]] auto getSize() const noexcept -> usize { return m_size; }

  private:
    usize m_size = 0U;
};

/// @brief Writes a serialized shader to a byte array
class SpanWriter {
  public:
    explicit SpanWriter(dakt::span<uint8t> data) noexcept
        : m_data(data) {}

    auto writeVle(uint64t sym) noexcept -> bool {
      const usize Written = util::vle::encode(sym, m_data);
      m_data              = m_data.subspan(Written);
      return Written != 0U;
    }

    auto writeByte(uint8t byte) noexcept -> bool {
      if (m_data.empty()) {
        return false;
      }

      m_data.front() = byte;
      m_data         = m_data.subspan(1U);
      return true;
    }

  private:
    /// The part that has not been written yet
    dakt::span<uint8t> m_data;
};

} // namespace

Serializer::Serializer(const Builder& builder)
    : m_builder(&builder)
    , m_def_map(builder.getDefCount()) {
  for (const Op& op : builder) {
    m_def_map[op.getDef().getId()] = m_op_count++;
  }
}

auto Serializer::computeSerializedSize() const -> usize {
  SizeWriter writer;
  writeShader(writer);
  return writer.getSize();
}

auto Serializer::serialize(dakt::span<uint8t> data) const -> bool {
  SpanWriter writer(data);
  return writeShader(writer);
}

template <typename Writer> auto Serializer::writeShader(Writer& writer) const -> bool {
  if (!writer.writeVle(m_op_count)) {
    return false;
  }

  for (const Op& op : *m_builder) {
    if (!writeOp(writer, op)) {
      return false;
    }
  }

  return true;
}

template <typename Writer> auto Serializer::writeOp(Writer& writer, const Op& op) const -> bool {
  const uint64t Token =
    uint64t{dakt::to_underlying(op.getOpCode())} | (uint64t{op.getFlags().raw()} << kOpCodeBits);

  if (!writer.writeVle(Token)
      || !writer.writeVle(op.getOperandCount())
      || !writeType(writer, op.getType())) {
    return false;
  }

  const uint32t RefCount = op.getFirstLiteralOperandIndex();
  const uint32t OpIndex  = m_def_map[op.getDef().getId()];

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    const Operand Arg = op.getOperand(i);
    const uint64t Sym = i < RefCount
                          ? static_cast<uint64t>(computeRelativeDef(OpIndex, Arg.as<SsaDef>()))
                          : Arg.as<uint64t>();

    if (!writer.writeVle(Sym)) {
      return false;
    }
  }

  return true;
}

template <typename Writer> auto Serializer::writeType(Writer& writer, const Type& type) -> bool {
  const uint64t Header =
    uint64t{type.getArrayDimensions()} | (uint64t{type.getStructMemberCount()} << kDimensionBits);

  if (!writer.writeVle(Header)) {
    return false;
  }

  for (uint32t i = 0U; i < type.getArrayDimensions(); i++) {
    if (!writer.writeVle(type.getArraySize(i))) {
      return false;
    }
  }

  for (uint32t i = 0U; i < type.getStructMemberCount(); i++) {
    const BasicType Member = type.getBaseType(i);
    const uint32t   Byte   = dakt::to_underlying(Member.getBaseType())
                             | ((Member.getVectorSize() - 1U) << kScalarTypeBits);

    if (!writer.writeByte(static_cast<uint8t>(Byte))) {
      return false;
    }
  }

  return true;
}

auto Serializer::computeRelativeDef(uint32t opIndex, SsaDef argDef) const -> int64t {
  // An instruction never refers to itself, so 0 is free for null definitions
  return argDef ? int64t{opIndex} - int64t{m_def_map[argDef.getId()]} : 0;
}

auto Deserializer::deserialize(Builder& builder) -> bool {
  builder.clear();

  uint64t opCount = 0U;

  // Every instruction takes more than one byte
  if (!readVle(opCount) || opCount > m_data.size()) {
    return false;
  }

  // Instructions can refer to later ones, which the builder does not allow when adding them.
  // Reserve the definitions with instructions that have no operands first.
  dakt::vector<Op> ops;
  ops.reserve(opCount);

  while (!m_data.empty()) {
    const SsaDef Def(static_cast<uint32t>(ops.size() + 1U));
    Op&          op = ops.emplace_back();

    if (!readOp(op, Def)) {
      return false;
    }

    const bool                    bIsUnique = op.isConstant() || op.isUndef();
    [[maybe_unused]] const SsaDef Result =
      builder.add(bIsUnique ? op : Op(op.getOpCode(), op.getType()));

    assert(Result == Def);
  }

  // Operands of a shader that was cut off can refer to instructions that do not exist
  if (ops.size() != opCount) {
    return false;
  }

  for (Op& op : ops) {
    if (!op.isConstant() && !op.isUndef()) {
      const SsaDef Def = op.getDef();
      builder.rewriteOp(Def, dakt::move(op));
    }
  }

  return true;
}

auto Deserializer::readVle(uint64t& sym) -> bool {
  const usize Read = util::vle::decode(sym, m_data);
  m_data           = m_data.subspan(Read);
  return Read != 0U;
}

auto Deserializer::readOp(Op& op, SsaDef def) -> bool {
  uint64t token        = 0U;
  uint64t operandCount = 0U;
  Type    type;

  if (!readVle(token) || !readVle(operandCount) || !readType(type)) {
    return false;
  }

  // Every operand takes at least one byte
  if (operandCount > m_data.size()) {
    return false;
  }

  const auto    Code = static_cast<OpCode>(util::bextract(token, 0U, kOpCodeBits));
  const OpFlags Flags(static_cast<uint8t>(token >> kOpCodeBits));

  // The number of operands must be known in order to find out which ones are literals
  op = Op(Code, Flags, dakt::move(type), static_cast<uint32t>(operandCount));
  op.setSsaDef(def);

  const uint32t RefCount = op.getFirstLiteralOperandIndex();

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    uint64t sym = 0U;

    if (!readVle(sym)) {
      return false;
    }

    if (i >= RefCount) {
      op.setOperand(i, sym);
    } else if (sym != 0U) {
      op.setOperand(i, SsaDef(def.getId() - static_cast<uint32t>(sym)));
    }
  }

  return true;
}

auto Deserializer::readType(Type& type) -> bool {
  uint64t header = 0U;

  if (!readVle(header)) {
    return false;
  }

  const uint64t Dimensions = util::bextract(header, 0U, kDimensionBits);
  const uint64t Members    = header >> kDimensionBits;

  if (Dimensions > Type::kMaxArrayDimensions || Members > Type::kMaxStructMembers) {
    return false;
  }

  for (uint64t i = 0U; i < Dimensions; i++) {
    uint64t size = 0U;

    if (!readVle(size)) {
      return false;
    }

    type.addArrayDimension(static_cast<uint32t>(size));
  }

  if (Members > m_data.size()) {
    return false;
  }

  for (const uint8t Byte : m_data.first(Members)) {
    const auto Scalar = static_cast<ScalarType>(util::bextract(Byte, 0U, kScalarTypeBits));
    type.addStructMember(Scalar, (uint32t{Byte} >> kScalarTypeBits) + 1U);
  }

  m_data = m_data.subspan(Members);
  return true;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
