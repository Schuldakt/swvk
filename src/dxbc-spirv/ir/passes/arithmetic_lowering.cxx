/// @file arithmetic_lowering.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Lowers arithmetic instructions that the target does not support as they are
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cassert>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_context.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_lowering.hxx>
#include <dxbc-spirv/ir/utils.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// @brief Opcodes that a clamp consists of, and the clamp itself
struct ClampOps {
    OpCode minOp   = OpCode::kUnknown;
    OpCode maxOp   = OpCode::kUnknown;
    OpCode clampOp = OpCode::kUnknown;
};

/// @param opCode Any of the three opcodes, except max
auto getClampOps(OpCode opCode) -> ClampOps {
  switch (opCode) {
    case OpCode::kFMin:
    case OpCode::kFClamp:
      return {.minOp = OpCode::kFMin, .maxOp = OpCode::kFMax, .clampOp = OpCode::kFClamp};

    case OpCode::kSMin:
    case OpCode::kSClamp:
      return {.minOp = OpCode::kSMin, .maxOp = OpCode::kSMax, .clampOp = OpCode::kSClamp};

    case OpCode::kUMin:
    case OpCode::kUClamp:
      return {.minOp = OpCode::kUMin, .maxOp = OpCode::kUMax, .clampOp = OpCode::kUClamp};

    default: break;
  }

  assert(false);
  return {};
}

/// @returns Whether every component of a constant is less than the one of another constant
/// @param clampOp Opcode that decides how to compare
auto isConstantLess(const Op& a, const Op& b, OpCode clampOp) -> bool {
  for (uint32t i = 0U; i < a.getOperandCount(); i++) {
    bool less = false;

    switch (clampOp) {
      case OpCode::kFClamp: less = getConstantAsFloat(a, i) < getConstantAsFloat(b, i); break;
      case OpCode::kSClamp: less = getConstantAsSint(a, i) < getConstantAsSint(b, i); break;
      default             : less = getConstantAsUint(a, i) < getConstantAsUint(b, i); break;
    }

    if (!less) {
      return false;
    }
  }

  return true;
}

} // namespace

void ArithmeticLowering::runEarly() {
  SsaDef def = m_builder->begin()->getDef();

  while (def) {
    def = lowerEarly(m_builder->getOp(def));
  }
}

void ArithmeticLowering::runLate() {
  SsaDef def = m_builder->getCode().first->getDef();

  while (def) {
    def = lowerLate(m_builder->getOp(def));
  }
}

auto ArithmeticLowering::lowerEarly(const Op& op) -> SsaDef {
  switch (op.getOpCode()) {
    case OpCode::kSetGsInputPrimitive:
      m_gs_input_vertex_count =
        primitiveVertexCount(op.getOperand(op.getFirstLiteralOperandIndex()).as<PrimitiveType>());
      break;

    case OpCode::kUDiv:
    case OpCode::kUMod     : return lowerUDiv(op);

    case OpCode::kFClamp   :
    case OpCode::kSClamp   :
    case OpCode::kUClamp   : return lowerClamp(op);

    case OpCode::kFSin     :
    case OpCode::kFCos     : return lowerSinCos(op);

    case OpCode::kInputLoad: return lowerInputBuiltIn(op);

    default                : break;
  }

  return m_builder->getNext(op.getDef());
}

auto ArithmeticLowering::lowerLate(const Op& op) -> SsaDef {
  switch (op.getOpCode()) {
    case OpCode::kFMin:
    case OpCode::kSMin:
    case OpCode::kUMin                 : return fuseClamp(op);

    case OpCode::kFDot                 :
    case OpCode::kFDotLegacy           :
    case OpCode::kFDotAdd              :
    case OpCode::kFDotAddLegacy        : return lowerDot(op);

    case OpCode::kFMulLegacy           :
    case OpCode::kFMadLegacy           :
    case OpCode::kFPowLegacy           :
    case OpCode::kFLog2Legacy          : return lowerLegacyOp(op);

    case OpCode::kConvertFtoI          :
    case OpCode::kConvertItoF          : return lowerConvert(op);

    case OpCode::kConvertF32toPackedF16: return lowerF32ToF16(op);
    case OpCode::kConvertPackedF16toF32: return lowerF16ToF32(op);
    case OpCode::kUMSad                : return lowerMsad(op);

    default                            : return m_builder->getNext(op.getDef());
  }
}

auto ArithmeticLowering::lowerUDiv(const Op& op) -> SsaDef {
  const Op&       divisor    = m_context->operand(op, 1U);
  const BasicType ResultType = op.getType().getBaseType(0U);

  if (divisor.isConstant()) {
    // Forward as-is if the divisor is not zero, otherwise return -1
    return divisor.getOperand(0U).as<bool>()
             ? m_builder->getNext(op.getDef())
             : m_builder->rewriteDef(op.getDef(), makeTypedConstant(*m_builder, ResultType, -1));
  }

  // Call helper function to compute div or mod. CSE can deduplicate calls as necessary.
  const SsaDef Function =
    getFunction(FunctionKey(OpCode::kUDiv, BasicType(ResultType.getBaseType())),
                &ArithmeticLowering::buildUDiv);

  Op callOp = Op::makeFunctionCall(m_builder->getOp(Function).getType(), Function);
  callOp.addOperands(op.getOperand(0U), op.getOperand(1U));

  const SsaDef Call  = m_context->insert(op, dakt::move(callOp));
  const SsaDef Index = m_builder->makeConstant(op.getOpCode() == OpCode::kUDiv ? 0U : 1U);

  return rewrite(op, Op::makeCompositeExtract(op.getType(), Call, Index));
}

auto ArithmeticLowering::lowerClamp(const Op& op) -> SsaDef {
  // Lower clamp to min(max(v, lo), hi) so that transforms can ensure consistent behavior.
  const ClampOps Ops = getClampOps(op.getOpCode());

  const SsaDef   Max = m_context->insert(op,
                                         makeOp(Ops.maxOp,
                                                op.getType(),
                                                op.getFlags(),
                                                op.getOperand(0U).as<SsaDef>(),
                                                op.getOperand(1U).as<SsaDef>()));

  return rewrite(
    op, makeOp(Ops.minOp, op.getType(), op.getFlags(), Max, op.getOperand(2U).as<SsaDef>()));
}

auto ArithmeticLowering::lowerSinCos(const Op& op) -> SsaDef {
  if (!m_options.lowerSinCos) {
    return m_builder->getNext(op.getDef());
  }

  const SsaDef Function = getFunction(FunctionKey(OpCode::kFSin), &ArithmeticLowering::buildSinCos);

  Op           callOp   = Op::makeFunctionCall(Type(ScalarType::kF32, 2U), Function);
  callOp.setFlags(op.getFlags() | OpFlag::kNoInf).addOperand(op.getOperand(0U));

  // The result vector is vec2(sin, cos)
  const SsaDef Call  = m_context->insert(op, dakt::move(callOp));
  const SsaDef Index = m_builder->makeConstant(op.getOpCode() == OpCode::kFCos ? 1U : 0U);

  return rewrite(op, Op::makeCompositeExtract(op.getType(), Call, Index));
}

auto ArithmeticLowering::lowerInputBuiltIn(const Op& op) -> SsaDef {
  if (!m_options.lowerGsVertexCountIn
      || m_context->getBuiltInInput(op)
      != BuiltIn::kGsVertexCountIn) {
    return m_builder->getNext(op.getDef());
  }

  assert(m_gs_input_vertex_count != 0U);
  return m_builder->rewriteDef(op.getDef(), m_builder->makeConstant(m_gs_input_vertex_count));
}

auto ArithmeticLowering::lowerDot(const Op& op) -> SsaDef {
  if (!m_options.lowerDot) {
    return m_builder->getNext(op.getDef());
  }

  const Type& argType = m_context->operand(op, 0U).getType();
  assert(argType == m_context->operand(op, 1U).getType());

  return rewriteAsCall(
    op,
    getFunction(FunctionKey(op.getOpCode(), argType.getBaseType(0U), scalarTypeOf(op)),
                &ArithmeticLowering::buildDot));
}

auto ArithmeticLowering::lowerLegacyOp(const Op& op) -> SsaDef {
  if (!m_options.lowerMulLegacy) {
    return m_builder->getNext(op.getDef());
  }

  BuildFunction build = &ArithmeticLowering::buildMulLegacy;

  if (op.getOpCode() == OpCode::kFPowLegacy) {
    build = &ArithmeticLowering::buildPowLegacy;
  } else if (op.getOpCode() == OpCode::kFLog2Legacy) {
    build = &ArithmeticLowering::buildLog2Legacy;
  }

  return rewriteAsCall(
    op, getFunction(FunctionKey(op.getOpCode(), op.getType().getBaseType(0U)), build));
}

auto ArithmeticLowering::lowerConvert(const Op& op) -> SsaDef {
  const bool bFtoI = op.getOpCode() == OpCode::kConvertFtoI;

  if (bFtoI ? !m_options.lowerConvertFtoI : !m_options.hasNvUnsignedItoFBug) {
    return m_builder->getNext(op.getDef());
  }

  const ScalarType SrcType  = scalarTypeOf(m_context->operand(op, 0U));
  const ScalarType DstType  = scalarTypeOf(op);

  const SsaDef     Function = getFunction(FunctionKey(op.getOpCode(), BasicType(SrcType), DstType),
                                          bFtoI ? &ArithmeticLowering::buildConvertFtoI
                                                : &ArithmeticLowering::buildConvertItoF);

  return rewrite(op,
                 makeOp(OpCode::kFunctionCall,
                        Type(DstType),
                        op.getFlags(),
                        Function,
                        op.getOperand(0U).as<SsaDef>()));
}

auto ArithmeticLowering::lowerF32ToF16(const Op& op) -> SsaDef {
  // There are a number of different patterns here since we allow min precision. In particular, we
  // have to deal with f16 inputs here regardless of the lowering option.
  const Type       Uint(ScalarType::kU32);
  const auto       Arg     = op.getOperand(0U).as<SsaDef>();
  const ScalarType SrcType = scalarTypeOf(m_builder->getOp(Arg));
  const bool       bWide   = op.getType() == ScalarType::kU32;

  assert(m_builder->getOp(Arg).getType() == BasicType(SrcType, 2U));
  assert(bWide || op.getType() == ScalarType::kU16);

  if (SrcType == ScalarType::kF16) {
    if (bWide) {
      // Input is already f16, bitcast input vector to u32.
      return rewrite(op, Op::makeCast(op.getType(), Arg));
    }

    // Extract first component and cast to u16.
    const SsaDef Index = m_builder->makeConstant(0U);
    const SsaDef Component =
      m_context->insert(op, Op::makeCompositeExtract(Type(SrcType), Arg, Index));
    return rewrite(op, Op::makeCast(op.getType(), Component));
  }

  assert(SrcType == ScalarType::kF32);

  Op newOp = op;

  if (m_options.lowerF32toF16) {
    const SsaDef Function =
      getFunction(FunctionKey(op.getOpCode()), &ArithmeticLowering::buildF32ToF16);
    newOp = makeOp(OpCode::kFunctionCall, Uint, op.getFlags(), Function, Arg);
  }

  // If necessary, insert an integer conversion
  if (!bWide) {
    newOp.setType(Uint);
    const SsaDef Result = m_context->insert(op, dakt::move(newOp));
    newOp               = Op::makeConvertItoI(op.getType(), Result);
  }

  return rewrite(op, dakt::move(newOp));
}

auto ArithmeticLowering::lowerF16ToF32(const Op& op) -> SsaDef {
  auto             arg     = op.getOperand(0U).as<SsaDef>();
  const ScalarType SrcType = scalarTypeOf(m_builder->getOp(arg));
  const ScalarType DstType = scalarTypeOf(op);

  assert(SrcType == ScalarType::kU32 || SrcType == ScalarType::kU16);
  assert(op.getType() == BasicType(DstType, 2U));

  // Normalize input type
  if (SrcType == ScalarType::kU16) {
    arg = m_context->insert(op, Op::makeConvertItoI(Type(ScalarType::kU32), arg));
  }

  // Rewrite as bitcast if the output type is f16 already
  return rewrite(op,
                 DstType == ScalarType::kF16
                   ? Op::makeCast(op.getType(), arg)
                   : makeOp(op.getOpCode(), op.getType(), op.getFlags(), arg));
}

auto ArithmeticLowering::lowerMsad(const Op& op) -> SsaDef {
  if (!m_options.lowerMsad) {
    return m_builder->getNext(op.getDef());
  }

  const SsaDef Function = getFunction(FunctionKey(op.getOpCode()), &ArithmeticLowering::buildMsad);

  Op callOp = makeOp(OpCode::kFunctionCall, Type(ScalarType::kU32), op.getFlags(), Function);
  callOp.addOperands(op.getOperand(0U), op.getOperand(1U), op.getOperand(2U));
  return rewrite(op, dakt::move(callOp));
}

auto ArithmeticLowering::fuseClamp(const Op& op) -> SsaDef {
  const ClampOps Ops   = getClampOps(op.getOpCode());
  const Op&      a     = m_context->operand(op, 0U);
  const Op&      b     = m_context->operand(op, 1U);
  const bool     bMaxA = a.getOpCode() == Ops.maxOp;

  if (bMaxA == (b.getOpCode() == Ops.maxOp)) {
    return m_builder->getNext(op.getDef());
  }

  const Op& max = bMaxA ? a : b;
  const Op& lo  = m_context->operand(max, 1U);
  const Op& hi  = bMaxA ? b : a;

  // This transform is only valid if we can prove that lo < hi
  if (!lo.isConstant() || !hi.isConstant() || !isConstantLess(lo, hi, Ops.clampOp)) {
    return m_builder->getNext(op.getDef());
  }

  return rewrite(op,
                 makeOp(Ops.clampOp,
                        op.getType(),
                        op.getFlags() | max.getFlags(),
                        max.getOperand(0U).as<SsaDef>(),
                        lo.getDef(),
                        hi.getDef()));
}

auto ArithmeticLowering::rewrite(const Op& op, Op newOp) -> SsaDef {
  const SsaDef Def = op.getDef();
  m_builder->rewriteOp(Def, dakt::move(newOp));
  return m_builder->getNext(Def);
}

auto ArithmeticLowering::rewriteAsCall(const Op& op, SsaDef function) -> SsaDef {
  Op callOp = makeOp(OpCode::kFunctionCall, op.getType(), op.getFlags(), function);

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    callOp.addOperand(op.getOperand(i));
  }

  return rewrite(op, dakt::move(callOp));
}

auto ArithmeticLowering::getFunction(const FunctionKey& key, BuildFunction build) -> SsaDef {
  for (const auto& [existingKey, function] : m_functions) {
    if (existingKey == key) {
      return function;
    }
  }

  const SsaDef Function = (this->*build)(key);
  m_functions.emplace_back(key, Function);
  return Function;
}

auto ArithmeticLowering::declareParams(dakt::span<const Param> params) -> Defs {
  Defs defs;

  for (const Param& param : params) {
    defs.push_back(m_builder->add(Op::makeDclParam(Type(param.type))));
  }

  for (usize i = 0U; i < params.size(); i++) {
    if (!params[i].name.empty()) {
      m_builder->add(Op::makeDebugName(defs[i], params[i].name));
    }
  }

  return defs;
}

auto ArithmeticLowering::beginFunction(const Type&              type,
                                       dakt::string_view        name,
                                       dakt::span<const SsaDef> params) -> SsaDef {
  Op functionOp = Op::makeFunction(type);

  for (const SsaDef Param : params) {
    functionOp.addParam(Param);
  }

  const SsaDef Function =
    m_builder->addBefore(m_builder->getCode().first->getDef(), dakt::move(functionOp));
  m_builder->add(Op::makeDebugName(Function, name));
  m_builder->setCursor(Function);
  m_builder->add(Op::makeLabel());
  return Function;
}

void ArithmeticLowering::endFunction(const Type& type, SsaDef value) {
  m_builder->add(Op::makeReturn(type, value));
  m_builder->add(Op::makeFunctionEnd());
}

auto ArithmeticLowering::loadParams(SsaDef function, dakt::span<const SsaDef> params) -> Defs {
  Defs defs;

  for (const SsaDef Param : params) {
    defs.push_back(
      m_builder->add(Op::makeParamLoad(m_builder->getOp(Param).getType(), function, Param)));
  }

  return defs;
}

auto ArithmeticLowering::makeRawConstant(ScalarType type, uint64t bits) -> SsaDef {
  Op op(OpCode::kConstant, Type(type));
  op.addOperand(bits);
  return m_builder->add(dakt::move(op));
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
