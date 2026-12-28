/// @file scratch.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Optimizes and bound-checks scratch arrays
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/function.hxx>
#include <dxbc-spirv/ir/passes/scratch.hxx>
#include <dxbc-spirv/ir/passes/ssa.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// Largest number of components of a vector
constexpr usize kMaxComponents     = 4U;

/// Number of array elements that the store mask of a constant buffer copy covers
constexpr uint32t kMaxSparseSize   = 32U;

/// Component of an LDS load that returns a scalar
constexpr uint32t kScalarComponent = dakt::numeric_limits<uint32t>::max();

using Scalars                      = SmallVector<SsaDef, kMaxComponents>;

/// @returns Whether a type is a one-dimensional array of scalars or vectors
auto isFlatArray(const Type& type) -> bool {
  return type.isArrayType() && type.getSubType(0U).isBasicType();
}

/// @returns Size of the array dimension that a component of an index vector refers to
auto indexedArraySize(const Type& type, uint32t component) -> uint32t {
  return type.getArraySize(type.getArrayDimensions() - component - 1U);
}

/// @returns Number of components of an index vector that are array indices
auto countArrayIndices(const Type& type, BasicType indexType) -> uint32t {
  return dakt::min(type.getArrayDimensions(), indexType.getVectorSize());
}

/// @returns Whether an index is a constant that is in bounds
auto isInBoundsConstant(const Type& type, const Op& indexOp) -> bool {
  const uint32t Dimensions = countArrayIndices(type, indexOp.getType().getBaseType(0U));

  for (uint32t i = 0U; i < Dimensions; i++) {
    if (!indexOp.isConstant() || indexOp.getOperand(i).as<uint32t>() >= indexedArraySize(type, i)) {
      return false;
    }
  }

  return true;
}

} // namespace

auto CleanupScratchPass::propagateCbvScratchCopies() -> bool {
  bool feedback = false;

  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() != OpCode::kDclScratch) {
      continue;
    }

    if (m_options.resolveCbvCopy) {
      feedback |= promoteScratchCbvCopy(op.getDef());
    }

    if (m_options.resolveLdsCopy) {
      feedback |= promoteScratchLdsCopy(op.getDef());
    }
  }

  if (feedback) {
    FunctionCleanupPass::runResolveSharedTempPass(*m_builder);
    SsaConstructionPass::runPass(*m_builder);
  }

  return feedback;
}

auto CleanupScratchPass::promoteConstantScratchToConstantArray() -> bool {
  bool feedback = false;

  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() == OpCode::kDclScratch) {
      feedback |= promoteScratchToConstant(op.getDef());
    }
  }

  return feedback;
}

auto CleanupScratchPass::unpackArrays() -> bool {
  bool feedback = false;

  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() == OpCode::kDclScratch || op.isConstant()) {
      feedback |= tryUnpackArray(op.getDef());
    }
  }

  if (feedback) {
    FunctionCleanupPass::runResolveSharedTempPass(*m_builder);
    SsaConstructionPass::runPass(*m_builder);
  }

  return feedback;
}

auto CleanupScratchPass::enableBoundChecking() -> bool {
  if (!m_options.enableBoundChecking) {
    return false;
  }

  bool feedback = false;
  auto iter     = m_builder->begin();

  while (iter != m_builder->getDeclarations().last) {
    if (iter->getOpCode() == OpCode::kDclScratch) {
      feedback |= boundCheckScratchArray(iter->getDef());
    } else if (iter->isConstant()
               && iter->getType().isArrayType()
               && boundCheckConstantArray(iter->getDef())) {
      iter     = rewriteBoundCheckedConstant(*iter);
      feedback = true;
      continue;
    }

    ++iter;
  }

  return feedback;
}

auto CleanupScratchPass::runPass(Builder& builder, const Options& options) -> bool {
  CleanupScratchPass instance(builder, options);

  bool               feedback  = instance.propagateCbvScratchCopies();
  feedback                    |= instance.promoteConstantScratchToConstantArray();
  feedback                    |= instance.unpackArrays();
  feedback                    |= instance.enableBoundChecking();

  return feedback;
}

auto CleanupScratchPass::gatherAccesses(SsaDef def) const -> Accesses {
  Accesses accesses;

  for (const Op& use : m_builder->getUses(def)) {
    if (use.getOpCode() == OpCode::kScratchLoad) {
      accesses.loads.push_back(use.getDef());
    } else if (use.getOpCode() == OpCode::kScratchStore) {
      accesses.stores.push_back(use.getDef());
    }
  }

  return accesses;
}

auto CleanupScratchPass::storesDominateLoads(const Accesses& accesses) const -> bool {
  if (accesses.loads.empty() || accesses.stores.empty()) {
    return true;
  }

  const DominanceGraph Dominance(*m_builder);

  return dakt::ranges::all_of(accesses.stores, [&](SsaDef store) -> bool {
    return dakt::ranges::all_of(
      accesses.loads, [&](SsaDef load) -> bool { return Dominance.defDominates(store, load); });
  });
}

auto CleanupScratchPass::promoteScratchToConstant(SsaDef def) -> bool {
  const Type ArrayType = m_builder->getOp(def).getType();

  if (!ArrayType.isArrayType()) {
    return false;
  }

  // Check whether all stores are constant and dominate all loads
  const Accesses Uses            = gatherAccesses(def);

  const bool     bConstantStores = dakt::ranges::all_of(Uses.stores, [this](SsaDef store) -> bool {
    return m_builder->getOpForOperand(store, 1U).isConstant()
           && m_builder->getOpForOperand(store, 2U).isConstant();
  });

  if (!bConstantStores || !storesDominateLoads(Uses)) {
    return false;
  }

  // Build constant op to replace scratch array with
  Op constant = buildConstantFromStores(ArrayType, Uses.stores);

  if (!constant) {
    return false;
  }

  Op debugName;

  for (const Op& use : m_builder->getUses(def)) {
    if (use.getOpCode() == OpCode::kDebugName) {
      debugName = use;
    }
  }

  // Remove stores after we have verified that there are no overlapping stores
  for (const SsaDef Store : Uses.stores) {
    m_builder->remove(Store);
  }

  // Rewrite all scratch loads as constant loads
  const SsaDef Constant = m_builder->add(dakt::move(constant));

  for (const SsaDef Load : Uses.loads) {
    const Op& loadOp = m_builder->getOp(Load);

    Op        newLoad =
      Op::makeConstantLoad(loadOp.getType(), Constant, loadOp.getOperand(1U).as<SsaDef>());
    newLoad.setFlags(loadOp.getFlags());
    m_builder->rewriteOp(Load, dakt::move(newLoad));
  }

  if (debugName) {
    debugName.setOperand(0U, Constant);
    m_builder->add(dakt::move(debugName));
  }

  return true;
}

auto CleanupScratchPass::buildConstantFromStores(const Type&              type,
                                                 dakt::span<const SsaDef> stores) const -> Op {
  Op constant(OpCode::kConstant, OpFlags(), type, type.computeFlattenedScalarCount());

  dakt::vector<bool> written(constant.getOperandCount());

  for (const SsaDef Store : stores) {
    const Op& index   = m_builder->getOpForOperand(Store, 1U);
    const Op& value   = m_builder->getOpForOperand(Store, 2U);

    // Compute scalar index based on index into scratch type
    uint32t baseIndex = 0U;
    Type    subType   = type;

    for (uint32t i = 0U; i < index.getType().getBaseType(0U).getVectorSize(); i++) {
      const auto Component  = index.getOperand(i).as<uint32t>();
      baseIndex            += subType.computeScalarIndex(Component);
      subType               = subType.getSubType(Component);
    }

    // Copy operands from store value
    const uint32t Count = value.getType().computeFlattenedScalarCount();

    for (uint32t i = 0U; i < Count && baseIndex + i < constant.getOperandCount(); i++) {
      if (written[baseIndex + i]) {
        return {};
      }

      constant.setOperand(baseIndex + i, value.getOperand(i));
      written[baseIndex + i] = true;
    }
  }

  return constant;
}

auto CleanupScratchPass::promoteScratchCbvCopy(SsaDef def) -> bool {
  // Scratch type must be a flat array of scalars or vectors
  const Type& type = m_builder->getOp(def).getType();

  if (!isFlatArray(type)) {
    return false;
  }

  const uint32t  ComponentCount = type.getBaseType(0U).getVectorSize();
  const Accesses Uses           = gatherAccesses(def);

  // Gather info about scratch stores. The stored value must be a buffer load
  // from a constant buffer with incrementing indices and matching components,
  // so that we can directly promote scratch loads to constant buffer loads.
  CbvInfoList storeInfos;
  CbvCopy     copy;

  if (!gatherCbvStores(Uses.stores, ComponentCount, storeInfos, copy.storeMask)) {
    return false;
  }

  // Ensure that we can express scratch loads as buffer loads
  // by simply offsetting the index and component
  if (storeInfos.empty() || storeInfos.size() % dakt::max(ComponentCount, 1U) != 0U) {
    return false;
  }

  if (copy.storeMask != 0U) {
    copy.baseIndex = static_cast<uint32t>(dakt::countr_zero(copy.storeMask));
  }

  if (copy.baseIndex >= storeInfos.size()) {
    return false;
  }

  copy.base = storeInfos[copy.baseIndex];

  // Once we know that we can map each scratch store to a
  // cbv load, verify that all stores dominate all loads
  if (!isContiguousCbvCopy(storeInfos, ComponentCount, copy) || !storesDominateLoads(Uses)) {
    return false;
  }

  // Replace all loads with a call to the helper function,
  // and extract the correct vector component as necessary.
  const SsaDef Function = emitScratchCbvFunction(def, copy);

  for (const SsaDef Load : Uses.loads) {
    rewriteLoadToCbvCall(Load, Function, copy.base.cbvOffset);
  }

  for (const SsaDef Store : Uses.stores) {
    m_builder->remove(Store);
  }

  return true;
}

auto CleanupScratchPass::gatherCbvStores(dakt::span<const SsaDef> stores,
                                         uint32t                  componentCount,
                                         CbvInfoList&             storeInfos,
                                         uint32t&                 storeMask) -> bool {
  for (const SsaDef Store : stores) {
    // Exit early if any store does not match our pattern
    const Op& index = m_builder->getOpForOperand(Store, 1U);

    if (!index.isConstant()) {
      return false;
    }

    // The second operand is null if the array has scalar elements
    const auto ArrayIndex     = index.getOperand(0U).as<uint32t>();
    const auto ComponentIndex = index.getOperand(1U).as<uint32t>();

    if (ArrayIndex < kMaxSparseSize) {
      storeMask |= 1U << ArrayIndex;
    }

    assert(ComponentIndex < componentCount);
    const usize StoreIndex = (usize{ArrayIndex} * componentCount) + ComponentIndex;

    if (StoreIndex >= storeInfos.size()) {
      storeInfos.resize(StoreIndex + 1U);
    }

    // Multiple stores to the same location?
    CbvInfo& storeInfo = storeInfos[StoreIndex];

    if (storeInfo.cbv) {
      return false;
    }

    // Figure out CBV info for the current store. If we can't
    // map it to a CBV access at all, exit.
    storeInfo = getCbvCopyMapping(m_builder->getOpForOperand(Store, 2U));

    if (!storeInfo.cbv) {
      return false;
    }
  }

  return true;
}

auto CleanupScratchPass::isContiguousCbvCopy(const CbvInfoList& storeInfos,
                                             uint32t            componentCount,
                                             const CbvCopy&     copy) const -> bool {
  for (uint32t i = 0U; i < storeInfos.size(); i++) {
    const uint32t ArrayIndex = i / componentCount;
    const uint32t Component  = i % componentCount;

    // Elements that are never written do not matter
    if (copy.storeMask
        != 0U
        && ArrayIndex
        < kMaxSparseSize
        && (copy.storeMask & (1U << ArrayIndex))
        == 0U) {
      continue;
    }

    const CbvInfo& store = storeInfos[i];

    if (store.cbv
        != copy.base.cbv
        || store.cbvIndex
        != copy.base.cbvIndex
        || store.cbvComponent
        != copy.base.cbvComponent
        + Component
        || !hasConstantIndexOffset(
          copy.base.cbvOffset, store.cbvOffset, ArrayIndex - copy.baseIndex)) {
      return false;
    }
  }

  return true;
}

void CleanupScratchPass::rewriteLoadToCbvCall(SsaDef load, SsaDef function, SsaDef cbvOffset) {
  const Op&  loadOp      = m_builder->getOp(load);
  const Op&  indexOp     = m_builder->getOpForOperand(loadOp, 1U);
  const auto ScratchType = m_builder->getOpForOperand(loadOp, 0U).getType().getBaseType(0U);

  SsaDef     index       = indexOp.getDef();
  SsaDef     element;

  if (indexOp.getType().isVectorType()) {
    const auto Extract = [&](uint32t i) -> SsaDef {
      return m_builder->addBefore(load,
                                  Op::makeCompositeExtract(Type(ScalarType::kU32),
                                                           indexOp.getDef(),
                                                           m_builder->makeConstant(i)));
    };

    index   = Extract(0U);
    element = Extract(1U);
  }

  const BasicType CallType = m_builder->getOp(function).getType().getBaseType(0U);
  Op              result   = Op::makeFunctionCall(Type(CallType), function);
  result.addParam(cbvOffset).addParam(index);

  // Might need to extract a scalar component?
  if (element) {
    const SsaDef Call = m_builder->addBefore(load, dakt::move(result));
    result            = Op::makeCompositeExtract(Type(CallType.getBaseType()), Call, element);
  }

  // Loads of unknown type simply get the type of the function
  if (loadOp.getType() == result.getType()) {
    const bool   bScalar = result.getType().isScalarType();
    const SsaDef Value   = m_builder->addBefore(load, dakt::move(result));

    if (bScalar) {
      result = Op::makeConsumeAs(loadOp.getType(), Value);
    } else {
      const BasicType LoadType = loadOp.getType().getBaseType(0U);
      result                   = Op(OpCode::kCompositeConstruct, loadOp.getType());

      for (uint32t i = 0U; i < LoadType.getVectorSize(); i++) {
        const SsaDef Scalar = m_builder->addBefore(
          load,
          Op::makeCompositeExtract(
            Type(ScratchType.getBaseType()), Value, m_builder->makeConstant(i)));
        result.addOperand(
          m_builder->addBefore(load, Op::makeConsumeAs(Type(LoadType.getBaseType()), Scalar)));
      }
    }
  }

  m_builder->rewriteOp(load, dakt::move(result));
}

auto CleanupScratchPass::getCbvCopyMapping(const Op& op) -> CbvInfo {
  // Ignore consume ops since they only mess around with the type. If we extract from
  // a vector, add the extracted component index to the base component index.
  const Op* pLoad     = &op;
  uint32t   component = 0U;

  while (
    pLoad->getOpCode() == OpCode::kConsumeAs || pLoad->getOpCode() == OpCode::kCompositeExtract) {
    if (pLoad->getOpCode() == OpCode::kCompositeExtract) {
      component += m_builder->getOpForOperand(*pLoad, 1U).getOperand(0U).as<uint32t>();
    }

    pLoad = &m_builder->getOpForOperand(*pLoad, 0U);
  }

  if (pLoad->getOpCode() != OpCode::kBufferLoad) {
    return {};
  }

  // Operand must be a CBV
  const Op& descriptor = m_builder->getOpForOperand(*pLoad, 0U);

  if (!(descriptor.getType() == ScalarType::kCbv)) {
    return {};
  }

  // CBV must be an array of scalars or vectors so we can index properly
  const Op& cbv = m_builder->getOpForOperand(descriptor, 0U);
  assert(cbv.getOpCode() == OpCode::kDclCbv);

  if (!isFlatArray(cbv.getType())) {
    return {};
  }

  const Op& cbvOffset = m_builder->getOpForOperand(*pLoad, 1U);

  CbvInfo   result    = {
   .cbv          = cbv.getDef(),
   .cbvIndex     = descriptor.getOperand(1U).as<SsaDef>(),
   .cbvOffset    = cbvOffset.getDef(),
   .cbvComponent = component,
  };

  if (cbvOffset.getType().isScalarType()) {
    return result;
  }

  if (cbvOffset.isConstant()) {
    result.cbvOffset     = m_builder->makeConstant(cbvOffset.getOperand(0U).as<uint32t>());
    result.cbvComponent += cbvOffset.getOperand(1U).as<uint32t>();
    return result;
  }

  if (cbvOffset.getOpCode() == OpCode::kCompositeConstruct) {
    result.cbvOffset     = cbvOffset.getOperand(0U).as<SsaDef>();
    result.cbvComponent += m_builder->getOpForOperand(cbvOffset, 1U).getOperand(0U).as<uint32t>();
    return result;
  }

  return {};
}

auto CleanupScratchPass::hasConstantIndexOffset(SsaDef  baseIndex,
                                                SsaDef  index,
                                                uint32t offset) const -> bool {
  const auto [BaseRelative, BaseAbsolute] = extractBaseAndOffset(m_builder->getOp(baseIndex));
  const auto [TestRelative, TestAbsolute] = extractBaseAndOffset(m_builder->getOp(index));

  return (TestRelative == baseIndex && TestAbsolute == offset)
         || (TestRelative == BaseRelative && TestAbsolute == BaseAbsolute + offset);
}

auto CleanupScratchPass::extractBaseAndOffset(const Op& op) const -> dakt::pair<SsaDef, uint64t> {
  assert(op.getType().isScalarType());

  if (op.isConstant()) {
    return {SsaDef(), op.getOperand(0U).as<uint64t>()};
  }

  // As upstream, this looks at the first operand twice and never at the second one. A sum is
  // therefore never taken apart correctly: with a constant first, it counts as twice that constant.
  // Copies from a dynamically indexed range of a constant buffer are usually not detected.
  if (op.getOpCode() == OpCode::kIAdd) {
    const auto [Base, Offset] = extractBaseAndOffset(m_builder->getOpForOperand(op, 0U));

    if (!Base) {
      return {Base, Offset + Offset};
    }
  }

  return {op.getDef(), 0U};
}

auto CleanupScratchPass::emitScratchCbvFunction(SsaDef def, const CbvCopy& copy) -> SsaDef {
  const Type ArrayType  = m_builder->getOp(def).getType();
  BasicType  resultType = ArrayType.getBaseType(0U);

  if (resultType.isUnknownType()) {
    resultType = BasicType(ScalarType::kU32, resultType.getVectorSize());
  }

  // Build helper function to perform re-mapped CBV loads
  const Type   IndexType(ScalarType::kU32);
  const SsaDef Ref       = m_builder->getCode().first->getDef();

  const SsaDef ParamBase = m_builder->add(Op::makeDclParam(IndexType));
  m_builder->add(Op::makeDebugName(ParamBase, "base"));

  const SsaDef ParamIndex = m_builder->add(Op::makeDclParam(IndexType));
  m_builder->add(Op::makeDebugName(ParamIndex, "index"));

  const SsaDef Function = m_builder->addBefore(
    Ref, Op::makeFunction(Type(resultType)).addParam(ParamBase).addParam(ParamIndex));
  m_builder->add(Op::makeDebugName(Function, getScratchCbvFunctionName(def)));

  m_builder->setCursor(Function);
  m_builder->add(Op::makeLabel());

  const SsaDef Base          = m_builder->add(Op::makeParamLoad(IndexType, Function, ParamBase));
  const SsaDef Index         = m_builder->add(Op::makeParamLoad(IndexType, Function, ParamIndex));
  const SsaDef InBounds      = emitScratchCbvBoundCheck(ArrayType, copy, Index);

  // Load CBV descriptor and compute actual offset
  const BasicType CbvType    = m_builder->getOp(copy.base.cbv).getType().getBaseType(0U);
  const SsaDef    Descriptor = m_builder->add(
    Op::makeDescriptorLoad(Type(ScalarType::kCbv), copy.base.cbv, copy.base.cbvIndex));

  SsaDef address = m_builder->add(Op::makeIAdd(IndexType, Base, Index));

  if (copy.baseIndex != 0U) {
    address =
      m_builder->add(Op::makeISub(IndexType, address, m_builder->makeConstant(copy.baseIndex)));
  }

  const SsaDef Vector =
    m_builder->add(Op::makeBufferLoad(Type(CbvType), Descriptor, address, CbvType.byteAlignment()));

  // Convert and check each scalar separately, then assemble vector as necesssary
  const Type ResultScalar(resultType.getBaseType());
  Op         composite(OpCode::kCompositeConstruct, Type(resultType));

  for (uint32t i = 0U; i < resultType.getVectorSize(); i++) {
    SsaDef scalar = m_builder->add(Op::makeCompositeExtract(
      Type(CbvType.getBaseType()), Vector, m_builder->makeConstant(copy.base.cbvComponent + i)));

    if (CbvType.getBaseType() != resultType.getBaseType()) {
      scalar = m_builder->add(Op::makeConsumeAs(ResultScalar, scalar));
    }

    composite.addOperand(m_builder->add(
      Op::makeSelect(ResultScalar, InBounds, scalar, m_builder->makeConstantZero(ResultScalar))));
  }

  const SsaDef Result = resultType.isScalar() ? composite.getOperand(0U).as<SsaDef>()
                                              : m_builder->add(dakt::move(composite));

  m_builder->add(Op::makeReturn(Type(resultType), Result));
  m_builder->add(Op::makeFunctionEnd());
  return Function;
}

auto CleanupScratchPass::emitScratchCbvBoundCheck(const Type&    type,
                                                  const CbvCopy& copy,
                                                  SsaDef         index) -> SsaDef {
  const Type    BoolType(ScalarType::kBool);
  const uint32t ArraySize = type.getArraySize(0U);

  // Bound-check against array size or sparse index map as necessary
  SsaDef inBounds         = m_builder->makeConstant(true);

  if (m_options.enableBoundChecking) {
    const SsaDef Size  = m_builder->makeConstant(ArraySize);
    const SsaDef Check = m_builder->add(Op::makeULt(BoolType, index, Size));
    inBounds           = m_builder->add(Op::makeBAnd(BoolType, inBounds, Check));
  }

  // The store mask is sparse if it does not start with a one for each array element
  if (dakt::cmp_less(dakt::countr_one(copy.storeMask), ArraySize)) {
    const SsaDef One  = m_builder->makeConstant(1U);
    const SsaDef Mask = m_builder->makeConstant(copy.storeMask);
    const SsaDef Bit =
      m_builder->add(Op::makeUBitExtract(Type(ScalarType::kU32), Mask, index, One));
    const SsaDef Zero  = m_builder->makeConstant(0U);
    const SsaDef Check = m_builder->add(Op::makeINe(BoolType, Zero, Bit));
    inBounds           = m_builder->add(Op::makeBAnd(BoolType, inBounds, Check));
  }

  return inBounds;
}

auto CleanupScratchPass::getScratchCbvFunctionName(SsaDef def) const -> dakt::string {
  dakt::string name = "scratch";

  for (const Op& use : m_builder->getUses(def)) {
    if (use.getOpCode() == OpCode::kDebugName) {
      name = use.getLiteralString(use.getFirstLiteralOperandIndex());
      break;
    }
  }

  return "load_" + name + "_cbv";
}

auto CleanupScratchPass::promoteScratchLdsCopy(SsaDef def) -> bool {
  // If the scratch array is a perfect copy of an LDS variable, i.e. if all
  // store indices match exactly and if all elements are written, and if
  // no stores to the LDS variable happen at the same time as scratch loads,
  // we can optimize the scratch array away and use LDS loads directly.
  const Op& scratch = m_builder->getOp(def);

  if (!isFlatArray(scratch.getType())) {
    return false;
  }

  const Accesses Uses = gatherAccesses(def);

  LdsCopy        copy;
  copy.scalars.resize(scratch.getType().computeFlattenedScalarCount());

  for (const SsaDef Store : Uses.stores) {
    if (!gatherLdsStore(scratch, m_builder->getOp(Store), copy)) {
      return false;
    }
  }

  if (Uses.loads.empty()
      || Uses.stores.empty()
      || !isUniformLdsCopy(scratch, copy)
      || !storesDominateLoads(Uses)) {
    return false;
  }

  // Determine version number for each LDS load involved in the array
  const SsaDef Version  = trackLdsVersion(m_builder->getOpForOperand(scratch, 0U), copy.lds);
  Op           isSameOp = Op::makeEvalIsSame(Type(ScalarType::kBool));

  for (const LdsScalar& scalar : copy.scalars) {
    if (scalar.load) {
      isSameOp.addOperand(
        m_builder->addBefore(scalar.load, Op::makeTmpLoad(Type(ScalarType::kU64), Version)));
    }
  }

  for (const SsaDef Load : Uses.loads) {
    rewriteScratchLoadToLds(Load, copy, isSameOp, Version);
  }

  return true;
}

auto CleanupScratchPass::gatherLdsStore(const Op& scratch, const Op& store, LdsCopy& copy) const
  -> bool {
  // Stores must use a constant index
  const Op& index = m_builder->getOpForOperand(store, 1U);
  const Op& value = m_builder->getOpForOperand(store, 2U);

  if (!index.isConstant() || value.getOpCode() != OpCode::kLdsLoad) {
    return false;
  }

  // LDS loads must use a constant index
  const Op& ldsVar   = m_builder->getOpForOperand(value, 0U);
  const Op& ldsIndex = m_builder->getOpForOperand(value, 1U);

  if ((copy.lds && copy.lds != ldsVar.getDef()) || !ldsIndex.isConstant()) {
    return false;
  }

  // Array index must be identical. We'll check that the
  // individual scalar indices match up properly later.
  if (ldsIndex.getOperand(0U) != index.getOperand(0U)) {
    return false;
  }

  // LDS type must be a scalar or vector array as well,
  // but allow multi-dimensional arrays here.
  if (!ldsVar.getType().isArrayType() || ldsVar.getType().getStructMemberCount() > 1U) {
    return false;
  }

  copy.lds                  = ldsVar.getDef();

  // Write back LDS load for each scalar store
  Type          type        = scratch.getType();
  uint32t       scalarIndex = 0U;
  const uint32t ScalarCount = value.getType().computeFlattenedScalarCount();

  for (uint32t i = 0U; i < index.getOperandCount(); i++) {
    const auto Member  = index.getOperand(i).as<uint32t>();
    scalarIndex       += type.computeScalarIndex(Member);
    type               = type.getSubType(Member);
  }

  if (scalarIndex + ScalarCount > copy.scalars.size()) {
    return false;
  }

  for (uint32t i = 0U; i < ScalarCount; i++) {
    copy.scalars[scalarIndex + i] = {.load      = value.getDef(),
                                     .component = ScalarCount > 1U ? i : kScalarComponent};
  }

  return true;
}

auto CleanupScratchPass::isUniformLdsCopy(const Op& scratch, const LdsCopy& copy) const -> bool {
  const uint32t ScalarCount = scratch.getType().getSubType(0U).computeFlattenedScalarCount();

  // Verify that scalar components from LDS loads aren't swizzled weirdly
  for (uint32t i = ScalarCount; i < copy.scalars.size(); i++) {
    if (!hasSameInnerIndex(copy.scalars[i % ScalarCount], copy.scalars[i])) {
      return false;
    }
  }

  return true;
}

auto CleanupScratchPass::hasSameInnerIndex(const LdsScalar& a, const LdsScalar& b) const -> bool {
  // Loads for this scalar must either be both null or both non-null
  if (!a.load != !b.load || a.component != b.component) {
    return false;
  }

  if (!a.load) {
    return true;
  }

  // If loads are non-null, indexing except for the array index must match
  const Op& indexA = m_builder->getOpForOperand(a.load, 1U);
  const Op& indexB = m_builder->getOpForOperand(b.load, 1U);
  assert(indexA.isConstant() && indexB.isConstant());

  if (indexA.getOperandCount() != indexB.getOperandCount()) {
    return false;
  }

  for (uint32t i = 1U; i < indexA.getOperandCount(); i++) {
    if (indexA.getOperand(i) != indexB.getOperand(i)) {
      return false;
    }
  }

  return true;
}

auto CleanupScratchPass::trackLdsVersion(const Op& entryPoint, SsaDef lds) -> SsaDef {
  // We can only move LDS loads if there is no risk of LDS stores happening
  // between the original load and the scratch load. This is very difficult
  // to prove by just looking at control flow, so just use the SSA algorithm
  // and a temporary counter variable.
  //
  // Crucially, we also need to version workgroup memory barriers since we
  // must not move loads past a barrier if that may cause later stores to
  // interfere.
  const Type   VersionType(ScalarType::kU64);
  const SsaDef Version = m_builder->add(Op::makeDclTmp(VersionType, entryPoint.getDef()));

  for (uint32t i = 0U; i < entryPoint.getFirstLiteralOperandIndex(); i++) {
    const SsaDef Label = m_builder->getNext(entryPoint.getOperand(i).as<SsaDef>());
    assert(m_builder->getOp(Label).getOpCode() == OpCode::kLabel);

    m_builder->addAfter(Label, Op::makeTmpStore(Version, m_builder->makeConstant(uint64t{0U})));
  }

  DefList versionBumps;

  for (const Op& op : m_builder->getCode()) {
    const bool bWritesLds =
      (op.getOpCode() == OpCode::kLdsStore || op.getOpCode() == OpCode::kLdsAtomic)
      && op.getOperand(0U).as<SsaDef>()
      == lds;
    const bool bBarrier = op.getOpCode()
                          == OpCode::kBarrier
                          && op.getOperand(2U).as<MemoryTypeFlags>().test(MemoryType::kLds);

    if (bWritesLds || bBarrier) {
      versionBumps.push_back(op.getDef());
    }
  }

  for (const SsaDef Bump : versionBumps) {
    const SsaDef One = m_builder->makeConstant(uint64t{1U});
    const SsaDef Old = m_builder->addBefore(Bump, Op::makeTmpLoad(VersionType, Version));
    const SsaDef New = m_builder->addBefore(Bump, Op::makeIAdd(VersionType, Old, One));
    m_builder->addBefore(Bump, Op::makeTmpStore(Version, New));
  }

  return Version;
}

void CleanupScratchPass::rewriteScratchLoadToLds(SsaDef         load,
                                                 const LdsCopy& copy,
                                                 const Op&      isSameOp,
                                                 SsaDef         version) {
  const Op&  loadOp  = m_builder->getOp(load);
  const Op&  scratch = m_builder->getOpForOperand(loadOp, 0U);
  const Op&  indexOp = m_builder->getOpForOperand(loadOp, 1U);
  const Type BoolType(ScalarType::kBool);
  assert(loadOp.getType().isBasicType());

  LdsLoadInfo info;

  // Insert compile-time check that LDS hasn't been modified
  Op unchanged(isSameOp);
  unchanged.addOperand(
    m_builder->addBefore(load, Op::makeTmpLoad(Type(ScalarType::kU64), version)));
  info.unchanged         = m_builder->addBefore(load, dakt::move(unchanged));

  // Need to fully scalarize here since the load types may not match
  const IndexInfo Index  = extractConstantIndex(indexOp);
  info.baseAddress       = Index.indexDef ? Index.indexDef : m_builder->makeConstant(Index.index);

  // Scratch returns 0 for out-of-bounds loads, so just to be safe,
  // bound-check the array index and replace with 0 as necessary.
  const SsaDef ArraySize = m_builder->makeConstant(scratch.getType().getArraySize(0U));
  info.inBounds = m_builder->addBefore(load, Op::makeULt(BoolType, info.baseAddress, ArraySize));

  // Iterate over components and emit LDS loads
  const BasicType LoadType = loadOp.getType().getBaseType(0U);
  Op              result(OpCode::kCompositeConstruct, loadOp.getType());

  for (uint32t i = 0U; i < LoadType.getVectorSize(); i++) {
    result.addOperand(emitLdsLoad(load, copy, Index.component + i, info, LoadType.getBaseType()));
  }

  // Assemble composite as necessary
  const SsaDef Result = LoadType.isScalar() ? result.getOperand(0U).as<SsaDef>()
                                            : m_builder->addBefore(load, dakt::move(result));

  m_builder->rewriteDef(load, Result);
}

auto CleanupScratchPass::emitLdsLoad(SsaDef             load,
                                     const LdsCopy&     copy,
                                     uint32t            component,
                                     const LdsLoadInfo& info,
                                     ScalarType         type) -> SsaDef {
  const Type       LoadType(type);
  const LdsScalar& scalar = copy.scalars[component];

  if (!scalar.load) {
    return m_builder->makeUndef(LoadType);
  }

  const Op& ldsIndex = m_builder->getOpForOperand(scalar.load, 1U);
  assert(ldsIndex.isConstant());

  Op addressOp = Op::makeCompositeConstruct(Type(), info.baseAddress);

  for (uint32t i = 1U; i < ldsIndex.getOperandCount(); i++) {
    addressOp.addOperand(m_builder->makeConstant(ldsIndex.getOperand(i).as<uint32t>()));
  }

  if (scalar.component != kScalarComponent) {
    addressOp.addOperand(m_builder->makeConstant(scalar.component));
  }

  SsaDef address = info.baseAddress;

  if (addressOp.getOperandCount() > 1U) {
    addressOp.setType(Type(ScalarType::kU32, addressOp.getOperandCount()));
    address = m_builder->addBefore(load, dakt::move(addressOp));
  }

  // Emit LDS load
  const SsaDef LdsLoad = m_builder->addBefore(load, Op::makeLdsLoad(LoadType, copy.lds, address));
  const SsaDef CheckedLoad = m_builder->addBefore(
    load, Op::makeSelect(LoadType, info.inBounds, LdsLoad, m_builder->makeConstantZero(LoadType)));

  // Emit fallback scratch load. As upstream, this does not address the
  // component, so it is not valid for arrays of vectors.
  const auto   Scratch = m_builder->getOp(load).getOperand(0U).as<SsaDef>();
  const SsaDef ScratchLoad =
    m_builder->addBefore(load, Op::makeScratchLoad(LoadType, Scratch, info.baseAddress));

  // Pick either LDS or scratch load
  return m_builder->addBefore(load,
                              Op::makeSelect(LoadType, info.unchanged, CheckedLoad, ScratchLoad));
}

auto CleanupScratchPass::tryUnpackArray(SsaDef def) -> bool {
  const Op& arrayOp = m_builder->getOp(def);

  if (!arrayOp.getType().isArrayType()
      || arrayOp.getType().getArraySize(0U)
      > determineMaxUnpackedSize(arrayOp)) {
    return false;
  }

  // Need to skip if any accesses are in different functions,
  // since temporaries simply won't work in that case.
  if (!m_functions_for_def.getMaxValidDef()) {
    determineFunctionForDefs();
  }

  return isAccessedInOneFunction(def) && unpackArray(def);
}

auto CleanupScratchPass::determineMaxUnpackedSize(const Op& arrayOp) const -> uint32t {
  constexpr auto kLoads         = dakt::to_array({OpCode::kScratchLoad, OpCode::kConstantLoad});
  constexpr auto kStores        = dakt::to_array({OpCode::kScratchStore});

  const bool     bDynamicLoads  = !allIndicesConstant(arrayOp.getDef(), kLoads);
  const bool     bDynamicStores = !allIndicesConstant(arrayOp.getDef(), kStores);

  if (!bDynamicLoads && !bDynamicStores) {
    return m_options.unpackConstantIndexedArrays ? dakt::numeric_limits<uint32t>::max() : 0U;
  }

  if (!m_options.unpackSmallArrays) {
    return 0U;
  }

  if (arrayOp.isConstant()) {
    return m_options.maxUnpackedConstantArraySize;
  }

  return bDynamicStores ? m_options.maxUnpackedDynamicStoreArraySize
                        : m_options.maxUnpackedDynamicLoadArraySize;
}

void CleanupScratchPass::determineFunctionForDefs() {
  m_functions_for_def.ensure(m_builder->getMaxValidDef());

  SsaDef function;

  for (const Op& op : m_builder->getCode()) {
    if (op.getOpCode() == OpCode::kFunction) {
      function = op.getDef();
    }

    m_functions_for_def.at(op.getDef()) = function;

    if (op.getOpCode() == OpCode::kFunctionEnd) {
      function = SsaDef();
    }
  }
}

auto CleanupScratchPass::isAccessedInOneFunction(SsaDef def) const -> bool {
  SsaDef accessFunction;

  for (const Op& use : m_builder->getUses(def)) {
    if (use.getOpCode() != OpCode::kScratchLoad && use.getOpCode() != OpCode::kScratchStore) {
      continue;
    }

    const SsaDef Function = m_functions_for_def.at(use.getDef());

    if (!accessFunction) {
      accessFunction = Function;
    }

    if (accessFunction != Function) {
      return false;
    }
  }

  return true;
}

auto CleanupScratchPass::unpackArray(SsaDef def) -> bool {
  const Op& arrayOp = m_builder->getOp(def);

  // For simplicity, only accept scalar or vector arrays
  if (!isFlatArray(arrayOp.getType())) {
    return false;
  }

  const BasicType BaseType = arrayOp.getType().getBaseType(0U);
  DefList         temps;

  if (!arrayOp.isConstant()) {
    temps.resize(usize{arrayOp.getType().getArraySize(0U)} * BaseType.getVectorSize());

    for (SsaDef& temp : temps) {
      temp = m_builder->add(
        Op::makeDclTmp(Type(BaseType.getBaseType()), arrayOp.getOperand(0U).as<SsaDef>()));
    }
  }

  // Replace constant index loads and stores with a load or store using the
  // temporary corresponding to the constant index and component. If the index
  // is dynamic, emit a chain of selects.
  DefList uses;
  m_builder->getUses(def, uses);

  for (const SsaDef Use : uses) {
    const Op& useOp = m_builder->getOp(Use);

    switch (useOp.getOpCode()) {
      case OpCode::kConstantLoad: rewriteConstantLoadToSelect(useOp); break;
      case OpCode::kScratchLoad : rewriteScratchLoadToTemp(useOp, temps); break;
      case OpCode::kScratchStore: rewriteScratchStoreToTemp(useOp, temps); break;
      default                   : break;
    }
  }

  return true;
}

void CleanupScratchPass::rewriteConstantLoadToSelect(const Op& loadOp) {
  const Op&       constantOp  = m_builder->getOpForOperand(loadOp, 0U);
  const IndexInfo Index       = extractConstantIndex(m_builder->getOpForOperand(loadOp, 1U));
  const uint32t   ScalarCount = loadOp.getType().computeFlattenedScalarCount();

  if (!Index.indexDef) {
    const uint32t First =
      (constantOp.getType().getSubType(0U).computeFlattenedScalarCount() * Index.index)
      + Index.component;

    Op constant(OpCode::kConstant, loadOp.getType());

    for (uint32t i = 0U; i < ScalarCount; i++) {
      constant.addOperand(constantOp.getOperand(First + i));
    }

    m_builder->rewriteDef(loadOp.getDef(), m_builder->add(dakt::move(constant)));
    return;
  }

  Op composite(OpCode::kCompositeConstruct, loadOp.getType());

  for (uint32t i = 0U; i < ScalarCount; i++) {
    composite.addOperand(emitConstantSelect(loadOp, Index, i));
  }

  // Assemble vector as necessary
  if (ScalarCount > 1U) {
    m_builder->rewriteOp(loadOp.getDef(), dakt::move(composite));
  } else {
    m_builder->rewriteDef(loadOp.getDef(), composite.getOperand(0U).as<SsaDef>());
  }
}

auto CleanupScratchPass::emitConstantSelect(const Op&        loadOp,
                                            const IndexInfo& index,
                                            uint32t          component) -> SsaDef {
  constexpr usize kMaxEmbeddedRanges = 64U;

  const Op&       constantOp         = m_builder->getOpForOperand(loadOp, 0U);
  const uint32t   Stride = constantOp.getType().getSubType(0U).computeFlattenedScalarCount();

  // Gather possible values and indices. This resolves some common
  // patterns where fxc will emit a constant matrix as icb.
  SmallVector<EqualRange, kMaxEmbeddedRanges> ranges;
  bool                                        zeroCase = !loadOp.getFlags().test(OpFlag::kInBounds);

  for (uint32t i = 0U; i < constantOp.getType().computeTopLevelMemberCount(); i++) {
    const auto Value =
      constantOp.getOperand((Stride * i) + index.component + component).as<uint64t>();

    // Assume zero as a "default" value
    if (Value == 0U) {
      zeroCase = true;
      continue;
    }

    const auto Range = dakt::ranges::find_if(ranges, [Value, i](const EqualRange& range) -> bool {
      return range.value == Value && range.index + range.count == i;
    });

    if (Range != ranges.end()) {
      Range->count++;
    } else {
      ranges.push_back({.value = Value, .index = i, .count = 1U});
    }
  }

  // Sort by value. This is mostly done to batch identical values,
  // so that subsequent passes can optimize further.
  dakt::ranges::sort(ranges, [](const EqualRange& a, const EqualRange& b) -> bool {
    return a.value != b.value ? a.value < b.value : a.index < b.index;
  });

  // If necessary, emit zero operand
  const SsaDef Ref = loadOp.getDef();
  const Type   ElementType(loadOp.getType().resolveFlattenedType(component));
  const Type   BoolType(ScalarType::kBool);

  SsaDef       scalar = zeroCase ? m_builder->makeConstantZero(ElementType) : SsaDef();

  // For all non-zero operands, emit a select op with an index range
  for (const EqualRange& range : ranges) {
    const SsaDef Value =
      m_builder->add(Op(OpCode::kConstant, ElementType).addOperand(Operand(range.value)));

    if (!scalar) {
      scalar = Value;
      continue;
    }

    // Upstream creates both checks as arguments of one call, which the compiler evaluates from
    // right to left
    SsaDef upper;

    if (range.count > 1U) {
      const SsaDef End = m_builder->makeConstant(range.index + range.count);
      upper            = m_builder->addBefore(Ref, Op::makeULt(BoolType, index.indexDef, End));
    }

    const SsaDef First = m_builder->makeConstant(range.index);
    SsaDef       cond;

    if (upper) {
      const SsaDef Lower = m_builder->addBefore(Ref, Op::makeUGe(BoolType, index.indexDef, First));
      cond               = m_builder->addBefore(Ref, Op::makeBAnd(BoolType, Lower, upper));
    } else {
      cond = m_builder->addBefore(Ref, Op::makeIEq(BoolType, index.indexDef, First));
    }

    scalar = m_builder->addBefore(Ref, Op::makeSelect(ElementType, cond, Value, scalar));
  }

  return scalar;
}

void CleanupScratchPass::rewriteScratchLoadToTemp(const Op&                loadOp,
                                                  dakt::span<const SsaDef> temps) {
  assert(loadOp.getType().isBasicType());

  const SsaDef    Ref         = loadOp.getDef();
  const Type&     scratchType = m_builder->getOpForOperand(loadOp, 0U).getType();
  const uint32t   Stride      = scratchType.getBaseType(0U).getVectorSize();
  const BasicType ValueType   = loadOp.getType().getBaseType(0U);
  const Type      ElementType(ValueType.getBaseType());
  const IndexInfo Index = extractConstantIndex(m_builder->getOpForOperand(loadOp, 1U));

  const auto      Load  = [&](uint32t arrayIndex, uint32t component) -> SsaDef {
    const usize TempIndex = (usize{arrayIndex} * Stride) + Index.component + component;
    assert(TempIndex < temps.size());

    return m_builder->addBefore(Ref, Op::makeTmpLoad(ElementType, temps[TempIndex]));
  };

  Scalars scalars(ValueType.getVectorSize());

  if (!Index.indexDef) {
    // Emit single load for each vector component
    for (uint32t c = 0U; c < scalars.size(); c++) {
      scalars[c] = Load(Index.index, c);
    }
  } else {
    // Start with a zero constant in case of an out-of-bound index
    if (m_options.enableBoundChecking && !loadOp.getFlags().test(OpFlag::kInBounds)) {
      dakt::ranges::fill(scalars, m_builder->makeConstantZero(ElementType));
    }

    for (uint32t a = 0U; a < scratchType.getArraySize(0U); a++) {
      const SsaDef Condition = m_builder->addBefore(
        Ref, Op::makeIEq(Type(ScalarType::kBool), Index.indexDef, m_builder->makeConstant(a)));

      for (uint32t c = 0U; c < scalars.size(); c++) {
        const SsaDef Value = Load(a, c);
        scalars[c] =
          scalars[c]
            ? m_builder->addBefore(Ref, Op::makeSelect(ElementType, Condition, Value, scalars[c]))
            : Value;
      }
    }
  }

  // Assemble vector as necessary
  if (ValueType.isScalar()) {
    m_builder->rewriteDef(Ref, scalars.front());
    return;
  }

  Op composite(OpCode::kCompositeConstruct, Type(ValueType));

  for (const SsaDef Scalar : scalars) {
    composite.addOperand(Scalar);
  }

  m_builder->rewriteOp(Ref, dakt::move(composite));
}

void CleanupScratchPass::rewriteScratchStoreToTemp(const Op&                storeOp,
                                                   dakt::span<const SsaDef> temps) {
  const SsaDef    Ref         = storeOp.getDef();
  const Type&     scratchType = m_builder->getOpForOperand(storeOp, 0U).getType();
  const uint32t   Stride      = scratchType.getBaseType(0U).getVectorSize();
  const Type      ElementType(scratchType.getBaseType(0U).getBaseType());
  const Op&       valueOp = m_builder->getOpForOperand(storeOp, 2U);
  const IndexInfo Index   = extractConstantIndex(m_builder->getOpForOperand(storeOp, 1U));
  assert(valueOp.getType().isBasicType());

  const auto Temp = [&](uint32t arrayIndex, uint32t component) -> SsaDef {
    const usize TempIndex = (usize{arrayIndex} * Stride) + Index.component + component;
    assert(TempIndex < temps.size());

    return temps[TempIndex];
  };

  // Extract scalars from value vector as necessary
  Scalars scalars(valueOp.getType().getBaseType(0U).getVectorSize(), valueOp.getDef());

  if (valueOp.getType().isVectorType()) {
    for (uint32t c = 0U; c < scalars.size(); c++) {
      scalars[c] = m_builder->addBefore(
        Ref, Op::makeCompositeExtract(ElementType, valueOp.getDef(), m_builder->makeConstant(c)));
    }
  }

  if (!Index.indexDef) {
    // Emit single store for each vector component
    for (uint32t c = 0U; c < scalars.size(); c++) {
      m_builder->addBefore(Ref, Op::makeTmpStore(Temp(Index.index, c), scalars[c]));
    }
  } else {
    // Load each temporary and replace its value if the index matches
    for (uint32t a = 0U; a < scratchType.getArraySize(0U); a++) {
      const SsaDef Condition = m_builder->addBefore(
        Ref, Op::makeIEq(Type(ScalarType::kBool), Index.indexDef, m_builder->makeConstant(a)));

      for (uint32t c = 0U; c < scalars.size(); c++) {
        const SsaDef Old = m_builder->addBefore(Ref, Op::makeTmpLoad(ElementType, Temp(a, c)));
        const SsaDef New =
          m_builder->addBefore(Ref, Op::makeSelect(ElementType, Condition, scalars[c], Old));
        m_builder->addBefore(Ref, Op::makeTmpStore(Temp(a, c), New));
      }
    }
  }

  m_builder->remove(Ref);
}

auto CleanupScratchPass::boundCheckScratchArray(SsaDef def) -> bool {
  const Type& type = m_builder->getOp(def).getType();

  DefList     uses;
  m_builder->getUses(def, uses);

  bool hasBoundCheck = false;

  for (const SsaDef Use : uses) {
    const Op&  useOp  = m_builder->getOp(Use);
    const bool bStore = useOp.getOpCode() == OpCode::kScratchStore;

    if (useOp.getFlags().test(OpFlag::kInBounds)
        || (!bStore && useOp.getOpCode() != OpCode::kScratchLoad)
        || isInBoundsConstant(type, m_builder->getOpForOperand(useOp, 1U))) {
      continue;
    }

    if (bStore) {
      boundCheckScratchStore(Use, type);
    } else {
      boundCheckScratchLoad(Use, type);
    }

    hasBoundCheck = true;
  }

  return hasBoundCheck;
}

void CleanupScratchPass::boundCheckScratchStore(SsaDef use, const Type& arrayType) {
  const Op&     indexOp    = m_builder->getOpForOperand(use, 1U);
  const uint32t Dimensions = countArrayIndices(arrayType, indexOp.getType().getBaseType(0U));
  const Type    BoolType(ScalarType::kBool);

  // Check all relevant index components against the respective array size
  SsaDef inBounds = m_builder->makeConstant(true);

  for (uint32t i = 0U; i < Dimensions; i++) {
    const SsaDef Index = extractIndex(use, indexOp, i);
    const SsaDef Size  = m_builder->makeConstant(indexedArraySize(arrayType, i));
    const SsaDef Check = m_builder->addBefore(use, Op::makeULt(BoolType, Index, Size));
    inBounds           = m_builder->addBefore(use, Op::makeBAnd(BoolType, inBounds, Check));
  }

  // Insert control flow to guard the dynamic store. The current
  // block may already be used inside phis or be a selection.
  const SsaDef Block = findContainingBlock(*m_builder, use);
  const SsaDef Merge = m_builder->addAfter(use, m_builder->getOp(Block));
  m_builder->addBefore(Merge, Op::makeBranch(Merge));

  const SsaDef Store = m_builder->addBefore(use, Op::makeLabel());
  m_builder->addBefore(Store, Op::makeBranchConditional(inBounds, Store, Merge));
  m_builder->rewriteOp(Block, Op::makeLabelSelection(Merge));

  // Rewrite phis using the original block to use the new merge block
  rewriteBlockInPhiUses(*m_builder, Block, Merge);
}

void CleanupScratchPass::boundCheckScratchLoad(SsaDef use, const Type& arrayType) {
  const Op&       indexOp    = m_builder->getOpForOperand(use, 1U);
  const BasicType IndexType  = indexOp.getType().getBaseType(0U);
  const uint32t   Dimensions = countArrayIndices(arrayType, IndexType);
  const Type      ElementType(IndexType.getBaseType());
  const Type      BoolType(ScalarType::kBool);

  // For loads, we don't want control flow, so clamp the index
  // instead. In some cases, this can get optimized away.
  SsaDef inBounds = m_builder->makeConstant(true);
  Op     newIndexOp(OpCode::kCompositeConstruct, indexOp.getType());

  for (uint32t i = 0U; i < IndexType.getVectorSize(); i++) {
    SsaDef scalar = extractIndex(use, indexOp, i);

    if (i < Dimensions) {
      const SsaDef Last    = m_builder->makeConstant(indexedArraySize(arrayType, i) - 1U);
      const SsaDef Clamped = m_builder->addBefore(use, Op::makeUMin(ElementType, scalar, Last));

      // This pattern may be easier for us to optimize out
      // than comparing against the array size directly
      const SsaDef Check   = m_builder->addBefore(use, Op::makeIEq(BoolType, scalar, Clamped));
      inBounds             = m_builder->addBefore(use, Op::makeBAnd(BoolType, inBounds, Check));
      scalar               = Clamped;
    }

    newIndexOp.addOperand(scalar);
  }

  const SsaDef NewIndex = IndexType.isScalar() ? newIndexOp.getOperand(0U).as<SsaDef>()
                                               : m_builder->addBefore(use, dakt::move(newIndexOp));

  Op           loadOp   = m_builder->getOp(use);
  loadOp.setFlags(loadOp.getFlags() | OpFlag::kInBounds);
  loadOp.setOperand(1U, NewIndex);

  // Replace out-of-bounds reads with 0
  const Type   LoadType = loadOp.getType();
  const SsaDef Load     = m_builder->addBefore(use, dakt::move(loadOp));
  const SsaDef Zero     = m_builder->makeConstantZero(LoadType);
  m_builder->rewriteOp(use, Op::makeSelect(LoadType, inBounds, Load, Zero));
}

auto CleanupScratchPass::boundCheckConstantArray(SsaDef def) -> bool {
  const Type& type = m_builder->getOp(def).getType();

  DefList     uses;
  m_builder->getUses(def, uses);

  bool feedback = false;

  for (const SsaDef Use : uses) {
    const Op& useOp = m_builder->getOp(Use);

    if (useOp.getOpCode() == OpCode::kConstantLoad && !useOp.getFlags().test(OpFlag::kInBounds)) {
      boundCheckConstantLoad(Use, type);
      feedback = true;
    }
  }

  return feedback;
}

void CleanupScratchPass::boundCheckConstantLoad(SsaDef use, const Type& arrayType) {
  const Op&       indexOp    = m_builder->getOpForOperand(use, 1U);
  const BasicType IndexType  = indexOp.getType().getBaseType(0U);
  const uint32t   Dimensions = countArrayIndices(arrayType, IndexType);

  // Clamp relevant index components to the element that is going to be added to the constant
  Op newIndexOp(OpCode::kCompositeConstruct, indexOp.getType());

  for (uint32t i = 0U; i < IndexType.getVectorSize(); i++) {
    SsaDef scalar = extractIndex(use, indexOp, i);

    if (i < Dimensions) {
      const SsaDef Size = m_builder->makeConstant(indexedArraySize(arrayType, i));
      scalar = m_builder->addBefore(use, Op::makeUMin(Type(IndexType.getBaseType()), scalar, Size));
    }

    newIndexOp.addOperand(scalar);
  }

  const SsaDef NewIndex = IndexType.isScalar() ? newIndexOp.getOperand(0U).as<SsaDef>()
                                               : m_builder->addBefore(use, dakt::move(newIndexOp));

  Op           loadOp   = m_builder->getOp(use);
  loadOp.setFlags(loadOp.getFlags() | OpFlag::kInBounds);
  loadOp.setOperand(1U, NewIndex);
  m_builder->rewriteOp(use, dakt::move(loadOp));
}

auto CleanupScratchPass::rewriteBoundCheckedConstant(const Op& op) -> Builder::Iterator {
  // Determine number of scalars in the innermost non-array type
  Type          type       = op.getType();
  Type          baseType   = type;
  const uint32t Dimensions = type.getArrayDimensions();

  for (uint32t i = 0U; i < Dimensions; i++) {
    baseType = baseType.getSubType(0U);
  }

  const uint32t ScalarCount                             = baseType.computeFlattenedScalarCount();
  uint32t       scalarIndex                             = 0U;

  // Build new constant by copying scalars from the source, and insert
  // zero constants as the last element in each array dimension.
  dakt::array<uint32t, Type::kMaxArrayDimensions> index = {};
  Op                                              constant(OpCode::kConstant);
  uint32t                                         dimension = 0U;

  while (dimension < Dimensions) {
    // Check whether we can copy source values or
    // need to insert zeroes in this iteration
    bool copy = true;

    for (uint32t i = 0U; i < Dimensions; i++) {
      copy = copy && index[i] != type.getArraySize(i);
    }

    for (uint32t i = 0U; i < ScalarCount; i++) {
      constant.addOperand(copy ? op.getOperand(scalarIndex + i) : Operand());
    }

    scalarIndex += copy ? ScalarCount : 0U;

    // Advance indices. If the last index, i.e. the one for the outermost
    // array dimension, exceeds the target array size, we're done.
    dimension    = 0U;

    while (dimension < Dimensions && index[dimension] == type.getArraySize(dimension)) {
      index[dimension] = 0U;
      dimension++;
    }

    if (dimension < Dimensions) {
      index[dimension]++;
    }
  }

  // Increase the size of each array dimension by one
  for (uint32t i = 0U; i < Dimensions; i++) {
    type.setArraySize(i, type.getArraySize(i) + 1U);
  }

  constant.setType(dakt::move(type));

  const SsaDef Constant = m_builder->add(dakt::move(constant));
  return m_builder->iter(m_builder->rewriteDef(op.getDef(), Constant));
}

auto CleanupScratchPass::extractIndex(SsaDef ref, const Op& indexOp, uint32t component) -> SsaDef {
  if (indexOp.getType().isScalarType()) {
    return indexOp.getDef();
  }

  const BasicType IndexType = indexOp.getType().getBaseType(0U);
  return m_builder->addBefore(ref,
                              Op::makeCompositeExtract(Type(IndexType.getBaseType()),
                                                       indexOp.getDef(),
                                                       m_builder->makeConstant(component)));
}

auto CleanupScratchPass::allIndicesConstant(SsaDef def, dakt::span<const OpCode> opCodes) const
  -> bool {
  return dakt::ranges::all_of(m_builder->getUses(def), [&](const Op& use) -> bool {
    return !dakt::ranges::contains(opCodes, use.getOpCode())
           || isConstantIndex(m_builder->getOpForOperand(use, 1U));
  });
}

auto CleanupScratchPass::isConstantIndex(const Op& op) const -> bool {
  return op.isConstant()
         || (op.getOpCode()
             == OpCode::kCompositeConstruct
             && m_builder->getOpForOperand(op, 0U).isConstant()
             && m_builder->getOpForOperand(op, 1U).isConstant());
}

auto CleanupScratchPass::extractConstantIndex(const Op& op) const -> IndexInfo {
  if (op.isConstant()) {
    return {.indexDef  = {},
            .index     = op.getOperand(0U).as<uint32t>(),
            .component = op.getOperand(1U).as<uint32t>()};
  }

  if (op.getOpCode() == OpCode::kCompositeConstruct) {
    const Op& index     = m_builder->getOpForOperand(op, 0U);
    const Op& component = m_builder->getOpForOperand(op, 1U);
    assert(component.isConstant());

    return {.indexDef  = index.isConstant() ? SsaDef() : index.getDef(),
            .index     = index.isConstant() ? index.getOperand(0U).as<uint32t>() : 0U,
            .component = component.getOperand(0U).as<uint32t>()};
  }

  assert(op.getType().isScalarType());
  return {.indexDef = op.getDef(), .index = 0U, .component = 0U};
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
