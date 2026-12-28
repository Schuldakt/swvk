/// @file builder_memory.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Translates the intermediate representation to a SPIR-V module: variables, buffers and
/// atomics
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/types.hxx>
#include <spirv/include.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::spirv {

namespace {

/// Largest number of components of a vector
constexpr usize kMaxVectorSize = 4U;

/// @brief SPIR-V instruction for an atomic operation
struct AtomicOpInfo {
    spv::Op opCode   = spv::OpNop;
    /// Number of values that the operation takes in addition to the one in memory
    uint32t argCount = 0U;
};

auto getAtomicOpInfo(ir::AtomicOp op) -> AtomicOpInfo {
  switch (op) {
    case ir::AtomicOp::kLoad    : return {.opCode = spv::OpAtomicLoad, .argCount = 0U};
    case ir::AtomicOp::kStore   : return {.opCode = spv::OpAtomicStore, .argCount = 1U};
    case ir::AtomicOp::kExchange: return {.opCode = spv::OpAtomicExchange, .argCount = 1U};
    case ir::AtomicOp::kCompareExchange:
      return {.opCode = spv::OpAtomicCompareExchange, .argCount = 2U};
    case ir::AtomicOp::kAdd : return {.opCode = spv::OpAtomicIAdd, .argCount = 1U};
    case ir::AtomicOp::kSub : return {.opCode = spv::OpAtomicISub, .argCount = 1U};
    case ir::AtomicOp::kSMin: return {.opCode = spv::OpAtomicSMin, .argCount = 1U};
    case ir::AtomicOp::kSMax: return {.opCode = spv::OpAtomicSMax, .argCount = 1U};
    case ir::AtomicOp::kUMin: return {.opCode = spv::OpAtomicUMin, .argCount = 1U};
    case ir::AtomicOp::kUMax: return {.opCode = spv::OpAtomicUMax, .argCount = 1U};
    case ir::AtomicOp::kAnd : return {.opCode = spv::OpAtomicAnd, .argCount = 1U};
    case ir::AtomicOp::kOr  : return {.opCode = spv::OpAtomicOr, .argCount = 1U};
    case ir::AtomicOp::kXor : return {.opCode = spv::OpAtomicXor, .argCount = 1U};
    case ir::AtomicOp::kInc : return {.opCode = spv::OpAtomicIIncrement, .argCount = 0U};
    case ir::AtomicOp::kDec : return {.opCode = spv::OpAtomicIDecrement, .argCount = 0U};
  }

  assert(false);
  return {};
}

auto getVariableStorageClass(const ir::Op& op) -> spv::StorageClass {
  switch (op.getOpCode()) {
    case ir::OpCode::kScratchLoad:
    case ir::OpCode::kScratchStore: return spv::StorageClassPrivate;

    case ir::OpCode::kLdsLoad     :
    case ir::OpCode::kLdsStore    : return spv::StorageClassWorkgroup;

    case ir::OpCode::kInputLoad   : return spv::StorageClassInput;

    case ir::OpCode::kOutputLoad  :
    case ir::OpCode::kOutputStore : return spv::StorageClassOutput;

    default                       : break;
  }

  assert(false);
  return spv::StorageClassPrivate;
}

/// @returns Alignment of an access, given the one of the start of the structure or vector
auto getAccessAlignment(uint32t alignment, const ir::Type& accessType) -> uint32t {
  const uint32t Bits = alignment | accessType.byteSize();
  return Bits & (0U - Bits);
}

} // namespace

void SpirvBuilder::emitPushDataLoad(const ir::Op& op) {
  const ir::Op& dclOp     = m_builder->getOpForOperand(op, 0U);
  const ir::Op& addressOp = m_builder->getOpForOperand(op, 1U);

  assert(!addressOp || addressOp.isConstant());

  // Consume struct member index as necessary
  const uint32t FirstIndex = dclOp.getType().isStructType() ? 1U : 0U;
  const auto    Member     = FirstIndex != 0U ? addressOp.getOperand(0U).as<uint32t>() : 0U;

  // Find which member this maps to within the push data struct
  const auto Entry         = dakt::ranges::find_if(
    m_push_data.members, [&dclOp, Member](const PushDataMember& member) -> bool {
      return member.def == dclOp.getDef() && member.member == Member;
    });

  assert(Entry != m_push_data.members.end());

  const auto BlockMember =
    static_cast<uint32t>(dakt::ranges::distance(m_push_data.members.begin(), Entry));

  // Emit access chain into push data block
  const uint32t TypeId    = getIdForType(op.getType());
  const uint32t PtrTypeId = getIdForPtrType(TypeId, spv::StorageClassPushConstant);
  const uint32t PtrId     = allocId();

  SpirvCode     indexIds  = {getIdForPushDataBlock(), makeConstU32(BlockMember)};

  for (uint32t i = FirstIndex; i < addressOp.getOperandCount(); i++) {
    indexIds.push_back(makeConstU32(addressOp.getOperand(i).as<uint32t>()));
  }

  m_code.push_back(makeOpcodeToken(spv::OpInBoundsAccessChain, 3U + indexIds.size()));
  m_code.push_back(PtrTypeId);
  m_code.push_back(PtrId);
  m_code.insert(m_code.end(), indexIds.begin(), indexIds.end());

  // Emit actual load
  const uint32t Id = getIdForDef(op.getDef());
  pushOp(m_code, spv::OpLoad, TypeId, Id, PtrId);

  emitDebugName(op.getDef(), Id);
}

auto SpirvBuilder::getIdForPushDataBlock() -> uint32t {
  if (m_push_data.blockId != 0U) {
    return m_push_data.blockId;
  }

  // Declare member types before the struct type, which has an explicit layout
  const uint32t TypeId = allocId();
  SpirvCode     memberTypeIds;

  for (const PushDataMember& member : m_push_data.members) {
    const auto Index = static_cast<uint32t>(memberTypeIds.size());

    memberTypeIds.push_back(
      getIdForType(m_builder->getOp(member.def).getType().getBaseType(member.member)));

    pushOp(
      m_decorations, spv::OpMemberDecorate, TypeId, Index, spv::DecorationOffset, member.offset);

    if (m_options.includeDebugNames) {
      emitDebugPushDataName(member, TypeId, Index);
    }
  }

  m_declarations.push_back(makeOpcodeToken(spv::OpTypeStruct, 2U + memberTypeIds.size()));
  m_declarations.push_back(TypeId);
  m_declarations.insert(m_declarations.end(), memberTypeIds.begin(), memberTypeIds.end());

  pushOp(m_decorations, spv::OpDecorate, TypeId, spv::DecorationBlock);

  // Declare push data variable
  m_push_data.blockId     = allocId();

  const uint32t PtrTypeId = getIdForPtrType(TypeId, spv::StorageClassPushConstant);
  pushOp(
    m_declarations, spv::OpVariable, PtrTypeId, m_push_data.blockId, spv::StorageClassPushConstant);

  addEntryPointId(m_push_data.blockId);

  if (m_options.includeDebugNames) {
    setDebugName(TypeId, "push_data_t");
    setDebugName(m_push_data.blockId, "push_data");
  }

  return m_push_data.blockId;
}

void SpirvBuilder::emitConstantLoad(const ir::Op& op) {
  const ir::Op& constantOp = m_builder->getOpForOperand(op, 0U);
  assert(constantOp.isConstant());

  const uint32t VarId = getIdForConstantVar(constantOp);

  const uint32t PtrId = emitAccessChain(getAccessChainOp(op),
                                        spv::StorageClassPrivate,
                                        constantOp.getType(),
                                        VarId,
                                        op.getOperand(1U).as<ir::SsaDef>(),
                                        0U,
                                        false);

  const uint32t Id    = getIdForDef(op.getDef());
  pushOp(m_code, spv::OpLoad, getIdForType(op.getType()), Id, PtrId);

  emitDebugName(op.getDef(), Id);
}

auto SpirvBuilder::getIdForConstantVar(const ir::Op& constantOp) -> uint32t {
  const auto [Entry, bIsNew] = m_constant_vars.try_emplace(constantOp.getDef());

  if (bIsNew) {
    const uint32t VarId     = allocId();
    const uint32t TypeId    = getIdForType(constantOp.getType());
    const uint32t PtrTypeId = getIdForPtrType(TypeId, spv::StorageClassPrivate);

    pushOp(m_declarations,
           spv::OpVariable,
           PtrTypeId,
           VarId,
           spv::StorageClassPrivate,
           getIdForDef(constantOp.getDef()));
    pushOp(m_decorations, spv::OpDecorate, VarId, spv::DecorationNonWritable);

    addEntryPointId(VarId);
    emitDebugName(constantOp.getDef(), VarId);

    Entry->second = VarId;
  }

  return Entry->second;
}

void SpirvBuilder::emitDescriptorLoad(const ir::Op& op) {
  const ir::Op& dclOp  = m_builder->getOpForOperand(op, 0U);
  const uint32t TypeId = m_descriptor_types.at(dclOp.getDef());
  const uint32t Id     = getIdForDef(op.getDef());

  if (declaresPlainBufferResource(dclOp)) {
    const uint32t ResourceId = getIdForDef(dclOp.getDef());
    const uint32t IndexId    = getDescriptorArrayIndex(op);

    // As upstream, this is wrong for arrays of constant buffers that are declared as storage
    // buffers
    const uint32t PtrTypeId =
      getIdForPtrType(TypeId,
                      op.getType() == ir::ScalarType::kCbv ? spv::StorageClassUniform
                                                           : spv::StorageClassStorageBuffer);

    if (IndexId == 0U) {
      // No access chain needed, chain into buffer directly
      setIdForDef(op.getDef(), ResourceId);
    } else {
      // Access chain into the descriptor array as necessary, then let subsequent access chain
      // address the buffer element itself
      pushOp(m_code, spv::OpAccessChain, PtrTypeId, Id, ResourceId, IndexId);
    }
  } else {
    // Loading image or sampler descriptors outside of the block where they are used is technically
    // against spec, but vkd3d-proton has been relying on this for years, so it should be safe to do
    const uint32t PtrId = getImageDescriptorPointer(op);
    pushOp(m_code, spv::OpLoad, TypeId, Id, PtrId);

    decorateNonUniform(op.getFlags(), Id);
  }
}

auto SpirvBuilder::getDescriptorArrayIndex(const ir::Op& op) -> uint32t {
  if (getDescriptorArraySize(m_builder->getOpForOperand(op, 0U)) == 1U) {
    return 0U;
  }

  if (op.getFlags().test(ir::OpFlag::kNonUniform)) {
    enableCapability(spv::CapabilityShaderNonUniform);
  }

  return getIdForOperand(op, 1U);
}

auto SpirvBuilder::getDescriptorArraySize(const ir::Op& op) const -> uint32t {
  // Counters use the array size of the UAV they belong to
  const ir::Op& bindingOp =
    op.getOpCode() == ir::OpCode::kDclUavCounter ? m_builder->getOpForOperand(op, 1U) : op;

  return bindingOp.getOperand(3U).as<uint32t>();
}

void SpirvBuilder::decorateNonUniform(ir::OpFlags flags, uint32t id) {
  if (flags.test(ir::OpFlag::kNonUniform)) {
    pushOp(m_decorations, spv::OpDecorate, id, spv::DecorationNonUniform);
  }
}

auto SpirvBuilder::getUavCoherentScope(ir::UavFlags flags) const -> spv::Scope {
  if (flags.any(ir::UavFlag::kReadOnly, ir::UavFlag::kWriteOnly)) {
    return spv::ScopeInvocation;
  }

  if (flags.test(ir::UavFlag::kCoherent)) {
    return spv::ScopeQueueFamily;
  }

  return m_stage == ir::ShaderStage::kCompute ? spv::ScopeWorkgroup : spv::ScopeInvocation;
}

void SpirvBuilder::emitBufferLoad(const ir::Op& op) {
  // Get op that loaded the descriptor, and the resource declaration
  const ir::Op& descriptorOp = m_builder->getOpForOperand(op, 0U);
  const ir::Op& dclOp        = m_builder->getOpForOperand(descriptorOp, 0U);

  const uint32t Id           = getIdForDef(op.getDef());

  if (declaresPlainBufferResource(dclOp)) {
    const bool bIsUniform =
      descriptorOp.getType() == ir::ScalarType::kCbv && !isStorageBufferCbv(dclOp);

    emitPlainBufferLoad({
     .op           = &op,
     .descriptorOp = &descriptorOp,
     .dclOp        = &dclOp,
     .address      = op.getOperand(1U).as<ir::SsaDef>(),
     .storageClass = bIsUniform ? spv::StorageClassUniform : spv::StorageClassStorageBuffer,
    });
  } else {
    // Set up image operands analogous to the memory operands for plain buffers
    SpirvImageOperands imageOperands;

    if (descriptorOp.getType() == ir::ScalarType::kUav) {
      setUavImageReadOperands(imageOperands, dclOp, op);
    }

    emitImageRead(op, getIdForOperand(op, 1U), imageOperands);
  }

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitPlainBufferLoad(const BufferAccess& access) {
  const ir::Op&   op            = *access.op;
  const ir::Op&   descriptorOp  = *access.descriptorOp;
  const uint32t   Id            = getIdForDef(op.getDef());

  const ir::Type  AddressedType = traverseType(access.dclOp->getType(), access.address);
  const ir::Type& accessType    = op.getType();

  assert(!op.getFlags().test(ir::OpFlag::kSparseFeedback));
  assert(
    AddressedType == accessType || (AddressedType.isScalarType() && accessType.isVectorType()));

  // Set up memory operands depending on the resource type
  SpirvMemoryOperands memoryOperands;

  if (descriptorOp.getType() == ir::ScalarType::kUav) {
    const ir::UavFlags Flags = getUavFlags(*access.dclOp);

    if (getUavCoherentScope(Flags) != spv::ScopeInvocation) {
      memoryOperands.addFlag(spv::MemoryAccessNonPrivatePointerMask);
    }

    if (!Flags.test(ir::UavFlag::kReadOnly) && op.getFlags().test(ir::OpFlag::kPrecise)) {
      memoryOperands.addFlag(spv::MemoryAccessVolatileMask);
    }
  }

  // Emit access chains for loading the requested data. If the type does not match, we need to emit
  // multiple loads and assemble a vector later.
  SmallVector<uint32t, kMaxVectorSize> ptrIds;
  const bool                           bIsRaw = useRawAccessChain(access);

  if (bIsRaw) {
    ptrIds.push_back(emitRawAccessChainNv(access, accessType));
    memoryOperands.setAlignment(getAccessAlignment(op.getOperand(2U).as<uint32t>(), accessType));
  } else {
    const uint32t Count =
      AddressedType == accessType ? 1U : accessType.getBaseType(0U).getVectorSize();

    for (uint32t i = 0U; i < Count; i++) {
      ptrIds.push_back(emitBufferAccessChain(access, i));
    }
  }

  // Emit actual loads
  const uint32t LoadTypeId = getIdForType(bIsRaw ? accessType : AddressedType);
  SmallVector<uint32t, kMaxVectorSize> loadIds;

  for (const uint32t PtrId : ptrIds) {
    loadIds.push_back(ptrIds.size() > 1U ? allocId() : Id);

    decorateNonUniform(descriptorOp.getFlags(), PtrId);
    emitLoad(LoadTypeId, loadIds.back(), PtrId, memoryOperands);
  }

  // Assemble composite if necessary
  if (loadIds.size() > 1U) {
    m_code.push_back(makeOpcodeToken(spv::OpCompositeConstruct, 3U + loadIds.size()));
    m_code.push_back(getIdForType(accessType));
    m_code.push_back(Id);
    m_code.insert(m_code.end(), loadIds.begin(), loadIds.end());
  }
}

void SpirvBuilder::emitBufferStore(const ir::Op& op) {
  // Get op that loaded the descriptor, and the resource declaration
  const ir::Op& descriptorOp = m_builder->getOpForOperand(op, 0U);
  const ir::Op& dclOp        = m_builder->getOpForOperand(descriptorOp, 0U);

  if (declaresPlainBufferResource(dclOp)) {
    emitPlainBufferStore({
     .op           = &op,
     .descriptorOp = &descriptorOp,
     .dclOp        = &dclOp,
     .address      = op.getOperand(1U).as<ir::SsaDef>(),
     .storageClass = spv::StorageClassStorageBuffer,
    });
  } else {
    emitImageWrite(
      dclOp, getIdForDef(descriptorOp.getDef()), getIdForOperand(op, 1U), getIdForOperand(op, 2U));
  }
}

void SpirvBuilder::emitPlainBufferStore(const BufferAccess& access) {
  const ir::Op&   op            = *access.op;
  const ir::Op&   valueOp       = m_builder->getOpForOperand(op, 2U);

  const ir::Type  AddressedType = traverseType(access.dclOp->getType(), access.address);
  const ir::Type& accessType    = valueOp.getType();

  assert(
    AddressedType == accessType || (AddressedType.isScalarType() && accessType.isVectorType()));

  // Set up memory operands depending on resource usage
  SpirvMemoryOperands memoryOperands;

  if (getUavCoherentScope(getUavFlags(*access.dclOp)) != spv::ScopeInvocation) {
    memoryOperands.addFlag(spv::MemoryAccessNonPrivatePointerMask);
  }

  // Pairs of access chains and values to store
  SmallVector<dakt::pair<uint32t, uint32t>, kMaxVectorSize> stores;

  if (useRawAccessChain(access)) {
    const uint32t PtrId = emitRawAccessChainNv(access, accessType);

    memoryOperands.setAlignment(getAccessAlignment(op.getOperand(3U).as<uint32t>(), accessType));
    stores.emplace_back(PtrId, getIdForDef(valueOp.getDef()));
  } else if (AddressedType == accessType) {
    // Trivial case, we can emit a single store
    const uint32t PtrId = emitBufferAccessChain(access, 0U);
    stores.emplace_back(PtrId, getIdForDef(valueOp.getDef()));
  } else {
    // Extract scalars from vector and scalarize access chains
    for (uint32t i = 0U; i < accessType.getBaseType(0U).getVectorSize(); i++) {
      const uint32t PtrId = emitBufferAccessChain(access, i);
      stores.emplace_back(PtrId, emitExtractComponent(valueOp.getDef(), i));
    }
  }

  for (const auto& [PtrId, ValueId] : stores) {
    decorateNonUniform(access.descriptorOp->getFlags(), PtrId);
    emitStore(PtrId, ValueId, memoryOperands);
  }
}

void SpirvBuilder::emitBufferQuery(const ir::Op& op) {
  // Get op that loaded the descriptor, and the resource declaration
  const ir::Op& descriptorOp = m_builder->getOpForOperand(op, 0U);
  const uint32t Id           = getIdForDef(op.getDef());

  if (declaresPlainBufferResource(m_builder->getOpForOperand(descriptorOp, 0U))) {
    // Length of the runtime array, which is the first member of the wrapper struct
    pushOp(m_code,
           spv::OpArrayLength,
           getIdForType(op.getType()),
           Id,
           getIdForDef(descriptorOp.getDef()),
           0U);
  } else {
    enableCapability(spv::CapabilityImageQuery);

    pushOp(m_code,
           spv::OpImageQuerySize,
           getIdForType(op.getType()),
           Id,
           getIdForDef(descriptorOp.getDef()));
  }
}

void SpirvBuilder::emitBufferAtomic(const ir::Op& op) {
  // Get op that loaded the descriptor, and the resource declaration
  const ir::Op& descriptorOp = m_builder->getOpForOperand(op, 0U);
  const ir::Op& dclOp        = m_builder->getOpForOperand(descriptorOp, 0U);

  const auto    Address      = op.getOperand(1U).as<ir::SsaDef>();
  const auto    OperandDef   = op.getOperand(2U).as<ir::SsaDef>();

  const uint32t Id           = getIdForDef(op.getDef());

  if (!declaresPlainBufferResource(dclOp)) {
    emitTexelAtomic(op, getIdForDef(Address), OperandDef);
    return;
  }

  const ir::Type Type = traverseType(dclOp.getType(), Address);
  assert(Type.isScalarType());

  // Emit access chain, this will always point to a scalar
  const uint32t PtrId = emitBufferAccessChain(
    {
     .op           = &op,
     .descriptorOp = &descriptorOp,
     .dclOp        = &dclOp,
     .address      = Address,
     .storageClass = spv::StorageClassStorageBuffer,
    },
    0U);

  decorateNonUniform(descriptorOp.getFlags(), PtrId);
  emitAtomic(op, Type, Id, OperandDef, PtrId, spv::ScopeQueueFamily);
}

void SpirvBuilder::emitPointer(const ir::Op& op) {
  const uint32t Id     = getIdForDef(op.getDef());
  const uint32t TypeId = getIdForBdaType(op.getType(), op.getOperand(1U).as<ir::UavFlags>());

  pushOp(m_code, spv::OpBitcast, TypeId, Id, getIdForOperand(op, 0U));

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitMemoryLoad(const ir::Op& op) {
  const ir::Op&             ptrOp          = m_builder->getOpForOperand(op, 0U);
  const SpirvMemoryOperands MemoryOperands = getPointerMemoryOperands(op, ptrOp);
  const uint32t             PtrId          = emitPointerAccessChain(op, ptrOp);
  const uint32t             Id             = getIdForDef(op.getDef());

  emitLoad(getIdForType(op.getType()), Id, PtrId, MemoryOperands);

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitMemoryStore(const ir::Op& op) {
  const ir::Op&             ptrOp          = m_builder->getOpForOperand(op, 0U);
  const SpirvMemoryOperands MemoryOperands = getPointerMemoryOperands(op, ptrOp);
  const uint32t             PtrId          = emitPointerAccessChain(op, ptrOp);

  emitStore(PtrId, getIdForOperand(op, 2U), MemoryOperands);
}

void SpirvBuilder::emitMemoryAtomic(const ir::Op& op) {
  const ir::Op&  ptrOp = m_builder->getOpForOperand(op, 0U);
  const ir::Type Type  = traverseType(ptrOp.getType(), op.getOperand(1U).as<ir::SsaDef>());
  const uint32t  PtrId = emitPointerAccessChain(op, ptrOp);

  emitAtomic(op,
             Type,
             getIdForDef(op.getDef()),
             op.getOperand(2U).as<ir::SsaDef>(),
             PtrId,
             spv::ScopeQueueFamily);
}

auto SpirvBuilder::getPointerMemoryOperands(const ir::Op& op, const ir::Op& ptrOp) const
  -> SpirvMemoryOperands {
  SpirvMemoryOperands operands;
  operands.setAlignment(op.getOperand(op.getFirstLiteralOperandIndex()).as<uint32t>());

  if (getUavCoherentScope(ptrOp.getOperand(1U).as<ir::UavFlags>()) != spv::ScopeInvocation) {
    operands.addFlag(spv::MemoryAccessNonPrivatePointerMask);
  }

  return operands;
}

void SpirvBuilder::emitCounterAtomic(const ir::Op& op) {
  const ir::Op& descriptorOp = m_builder->getOpForOperand(op, 0U);
  const ir::Op& dclOp        = m_builder->getOpForOperand(descriptorOp, 0U);

  const uint32t PtrId        = emitAccessChain(getAccessChainOp(op),
                                               spv::StorageClassStorageBuffer,
                                               dclOp.getType(),
                                               getIdForDef(descriptorOp.getDef()),
                                               ir::SsaDef(),
                                               0U,
                                               true);

  decorateNonUniform(descriptorOp.getFlags(), PtrId);

  const uint32t Id = getIdForDef(op.getDef());

  // For counter decrement, we need to return the new value
  const bool bIsDecrement =
    op.getOperand(op.getFirstLiteralOperandIndex()).as<ir::AtomicOp>() == ir::AtomicOp::kDec;
  const uint32t AtomicId = bIsDecrement ? allocId() : Id;

  emitAtomic(op, dclOp.getType(), AtomicId, ir::SsaDef(), PtrId, spv::ScopeQueueFamily);

  if (bIsDecrement) {
    pushOp(m_code, spv::OpISub, getIdForType(op.getType()), Id, AtomicId, makeConstU32(1U));
  }
}

void SpirvBuilder::emitLdsAtomic(const ir::Op& op) {
  // Trivially traverse LDS type and emit atomic operation
  const ir::Op& dclOp   = m_builder->getOpForOperand(op, 0U);
  const auto    Address = op.getOperand(1U).as<ir::SsaDef>();
  const uint32t PtrId   = emitAccessChain(getAccessChainOp(op),
                                          spv::StorageClassWorkgroup,
                                          dclOp.getType(),
                                          getIdForDef(dclOp.getDef()),
                                          Address,
                                          0U,
                                          false);

  emitAtomic(op,
             traverseType(dclOp.getType(), Address),
             getIdForDef(op.getDef()),
             op.getOperand(2U).as<ir::SsaDef>(),
             PtrId,
             spv::ScopeWorkgroup);
}

void SpirvBuilder::emitAtomic(const ir::Op&   op,
                              const ir::Type& type,
                              uint32t         id,
                              ir::SsaDef      operandDef,
                              uint32t         ptrId,
                              spv::Scope      scope) {
  assert(op.getType().isVoidType() || op.getType() == type);

  // Pointer, scope, memory semantics and opcode token
  constexpr uint32t  kBaseWordCount = 4U;

  const auto         Operation = op.getOperand(op.getFirstLiteralOperandIndex()).as<ir::AtomicOp>();
  const AtomicOpInfo Info      = getAtomicOpInfo(Operation);

  assert(m_builder->getOp(operandDef).getType()
         == (Info.argCount != 0U ? ir::BasicType(type.getBaseType(0U).getBaseType(), Info.argCount)
                                 : ir::BasicType()));

  // Decompose composite arg
  dakt::array<uint32t, 2> argIds = {};

  for (uint32t i = 0U; i < Info.argCount; i++) {
    argIds[i] = emitExtractComponent(operandDef, i);
  }

  const bool bHasResult = Operation != ir::AtomicOp::kStore;
  const bool bIsCompare = Operation == ir::AtomicOp::kCompareExchange;

  // Stores have no result type and ID, and compare-exchange has two sets of memory semantics
  m_code.push_back(makeOpcodeToken(
    Info.opCode, kBaseWordCount + Info.argCount + (bHasResult ? 2U : 0U) + (bIsCompare ? 1U : 0U)));

  if (bHasResult) {
    m_code.push_back(getIdForType(type));
    m_code.push_back(id);
  }

  m_code.push_back(ptrId);
  m_code.push_back(makeConstU32(scope));
  m_code.push_back(makeConstU32(spv::MemorySemanticsMaskNone));

  if (bIsCompare) {
    m_code.push_back(makeConstU32(spv::MemorySemanticsMaskNone));

    // Operands are in reverse order here
    m_code.push_back(argIds[1U]);
    m_code.push_back(argIds[0U]);
  } else if (Info.argCount != 0U) {
    m_code.push_back(argIds[0U]);
  }

  emitDebugName(op.getDef(), id);
}

void SpirvBuilder::emitLoadVariable(const ir::Op& op) {
  const uint32t TypeId = getIdForType(op.getType());

  // Whether to index into a wrapper array
  bool hasWrapperArray = false;

  // Loading certain built-ins requires special care
  if (op.getOpCode() == ir::OpCode::kInputLoad) {
    const ir::Op& inputDcl = m_builder->getOpForOperand(op, 0U);

    if (inputDcl.getOpCode() == ir::OpCode::kDclInputBuiltIn) {
      const auto BuiltIn = inputDcl.getOperand(1U).as<ir::BuiltIn>();

      if (emitLoadBuiltIn(op, BuiltIn)) {
        return;
      }

      hasWrapperArray = BuiltIn == ir::BuiltIn::kSampleMask;
    }
  }

  // Load regular variable
  const uint32t       PtrId = emitVariableAccessChain(op, hasWrapperArray);
  const uint32t       Id    = getIdForDef(op.getDef());

  SpirvMemoryOperands memoryOperands;

  if (op.getOpCode() == ir::OpCode::kLdsLoad) {
    memoryOperands.addFlag(spv::MemoryAccessNonPrivatePointerMask);
  }

  emitLoad(TypeId, Id, PtrId, memoryOperands);

  // When loading a control point output in a hull shader, we need to ensure that a barrier is
  // properly inserted
  if (m_stage == ir::ShaderStage::kHull && op.getOpCode() == ir::OpCode::kOutputLoad) {
    m_tess_control.needsIoBarrier |= !isPatchConstant(m_builder->getOpForOperand(op, 0U));
  }

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitStoreVariable(const ir::Op& op) {
  const ir::Op& dclOp                  = m_builder->getOpForOperand(op, 0U);

  // Whether to index into a wrapper array
  const bool          bHasWrapperArray = dclOp.getOpCode()
                                         == ir::OpCode::kDclOutputBuiltIn
                                         && dclOp.getOperand(1U).as<ir::BuiltIn>()
                                         == ir::BuiltIn::kSampleMask;

  const uint32t       PtrId            = emitVariableAccessChain(op, bHasWrapperArray);

  SpirvMemoryOperands memoryOperands;

  if (op.getOpCode() == ir::OpCode::kLdsStore) {
    memoryOperands.addFlag(spv::MemoryAccessNonPrivatePointerMask);
  }

  emitStore(PtrId, getIdForOperand(op, 2U), memoryOperands);
}

auto SpirvBuilder::emitLoadBuiltIn(const ir::Op& op, ir::BuiltIn builtIn) -> bool {
  switch (builtIn) {
    case ir::BuiltIn::kVertexId: emitLoadDrawParameter(op, m_draw_params.baseVertexId); return true;

    case ir::BuiltIn::kInstanceId:
      emitLoadDrawParameter(op, m_draw_params.baseInstanceId);
      return true;

    case ir::BuiltIn::kGsVertexCountIn:
      emitLoadBuiltInConstant(op, makeConstU32(m_geometry.inputVertices));
      return true;

    case ir::BuiltIn::kTessFactorLimit:
      emitLoadBuiltInConstant(op, makeConstF32(m_options.maxTessFactor));
      return true;

    case ir::BuiltIn::kSamplePosition: emitLoadSamplePosition(op); return true;

    default                          : return false;
  }
}

void SpirvBuilder::emitLoadDrawParameter(const ir::Op& op, uint32t baseVarId) {
  // Can't index into scalar built-ins
  assert(!op.getOperand(1U).as<ir::SsaDef>());

  // The actual built-ins are declared as signed integers
  const uint32t IntTypeId = getIdForType(ir::ScalarType::kI32);

  const uint32t IndexId   = allocId();
  const uint32t BaseId    = allocId();

  pushOp(m_code, spv::OpLoad, IntTypeId, IndexId, getIdForOperand(op, 0U));
  pushOp(m_code, spv::OpLoad, IntTypeId, BaseId, baseVarId);

  // Subtract base index and return the correct type
  const uint32t ResultTypeId = getIdForType(op.getType());
  const uint32t Id           = getIdForDef(op.getDef());

  pushOp(m_code, spv::OpISub, ResultTypeId, Id, IndexId, BaseId);
}

void SpirvBuilder::emitLoadBuiltInConstant(const ir::Op& op, uint32t constantId) {
  if (hasIdForDef(op.getDef())) {
    pushOp(
      m_code, spv::OpCopyObject, getIdForType(op.getType()), getIdForDef(op.getDef()), constantId);
  } else {
    setIdForDef(op.getDef(), constantId);
  }
}

void SpirvBuilder::emitLoadSamplePosition(const ir::Op& op) {
  // In Vulkan, the built-in returns sample positions inside the [0..1] pixel grid, but we need to
  // offset it to [-0.5..0.5]
  constexpr float kPixelCenter = 0.5F;

  // Load requested components
  const ir::BasicType Type     = op.getType().getBaseType(0U);
  const uint32t       TypeId   = getIdForType(op.getType());
  const uint32t       PtrId    = emitVariableAccessChain(op, false);
  const uint32t       LoadId   = allocId();

  pushOp(m_code, spv::OpLoad, TypeId, LoadId, PtrId);

  // Build offset to subtract
  uint32t offsetId = makeConstWord(Type.getBaseType(), dakt::bit_cast<uint32t>(kPixelCenter));

  if (Type.isVector()) {
    SpirvConstant constant = {.op = spv::OpConstantComposite, .typeId = TypeId};

    for (uint32t i = 0U; i < Type.getVectorSize(); i++) {
      constant.constituents[i] = offsetId;
    }

    offsetId = getIdForConstant(constant, Type.getVectorSize());
  }

  const uint32t Id = getIdForDef(op.getDef());
  pushOp(m_code, spv::OpFSub, TypeId, Id, LoadId, offsetId);

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitLoad(uint32t                    typeId,
                            uint32t                    id,
                            uint32t                    ptrId,
                            const SpirvMemoryOperands& operands) {
  // Opcode token and the three IDs
  constexpr uint32t kBaseWordCount = 4U;

  m_code.push_back(makeOpcodeToken(spv::OpLoad, kBaseWordCount + operands.getWordCount()));
  m_code.push_back(typeId);
  m_code.push_back(id);
  m_code.push_back(ptrId);
  operands.pushTo(m_code);
}

void SpirvBuilder::emitStore(uint32t ptrId, uint32t valueId, const SpirvMemoryOperands& operands) {
  m_code.push_back(makeOpcodeToken(spv::OpStore, 3U + operands.getWordCount()));
  m_code.push_back(ptrId);
  m_code.push_back(valueId);
  operands.pushTo(m_code);
}

auto SpirvBuilder::emitVariableAccessChain(const ir::Op& op, bool wrapped) -> uint32t {
  const ir::Op& dclOp = m_builder->getOpForOperand(op, 0U);

  return emitAccessChain(getAccessChainOp(op),
                         getVariableStorageClass(op),
                         dclOp.getType(),
                         getIdForDef(dclOp.getDef()),
                         op.getOperand(1U).as<ir::SsaDef>(),
                         0U,
                         wrapped);
}

auto SpirvBuilder::emitBufferAccessChain(const BufferAccess& access, uint32t component) -> uint32t {
  return emitAccessChain(getAccessChainOp(*access.op),
                         access.storageClass,
                         access.dclOp->getType(),
                         getIdForDef(access.descriptorOp->getDef()),
                         access.address,
                         component,
                         !access.dclOp->getType().isStructType());
}

auto SpirvBuilder::emitPointerAccessChain(const ir::Op& op, const ir::Op& ptrOp) -> uint32t {
  return emitAccessChain(getAccessChainOp(op),
                         spv::StorageClassPhysicalStorageBuffer,
                         ptrOp.getType(),
                         getIdForDef(ptrOp.getDef()),
                         op.getOperand(1U).as<ir::SsaDef>(),
                         0U,
                         !ptrOp.getType().isStructType());
}

auto SpirvBuilder::emitAccessChain(spv::Op           op,
                                   spv::StorageClass storageClass,
                                   const ir::Type&   baseType,
                                   uint32t           baseId,
                                   ir::SsaDef        address,
                                   uint32t           offset,
                                   bool              wrapped) -> uint32t {
  // Opcode token, pointer type, result and base
  constexpr uint32t kBaseWordCount = 4U;

  if (!address && !wrapped) {
    return baseId;
  }

  // Declare resulting pointer type
  const uint32t PtrTypeId =
    getIdForPtrType(getIdForType(traverseType(baseType, address)), storageClass);
  const uint32t      Id = allocId();

  AccessChainIndices indexIds;

  if (wrapped) {
    indexIds.push_back(makeConstU32(0U));
  }

  if (address) {
    pushAccessChainIndices(indexIds, address, offset);
  }

  m_code.push_back(makeOpcodeToken(op, kBaseWordCount + indexIds.size()));
  m_code.push_back(PtrTypeId);
  m_code.push_back(Id);
  m_code.push_back(baseId);
  m_code.insert(m_code.end(), indexIds.begin(), indexIds.end());
  return Id;
}

void SpirvBuilder::pushAccessChainIndices(AccessChainIndices& indexIds,
                                          ir::SsaDef          address,
                                          uint32t             offset) {
  // We already validated that this is an integer scalar or vector when traversing the type
  const ir::Op&       addressOp   = m_builder->getOp(address);
  const ir::BasicType AddressType = addressOp.getType().getBaseType(0U);

  if (AddressType.isScalar()) {
    // Scalar operand, can use directly no matter what it is
    indexIds.push_back(emitAddressOffset(address, offset));
    return;
  }

  // The offset applies to the last index
  const uint32t LastIndex = AddressType.getVectorSize() - 1U;

  if (addressOp.isConstant()) {
    // Unroll constant operands if possible
    for (uint32t i = 0U; i <= LastIndex; i++) {
      indexIds.push_back(
        makeConstU32(addressOp.getOperand(i).as<uint32t>() + (i == LastIndex ? offset : 0U)));
    }
  } else if (addressOp.getOpCode() == ir::OpCode::kCompositeConstruct) {
    // Unroll vector operands if possible
    for (uint32t i = 0U; i <= LastIndex; i++) {
      indexIds.push_back(
        emitAddressOffset(addressOp.getOperand(i).as<ir::SsaDef>(), i == LastIndex ? offset : 0U));
    }
  } else {
    // Dynamically extract vector components
    const uint32t ScalarTypeId = getIdForType(AddressType.getBaseType());
    const uint32t AddressId    = getIdForDef(address);

    for (uint32t i = 0U; i <= LastIndex; i++) {
      indexIds.push_back(allocId());
      pushOp(m_code, spv::OpCompositeExtract, ScalarTypeId, indexIds.back(), AddressId, i);
    }

    if (offset != 0U) {
      const uint32t OffsetId = allocId();

      pushOp(m_code, spv::OpIAdd, ScalarTypeId, OffsetId, indexIds.back(), makeConstU32(offset));
      indexIds.back() = OffsetId;
    }
  }
}

auto SpirvBuilder::emitAddressOffset(ir::SsaDef def, uint32t offset) -> uint32t {
  if (offset == 0U) {
    return getIdForDef(def);
  }

  const ir::Op& op = m_builder->getOp(def);
  assert(op.getType().isScalarType());

  if (op.isConstant()) {
    return makeConstU32(op.getOperand(0U).as<uint32t>() + offset);
  }

  const uint32t TypeId = getIdForType(op.getType());
  const uint32t Id     = allocId();

  pushOp(m_code, spv::OpIAdd, TypeId, Id, getIdForDef(def), makeConstU32(offset));
  return Id;
}

auto SpirvBuilder::useRawAccessChain(const BufferAccess& access) const -> bool {
  return m_options.nvRawAccessChains && access.descriptorOp->getType() != ir::ScalarType::kCbv;
}

auto SpirvBuilder::emitRawAccessChainNv(const BufferAccess& access, const ir::Type& type)
  -> uint32t {
  enableCapability(spv::CapabilityRawAccessChainsNV);

  const ir::Op& addressOp = m_builder->getOp(access.address);
  const uint32t BaseId    = getIdForDef(access.descriptorOp->getDef());

  // We can load and store any suitable scalar or vector type directly
  const uint32t PtrTypeId = getIdForPtrType(getIdForType(type), access.storageClass);
  const uint32t Id        = allocId();

  // Resource declarations must be an array or nested array
  assert(access.dclOp->getType().isUnboundedArray());
  const ir::Type ElementType = access.dclOp->getType().getSubType(0U);

  if (getResourceKind(*access.dclOp) == ir::ResourceKind::kBufferRaw) {
    assert(ElementType.isScalarType() && addressOp.getType().isScalarType());

    // Compute byte offset from the given element index
    const uint32t ByteOffsetId = emitRawElementAddress(addressOp, ElementType.byteSize());
    const uint32t NullId       = makeConstU32(0U);

    pushOp(m_code,
           spv::OpRawAccessChainNV,
           PtrTypeId,
           Id,
           BaseId,
           NullId,
           NullId,
           ByteOffsetId,
           spv::RawAccessChainOperandsRobustnessPerComponentNVMask);
  } else {
    assert(getResourceKind(*access.dclOp) == ir::ResourceKind::kBufferStructured);
    assert(addressOp.getType().isBasicType());

    // Compute structure index and byte offset into the structure
    const uint32t StrideId     = makeConstU32(ElementType.byteSize());
    const uint32t ElementId    = emitRawElementAddress(addressOp, 1U);
    const uint32t ByteOffsetId = emitStructuredByteOffset(addressOp, ElementType);

    pushOp(m_code,
           spv::OpRawAccessChainNV,
           PtrTypeId,
           Id,
           BaseId,
           StrideId,
           ElementId,
           ByteOffsetId,
           spv::RawAccessChainOperandsRobustnessPerElementNVMask);
  }

  return Id;
}

auto SpirvBuilder::emitRawElementAddress(const ir::Op& op, uint32t stride) -> uint32t {
  assert(op.getType().isBasicType());

  const dakt::optional<uint32t> ConstantIndex = getConstantIndex(op, 0U);

  if (ConstantIndex) {
    return makeConstU32(*ConstantIndex * stride);
  }

  uint32t baseId = 0U;

  if (op.getType().isScalarType()) {
    // Use scalar index type as-is
    baseId = getIdForDef(op.getDef());
  } else {
    baseId = emitExtractComponent(op.getDef(), 0U);
  }

  if (stride == 1U) {
    return baseId;
  }

  // Multiply index value with stride if necessary
  const uint32t Id = allocId();

  pushOp(m_code, spv::OpIMul, getIdForType(ir::ScalarType::kU32), Id, baseId, makeConstU32(stride));
  return Id;
}

auto SpirvBuilder::emitStructuredByteOffset(const ir::Op& op, ir::Type type) -> uint32t {
  assert(op.getType().isBasicType());

  const ir::Type IndexType   = op.getType().getSubType(0U);

  uint32t        constOffset = 0U;
  uint32t        resultId    = 0U;

  for (uint32t i = 1U; i < op.getType().getBaseType(0U).getVectorSize(); i++) {
    const dakt::optional<uint32t> MemberIdx = getConstantIndex(op, i);

    if (MemberIdx) {
      // We can trivially determine the byte offset
      constOffset += type.byteOffset(*MemberIdx);
      type         = type.getSubType(*MemberIdx);
      continue;
    }

    assert(type.isArrayType());
    type                  = type.getSubType(0U);

    // Extract array index from component vector
    const uint32t IndexId = allocId();
    pushOp(m_code,
           spv::OpCompositeExtract,
           getIdForType(IndexType),
           IndexId,
           getIdForDef(op.getDef()),
           i);

    // Multiply with byte stride of the element type
    const uint32t OffsetId = allocId();
    pushOp(m_code,
           spv::OpIMul,
           getIdForType(IndexType),
           OffsetId,
           IndexId,
           makeConstU32(type.byteSize()));

    if (resultId != 0U) {
      const uint32t SumId = allocId();
      pushOp(m_code, spv::OpIAdd, getIdForType(IndexType), SumId, resultId, OffsetId);
      resultId = SumId;
    } else {
      resultId = OffsetId;
    }
  }

  if (resultId == 0U) {
    return makeConstU32(constOffset);
  }

  if (constOffset == 0U) {
    return resultId;
  }

  const uint32t SumId = allocId();
  pushOp(m_code, spv::OpIAdd, getIdForType(IndexType), SumId, resultId, makeConstU32(constOffset));
  return SumId;
}

auto SpirvBuilder::getConstantIndex(const ir::Op& addressOp, uint32t component) const
  -> dakt::optional<uint32t> {
  if (addressOp.isConstant()) {
    return addressOp.getOperand(component).as<uint32t>();
  }

  if (addressOp.getOpCode() == ir::OpCode::kCompositeConstruct) {
    const ir::Op& componentOp = m_builder->getOpForOperand(addressOp, component);

    if (componentOp.isConstant()) {
      assert(componentOp.getType().isScalarType());
      return componentOp.getOperand(0U).as<uint32t>();
    }
  }

  return dakt::nullopt;
}

auto SpirvBuilder::traverseType(ir::Type type, ir::SsaDef address) const -> ir::Type {
  if (!address) {
    return type;
  }

  const ir::Op& addressOp = m_builder->getOp(address);
  assert(addressOp.getType().isBasicType() && addressOp.getType().getBaseType(0U).isIntType());

  for (uint32t i = 0U; i < addressOp.getType().getBaseType(0U).getVectorSize(); i++) {
    const dakt::optional<uint32t> Index = getConstantIndex(addressOp, i);

    // Only arrays can be indexed dynamically, and all their elements have the same type
    assert(Index || type.isArrayType());
    type = type.getSubType(Index.value_or(0U));
  }

  return type;
}

} // namespace dxbc_spv::spirv

DAKTLIB_END_NAMESPACE_SWVK
