/// @file buffer_kind.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Converts between raw, structured and typed buffers
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/buffer_kind.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// Largest number of components of a vector
constexpr usize   kMaxComponents   = 4U;

constexpr uint32t kDwordSize       = sizeof(uint32t);

// Literal operands of resource declarations, counted from the first literal
constexpr uint32t kCountOperand    = 2U;
constexpr uint32t kKindOperand     = 3U;
constexpr uint32t kUavFlagsOperand = 4U;

/// @returns A literal operand of a resource declaration
template <typename T> auto getLiteral(const Op& dcl, uint32t index) -> T {
  return dcl.getOperand(dcl.getFirstLiteralOperandIndex() + index).as<T>();
}

template <typename T> void setLiteral(Op& dcl, uint32t index, T value) {
  dcl.setOperand(dcl.getFirstLiteralOperandIndex() + index, value);
}

} // namespace

void ConvertBufferKindPass::run() {
  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() != OpCode::kDclSrv && op.getOpCode() != OpCode::kDclUav) {
      continue;
    }

    if (shouldConvertToTypedBuffer(op.getDef())) {
      convertRawStructuredToTyped(op.getDef());
    } else if (shouldConvertToRawBuffer(op.getDef())) {
      convertTypedToRaw(op.getDef());
    } else if (op.getOpCode() == OpCode::kDclUav) {
      forceFormatForTypedUavLoad(op.getDef());
    }
  }
}

void ConvertBufferKindPass::runPass(Builder& builder, const Options& options) {
  ConvertBufferKindPass(builder, options).run();
}

template <typename Fn>
void ConvertBufferKindPass::forEachResourceUse(SsaDef def, const Fn& fn) const {
  constexpr usize kMaxEmbeddedUses = 256U;

  for (const Op& use : m_builder->getUses(def)) {
    if (use.getOpCode() != OpCode::kDescriptorLoad) {
      continue;
    }

    SmallVector<SsaDef, kMaxEmbeddedUses> descriptorUses;
    m_builder->getUses(use.getDef(), descriptorUses);

    for (const SsaDef DescriptorUse : descriptorUses) {
      fn(DescriptorUse);
    }
  }
}

void ConvertBufferKindPass::forceFormatForTypedUavLoad(SsaDef def) {
  if (!m_options.forceFormatForTypedUavRead) {
    return;
  }

  // Check whether the resource is a typed UAV
  Op dclOp = m_builder->getOp(def);
  assert(dclOp.getOpCode() == OpCode::kDclUav);

  if (!resourceIsTyped(getLiteral<ResourceKind>(dclOp, kKindOperand))) {
    return;
  }

  // If the resource is already tagged or cannot be read, ignore
  const auto Flags = getLiteral<UavFlags>(dclOp, kUavFlagsOperand);

  if (Flags & (UavFlag::kWriteOnly | UavFlag::kFixedFormat)) {
    return;
  }

  // Check for any actual load instructions
  bool hasLoad = false;

  forEachResourceUse(def, [this, &hasLoad](SsaDef use) -> void {
    const OpCode Code = m_builder->getOp(use).getOpCode();
    hasLoad           = hasLoad || Code == OpCode::kBufferLoad || Code == OpCode::kImageLoad;
  });

  if (!hasLoad) {
    return;
  }

  // Rewrite declaration with adjusted UAV flags
  setLiteral(dclOp, kUavFlagsOperand, Flags | UavFlag::kFixedFormat);
  m_builder->rewriteOp(def, dakt::move(dclOp));
}

void ConvertBufferKindPass::convertTypedToRaw(SsaDef def) {
  // Change the declaration and remove fixed-type UAV flag, since
  // that only ever applies to typed UAV.
  Op dclOp = m_builder->getOp(def);
  dclOp.setType(Type(dclOp.getType()).addArrayDimension(0U));
  setLiteral(dclOp, kKindOperand, ResourceKind::kBufferRaw);

  if (dclOp.getOpCode() == OpCode::kDclUav) {
    const auto Flags = getLiteral<UavFlags>(dclOp, kUavFlagsOperand);
    setLiteral(dclOp, kUavFlagsOperand, Flags & ~UavFlag::kFixedFormat);
  }

  m_builder->rewriteOp(def, dakt::move(dclOp));

  // Fix up loads and stores to be scalar instead of vec4. For atomics, we don't
  // actually need to do anything since they use the correct return type already.
  forEachResourceUse(def, [this](SsaDef use) -> void {
    switch (m_builder->getOp(use).getOpCode()) {
      case OpCode::kBufferLoad : convertTypedBufferLoadToRaw(use); break;
      case OpCode::kBufferStore: convertTypedBufferStoreToRaw(use); break;
      default                  : break;
    }
  });
}

void ConvertBufferKindPass::convertTypedBufferLoadToRaw(SsaDef use) {
  Op         loadOp      = m_builder->getOp(use);

  const Type VectorType  = loadOp.getType();
  const Type ElementType = VectorType.getSubType(0U);
  assert(VectorType.isBasicType());

  loadOp.setType(ElementType);
  loadOp.setOperand(2U, kDwordSize);

  const SsaDef Load      = m_builder->addBefore(use, dakt::move(loadOp));

  // Build vector with appropriate zero constants
  const SsaDef Zero      = m_builder->add(Op(OpCode::kConstant, ElementType).addOperand(Operand()));

  Op           composite = Op::makeCompositeConstruct(VectorType, Load);

  for (uint32t i = 1U; i < VectorType.getBaseType(0U).getVectorSize(); i++) {
    composite.addOperand(Zero);
  }

  m_builder->rewriteOp(use, dakt::move(composite));
}

void ConvertBufferKindPass::convertTypedBufferStoreToRaw(SsaDef use) {
  // Extract X component of typed vector
  const Op&    valueOp = m_builder->getOpForOperand(use, 2U);
  const SsaDef Value   = m_builder->addBefore(
    use,
    Op::makeCompositeExtract(
      valueOp.getType().getSubType(0U), valueOp.getDef(), m_builder->makeConstant(0U)));

  Op storeOp = m_builder->getOp(use);
  storeOp.setOperand(2U, Value);
  storeOp.setOperand(3U, kDwordSize);

  m_builder->rewriteOp(use, dakt::move(storeOp));
}

void ConvertBufferKindPass::convertRawStructuredToTyped(SsaDef def) {
  // Convert to u32, this should work for all possible access types
  Op         dclOp        = m_builder->getOp(def);
  const Type ResourceType = dclOp.getType();

  dclOp.setType(Type(ScalarType::kU32));
  setLiteral(dclOp, kKindOperand, ResourceKind::kBufferTyped);

  if (dclOp.getOpCode() == OpCode::kDclUav) {
    const auto Flags = getLiteral<UavFlags>(dclOp, kUavFlagsOperand);
    setLiteral(dclOp, kUavFlagsOperand, Flags | UavFlag::kFixedFormat);
  }

  m_builder->rewriteOp(def, dakt::move(dclOp));

  // Fix up loads, stores and atomics.
  forEachResourceUse(def, [this, &ResourceType](SsaDef use) -> void {
    switch (m_builder->getOp(use).getOpCode()) {
      case OpCode::kBufferLoad  : convertRawStructuredBufferLoadToTyped(use, ResourceType); break;
      case OpCode::kBufferStore : convertRawStructuredBufferStoreToTyped(use, ResourceType); break;
      case OpCode::kBufferAtomic: convertRawStructuredBufferAtomicToTyped(use, ResourceType); break;
      case OpCode::kBufferQuerySize:
        convertRawStructuredBufferQueryToTyped(use, ResourceType);
        break;
      default: break;
    }
  });
}

void ConvertBufferKindPass::convertRawStructuredBufferLoadToTyped(SsaDef      use,
                                                                  const Type& resourceType) {
  const Op&  loadOp          = m_builder->getOp(use);
  const bool bSparseFeedback = loadOp.getFlags().test(OpFlag::kSparseFeedback);
  const Type UintType(ScalarType::kU32);

  // Scalarize vector load and extract X component
  const SsaDef BaseAddress  = flattenAddress(resourceType, use, loadOp.getOperand(1U).as<SsaDef>());
  const BasicType ValueType = loadOp.getType().getBaseType(bSparseFeedback ? 1U : 0U);

  Type            loadType;

  if (bSparseFeedback) {
    loadType.addStructMember(ScalarType::kU32);
  }

  loadType.addStructMember(ScalarType::kU32, kMaxComponents);

  SmallVector<SsaDef, kMaxComponents> sparseFeedbacks;
  Op                                  composite(OpCode::kCompositeConstruct, Type(ValueType));

  for (uint32t i = 0U; i < ValueType.getVectorSize(); i++) {
    const SsaDef Address =
      m_builder->addBefore(use, Op::makeIAdd(UintType, BaseAddress, m_builder->makeConstant(i)));

    Op newLoadOp = Op::makeBufferLoad(loadType, loadOp.getOperand(0U).as<SsaDef>(), Address, 0U);
    newLoadOp.setFlags(loadOp.getFlags());
    const SsaDef Value = m_builder->addBefore(use, dakt::move(newLoadOp));

    if (bSparseFeedback) {
      sparseFeedbacks.push_back(m_builder->addBefore(
        use, Op::makeCompositeExtract(UintType, Value, m_builder->makeConstant(0U))));
    }

    const SsaDef Index =
      bSparseFeedback ? m_builder->makeConstant(1U, 0U) : m_builder->makeConstant(0U);
    const SsaDef Scalar =
      m_builder->addBefore(use, Op::makeCompositeExtract(UintType, Value, Index));
    composite.addOperand(
      m_builder->addBefore(use, Op::makeConsumeAs(Type(ValueType.getBaseType()), Scalar)));
  }

  // Build vector from scalars as necessary
  SsaDef result = ValueType.isVector() ? m_builder->addBefore(use, composite)
                                       : composite.getOperand(0U).as<SsaDef>();

  // Resolve sparse feedback by checking all feedback values if there are
  // multiple, and use a non-resident return code if one of the loads failed.
  if (!sparseFeedbacks.empty()) {
    SsaDef sparseFeedback = sparseFeedbacks.front();

    for (usize i = 1U; i < sparseFeedbacks.size(); i++) {
      const SsaDef Resident =
        m_builder->addBefore(use, Op::makeCheckSparseAccess(sparseFeedbacks[i]));
      sparseFeedback = m_builder->addBefore(
        use, Op::makeSelect(UintType, Resident, sparseFeedback, sparseFeedbacks[i]));
    }

    result = m_builder->addBefore(
      use, Op::makeCompositeConstruct(loadOp.getType(), sparseFeedback, result));
  }

  // Replace load with assembled result
  m_builder->rewriteDef(use, result);
}

void ConvertBufferKindPass::convertRawStructuredBufferStoreToTyped(SsaDef      use,
                                                                   const Type& resourceType) {
  // Need to scalarize stores and wrap the value into a vec4.
  const Op&    storeOp = m_builder->getOp(use);
  const Op&    valueOp = m_builder->getOpForOperand(storeOp, 2U);
  const Type   UintType(ScalarType::kU32);

  const SsaDef BaseAddress = flattenAddress(resourceType, use, storeOp.getOperand(1U).as<SsaDef>());
  const SsaDef Zero        = m_builder->makeConstant(0U);

  for (uint32t i = 0U; i < valueOp.getType().getBaseType(0U).getVectorSize(); i++) {
    const SsaDef Address =
      m_builder->addBefore(use, Op::makeIAdd(UintType, BaseAddress, m_builder->makeConstant(i)));

    const SsaDef Scalar = extractFromVector(use, valueOp.getDef(), i);
    const SsaDef Dword  = m_builder->addBefore(use, Op::makeConsumeAs(UintType, Scalar));
    const SsaDef Vector = m_builder->addBefore(
      use,
      Op::makeCompositeConstruct(Type(ScalarType::kU32, kMaxComponents), Dword, Zero, Zero, Zero));

    m_builder->addBefore(
      use, Op::makeBufferStore(storeOp.getOperand(0U).as<SsaDef>(), Address, Vector, 0U));
  }

  m_builder->remove(use);
}

void ConvertBufferKindPass::convertRawStructuredBufferAtomicToTyped(SsaDef      use,
                                                                    const Type& resourceType) {
  // All we have to do here is flatten the address, everything else should already be correct
  Op atomicOp = m_builder->getOp(use);
  atomicOp.setOperand(1U, flattenAddress(resourceType, use, atomicOp.getOperand(1U).as<SsaDef>()));
  m_builder->rewriteOp(use, dakt::move(atomicOp));
}

void ConvertBufferKindPass::convertRawStructuredBufferQueryToTyped(SsaDef      use,
                                                                   const Type& resourceType) {
  // For structured buffers, compute appropriate struct count. Both
  // typed and raw buffers use element count semantics here already,
  // so no special care is needed.
  const uint32t DwordsPerStructure = resourceType.getSubType(0U).byteSize() / kDwordSize;

  if (DwordsPerStructure != 1U) {
    const SsaDef Query = m_builder->addBefore(use, m_builder->getOp(use));
    m_builder->rewriteOp(
      use,
      Op::makeUDiv(Type(ScalarType::kU32), Query, m_builder->makeConstant(DwordsPerStructure)));
  }
}

auto ConvertBufferKindPass::flattenAddress(Type type, SsaDef ref, SsaDef address) -> SsaDef {
  const BasicType AddressType = m_builder->getOp(address).getType().getBaseType(0U);
  const Type      IndexType(AddressType.getBaseType());

  SsaDef          flattenedAddress;

  for (uint32t i = 0U; i < AddressType.getVectorSize(); i++) {
    SsaDef dwordIndex;

    if (type.isArrayType()) {
      type                     = type.getSubType(0U);

      const uint32t DwordCount = type.byteSize() / kDwordSize;
      dwordIndex               = extractFromVector(ref, address, i);

      if (DwordCount > 1U) {
        dwordIndex = m_builder->addBefore(
          ref, Op::makeIMul(IndexType, dwordIndex, m_builder->makeConstant(DwordCount)));
      }
    } else {
      const uint32t Index = getConstantAddress(address, i);
      dwordIndex          = m_builder->makeConstant(type.byteOffset(Index) / kDwordSize);
      type                = type.getSubType(Index);
    }

    flattenedAddress =
      flattenedAddress
        ? m_builder->addBefore(ref, Op::makeIAdd(IndexType, flattenedAddress, dwordIndex))
        : dwordIndex;
  }

  return flattenedAddress;
}

auto ConvertBufferKindPass::shouldConvertToTypedBuffer(SsaDef def) const -> bool {
  const Op& dcl = m_builder->getOp(def);

  switch (getLiteral<ResourceKind>(dcl, kKindOperand)) {
    case ResourceKind::kBufferRaw:
      // Convert raw buffers if explicitly requested
      if (m_options.useTypedForRaw) {
        return true;
      }
      break;

    case ResourceKind::kBufferStructured:
      // Convert structured buffers with an unaligned struct size
      if (m_options.useTypedForStructured
          && (m_options.minStructureAlignment
              == 0U
              || dcl.getType().byteSize()
              % m_options.minStructureAlignment
              != 0U)) {
        return true;
      }
      break;

    default: return false;
  }

  // Convert buffers used with sparse feedback loads to typed.
  return m_options.useTypedForSparseFeedback && resourceHasSparseFeedbackLoads(def);
}

auto ConvertBufferKindPass::shouldConvertToRawBuffer(SsaDef def) const -> bool {
  const Op& dcl = m_builder->getOp(def);

  if (dcl.getOpCode() != OpCode::kDclUav || !m_options.useRawForTypedAtomic) {
    return false;
  }

  // Only promote non-arrayed resources since buffers may be accessed in different ways.
  // Don't bother supporting sparse feedback here for now.
  return getLiteral<ResourceKind>(dcl, kKindOperand)
         == ResourceKind::kBufferTyped
         && getLiteral<uint32t>(dcl, kCountOperand)
         == 1U
         && getLiteral<UavFlags>(dcl, kUavFlagsOperand).test(UavFlag::kFixedFormat)
         && !resourceHasSparseFeedbackLoads(def);
}

auto ConvertBufferKindPass::resourceHasSparseFeedbackLoads(SsaDef def) const -> bool {
  bool hasFeedback = false;

  forEachResourceUse(def, [this, &hasFeedback](SsaDef use) -> void {
    hasFeedback = hasFeedback || m_builder->getOp(use).getFlags().test(OpFlag::kSparseFeedback);
  });

  return hasFeedback;
}

auto ConvertBufferKindPass::getConstantAddress(SsaDef address, uint32t component) const -> uint32t {
  const Op& op = m_builder->getOp(address);

  if (op.isConstant()) {
    return op.getOperand(component).as<uint32t>();
  }

  if (op.getOpCode() == OpCode::kCompositeConstruct) {
    return getConstantAddress(op.getOperand(component).as<SsaDef>(), 0U);
  }

  assert(false);
  return 0U;
}

auto ConvertBufferKindPass::extractFromVector(SsaDef ref, SsaDef vector, uint32t component)
  -> SsaDef {
  const Op& op = m_builder->getOp(vector);

  if (op.getType().isScalarType()) {
    return vector;
  }

  const Type ElementType = op.getType().getSubType(0U);

  if (op.isConstant()) {
    return m_builder->add(Op(OpCode::kConstant, ElementType).addOperand(op.getOperand(component)));
  }

  if (op.getOpCode() == OpCode::kCompositeConstruct) {
    return op.getOperand(component).as<SsaDef>();
  }

  return m_builder->addBefore(
    ref, Op::makeCompositeExtract(ElementType, vector, m_builder->makeConstant(component)));
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
