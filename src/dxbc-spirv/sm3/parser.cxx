/// @file parser.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Parser for Direct3D 9 shader bytecode
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <dxbc-spirv/util/log.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

namespace {

using ir::ScalarType;

/// @brief Header of the constant table, as stored in the comment
struct CommentConstantTable {
    uint32t size;               ///< Size of this structure
    uint32t creatorOffset;      ///< Name of the compiler, null-terminated
    uint32t shaderVersion;
    uint32t constantsCount;     ///< Number of @ref CommentConstantInfo entries
    uint32t constantInfoOffset; ///< First entry
    uint32t flags;              ///< Flags that the shader was compiled with
    uint32t targetOffset;       ///< Name of the shader model, null-terminated
};

/// @brief Entry of the constant table, as stored in the comment. All offsets are relative to the
///        header.
struct CommentConstantInfo {
    uint32t nameOffset;  ///< Name of the constant, null-terminated
    uint16t registerSet; ///< See @ref ConstantType
    uint16t registerIndex;
    uint16t registerCount;
    uint16t reserved;
    uint32t typeInfoOffset;
    uint32t defaultValueOffset;
};

/// @brief Reads a structure that is stored at an offset from the current one
template <typename T>
auto readStruct(const util::ByteReader& reader, usize offset) -> dakt::optional<T> {
  dakt::array<uint8t, sizeof(T)> bytes{};

  if (!reader.getRangeRelative(offset, sizeof(T)).read(dakt::span<uint8t>(bytes))) {
    return dakt::nullopt;
  }

  return dakt::bit_cast<T>(bytes);
}

/// @brief Reads a null-terminated string that is stored at an offset from the current one
///
/// The string ends with the data if there is no null character.
auto readStringAt(const util::ByteReader& reader, usize offset) -> dakt::optional<dakt::string> {
  if (offset >= reader.getRemaining()) {
    return dakt::nullopt;
  }

  util::ByteReader stringReader = reader.getRangeRelative(offset, reader.getRemaining() - offset);
  dakt::string     result;
  stringReader.readString(result);
  return result;
}

auto toConstantType(uint16t registerSet) -> ConstantType {
  switch (registerSet) {
    case 0U: return ConstantType::kBool;
    case 1U: return ConstantType::kInt4;
    case 2U: return ConstantType::kFloat4;
    case 3U: return ConstantType::kSampler;
    default: return ConstantType::kUnknown;
  }
}

constexpr auto dst(ScalarType type = ScalarType::kF32) -> OperandInfo {
  return {.kind = OperandKind::kDstReg, .type = type};
}

constexpr auto src(ScalarType type = ScalarType::kF32) -> OperandInfo {
  return {.kind = OperandKind::kSrcReg, .type = type};
}

constexpr auto imm(ScalarType type) -> OperandInfo {
  return {.kind = OperandKind::kImm32, .type = type};
}

/// @returns Operands of an instruction in the latest shader model that has it, or nothing if the
///          opcode is unknown
auto getLatestLayout(OpCode opCode) -> dakt::optional<InstructionLayout> {
  switch (opCode) {
    case OpCode::kNop:
    case OpCode::kRet:
    case OpCode::kEndLoop:
    case OpCode::kEndRep:
    case OpCode::kElse:
    case OpCode::kEndIf:
    case OpCode::kBreak:
    case OpCode::kReserved0:
    case OpCode::kPhase:
    case OpCode::kComment:
    case OpCode::kEnd         : return InstructionLayout();

    case OpCode::kTexKill     :
    case OpCode::kTexDepth    : return InstructionLayout{dst()};

    case OpCode::kMov         :
    case OpCode::kRcp         :
    case OpCode::kRsq         :
    case OpCode::kExp         :
    case OpCode::kLog         :
    case OpCode::kLit         :
    case OpCode::kFrc         :
    case OpCode::kAbs         :
    case OpCode::kNrm         :
    case OpCode::kSinCos      :
    case OpCode::kTexCrd      :
    case OpCode::kTexBem      :
    case OpCode::kTexBemL     :
    case OpCode::kTexReg2Ar   :
    case OpCode::kTexReg2Gb   :
    case OpCode::kTexM3x2Pad  :
    case OpCode::kTexM3x2Tex  :
    case OpCode::kTexM3x3Pad  :
    case OpCode::kTexM3x3Tex  :
    case OpCode::kTexM3x3VSpec:
    case OpCode::kExpP        :
    case OpCode::kLogP        :
    case OpCode::kTexReg2Rgb  :
    case OpCode::kTexDp3Tex   :
    case OpCode::kTexM3x2Depth:
    case OpCode::kTexDp3      :
    case OpCode::kTexM3x3     :
    case OpCode::kDsX         :
    case OpCode::kDsY         : return InstructionLayout{dst(), src()};

    case OpCode::kAdd         :
    case OpCode::kSub         :
    case OpCode::kMul         :
    case OpCode::kDp3         :
    case OpCode::kDp4         :
    case OpCode::kMin         :
    case OpCode::kMax         :
    case OpCode::kSlt         :
    case OpCode::kSge         :
    case OpCode::kDst         :
    case OpCode::kM4x4        :
    case OpCode::kM4x3        :
    case OpCode::kM3x4        :
    case OpCode::kM3x3        :
    case OpCode::kM3x2        :
    case OpCode::kPow         :
    case OpCode::kCrs         :
    case OpCode::kTexM3x3Spec :
    case OpCode::kBem         :
    case OpCode::kTexLdl      : return InstructionLayout{dst(), src(), src()};

    case OpCode::kMad         :
    case OpCode::kLrp         :
    case OpCode::kSgn         :
    case OpCode::kCnd         :
    case OpCode::kDp2Add      : return InstructionLayout{dst(), src(), src(), src()};
    case OpCode::kCmp         : return InstructionLayout{dst(ScalarType::kBool), src(), src(), src()};

    case OpCode::kTexLd       : return InstructionLayout{dst(), src(), src(ScalarType::kSampler)};
    case OpCode::kTexLdd      : return InstructionLayout{dst(), src(), src(), src(), src()};

    case OpCode::kIfC         :
    case OpCode::kBreakC      : return InstructionLayout{src(), src()};
    case OpCode::kSetP        : return InstructionLayout{dst(ScalarType::kBool), src(), src()};

    case OpCode::kIf          :
    case OpCode::kBreakP      : return InstructionLayout{src(ScalarType::kBool)};
    case OpCode::kRep         : return InstructionLayout{src(ScalarType::kI32)};
    case OpCode::kLoop        : return InstructionLayout{dst(ScalarType::kI32), src(ScalarType::kI32)};

    case OpCode::kLabel       : return InstructionLayout{dst(ScalarType::kUnknown)};
    case OpCode::kCall        : return InstructionLayout{src(ScalarType::kUnknown)};
    case OpCode::kCallNz:
      return InstructionLayout{src(ScalarType::kUnknown), src(ScalarType::kBool)};

    case OpCode::kDcl:
      return InstructionLayout{
       {.kind = OperandKind::kDcl, .type = ScalarType::kUnknown},
       dst(ScalarType::kUnknown),
      };

    case OpCode::kMova: return InstructionLayout{dst(ScalarType::kI32), src(ScalarType::kUnknown)};

    case OpCode::kDef : return InstructionLayout{dst(), imm(ScalarType::kF32)};
    case OpCode::kDefI: return InstructionLayout{dst(ScalarType::kI32), imm(ScalarType::kI32)};
    case OpCode::kDefB: return InstructionLayout{dst(ScalarType::kBool), imm(ScalarType::kBool)};
  }

  return dakt::nullopt;
}

/// @returns Number of operands of the TexLd instruction before shader model 2
auto getOldTexLdOperandCount(uint32t minorVersion) -> uint32t {
  if (minorVersion > 4U) {
    return 0U;
  }

  return minorVersion == 4U ? 2U : 1U;
}

} // namespace

ConstantTable::ConstantTable(util::ByteReader reader) {
  constexpr dakt::string_view kMicrosoft = "Microsoft";

  util::FourCC                fourCC;
  if (!reader.read(fourCC) || fourCC != util::FourCC("CTAB")) {
    return;
  }

  const auto Header = readStruct<CommentConstantTable>(reader, 0U);
  if (!Header || Header->size != sizeof(CommentConstantTable)) {
    return;
  }

  // Don't trust the information if the shader comes from another compiler
  const auto Creator = readStringAt(reader, Header->creatorOffset);
  if (!Creator || !Creator->starts_with(kMicrosoft)) {
    return;
  }

  for (usize i = 0U; i < Header->constantsCount; i++) {
    const auto Entry = readStruct<CommentConstantInfo>(
      reader, Header->constantInfoOffset + (sizeof(CommentConstantInfo) * i));
    if (!Entry) {
      return;
    }

    auto name = readStringAt(reader, Entry->nameOffset);
    if (!name) {
      return;
    }

    m_constants.push_back({
     .name        = dakt::move(*name),
     .registerSet = toConstantType(Entry->registerSet),
     .index       = Entry->registerIndex,
     .count       = Entry->registerCount,
    });
  }

  dakt::ranges::stable_sort(m_constants, {}, [](const ConstantInfo& info) -> auto {
    return dakt::tuple(info.index, info.count);
  });
}

auto ConstantTable::findConstantInfo(ConstantType type, uint32t index) const
  -> const ConstantInfo* {
  for (const ConstantInfo& info : m_constants) {
    if (info.registerSet == type && index >= info.index && index - info.index < info.count) {
      return &info;
    }
  }

  return nullptr;
}

auto ConstantTable::findConstantInfo(RegisterType type, uint32t index) const
  -> const ConstantInfo* {
  const auto Constant = constantTypeFromRegisterType(type);
  return Constant ? findConstantInfo(*Constant, index) : nullptr;
}

Operand::Operand(util::ByteReader&  reader,
                 const OperandInfo& info,
                 const Instruction& op,
                 const ShaderInfo&  shaderInfo)
    : m_info(info)
    , m_valid(readTokens(reader, op, shaderInfo)) {
}

auto Operand::isScalar(const ShaderInfo& shaderInfo) const noexcept -> bool {
  switch (getRegisterType()) {
    case RegisterType::kLoop:
    case RegisterType::kConstBool:
    case RegisterType::kDepthOut : return true;

    case RegisterType::kRasterizerOut:
      return getIndex()
             == dakt::to_underlying(RasterizerOutIndex::kFog)
             || getIndex()
             == dakt::to_underlying(RasterizerOutIndex::kPointSize);

    case RegisterType::kMiscType: return getIndex() == dakt::to_underlying(MiscTypeIndex::kFace);

    case RegisterType::kAddr:
      return shaderInfo.getType() == ShaderType::kVertex && shaderInfo.getVersion().major == 1U;

    default: return false;
  }
}

auto Operand::getSelectionMode(const ShaderInfo& shaderInfo) const noexcept -> SelectionMode {
  if (isScalar(shaderInfo)) {
    return SelectionMode::kSelect1;
  }

  return m_info.kind == OperandKind::kDstReg ? SelectionMode::kMask : SelectionMode::kSwizzle;
}

auto Operand::getSwizzle(const ShaderInfo& shaderInfo) const noexcept -> util::Swizzle {
  assert(m_info.kind == OperandKind::kSrcReg);
  return isScalar(shaderInfo) ? util::Swizzle(util::Component::kX) : token::getSwizzle(m_token);
}

auto Operand::getWriteMask(const ShaderInfo& shaderInfo) const noexcept -> util::WriteMask {
  assert(m_info.kind == OperandKind::kDstReg);
  return isScalar(shaderInfo)
           ? util::WriteMask(util::ComponentBit::kX)
           : util::WriteMask(static_cast<uint8t>(token::kWriteMask.get(m_token)));
}

auto Operand::readTokens(util::ByteReader&  reader,
                         const Instruction& op,
                         const ShaderInfo&  shaderInfo) -> bool {
  if (!reader.read(m_token)) {
    util::logError("Failed to read operand token.");
    return false;
  }

  if (m_info.kind == OperandKind::kImm32) {
    return readImmediate(reader, op.getDst().isScalar(shaderInfo));
  }

  if (m_info.kind != OperandKind::kDstReg && m_info.kind != OperandKind::kSrcReg) {
    return true;
  }

  if (token::kIsRegister.get(m_token) == 0U) {
    util::logError("Token is not an operand.");
    return false;
  }

  if (hasRelativeAddressing() && !readAddress(reader, shaderInfo)) {
    return false;
  }

  m_predicated = m_info.kind == OperandKind::kDstReg && op.isPredicated();
  return !m_predicated || readPredicate(reader);
}

auto Operand::readImmediate(util::ByteReader& reader, bool scalar) -> bool {
  m_immediate[0U] = m_token;

  for (uint32t i = 1U; i < m_immediate.size() && !scalar; i++) {
    if (!reader.read(m_immediate[i])) {
      util::logError("Failed to read immediate value.");
      return false;
    }
  }

  return true;
}

auto Operand::readAddress(util::ByteReader& reader, const ShaderInfo& shaderInfo) -> bool {
  const RegisterType Type = getRegisterType();

  if (Type
      != RegisterType::kConst
      && Type
      != RegisterType::kOutput
      && Type
      != RegisterType::kInput) {
    util::logError("Invalid register specified for relative indexing.");
    return false;
  }

  if (!hasExtraRelativeAddressingToken(m_info.kind, shaderInfo)) {
    m_address_token = token::setRegisterType(0U, RegisterType::kAddr);
    return true;
  }

  // The index is either the address register or the loop counter
  if (!reader.read(m_address_token)) {
    util::logError("Failed to read relative addressing token.");
    return false;
  }

  const RegisterType AddressType = token::getRegisterType(m_address_token);

  if (AddressType != RegisterType::kAddr && AddressType != RegisterType::kLoop) {
    util::logError("Invalid register specified as relative index.");
    return false;
  }

  if (token::kRegisterIndex.get(m_address_token) != 0U) {
    util::logError("Relative addressing register index needs to be 0.");
    return false;
  }

  if (token::kRelativeAddressing.get(m_address_token) != 0U) {
    util::logError("Nested relative addressing is illegal.");
    return false;
  }

  return true;
}

auto Operand::readPredicate(util::ByteReader& reader) -> bool {
  if (!reader.read(m_predicate_token)) {
    util::logError("Failed to read predicate token.");
    return false;
  }

  if (token::kIsRegister.get(m_predicate_token) == 0U) {
    util::logError("Predicate token is not an operand.");
    return false;
  }

  if (token::getRegisterType(m_predicate_token) != RegisterType::kPredicate) {
    util::logError("Invalid predicate register type.");
    return false;
  }

  if (token::kRegisterIndex.get(m_predicate_token) != 0U) {
    util::logError("Invalid predicate register index.");
    return false;
  }

  const OperandModifier Modifier = getPredicateModifier();

  if (Modifier != OperandModifier::kNone && Modifier != OperandModifier::kNot) {
    util::logError("Invalid modifier on the predicate token.");
    return false;
  }

  return true;
}

Instruction::Instruction(util::ByteReader& reader, const ShaderInfo& info) {
  if (!reader.read(m_token)) {
    return;
  }

  const InstructionLayout Layout   = getLayout(info);
  const usize             ByteSize = getTokenCount(info, Layout) * sizeof(uint32t);

  // Read the operands from a separate reader, so that the base reader ends up at the next
  // instruction no matter how many tokens they use
  util::ByteReader tokenReader     = reader.getRangeRelative(0U, ByteSize);
  reader.skip(ByteSize);

  for (const OperandInfo& operandInfo : Layout.operands()) {
    const Operand Arg(tokenReader, operandInfo, *this, info);

    if (!Arg) {
      util::logError("Failed to read operand.");
      return;
    }

    m_operands[m_operand_count++] = Arg;
  }

  if (getOpCode() == OpCode::kComment) {
    m_comment_data = tokenReader.getData();
  }

  assert(getOpCode() == OpCode::kComment || tokenReader.getRemaining() == 0U);
  m_valid = true;
}

auto Instruction::getLayout(const ShaderInfo& info) const -> InstructionLayout {
  constexpr uint32t   kNewSinCosVersion  = 3U;
  constexpr uint32t   kGenericMovVersion = 3U;

  const OpCode        Code               = getOpCode();
  const ShaderVersion Version            = info.getVersion();
  const auto          Latest             = getLatestLayout(Code);

  if (!Latest) {
    util::logError("No layout known for opcode: ", Code);
    return {};
  }

  InstructionLayout result = *Latest;

  switch (Code) {
    case OpCode::kSinCos:
      // Takes two registers that need to have the value of specific constants
      if (Version.major < kNewSinCosVersion) {
        result.add(src());
        result.add(src());
      }
      break;

    case OpCode::kTexLd:
      // Up to 1.3, the destination is a texture register, and its index is the one of the sampler
      // and of the texture coordinate. In 1.4, the texture coordinate is a source operand and the
      // index of the destination is the one of the sampler.
      if (Version.major < 2U) {
        result.truncate(getOldTexLdOperandCount(Version.minor));
      }
      break;

    case OpCode::kTexCrd:
      // Up to 1.3, the destination is a texture register that gets the texture coordinate with
      // the same index
      if (Version.major == 1U && Version.minor < 4U) {
        result.truncate(1U);
      }
      break;

    case OpCode::kMov:
      if (Version.major >= kGenericMovVersion) {
        result.setType(0U, ScalarType::kUnknown);
      }
      break;

    default: break;
  }

  return result;
}

auto Instruction::getTokenCount(const ShaderInfo&        info,
                                const InstructionLayout& layout) const noexcept -> uint32t {
  switch (getOpCode()) {
    case OpCode::kComment: return token::kCommentLength.get(m_token);
    case OpCode::kEnd    :
    case OpCode::kPhase  : return 0U;
    default              : break;
  }

  if (info.getVersion().major >= 2U) {
    return token::kOpLength.get(m_token);
  }

  // The length is not stored before 2.0. There is no predication, and relative addressing has no
  // token of its own, so only immediate operands have more than one token.
  uint32t count = 0U;

  for (const OperandInfo& operand : layout.operands()) {
    const bool bVector  = operand.kind == OperandKind::kImm32 && operand.type != ScalarType::kBool;
    count              += bVector ? util::kMaxComponents : 1U;
  }

  return count;
}

auto Parser::parseInstruction() -> Instruction {
  assert(!m_past_end);

  const Instruction Result(m_reader, m_info);
  m_past_end = Result.getOpCode() == OpCode::kEnd;
  return Result;
}

auto operator<<(dakt::ostream& os, const ShaderInfo& info) -> dakt::ostream& {
  return os << info.getType() << '_' << info.getVersion().major << '_' << info.getVersion().minor;
}

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK
