/// @file buffer_indexing.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Merges chains of selects between buffer loads into indexed loads
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <iterator>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/buffer_indexing.hxx>
#include <dxbc-spirv/ir/passes/scalarize.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// @returns Whether a declaration is a buffer that has an array index and is not written to
[[nodiscard]] auto isReadOnlyArray(const Op& op) -> bool {
  constexpr uint32t kResourceKindOperand = 4U;
  constexpr uint32t kUavFlagsOperand     = 5U;

  if (op.getOpCode() == OpCode::kDclCbv) {
    return op.getType().isArrayType();
  }

  // Loads from a resource that is written to might move past a store
  const bool bIsReadOnly =
    op.getOpCode()
    == OpCode::kDclSrv
    || (op.getOpCode()
        == OpCode::kDclUav
        && op.getOperand(kUavFlagsOperand).as<UavFlags>().test(UavFlag::kReadOnly));

  if (!bIsReadOnly) {
    return false;
  }

  const auto Kind = op.getOperand(kResourceKindOperand).as<ResourceKind>();
  return Kind
         == ResourceKind::kBufferTyped
         || (resourceIsBuffer(Kind) && op.getType().isArrayType());
}

} // namespace

BufferIndexingPass::BufferIndexingPass(Builder& builder, const Options& options)
    : m_builder(&builder)
    , m_options(options) {
}

auto BufferIndexingPass::run() -> bool {
  if (!m_options.allowDynamicIndexing) {
    return false;
  }

  bool progress = false;

  for (const SsaDef Use : getBufferUses()) {
    if (m_builder->getOp(Use).getOpCode() == OpCode::kDescriptorLoad) {
      progress = optimizeBuffer(Use) || progress;
    }
  }

  if (progress) {
    ScalarizePass::runResolveRedundantCompositesPass(*m_builder);
  }

  return progress;
}

auto BufferIndexingPass::runPass(Builder& builder, const Options& options) -> bool {
  return BufferIndexingPass(builder, options).run();
}

auto BufferIndexingPass::getOptimalStride(dakt::span<const IndexedLoad> loads) -> uint32t {
  if (loads.empty()) {
    return 0U;
  }

  // Find the stride that lets a single load replace the largest part of the chain of selects,
  // starting with the last load. This also handles multiple loads with a stride in one block.
  const IndexedLoad& last   = loads.back();
  uint32t            stride = 0U;
  ptrdifft           merges = 0;

  for (usize count = loads.size() - 1U; count != 0U; count--) {
    const IndexedLoad& load = loads[count - 1U];

    if (!load.isMergeCandidate(last) || last.compareValue > load.compareValue + 1U) {
      break;
    }

    // Loads are sorted by offset
    const uint32t Stride = last.indexOffset - load.indexOffset;

    if (last.compareValue != load.compareValue + 1U || Stride == 0U) {
      continue;
    }

    // Other groups of loads never match, so there is no need to stop at the first one
    const auto Merges =
      dakt::ranges::count_if(loads.first(count), [&last, Stride](const IndexedLoad& e) -> bool {
        return last.canMergeWithStride(e, Stride);
      });

    if (Merges > merges) {
      stride = Stride;
      merges = Merges;
    }
  }

  return stride;
}

auto BufferIndexingPass::optimizeBuffer(SsaDef descriptor) -> bool {
  dakt::vector<IndexedLoad> loads    = getIndexedLoads(descriptor);
  bool                      progress = false;

  while (!loads.empty()) {
    const IndexedLoad Last   = loads.back();
    const uint32t     Stride = getOptimalStride(loads);

    if (Stride == 0U) {
      loads.pop_back();
      continue;
    }

    for (usize i = loads.size(); i != 0U; i--) {
      if (Last.canMergeWithStride(loads[i - 1U], Stride)) {
        progress = rewriteLoadAsIndexed(loads[i - 1U], Stride) || progress;
        loads.erase(dakt::next(loads.begin(), static_cast<ptrdifft>(i - 1U)));
      }
    }
  }

  return progress;
}

auto BufferIndexingPass::rewriteLoadAsIndexed(const IndexedLoad& load, uint32t stride) -> bool {
  const uint32t BaseOffset = load.compareValue * stride;

  if (load.indexOffset < BaseOffset) {
    return false;
  }

  // The new index is base + offset + stride * variable
  const Type   Index(ScalarType::kU32);
  const SsaDef Ref   = load.selectOp;
  SsaDef       index = load.compareVar;

  if (m_builder->getOp(index).getType() != Index) {
    index = m_builder->addBefore(Ref, Op::makeConvertItoI(Index, index));
  }

  index = m_builder->addBefore(Ref, Op::makeIMul(Index, index, m_builder->makeConstant(stride)));
  index = m_builder->addBefore(
    Ref, Op::makeIAdd(Index, index, m_builder->makeConstant(load.indexOffset - BaseOffset)));

  if (load.indexBase) {
    index = m_builder->addBefore(Ref, Op::makeIAdd(Index, load.indexBase, index));
  }

  // Add a new load for every select. Eliminating common subexpressions removes duplicates.
  Op newLoad(m_builder->getOp(load.loadOp));
  newLoad.setOperand(1U, makeLoadAddress(load, index));

  Type   type  = newLoad.getType();
  SsaDef value = m_builder->addBefore(Ref, dakt::move(newLoad));

  if (load.loadExtract) {
    type  = type.getSubType(m_builder->getOp(load.loadExtract).getOperand(0U).as<uint32t>());
    value = m_builder->addBefore(Ref, Op::makeCompositeExtract(type, value, load.loadExtract));
  }

  const Type ResultType = m_builder->getOp(Ref).getType();

  if (type != ResultType) {
    value = m_builder->addBefore(Ref, Op::makeCast(ResultType, value));
  }

  Op newSelect(m_builder->getOp(Ref));
  newSelect.setOperand(load.selectArg, value);
  m_builder->rewriteOp(Ref, dakt::move(newSelect));
  return true;
}

auto BufferIndexingPass::makeLoadAddress(const IndexedLoad& load, SsaDef index) -> SsaDef {
  const Op& address = m_builder->getOpForOperand(load.loadOp, 1U);

  if (!address.getType().isVectorType()) {
    return index;
  }

  assert(address.isConstant() || address.getOpCode() == OpCode::kCompositeConstruct);

  Op newAddress(OpCode::kCompositeConstruct, address.getType());
  newAddress.addOperand(index);

  for (uint32t i = 1U; i < address.getOperandCount(); i++) {
    newAddress.addOperand(address.isConstant()
                            ? m_builder->makeConstant(address.getOperand(i).as<uint32t>())
                            : address.getOperand(i).as<SsaDef>());
  }

  return m_builder->addBefore(load.selectOp, dakt::move(newAddress));
}

auto BufferIndexingPass::getBufferUses() const -> dakt::vector<SsaDef> {
  dakt::vector<SsaDef> uses;

  for (const Op& op : m_builder->getDeclarations()) {
    if (isReadOnlyArray(op)) {
      m_builder->getUses(op.getDef(), uses);
    }
  }

  return uses;
}

auto BufferIndexingPass::getIndexedLoads(SsaDef descriptor) const -> dakt::vector<IndexedLoad> {
  dakt::vector<IndexedLoad> loads;

  for (const Op& op : m_builder->getUses(descriptor)) {
    const usize Count = loads.size();

    // If there are other users, the load stays anyway, so there is nothing to gain
    if (op.getOpCode() == OpCode::kBufferLoad && !gatherIndexedLoads(op, loads)) {
      loads.resize(Count);
    }
  }

  dakt::ranges::sort(loads, IndexedLoad::compare);
  return loads;
}

auto BufferIndexingPass::gatherIndexedLoads(const Op& load, dakt::vector<IndexedLoad>& loads) const
  -> bool {
  const Op&             address = m_builder->getOpForOperand(load, 1U);
  dakt::vector<LoadUse> uses;
  gatherLoadUses(load.getDef(), SsaDef(), uses);

  for (const LoadUse& use : uses) {
    const Op& select    = m_builder->getOp(use.selectOp);
    const Op& condition = m_builder->getOpForOperand(select, 0U);

    if (condition.getOpCode() != OpCode::kIEq && condition.getOpCode() != OpCode::kINe) {
      return false;
    }

    // Skip loads that are used if the variable does not have the value
    const uint32t SelectArg = condition.getOpCode() == OpCode::kIEq ? 1U : 2U;

    if (select.getOperand(SelectArg).as<SsaDef>() != use.selectArg) {
      continue;
    }

    const Op& value = m_builder->getOpForOperand(condition, 1U);

    if (!value.isConstant() || !value.getType().getBaseType(0U).isUnsignedIntType()) {
      return false;
    }

    IndexedLoad info;
    info.compareVar   = condition.getOperand(0U).as<SsaDef>();
    info.compareValue = value.getOperand(0U).as<uint32t>();
    info.loadOp       = load.getDef();
    info.selectOp     = use.selectOp;
    info.selectArg    = SelectArg;

    if (use.extractOp) {
      info.loadExtract = m_builder->getOp(use.extractOp).getOperand(1U).as<SsaDef>();
    }

    if (!setLoadIndex(info, address)) {
      return false;
    }

    loads.push_back(info);
  }

  return true;
}

auto BufferIndexingPass::setLoadIndex(IndexedLoad& load, const Op& address) const -> bool {
  if (address.isConstant()) {
    load.indexOffset = address.getOperand(0U).as<uint32t>();
    return true;
  }

  const Op& index = address.getOpCode() == OpCode::kCompositeConstruct
                      ? m_builder->getOpForOperand(address, 0U)
                      : address;

  if (!index.getType().isScalarType()) {
    return false;
  }

  if (index.getOpCode() == OpCode::kIAdd && m_builder->getOpForOperand(index, 1U).isConstant()) {
    load.indexBase   = index.getOperand(0U).as<SsaDef>();
    load.indexOffset = m_builder->getOpForOperand(index, 1U).getOperand(0U).as<uint32t>();
  } else {
    load.indexBase = index.getDef();
  }

  return true;
}

void BufferIndexingPass::gatherLoadUses(SsaDef                 def,
                                        SsaDef                 extractOp,
                                        dakt::vector<LoadUse>& uses) const {
  for (const Op& use : m_builder->getUses(def)) {
    switch (use.getOpCode()) {
      case OpCode::kSelect:
        uses.push_back({.selectOp = use.getDef(), .selectArg = def, .extractOp = extractOp});
        break;

      case OpCode::kCast            : gatherLoadUses(use.getDef(), extractOp, uses); break;

      case OpCode::kCompositeExtract: gatherLoadUses(use.getDef(), use.getDef(), uses); break;

      default                       : break;
    }
  }
}

auto BufferIndexingPass::IndexedLoad::isMergeCandidate(const IndexedLoad& other) const noexcept
  -> bool {
  return compareVar
         == other.compareVar
         && loadExtract
         == other.loadExtract
         && indexBase
         == other.indexBase;
}

auto BufferIndexingPass::IndexedLoad::canMergeWithStride(const IndexedLoad& other,
                                                         uint32t stride) const noexcept -> bool {
  return isMergeCandidate(other)
         && indexOffset
         - (compareValue * stride)
         == other.indexOffset
         - (other.compareValue * stride);
}

auto BufferIndexingPass::IndexedLoad::compare(const IndexedLoad& a, const IndexedLoad& b) noexcept
  -> bool {
  return dakt::tie(a.compareVar, a.loadExtract, a.indexBase, a.indexOffset, a.compareValue)
         < dakt::tie(b.compareVar, b.loadExtract, b.indexBase, b.indexOffset, b.compareValue);
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
