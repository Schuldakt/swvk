/// @file scalarize.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Splits vector instructions into scalar ones
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <span>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/scalarize.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// Largest number of components of a vector
constexpr usize kMaxComponents = 4U;

/// @returns Whether an instruction has to be scalarized fully, regardless of its operand types
auto needsScalars(OpCode opCode) -> bool {
  switch (opCode) {
    case OpCode::kConvertFtoF:
    case OpCode::kConvertFtoI:
    case OpCode::kConvertItoF:
    case OpCode::kConvertItoI:
    case OpCode::kInterpolateAtCentroid:
    case OpCode::kInterpolateAtSample:
    case OpCode::kInterpolateAtOffset:
    case OpCode::kDerivX:
    case OpCode::kDerivY:
    case OpCode::kFEq:
    case OpCode::kFNe:
    case OpCode::kFLt:
    case OpCode::kFLe:
    case OpCode::kFGt:
    case OpCode::kFGe:
    case OpCode::kFIsNan:
    case OpCode::kIEq:
    case OpCode::kINe:
    case OpCode::kSLt:
    case OpCode::kSLe:
    case OpCode::kSGt:
    case OpCode::kSGe:
    case OpCode::kULt:
    case OpCode::kULe:
    case OpCode::kUGt:
    case OpCode::kUGe:
    case OpCode::kBAnd:
    case OpCode::kBOr:
    case OpCode::kBEq:
    case OpCode::kBNe:
    case OpCode::kBNot:
    case OpCode::kSelect:
    case OpCode::kFSqrt:
    case OpCode::kFRsq:
    case OpCode::kFExp2:
    case OpCode::kFLog2:
    case OpCode::kFLog2Legacy:
    case OpCode::kFSin:
    case OpCode::kFCos:
    case OpCode::kFPow:
    case OpCode::kFPowLegacy:
    case OpCode::kUMSad:
    case OpCode::kUDiv:
    case OpCode::kUMod                 : return true;
    default                            : return false;
  }
}

/// @returns Whether an instruction supports sub-dword vectors if they are enabled
auto supportsSubDwordVectors(OpCode opCode) -> bool {
  switch (opCode) {
    case OpCode::kFAbs:
    case OpCode::kFNeg:
    case OpCode::kFAdd:
    case OpCode::kFSub:
    case OpCode::kFMul:
    case OpCode::kFMad:
    case OpCode::kFDiv:
    case OpCode::kFRcp:
    case OpCode::kFFract:
    case OpCode::kFRound:
    case OpCode::kFMin:
    case OpCode::kFMax:
    case OpCode::kFClamp:
    case OpCode::kFMulLegacy:
    case OpCode::kFMadLegacy:
    case OpCode::kIAnd:
    case OpCode::kIOr:
    case OpCode::kIXor:
    case OpCode::kINot:
    case OpCode::kIBitInsert:
    case OpCode::kUBitExtract:
    case OpCode::kSBitExtract:
    case OpCode::kIShl:
    case OpCode::kSShr:
    case OpCode::kUShr:
    case OpCode::kIBitCount:
    case OpCode::kIBitReverse:
    case OpCode::kIFindLsb:
    case OpCode::kSFindMsb:
    case OpCode::kUFindMsb:
    case OpCode::kIAdd:
    case OpCode::kISub:
    case OpCode::kIAbs:
    case OpCode::kINeg:
    case OpCode::kIMul:
    case OpCode::kSMin:
    case OpCode::kSMax:
    case OpCode::kSClamp:
    case OpCode::kUMin:
    case OpCode::kUMax:
    case OpCode::kUClamp:
    case OpCode::kFSgn       : return true;
    default                  : return false;
  }
}

} // namespace

void ScalarizePass::run() {
  scalarizeVectorOps();

  while (resolveRedundantComposites()) {
  }
}

auto ScalarizePass::resolveRedundantComposites() -> bool {
  auto iter     = m_builder->getCode().first;
  bool feedback = false;

  while (iter != m_builder->end()) {
    if (iter->getOpCode() == OpCode::kCompositeConstruct) {
      const auto [bProgress, Next]  = resolveCompositeConstruct(iter);
      feedback                     |= bProgress;
      iter                          = Next;
    } else if (iter->getOpCode() == OpCode::kCompositeExtract) {
      const auto [bProgress, Next]  = resolveCompositeExtract(iter);
      feedback                     |= bProgress;
      iter                          = Next;
    } else {
      ++iter;
    }
  }

  return feedback;
}

void ScalarizePass::runPass(Builder& builder, const Options& options) {
  ScalarizePass(builder, options).run();
}

auto ScalarizePass::runResolveRedundantCompositesPass(Builder& builder) -> bool {
  return ScalarizePass(builder, Options()).resolveRedundantComposites();
}

void ScalarizePass::scalarizeVectorOps() {
  auto iter = m_builder->getCode().first;

  // Scalarization does not apply to other instructions, or they are allowed to return vectors. In
  // particular, we do not want to scalarize loads and stores.
  while (iter != m_builder->end()) {
    const OpCode Code = iter->getOpCode();

    if (Code == OpCode::kPhi) {
      iter = handlePhi(iter);
    } else if (Code == OpCode::kCast || Code == OpCode::kConsumeAs) {
      iter = handleCastConsume(iter);
    } else if (needsScalars(Code)) {
      iter = handleGenericOp(iter, false);
    } else if (supportsSubDwordVectors(Code)) {
      iter = handleGenericOp(iter, true);
    } else {
      ++iter;
    }
  }
}

auto ScalarizePass::determineVectorSize(ScalarType type) const -> uint32t {
  const uint32t Size = byteSize(type);

  // Booleans have no size and cannot be packed
  if (!m_options.subDwordVectors || Size == 0U) {
    return 1U;
  }

  return dakt::max(1U, static_cast<uint32t>(sizeof(uint32t)) / Size);
}

auto ScalarizePass::extractOperandComponents(SsaDef operand, uint32t first, uint32t count)
  -> SsaDef {
  const Op&       operandOp   = m_builder->getOp(operand);
  const BasicType OperandType = operandOp.getType().getBaseType(0U);
  assert(first + count <= OperandType.getVectorSize());

  // Trivial case
  if (OperandType.isScalar()) {
    return operand;
  }

  const ScalarType Scalar = OperandType.getBaseType();
  const Type       ResultType(Scalar, count);

  if (operandOp.isUndef()) {
    return m_builder->makeUndef(ResultType);
  }

  // Extract requested scalars from the constant. If the source instruction is a composite construct
  // already, reuse the scalar operands directly for performance reasons.
  if (operandOp.isConstant() || operandOp.getOpCode() == OpCode::kCompositeConstruct) {
    if (count == 1U && !operandOp.isConstant()) {
      return operandOp.getOperand(first).as<SsaDef>();
    }

    Op result(operandOp.getOpCode(), ResultType);

    for (uint32t i = 0U; i < count; i++) {
      result.addOperand(operandOp.getOperand(first + i));
    }

    return m_builder->add(dakt::move(result));
  }

  const auto Extract = [this, Scalar, operand](uint32t component) -> SsaDef {
    return m_builder->add(
      Op::makeCompositeExtract(Type(Scalar), operand, m_builder->makeConstant(component)));
  };

  // Simple vector extract if we want a scalar
  if (count == 1U) {
    return Extract(first);
  }

  // Create a new composite from individual components, we should be able
  // to optimize the vector spam away in a subsequent pass.
  Op result(OpCode::kCompositeConstruct, ResultType);

  for (uint32t i = 0U; i < count; i++) {
    result.addOperand(Extract(first + i));
  }

  return m_builder->add(dakt::move(result));
}

auto ScalarizePass::assembleResultVector(dakt::span<const SsaDef> parts) -> SsaDef {
  assert(!parts.empty());

  if (parts.size() == 1U) {
    return parts.front();
  }

  // Assemble vector from individual components. If those components
  // are vectors themselves, flatten them into scalars first.
  Op         result(OpCode::kCompositeConstruct);
  ScalarType scalar = ScalarType::kVoid;

  for (const SsaDef Part : parts) {
    const BasicType PartType = m_builder->getOp(Part).getType().getBaseType(0U);
    scalar                   = PartType.getBaseType();

    for (uint32t i = 0U; i < PartType.getVectorSize(); i++) {
      result.addOperand(extractOperandComponents(Part, i, 1U));
    }
  }

  result.setType(Type(scalar, result.getOperandCount()));
  return m_builder->add(dakt::move(result));
}

auto ScalarizePass::scalarizeOp(Builder::Iterator op, uint32t dstStep, uint32t srcStep)
  -> Builder::Iterator {
  SmallVector<SsaDef, kMaxComponents> result;
  const BasicType                     DstType = op->getType().getBaseType(0U);

  // Insert any new instructions after the original one
  m_builder->setCursor(op->getDef());

  uint32t dstIndex = 0U;
  uint32t srcIndex = 0U;

  while (dstIndex < DstType.getVectorSize()) {
    if (dstIndex + dstStep > DstType.getVectorSize()) {
      const uint32t Divisor  = dakt::min(dstStep, srcStep);

      srcStep               /= Divisor;
      dstStep               /= Divisor;
    }

    Op splitOp(op->getOpCode(), Type(DstType.getBaseType(), dstStep));
    splitOp.setFlags(op->getFlags());

    for (uint32t i = 0U; i < op->getFirstLiteralOperandIndex(); i++) {
      splitOp.addOperand(
        extractOperandComponents(op->getOperand(i).as<SsaDef>(), srcIndex, srcStep));
    }

    for (uint32t i = op->getFirstLiteralOperandIndex(); i < op->getOperandCount(); i++) {
      splitOp.addOperand(op->getOperand(i));
    }

    result.push_back(m_builder->add(dakt::move(splitOp)));

    dstIndex += dstStep;
    srcIndex += srcStep;
  }

  const SsaDef Result = assembleResultVector(result);
  m_builder->rewriteDef(op->getDef(), Result);

  return m_builder->iter(Result);
}

auto ScalarizePass::splitPhi(const Op& op, uint32t first, uint32t count) -> SsaDef {
  constexpr usize kMaxEmbeddedOperands = 64U;

  /// Components that were extracted from each operand
  SmallVector<dakt::pair<SsaDef, SsaDef>, kMaxEmbeddedOperands> operandMap;

  Op phi = Op::makePhi(Type(op.getType().getBaseType(0U).getBaseType(), count));
  phi.setFlags(op.getFlags());

  // Deduplicate phi operands as much as possible
  forEachPhiOperand(op, [&](SsaDef block, SsaDef value) -> void {
    for (const auto& [mapped, components] : operandMap) {
      if (mapped == value) {
        phi.addPhi(block, components);
        return;
      }
    }

    const SsaDef Components = extractPhiOperand(value, first, count);
    operandMap.emplace_back(value, Components);
    phi.addPhi(block, Components);
  });

  // Insert new phi before the existing phi for now
  return m_builder->addBefore(op.getDef(), dakt::move(phi));
}

auto ScalarizePass::extractPhiOperand(SsaDef value, uint32t first, uint32t count) -> SsaDef {
  // If the operand is also a phi, insert extract op after the phi section of the block
  SsaDef       location = value;
  const SsaDef Cursor   = m_builder->setCursor(location);

  while (m_builder->getOp(location).getOpCode() == OpCode::kPhi) {
    m_builder->setCursor(location);
    location = m_builder->getNext(location);
  }

  const SsaDef Components = extractOperandComponents(value, first, count);

  m_builder->setCursor(Cursor);
  return Components;
}

auto ScalarizePass::handlePhi(Builder::Iterator op) -> Builder::Iterator {
  assert(op->getType().isBasicType());

  // Nothing to do if the instruction is scalar already
  const BasicType VectorType = op->getType().getBaseType(0U);

  if (VectorType.isScalar()) {
    return ++op;
  }

  // Decide vector size based on the scalar type. If the vector size
  // of the incoming type already matches, don't do anything.
  uint32t vectorSize = determineVectorSize(VectorType.getBaseType());

  if (VectorType.getVectorSize() == vectorSize) {
    return ++op;
  }

  // Phi is a special case since we cannot insert the composite ops in place, instead we need to
  // extract where the operands are generated and construct after the last phi in the block.
  SmallVector<SsaDef, kMaxComponents> result;
  uint32t                             index = 0U;

  while (index < VectorType.getVectorSize()) {
    if (index + vectorSize > VectorType.getVectorSize()) {
      vectorSize = 1U;
    }

    result.push_back(splitPhi(*op, index, vectorSize));
    index += vectorSize;
  }

  // Find last phi instruction in block and create composite
  for (auto iter = op; iter->getOpCode() == OpCode::kPhi; ++iter) {
    m_builder->setCursor(iter->getDef());
  }

  m_builder->rewriteDef(op->getDef(), assembleResultVector(result));
  return m_builder->iter(result.front());
}

auto ScalarizePass::handleCastConsume(Builder::Iterator op) -> Builder::Iterator {
  assert(op->getType().isBasicType());

  // Cast and ConsumeAs can bit-cast between vectors and scalars as long as the overall bit size of
  // both types matches. If either type is scalar, it is already optimal.
  const BasicType SrcType = m_builder->getOpForOperand(*op, 0U).getType().getBaseType(0U);
  const BasicType DstType = op->getType().getBaseType(0U);

  if (SrcType.isScalar() || DstType.isScalar()) {
    return ++op;
  }

  // When converting two vector types of the same component count,
  // treat the operation as a regular instruction.
  if (SrcType.getVectorSize() == DstType.getVectorSize()) {
    return handleGenericOp(op, true);
  }

  // If we're actually casting between vectors of different component counts,
  // work out how many components to process in one go.
  const uint32t MinCount = dakt::min(SrcType.getVectorSize(), DstType.getVectorSize());
  return scalarizeOp(op, DstType.getVectorSize() / MinCount, SrcType.getVectorSize() / MinCount);
}

auto ScalarizePass::handleGenericOp(Builder::Iterator op, bool vectorizeSubDword)
  -> Builder::Iterator {
  assert(op->getType().isBasicType());

  // Nothing to do if the instruction is scalar already
  const BasicType VectorType = op->getType().getBaseType(0U);

  if (VectorType.isScalar()) {
    return ++op;
  }

  // Decide vector size based on the scalar type. If the vector size
  // of the incoming type already matches, don't do anything.
  const uint32t VectorSize = vectorizeSubDword ? determineVectorSize(VectorType.getBaseType()) : 1U;

  if (VectorType.getVectorSize() == VectorSize) {
    return ++op;
  }

  // Otherwise, split the instruction. We don't need to look at the source operands
  // here since they will all match the component count of the result type.
  return scalarizeOp(op, VectorSize, VectorSize);
}

auto ScalarizePass::resolveCompositeConstruct(Builder::Iterator op) -> Result {
  // Remove unused composite instructions that may already exist
  const auto [bRemoved, Next] = removeIfUnused(*m_builder, op->getDef());

  if (bRemoved) {
    return {true, m_builder->iter(Next)};
  }

  // Check first argument to make a decision. If all operands come from the
  // same source, or the same type of source, we can rewrite the instruction.
  switch (m_builder->getOpForOperand(*op, 0U).getOpCode()) {
    case OpCode::kCompositeExtract: return resolveCompositeConstructFromExtract(op);
    case OpCode::kConstant        : return resolveCompositeConstructFromConstant(op);
    case OpCode::kUndef           : return resolveCompositeConstructFromUndef(op);
    default                       : return {false, ++op};
  }
}

auto ScalarizePass::findRebuiltComposite(const Op& op) const -> SsaDef {
  // We only know for sure that one operand is an extract, check all the others.
  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    if (m_builder->getOpForOperand(op, i).getOpCode() != OpCode::kCompositeExtract) {
      return {};
    }
  }

  // This can obviously only work if the source type is the same
  const Op& base = m_builder->getOpForOperand(m_builder->getOpForOperand(op, 0U), 0U);

  if (!(base.getType() == op.getType())) {
    return {};
  }

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    // Check that the base composite is the same for all operands
    const Op& extractOp = m_builder->getOpForOperand(op, i);

    if (extractOp.getOperand(0U).as<SsaDef>() != base.getDef()) {
      return {};
    }

    // Check that components are in the same order
    const Op& addressOp = m_builder->getOpForOperand(extractOp, 1U);
    assert(addressOp.isConstant());

    if (!addressOp.getType().isScalarType() || addressOp.getOperand(0U).as<uint32t>() != i) {
      return {};
    }
  }

  return base.getDef();
}

auto ScalarizePass::resolveCompositeConstructFromExtract(Builder::Iterator op) -> Result {
  const SsaDef Base = findRebuiltComposite(*op);

  if (!Base) {
    return {false, ++op};
  }

  // We can replace the instruction with the base composite. Remove
  // any composite extract ops that go unused because of this.
  const Op     Removed = *op;
  const SsaDef Next    = m_builder->rewriteDef(op->getDef(), Base);

  for (uint32t i = 0U; i < Removed.getOperandCount(); i++) {
    removeIfUnused(*m_builder, Removed.getOperand(i).as<SsaDef>());
  }

  return {true, m_builder->iter(Next)};
}

auto ScalarizePass::resolveCompositeConstructFromConstant(Builder::Iterator op) -> Result {
  // We can trivially concatenate constant operands
  Op constant(OpCode::kConstant, op->getType());

  for (uint32t i = 0U; i < op->getOperandCount(); i++) {
    const Op& srcOp = m_builder->getOpForOperand(*op, i);

    // Ensure that all operands are constant
    if (!srcOp.isConstant()) {
      return {false, ++op};
    }

    for (uint32t j = 0U; j < srcOp.getOperandCount(); j++) {
      constant.addOperand(srcOp.getOperand(j));
    }
  }

  const SsaDef Constant = m_builder->add(dakt::move(constant));
  return {true, m_builder->iter(m_builder->rewriteDef(op->getDef(), Constant))};
}

auto ScalarizePass::resolveCompositeConstructFromUndef(Builder::Iterator op) -> Result {
  // Ensure that all operands are undef
  for (uint32t i = 0U; i < op->getOperandCount(); i++) {
    if (!m_builder->getOpForOperand(*op, i).isUndef()) {
      return {false, ++op};
    }
  }

  // Rewrite composite instruction as undef
  const SsaDef Undef = m_builder->makeUndef(op->getType());
  return {true, m_builder->iter(m_builder->rewriteDef(op->getDef(), Undef))};
}

auto ScalarizePass::resolveCompositeExtract(Builder::Iterator op) -> Result {
  // Remove unused composite instructions that may already exist
  const auto [bRemoved, Next] = removeIfUnused(*m_builder, op->getDef());

  if (bRemoved) {
    return {true, m_builder->iter(Next)};
  }

  switch (m_builder->getOpForOperand(*op, 0U).getOpCode()) {
    // If the argument is a composite construct instruction, and if the
    // address is scalar, we can forward the scalar component.
    case OpCode::kCompositeConstruct: return resolveCompositeExtractFromConstruct(op);

    // If the argument is a constant, we can simply extract the operand.
    case OpCode::kConstant          : return resolveCompositeExtractFromConstant(op);

    // If the argument is undef, we can create an undef of the sub type.
    case OpCode::kUndef             : return resolveCompositeExtractFromUndef(op);

    default                         : return {false, ++op};
  }
}

auto ScalarizePass::resolveCompositeExtractFromConstruct(Builder::Iterator op) -> Result {
  const Op& addressOp = m_builder->getOpForOperand(*op, 1U);
  assert(addressOp.isConstant());

  // Fetch operand from composite instruction
  const Op&       valueOp = m_builder->getOpForOperand(*op, 0U);
  const auto      Value   = valueOp.getOperand(addressOp.getOperand(0U).as<uint32t>()).as<SsaDef>();
  const BasicType AddressType = addressOp.getType().getBaseType(0U);

  if (AddressType.isScalar()) {
    const SsaDef Next = m_builder->rewriteDef(op->getDef(), Value);

    removeIfUnused(*m_builder, valueOp.getDef());
    return {true, m_builder->iter(Next)};
  }

  // Create new address with the first operand removed
  Op newAddress(OpCode::kConstant,
                Type(AddressType.getBaseType(), AddressType.getVectorSize() - 1U));

  for (uint32t i = 1U; i < AddressType.getVectorSize(); i++) {
    newAddress.addOperand(addressOp.getOperand(i));
  }

  const SsaDef NewAddress = m_builder->add(dakt::move(newAddress));
  m_builder->rewriteOp(op->getDef(), Op::makeCompositeExtract(op->getType(), Value, NewAddress));

  // Re-evaluate instruction that we just added
  removeIfUnused(*m_builder, valueOp.getDef());
  return {true, op};
}

auto ScalarizePass::resolveCompositeExtractFromConstant(Builder::Iterator op) -> Result {
  const Op& addressOp = m_builder->getOpForOperand(*op, 1U);
  assert(addressOp.isConstant());

  const Op&  valueOp        = m_builder->getOpForOperand(*op, 0U);
  const auto Index          = addressOp.getOperand(0U).as<uint32t>();

  // Compute index and number of scalar operands we need to extract
  uint32t       scalarIndex = 0U;
  const uint32t ScalarCount = op->getType().computeFlattenedScalarCount();

  for (uint32t i = 0U; i < Index; i++) {
    scalarIndex += valueOp.getType().getSubType(i).computeFlattenedScalarCount();
  }

  // Assemble new constant op
  Op constant(OpCode::kConstant, op->getType());

  for (uint32t i = 0U; i < ScalarCount; i++) {
    constant.addOperand(valueOp.getOperand(scalarIndex + i));
  }

  const SsaDef Constant = m_builder->add(dakt::move(constant));
  return {true, m_builder->iter(m_builder->rewriteDef(op->getDef(), Constant))};
}

auto ScalarizePass::resolveCompositeExtractFromUndef(Builder::Iterator op) -> Result {
  const SsaDef Undef = m_builder->makeUndef(op->getType());
  return {true, m_builder->iter(m_builder->rewriteDef(op->getDef(), Undef))};
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
