/// @file cse.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Eliminates common subexpressions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <functional>
#include <tuple>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/cse.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/util/hash.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

auto isLoopHeader(const Op& op) -> bool {
  return op.getOperand(op.getFirstLiteralOperandIndex()).as<Construct>()
         == Construct::kStructuredLoop;
}

auto getVectorSize(const Op& op) -> uint32t {
  return op.getType().getBaseType(0U).getVectorSize();
}

/// @returns Whether the indices of an address are known: a scalar, or a vector whose components can
///          be read from its operands
auto hasKnownIndices(const Op& address) -> bool {
  return !address.isUndef()
         && (address.isConstant()
             || !address.getType().isVectorType()
             || address.getOpCode()
             == OpCode::kCompositeConstruct);
}

/// @returns One index of an address: a literal if the address is a constant, otherwise a definition
auto getIndex(const Op& address, uint32t index) -> Operand {
  return address.isConstant() || address.getType().isVectorType() ? address.getOperand(index)
                                                                  : Operand(address.getDef());
}

} // namespace

CsePass::CsePass(Builder& builder, const Options& options)
    : m_builder(&builder)
    , m_options(options)
    , m_dom(builder) {
}

auto CsePass::run() -> bool {
  const bool bDuplicates = resolveDuplicateInstructions();
  const bool bLoads      = m_options.resolveOverlappingLoads && resolveOverlappingLoads();
  return bDuplicates || bLoads;
}

auto CsePass::runPass(Builder& builder, const Options& options) -> bool {
  return CsePass(builder, options).run();
}

auto CsePass::resolveDuplicateInstructions() -> bool {
  OpSet                ops;
  dakt::vector<SsaDef> blocks;

  bool                 progress = false;
  auto                 iter     = m_builder->getCode().first;

  while (iter != m_builder->end()) {
    const OpClass Class = classifyOp(*iter);

    if (Class == OpClass::kHasSideEffects) {
      m_function_is_pure = false;
    } else if (Class == OpClass::kCanDeduplicate) {
      if (const SsaDef Replacement = findReplacement(ops, *iter)) {
        iter     = m_builder->iter(m_builder->rewriteDef(iter->getDef(), Replacement));
        progress = true;
        continue;
      }

      ops.insert(*iter);
    } else if (iter->getOpCode() == OpCode::kLabel) {
      blocks.push_back(iter->getDef());
    }

    trackFunction(*iter);
    ++iter;
  }

  for (const SsaDef Block : blocks) {
    resolveDuplicatePhis(Block);
  }

  return progress;
}

auto CsePass::findReplacement(const OpSet& ops, const Op& op) -> SsaDef {
  const bool bIsTrivial    = isTrivialOp(op);
  const auto [First, Last] = ops.equal_range(op);

  for (auto iter = First; iter != Last; ++iter) {
    const SsaDef Def = iter->getDef();

    if (m_dom.defDominates(Def, op.getDef())) {
      return Def;
    }

    // If this is a trivial instruction and there is a common block dominating both instructions,
    // relocate it to that block
    if (!bIsTrivial) {
      continue;
    }

    if (const SsaDef Block = findRelocationBlock(op, Def)) {
      m_dom.setBlockForDef(Def, Block);
      m_builder->reorderBefore(m_dom.getBlockTerminator(Block), Def, Def);
      return Def;
    }
  }

  return {};
}

auto CsePass::findRelocationBlock(const Op& op, SsaDef otherDef) const -> SsaDef {
  const SsaDef Block = m_dom.getClosestCommonDominator(m_dom.getBlockForDef(otherDef),
                                                       m_dom.getBlockForDef(op.getDef()));

  // If the new block post-dominates a loop header but not the corresponding merge block, i.e. if
  // the instruction is located inside a loop but before the loop exit, move it out of the loop to
  // avoid code gen issues
  for (SsaDef loop = Block; loop; loop = m_dom.getImmediateDominator(loop)) {
    const Op& label = m_builder->getOp(loop);

    if (isLoopHeader(label)
        && m_dom.postDominates(Block, loop)
        && !m_dom.postDominates(Block, label.getOperand(0U).as<SsaDef>())) {
      return operandsDominate(op, loop) ? m_dom.getImmediateDominator(loop) : SsaDef();
    }
  }

  return Block;
}

auto CsePass::operandsDominate(const Op& op, SsaDef def) const -> bool {
  for (uint32t i = 0U; i < op.getFirstLiteralOperandIndex(); i++) {
    if (!m_dom.defDominates(op.getOperand(i).as<SsaDef>(), def)) {
      return false;
    }
  }

  return true;
}

void CsePass::trackFunction(const Op& op) {
  if (op.getOpCode() == OpCode::kFunction) {
    m_function_is_pure = true;
    m_function_def     = op.getDef();
  } else if (op.getOpCode() == OpCode::kFunctionEnd) {
    if (m_function_is_pure) {
      m_pure_functions.insert(m_function_def);
    }

    m_function_def = SsaDef();
  }
}

void CsePass::resolveDuplicatePhis(SsaDef block) {
  SsaDef phi = m_builder->getNext(block);

  while (m_builder->getOp(phi).getOpCode() == OpCode::kPhi) {
    SsaDef other = m_builder->getNext(block);

    while (other != phi && !m_builder->getOp(phi).isEquivalent(m_builder->getOp(other))) {
      other = m_builder->getNext(other);
    }

    phi = other != phi ? m_builder->rewriteDef(phi, other) : m_builder->getNext(phi);
  }
}

auto CsePass::resolveOverlappingLoads() -> bool {
  SmallVector<dakt::pair<SsaDef, ResourceKind>, kMaxEmbeddedLoads> descriptors;

  for (const Op& decl : m_builder->getDeclarations()) {
    if (decl.getOpCode() != OpCode::kDclSrv) {
      continue;
    }

    const auto Kind = decl.getOperand(4U).as<ResourceKind>();

    if (resourceIsTyped(Kind)) {
      continue;
    }

    for (const Op& use : m_builder->getUses(decl.getDef())) {
      if (use.getOpCode() == OpCode::kDescriptorLoad) {
        descriptors.emplace_back(use.getDef(), Kind);
      }
    }
  }

  bool progress = false;

  for (const auto& [descriptor, kind] : descriptors) {
    progress |= resolveOverlappingLoads(kind, descriptor);
  }

  return progress;
}

auto CsePass::resolveOverlappingLoads(ResourceKind kind, SsaDef descriptor) -> bool {
  SmallVector<SsaDef, kMaxEmbeddedLoads> loads;

  for (const Op& use : m_builder->getUses(descriptor)) {
    if (use.getOpCode() == OpCode::kBufferLoad) {
      loads.push_back(use.getDef());
    }
  }

  dakt::ranges::sort(loads,
                     [this](SsaDef a, SsaDef b) -> bool { return m_dom.defDominates(a, b); });

  bool progress = false;

  for (usize i = 0U; i < loads.size(); i++) {
    for (usize j = i + 1U; j < loads.size(); j++) {
      const Op& a = m_builder->getOp(loads[i]);
      const Op& b = m_builder->getOp(loads[j]);

      if (!a || !b || !loadsOverlap(a, b) || !m_dom.defDominates(a.getDef(), b.getDef())) {
        continue;
      }

      dakt::tie(loads[i], loads[j]) = resolveLoads(kind, a, b);
      progress                      = true;
    }
  }

  return progress;
}

auto CsePass::OpHash::operator()(const Op& op) const noexcept -> usize {
  usize hash = dakt::to_underlying(op.getOpCode());
  hash       = util::hashCombine(hash, op.getFlags().raw());
  hash       = util::hashCombine(hash, dakt::hash<Type>()(op.getType()));

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    hash = util::hashCombine(hash, op.getOperand(i).as<uint64t>());
  }

  return hash;
}

auto CsePass::resolveLoads(ResourceKind kind, const Op& a, const Op& b) -> LoadPair {
  const SsaDef A = a.getDef();
  const SsaDef B = b.getDef();

  // Classic CSE case, can still happen here
  if (a.getType() == b.getType()) {
    m_builder->rewriteDef(B, A);
    return {A, SsaDef()};
  }

  if (kind == ResourceKind::kBufferStructured) {
    return resolveLoadsStructured(a, b);
  }

  // Fully scalarize raw loads, duplicates can be eliminated later
  assert(kind == ResourceKind::kBufferRaw);

  const bool bScalarizedA = scalarizeRawLoad(A);
  const bool bScalarizedB = scalarizeRawLoad(B);
  return {bScalarizedA ? SsaDef() : A, bScalarizedB ? SsaDef() : B};
}

auto CsePass::scalarizeRawLoad(SsaDef load) -> bool {
  const Op&       loadOp     = m_builder->getOp(load);
  const BasicType LoadType   = loadOp.getType().getBaseType(0U);
  const auto      ScalarType = LoadType.getBaseType();

  if (LoadType.isScalar()) {
    return false;
  }

  const SsaDef    Block       = m_dom.getBlockForDef(load);
  const auto      Descriptor  = loadOp.getOperand(0U).as<SsaDef>();
  const auto      BaseAddress = loadOp.getOperand(1U).as<SsaDef>();
  const BasicType AddressType = m_builder->getOp(BaseAddress).getType().getBaseType(0U);

  Op              compositeOp(OpCode::kCompositeConstruct, Type(LoadType));

  for (uint32t i = 0U; i < LoadType.getVectorSize(); i++) {
    SsaDef address = BaseAddress;

    if (i != 0U) {
      address = m_builder->addBefore(load,
                                     Op::makeIAdd(Type(AddressType),
                                                  BaseAddress,
                                                  makeTypedConstant(*m_builder, AddressType, i)));
      m_dom.setBlockForDef(address, Block);
    }

    const SsaDef Scalar = m_builder->addBefore(
      load,
      Op::makeBufferLoad(Type(ScalarType), Descriptor, address, byteSize(ScalarType))
        .setFlags(loadOp.getFlags()));
    m_dom.setBlockForDef(Scalar, Block);

    compositeOp.addOperand(Scalar);
  }

  m_builder->rewriteOp(load, dakt::move(compositeOp));
  return true;
}

auto CsePass::resolveLoadsStructured(const Op& a, const Op& b) -> LoadPair {
  const uint32t CountA   = getVectorSize(m_builder->getOpForOperand(a, 1U));
  const uint32t CountB   = getVectorSize(m_builder->getOpForOperand(b, 1U));

  // Replace small load with large load and extract composites as necessary. Should be safe due to
  // per-element robustness. Note that we can in some cases load vectors from a scalar array, so we
  // actually need to check the load type size here.
  const bool   bIsSmallA = a.getType().byteSize() < b.getType().byteSize();
  const SsaDef SmallLoad = bIsSmallA ? a.getDef() : b.getDef();
  const SsaDef LargeLoad = bIsSmallA ? b.getDef() : a.getDef();

  const Type   SmallType = m_builder->getOp(SmallLoad).getType();
  const SsaDef Block     = m_dom.getBlockForDef(SmallLoad);

  // We can duplicate the address op because they can only possibly differ in constant IDs. There
  // won't be any dominance issues.
  auto address           = m_builder->getOp(LargeLoad).getOperand(1U).as<SsaDef>();

  if (!m_dom.defDominates(address, SmallLoad)) {
    address = m_builder->addBefore(SmallLoad, m_builder->getOp(address));
    m_dom.setBlockForDef(address, Block);
  }

  Op newLoadOp = m_builder->getOp(LargeLoad);
  newLoadOp.setOperand(1U, address);

  const SsaDef NewLoad = m_builder->addBefore(SmallLoad, dakt::move(newLoadOp));
  m_dom.setBlockForDef(NewLoad, Block);

  if (CountA != CountB) {
    const SsaDef Index =
      makeExtractIndex(SmallLoad, dakt::min(CountA, CountB), dakt::max(CountA, CountB));
    m_builder->rewriteOp(SmallLoad, Op::makeCompositeExtract(SmallType, NewLoad, Index));
  } else if (SmallType.isVectorType()) {
    // Need to assemble the small vector type from the larger one
    Op compositeOp(OpCode::kCompositeConstruct, SmallType);

    for (uint32t i = 0U; i < SmallType.getBaseType(0U).getVectorSize(); i++) {
      const SsaDef Scalar = m_builder->addBefore(
        SmallLoad,
        Op::makeCompositeExtract(SmallType.getSubType(i), NewLoad, m_builder->makeConstant(i)));
      m_dom.setBlockForDef(Scalar, Block);

      compositeOp.addOperand(Scalar);
    }

    m_builder->rewriteOp(SmallLoad, dakt::move(compositeOp));
  } else {
    assert(SmallType.isScalarType());
    m_builder->rewriteOp(SmallLoad,
                         Op::makeCompositeExtract(SmallType, NewLoad, m_builder->makeConstant(0)));
  }

  return bIsSmallA ? LoadPair(SsaDef(), LargeLoad) : LoadPair(LargeLoad, SsaDef());
}

auto CsePass::makeExtractIndex(SsaDef smallLoad, uint32t first, uint32t count) -> SsaDef {
  const Op& address = m_builder->getOpForOperand(smallLoad, 1U);
  Op        index(OpCode::kConstant, Type(ScalarType::kU32, count - first));

  assert(address.isConstant() || address.getOpCode() == OpCode::kCompositeConstruct);

  for (uint32t i = first; i < count; i++) {
    const Operand Literal = address.isConstant()
                              ? address.getOperand(i)
                              : m_builder->getOpForOperand(address, i).getOperand(0U);
    index.addOperand(Literal.as<uint32t>());
  }

  return m_builder->add(dakt::move(index));
}

auto CsePass::loadsOverlap(const Op& a, const Op& b) const -> bool {
  assert(a.getOpCode() == OpCode::kBufferLoad && b.getOpCode() == OpCode::kBufferLoad);

  // Descriptors must obviously be the same
  if (a.getOperand(0U) != b.getOperand(0U)) {
    return false;
  }

  // If the address is identical, the only thing that can differ is the load type for raw buffer
  // loads, in which case they obviously overlap.
  const Op& addressA = m_builder->getOpForOperand(a, 1U);
  const Op& addressB = m_builder->getOpForOperand(b, 1U);

  if (addressA.getDef() == addressB.getDef()) {
    return true;
  }

  // Assume constants are fully folded
  if (addressA.isConstant()
      != addressB.isConstant()
      || !hasKnownIndices(addressA)
      || !hasKnownIndices(addressB)) {
    return false;
  }

  // We can now simply compare the indices, which are either both definitions or both literals
  const uint32t CountA = getVectorSize(addressA);
  const uint32t CountB = getVectorSize(addressB);

  for (uint32t i = 0U; i < dakt::min(CountA, CountB); i++) {
    if (getIndex(addressA, i) != getIndex(addressB, i)) {
      return false;
    }
  }

  if (addressA.isConstant()) {
    return true;
  }

  // We can only promote partial loads if the last indices are all constant
  const Op& longAddress = CountA > CountB ? addressA : addressB;

  for (uint32t i = dakt::min(CountA, CountB); i < dakt::max(CountA, CountB); i++) {
    if (!m_builder->getOpForOperand(longAddress, i).isConstant()) {
      return false;
    }
  }

  return true;
}

auto CsePass::classifyOp(const Op& op) const -> OpClass {
  switch (op.getOpCode()) {
    case OpCode::kConvertFtoF:
    case OpCode::kConvertFtoI:
    case OpCode::kConvertItoF:
    case OpCode::kConvertItoI:
    case OpCode::kConvertF32toPackedF16:
    case OpCode::kConvertPackedF16toF32:
    case OpCode::kCast:
    case OpCode::kConsumeAs:
    case OpCode::kCompositeExtract:
    case OpCode::kCompositeConstruct:
    case OpCode::kCheckSparseAccess:
    case OpCode::kParamLoad:
    case OpCode::kPushDataLoad:
    case OpCode::kInputTargetLoad:
    case OpCode::kInputLoad:
    case OpCode::kDescriptorLoad:
    case OpCode::kBufferQuerySize:
    case OpCode::kImageQuerySize:
    case OpCode::kImageQueryMips:
    case OpCode::kImageQuerySamples:
    case OpCode::kImageSample:
    case OpCode::kImageGather:
    case OpCode::kImageComputeLod:
    case OpCode::kConstantLoad:
    case OpCode::kPointer:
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
    case OpCode::kFAbs:
    case OpCode::kFNeg:
    case OpCode::kFAdd:
    case OpCode::kFSub:
    case OpCode::kFMul:
    case OpCode::kFMulLegacy:
    case OpCode::kFMad:
    case OpCode::kFMadLegacy:
    case OpCode::kFDiv:
    case OpCode::kFRcp:
    case OpCode::kFSqrt:
    case OpCode::kFRsq:
    case OpCode::kFExp2:
    case OpCode::kFLog2:
    case OpCode::kFLog2Legacy:
    case OpCode::kFFract:
    case OpCode::kFRound:
    case OpCode::kFMin:
    case OpCode::kFMax:
    case OpCode::kFDot:
    case OpCode::kFDotLegacy:
    case OpCode::kFDotAdd:
    case OpCode::kFDotAddLegacy:
    case OpCode::kFClamp:
    case OpCode::kFSin:
    case OpCode::kFCos:
    case OpCode::kFPow:
    case OpCode::kFPowLegacy:
    case OpCode::kFSgn:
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
    case OpCode::kIAddCarry:
    case OpCode::kISub:
    case OpCode::kISubBorrow:
    case OpCode::kIAbs:
    case OpCode::kINeg:
    case OpCode::kIMul:
    case OpCode::kSMulExtended:
    case OpCode::kUMulExtended:
    case OpCode::kUDiv:
    case OpCode::kUMod:
    case OpCode::kSMin:
    case OpCode::kSMax:
    case OpCode::kSClamp:
    case OpCode::kUMin:
    case OpCode::kUMax:
    case OpCode::kUClamp:
    case OpCode::kUMSad:
    case OpCode::kEvalIsSame           : return OpClass::kCanDeduplicate;

    case OpCode::kBufferLoad:
    case OpCode::kImageLoad:
      // Eliminate redundant loads if the resource is read-only
      return m_builder->getOpForOperand(op, 0U).getType() != ScalarType::kUav
               ? OpClass::kCanDeduplicate
               : OpClass::kHasSideEffects;

    case OpCode::kFunctionCall:
      return m_pure_functions.contains(op.getOperand(0U).as<SsaDef>()) ? OpClass::kCanDeduplicate
                                                                       : OpClass::kHasSideEffects;

    // Phi needs special treatment due to forward references
    case OpCode::kPhi:

    // Control flow and function declarations
    case OpCode::kFunction:
    case OpCode::kFunctionEnd:
    case OpCode::kLabel:
    case OpCode::kBranch:
    case OpCode::kBranchConditional:
    case OpCode::kSwitch:
    case OpCode::kUnreachable:
    case OpCode::kReturn:

    // Optimization barrier
    case OpCode::kDrain:
      return OpClass::kOther;

      // Instructions with observable side effects
    case OpCode::kBarrier:
    case OpCode::kScratchLoad:
    case OpCode::kScratchStore:
    case OpCode::kLdsLoad:
    case OpCode::kLdsStore:
    case OpCode::kOutputLoad:
    case OpCode::kOutputStore:
    case OpCode::kBufferStore:
    case OpCode::kMemoryLoad:
    case OpCode::kMemoryStore:
    case OpCode::kLdsAtomic:
    case OpCode::kBufferAtomic:
    case OpCode::kImageAtomic:
    case OpCode::kCounterAtomic:
    case OpCode::kMemoryAtomic:
    case OpCode::kImageStore:
    case OpCode::kEmitVertex:
    case OpCode::kEmitPrimitive:
    case OpCode::kDemote:
    case OpCode::kRovScopedLockBegin:
    case OpCode::kRovScopedLockEnd  : return OpClass::kHasSideEffects;

    default                         : break;
  }

  // Declarations, or an instruction that must be lowered by now
  assert(false);
  return OpClass::kOther;
}

auto CsePass::isTrivialOp(const Op& op) const -> bool {
  switch (op.getOpCode()) {
    case OpCode::kDescriptorLoad    : return m_options.relocateDescriptorLoad;

    case OpCode::kCast              :
    case OpCode::kCompositeConstruct:
    case OpCode::kCompositeExtract  :
    case OpCode::kInputLoad         :
    case OpCode::kPushDataLoad      : return true;

    default                         : return false;
  }
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
