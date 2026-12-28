/// @file builder_type.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Translates the intermediate representation to a SPIR-V module: types, constants and IDs
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <bit>
#include <cassert>
#include <utility>

#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/types.hxx>
#include <spirv/include.hxx>
#include <util/bit.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::spirv {

namespace {

/// Number of struct members that are collected without allocating memory
constexpr usize kMaxEmbeddedMembers = 16U;

/// @returns The capability that a scalar type needs, or @c CapabilityShader if it is a basic one
auto getTypeCapability(ir::ScalarType type) -> spv::Capability {
  switch (type) {
    case ir::ScalarType::kI8:
    case ir::ScalarType::kU8 : return spv::CapabilityInt8;

    case ir::ScalarType::kI16:
    case ir::ScalarType::kU16: return spv::CapabilityInt16;

    case ir::ScalarType::kI64:
    case ir::ScalarType::kU64: return spv::CapabilityInt64;

    case ir::ScalarType::kF16: return spv::CapabilityFloat16;
    case ir::ScalarType::kF64: return spv::CapabilityFloat64;

    default                  : return spv::CapabilityShader;
  }
}

} // namespace

void SpirvBuilder::setIdForDef(ir::SsaDef def, uint32t id) {
  if (def) {
    m_def_ids[def.getId()] = id;
  }
}

auto SpirvBuilder::hasIdForDef(ir::SsaDef def) const -> bool {
  return def && m_def_ids[def.getId()] != 0U;
}

auto SpirvBuilder::getIdForDef(ir::SsaDef def) -> uint32t {
  if (!def) {
    return 0U;
  }

  uint32t& id = m_def_ids[def.getId()];

  if (id == 0U) {
    id = allocId();
  }

  return id;
}

auto SpirvBuilder::getIdForOperand(const ir::Op& op, uint32t index) -> uint32t {
  return getIdForDef(op.getOperand(index).as<ir::SsaDef>());
}

void SpirvBuilder::pushOperandIds(const ir::Op& op, uint32t firstIndex) {
  for (uint32t i = firstIndex; i < op.getOperandCount(); i++) {
    m_code.push_back(getIdForOperand(op, i));
  }
}

auto SpirvBuilder::getIdForType(const ir::Type& type) -> uint32t {
  const auto Entry = m_types.find(type);

  if (Entry != m_types.end()) {
    return Entry->second;
  }

  const uint32t Id = defType(type, false);
  m_types.insert_or_assign(type, Id);
  return Id;
}

auto SpirvBuilder::getIdForType(ir::BasicType type) -> uint32t {
  return getIdForType(ir::Type(type));
}

auto SpirvBuilder::getIdForType(ir::ScalarType type) -> uint32t {
  return getIdForType(ir::Type(type));
}

auto SpirvBuilder::defType(const ir::Type& type, bool explicitLayout, ir::SsaDef dclOp) -> uint32t {
  // Don't re-declare non-aggregate types. We may end up here if a resource declaration ends up
  // using a plain vector or scalar.
  if (type.isBasicType()) {
    const auto Entry = m_types.find(type);

    if (Entry != m_types.end()) {
      return Entry->second;
    }
  }

  const uint32t Id = allocId();

  if (type.isBasicType()) {
    m_types.insert_or_assign(type, Id);
  }

  if (type.isVoidType()) {
    pushOp(m_declarations, spv::OpTypeVoid, Id);
  } else if (type.isScalarType()) {
    defScalarType(type.getBaseType(0U), Id);
  } else if (type.isVectorType()) {
    const ir::BasicType Vector          = type.getBaseType(0U);
    const uint32t       ComponentTypeId = getIdForType(Vector.getBaseType());

    pushOp(m_declarations, spv::OpTypeVector, Id, ComponentTypeId, Vector.getVectorSize());
  } else if (type.isStructType()) {
    defStructType(type, Id, explicitLayout, dclOp);
  } else {
    assert(type.isArrayType());
    defArrayType(type, Id, explicitLayout, dclOp);
  }

  return Id;
}

void SpirvBuilder::defScalarType(ir::BasicType type, uint32t id) {
  assert(!type.isUnknownType() && !type.isMinPrecisionType());

  const uint32t BitWidth = ir::bitWidth(type.getBaseType());

  enableCapability(getTypeCapability(type.getBaseType()));

  if (type.isBoolType()) {
    pushOp(m_declarations, spv::OpTypeBool, id);
  } else if (type.isFloatType()) {
    pushOp(m_declarations, spv::OpTypeFloat, id, BitWidth);
  } else {
    assert(type.isIntType());
    pushOp(m_declarations, spv::OpTypeInt, id, BitWidth, type.isSignedIntType());
  }
}

void SpirvBuilder::defStructType(const ir::Type& type,
                                 uint32t         id,
                                 bool            explicitLayout,
                                 ir::SsaDef      dclOp) {
  SmallVector<uint32t, kMaxEmbeddedMembers> memberTypeIds;

  for (uint32t i = 0U; i < type.getStructMemberCount(); i++) {
    memberTypeIds.push_back(getIdForType(type.getBaseType(i)));

    if (explicitLayout) {
      pushOp(
        m_decorations, spv::OpMemberDecorate, id, i, spv::DecorationOffset, type.byteOffset(i));
    }
  }

  m_declarations.push_back(makeOpcodeToken(spv::OpTypeStruct, 2U + memberTypeIds.size()));
  m_declarations.push_back(id);
  m_declarations.insert(m_declarations.end(), memberTypeIds.begin(), memberTypeIds.end());

  if (m_options.includeDebugNames && dclOp) {
    emitDebugMemberNames(dclOp, id);
  }
}

void SpirvBuilder::defArrayType(const ir::Type& type,
                                uint32t         id,
                                bool            explicitLayout,
                                ir::SsaDef      dclOp) {
  const ir::Type ElementType   = type.getSubType(0U);
  const uint32t  ElementTypeId = explicitLayout && !ElementType.isBasicType()
                                   ? defType(ElementType, explicitLayout, dclOp)
                                   : getIdForType(ElementType);

  if (type.isSizedArray()) {
    pushOp(m_declarations,
           spv::OpTypeArray,
           id,
           ElementTypeId,
           makeConstU32(type.computeTopLevelMemberCount()));
  } else {
    pushOp(m_declarations, spv::OpTypeRuntimeArray, id, ElementTypeId);
  }

  if (explicitLayout) {
    pushOp(m_decorations, spv::OpDecorate, id, spv::DecorationArrayStride, ElementType.byteSize());
  }
}

auto SpirvBuilder::defStructWrapper(uint32t typeId) -> uint32t {
  const uint32t Id = allocId();

  pushOp(m_declarations, spv::OpTypeStruct, Id, typeId);
  pushOp(m_decorations, spv::OpMemberDecorate, Id, 0U, spv::DecorationOffset, 0U);
  return Id;
}

auto SpirvBuilder::getIdForPtrType(uint32t typeId, spv::StorageClass storageClass) -> uint32t {
  const auto [Entry, bIsNew] =
    m_ptr_types.try_emplace({.baseTypeId = typeId, .storageClass = storageClass});

  if (bIsNew) {
    Entry->second = allocId();
    pushOp(m_declarations, spv::OpTypePointer, Entry->second, storageClass, typeId);
  }

  return Entry->second;
}

auto SpirvBuilder::getIdForFuncType(const SpirvFunctionTypeKey& key) -> uint32t {
  const auto Entry = m_func_types.find(key);

  if (Entry != m_func_types.end()) {
    return Entry->second;
  }

  const uint32t ReturnTypeId = getIdForType(key.returnType);
  SmallVector<uint32t, SpirvFunctionTypeKey::kMaxEmbeddedParams> paramTypeIds;

  for (const ir::Type& type : key.paramTypes) {
    paramTypeIds.push_back(getIdForType(type));
  }

  const uint32t Id = allocId();

  m_declarations.push_back(makeOpcodeToken(spv::OpTypeFunction, 3U + paramTypeIds.size()));
  m_declarations.push_back(Id);
  m_declarations.push_back(ReturnTypeId);
  m_declarations.insert(m_declarations.end(), paramTypeIds.begin(), paramTypeIds.end());

  m_func_types.insert_or_assign(key, Id);
  return Id;
}

auto SpirvBuilder::getIdForImageType(const SpirvImageTypeKey& key) -> uint32t {
  // Whether this is a depth image, as far as SPIR-V is concerned
  constexpr uint32t kNoDepth = 0U;

  const auto [Entry, bIsNew] = m_image_types.try_emplace(key);

  if (bIsNew) {
    Entry->second = allocId();
    pushOp(m_declarations,
           spv::OpTypeImage,
           Entry->second,
           key.sampledTypeId,
           key.dim,
           kNoDepth,
           key.arrayed,
           key.ms,
           key.sampled,
           key.format);
  }

  return Entry->second;
}

auto SpirvBuilder::getIdForSamplerType() -> uint32t {
  if (m_sampler_type_id == 0U) {
    m_sampler_type_id = allocId();
    pushOp(m_declarations, spv::OpTypeSampler, m_sampler_type_id);
  }

  return m_sampler_type_id;
}

auto SpirvBuilder::getIdForSampledImageType(uint32t imageTypeId) -> uint32t {
  const auto [Entry, bIsNew] = m_sampled_image_types.try_emplace(imageTypeId);

  if (bIsNew) {
    Entry->second = allocId();
    pushOp(m_declarations, spv::OpTypeSampledImage, Entry->second, imageTypeId);
  }

  return Entry->second;
}

auto SpirvBuilder::getIdForBdaType(const ir::Type& type, ir::UavFlags flags) -> uint32t {
  const SpirvBdaTypeKey Key = {.type  = type,
                               .flags = flags & (ir::UavFlag::kReadOnly | ir::UavFlag::kWriteOnly)};

  const auto            Entry = m_bda_types.find(Key);

  if (Entry != m_bda_types.end()) {
    return Entry->second;
  }

  // Work out read-only or write-only state
  const spv::Decoration AccessDecoration =
    flags.test(ir::UavFlag::kReadOnly) ? spv::DecorationNonWritable : spv::DecorationNonReadable;

  uint32t typeId      = type.isBasicType() ? getIdForType(type) : defType(type, true);
  uint32t memberCount = type.getStructMemberCount();

  if (!type.isStructType()) {
    typeId      = defStructWrapper(typeId);
    memberCount = 1U;
  }

  if (!Key.flags.isClear()) {
    for (uint32t i = 0U; i < memberCount; i++) {
      pushOp(m_decorations, spv::OpMemberDecorate, typeId, i, AccessDecoration);
    }
  }

  pushOp(m_decorations, spv::OpDecorate, typeId, spv::DecorationBlock);

  const uint32t PtrTypeId = getIdForPtrType(typeId, spv::StorageClassPhysicalStorageBuffer);

  m_bda_types.insert_or_assign(Key, PtrTypeId);
  return PtrTypeId;
}

void SpirvBuilder::emitConstant(const ir::Op& op) {
  uint32t operandIndex = 0U;

  // Deduplicate constants once more and assign the ID. This will reliably work because constants
  // are defined before any of their uses in the IR.
  setIdForDef(op.getDef(), makeConstant(op.getType(), op, operandIndex));
}

void SpirvBuilder::emitUndef(const ir::Op& op) {
  setIdForDef(op.getDef(), getIdForConstantNull(op.getType()));
}

auto SpirvBuilder::getIdForConstant(const SpirvConstant& constant, uint32t wordCount) -> uint32t {
  const auto [Entry, bIsNew] = m_constants.try_emplace(constant);

  if (bIsNew) {
    Entry->second = allocId();

    m_declarations.push_back(makeOpcodeToken(constant.op, 3U + wordCount));
    m_declarations.push_back(constant.typeId);
    m_declarations.push_back(Entry->second);

    for (uint32t i = 0U; i < wordCount; i++) {
      m_declarations.push_back(constant.constituents[i]);
    }
  }

  return Entry->second;
}

auto SpirvBuilder::getIdForConstantNull(const ir::Type& type) -> uint32t {
  return getIdForConstant({.op = spv::OpConstantNull, .typeId = getIdForType(type)}, 0U);
}

auto SpirvBuilder::makeScalarConst(ir::ScalarType type, const ir::Op& op, uint32t& operandIndex)
  -> uint32t {
  const ir::Operand Operand = op.getOperand(operandIndex++);

  switch (type) {
    case ir::ScalarType::kBool: return makeConstBool(Operand.as<bool>());

    // Signed literals that are smaller than a word must be sign-extended
    case ir::ScalarType::kI8:
      return makeConstWord(type, static_cast<uint32t>(int32t{Operand.as<int8t>()}));
    case ir::ScalarType::kI16:
      return makeConstWord(type, static_cast<uint32t>(int32t{Operand.as<int16t>()}));

    case ir::ScalarType::kU8 : return makeConstWord(type, Operand.as<uint8t>());

    case ir::ScalarType::kU16:
    case ir::ScalarType::kF16: return makeConstWord(type, Operand.as<uint16t>());

    case ir::ScalarType::kI32:
    case ir::ScalarType::kU32:
    case ir::ScalarType::kF32: return makeConstWord(type, Operand.as<uint32t>());

    case ir::ScalarType::kI64:
    case ir::ScalarType::kU64:
    case ir::ScalarType::kF64:
      {
        const auto    Literal     = Operand.as<uint64t>();

        SpirvConstant constant    = {.op = spv::OpConstant, .typeId = getIdForType(type)};
        constant.constituents[0U] = static_cast<uint32t>(Literal);
        constant.constituents[1U] = static_cast<uint32t>(Literal >> bit::kBitsPerDword);
        return getIdForConstant(constant, 2U);
      }

    default: break;
  }

  assert(false);
  return 0U;
}

auto SpirvBuilder::makeBasicConst(ir::BasicType type, const ir::Op& op, uint32t& operandIndex)
  -> uint32t {
  if (type.isScalar()) {
    return makeScalarConst(type.getBaseType(), op, operandIndex);
  }

  SpirvConstant constant = {.op = spv::OpConstantComposite, .typeId = getIdForType(type)};

  for (uint32t i = 0U; i < type.getVectorSize(); i++) {
    constant.constituents[i] = makeScalarConst(type.getBaseType(), op, operandIndex);
  }

  return getIdForConstant(constant, type.getVectorSize());
}

auto SpirvBuilder::makeConstant(const ir::Type& type, const ir::Op& op, uint32t& operandIndex)
  -> uint32t {
  if (type.isBasicType()) {
    return makeBasicConst(type.getBaseType(0U), op, operandIndex);
  }

  // Recursively emit member constants
  SmallVector<uint32t, kMaxEmbeddedMembers> memberIds;

  for (uint32t i = 0U; i < type.computeTopLevelMemberCount(); i++) {
    memberIds.push_back(makeConstant(type.getSubType(i), op, operandIndex));
  }

  // Don't bother deduplicating struct or array constants, we already do this at an IR level
  const uint32t TypeId = getIdForType(type);
  const uint32t Id     = allocId();

  m_declarations.push_back(makeOpcodeToken(spv::OpConstantComposite, 3U + memberIds.size()));
  m_declarations.push_back(TypeId);
  m_declarations.push_back(Id);
  m_declarations.insert(m_declarations.end(), memberIds.begin(), memberIds.end());
  return Id;
}

auto SpirvBuilder::makeConstWord(ir::ScalarType type, uint32t word) -> uint32t {
  return getIdForConstant(
    {.op = spv::OpConstant, .typeId = getIdForType(type), .constituents = {word}}, 1U);
}

auto SpirvBuilder::makeConstBool(bool value) -> uint32t {
  return getIdForConstant({.op     = value ? spv::OpConstantTrue : spv::OpConstantFalse,
                           .typeId = getIdForType(ir::ScalarType::kBool)},
                          0U);
}

auto SpirvBuilder::makeConstU32(uint32t value) -> uint32t {
  return makeConstWord(ir::ScalarType::kU32, value);
}

auto SpirvBuilder::makeConstF32(float value) -> uint32t {
  return makeConstWord(ir::ScalarType::kF32, dakt::bit_cast<uint32t>(value));
}

} // namespace dxbc_spv::spirv

DAKTLIB_END_NAMESPACE_SWVK
