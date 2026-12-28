/// @file descriptor_indexing.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Merges resources that are selected with branches into indexed resource arrays
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/divergence.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/descriptor_indexing.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

// Operands of resource and sampler declarations
constexpr uint32t kRegSpaceOperand     = 1U;
constexpr uint32t kRegIndexOperand     = 2U;
constexpr uint32t kRegCountOperand     = 3U;
constexpr uint32t kResourceKindOperand = 4U;

/// Number of uses that are copied without a separate allocation
constexpr usize kMaxEmbeddedUses       = 64U;

/// @brief Register range of a declaration
struct RegisterRange {
    uint32t                      space = 0U;
    uint32t                      begin = 0U;
    uint32t                      end   = 0U;

    [[nodiscard]] constexpr auto overlaps(const RegisterRange& other) const noexcept -> bool {
      return space == other.space && begin < other.end && other.begin < end;
    }
};

[[nodiscard]] auto getRegisterRange(const Op& op) -> RegisterRange {
  const auto Index = op.getOperand(kRegIndexOperand).as<uint32t>();
  return {.space = op.getOperand(kRegSpaceOperand).as<uint32t>(),
          .begin = Index,
          .end   = Index + op.getOperand(kRegCountOperand).as<uint32t>()};
}

} // namespace

DescriptorIndexingPass::DescriptorIndexingPass(Builder& builder, const Options& options)
    : m_builder(&builder)
    , m_options(options) {
}

auto DescriptorIndexingPass::run() -> bool {
  if (!m_options.optimizeDescriptorIndexing) {
    return false;
  }

  gatherIndexableResourceInfos();

  // Indexing does nothing if there is only one resource
  dakt::erase_if(m_indexable_info, [](const ResourceAccessInfo& info) -> bool {
    return info.indexHi == info.indexLo + 1;
  });

  if (m_indexable_info.empty()) {
    return false;
  }

  const DominanceGraph Dominance(*m_builder);

  // Fallback values have to dominate the terminator of the base block, where they are used
  dakt::erase_if(m_indexable_info, [&Dominance](const ResourceAccessInfo& info) -> bool {
    const SsaDef Terminator = Dominance.getBlockTerminator(info.baseBlock);

    return dakt::ranges::any_of(info.fallback, [&Dominance, Terminator](SsaDef def) -> bool {
      return def && !Dominance.defDominates(def, Terminator);
    });
  });

  if (m_indexable_info.empty()) {
    return false;
  }

  const DivergenceAnalysis Divergence(*m_builder, Dominance);

  for (const ResourceAccessInfo& info : m_indexable_info) {
    rewriteIndexedResource(info, Dominance, Divergence);
  }

  deduplicateBindings();
  return true;
}

auto DescriptorIndexingPass::deduplicateBindings() -> bool {
  SmallVector<SsaDef, kMaxEmbeddedUses> bindings;

  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() == OpCode::kDclSrv || op.getOpCode() == OpCode::kDclSampler) {
      bindings.push_back(op.getDef());
    }
  }

  // Sort by register index so that the debug name of the first resource is the one that stays
  dakt::ranges::sort(bindings, dakt::ranges::greater(), [this](SsaDef def) -> uint32t {
    return m_builder->getOp(def).getOperand(kRegIndexOperand).as<uint32t>();
  });

  bool progress = false;

  for (usize i = 0U; i < bindings.size(); i++) {
    for (usize j = 0U; j < i; j++) {
      if (!bindings[j]) {
        continue;
      }

      const Op& a = m_builder->getOp(bindings[i]);
      const Op& b = m_builder->getOp(bindings[j]);

      if (isEquivalentResource(a, b) && getRegisterRange(a).overlaps(getRegisterRange(b))) {
        progress    = mergeBindings(a, b) || progress;
        bindings[j] = SsaDef();
      }
    }
  }

  return progress;
}

auto DescriptorIndexingPass::runPass(Builder& builder, const Options& options) -> bool {
  return DescriptorIndexingPass(builder, options).run();
}

auto DescriptorIndexingPass::runDeduplicateBindingPass(Builder& builder, const Options& options)
  -> bool {
  return DescriptorIndexingPass(builder, options).deduplicateBindings();
}

auto DescriptorIndexingPass::mergeBindings(const Op& a, const Op& b) -> bool {
  assert(isEquivalentResource(a, b));

  const RegisterRange RangeA   = getRegisterRange(a);
  const RegisterRange RangeB   = getRegisterRange(b);
  const uint32t       First    = dakt::min(RangeA.begin, RangeB.begin);
  bool                progress = false;

  if (RangeA.begin != First) {
    progress = rewriteDescriptorLoads(a.getDef(), a.getDef(), RangeA.begin - First);
  }

  progress = rewriteDescriptorLoads(b.getDef(), a.getDef(), RangeB.begin - First) || progress;

  Op newOp(a);
  newOp.setOperand(kRegIndexOperand, First);
  newOp.setOperand(kRegCountOperand, dakt::max(RangeA.end, RangeB.end) - First);
  m_builder->rewriteOp(a.getDef(), dakt::move(newOp));
  return progress;
}

auto DescriptorIndexingPass::rewriteDescriptorLoads(SsaDef  oldBinding,
                                                    SsaDef  newBinding,
                                                    uint32t descriptorIndex) -> bool {
  SmallVector<SsaDef, kMaxEmbeddedUses> uses;
  m_builder->getUses(oldBinding, uses);

  bool progress = false;

  for (const SsaDef Use : uses) {
    Op useOp(m_builder->getOp(Use));

    if (useOp.getOpCode() != OpCode::kDescriptorLoad) {
      continue;
    }

    if (descriptorIndex != 0U) {
      useOp.setOperand(
        1U,
        m_builder->addBefore(Use,
                             Op::makeIAdd(Type(ScalarType::kU32),
                                          useOp.getOperand(1U).as<SsaDef>(),
                                          m_builder->makeConstant(descriptorIndex))));
    }

    useOp.setOperand(0U, newBinding);
    m_builder->rewriteOp(Use, dakt::move(useOp));
    progress = true;
  }

  return progress;
}

void DescriptorIndexingPass::rewriteIndexedResource(const ResourceAccessInfo& info,
                                                    const DominanceGraph&     dominance,
                                                    const DivergenceAnalysis& divergence) {
  const auto   Count         = static_cast<uint32t>(info.indexHi - info.indexLo);
  const SsaDef ResourceArray = declareResourceArray(info, Count);

  // Insert the access at the end of the block that starts the selection
  const SsaDef Terminator    = dominance.getBlockTerminator(info.baseBlock);
  SsaDef       index         = computeDescriptorIndex(info, Terminator);

  // The result is conditional if there are fallback values
  SsaDef condition;

  if (dakt::ranges::any_of(info.fallback,
                           [](SsaDef def) -> bool { return static_cast<bool>(def); })) {
    condition = m_builder->addBefore(
      Terminator, Op::makeULt(Type(ScalarType::kBool), index, m_builder->makeConstant(Count)));
  }

  index = m_builder->addBefore(
    Terminator, Op::makeUMin(Type(ScalarType::kU32), index, m_builder->makeConstant(Count - 1U)));

  Op descriptorOp = Op::makeDescriptorLoad(Type(ScalarType::kSrv), ResourceArray, index);
  descriptorOp.setFlags(divergence.getUniformScopeForDef(info.indexVar) < Scope::kSubgroup
                          ? OpFlag::kNonUniform
                          : OpFlag::kInBounds);
  const SsaDef Descriptor = m_builder->addBefore(Terminator, dakt::move(descriptorOp));

  Op           accessOp(info.accessOp);
  accessOp.setOperand(0U, Descriptor);
  const SsaDef Access = m_builder->addBefore(Terminator, dakt::move(accessOp));

  rewritePhis(info, Access, condition, Terminator);
}

auto DescriptorIndexingPass::declareResourceArray(const ResourceAccessInfo& info, uint32t count)
  -> SsaDef {
  Op resourceOp(m_builder->getOp(info.baseResource));
  resourceOp.setOperand(kRegCountOperand, count);

  const SsaDef       ResourceArray = m_builder->add(dakt::move(resourceOp));
  const dakt::string Name          = getDebugName(info.baseResource);

  if (!Name.empty()) {
    m_builder->add(Op::makeDebugName(ResourceArray, Name));
  }

  return ResourceArray;
}

auto DescriptorIndexingPass::computeDescriptorIndex(const ResourceAccessInfo& info, SsaDef ref)
  -> SsaDef {
  const BasicType IndexType = m_builder->getOp(info.indexVar).getType().getBaseType(0U);
  SsaDef          index     = info.indexVar;

  if (info.indexLo != 0) {
    Op base(OpCode::kConstant, Type(IndexType));
    base.addOperand(static_cast<uint32t>(info.indexLo));

    index = m_builder->addBefore(
      ref, Op::makeISub(Type(IndexType), index, m_builder->add(dakt::move(base))));
  }

  if (IndexType == ScalarType::kI32) {
    index = m_builder->addBefore(ref, Op::makeCast(Type(ScalarType::kU32), index));
  } else if (IndexType != ScalarType::kU32) {
    index = m_builder->addBefore(ref, Op::makeConvertItoI(Type(ScalarType::kU32), index));
  }

  return index;
}

void DescriptorIndexingPass::rewritePhis(const ResourceAccessInfo& info,
                                         SsaDef                    access,
                                         SsaDef                    condition,
                                         SsaDef                    ref) {
  const Type    AccessType    = m_builder->getOp(access).getType();
  const Type    ComponentType = AccessType.isScalarType() ? AccessType : AccessType.getSubType(0U);
  ComponentDefs components    = {};

  if (AccessType.isScalarType()) {
    components[0U] = access;
  } else {
    for (uint32t i = 0U; i < components.size(); i++) {
      if (info.phi[i]) {
        components[i] = m_builder->addBefore(
          ref, Op::makeCompositeExtract(ComponentType, access, m_builder->makeConstant(i)));
      }
    }
  }

  for (uint32t i = 0U; i < components.size(); i++) {
    if (!components[i]) {
      continue;
    }

    assert(info.phi[i]);

    const Type PhiType = m_builder->getOp(info.phi[i]).getType();
    SsaDef     value   = components[i];

    if (PhiType != ComponentType) {
      value = m_builder->addBefore(ref, Op::makeCast(PhiType, value));
    }

    if (condition) {
      assert(info.fallback[i]);
      value =
        m_builder->addBefore(ref, Op::makeSelect(PhiType, condition, value, info.fallback[i]));
    }

    m_builder->rewriteDef(info.phi[i], value);
  }
}

void DescriptorIndexingPass::gatherIndexableResourceInfos() {
  for (const Op& op : m_builder->getCode()) {
    if (op.getOpCode() == OpCode::kPhi) {
      gatherIndexableInfoForPhi(op);
    }
  }
}

void DescriptorIndexingPass::gatherIndexableInfoForPhi(const Op& phi) {
  // The values have to be results of resource accesses. One of them can be something else, which
  // is either a fallback value or another phi if there is a chain of branches.
  uint32t invalidValueCount = 0U;

  forEachPhiOperand(phi, [&](SsaDef /*block*/, SsaDef value) -> void {
    if (!extractAccessOp(m_builder->getOp(value)).first
        || !isOnlyUse(*m_builder, value, phi.getDef())) {
      invalidValueCount++;
    }
  });

  if (invalidValueCount > 1U) {
    return;
  }

  const SsaDef Block = findSelectionForPhi(phi);

  if (!Block) {
    return;
  }

  auto branch = m_builder->iter(Block);

  while (!isBlockTerminator(branch->getOpCode())) {
    ++branch;
  }

  if (branch->getOpCode() == OpCode::kBranchConditional) {
    gatherIndexableInfoForIf(phi, *branch, Block);
  } else if (branch->getOpCode() == OpCode::kSwitch) {
    gatherIndexableInfoForSwitch(phi, *branch, Block);
  }
}

auto DescriptorIndexingPass::findSelectionForPhi(const Op& phi) const -> SsaDef {
  SsaDef selection;

  for (const Op& use : m_builder->getUses(findContainingBlock(*m_builder, phi.getDef()))) {
    if (use.getOpCode() != OpCode::kLabel) {
      continue;
    }

    if (selection) {
      return {};
    }

    if (use.getOperand(use.getFirstLiteralOperandIndex()).as<Construct>()
        == Construct::kStructuredSelection) {
      selection = use.getDef();
    }
  }

  return selection;
}

void DescriptorIndexingPass::gatherIndexableInfoForIf(const Op& phi,
                                                      const Op& branch,
                                                      SsaDef    block) {
  assert(branch.getOpCode() == OpCode::kBranchConditional);

  // The condition has to compare an integer to a constant
  const Op& condition = m_builder->getOpForOperand(branch, 0U);

  if (condition.getOpCode()
      != OpCode::kIEq
      || !m_builder->getOpForOperand(condition, 1U).isConstant()) {
    return;
  }

  const auto IndexVar   = condition.getOperand(0U).as<SsaDef>();
  const auto IndexValue = m_builder->getOpForOperand(condition, 1U).getOperand(0U).as<int64t>();

  SsaDef     trueDef;
  SsaDef     falseDef;

  forEachPhiOperand(phi, [&](SsaDef from, SsaDef value) -> void {
    (from == branch.getOperand(1U).as<SsaDef>() ? trueDef : falseDef) = value;
  });

  if (!trueDef || !falseDef) {
    return;
  }

  const auto [AccessT, Component]  = extractAccessOp(m_builder->getOp(trueDef));
  const auto [AccessF, ComponentF] = extractAccessOp(m_builder->getOp(falseDef));

  if (!AccessT) {
    return;
  }

  const Op&           accessOp = m_builder->getOp(AccessT);
  const Op&           resource = getResourceForAccessOp(accessOp);
  const RegisterRange Range    = getRegisterRange(resource);

  ResourceAccessInfo  info     = {.baseResource = resource.getDef(),
                                  .baseBlock    = block,
                                  .accessOp     = accessOp,
                                  .indexVar     = IndexVar,
                                  .indexLo      = IndexValue,
                                  .indexHi      = IndexValue + 1,
                                  .regSpace     = Range.space,
                                  .regIndex     = Range.begin};
  info.phi.at(Component)       = phi.getDef();

  // The else block can access the resource in the next register
  bool isElseCompatible        = false;

  if (AccessF) {
    const Op&           otherAccess = m_builder->getOp(AccessF);
    const RegisterRange OtherRange  = getRegisterRange(getResourceForAccessOp(otherAccess));

    isElseCompatible                = OtherRange.space
                                      == Range.space
                                      && OtherRange.begin
                                      == Range.begin
                                      + 1U
                                      && Component
                                      == ComponentF
                                      && isEquivalentAccessOp(accessOp, otherAccess);
  }

  if (isElseCompatible) {
    info.indexHi++;
  } else {
    info.fallback.at(Component) = falseDef;
    mergeNestedIf(info, Component);
  }

  addIndexableInfo(info);
}

void DescriptorIndexingPass::mergeNestedIf(ResourceAccessInfo& info, uint32t component) const {
  const SsaDef Value = info.fallback.at(component);

  for (const ResourceAccessInfo& e : m_indexable_info) {
    if (e.phi.at(component)
        == Value
        && isEquivalentAccessOp(e.accessOp, info.accessOp)
        && e.indexVar
        == info.indexVar
        && e.indexLo
        == info.indexLo
        + 1
        && e.regSpace
        == info.regSpace
        && e.regIndex
        == info.regIndex
        + 1U) {
      info.indexHi                = e.indexHi;
      info.fallback.at(component) = e.fallback.at(component);
    }
  }
}

void DescriptorIndexingPass::gatherIndexableInfoForSwitch(const Op& phi,
                                                          const Op& branch,
                                                          SsaDef    block) {
  assert(branch.getOpCode() == OpCode::kSwitch);

  const Op& index = m_builder->getOpForOperand(branch, 0U);

  if (!index.getType().getBaseType(0U).isIntType()) {
    return;
  }

  // Find the range of the index
  using Case                                             = dakt::pair<int64t, SsaDef>;
  constexpr usize                      kMaxEmbeddedCases = 32U;

  SmallVector<Case, kMaxEmbeddedCases> cases;

  for (uint32t i = 2U; i < branch.getOperandCount(); i += 2U) {
    const Op& value = m_builder->getOpForOperand(branch, i);
    assert(value.isConstant());

    cases.push_back({value.getOperand(0U).as<int64t>(), branch.getOperand(i + 1U).as<SsaDef>()});
  }

  if (cases.empty()) {
    return;
  }

  const auto [Min, Max] = dakt::ranges::minmax(cases, {}, &Case::first);

  ResourceAccessInfo info;
  info.baseBlock = block;
  info.indexVar  = index.getDef();
  info.indexLo   = Min.first;
  info.indexHi   = Max.first + 1;

  // Every index in the range has to be used. A switch cannot have duplicate cases, so this is
  // true if there are as many cases as numbers in the range.
  if (static_cast<int64t>(cases.size()) != info.indexHi - info.indexLo) {
    return;
  }

  for (const auto& [value, target] : cases) {
    if (!mergeCase(info, phi, value, target)) {
      return;
    }
  }

  // Value for when the index is out of range
  SsaDef fallback = findPhiValue(phi, block);

  if (!fallback) {
    fallback = findPhiValue(phi, branch.getOperand(1U).as<SsaDef>());
  }

  for (uint32t i = 0U; i < info.phi.size(); i++) {
    if (info.phi[i]) {
      info.fallback[i] = fallback;
    }
  }

  addIndexableInfo(info);
}

auto DescriptorIndexingPass::mergeCase(ResourceAccessInfo& info,
                                       const Op&           phi,
                                       int64t              value,
                                       SsaDef              block) const -> bool {
  const auto [Access, Component] = extractAccessOp(m_builder->getOp(findPhiValue(phi, block)));

  if (!Access) {
    return false;
  }

  const Op&           accessOp  = m_builder->getOp(Access);
  const Op&           resource  = getResourceForAccessOp(accessOp);
  const RegisterRange Range     = getRegisterRange(resource);
  const uint32t       BaseIndex = Range.begin - static_cast<uint32t>(value - info.indexLo);

  if (!info.baseResource) {
    info.baseResource      = resource.getDef();
    info.accessOp          = accessOp;
    info.regSpace          = Range.space;
    info.regIndex          = BaseIndex;
    info.phi.at(Component) = phi.getDef();
    return true;
  }

  if (!info.phi.at(Component)
      || !isEquivalentAccessOp(accessOp, info.accessOp)
      || info.regSpace
      != Range.space
      || info.regIndex
      != BaseIndex) {
    return false;
  }

  if (value == info.indexLo) {
    info.baseResource = resource.getDef();
  }

  return true;
}

auto DescriptorIndexingPass::isEligibleAccessOp(const Op& op) const -> bool {
  switch (op.getOpCode()) {
    case OpCode::kImageLoad:
    case OpCode::kImageSample:
    case OpCode::kImageGather:
    case OpCode::kImageQueryMips:
    case OpCode::kImageQuerySize:
    case OpCode::kImageQuerySamples:
    case OpCode::kImageComputeLod:
    case OpCode::kBufferLoad:
    case OpCode::kBufferQuerySize  : break;

    default                        : return false;
  }

  // Sparse feedback may be unsafe depending on hardware capabilities
  if (op.getFlags().test(OpFlag::kSparseFeedback)) {
    return false;
  }

  // The resource has to be a typed shader resource. Accesses to storage resources would have to
  // stay in program order.
  const Op& resource = m_builder->getOpForOperand(m_builder->getOpForOperand(op, 0U), 0U);

  return resource.getOpCode()
         == OpCode::kDclSrv
         && resourceIsTyped(resource.getOperand(kResourceKindOperand).as<ResourceKind>());
}

auto DescriptorIndexingPass::isEquivalentAccessOp(const Op& a, const Op& b) const -> bool {
  Op otherOp(b);
  otherOp.setOperand(0U, a.getOperand(0U));

  return a.isEquivalent(otherOp)
         && isEquivalentResource(getResourceForAccessOp(a), getResourceForAccessOp(b));
}

auto DescriptorIndexingPass::isEquivalentResource(const Op& a, const Op& b) -> bool {
  // Only the register range may differ
  Op otherOp(b);
  otherOp.setOperand(kRegIndexOperand, a.getOperand(kRegIndexOperand));
  otherOp.setOperand(kRegCountOperand, a.getOperand(kRegCountOperand));

  return a.isEquivalent(otherOp);
}

auto DescriptorIndexingPass::isSameAccess(const ResourceAccessInfo& a,
                                          const ResourceAccessInfo& b) const -> bool {
  return a.baseResource
         == b.baseResource
         && a.baseBlock
         == b.baseBlock
         && a.indexVar
         == b.indexVar
         && a.indexLo
         == b.indexLo
         && a.indexHi
         == b.indexHi
         && a.regSpace
         == b.regSpace
         && a.regIndex
         == b.regIndex
         && isEquivalentAccessOp(a.accessOp, b.accessOp);
}

auto DescriptorIndexingPass::extractAccessOp(const Op& op) const -> AccessComponent {
  // Follow casts and extracts back to the access
  const Op* pOp         = &op;
  uint32t   index       = 0U;
  bool      isExtracted = false;

  while (pOp->getOpCode() == OpCode::kCast || pOp->getOpCode() == OpCode::kCompositeExtract) {
    if (pOp->getOpCode() == OpCode::kCompositeExtract) {
      index       += m_builder->getOpForOperand(*pOp, 1U).getOperand(0U).as<uint32t>();
      isExtracted  = true;
    }

    pOp = &m_builder->getOpForOperand(*pOp, 0U);
  }

  if (!isEligibleAccessOp(*pOp) || (isExtracted && !pOp->getType().isVectorType())) {
    return {SsaDef(), 0U};
  }

  return {pOp->getDef(), index};
}

auto DescriptorIndexingPass::getResourceForAccessOp(const Op& op) const -> const Op& {
  const Op& descriptor = m_builder->getOpForOperand(op, 0U);
  assert(descriptor.getOpCode() == OpCode::kDescriptorLoad);

  return m_builder->getOpForOperand(descriptor, 0U);
}

void DescriptorIndexingPass::addIndexableInfo(const ResourceAccessInfo& info) {
  // Exactly one component is set
  const auto Component = static_cast<uint32t>(dakt::ranges::distance(
    info.phi.begin(),
    dakt::ranges::find_if(info.phi, [](SsaDef def) -> bool { return static_cast<bool>(def); })));

  for (ResourceAccessInfo& e : m_indexable_info) {
    if (!e.phi.at(Component) && isSameAccess(e, info)) {
      e.phi.at(Component)      = info.phi.at(Component);
      e.fallback.at(Component) = info.fallback.at(Component);
      return;
    }
  }

  m_indexable_info.push_back(info);
}

auto DescriptorIndexingPass::getDebugName(SsaDef def) const -> dakt::string {
  for (const Op& use : m_builder->getUses(def)) {
    if (use.getOpCode() == OpCode::kDebugName) {
      return use.getLiteralString(use.getFirstLiteralOperandIndex());
    }
  }

  return {};
}

auto DescriptorIndexingPass::findPhiValue(const Op& phi, SsaDef block) -> SsaDef {
  SsaDef result;

  forEachPhiOperand(phi, [&result, block](SsaDef from, SsaDef value) -> void {
    if (from == block) {
      result = value;
    }
  });

  return result;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
