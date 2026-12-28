/// @file disasm.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Text form of a shader
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <compare>
#include <concepts>
#include <ios>
#include <ostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/disasm.hxx>
#include <dxbc-spirv/ir/divergence.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

// Widths of the columns in front of the opcode
constexpr usize kFlagsWidth = 12U;
constexpr usize kDefWidth   = 5U;
constexpr usize kLeadWidth  = 32U;

/// @returns Spaces that extend a string of the given size to the given width
auto padding(usize size, usize width) -> dakt::string {
  dakt::string spaces;
  spaces.resize(size < width ? width - size : 0U, ' ');
  return spaces;
}

/// @returns Number to sort declarative instructions by. Names go last.
auto getSortOrder(OpCode opCode) -> uint32t {
  const uint32t Order = dakt::to_underlying(opCode);

  switch (opCode) {
    case OpCode::kSemantic:
    case OpCode::kDebugName:
    case OpCode::kDebugMemberName: return Order + (1U << kOpCodeBits);
    default                      : return Order;
  }
}

/// @returns Order of two declarative instructions: by opcode, then by operands
auto compareDeclarations(const Op& a, const Op& b) -> dakt::strong_ordering {
  if (const auto Order = getSortOrder(a.getOpCode()) <=> getSortOrder(b.getOpCode()); Order != 0) {
    return Order;
  }

  const uint32t RefCount = a.getFirstLiteralOperandIndex();

  for (uint32t i = 0U; i < dakt::max(RefCount, a.getOperandCount()); i++) {
    const Operand ArgA  = a.getOperand(i);
    const Operand ArgB  = b.getOperand(i);
    const auto    Order = i < RefCount ? ArgA.as<SsaDef>() <=> ArgB.as<SsaDef>()
                                       : ArgA.as<int64t>() <=> ArgB.as<int64t>();

    if (Order != 0) {
      return Order;
    }
  }

  return a.getOperandCount() <=> b.getOperandCount();
}

/// @returns Whether the constant is shown as a value and not as a declaration
auto isInlineConstant(const Op& op) -> bool {
  return op.isUndef() || (op.isConstant() && !op.getType().isArrayType());
}

/// @returns Whether the scope of an instruction's result is of interest
auto hasValueScope(const Op& op) -> bool {
  switch (op.getOpCode()) {
    case OpCode::kSetFpMode:
    case OpCode::kDclParam:
    case OpCode::kDclSampler:
    case OpCode::kDclSrv:
    case OpCode::kDclCbv:
    case OpCode::kDclUav:
    case OpCode::kDclUavCounter: return false;

    case OpCode::kOutputStore  :
    case OpCode::kScratchStore :
    case OpCode::kLdsStore     :
    case OpCode::kBufferStore  :
    case OpCode::kImageStore   :
    case OpCode::kMemoryStore  : return true;

    default                    : return !op.getType().isVoidType() || isBranchInstruction(op.getOpCode());
  }
}

/// @returns Whether the scope of the block that an instruction belongs to is of interest
auto hasBlockScope(const Op& op) -> bool {
  return !op.isDeclarative()
         && op.getOpCode()
         != OpCode::kFunction
         && op.getOpCode()
         != OpCode::kFunctionEnd;
}

auto getScopeChar(Scope scope) -> char {
  switch (scope) {
    case Scope::kThread   : return 'd';
    case Scope::kQuad     : return 'q';
    case Scope::kSubgroup : return 's';
    case Scope::kWorkgroup: return 'w';
    case Scope::kGlobal   : return 'u';
  }

  return '?';
}

/// @returns One character for the scope of an instruction's value and one for the scope of its
///          block, and a space
auto getDivergenceString(const Op&                 op,
                         const DominanceGraph&     dominance,
                         const DivergenceAnalysis& divergence) -> dakt::string {
  dakt::string result = "   ";

  if (hasValueScope(op)) {
    result[0U] = getScopeChar(divergence.getUniformScopeForDef(op.getDef()));
  }

  if (hasBlockScope(op)) {
    result[1U] =
      getScopeChar(divergence.getUniformScopeForDef(dominance.getBlockForDef(op.getDef())));
  }

  return result;
}

/// @returns Index of the literal string in the operands of an instruction, or the number of
///          operands if there is none
auto getStringIndex(const Op& op) -> uint32t {
  switch (op.getOpCode()) {
    case OpCode::kDebugName      : return op.getFirstLiteralOperandIndex();
    case OpCode::kSemantic       :
    case OpCode::kDebugMemberName: return op.getFirstLiteralOperandIndex() + 1U;
    default                      : return op.getOperandCount();
  }
}

/// @brief Prints a scalar of a constant
/// @returns Whether the type is one that has a text form
auto printScalar(dakt::ostream& stream, ScalarType type, Operand operand) -> bool {
  switch (type) {
    case ScalarType::kBool  : stream << (operand.as<bool>() ? "True" : "False"); return true;

    case ScalarType::kI8    : stream << int32t{operand.as<int8t>()}; return true;
    case ScalarType::kI16   : stream << operand.as<int16t>(); return true;
    case ScalarType::kMinI16:
    case ScalarType::kI32   : stream << operand.as<int32t>(); return true;
    case ScalarType::kI64   : stream << operand.as<int64t>(); return true;

    case ScalarType::kU8    : stream << uint32t{operand.as<uint8t>()}; return true;
    case ScalarType::kU16   : stream << operand.as<uint16t>(); return true;
    case ScalarType::kMinU16:
    case ScalarType::kU32   : stream << operand.as<uint32t>(); return true;
    case ScalarType::kU64   : stream << operand.as<uint64t>(); return true;

    case ScalarType::kF16   : stream << static_cast<float>(operand.as<Float16>()); return true;
    case ScalarType::kMinF16:
    case ScalarType::kF32   : stream << operand.as<float>(); return true;
    case ScalarType::kF64   : stream << operand.as<double>(); return true;

    default                 : return false;
  }
}

/// @brief Prints an operand as the enumerator it is, if it has one of the given types
/// @tparam Enums Types of the literal operands, in order. @c uint32t for a plain number.
/// @param literal Index of the operand among the literal ones
/// @returns Whether the operand was printed
template <typename... Enums>
auto printEnums(dakt::ostream& stream, Operand operand, uint32t literal) -> bool {
  uint32t    index = 0U;
  bool       done  = false;

  const auto Print = [&stream, &index, &done, operand, literal]<typename Enum>() -> void {
    if constexpr (!dakt::same_as<Enum, uint32t>) {
      if (index == literal) {
        stream << operand.as<Enum>();
        done = true;
      }
    }

    index++;
  };

  (Print.template operator()<Enums>(), ...);
  return done;
}

/// @brief Prints a literal operand as an enumerator
/// @param literal Index of the operand among the literal ones
/// @returns Whether the operand was printed. It is not if it is a plain number.
auto printEnumOperand(dakt::ostream& stream, OpCode opCode, Operand operand, uint32t literal)
  -> bool {
  switch (opCode) {
    case OpCode::kEntryPoint          : return printEnums<ShaderStage>(stream, operand, literal);

    case OpCode::kSetGsInputPrimitive :
    case OpCode::kSetGsOutputPrimitive:
    case OpCode::kSetTessDomain       : return printEnums<PrimitiveType>(stream, operand, literal);

    case OpCode::kSetTessPrimitive:
      return printEnums<PrimitiveType, TessWindingOrder, TessPartitioning>(
        stream, operand, literal);

    case OpCode::kSetFpMode: return printEnums<RoundMode, DenormMode>(stream, operand, literal);

    case OpCode::kDclInput:
      return printEnums<uint32t, uint32t, InterpolationModes>(stream, operand, literal);

    case OpCode::kDclInputBuiltIn:
      return printEnums<BuiltIn, InterpolationModes>(stream, operand, literal);

    case OpCode::kDclOutputBuiltIn: return printEnums<BuiltIn>(stream, operand, literal);

    case OpCode::kDclPushData:
      return printEnums<uint32t, ShaderStageMask>(stream, operand, literal);

    case OpCode::kDclSrv:
    case OpCode::kDclUav:
      return printEnums<uint32t, uint32t, uint32t, ResourceKind, UavFlags>(
        stream, operand, literal);

    case OpCode::kLabel: return printEnums<Construct>(stream, operand, literal);

    case OpCode::kBarrier:
      return printEnums<Scope, Scope, MemoryTypeFlags>(stream, operand, literal);

    case OpCode::kLdsAtomic:
    case OpCode::kBufferAtomic:
    case OpCode::kImageAtomic:
    case OpCode::kCounterAtomic:
    case OpCode::kMemoryAtomic : return printEnums<AtomicOp>(stream, operand, literal);

    case OpCode::kDerivX       :
    case OpCode::kDerivY       : return printEnums<DerivativeMode>(stream, operand, literal);

    case OpCode::kFRound       : return printEnums<RoundMode>(stream, operand, literal);

    case OpCode::kPointer      : return printEnums<UavFlags>(stream, operand, literal);

    case OpCode::kRovScopedLockBegin:
    case OpCode::kRovScopedLockEnd:
      return printEnums<MemoryTypeFlags, RovScope>(stream, operand, literal);

    default: return false;
  }
}

} // namespace

Disassembler::Disassembler(const Builder& builder, const Options& options)
    : m_builder(&builder)
    , m_options(options) {
  if (m_options.useDebugNames) {
    for (const Op& op : builder.getDeclarations()) {
      if (op.getOpCode() == OpCode::kDebugName) {
        m_debug_names.emplace(op.getOperand(0U).as<SsaDef>(), op.getLiteralString(1U));
      }
    }
  }

  if (m_options.showDivergence) {
    m_divergence.emplace(builder, m_dominance.emplace(builder));
  }
}

void Disassembler::disassemble(dakt::ostream& stream) const {
  dakt::vector<const Op*> declarations;

  for (const Op& op : m_builder->getDeclarations()) {
    declarations.push_back(&op);
  }

  if (m_options.sortDeclarative) {
    dakt::ranges::sort(declarations, [](const Op* a, const Op* b) -> bool {
      return compareDeclarations(*a, *b) < 0;
    });
  }

  for (const Op* pOp : declarations) {
    disassembleOp(stream, *pOp);
  }

  for (const Op& op : m_builder->getCode()) {
    disassembleOp(stream, op);
  }
}

void Disassembler::disassembleOp(dakt::ostream& stream, const Op& op) const {
  if (isHidden(op)) {
    return;
  }

  dakt::ostringstream prefix;

  if (op.getFlags()) {
    prefix << " [" << op.getFlags() << "] ";
  }

  if (m_dominance && m_divergence) {
    prefix
      << padding(prefix.view().size(), kFlagsWidth)
      << getDivergenceString(op, *m_dominance, *m_divergence);
  }

  dakt::ostringstream def;
  disassembleDef(def, op.getDef());

  dakt::ostringstream lead;

  if (!op.getType().isVoidType()) {
    lead << op.getType();
  }

  lead << ' ' << padding(def.view().size(), kDefWidth) << def.view();

  stream
    << prefix.view()
    << padding(prefix.view().size() + lead.view().size(), kLeadWidth)
    << lead.view()
    << " = "
    << op.getOpCode();

  const uint32t RefCount = op.getFirstLiteralOperandIndex();

  for (uint32t i = 0U; i < RefCount; i++) {
    stream << ' ';
    disassembleOperandDef(stream, op, i);
  }

  for (uint32t i = RefCount; i < op.getOperandCount(); i++) {
    stream << ' ';
    disassembleOperandLiteral(stream, op, i);
  }

  stream << '\n';
}

auto Disassembler::disassemble() const -> dakt::string {
  dakt::ostringstream stream;
  disassemble(stream);
  return stream.str();
}

auto Disassembler::disassembleOp(const Op& op) const -> dakt::string {
  dakt::ostringstream stream;
  disassembleOp(stream, op);
  return stream.str();
}

auto Disassembler::isHidden(const Op& op) const -> bool {
  return (!m_options.showConstants && isInlineConstant(op))
         || (!m_options.showDebugNames && op.getOpCode() == OpCode::kDebugName)
         || (m_options.resolveDescriptorLoads && op.getOpCode() == OpCode::kDescriptorLoad);
}

void Disassembler::disassembleDef(dakt::ostream& stream, SsaDef def) const {
  const auto Entry = m_debug_names.find(def);

  if (Entry != m_debug_names.end()) {
    stream << '%' << Entry->second;
  } else {
    stream << def;
  }
}

void Disassembler::disassembleOperandDef(dakt::ostream& stream, const Op& op, uint32t index) const {
  const auto Def = op.getOperand(index).as<SsaDef>();

  if (op.getOpCode() == OpCode::kDebugName) {
    // Do not show the debug name twice
    stream << Def;
    return;
  }

  const Op& target = m_builder->getOp(Def);

  if (m_options.resolveConstants && isInlineConstant(target)) {
    disassembleConstant(stream, target);
  } else if (m_options.resolveDescriptorLoads && target.getOpCode() == OpCode::kDescriptorLoad) {
    disassembleDescriptor(stream, target);
  } else {
    disassembleDef(stream, Def);
  }
}

void Disassembler::disassembleConstant(dakt::ostream& stream, const Op& constant) const {
  stream << "%[" << constant.getType() << '(';

  if (constant.isUndef()) {
    stream << '?';
  }

  for (uint32t i = 0U; i < constant.getOperandCount(); i++) {
    if (i != 0U) {
      stream << ',';
    }

    disassembleOperandLiteral(stream, constant, i);
  }

  stream << ")]";
}

void Disassembler::disassembleDescriptor(dakt::ostream& stream, const Op& load) const {
  constexpr uint32t kDescriptorCount = 3U;

  stream << "%[";
  disassembleOperandDef(stream, load, 0U);

  // Only show the index for descriptor arrays
  if (m_builder->getOpForOperand(load, 0U).getOperand(kDescriptorCount).as<uint32t>() != 1U) {
    stream << '[';
    disassembleOperandDef(stream, load, 1U);
    stream << ']';
  }

  stream << ']';
}

void Disassembler::disassembleOperandLiteral(dakt::ostream& stream,
                                             const Op&      op,
                                             uint32t        index) const {
  constexpr uint64t kMaxDecimal = 0xFFFFU;

  const Operand     Arg         = op.getOperand(index);
  const uint32t     StringIndex = getStringIndex(op);

  if (index >= StringIndex) {
    // The string takes all remaining operands
    if (index == StringIndex) {
      stream << '"' << op.getLiteralString(index) << '"';
    }

    return;
  }

  if (op.isConstant()
      && (op.getType().isVoidType()
          || printScalar(stream, op.getType().resolveFlattenedType(index), Arg))) {
    return;
  }

  if (m_options.useEnumNames
      && printEnumOperand(stream, op.getOpCode(), Arg, index - op.getFirstLiteralOperandIndex())) {
    return;
  }

  const auto Literal = Arg.as<uint64t>();

  if (Literal <= kMaxDecimal) {
    stream << Literal;
  } else {
    stream << "0x" << dakt::hex << Literal << dakt::dec;
  }
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
