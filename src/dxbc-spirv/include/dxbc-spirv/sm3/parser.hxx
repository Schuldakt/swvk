/// @file parser.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Parser for Direct3D 9 shader bytecode
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_SM3_PARSER_HXX
#define SWVK_DXBC_SPIRV_SM3_PARSER_HXX

#include <core/config>

#include <array>
#include <bit>
#include <cassert>
#include <concepts>
#include <initializer_list>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/bit.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

/// Encoding of the 32-bit tokens that the bytecode consists of
namespace token {

/// @brief A range of bits in a token
struct Field {
    uint32t first = 0U;
    uint32t count = 0U;

    /// @returns Value of the field in @p token
    [[nodiscard]] constexpr auto get(uint32t token) const noexcept -> uint32t {
      return util::bextract(token, first, count);
    }

    /// @returns @p token with the field set to @p value
    [[nodiscard]] constexpr auto set(uint32t token, uint32t value) const noexcept -> uint32t {
      return util::binsert(token, value, first, count);
    }
};

// Version token
inline constexpr Field kMinorVersion{.first = 0U, .count = 8U};
inline constexpr Field kMajorVersion{.first = 8U, .count = 8U};
inline constexpr Field kShaderType{.first = 16U, .count = 1U};
inline constexpr Field kVersionMarker{.first = 17U, .count = 15U};

/// Value of @c kVersionMarker in a valid version token
inline constexpr uint32t kVersionMarkerValue = 0x7FFFU;

// Instruction token
inline constexpr Field kOpCode{.first = 0U, .count = 16U};
/// Comparison mode or texture load mode, depending on the opcode
inline constexpr Field kOpControl{.first = 16U, .count = 8U};
/// Number of tokens that follow. Zero before shader model 2.
inline constexpr Field kOpLength{.first = 24U, .count = 4U};
inline constexpr Field kOpPredicated{.first = 28U, .count = 1U};
inline constexpr Field kOpCoissued{.first = 30U, .count = 1U};
/// Number of tokens in a comment
inline constexpr Field kCommentLength{.first = 16U, .count = 15U};

// Register token. Also used for relative addressing and predicates.
inline constexpr Field kRegisterIndex{.first = 0U, .count = 11U};
inline constexpr Field kRegisterTypeHigh{.first = 11U, .count = 2U};
inline constexpr Field kRelativeAddressing{.first = 13U, .count = 1U};
inline constexpr Field kRegisterTypeLow{.first = 28U, .count = 3U};
/// Set in every register token
inline constexpr Field kIsRegister{.first = 31U, .count = 1U};

// Source register token
inline constexpr Field kSwizzle{.first = 16U, .count = 8U};
inline constexpr Field kSrcModifier{.first = 24U, .count = 4U};

// Destination register token
inline constexpr Field kWriteMask{.first = 16U, .count = 4U};
inline constexpr Field kSaturate{.first = 20U, .count = 1U};
inline constexpr Field kPartialPrecision{.first = 21U, .count = 1U};
inline constexpr Field kCentroid{.first = 22U, .count = 1U};
/// Signed power of two that the result is multiplied with
inline constexpr Field kResultShift{.first = 24U, .count = 4U};

// Declaration token
inline constexpr Field kSemanticUsage{.first = 0U, .count = 4U};
inline constexpr Field kSemanticIndex{.first = 16U, .count = 4U};
inline constexpr Field kTextureType{.first = 27U, .count = 4U};

/// @returns Register type of a register token
[[nodiscard]] constexpr auto getRegisterType(uint32t token) noexcept -> RegisterType {
  return static_cast<RegisterType>((kRegisterTypeHigh.get(token) << kRegisterTypeLow.count)
                                   | kRegisterTypeLow.get(token));
}

/// @returns Register token with the register type replaced
[[nodiscard]] constexpr auto setRegisterType(uint32t token, RegisterType type) noexcept -> uint32t {
  const uint32t Value = dakt::to_underlying(type);
  return kRegisterTypeHigh.set(kRegisterTypeLow.set(token, Value), Value >> kRegisterTypeLow.count);
}

/// @returns Swizzle of a register token
[[nodiscard]] constexpr auto getSwizzle(uint32t token) noexcept -> util::Swizzle {
  return util::Swizzle(static_cast<uint8t>(kSwizzle.get(token)));
}

} // namespace token

/// @returns Shader stage in the intermediate representation
[[nodiscard]] constexpr auto resolveShaderStage(ShaderType type) noexcept -> ir::ShaderStage {
  return type == ShaderType::kPixel ? ir::ShaderStage::kPixel : ir::ShaderStage::kVertex;
}

/// @brief Shader type and version, which is the first token of a shader
class ShaderInfo {
  public:
    /// @brief Creates an invalid shader info
    constexpr ShaderInfo() = default;

    /// @brief Reads the version token. The result is invalid if there is none.
    constexpr explicit ShaderInfo(util::ByteReader& reader) noexcept { reader.read(m_token); }

    [[nodiscard]] constexpr auto getType() const noexcept -> ShaderType {
      return token::kShaderType.get(m_token) != 0U ? ShaderType::kPixel : ShaderType::kVertex;
    }

    /// @returns Shader model version
    [[nodiscard]] constexpr auto getVersion() const noexcept -> ShaderVersion {
      return {.major = token::kMajorVersion.get(m_token),
              .minor = token::kMinorVersion.get(m_token)};
    }

    /// @returns Whether this is a pixel shader with a version from 1.1 to 1.3
    ///
    /// These have texture registers that take the texture coordinate of the same index, and get
    /// the result of the texture instructions.
    [[nodiscard]] constexpr auto hasWritableTextureRegisters() const noexcept -> bool {
      return getType() == ShaderType::kPixel && getVersion().major == 1U && getVersion().minor < 4U;
    }

    /// @returns Whether the version token and the shader model are valid
    [[nodiscard]] constexpr explicit operator bool() const noexcept {
      const ShaderVersion Version = getVersion();

      if (token::kVersionMarker.get(m_token) != token::kVersionMarkerValue) {
        return false;
      }

      switch (Version.major) {
        case 1U: return Version.minor <= (getType() == ShaderType::kPixel ? 4U : 1U);
        case 2U: return true;
        case 3U: return Version.minor == 0U;
        default: return false;
      }
    }

  private:
    uint32t m_token = 0U;
};

/// Kinds of constants in a constant table. Also the index of the constant type in lookup tables.
enum class ConstantType : uint8t {
  kBool    = 0U,
  kInt4    = 1U,
  kFloat4  = 2U,
  kSampler = 3U,
  /// The constant table has a value that is not known
  kUnknown = 4U,
};

/// @returns Constant type of a register type, or nothing if the registers are not constants
///
/// Texture registers count as samplers, since a texture instruction before pixel shader 1.4 uses
/// the sampler with the index of its texture register.
[[nodiscard]] constexpr auto constantTypeFromRegisterType(RegisterType type) noexcept
  -> dakt::optional<ConstantType> {
  switch (type) {
    case RegisterType::kConst    : return ConstantType::kFloat4;
    case RegisterType::kConstInt : return ConstantType::kInt4;
    case RegisterType::kConstBool: return ConstantType::kBool;
    case RegisterType::kTexture  :
    case RegisterType::kSampler  : return ConstantType::kSampler;
    default                      : return dakt::nullopt;
  }
}

/// @brief Constant registers that belong to one variable of the shader source
struct ConstantInfo {
    dakt::string name;
    ConstantType registerSet = ConstantType::kUnknown;
    uint32t      index       = 0U; ///< First register
    uint32t      count       = 0U; ///< Number of registers
};

/// @brief Names of the constant registers, which the compiler stores in a comment
class ConstantTable {
  public:
    /// @brief Creates an empty table
    ConstantTable() = default;

    /// @brief Reads the table from the data of a comment
    ///
    /// The table is empty if the comment is something else, or was not written by Microsoft's
    /// compiler. It ends at the first entry that is not valid.
    explicit ConstantTable(util::ByteReader reader);

    /// @returns The variable that contains a register, or null if there is none
    [[nodiscard]] auto findConstantInfo(ConstantType type, uint32t index) const
      -> const ConstantInfo*;

    /// @copydoc findConstantInfo
    [[nodiscard]] auto findConstantInfo(RegisterType type, uint32t index) const
      -> const ConstantInfo*;

    /// @returns Whether the table has any entry
    [[nodiscard]] explicit operator bool() const noexcept { return !m_constants.empty(); }

    /// @returns All entries, sorted by register index
    [[nodiscard]] auto entries() const noexcept -> dakt::span<const ConstantInfo> {
      return m_constants;
    }

  private:
    dakt::vector<ConstantInfo> m_constants;
};

/// Operand kinds. Used to describe the layout of an instruction.
enum class OperandKind : uint8t {
  kNone   = 0U,
  kDstReg = 1U,
  kSrcReg = 2U,
  kDcl    = 3U, ///< Semantic or texture type
  kImm32  = 4U, ///< One or four literal values
};

/// How an operand selects components
enum class SelectionMode : uint8t {
  kMask    = 0U,
  kSwizzle = 1U,
  kSelect1 = 2U, ///< The register is a scalar
};

/// Modifiers of source operands, which are applied after loading the register
enum class OperandModifier : uint8t {
  kNone    = 0U,  ///< r
  kNeg     = 1U,  ///< -r
  kBias    = 2U,  ///< r - 0.5
  kBiasNeg = 3U,  ///< -(r - 0.5)
  kSign    = 4U,  ///< fma(r, 2.0, -1.0)
  kSignNeg = 5U,  ///< -fma(r, 2.0, -1.0)
  kComp    = 6U,  ///< 1.0 - r
  kX2      = 7U,  ///< r * 2.0
  kX2Neg   = 8U,  ///< -(r * 2.0)
  kDz      = 9U,  ///< r / r.z
  kDw      = 10U, ///< r / r.w
  kAbs     = 11U, ///< abs(r)
  kAbsNeg  = 12U, ///< -abs(r)
  kNot     = 13U, ///< !r
};

/// @brief Kind and type of an operand
struct OperandInfo {
    OperandKind                  kind = OperandKind::kNone;
    ir::ScalarType               type = ir::ScalarType::kUnknown;

    [[nodiscard]] constexpr auto operator==(const OperandInfo& other) const noexcept
      -> bool = default;
};

/// @returns Whether relative addressing has a token of its own. Otherwise, it always uses the
///          first component of the address register.
[[nodiscard]] constexpr auto hasExtraRelativeAddressingToken(OperandKind       kind,
                                                             const ShaderInfo& info) noexcept
  -> bool {
  constexpr uint32t kMinDstVersion = 3U;
  const uint32t     Major          = info.getVersion().major;

  return (kind == OperandKind::kSrcReg && Major >= 2U)
         || (kind == OperandKind::kDstReg && Major >= kMinDstVersion);
}

class Instruction;

/// @brief Operand of an instruction
///
/// Most functions are only valid for some kinds of operands, see @ref OperandKind.
class Operand {
  public:
    /// @brief Creates an invalid operand
    constexpr Operand() = default;

    /// @brief Reads an operand, including the tokens for relative addressing and predication
    ///
    /// The result is invalid if the tokens are.
    /// @param op Instruction that the operand belongs to. All operands before this one must have
    ///           been read.
    Operand(util::ByteReader&  reader,
            const OperandInfo& info,
            const Instruction& op,
            const ShaderInfo&  shaderInfo);

    /// @returns Kind and type, which come from the layout of the instruction
    [[nodiscard]] constexpr auto getInfo() const noexcept -> OperandInfo { return m_info; }

    /// @returns Whether the register is a scalar
    [[nodiscard]] auto isScalar(const ShaderInfo& shaderInfo) const noexcept -> bool;

    /// @returns Whether the operand has a swizzle, a write mask or neither of them
    [[nodiscard]] auto getSelectionMode(const ShaderInfo& shaderInfo) const noexcept
      -> SelectionMode;

    /// @returns Swizzle of a source operand
    [[nodiscard]] auto getSwizzle(const ShaderInfo& shaderInfo) const noexcept -> util::Swizzle;

    /// @returns Write mask of a destination operand
    [[nodiscard]] auto getWriteMask(const ShaderInfo& shaderInfo) const noexcept -> util::WriteMask;

    /// @returns The same operand with a different write mask
    [[nodiscard]] constexpr auto withWriteMask(util::WriteMask mask) const noexcept -> Operand {
      Operand result = *this;
      result.m_token = token::kWriteMask.set(m_token, mask.raw());
      return result;
    }

    /// @returns Whether the result is clamped to the range from 0 to 1. Only for destination
    ///          operands.
    [[nodiscard]] constexpr auto isSaturated() const noexcept -> bool {
      assert(m_info.kind == OperandKind::kDstReg);
      return token::kSaturate.get(m_token) != 0U;
    }

    /// @returns Signed power of two that the result is multiplied with. Only for destination
    ///          operands.
    [[nodiscard]] constexpr auto getShift() const noexcept -> int32t {
      assert(m_info.kind == OperandKind::kDstReg);
      return util::bextractSigned<int32t>(
        m_token, token::kResultShift.first, token::kResultShift.count);
    }

    /// @returns Whether a pixel shader input is interpolated at the centroid. Only for destination
    ///          operands.
    [[nodiscard]] constexpr auto isCentroid() const noexcept -> bool {
      assert(m_info.kind == OperandKind::kDstReg);
      return token::kCentroid.get(m_token) != 0U;
    }

    /// @returns Whether reduced precision is sufficient. Only for destination operands.
    [[nodiscard]] constexpr auto isPartialPrecision() const noexcept -> bool {
      assert(m_info.kind == OperandKind::kDstReg);
      return token::kPartialPrecision.get(m_token) != 0U;
    }

    /// @returns Register type. All float constant types are returned as @c kConst.
    [[nodiscard]] constexpr auto getRegisterType() const noexcept -> RegisterType {
      const RegisterType Type = token::getRegisterType(m_token);
      return isHighConstant(Type) ? RegisterType::kConst : Type;
    }

    /// @returns Register index. Float constants have a consecutive index over all their types.
    [[nodiscard]] constexpr auto getIndex() const noexcept -> uint32t {
      const RegisterType Type  = token::getRegisterType(m_token);
      const uint32t      Index = token::kRegisterIndex.get(m_token);

      if (!isHighConstant(Type)) {
        return Index;
      }

      const uint32t Bank =
        1U + dakt::to_underlying(Type) - dakt::to_underlying(RegisterType::kConst2);
      return Index + (Bank << token::kRegisterIndex.count);
    }

    /// @returns Register that is added to the register index
    [[nodiscard]] constexpr auto getRelativeAddressingRegisterType() const noexcept
      -> RegisterType {
      assert(hasRelativeAddressing());
      return token::getRegisterType(m_address_token);
    }

    [[nodiscard]] constexpr auto getRelativeAddressingSwizzle() const noexcept -> util::Swizzle {
      assert(hasRelativeAddressing());
      return token::getSwizzle(m_address_token);
    }

    /// @returns Whether another register is added to the register index
    [[nodiscard]] constexpr auto hasRelativeAddressing() const noexcept -> bool {
      assert(m_info.kind == OperandKind::kSrcReg || m_info.kind == OperandKind::kDstReg);
      return token::kRelativeAddressing.get(m_token) != 0U;
    }

    /// @returns Whether this is the destination operand of a predicated instruction
    [[nodiscard]] constexpr auto isPredicated() const noexcept -> bool { return m_predicated; }

    [[nodiscard]] constexpr auto getPredicateSwizzle() const noexcept -> util::Swizzle {
      assert(isPredicated());
      return token::getSwizzle(m_predicate_token);
    }

    [[nodiscard]] constexpr auto getPredicateModifier() const noexcept -> OperandModifier {
      assert(isPredicated());
      return static_cast<OperandModifier>(token::kSrcModifier.get(m_predicate_token));
    }

    /// @returns Modifier of a source operand
    [[nodiscard]] constexpr auto getModifier() const noexcept -> OperandModifier {
      assert(m_info.kind == OperandKind::kSrcReg);
      return static_cast<OperandModifier>(token::kSrcModifier.get(m_token));
    }

    /// @returns Semantic of a shader input or output. Only for declaration operands.
    [[nodiscard]] constexpr auto getSemantic() const noexcept -> Semantic {
      assert(m_info.kind == OperandKind::kDcl);
      return {.usage = static_cast<SemanticUsage>(token::kSemanticUsage.get(m_token)),
              .index = token::kSemanticIndex.get(m_token)};
    }

    /// @returns Texture type of a sampler. Only for declaration operands.
    [[nodiscard]] constexpr auto getTextureType() const noexcept -> TextureType {
      assert(m_info.kind == OperandKind::kDcl);
      return static_cast<TextureType>(token::kTextureType.get(m_token));
    }

    /// @returns A component of an immediate operand
    template <typename T>
      requires(dakt::same_as<T, float> || dakt::same_as<T, int32t> || dakt::same_as<T, uint32t>)
    [[nodiscard]] constexpr auto getImmediate(uint32t index) const noexcept -> T {
      return dakt::bit_cast<T>(m_immediate[index]);
    }

    /// @returns The same operand with a different register index
    [[nodiscard]] constexpr auto withIndex(uint32t index) const noexcept -> Operand {
      Operand result = *this;
      result.m_token = token::kRegisterIndex.set(m_token, index);
      return result;
    }

    /// @returns Whether the operand was read without errors
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return m_valid; }

  private:
    uint32t                                    m_token           = 0U;
    uint32t                                    m_address_token   = 0U;
    uint32t                                    m_predicate_token = 0U;

    dakt::array<uint32t, util::kMaxComponents> m_immediate       = {};

    OperandInfo                                m_info;
    bool                                       m_predicated = false;
    bool                                       m_valid      = false;

    [[nodiscard]] static constexpr auto        isHighConstant(RegisterType type) noexcept -> bool {
      return type >= RegisterType::kConst2 && type <= RegisterType::kConst4;
    }

    // Each function returns whether the tokens it read are valid
    [[nodiscard]] auto readTokens(util::ByteReader&  reader,
                                  const Instruction& op,
                                  const ShaderInfo&  shaderInfo) -> bool;
    [[nodiscard]] auto readImmediate(util::ByteReader& reader, bool scalar) -> bool;
    [[nodiscard]] auto readAddress(util::ByteReader& reader, const ShaderInfo& shaderInfo) -> bool;
    [[nodiscard]] auto readPredicate(util::ByteReader& reader) -> bool;
};

/// @brief Kinds and types of the operands of an instruction, in order
class InstructionLayout {
  public:
    /// Largest number of operands of an instruction
    static constexpr uint32t kMaxOperands = 5U;

    constexpr InstructionLayout()         = default;

    constexpr InstructionLayout(dakt::initializer_list<OperandInfo> operands) noexcept {
      for (const OperandInfo& operand : operands) {
        add(operand);
      }
    }

    constexpr void add(OperandInfo operand) noexcept {
      assert(m_count < kMaxOperands);
      m_operands[m_count++] = operand;
    }

    /// @brief Changes the type of an operand
    constexpr void setType(uint32t index, ir::ScalarType type) noexcept {
      m_operands[index].type = type;
    }

    /// @brief Removes the operands past the first @p count ones
    constexpr void truncate(uint32t count) noexcept {
      assert(count <= m_count);
      m_count = count;
    }

    [[nodiscard]] constexpr auto operands() const noexcept -> dakt::span<const OperandInfo> {
      return dakt::span(m_operands).first(m_count);
    }

  private:
    dakt::array<OperandInfo, kMaxOperands> m_operands = {};
    uint32t                                m_count    = 0U;
};

/// @brief Instruction
class Instruction {
  public:
    /// @brief Creates an invalid instruction
    constexpr Instruction() = default;

    /// @brief Reads an instruction and moves the reader to the next one
    ///
    /// The result is invalid if the operands are, or if there is no instruction. The data that
    /// @p reader refers to must outlive the instruction if it is a comment.
    Instruction(util::ByteReader& reader, const ShaderInfo& info);

    [[nodiscard]] constexpr auto getOpCode() const noexcept -> OpCode {
      return static_cast<OpCode>(token::kOpCode.get(m_token));
    }

    /// @returns Whether the instruction only writes components for which the predicate is true
    [[nodiscard]] constexpr auto isPredicated() const noexcept -> bool {
      return token::kOpPredicated.get(m_token) != 0U;
    }

    /// @returns Whether the instruction runs at the same time as the previous one, and does not
    ///          see its results
    [[nodiscard]] constexpr auto isCoissued() const noexcept -> bool {
      return token::kOpCoissued.get(m_token) != 0U;
    }

    /// @returns Whether there is a destination operand
    [[nodiscard]] constexpr auto hasDst() const noexcept -> bool {
      // It is the first operand, or the second one of a declaration
      return isKind(0U, OperandKind::kDstReg) || isKind(1U, OperandKind::kDstReg);
    }

    /// @returns Whether there is a declaration operand
    [[nodiscard]] constexpr auto hasDcl() const noexcept -> bool {
      return isKind(0U, OperandKind::kDcl);
    }

    /// @returns Whether there is an immediate operand, which is only the case for definitions of
    ///          constants
    [[nodiscard]] constexpr auto hasImm() const noexcept -> bool {
      return isKind(1U, OperandKind::kImm32);
    }

    /// @returns Number of source operands
    [[nodiscard]] constexpr auto getSrcCount() const noexcept -> uint32t {
      if (isKind(0U, OperandKind::kSrcReg)) {
        return m_operand_count;
      }

      return isKind(0U, OperandKind::kDstReg) && !hasImm() ? m_operand_count - 1U : 0U;
    }

    /// @returns The destination operand, which must exist
    [[nodiscard]] constexpr auto getDst() const noexcept -> const Operand& {
      assert(hasDst());
      return m_operands[isKind(1U, OperandKind::kDstReg) ? 1U : 0U];
    }

    /// @returns The declaration operand, which must exist
    [[nodiscard]] constexpr auto getDcl() const noexcept -> const Operand& {
      assert(hasDcl());
      return m_operands[0U];
    }

    /// @returns A source operand
    [[nodiscard]] constexpr auto getSrc(uint32t index) const noexcept -> const Operand& {
      assert(index < getSrcCount());
      return m_operands[isKind(0U, OperandKind::kDstReg) ? index + 1U : index];
    }

    /// @returns The immediate operand, which must exist
    [[nodiscard]] constexpr auto getImm() const noexcept -> const Operand& {
      assert(hasImm());
      return m_operands[1U];
    }

    /// @returns Operands that the instruction has in the given shader model
    [[nodiscard]] auto getLayout(const ShaderInfo& info) const -> InstructionLayout;

    /// @returns Comparison mode of an @c IfC, @c BreakC or @c SetP instruction
    [[nodiscard]] constexpr auto getComparisonMode() const noexcept -> ComparisonMode {
      return static_cast<ComparisonMode>(token::kOpControl.get(m_token));
    }

    /// @returns Mode of a @c TexLd instruction
    [[nodiscard]] constexpr auto getTexLdMode() const noexcept -> TexLdMode {
      assert(getOpCode() == OpCode::kTexLd);
      return static_cast<TexLdMode>(token::kOpControl.get(m_token));
    }

    /// @returns Data of a comment, which is a part of the bytecode
    [[nodiscard]] constexpr auto getCommentData() const noexcept -> dakt::span<const uint8t> {
      return m_comment_data;
    }

    /// @returns Whether the instruction was read without errors
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return m_valid; }

  private:
    uint32t                                               m_token         = 0U;
    uint32t                                               m_operand_count = 0U;
    dakt::array<Operand, InstructionLayout::kMaxOperands> m_operands      = {};
    dakt::span<const uint8t>                              m_comment_data;
    bool                                                  m_valid = false;

    /// @returns Whether an operand exists and is of the given kind
    [[nodiscard]] constexpr auto isKind(uint32t index, OperandKind kind) const noexcept -> bool {
      return index < m_operand_count && m_operands[index].getInfo().kind == kind;
    }

    /// @returns Number of tokens after the instruction token
    [[nodiscard]] auto getTokenCount(const ShaderInfo&        info,
                                     const InstructionLayout& layout) const noexcept -> uint32t;
};

/// @brief Reads the instructions of a shader one by one
class Parser {
  public:
    /// @brief Creates a parser that has nothing to read
    constexpr Parser() = default;

    /// @param reader The bytecode, starting with the version token
    constexpr explicit Parser(util::ByteReader reader) noexcept
        : m_info(reader)
        , m_reader(reader) {}

    [[nodiscard]] constexpr auto getShaderInfo() const noexcept -> ShaderInfo { return m_info; }

    /// @brief Reads the next instruction. If the instruction is not valid, the caller has to stop.
    [[nodiscard]] auto parseInstruction() -> Instruction;

    /// @returns Offset of the next instruction. After the last one, this is the size of the shader.
    [[nodiscard]] constexpr auto getByteOffset() const noexcept -> usize {
      return m_reader.getOffset();
    }

    /// @returns Whether the end of the shader has not been reached
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return !m_past_end; }

  private:
    // Reads from the parameter of the constructor, which is then copied to the reader
    ShaderInfo       m_info;
    util::ByteReader m_reader;
    bool             m_past_end = false;
};

auto operator<<(dakt::ostream& os, const ShaderInfo& info) -> dakt::ostream&;

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_SM3_PARSER_HXX
