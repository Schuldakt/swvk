/// @file converter_arithmetic.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Conversion of Direct3D 9 arithmetic instructions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cassert>
#include <limits>
#include <span>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

using ir::BasicType;
using ir::Op;
using ir::ScalarType;
using ir::SsaDef;
using ir::Type;
using util::ComponentBit;
using util::Swizzle;
using util::WriteMask;

namespace {

constexpr float kMaxFloat = dakt::numeric_limits<float>::max();

using Components          = SmallVector<SsaDef, util::kMaxComponents>;

/// @brief Reads a component with an instruction of its own, also if the vector was just built
auto emitExtract(ir::Builder& builder, ScalarType type, SsaDef vector, uint32t component)
  -> SsaDef {
  return builder.add(Op::makeCompositeExtract(Type(type), vector, builder.makeConstant(component)));
}

auto makeConstant(ir::Builder& builder, ScalarType type, float value) -> SsaDef {
  return ir::makeTypedConstant(builder, BasicType(type), value);
}

} // namespace

auto Converter::handleCompare(ir::Builder& builder, const Instruction& op) -> bool {
  const Type       Bool(ScalarType::kBool);
  const WriteMask  Mask       = getWriteMask(op);
  const ScalarType ResultType = getResultType(op);
  const SsaDef     A          = loadSrc(builder, op, op.getSrc(0U), Mask, ResultType);
  const SsaDef     B          = loadSrc(builder, op, op.getSrc(1U), Mask, ResultType);
  Components       components;

  for (uint32t i = 0U; i < util::componentCount(Mask); i++) {
    const SsaDef ScalarA = ir::extractFromVector(builder, A, i);
    const SsaDef ScalarB = ir::extractFromVector(builder, B, i);
    const SsaDef Condition =
      builder.add(op.getOpCode() == OpCode::kSlt ? Op::makeFLt(Bool, ScalarA, ScalarB)
                                                 : Op::makeFGe(Bool, ScalarA, ScalarB));

    // The order of the nested calls sets the order of the instructions, see the handoff
    components.push_back(builder.add(Op::makeSelect(Type(ResultType),
                                                    Condition,
                                                    makeConstant(builder, ResultType, 1.0F),
                                                    makeConstant(builder, ResultType, 0.0F))));
  }

  return storeDst(builder, op, ir::buildVector(builder, ResultType, components));
}

auto Converter::handleArithmetic(ir::Builder& builder, const Instruction& op) -> bool {
  const OpCode Code       = op.getOpCode();
  ScalarType   resultType = getResultType(op);

  // The precision of these does not depend on the destination operand
  if (Code == OpCode::kExp || Code == OpCode::kLog) {
    resultType = ScalarType::kF32;
  } else if (Code == OpCode::kLogP) {
    resultType = ScalarType::kMinF16;
  }

  const WriteMask Mask       = getWriteMask(op);
  const BasicType VectorType = ir::makeVectorType(resultType, Mask);
  const Type      ResultType(VectorType);
  dakt::array<SsaDef, InstructionLayout::kMaxOperands> src = {};

  for (uint32t i = 0U; i < op.getSrcCount(); i++) {
    src[i] = loadSrc(builder, op, op.getSrc(i), Mask, resultType);
  }

  const auto EmitLowerLimit = [&, this](SsaDef value) -> SsaDef {
    return m_context.options.fastFloatEmulation
             ? builder.add(Op::makeFMax(
                 ResultType, value, ir::makeTypedConstant(builder, VectorType, -kMaxFloat)))
             : value;
  };

  SsaDef result;

  switch (Code) {
    case OpCode::kAdd: result = builder.add(Op::makeFAdd(ResultType, src[0U], src[1U])); break;
    case OpCode::kSub: result = builder.add(Op::makeFSub(ResultType, src[0U], src[1U])); break;
    case OpCode::kMul: result = builder.add(makeFMul(ResultType, src[0U], src[1U])); break;
    case OpCode::kMad: result = builder.add(makeFMad(ResultType, src[0U], src[1U], src[2U])); break;
    case OpCode::kMax: result = builder.add(Op::makeFMax(ResultType, src[0U], src[1U])); break;
    case OpCode::kMin: result = builder.add(Op::makeFMin(ResultType, src[0U], src[1U])); break;
    case OpCode::kFrc: result = builder.add(Op::makeFFract(ResultType, src[0U])); break;
    case OpCode::kAbs: result = builder.add(Op::makeFAbs(ResultType, src[0U])); break;
    case OpCode::kSgn: result = builder.add(Op::makeFSgn(ResultType, src[0U])); break;

    case OpCode::kExp:
      result = builder.add(Op::makeFExp2(ResultType, src[0U]));
      result = emitUpperLimit(builder, VectorType, result);
      break;

    case OpCode::kRcp:
      result = builder.add(Op::makeFRcp(ResultType, src[0U]));
      result = emitUpperLimit(builder, VectorType, result);
      break;

    case OpCode::kRsq:
      result = builder.add(Op::makeFAbs(ResultType, src[0U]));
      result = builder.add(Op::makeFRsq(ResultType, result));
      result = emitUpperLimit(builder, VectorType, result);
      break;

    case OpCode::kLog:
    case OpCode::kLogP:
      result = EmitLowerLimit(builder.add(Op::makeFLog2Legacy(ResultType, src[0U])));
      break;

    default: assert(false); return false;
  }

  return storeDst(builder, op, result);
}

auto Converter::handleDot(ir::Builder& builder, const Instruction& op) -> bool {
  constexpr uint32t kDp4Components = 4U;

  const OpCode      Code           = op.getOpCode();
  const ScalarType  ResultType     = getResultType(op);

  // The opcode determines what is read, and the write mask only where the result goes
  const uint32t   Dp3Or4           = Code == OpCode::kDp3 ? 3U : kDp4Components;
  const uint32t   Count            = Code == OpCode::kDp2Add ? 2U : Dp3Or4;
  const WriteMask ReadMask         = util::makeWriteMaskForComponents(Count);

  const SsaDef    A                = loadSrc(builder, op, op.getSrc(0U), ReadMask, ResultType);
  const SsaDef    B                = loadSrc(builder, op, op.getSrc(1U), ReadMask, ResultType);
  SsaDef          result;

  if (Code == OpCode::kDp2Add) {
    const SsaDef C = loadSrc(builder, op, op.getSrc(2U), ComponentBit::kX, ResultType);
    result         = builder.add(m_context.options.fastFloatEmulation
                                   ? Op::makeFDotAdd(Type(ResultType), A, B, C)
                                   : Op::makeFDotAddLegacy(Type(ResultType), A, B, C));
  } else {
    result = builder.add(makeFDot(Type(ResultType), A, B));
  }

  return storeDst(builder, op, ir::broadcastScalar(builder, result, getWriteMask(op)));
}

auto Converter::handleLit(ir::Builder& builder, const Instruction& op) -> bool {
  constexpr float  kMaxPower = 127.9961F;

  const Type       Bool(ScalarType::kBool);
  const WriteMask  Mask       = getWriteMask(op);
  const ScalarType ResultType = getResultType(op);
  const Type       ScalarResult(ResultType);

  const SsaDef     Src = loadSrc(builder, op, op.getSrc(0U), ComponentBit::kAll, ResultType);
  const SsaDef     X   = ir::extractFromVector(builder, Src, 0U);
  const SsaDef     Y   = ir::extractFromVector(builder, Src, 1U);
  const SsaDef     W   = ir::extractFromVector(builder, Src, 3U);
  // The order of the nested calls sets the order of the instructions, see the handoff
  const SsaDef Power   = builder.add(Op::makeFClamp(
    ScalarResult, W, builder.makeConstant(-kMaxPower), builder.makeConstant(kMaxPower)));
  const SsaDef Zero    = makeConstant(builder, ResultType, 0.0F);
  const SsaDef One     = makeConstant(builder, ResultType, 1.0F);
  Components   components;

  if (Mask.test(ComponentBit::kX)) {
    components.push_back(One);
  }

  if (Mask.test(ComponentBit::kY)) {
    components.push_back(builder.add(Op::makeFMax(ScalarResult, X, Zero)));
  }

  if (Mask.test(ComponentBit::kZ)) {
    // pow(y, w) if neither x nor y is negative
    const SsaDef TestX  = builder.add(Op::makeFGe(Bool, X, Zero));
    const SsaDef TestY  = builder.add(Op::makeFGe(Bool, Y, Zero));
    const SsaDef Test   = builder.add(Op::makeBAnd(Bool, TestX, TestY));
    const SsaDef Raised = builder.add(Op::makeFPow(ScalarResult, Y, Power));
    components.push_back(builder.add(Op::makeSelect(ScalarResult, Test, Raised, Zero)));
  }

  if (Mask.test(ComponentBit::kW)) {
    components.push_back(One);
  }

  return storeDst(builder, op, ir::buildVector(builder, ResultType, components));
}

auto Converter::handleExpP(ir::Builder& builder, const Instruction& op) -> bool {
  const WriteMask Mask = getWriteMask(op);

  if (m_context.info.getVersion().major < 2U) {
    const SsaDef Src = loadSrc(builder, op, op.getSrc(0U), ComponentBit::kX, ScalarType::kF32);
    return storeDst(builder, op, emitOldExpP(builder, Mask, Src));
  }

  constexpr ScalarType kResultType = ScalarType::kMinF16;

  const SsaDef         Src = loadSrc(builder, op, op.getSrc(0U), ComponentBit::kX, kResultType);
  Components           components;

  for (uint32t i = 0U; i < util::componentCount(Mask); i++) {
    const SsaDef Value = builder.add(Op::makeFExp2(Type(kResultType), Src));
    components.push_back(emitUpperLimit(builder, BasicType(kResultType), Value));
  }

  return storeDst(builder, op, ir::buildVector(builder, kResultType, components));
}

auto Converter::emitOldExpP(ir::Builder& builder, WriteMask mask, SsaDef value) const -> SsaDef {
  const BasicType Full(ScalarType::kF32);
  const BasicType Partial(ScalarType::kMinF16);
  Components      components;

  if (mask.test(ComponentBit::kX)) {
    const SsaDef Floor =
      builder.add(Op::makeFRound(Type(Full), value, ir::RoundMode::kNegativeInf));
    const SsaDef Exp = builder.add(Op::makeFExp2(Type(Full), Floor));
    components.push_back(emitUpperLimit(builder, Full, Exp));
  }

  if (mask.test(ComponentBit::kY)) {
    components.push_back(builder.add(Op::makeFFract(Type(Full), value)));
  }

  if (mask.test(ComponentBit::kZ)) {
    // The documentation says that only this component has partial precision
    const SsaDef Input = builder.add(Op::makeConsumeAs(Type(Partial), value));
    const SsaDef Exp   = builder.add(Op::makeFExp2(Type(Partial), Input));
    components.push_back(
      builder.add(Op::makeConsumeAs(Type(Full), emitUpperLimit(builder, Partial, Exp))));
  }

  if (mask.test(ComponentBit::kW)) {
    components.push_back(makeConstant(builder, ScalarType::kF32, 1.0F));
  }

  return ir::buildVector(builder, ScalarType::kF32, components);
}

auto Converter::handleMatrix(ir::Builder& builder, const Instruction& op) -> bool {
  const auto Size = getMatrixSize(op.getOpCode());

  if (!Size) {
    assert(false);
    return false;
  }

  const WriteMask  ReadMask   = util::makeWriteMaskForComponents(Size->columns);
  const ScalarType ResultType = getResultType(op);
  const Operand&   matrix     = op.getSrc(1U);
  const SsaDef     Vector     = loadSrc(builder, op, op.getSrc(0U), ReadMask, ResultType);
  Components       components;

  for (uint32t i = 0U; i < Size->rows; i++) {
    const SsaDef Row =
      loadSrc(builder, op, matrix.withIndex(matrix.getIndex() + i), ReadMask, ResultType);
    components.push_back(builder.add(makeFDot(Type(ResultType), Vector, Row)));
  }

  // The write mask can have more components than there are rows, contrary to the documentation
  const WriteMask Mask = getWriteMask(op) & util::makeWriteMaskForComponents(Size->rows);
  return storeDst(
    builder, op, op.getDst().withWriteMask(Mask), ir::buildVector(builder, ResultType, components));
}

auto Converter::handleLrp(ir::Builder& builder, const Instruction& op) -> bool {
  const WriteMask  Mask    = getWriteMask(op);
  const ScalarType Element = getResultType(op);
  const Type       ResultType(ir::makeVectorType(Element, Mask));

  const SsaDef     Factor = loadSrc(builder, op, op.getSrc(0U), Mask, Element);
  const SsaDef     A      = loadSrc(builder, op, op.getSrc(1U), Mask, Element);
  const SsaDef     B      = loadSrc(builder, op, op.getSrc(2U), Mask, Element);

  // factor * (a - b) + b
  const SsaDef Difference = builder.add(Op::makeFSub(ResultType, A, B));
  const SsaDef Scaled     = builder.add(makeFMul(ResultType, Factor, Difference));
  return storeDst(builder, op, builder.add(Op::makeFAdd(ResultType, Scaled, B)));
}

auto Converter::handleSelect(ir::Builder& builder, const Instruction& op) -> bool {
  constexpr float     kCndThreshold = 0.5F;

  const Type          Bool(ScalarType::kBool);
  const ShaderVersion Version    = m_context.info.getVersion();
  const bool          bCnd       = op.getOpCode() == OpCode::kCnd;
  const WriteMask     Mask       = getWriteMask(op);
  const ScalarType    ResultType = getResultType(op);

  if (bCnd && Version.major <= 1U && Version.minor < 4U) {
    // Direct3D rejects every condition but r0.w, and other write masks than these
    const Operand& condition       = op.getSrc(0U);
    const bool     bValidCondition = condition.getRegisterType()
                                     == RegisterType::kTemp
                                     && condition.getIndex()
                                     == 0U
                                     && condition.getSwizzle(m_context.info)
                                     == Swizzle(util::Component::kW);
    const bool     bValidMask      = Mask
                                     == WriteMask(ComponentBit::kAll)
                                     || Mask
                                     == WriteMask(ComponentBit::kW)
                                     || Mask
                                     == util::makeWriteMaskForComponents(3U);

    if (!bValidCondition || !bValidMask) {
      return m_context.logOpError(op, "Invalid operand of 'cnd'.");
    }
  }

  const SsaDef Condition = loadSrc(builder, op, op.getSrc(0U), Mask, ResultType);
  const SsaDef A         = loadSrc(builder, op, op.getSrc(1U), Mask, ResultType);
  const SsaDef B         = loadSrc(builder, op, op.getSrc(2U), Mask, ResultType);
  Components   components;

  for (uint32t i = 0U; i < util::componentCount(Mask); i++) {
    const SsaDef Scalar  = ir::extractFromVector(builder, Condition, i);
    const SsaDef ScalarA = ir::extractFromVector(builder, A, i);
    const SsaDef ScalarB = ir::extractFromVector(builder, B, i);
    const SsaDef Test =
      builder.add(bCnd ? Op::makeFGt(Bool, Scalar, makeConstant(builder, ResultType, kCndThreshold))
                       : Op::makeFGe(Bool, Scalar, makeConstant(builder, ResultType, 0.0F)));

    components.push_back(builder.add(Op::makeSelect(Type(ResultType), Test, ScalarA, ScalarB)));
  }

  return storeDst(builder, op, ir::buildVector(builder, ResultType, components));
}

auto Converter::handleNrm(ir::Builder& builder, const Instruction& op) -> bool {
  const WriteMask  Mask    = getWriteMask(op);
  const ScalarType Element = getResultType(op);
  const Type       ScalarResult(Element);
  const BasicType  VectorType = ir::makeVectorType(Element, Mask);

  // Divides all components in the write mask, even W, by the length of the XYZ vector
  const SsaDef Xyz =
    loadSrc(builder, op, op.getSrc(0U), util::makeWriteMaskForComponents(3U), Element);
  const SsaDef SquaredLength = builder.add(makeFDot(ScalarResult, Xyz, Xyz));
  SsaDef       scale         = builder.add(Op::makeFRsq(ScalarResult, SquaredLength));
  scale                      = emitUpperLimit(builder, BasicType(Element), scale);

  const SsaDef Src           = loadSrc(builder, op, op.getSrc(0U), Mask, Element);
  SsaDef       result =
    builder.add(makeFMul(Type(VectorType), Src, ir::broadcastScalar(builder, scale, Mask)));

  if (m_context.options.fastFloatEmulation) {
    // The order of the nested calls sets the order of the instructions, see the handoff
    result = builder.add(Op::makeFClamp(Type(VectorType),
                                        result,
                                        ir::makeTypedConstant(builder, VectorType, -kMaxFloat),
                                        ir::makeTypedConstant(builder, VectorType, kMaxFloat)));
  }

  return storeDst(builder, op, result);
}

auto Converter::handleSinCos(ir::Builder& builder, const Instruction& op) -> bool {
  // Before shader model 3, there are two more operands with constants that are not needed
  const Type      Float(ScalarType::kF32);
  const WriteMask Mask  = getWriteMask(op);
  const SsaDef    Angle = loadSrc(builder, op, op.getSrc(0U), ComponentBit::kX, ScalarType::kF32);
  Components      components;

  assert(!Mask.test(ComponentBit::kZ) && !Mask.test(ComponentBit::kW));

  if (Mask.test(ComponentBit::kX)) {
    components.push_back(builder.add(Op::makeFCos(Float, Angle)));
  }

  if (Mask.test(ComponentBit::kY)) {
    components.push_back(builder.add(Op::makeFSin(Float, Angle)));
  }

  return storeDst(builder, op, ir::buildVector(builder, ScalarType::kF32, components));
}

auto Converter::handlePow(ir::Builder& builder, const Instruction& op) -> bool {
  const ScalarType Element = getResultType(op);
  const Type       ScalarResult(Element);

  const SsaDef     Base     = loadSrc(builder, op, op.getSrc(0U), ComponentBit::kX, Element);
  const SsaDef     Exponent = loadSrc(builder, op, op.getSrc(1U), ComponentBit::kX, Element);
  const SsaDef     AbsBase  = builder.add(Op::makeFAbs(ScalarResult, Base));
  SsaDef           result;

  if (m_context.options.fastFloatEmulation) {
    // Avoid NaN if the exponent is zero
    result = builder.add(Op::makeFPow(ScalarResult, AbsBase, Exponent));
    // The order of the nested calls sets the order of the instructions, see the handoff
    result = builder.add(
      Op::makeSelect(ScalarResult,
                     builder.add(Op::makeFNe(
                       Type(ScalarType::kBool), Exponent, builder.makeConstantZero(ScalarResult))),
                     result,
                     makeConstant(builder, Element, 1.0F)));
  } else {
    result = builder.add(Op::makeFPowLegacy(ScalarResult, AbsBase, Exponent));
  }

  return storeDst(builder, op, ir::broadcastScalar(builder, result, getWriteMask(op)));
}

auto Converter::handleDst(ir::Builder& builder, const Instruction& op) -> bool {
  // Computes a distance vector: (1, a.y * b.y, a.z, b.w)
  const WriteMask  Mask    = getWriteMask(op);
  const ScalarType Element = getResultType(op);
  const SsaDef     A       = loadSrc(builder, op, op.getSrc(0U), ComponentBit::kAll, Element);
  const SsaDef     B       = loadSrc(builder, op, op.getSrc(1U), ComponentBit::kAll, Element);
  Components       components;

  if (Mask.test(ComponentBit::kX)) {
    components.push_back(makeConstant(builder, Element, 1.0F));
  }

  if (Mask.test(ComponentBit::kY)) {
    const SsaDef YA = emitExtract(builder, Element, A, 1U);
    const SsaDef YB = emitExtract(builder, Element, B, 1U);
    components.push_back(builder.add(makeFMul(Type(Element), YA, YB)));
  }

  if (Mask.test(ComponentBit::kZ)) {
    components.push_back(emitExtract(builder, Element, A, 2U));
  }

  if (Mask.test(ComponentBit::kW)) {
    components.push_back(emitExtract(builder, Element, B, 3U));
  }

  return storeDst(builder, op, ir::buildVector(builder, Element, components));
}

auto Converter::handleDerivative(ir::Builder& builder, const Instruction& op) -> bool {
  // SPIR-V has no derivatives with partial precision
  const WriteMask Mask = getWriteMask(op);
  const Type      ResultType(ir::makeVectorType(ScalarType::kF32, Mask));
  const SsaDef    Src = loadSrc(builder, op, op.getSrc(0U), Mask, ScalarType::kF32);

  return storeDst(builder,
                  op,
                  builder.add(op.getOpCode() == OpCode::kDsX
                                ? Op::makeDerivX(ResultType, Src, ir::DerivativeMode::kDefault)
                                : Op::makeDerivY(ResultType, Src, ir::DerivativeMode::kDefault)));
}

auto Converter::handleCrs(ir::Builder& builder, const Instruction& op) -> bool {
  constexpr uint32t           kCount  = 3U;

  const WriteMask             Mask    = getWriteMask(op);
  const ScalarType            Element = getResultType(op);
  const Type                  ScalarResult(Element);
  const WriteMask             ReadMask = util::makeWriteMaskForComponents(kCount);

  const SsaDef                SrcA     = loadSrc(builder, op, op.getSrc(0U), ReadMask, Element);
  const SsaDef                SrcB     = loadSrc(builder, op, op.getSrc(1U), ReadMask, Element);

  dakt::array<SsaDef, kCount> a        = {};
  dakt::array<SsaDef, kCount> b        = {};

  for (uint32t i = 0U; i < kCount; i++) {
    a[i] = emitExtract(builder, Element, SrcA, i);
  }

  for (uint32t i = 0U; i < kCount; i++) {
    b[i] = emitExtract(builder, Element, SrcB, i);
  }

  Components components;

  for (uint32t i = 0U; i < kCount; i++) {
    if (!Mask.test(util::componentBit(static_cast<util::Component>(i)))) {
      continue;
    }

    // The two components that follow, starting over after the last one
    const uint32t Next     = (i + 1U) % kCount;
    const uint32t Previous = (i + 2U) % kCount;
    const SsaDef  Positive = builder.add(makeFMul(ScalarResult, a[Next], b[Previous]));
    const SsaDef  Negative = builder.add(makeFMul(ScalarResult, a[Previous], b[Next]));
    components.push_back(builder.add(Op::makeFSub(ScalarResult, Positive, Negative)));
  }

  return storeDst(
    builder,
    op,
    ir::composite(builder,
                  ir::makeVectorType(Element, Mask),
                  components,
                  Swizzle::identity(),
                  util::makeWriteMaskForComponents(static_cast<uint32t>(components.size()))));
}

auto Converter::handleSetP(ir::Builder& builder, const Instruction& op) -> bool {
  const WriteMask  Mask       = getWriteMask(op);
  const ScalarType ResultType = getResultType(op);
  const SsaDef     A          = loadSrc(builder, op, op.getSrc(0U), Mask, ResultType);
  const SsaDef     B          = loadSrc(builder, op, op.getSrc(1U), Mask, ResultType);
  Components       components;

  for (uint32t i = 0U; i < util::componentCount(Mask); i++) {
    const SsaDef ScalarA = ir::extractFromVector(builder, A, i);
    const SsaDef ScalarB = ir::extractFromVector(builder, B, i);
    components.push_back(emitComparison(builder, op.getComparisonMode(), ScalarA, ScalarB));
  }

  return storeDst(builder, op, ir::buildVector(builder, ScalarType::kBool, components));
}

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK
