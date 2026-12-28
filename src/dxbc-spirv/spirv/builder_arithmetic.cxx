/// @file builder_arithmetic.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Translates the intermediate representation to a SPIR-V module: arithmetic, conversions
/// and vectors
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/types.hxx>
#include <spirv/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::spirv {

namespace {

/// Opcode token, result type, result, instruction set and instruction
constexpr usize kExtInstWordCount = 5U;

/// @returns The unsigned type with the size of a signed one
auto getUnsignedType(ir::ScalarType type) -> ir::ScalarType {
  switch (type) {
    case ir::ScalarType::kI8 : return ir::ScalarType::kU8;
    case ir::ScalarType::kI16: return ir::ScalarType::kU16;
    case ir::ScalarType::kI32: return ir::ScalarType::kU32;
    case ir::ScalarType::kI64: return ir::ScalarType::kU64;
    default                  : break;
  }

  assert(false);
  return type;
}

/// @returns Whether SPIR-V allows math mode decorations on an instruction
///
/// With float controls 2, this includes all extended instructions.
auto opSupportsFpMode(ir::OpCode opCode) -> bool {
  switch (opCode) {
    case ir::OpCode::kFAbs:
    case ir::OpCode::kFNeg:
    case ir::OpCode::kFAdd:
    case ir::OpCode::kFSub:
    case ir::OpCode::kFMul:
    case ir::OpCode::kFMad:
    case ir::OpCode::kFDiv:
    case ir::OpCode::kFRcp:
    case ir::OpCode::kFSqrt:
    case ir::OpCode::kFRsq:
    case ir::OpCode::kFExp2:
    case ir::OpCode::kFLog2:
    case ir::OpCode::kFFract:
    case ir::OpCode::kFRound:
    case ir::OpCode::kFMin:
    case ir::OpCode::kFMax:
    case ir::OpCode::kFClamp:
    case ir::OpCode::kFSin:
    case ir::OpCode::kFCos:
    case ir::OpCode::kFSgn:
    case ir::OpCode::kFEq:
    case ir::OpCode::kFNe:
    case ir::OpCode::kFGt:
    case ir::OpCode::kFGe:
    case ir::OpCode::kFLt:
    case ir::OpCode::kFLe   : return true;
    default                 : return false;
  }
}

auto getSimpleOp(ir::OpCode opCode) -> spv::Op {
  switch (opCode) {
    case ir::OpCode::kFEq        : return spv::OpFOrdEqual;
    case ir::OpCode::kFNe        : return spv::OpFUnordNotEqual;
    case ir::OpCode::kFLt        : return spv::OpFOrdLessThan;
    case ir::OpCode::kFLe        : return spv::OpFOrdLessThanEqual;
    case ir::OpCode::kFGt        : return spv::OpFOrdGreaterThan;
    case ir::OpCode::kFGe        : return spv::OpFOrdGreaterThanEqual;
    case ir::OpCode::kFIsNan     : return spv::OpIsNan;
    case ir::OpCode::kIEq        : return spv::OpIEqual;
    case ir::OpCode::kINe        : return spv::OpINotEqual;
    case ir::OpCode::kSLt        : return spv::OpSLessThan;
    case ir::OpCode::kSLe        : return spv::OpSLessThanEqual;
    case ir::OpCode::kSGt        : return spv::OpSGreaterThan;
    case ir::OpCode::kSGe        : return spv::OpSGreaterThanEqual;
    case ir::OpCode::kULt        : return spv::OpULessThan;
    case ir::OpCode::kULe        : return spv::OpULessThanEqual;
    case ir::OpCode::kUGt        : return spv::OpUGreaterThan;
    case ir::OpCode::kUGe        : return spv::OpUGreaterThanEqual;
    case ir::OpCode::kBAnd       : return spv::OpLogicalAnd;
    case ir::OpCode::kBOr        : return spv::OpLogicalOr;
    case ir::OpCode::kBEq        : return spv::OpLogicalEqual;
    case ir::OpCode::kBNe        : return spv::OpLogicalNotEqual;
    case ir::OpCode::kBNot       : return spv::OpLogicalNot;
    case ir::OpCode::kSelect     : return spv::OpSelect;
    case ir::OpCode::kFNeg       : return spv::OpFNegate;
    case ir::OpCode::kFAdd       : return spv::OpFAdd;
    case ir::OpCode::kFSub       : return spv::OpFSub;
    case ir::OpCode::kFMul       : return spv::OpFMul;
    case ir::OpCode::kFDiv       : return spv::OpFDiv;
    case ir::OpCode::kIAnd       : return spv::OpBitwiseAnd;
    case ir::OpCode::kIOr        : return spv::OpBitwiseOr;
    case ir::OpCode::kIXor       : return spv::OpBitwiseXor;
    case ir::OpCode::kINot       : return spv::OpNot;
    case ir::OpCode::kIBitInsert : return spv::OpBitFieldInsert;
    case ir::OpCode::kUBitExtract: return spv::OpBitFieldUExtract;
    case ir::OpCode::kSBitExtract: return spv::OpBitFieldSExtract;
    case ir::OpCode::kIBitCount  : return spv::OpBitCount;
    case ir::OpCode::kIBitReverse: return spv::OpBitReverse;
    case ir::OpCode::kIShl       : return spv::OpShiftLeftLogical;
    case ir::OpCode::kSShr       : return spv::OpShiftRightArithmetic;
    case ir::OpCode::kUShr       : return spv::OpShiftRightLogical;
    case ir::OpCode::kIAdd       : return spv::OpIAdd;
    case ir::OpCode::kISub       : return spv::OpISub;
    case ir::OpCode::kINeg       : return spv::OpSNegate;
    case ir::OpCode::kIMul       : return spv::OpIMul;
    case ir::OpCode::kUDiv       : return spv::OpUDiv;
    case ir::OpCode::kUMod       : return spv::OpUMod;
    default                      : break;
  }

  assert(false);
  return spv::OpNop;
}

auto getGlslOp(ir::OpCode opCode) -> GLSLstd450 {
  switch (opCode) {
    case ir::OpCode::kIAbs                 : return GLSLstd450SAbs;
    case ir::OpCode::kFAbs                 : return GLSLstd450FAbs;
    case ir::OpCode::kFMad                 : return GLSLstd450Fma;
    case ir::OpCode::kFFract               : return GLSLstd450Fract;
    case ir::OpCode::kFSin                 : return GLSLstd450Sin;
    case ir::OpCode::kFCos                 : return GLSLstd450Cos;
    case ir::OpCode::kFPow                 : return GLSLstd450Pow;
    case ir::OpCode::kFSgn                 : return GLSLstd450FSign;
    case ir::OpCode::kFExp2                : return GLSLstd450Exp2;
    case ir::OpCode::kFLog2                : return GLSLstd450Log2;
    case ir::OpCode::kFSqrt                : return GLSLstd450Sqrt;
    case ir::OpCode::kFRsq                 : return GLSLstd450InverseSqrt;
    case ir::OpCode::kFMin                 : return GLSLstd450NMin;
    case ir::OpCode::kSMin                 : return GLSLstd450SMin;
    case ir::OpCode::kUMin                 : return GLSLstd450UMin;
    case ir::OpCode::kFMax                 : return GLSLstd450NMax;
    case ir::OpCode::kSMax                 : return GLSLstd450SMax;
    case ir::OpCode::kUMax                 : return GLSLstd450UMax;
    case ir::OpCode::kFClamp               : return GLSLstd450NClamp;
    case ir::OpCode::kSClamp               : return GLSLstd450SClamp;
    case ir::OpCode::kUClamp               : return GLSLstd450UClamp;
    case ir::OpCode::kIFindLsb             : return GLSLstd450FindILsb;
    case ir::OpCode::kSFindMsb             : return GLSLstd450FindSMsb;
    case ir::OpCode::kUFindMsb             : return GLSLstd450FindUMsb;
    case ir::OpCode::kConvertF32toPackedF16: return GLSLstd450PackHalf2x16;
    case ir::OpCode::kConvertPackedF16toF32: return GLSLstd450UnpackHalf2x16;
    case ir::OpCode::kInterpolateAtCentroid: return GLSLstd450InterpolateAtCentroid;
    case ir::OpCode::kInterpolateAtSample  : return GLSLstd450InterpolateAtSample;
    case ir::OpCode::kInterpolateAtOffset  : return GLSLstd450InterpolateAtOffset;
    default                                : break;
  }

  assert(false);
  return GLSLstd450Bad;
}

auto getRoundOp(ir::RoundMode mode) -> GLSLstd450 {
  switch (mode) {
    case ir::RoundMode::kZero       : return GLSLstd450Trunc;
    case ir::RoundMode::kNearestEven: return GLSLstd450RoundEven;
    case ir::RoundMode::kNegativeInf: return GLSLstd450Floor;
    case ir::RoundMode::kPositiveInf: return GLSLstd450Ceil;
    case ir::RoundMode::kNone       : break;
  }

  assert(false);
  return GLSLstd450Bad;
}

auto getExtendedIntOp(ir::OpCode opCode) -> spv::Op {
  switch (opCode) {
    case ir::OpCode::kIAddCarry   : return spv::OpIAddCarry;
    case ir::OpCode::kISubBorrow  : return spv::OpISubBorrow;
    case ir::OpCode::kSMulExtended: return spv::OpSMulExtended;
    case ir::OpCode::kUMulExtended: return spv::OpUMulExtended;
    default                       : break;
  }

  assert(false);
  return spv::OpNop;
}

auto getDerivativeOp(ir::DerivativeMode mode, bool isX) -> spv::Op {
  switch (mode) {
    case ir::DerivativeMode::kDefault: return isX ? spv::OpDPdx : spv::OpDPdy;
    case ir::DerivativeMode::kFine   : return isX ? spv::OpDPdxFine : spv::OpDPdyFine;
    case ir::DerivativeMode::kCoarse : return isX ? spv::OpDPdxCoarse : spv::OpDPdyCoarse;
  }

  assert(false);
  return spv::OpNop;
}

auto getConvertOp(ir::OpCode opCode, ir::BasicType dstType, ir::BasicType srcType) -> spv::Op {
  switch (opCode) {
    case ir::OpCode::kCast       : return spv::OpBitcast;
    case ir::OpCode::kConvertFtoF: return spv::OpFConvert;

    case ir::OpCode::kConvertFtoI:
      return dstType.isSignedIntType() ? spv::OpConvertFToS : spv::OpConvertFToU;

    case ir::OpCode::kConvertItoF:
      return srcType.isSignedIntType() ? spv::OpConvertSToF : spv::OpConvertUToF;

    case ir::OpCode::kConvertItoI:
      if (srcType.byteSize() == dstType.byteSize()) {
        return spv::OpBitcast;
      }

      return srcType.isSignedIntType() ? spv::OpSConvert : spv::OpUConvert;

    default: break;
  }

  assert(false);
  return spv::OpNop;
}

} // namespace

void SpirvBuilder::emitConvert(const ir::Op& op) {
  // Everything can be a vector here
  const ir::Op& srcOp = m_builder->getOpForOperand(op, 0U);
  assert(op.getType().isBasicType() && srcOp.getType().isBasicType());

  const ir::BasicType DstType = op.getType().getBaseType(0U);
  const ir::BasicType SrcType = srcOp.getType().getBaseType(0U);

  uint32t             srcId   = getIdForDef(srcOp.getDef());
  spv::Op             opCode  = getConvertOp(op.getOpCode(), DstType, SrcType);

  // Cursed case where we do a zero-extension to a signed type. SPIR-V requires OpUConvert to have
  // an unsigned destination type, so we need to insert a bitcast here.
  if (opCode == spv::OpUConvert && !DstType.isUnsignedIntType()) {
    const uint32t TmpTypeId =
      getIdForType(ir::BasicType(getUnsignedType(DstType.getBaseType()), SrcType.getVectorSize()));
    const uint32t TmpId = allocId();

    pushOp(m_code, spv::OpUConvert, TmpTypeId, TmpId, srcId);

    srcId  = TmpId;
    opCode = spv::OpBitcast;
  }

  const uint32t TypeId = getIdForType(op.getType());
  const uint32t Id     = getIdForDef(op.getDef());

  pushOp(m_code, opCode, TypeId, Id, srcId);

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitDerivative(const ir::Op& op) {
  const auto Mode = op.getOperand(op.getFirstLiteralOperandIndex()).as<ir::DerivativeMode>();

  if (Mode != ir::DerivativeMode::kDefault) {
    enableCapability(spv::CapabilityDerivativeControl);
  }

  const uint32t Id = getIdForDef(op.getDef());

  pushOp(m_code,
         getDerivativeOp(Mode, op.getOpCode() == ir::OpCode::kDerivX),
         getIdForType(op.getType()),
         Id,
         getIdForOperand(op, 0U));

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitCompositeExtract(const ir::Op& op) {
  // Opcode token, result type, result and composite
  constexpr usize kBaseWordCount = 4U;

  const ir::Op&   addressOp      = m_builder->getOpForOperand(op, 1U);
  assert(addressOp.isConstant() && addressOp.getType().isBasicType());

  const uint32t TypeId = getIdForType(op.getType());
  const uint32t Id     = getIdForDef(op.getDef());

  m_code.push_back(
    makeOpcodeToken(spv::OpCompositeExtract, kBaseWordCount + addressOp.getOperandCount()));
  m_code.push_back(TypeId);
  m_code.push_back(Id);
  m_code.push_back(getIdForOperand(op, 0U));

  // Indices are literals
  for (uint32t i = 0U; i < addressOp.getOperandCount(); i++) {
    m_code.push_back(addressOp.getOperand(i).as<uint32t>());
  }

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitCompositeConstruct(const ir::Op& op) {
  assert(op.getType().isVectorType() || op.getType().isStructType());

  const uint32t TypeId = getIdForType(op.getType());
  const uint32t Id     = getIdForDef(op.getDef());

  m_code.push_back(makeOpcodeToken(spv::OpCompositeConstruct, 3U + op.getOperandCount()));
  m_code.push_back(TypeId);
  m_code.push_back(Id);
  pushOperandIds(op);

  emitDebugName(op.getDef(), Id);
}

auto SpirvBuilder::emitExtractComponent(ir::SsaDef vectorDef, uint32t index) -> uint32t {
  const ir::Op& op = m_builder->getOp(vectorDef);
  assert(op.getType().isBasicType() && index < op.getType().getBaseType(0U).getVectorSize());

  if (op.getType().isScalarType()) {
    return getIdForDef(vectorDef);
  }

  const ir::ScalarType Type = op.getType().getBaseType(0U).getBaseType();

  if (op.isConstant()) {
    uint32t operandIndex = index;
    return makeScalarConst(Type, op, operandIndex);
  }

  if (op.getOpCode() == ir::OpCode::kCompositeConstruct) {
    return getIdForOperand(op, index);
  }

  const uint32t Id = allocId();
  pushOp(m_code, spv::OpCompositeExtract, getIdForType(Type), Id, getIdForDef(vectorDef), index);
  return Id;
}

void SpirvBuilder::emitSimpleArithmetic(const ir::Op& op) {
  const uint32t Id = getIdForDef(op.getDef());

  // Emit instruction and operands as they are
  m_code.push_back(makeOpcodeToken(getSimpleOp(op.getOpCode()), 3U + op.getOperandCount()));
  m_code.push_back(getIdForType(op.getType()));
  m_code.push_back(Id);
  pushOperandIds(op);

  emitFpMode(op, Id);
  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitExtendedGlslArithmetic(const ir::Op& op) {
  const uint32t Id = getIdForDef(op.getDef());

  m_code.push_back(makeOpcodeToken(spv::OpExtInst, kExtInstWordCount + op.getOperandCount()));
  m_code.push_back(getIdForType(op.getType()));
  m_code.push_back(Id);
  m_code.push_back(importGlslExt());
  m_code.push_back(static_cast<uint32t>(getGlslOp(op.getOpCode())));
  pushOperandIds(op);

  emitFpMode(op, Id);
  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitExtendedIntArithmetic(const ir::Op& op) {
  const ir::BasicType  ResultType = op.getType().getBaseType(0U);
  const ir::ScalarType ScalarType = ResultType.getBaseType();

  assert(op.getType().isVectorType() && ResultType.getVectorSize() == 2U);

  // Emit actual operation that returns a struct
  const uint32t StructTypeId =
    getIdForType(ir::Type().addStructMember(ScalarType).addStructMember(ScalarType));
  const uint32t StructId = allocId();

  pushOp(m_code,
         getExtendedIntOp(op.getOpCode()),
         StructTypeId,
         StructId,
         getIdForOperand(op, 0U),
         getIdForOperand(op, 1U));

  // Repack result struct as a vector
  const uint32t ScalarTypeId = getIdForType(ScalarType);
  const uint32t LowId        = allocId();
  const uint32t HighId       = allocId();

  pushOp(m_code, spv::OpCompositeExtract, ScalarTypeId, LowId, StructId, 0U);
  pushOp(m_code, spv::OpCompositeExtract, ScalarTypeId, HighId, StructId, 1U);

  const uint32t ResultTypeId = getIdForType(ResultType);
  const uint32t Id           = getIdForDef(op.getDef());

  pushOp(m_code, spv::OpCompositeConstruct, ResultTypeId, Id, LowId, HighId);

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitFRcp(const ir::Op& op) {
  const ir::BasicType Type = op.getType().getBaseType(0U);
  assert(op.getType().isBasicType() && Type.isFloatType());

  // There is no reciprocal, so divide a constant 1 of the same type
  ir::Op constantOp(ir::OpCode::kConstant, op.getType());

  for (uint32t i = 0U; i < Type.getVectorSize(); i++) {
    constantOp.addOperand(ir::makeLiteral(Type.getBaseType(), 1.0F));
  }

  uint32t       operandIndex = 0U;
  const uint32t OneId        = makeBasicConst(Type, constantOp, operandIndex);
  const uint32t Id           = getIdForDef(op.getDef());

  pushOp(m_code, spv::OpFDiv, getIdForType(Type), Id, OneId, getIdForOperand(op, 0U));

  emitFpMode(op, Id, spv::FPFastMathModeAllowRecipMask);
  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitFRound(const ir::Op& op) {
  const uint32t Id = getIdForDef(op.getDef());

  pushOp(m_code,
         spv::OpExtInst,
         getIdForType(op.getType()),
         Id,
         importGlslExt(),
         getRoundOp(op.getOperand(1U).as<ir::RoundMode>()),
         getIdForOperand(op, 0U));

  emitFpMode(op, Id);
  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitInterpolation(const ir::Op& op) {
  enableCapability(spv::CapabilityInterpolationFunction);

  assert(m_builder->getOpForOperand(op, 0U).getOpCode()
         == ir::OpCode::kDclInput
         || m_builder->getOpForOperand(op, 0U).getOpCode()
         == ir::OpCode::kDclInputBuiltIn);

  const uint32t TypeId    = getIdForType(op.getType());
  uint32t       ptrId     = getIdForOperand(op, 0U);

  // If we're addressing a single vector or array component, emit an access chain. The address must
  // be scalar.
  const uint32t AddressId = getIdForOperand(op, 1U);

  if (AddressId != 0U) {
    const uint32t AccessChainId = allocId();

    pushOp(m_code,
           spv::OpInBoundsAccessChain,
           getIdForPtrType(TypeId, spv::StorageClassInput),
           AccessChainId,
           ptrId,
           AddressId);

    ptrId = AccessChainId;
  }

  // The remaining operands follow the variable. The address is not one of them.
  const uint32t Id = getIdForDef(op.getDef());

  m_code.push_back(makeOpcodeToken(spv::OpExtInst, kExtInstWordCount - 1U + op.getOperandCount()));
  m_code.push_back(TypeId);
  m_code.push_back(Id);
  m_code.push_back(importGlslExt());
  m_code.push_back(static_cast<uint32t>(getGlslOp(op.getOpCode())));
  m_code.push_back(ptrId);
  pushOperandIds(op, 2U);

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitFpMode(const ir::Op& op, uint32t id, uint32t mask) {
  if (!op.getType().isBasicType() || !opSupportsFpMode(op.getOpCode())) {
    return;
  }

  const ir::OpFlags DefaultMode = getDefaultFpMode(op);

  // Compare instructions do not use FP hints in our IR, but may in SPIR-V
  ir::OpFlags desiredMode = op.getType().getBaseType(0U).isBoolType() ? DefaultMode : op.getFlags();

  // The notnan, notinf and nosz flags in SPIR-V extend to the operands rather than just the result
  // of the instruction, which does not match our IR. Scan all float operands of the instruction
  // for these flags and AND them together.
  constexpr ir::OpFlags kHints(ir::OpFlag::kNoInf, ir::OpFlag::kNoNan, ir::OpFlag::kNoSz);

  for (uint32t i = 0U; i < op.getFirstLiteralOperandIndex(); i++) {
    const ir::Op& arg = m_builder->getOpForOperand(op, i);

    if (arg && arg.getType().isBasicType() && arg.getType().getBaseType(0U).isFloatType()) {
      desiredMode.clr(kHints & ~arg.getFlags());
    }
  }

  if (m_options.floatControls2) {
    // Fp mode flags in our IR are additive, only emit a decoration if the instruction sets any
    // flags not included in the default
    if (!desiredMode.test(ir::OpFlag::kPrecise)) {
      desiredMode |= DefaultMode;
    }

    const uint32t DesiredFlags = getFpModeFlags(desiredMode) | mask;

    if (DesiredFlags != getFpModeFlags(DefaultMode)) {
      enableCapability(spv::CapabilityFloatControls2);
      pushOp(m_decorations, spv::OpDecorate, id, spv::DecorationFPFastMathMode, DesiredFlags);
    }
  } else if ((DefaultMode | desiredMode).test(ir::OpFlag::kPrecise)) {
    // Enable no-contraction mode for the instruction if necessary
    pushOp(m_decorations, spv::OpDecorate, id, spv::DecorationNoContraction);
  }
}

auto SpirvBuilder::getDefaultFpMode(const ir::Op& op) const -> ir::OpFlags {
  ir::BasicType type = op.getType().getBaseType(0U);

  // The result of a comparison says nothing about the type of its operands
  if (type.isBoolType()) {
    type = m_builder->getOpForOperand(op, 0U).getType().getBaseType(0U);
  }

  switch (type.getBaseType()) {
    case ir::ScalarType::kF16: return m_fp_mode.f16;
    case ir::ScalarType::kF32: return m_fp_mode.f32;
    case ir::ScalarType::kF64: return m_fp_mode.f64;
    default                  : break;
  }

  assert(false);
  return {};
}

} // namespace dxbc_spv::spirv

DAKTLIB_END_NAMESPACE_SWVK
