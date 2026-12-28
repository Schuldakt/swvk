/// @file converter.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Converts Direct3D 9 shader bytecode to the intermediate representation
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>
#include <cmath>
#include <limits>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <dxbc-spirv/util/log.hxx>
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

Converter::Converter(util::ByteReader code, const Options& options)
    : m_code(code)
    , m_context(options)
    , m_registers(m_context, m_control_flow)
    , m_resources(m_context, m_registers)
    , m_io_map(m_context, m_registers) {
}

auto Converter::convertShader(ir::Builder& builder) -> bool {
  if (!m_code) {
    util::logError("No code chunk found in shader.");
    return false;
  }

  m_parser       = Parser(m_code);
  m_context.info = m_parser.getShaderInfo();

  assert(!m_context.options.isSwvp || !m_context.isPixelShader());

  initialize(builder);

  while (m_parser) {
    const Instruction Instr = m_parser.parseInstruction();

    // A coissued instruction does not see the results of the previous one
    if (!Instr.isCoissued()) {
      m_registers.emitBufferedStores(builder);
    }

    if (!Instr || !convertInstruction(builder, Instr) || m_load_failed) {
      return false;
    }
  }

  m_registers.emitBufferedStores(builder);
  return finalize(builder);
}

void Converter::initialize(ir::Builder& builder) {
  m_main_function = builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeFunctionEnd());

  // The entry point does not have to be the first instruction, but it is easier to read
  m_context.entryPoint = builder.addAfter(
    SsaDef(), Op::makeEntryPoint(m_main_function, resolveShaderStage(m_context.info.getType())));

  if (!m_context.options.name.empty()) {
    builder.add(Op::makeDebugName(m_context.entryPoint, m_context.options.name));
  }

  emitFloatModes(builder);
  m_io_map.initialize(builder);
  m_registers.initialize(builder);
  m_resources.initialize(builder);

  if (m_context.isPixelShader()) {
    m_texture_stages = emitTextureStages(builder);
    emitAlphaTestFunction(builder);

    // Pixel shaders 3.0 have to implement fog on their own
    if (m_context.info.getVersion().major <= 2U) {
      m_fog_input = emitFogInput(builder);
      emitFogFunction(builder);
    }
  } else {
    emitClippingFunction(builder);
  }

  builder.setCursor(m_main_function);
  m_io_map.emitIoVarDefaults(builder);
}

auto Converter::finalize(ir::Builder& builder) -> bool {
  if (m_needs_wrapper) {
    wrapMainFunction(builder);
  }

  builder.add(Op::makeDebugName(m_main_function, "main"));

  if (m_context.isPixelShader()) {
    if (m_context.info.getVersion().major == 1U) {
      // There is no color output register. The result is what the first temporary register has.
      m_io_map.emitColorStore(builder,
                              m_registers.emitLoad(builder,
                                                   RegisterType::kTemp,
                                                   0U,
                                                   Swizzle::identity(),
                                                   ComponentBit::kAll,
                                                   ScalarType::kF32));
    }

    const SsaDef Color = m_io_map.getColorValue(builder);

    if (!Color) {
      util::logError("Pixel shader does not write the first color output.");
      return false;
    }

    const SsaDef Alpha = builder.add(
      Op::makeCompositeExtract(Type(ScalarType::kF32), Color, builder.makeConstant(3U)));
    emitAlphaTest(builder, Alpha);

    if (m_fog_function) {
      emitFog(builder, Color, Alpha);
    }
  } else {
    const SsaDef Position = m_io_map.getPositionValue(builder);

    if (!Position) {
      util::logError("Vertex shader does not have a position output.");
      return false;
    }

    builder.add(dakt::move(Op::makeFunctionCall(Type(), m_clipping_function).addParam(Position)));
  }

  m_io_map.finalize(builder);
  return true;
}

auto Converter::convertInstruction(ir::Builder& builder, const Instruction& op) -> bool {
  m_context.instructionCount++;

  switch (op.getOpCode()) {
    case OpCode::kNop:
    case OpCode::kReserved0:
    case OpCode::kPhase:
    case OpCode::kEnd:
    // The last instruction of a matrix multiplication does the work of these
    case OpCode::kTexM3x2Pad:
    case OpCode::kTexM3x3Pad  : return true;

    case OpCode::kComment     : handleComment(builder, op); return true;

    case OpCode::kDef         :
    case OpCode::kDefI        :
    case OpCode::kDefB        : handleDef(builder, op); return true;

    case OpCode::kDcl         : return handleDcl(builder, op);

    case OpCode::kMov         :
    case OpCode::kMova        : return handleMov(builder, op);

    case OpCode::kSlt         :
    case OpCode::kSge         : return handleCompare(builder, op);

    case OpCode::kAdd         :
    case OpCode::kSub         :
    case OpCode::kExp         :
    case OpCode::kFrc         :
    case OpCode::kLog         :
    case OpCode::kLogP        :
    case OpCode::kMax         :
    case OpCode::kMin         :
    case OpCode::kMul         :
    case OpCode::kRcp         :
    case OpCode::kRsq         :
    case OpCode::kSgn         :
    case OpCode::kAbs         :
    case OpCode::kMad         : return handleArithmetic(builder, op);

    case OpCode::kDp2Add      :
    case OpCode::kDp3         :
    case OpCode::kDp4         : return handleDot(builder, op);

    case OpCode::kLit         : return handleLit(builder, op);
    case OpCode::kExpP        : return handleExpP(builder, op);

    case OpCode::kM4x4        :
    case OpCode::kM4x3        :
    case OpCode::kM3x4        :
    case OpCode::kM3x3        :
    case OpCode::kM3x2        : return handleMatrix(builder, op);

    case OpCode::kBem         : return handleBem(builder, op);
    case OpCode::kTexCrd      : return handleTexCoord(builder, op);

    case OpCode::kTexM3x2Depth: handleTexM3x2Depth(builder, op); return true;

    case OpCode::kTexLd       :
    case OpCode::kTexBem      :
    case OpCode::kTexBemL     :
    case OpCode::kTexReg2Ar   :
    case OpCode::kTexReg2Gb   :
    case OpCode::kTexM3x2Tex  :
    case OpCode::kTexM3x3Tex  :
    case OpCode::kTexM3x3Spec :
    case OpCode::kTexM3x3VSpec:
    case OpCode::kTexReg2Rgb  :
    case OpCode::kTexDp3Tex   :
    case OpCode::kTexDp3      :
    case OpCode::kTexM3x3     :
    case OpCode::kTexLdd      :
    case OpCode::kTexLdl      : return handleTexture(builder, op);

    case OpCode::kTexKill     : return handleTexKill(builder, op);
    case OpCode::kTexDepth    : handleTexDepth(builder, op); return true;

    case OpCode::kLrp         : return handleLrp(builder, op);

    case OpCode::kCmp         :
    case OpCode::kCnd         : return handleSelect(builder, op);

    case OpCode::kNrm         : return handleNrm(builder, op);
    case OpCode::kSinCos      : return handleSinCos(builder, op);
    case OpCode::kPow         : return handlePow(builder, op);
    case OpCode::kDst         : return handleDst(builder, op);

    case OpCode::kDsX         :
    case OpCode::kDsY         : return handleDerivative(builder, op);

    case OpCode::kCrs         : return handleCrs(builder, op);
    case OpCode::kSetP        : return handleSetP(builder, op);

    case OpCode::kIf          :
    case OpCode::kIfC         : return handleIf(builder, op);
    case OpCode::kElse        : return handleElse(builder, op);
    case OpCode::kEndIf       : return handleEndIf(builder, op);

    case OpCode::kBreak       :
    case OpCode::kBreakC      :
    case OpCode::kBreakP      : return handleBreak(builder, op);

    case OpCode::kLoop        : handleLoop(builder, op); return true;
    case OpCode::kEndLoop     : return handleEndLoop(builder, op);
    case OpCode::kRep         : handleRep(builder, op); return true;
    case OpCode::kEndRep      : return handleEndRep(builder, op);

    case OpCode::kLabel       : return handleLabel(builder, op);

    case OpCode::kCall        :
    case OpCode::kCallNz      : return handleCall(builder, op);

    case OpCode::kRet         : handleRet(builder); return true;
  }

  return m_context.logOpError(op, "Unhandled opcode.");
}

void Converter::handleComment(ir::Builder& builder, const Instruction& op) {
  // The constant table is at the start of a shader, before anything that has a name
  if (!m_context.options.includeDebugNames || m_context.constants) {
    return;
  }

  m_context.constants = ConstantTable(util::ByteReader(op.getCommentData()));
  m_resources.emitConstantNames(builder);
}

void Converter::handleDef(ir::Builder& builder, const Instruction& op) {
  const Operand& dst = op.getDst();

  if (!m_resources.emitImmediateConstant(
        builder, dst.getRegisterType(), dst.getIndex(), op.getImm())) {
    m_context.logOp(op, "Definition of a register that is not a constant.");
  }
}

auto Converter::handleDcl(ir::Builder& builder, const Instruction& op) -> bool {
  switch (op.getDst().getRegisterType()) {
    case RegisterType::kSampler      : m_resources.handleDclSampler(builder, op); return true;

    case RegisterType::kInput        :
    case RegisterType::kTexture      :
    case RegisterType::kAttributeOut :
    case RegisterType::kOutput       :
    case RegisterType::kColorOut     :
    case RegisterType::kMiscType     :
    case RegisterType::kPixelTexCoord: return m_io_map.handleDclIoVar(builder, op);

    default                          : return m_context.logOpError(op, "Declaration of an unexpected register.");
  }
}

auto Converter::handleMov(ir::Builder& builder, const Instruction& op) -> bool {
  // Load a float even if the value goes to the address register, which needs it to be rounded
  const Operand&   dst        = op.getDst();
  const WriteMask  Mask       = getWriteMask(op);
  const ScalarType ResultType = getResultType(op);
  const Type       ScalarResult(ResultType);
  const SsaDef     Value = loadSrc(builder, op, op.getSrc(0U), Mask, ResultType);

  if (dst.getRegisterType() != RegisterType::kAddr || m_context.isPixelShader()) {
    return storeDst(builder, op, Value);
  }

  // Shader model 1.1 rounds down, which is not what the documentation says
  const ShaderVersion Version = m_context.info.getVersion();
  const auto          Mode = Version.major < 2U && Version.minor < 2U ? ir::RoundMode::kNegativeInf
                                                                      : ir::RoundMode::kNearestEven;

  SmallVector<SsaDef, util::kMaxComponents> components;

  for (uint32t i = 0U; i < util::componentCount(Mask); i++) {
    const SsaDef Scalar  = ir::extractFromVector(builder, Value, i);
    const SsaDef Rounded = builder.add(Op::makeFRound(ScalarResult, Scalar, Mode));
    components.push_back(builder.add(Op::makeConvertFtoI(Type(ScalarType::kI32), Rounded)));
  }

  return storeDst(builder, op, ir::buildVector(builder, ScalarType::kI32, components));
}

auto Converter::getResultType(const Instruction& op) -> ScalarType {
  return op.getDst().isPartialPrecision() ? ScalarType::kMinF16 : ScalarType::kF32;
}

auto Converter::getWriteMask(const Instruction& op) const -> WriteMask {
  return op.getDst().getWriteMask(m_context.info);
}

auto Converter::loadRegister(ir::Builder&       builder,
                             const Instruction& op,
                             const Operand&     operand,
                             Swizzle            swizzle,
                             WriteMask          mask,
                             ScalarType         type) -> SsaDef {
  const RegisterType RegisterKind = operand.getRegisterType();

  if (!mask) {
    m_context.logOp(op, "Instruction does not write any component.");
    m_load_failed = true;
    return builder.makeUndef(Type(type));
  }

  switch (RegisterKind) {
    case RegisterType::kInput:
    case RegisterType::kPixelTexCoord:
    case RegisterType::kMiscType:
      return m_io_map.emitLoad(builder, op, operand, swizzle, mask, type);

    case RegisterType::kTexture:
      // The address register of a vertex shader has the same value and cannot be read
      if (m_context.info.hasWritableTextureRegisters()) {
        return m_registers.emitLoad(builder, RegisterKind, operand.getIndex(), swizzle, mask, type);
      }

      if (m_context.isPixelShader()) {
        return m_io_map.emitLoad(builder, op, operand, swizzle, mask, type);
      }
      break;

    case RegisterType::kTemp:
      return m_registers.emitLoad(builder, RegisterKind, operand.getIndex(), swizzle, mask, type);

    case RegisterType::kPredicate:
      assert(type == ScalarType::kBool);
      return m_registers.emitPredicateLoad(builder, swizzle, mask);

    case RegisterType::kConst:
    case RegisterType::kConstInt:
    case RegisterType::kConstBool:
      return m_resources.emitConstantLoad(builder, operand, mask, type);

    default: break;
  }

  m_context.logOp(
    op, "Failed to load operand: ", m_context.makeRegisterDebugName(RegisterKind, 0U, WriteMask()));
  m_load_failed = true;
  return builder.makeUndef(Type(ir::makeVectorType(type, mask)));
}

auto Converter::loadSrc(ir::Builder&       builder,
                        const Instruction& op,
                        const Operand&     operand,
                        WriteMask          mask,
                        ScalarType         type) -> SsaDef {
  const Swizzle         SrcSwizzle = operand.getSwizzle(m_context.info);
  const OperandModifier Modifier   = operand.getModifier();

  // These divide by a component of the register, so they apply before the swizzle
  if (Modifier == OperandModifier::kDz || Modifier == OperandModifier::kDw) {
    const SsaDef Vector =
      loadRegister(builder, op, operand, Swizzle::identity(), ComponentBit::kAll, type);
    return ir::swizzleVector(
      builder, applySrcModifier(builder, op, Modifier, Vector), SrcSwizzle, mask);
  }

  const SsaDef Value = loadRegister(builder, op, operand, SrcSwizzle, mask, type);
  return applySrcModifier(builder, op, Modifier, Value);
}

auto Converter::applySrcModifier(ir::Builder&       builder,
                                 const Instruction& op,
                                 OperandModifier    modifier,
                                 SsaDef             value) -> SsaDef {
  BasicType     type     = builder.getOp(value).getType().getBaseType(0U);
  const uint32t Size     = type.getVectorSize();
  const bool    bUnknown = type.isUnknownType();

  if (!type.isFloatType() && modifier != OperandModifier::kNot) {
    type  = BasicType(op.hasDst() ? getResultType(op) : ScalarType::kF32, Size);
    value = builder.add(Op::makeConsumeAs(Type(type), value));
  }

  value = emitSrcModifier(builder, modifier, type, value);

  return bUnknown ? builder.add(Op::makeConsumeAs(Type(ScalarType::kUnknown, Size), value)) : value;
}

auto Converter::emitSrcModifier(ir::Builder&    builder,
                                OperandModifier modifier,
                                BasicType       type,
                                SsaDef          value) -> SsaDef {
  constexpr float kHalf = 0.5F;
  constexpr float kTwo  = 2.0F;

  const Type      ResultType(type);
  const auto      MakeConstant = [&builder, type](float constant) -> SsaDef {
    return ir::makeTypedConstant(builder, type, constant);
  };

  switch (modifier) {
    case OperandModifier::kNone: return value;
    case OperandModifier::kNeg : return builder.add(Op::makeFNeg(ResultType, value));
    case OperandModifier::kAbs : return builder.add(Op::makeFAbs(ResultType, value));

    case OperandModifier::kAbsNeg:
      return builder.add(Op::makeFNeg(ResultType, builder.add(Op::makeFAbs(ResultType, value))));

    case OperandModifier::kBias:
      return builder.add(Op::makeFSub(ResultType, value, MakeConstant(kHalf)));
    case OperandModifier::kBiasNeg:
      return builder.add(Op::makeFSub(ResultType, MakeConstant(kHalf), value));

    case OperandModifier::kSign:
      {
        const SsaDef Two      = MakeConstant(kTwo);
        const SsaDef MinusOne = MakeConstant(-1.0F);
        return builder.add(Op::makeFMad(ResultType, value, Two, MinusOne));
      }

    case OperandModifier::kSignNeg:
      {
        const SsaDef MinusTwo = MakeConstant(-kTwo);
        const SsaDef One      = MakeConstant(1.0F);
        return builder.add(Op::makeFMad(ResultType, value, MinusTwo, One));
      }

    case OperandModifier::kComp:
      return builder.add(Op::makeFSub(ResultType, MakeConstant(1.0F), value));
    case OperandModifier::kX2:
      return builder.add(Op::makeFMul(ResultType, value, MakeConstant(kTwo)));
    case OperandModifier::kX2Neg:
      return builder.add(Op::makeFMul(ResultType, value, MakeConstant(-kTwo)));

    case OperandModifier::kDz:
    case OperandModifier::kDw:
      {
        // The value has all components of the register, see loadSrc()
        const uint32t Component = modifier == OperandModifier::kDz ? 2U : 3U;
        const SsaDef  Divisor   = builder.add(Op::makeCompositeExtract(
          Type(type.getBaseType()), value, builder.makeConstant(Component)));
        return builder.add(Op::makeFDiv(
          ResultType, value, ir::broadcastScalar(builder, Divisor, ComponentBit::kAll)));
      }

    case OperandModifier::kNot:
      assert(type.isBoolType());
      return builder.add(Op::makeBNot(ResultType, value));
  }

  util::logError("Unknown source register modifier: ",
                 static_cast<uint32t>(dakt::to_underlying(modifier)));
  return value;
}

auto Converter::applyDstModifiers(ir::Builder& builder, const Operand& operand, SsaDef value)
  -> SsaDef {
  BasicType    type  = builder.getOp(value).getType().getBaseType(0U);
  const int32t Shift = operand.getShift();

  if (Shift == 0 && !operand.isSaturated()) {
    return value;
  }

  if (type.isUnknownType()) {
    type  = BasicType(ScalarType::kF32, type.getVectorSize());
    value = builder.add(Op::makeConsumeAs(Type(type), value));
  }

  assert(type.isFloatType());
  const Type ResultType(type);

  if (Shift != 0) {
    const float fScale = dakt::ldexp(1.0F, Shift);
    value =
      builder.add(Op::makeFMul(ResultType, value, ir::makeTypedConstant(builder, type, fScale)));
  }

  if (operand.isSaturated()) {
    // The order of the nested calls sets the order of the instructions, see the handoff
    value = builder.add(Op::makeFClamp(ResultType,
                                       value,
                                       ir::makeTypedConstant(builder, type, 0.0F),
                                       ir::makeTypedConstant(builder, type, 1.0F)));
  }

  return value;
}

auto Converter::loadPredicate(ir::Builder& builder, const Operand& operand, WriteMask mask) const
  -> SsaDef {
  if (!operand.isPredicated()) {
    return {};
  }

  const SsaDef Predicate =
    m_registers.emitPredicateLoad(builder, operand.getPredicateSwizzle(), mask);

  // The parser accepts no other modifier
  if (operand.getPredicateModifier() != OperandModifier::kNot) {
    return Predicate;
  }

  const Type PredicateType(ir::makeVectorType(ScalarType::kBool, mask));
  return builder.add(Op::makeBNot(PredicateType, Predicate));
}

auto Converter::storeDst(ir::Builder&       builder,
                         const Instruction& op,
                         const Operand&     operand,
                         SsaDef             value) -> bool {
  const WriteMask Mask   = operand.getWriteMask(m_context.info);
  value                  = applyDstModifiers(builder, operand, value);
  const SsaDef Predicate = loadPredicate(builder, operand, Mask);

  switch (operand.getRegisterType()) {
    case RegisterType::kPredicate:
    case RegisterType::kTemp:
    case RegisterType::kAddr:
      assert(
        operand.getRegisterType() != RegisterType::kPredicate || op.getOpCode() == OpCode::kSetP);
      return m_registers.emitStore(builder, operand, Mask, Predicate, value);

    case RegisterType::kOutput:
    case RegisterType::kRasterizerOut:
    case RegisterType::kAttributeOut:
    case RegisterType::kColorOut:
    case RegisterType::kDepthOut:
      return m_io_map.emitStore(builder, op, operand, Mask, Predicate, value);

    default:
      return m_context.logOpError(
        op,
        "Unhandled destination operand: ",
        m_context.makeRegisterDebugName(operand.getRegisterType(), 0U, Mask));
  }
}

auto Converter::makeFMul(const Type& type, SsaDef a, SsaDef b) const -> Op {
  return m_context.options.fastFloatEmulation ? Op::makeFMul(type, a, b)
                                              : Op::makeFMulLegacy(type, a, b);
}

auto Converter::makeFMad(const Type& type, SsaDef a, SsaDef b, SsaDef c) const -> Op {
  return m_context.options.fastFloatEmulation ? Op::makeFMad(type, a, b, c)
                                              : Op::makeFMadLegacy(type, a, b, c);
}

auto Converter::makeFDot(const Type& type, SsaDef a, SsaDef b) const -> Op {
  return m_context.options.fastFloatEmulation ? Op::makeFDot(type, a, b)
                                              : Op::makeFDotLegacy(type, a, b);
}

auto Converter::emitUpperLimit(ir::Builder& builder, BasicType type, SsaDef value) const -> SsaDef {
  if (!m_context.options.fastFloatEmulation) {
    return value;
  }

  return builder.add(Op::makeFMin(
    Type(type), value, ir::makeTypedConstant(builder, type, dakt::numeric_limits<float>::max())));
}

auto Converter::emitNormalize(ir::Builder& builder, SsaDef vector) const -> SsaDef {
  const BasicType VectorType = builder.getOp(vector).getType().getBaseType(0U);
  const BasicType Scalar(VectorType.getBaseType());

  const SsaDef    SquaredLength = builder.add(makeFDot(Type(Scalar), vector, vector));
  SsaDef          scale         = builder.add(Op::makeFRsq(Type(Scalar), SquaredLength));
  scale                         = emitUpperLimit(builder, Scalar, scale);

  const WriteMask Mask          = util::makeWriteMaskForComponents(VectorType.getVectorSize());
  return builder.add(makeFMul(Type(VectorType), vector, ir::broadcastScalar(builder, scale, Mask)));
}

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK
