/// @file disasm.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Text form of Direct3D 9 shader instructions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cmath>
#include <format>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>

#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/disasm.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

namespace {

/// @brief Text around an operand
struct ModifierText {
    dakt::string_view prefix;
    dakt::string_view suffix;
};

auto getModifierText(OperandModifier modifier) -> ModifierText {
  switch (modifier) {
    case OperandModifier::kNeg    : return {.prefix = "-", .suffix = ""};
    case OperandModifier::kBias   : return {.prefix = "(", .suffix = " - 0.5)"};
    case OperandModifier::kBiasNeg: return {.prefix = "-(", .suffix = " - 0.5)"};
    case OperandModifier::kSign   : return {.prefix = "fma(", .suffix = ", 2.0f, -1.0f)"};
    case OperandModifier::kSignNeg: return {.prefix = "-fma(", .suffix = ", 2.0f, -1.0f)"};
    case OperandModifier::kComp   : return {.prefix = "(1 - ", .suffix = ")"};
    case OperandModifier::kX2     : return {.prefix = "(", .suffix = " * 2)"};
    case OperandModifier::kX2Neg  : return {.prefix = "-(", .suffix = " * 2)"};
    case OperandModifier::kDz     : return {.prefix = "(", .suffix = ".z)"};
    case OperandModifier::kDw     : return {.prefix = "(", .suffix = ".w)"};
    case OperandModifier::kAbs    : return {.prefix = "abs(", .suffix = ")"};
    case OperandModifier::kAbsNeg : return {.prefix = "-abs(", .suffix = ")"};
    case OperandModifier::kNot    : return {.prefix = "!", .suffix = ""};
    default                       : return {};
  }
}

auto getComparisonSuffix(ComparisonMode mode) -> dakt::string_view {
  switch (mode) {
    case ComparisonMode::kNever       : return "_false";
    case ComparisonMode::kGreaterThan : return "_gt";
    case ComparisonMode::kEqual       : return "_eq";
    case ComparisonMode::kGreaterEqual: return "_ge";
    case ComparisonMode::kLessThan    : return "_lt";
    case ComparisonMode::kNotEqual    : return "_ne";
    case ComparisonMode::kLessEqual   : return "_le";
    case ComparisonMode::kAlways      : return "_true";
  }

  return "_unknown";
}

/// @returns Whether there can be registers with the usage but a different semantic index
auto hasSemanticIndex(SemanticUsage usage) -> bool {
  switch (usage) {
    case SemanticUsage::kBlendWeight:
    case SemanticUsage::kBlendIndices:
    case SemanticUsage::kPointSize:
    case SemanticUsage::kTangent:
    case SemanticUsage::kBinormal:
    case SemanticUsage::kPositionT:
    case SemanticUsage::kFog:
    case SemanticUsage::kDepth       : return false;
    default                          : return true;
  }
}

auto formatImmediate(const Operand& arg, uint32t index) -> dakt::string {
  // Integers with a larger magnitude are likely to be a bit pattern
  constexpr uint32t kMaxDecimal = 0xFFFFFU;

  const auto        Bits        = arg.getImmediate<uint32t>(index);

  if (arg.getInfo().type == ir::ScalarType::kF32) {
    const auto Value = arg.getImmediate<float>(index);
    return dakt::isnan(Value) ? dakt::format("0x{:x}", Bits) : dakt::format("{:8.6f}f", Value);
  }

  const auto    Value     = arg.getImmediate<int32t>(index);
  const uint32t Magnitude = Value < 0 ? 0U - Bits : Bits;
  return Magnitude > kMaxDecimal ? dakt::format("0x{:08x}", Bits) : dakt::format("{}", Value);
}

/// @brief Prints the parts of one instruction
class Printer {
  public:
    Printer(const Instruction& op, const ShaderInfo& info, const ConstantTable& constants)
        : m_op(&op)
        , m_info(info)
        , m_constants(&constants) {}

    [[nodiscard]] auto print() -> dakt::string {
      printOpCode();

      if (m_op->hasDcl()) {
        printDeclaration();
        m_stream << ' ';
        printRegister(m_op->getDst());
        return m_stream.str();
      }

      dakt::string_view separator = " ";

      if (m_op->hasDst()) {
        m_stream << separator;
        printOperand(m_op->getDst());
        separator = ", ";
      }

      if (m_op->hasImm()) {
        m_stream << separator;
        printImmediate();
      }

      for (uint32t i = 0U; i < m_op->getSrcCount(); i++) {
        m_stream << separator;
        printOperand(m_op->getSrc(i));
        separator = ", ";
      }

      return m_stream.str();
    }

  private:
    const Instruction*   m_op;
    ShaderInfo           m_info;
    const ConstantTable* m_constants;
    dakt::ostringstream  m_stream;

    void                 printOpCode() {
      m_stream << (m_op->isCoissued() ? "+ " : "  ");

      if (m_op->isPredicated() && m_op->hasDst()) {
        printPredicate();
      }

      m_stream << m_op->getOpCode();

      if (m_op->hasDst()) {
        printDstFlags();
      }

      switch (m_op->getOpCode()) {
        case OpCode::kIfC:
        case OpCode::kBreakC:
        case OpCode::kSetP  : m_stream << getComparisonSuffix(m_op->getComparisonMode()); break;
        default             : break;
      }
    }

    void printPredicate() {
      const Operand&      dst       = m_op->getDst();
      const util::Swizzle Predicate = dst.getPredicateSwizzle();

      m_stream << (dst.getPredicateModifier() == OperandModifier::kNot ? "(!p0" : "(p0");

      if (Predicate != util::Swizzle::identity()) {
        m_stream << '.' << Predicate;
      }

      m_stream << ") ";
    }

    void printDstFlags() {
      const Operand& dst   = m_op->getDst();
      const int32t   Shift = dst.getShift();

      if (Shift > 0) {
        m_stream << "_x" << (1U << static_cast<uint32t>(Shift));
      } else if (Shift < 0) {
        m_stream << "_d" << (1U << static_cast<uint32t>(-Shift));
      }

      m_stream
        << (dst.isPartialPrecision() ? "_pp" : "")
        << (dst.isCentroid() ? "_centroid" : "")
        << (dst.isSaturated() ? "_sat" : "");
    }

    /// @brief Prints what a declaration assigns to its register, as part of the opcode
    void printDeclaration() {
      const Operand&     dcl  = m_op->getDcl();
      const RegisterType Type = m_op->getDst().getRegisterType();

      if (Type == RegisterType::kSampler) {
        m_stream << '_' << dcl.getTextureType();
        return;
      }

      if (Type != RegisterType::kOutput && Type != RegisterType::kInput) {
        return;
      }

      const Semantic Usage = dcl.getSemantic();
      m_stream << '_';

      if (Usage.usage == SemanticUsage::kColor) {
        if (Usage.index == 0U) {
          m_stream << "color";
        } else {
          m_stream << "specular" << Usage.index - 1U;
        }
        return;
      }

      m_stream << Usage.usage;

      if (hasSemanticIndex(Usage.usage)) {
        m_stream << Usage.index;
      }
    }

    void printOperand(const Operand& arg) {
      const OperandModifier Modifier =
        arg.getInfo().kind == OperandKind::kSrcReg ? arg.getModifier() : OperandModifier::kNone;
      const ModifierText Text = getModifierText(Modifier);

      m_stream << Text.prefix;
      printRegister(arg);
      printComponents(arg);

      if (Modifier == OperandModifier::kDz || Modifier == OperandModifier::kDw) {
        m_stream << " / ";
        printRegister(arg);
        printComponents(arg);
      }

      m_stream << Text.suffix;
    }

    /// @brief Prints the write mask or swizzle, unless it selects all components in order
    void printComponents(const Operand& arg) {
      switch (arg.getSelectionMode(m_info)) {
        case SelectionMode::kMask:
          if (arg.getWriteMask(m_info) != util::WriteMask(util::ComponentBit::kAll)) {
            m_stream << '.' << arg.getWriteMask(m_info);
          }
          break;

        case SelectionMode::kSwizzle: printSwizzle(arg.getSwizzle(m_info)); break;
        case SelectionMode::kSelect1: break;
      }
    }

    void printSwizzle(util::Swizzle swizzle) {
      if (swizzle == util::Swizzle::identity()) {
        return;
      }

      m_stream << '.' << swizzle.x();

      // A component that is replicated is only printed once
      if (swizzle != util::Swizzle(swizzle.x())) {
        m_stream << swizzle.y() << swizzle.z() << swizzle.w();
      }
    }

    void printRegisterType(RegisterType type) {
      m_stream << UnambiguousRegisterType{.registerType       = type,
                                          .shaderType         = m_info.getType(),
                                          .shaderVersionMajor = m_info.getVersion().major};
    }

    [[nodiscard]] auto findConstantInfo(RegisterType type, uint32t index) const
      -> const ConstantInfo* {
      // In other shaders, this is an address or texture coordinate register
      if (type == RegisterType::kTexture && !m_info.hasWritableTextureRegisters()) {
        return nullptr;
      }

      return m_constants->findConstantInfo(type, index);
    }

    /// @brief Prints the type and index of a register, and its name in the source if it has one
    void printRegister(const Operand& arg) {
      const RegisterType Type  = arg.getRegisterType();
      const uint32t      Index = arg.getIndex();

      printRegisterType(Type);

      if (Type == RegisterType::kLoop) {
        return;
      }

      const ConstantInfo* pInfo = findConstantInfo(Type, Index);

      if (arg.hasRelativeAddressing()) {
        printRelativeAddress(arg, pInfo);
        return;
      }

      printRegisterIndex(m_stream, Type, Index);

      if (pInfo != nullptr) {
        m_stream << '_' << pInfo->name;

        if (pInfo->count > 1U) {
          m_stream << '[' << Index - pInfo->index << ']';
        }
      }
    }

    void printRelativeAddress(const Operand& arg, const ConstantInfo* info) {
      const uint32t      Index       = arg.getIndex();
      const RegisterType AddressType = arg.getRelativeAddressingRegisterType();

      if (info != nullptr) {
        m_stream << Index << '_' << info->name;
      }

      m_stream << '[';

      if (Index != 0U) {
        m_stream << (info != nullptr ? Index - info->index : Index) << " + ";
      }

      printRegisterType(AddressType);
      m_stream << (AddressType == RegisterType::kAddr ? "0." : ".");
      m_stream << arg.getRelativeAddressingSwizzle().x() << ']';
    }

    void printImmediate() {
      const Operand& arg = m_op->getImm();

      if (m_op->getDst().isScalar(m_info)) {
        m_stream << formatImmediate(arg, 0U);
        return;
      }

      m_stream << '(';

      for (uint32t i = 0U; i < util::kMaxComponents; i++) {
        m_stream << (i != 0U ? ", " : "") << formatImmediate(arg, i);
      }

      m_stream << ')';
    }
};

} // namespace

auto disassembleOp(const Instruction& op, const ShaderInfo& info, const ConstantTable& constants)
  -> dakt::string {
  return op.getOpCode() == OpCode::kComment ? dakt::string() : Printer(op, info, constants).print();
}

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK
