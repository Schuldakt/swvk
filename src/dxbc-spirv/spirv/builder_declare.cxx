/// @file builder_declare.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Translates the intermediate representation to a SPIR-V module: inputs, outputs and
/// resources
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cassert>
#include <iterator>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
#include <dxbc-spirv/spirv/types.hxx>
#include <spirv/include.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::spirv {

namespace {

/// @returns Descriptor type that a declaration declares
auto getDescriptorType(ir::OpCode opCode) -> ir::ScalarType {
  switch (opCode) {
    case ir::OpCode::kDclSampler    : return ir::ScalarType::kSampler;
    case ir::OpCode::kDclCbv        : return ir::ScalarType::kCbv;
    case ir::OpCode::kDclSrv        : return ir::ScalarType::kSrv;
    case ir::OpCode::kDclUav        : return ir::ScalarType::kUav;
    case ir::OpCode::kDclUavCounter : return ir::ScalarType::kUavCounter;
    case ir::OpCode::kDclInputTarget: return ir::ScalarType::kInputTarget;
    default                         : break;
  }

  assert(false);
  return ir::ScalarType::kUnknown;
}

} // namespace

void SpirvBuilder::emitDclSpecConstant(const ir::Op& op) {
  assert(op.getType().isScalarType());

  const uint32t        TypeId = getIdForType(op.getType());
  const uint32t        Id     = getIdForDef(op.getDef());

  const auto           SpecId = op.getOperand(1U).as<uint32t>();
  const ir::Operand    Value  = op.getOperand(2U);
  const ir::ScalarType Type   = op.getType().getBaseType(0U).getBaseType();

  if (Type == ir::ScalarType::kBool) {
    pushOp(m_declarations,
           Value.as<bool>() ? spv::OpSpecConstantTrue : spv::OpSpecConstantFalse,
           TypeId,
           Id);
  } else {
    switch (ir::byteSize(Type)) {
      case sizeof(uint8t):
        pushOp(m_declarations, spv::OpSpecConstant, TypeId, Id, Value.as<uint8t>());
        break;

      case sizeof(uint16t):
        pushOp(m_declarations, spv::OpSpecConstant, TypeId, Id, Value.as<uint16t>());
        break;

      case sizeof(uint32t):
        pushOp(m_declarations, spv::OpSpecConstant, TypeId, Id, Value.as<uint32t>());
        break;

      case sizeof(uint64t):
        pushOp(m_declarations,
               spv::OpSpecConstant,
               TypeId,
               Id,
               Value.as<uint64t>(),
               Value.as<uint64t>() >> bit::kBitsPerDword);
        break;

      default: assert(false); break;
    }
  }

  pushOp(m_decorations, spv::OpDecorate, Id, spv::DecorationSpecId, SpecId);

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitDclPushData(const ir::Op& op) {
  const ir::Type& type = op.getType();
  assert(!type.isArrayType());

  // Map push data block to real offset based on shader stage mask
  const uint32t BaseOffset = m_mapping->mapPushData(op.getOperand(2U).as<ir::ShaderStageMask>());
  const uint32t ByteOffset = op.getOperand(1U).as<uint32t>() + BaseOffset;

  // Work out where to insert new entries
  auto iter                = dakt::ranges::find_if(
    m_push_data.members,
    [ByteOffset](uint32t offset) -> bool { return ByteOffset < offset; },
    &PushDataMember::offset);

  // Unroll structs, we need to pack things into a different struct later
  const uint32t MemberCount = type.isStructType() ? type.getStructMemberCount() : 1U;

  for (uint32t i = 0U; i < MemberCount; i++) {
    const PushDataMember Member = {
     .def    = op.getDef(),
     .member = i,
     .offset = ByteOffset + (type.isStructType() ? type.byteOffset(i) : 0U),
    };

    iter = dakt::next(m_push_data.members.insert(iter, Member));
  }
}

void SpirvBuilder::emitDclLds(const ir::Op& op) {
  // Plain shared variable, use type as-is
  const uint32t VarId = getIdForDef(op.getDef());

  emitDebugName(op.getDef(), VarId);

  const uint32t TypeId    = getIdForType(op.getType());
  const uint32t PtrTypeId = getIdForPtrType(TypeId, spv::StorageClassWorkgroup);

  pushOp(m_declarations,
         spv::OpVariable,
         PtrTypeId,
         VarId,
         spv::StorageClassWorkgroup,
         getIdForConstantNull(op.getType()));

  addEntryPointId(VarId);
}

void SpirvBuilder::emitDclScratch(const ir::Op& op) {
  // Declare scratch as a simple private variable
  const uint32t VarId = getIdForDef(op.getDef());

  emitDebugName(op.getDef(), VarId);

  const uint32t TypeId    = getIdForType(op.getType());
  const uint32t PtrTypeId = getIdForPtrType(TypeId, spv::StorageClassPrivate);

  if (m_options.zeroInitializeScratch) {
    pushOp(m_declarations,
           spv::OpVariable,
           PtrTypeId,
           VarId,
           spv::StorageClassPrivate,
           getIdForConstantNull(op.getType()));
  } else {
    pushOp(m_declarations, spv::OpVariable, PtrTypeId, VarId, spv::StorageClassPrivate);
  }

  addEntryPointId(VarId);
}

void SpirvBuilder::emitDclIoVar(const ir::Op& op) {
  const bool              bIsInput = op.getOpCode() == ir::OpCode::kDclInput;
  const spv::StorageClass StorageClass =
    bIsInput ? spv::StorageClassInput : spv::StorageClassOutput;

  const uint32t TypeId = getIdForType(op.getType());
  const uint32t VarId  = getIdForDef(op.getDef());

  emitDebugName(op.getDef(), VarId);

  const uint32t PtrTypeId = getIdForPtrType(TypeId, StorageClass);

  pushOp(m_declarations, spv::OpVariable, PtrTypeId, VarId, StorageClass);

  auto location = op.getOperand(1U).as<uint32t>();

  // With dual-source blending, both outputs use the same location
  if (m_options.dualSourceBlending && !bIsInput && m_stage == ir::ShaderStage::kPixel) {
    pushOp(
      m_decorations, spv::OpDecorate, VarId, spv::DecorationIndex, dakt::exchange(location, 0U));
  }

  pushOp(m_decorations, spv::OpDecorate, VarId, spv::DecorationLocation, location);
  pushOp(m_decorations,
         spv::OpDecorate,
         VarId,
         spv::DecorationComponent,
         op.getOperand(2U).as<uint32t>());

  if (bIsInput && m_stage == ir::ShaderStage::kPixel) {
    emitInterpolationModes(VarId, op.getOperand(3U).as<ir::InterpolationModes>());
  }

  if (isMultiStreamGs() && !bIsInput) {
    pushOp(m_decorations,
           spv::OpDecorate,
           VarId,
           spv::DecorationStream,
           op.getOperand(3U).as<uint32t>());
  }

  if (isPatchConstant(op)) {
    pushOp(m_decorations, spv::OpDecorate, VarId, spv::DecorationPatch);
  }

  addEntryPointId(VarId);
}

void SpirvBuilder::emitDclBuiltInIoVar(const ir::Op& op) {
  const auto BuiltIn = op.getOperand(1U).as<ir::BuiltIn>();

  // These are constants
  if (BuiltIn == ir::BuiltIn::kGsVertexCountIn || BuiltIn == ir::BuiltIn::kTessFactorLimit) {
    return;
  }

  const bool              bIsInput = op.getOpCode() == ir::OpCode::kDclInputBuiltIn;
  const spv::StorageClass StorageClass =
    bIsInput ? spv::StorageClassInput : spv::StorageClassOutput;

  // Override type for vertex and instance indices as signed integers. Subtracting the respective
  // base parameter from it will yield an unsigned integer.
  ir::Type type = op.getType();

  if (BuiltIn == ir::BuiltIn::kVertexId || BuiltIn == ir::BuiltIn::kInstanceId) {
    type = ir::Type(ir::ScalarType::kI32);
  }

  // Coverage mask is an array in SPIR-V
  if (BuiltIn == ir::BuiltIn::kSampleMask) {
    type.addArrayDimension(1U);
  }

  const uint32t TypeId = getIdForType(type);
  const uint32t VarId  = getIdForDef(op.getDef());

  emitDebugName(op.getDef(), VarId);

  const uint32t PtrTypeId = getIdForPtrType(TypeId, StorageClass);
  pushOp(m_declarations, spv::OpVariable, PtrTypeId, VarId, StorageClass);

  const spv::BuiltIn SpvBuiltIn = declareBuiltIn(BuiltIn, VarId);
  pushOp(m_decorations, spv::OpDecorate, VarId, spv::DecorationBuiltIn, SpvBuiltIn);

  // Set up interpolation modes as necessary
  if (bIsInput && m_stage == ir::ShaderStage::kPixel) {
    emitInterpolationModes(VarId, op.getOperand(2U).as<ir::InterpolationModes>());
  }

  // Need to declare tess factors as patch constants
  if (isPatchConstant(op)) {
    pushOp(m_decorations, spv::OpDecorate, VarId, spv::DecorationPatch);
  }

  // Set up stream decoration for GS
  if (isMultiStreamGs() && !bIsInput) {
    pushOp(m_decorations,
           spv::OpDecorate,
           VarId,
           spv::DecorationStream,
           op.getOperand(2U).as<uint32t>());
  }

  // Some outputs need to be consistent between different shaders
  if (!bIsInput && op.getFlags().test(ir::OpFlag::kInvariant)) {
    pushOp(m_decorations, spv::OpDecorate, VarId, spv::DecorationInvariant);
  }

  addEntryPointId(VarId);
}

auto SpirvBuilder::declareBuiltIn(ir::BuiltIn builtIn, uint32t varId) -> spv::BuiltIn {
  switch (builtIn) {
    case ir::BuiltIn::kPosition:
      return m_stage == ir::ShaderStage::kPixel ? spv::BuiltInFragCoord : spv::BuiltInPosition;

    case ir::BuiltIn::kVertexId:
      m_draw_params.baseVertexId = emitBuiltInDrawParameter(spv::BuiltInBaseVertex);
      enableCapability(spv::CapabilityDrawParameters);
      return spv::BuiltInVertexIndex;

    case ir::BuiltIn::kInstanceId:
      m_draw_params.baseInstanceId = emitBuiltInDrawParameter(spv::BuiltInBaseInstance);
      enableCapability(spv::CapabilityDrawParameters);
      return spv::BuiltInInstanceIndex;

    case ir::BuiltIn::kClipDistance:
      enableCapability(spv::CapabilityClipDistance);
      return spv::BuiltInClipDistance;

    case ir::BuiltIn::kCullDistance:
      enableCapability(spv::CapabilityCullDistance);
      return spv::BuiltInCullDistance;

    case ir::BuiltIn::kPrimitiveId:
      if (m_stage == ir::ShaderStage::kPixel) {
        enableCapability(spv::CapabilityGeometry);
      }
      return spv::BuiltInPrimitiveId;

    case ir::BuiltIn::kLayerIndex:
      if (m_stage != ir::ShaderStage::kGeometry) {
        enableCapability(spv::CapabilityShaderLayer);
      }
      return spv::BuiltInLayer;

    case ir::BuiltIn::kViewportIndex:
      enableCapability(spv::CapabilityMultiViewport);

      if (m_stage != ir::ShaderStage::kGeometry) {
        enableCapability(spv::CapabilityShaderViewportIndex);
      }
      return spv::BuiltInViewportIndex;

    case ir::BuiltIn::kGsInstanceId:
    case ir::BuiltIn::kTessControlPointId:
      m_tess_control.invocationId = varId;
      return spv::BuiltInInvocationId;

    case ir::BuiltIn::kTessControlPointCountIn: return spv::BuiltInPatchVertices;
    case ir::BuiltIn::kTessCoord              : return spv::BuiltInTessCoord;
    case ir::BuiltIn::kTessFactorInner        : return spv::BuiltInTessLevelInner;
    case ir::BuiltIn::kTessFactorOuter        : return spv::BuiltInTessLevelOuter;
    case ir::BuiltIn::kWorkgroupId            : return spv::BuiltInWorkgroupId;
    case ir::BuiltIn::kGlobalThreadId         : return spv::BuiltInGlobalInvocationId;
    case ir::BuiltIn::kLocalThreadId          : return spv::BuiltInLocalInvocationId;
    case ir::BuiltIn::kLocalThreadIndex       : return spv::BuiltInLocalInvocationIndex;
    case ir::BuiltIn::kPointSize              : return spv::BuiltInPointSize;

    default                                   : return declarePixelBuiltIn(builtIn);
  }
}

auto SpirvBuilder::declarePixelBuiltIn(ir::BuiltIn builtIn) -> spv::BuiltIn {
  switch (builtIn) {
    case ir::BuiltIn::kSampleId:
      enableCapability(spv::CapabilitySampleRateShading);
      return spv::BuiltInSampleId;

    case ir::BuiltIn::kSamplePosition:
      enableCapability(spv::CapabilitySampleRateShading);
      return spv::BuiltInSamplePosition;

    case ir::BuiltIn::kDepth:
      addExecutionMode(spv::ExecutionModeDepthReplacing);
      return spv::BuiltInFragDepth;

    case ir::BuiltIn::kStencilRef:
      enableCapability(spv::CapabilityStencilExportEXT);
      addExecutionMode(spv::ExecutionModeStencilRefReplacingEXT);
      return spv::BuiltInFragStencilRefEXT;

    case ir::BuiltIn::kIsFullyCovered:
      enableCapability(spv::CapabilityFragmentFullyCoveredEXT);
      return spv::BuiltInFullyCoveredEXT;

    case ir::BuiltIn::kSampleMask : return spv::BuiltInSampleMask;
    case ir::BuiltIn::kIsFrontFace: return spv::BuiltInFrontFacing;
    case ir::BuiltIn::kPointCoord : return spv::BuiltInPointCoord;

    // The sample count and all legacy built-ins must have been lowered
    default                       : break;
  }

  assert(false);
  return spv::BuiltInPosition;
}

auto SpirvBuilder::emitBuiltInDrawParameter(spv::BuiltIn builtIn) -> uint32t {
  const uint32t PtrTypeId =
    getIdForPtrType(getIdForType(ir::ScalarType::kI32), spv::StorageClassInput);
  const uint32t VarId = allocId();

  pushOp(m_declarations, spv::OpVariable, PtrTypeId, VarId, spv::StorageClassInput);
  pushOp(m_decorations, spv::OpDecorate, VarId, spv::DecorationBuiltIn, builtIn);

  addEntryPointId(VarId);
  return VarId;
}

void SpirvBuilder::emitInterpolationModes(uint32t id, ir::InterpolationModes modes) {
  constexpr dakt::array kModes = {
   dakt::pair(ir::InterpolationMode::kFlat, spv::DecorationFlat),
   dakt::pair(ir::InterpolationMode::kCentroid, spv::DecorationCentroid),
   dakt::pair(ir::InterpolationMode::kSample, spv::DecorationSample),
   dakt::pair(ir::InterpolationMode::kNoPerspective, spv::DecorationNoPerspective),
  };

  if (modes.test(ir::InterpolationMode::kSample)) {
    enableCapability(spv::CapabilitySampleRateShading);
  }

  for (const auto& [Mode, Decoration] : kModes) {
    if (modes.test(Mode)) {
      pushOp(m_decorations, spv::OpDecorate, id, Decoration);
    }
  }
}

auto SpirvBuilder::isPatchConstant(const ir::Op& op) const -> bool {
  const ir::OpCode OpCode = op.getOpCode();

  // Outputs of hull shaders and inputs of domain shaders
  const bool bIsPatchIoVar =
    (m_stage == ir::ShaderStage::kHull && OpCode == ir::OpCode::kDclOutput)
    || (m_stage == ir::ShaderStage::kDomain && OpCode == ir::OpCode::kDclInput);
  const bool bIsPatchBuiltIn =
    (m_stage == ir::ShaderStage::kHull && OpCode == ir::OpCode::kDclOutputBuiltIn)
    || (m_stage == ir::ShaderStage::kDomain && OpCode == ir::OpCode::kDclInputBuiltIn);

  if (bIsPatchBuiltIn) {
    const auto BuiltIn = op.getOperand(1U).as<ir::BuiltIn>();
    return BuiltIn == ir::BuiltIn::kTessFactorInner || BuiltIn == ir::BuiltIn::kTessFactorOuter;
  }

  // Control point I/O must use array types, patch constant I/O must not
  return bIsPatchIoVar && !op.getType().isArrayType();
}

void SpirvBuilder::emitDclXfb(const ir::Op& op) {
  if (enableCapability(spv::CapabilityTransformFeedback)) {
    addExecutionMode(spv::ExecutionModeXfb);
  }

  const uint32t VarId = getIdForOperand(op, 0U);

  pushOp(m_decorations,
         spv::OpDecorate,
         VarId,
         spv::DecorationXfbBuffer,
         op.getOperand(1U).as<uint32t>());
  pushOp(m_decorations,
         spv::OpDecorate,
         VarId,
         spv::DecorationXfbStride,
         op.getOperand(2U).as<uint32t>());
  pushOp(
    m_decorations, spv::OpDecorate, VarId, spv::DecorationOffset, op.getOperand(3U).as<uint32t>());
}

void SpirvBuilder::emitDclSampler(const ir::Op& op) {
  defDescriptor(op, getIdForSamplerType(), spv::StorageClassUniformConstant);
}

void SpirvBuilder::emitDclCbv(const ir::Op& op) {
  emitDclPlainBuffer(
    op, isStorageBufferCbv(op) ? spv::StorageClassStorageBuffer : spv::StorageClassUniform);
}

void SpirvBuilder::emitDclSrvUav(const ir::Op& op) {
  if (declaresPlainBufferResource(op)) {
    emitDclPlainBuffer(op, spv::StorageClassStorageBuffer);
  } else {
    emitDclImage(op, getResourceKind(op));
  }
}

void SpirvBuilder::emitDclPlainBuffer(const ir::Op& op, spv::StorageClass storageClass) {
  // The outermost type must be a struct that we can decorate as a block
  uint32t structTypeId = defType(op.getType(), true, op.getDef());

  if (!op.getType().isStructType()) {
    structTypeId = defStructWrapper(structTypeId);

    if (m_options.includeDebugNames) {
      setDebugMemberName(structTypeId, 0U, "m");
    }
  }

  emitDebugTypeName(op.getDef(), structTypeId, "_buf");

  pushOp(m_decorations, spv::OpDecorate, structTypeId, spv::DecorationBlock);

  defDescriptor(op, structTypeId, storageClass);
}

void SpirvBuilder::emitDclImage(const ir::Op& op, ir::ResourceKind kind) {
  assert(op.getType().isScalarType());

  const bool        bIsUav = op.getOpCode() == ir::OpCode::kDclUav;

  SpirvImageTypeKey key;
  key.sampledTypeId = getIdForType(op.getType());
  key.dim           = declareImageDim(kind, bIsUav);
  key.arrayed       = ir::resourceIsLayered(kind) ? 1U : 0U;
  key.ms            = ir::resourceIsMultisampled(kind) ? 1U : 0U;
  key.sampled       = bIsUav ? 2U : 1U;

  if (bIsUav) {
    key.format = declareImageFormat(op);
  }

  defDescriptor(op, getIdForImageType(key), spv::StorageClassUniformConstant);
}

auto SpirvBuilder::declareImageDim(ir::ResourceKind kind, bool isUav) -> spv::Dim {
  switch (kind) {
    case ir::ResourceKind::kBufferTyped:
      enableCapability(isUav ? spv::CapabilityImageBuffer : spv::CapabilitySampledBuffer);
      return spv::DimBuffer;

    case ir::ResourceKind::kImage1D:
    case ir::ResourceKind::kImage1DArray:
      enableCapability(isUav ? spv::CapabilityImage1D : spv::CapabilitySampled1D);
      return spv::Dim1D;

    case ir::ResourceKind::kImage2D:
    case ir::ResourceKind::kImage2DArray:
    case ir::ResourceKind::kImage2DMS:
    case ir::ResourceKind::kImage2DMSArray: return spv::Dim2D;

    case ir::ResourceKind::kImageCubeArray:
      enableCapability(spv::CapabilitySampledCubeArray);
      return spv::DimCube;

    case ir::ResourceKind::kImageCube       : return spv::DimCube;
    case ir::ResourceKind::kImage3D         : return spv::Dim3D;

    case ir::ResourceKind::kBufferStructured:
    case ir::ResourceKind::kBufferRaw       : break;
  }

  assert(false);
  return spv::DimBuffer;
}

auto SpirvBuilder::declareImageFormat(const ir::Op& uavOp) -> spv::ImageFormat {
  const ir::UavFlags Flags = getUavFlags(uavOp);

  // Only use a fixed format if necessary, and enable features depending on resource access
  // otherwise
  if (!Flags.test(ir::UavFlag::kFixedFormat)) {
    if (!Flags.test(ir::UavFlag::kWriteOnly)) {
      enableCapability(spv::CapabilityStorageImageReadWithoutFormat);
    }

    if (!Flags.test(ir::UavFlag::kReadOnly)) {
      enableCapability(spv::CapabilityStorageImageWriteWithoutFormat);
    }

    return spv::ImageFormatUnknown;
  }

  switch (uavOp.getType().getBaseType(0U).getBaseType()) {
    case ir::ScalarType::kF32: return spv::ImageFormatR32f;
    case ir::ScalarType::kU32: return spv::ImageFormatR32ui;
    case ir::ScalarType::kI32: return spv::ImageFormatR32i;

    case ir::ScalarType::kU64:
      enableCapability(spv::CapabilityInt64ImageEXT);
      return spv::ImageFormatR64ui;

    case ir::ScalarType::kI64:
      enableCapability(spv::CapabilityInt64ImageEXT);
      return spv::ImageFormatR64i;

    default: break;
  }

  assert(false);
  return spv::ImageFormatUnknown;
}

void SpirvBuilder::emitDclUavCounter(const ir::Op& op) {
  const uint32t StructTypeId = defStructWrapper(getIdForType(op.getType()));
  pushOp(m_decorations, spv::OpDecorate, StructTypeId, spv::DecorationBlock);

  emitDebugTypeName(op.getDef(), StructTypeId, "_t");

  defDescriptor(op, StructTypeId, spv::StorageClassStorageBuffer);
}

void SpirvBuilder::emitDclInputTarget(const ir::Op& op) {
  assert(op.getType().isScalarType());

  enableCapability(spv::CapabilityInputAttachment);

  // The image type is different from regular resources
  SpirvImageTypeKey key;
  key.sampledTypeId = getIdForType(op.getType());
  key.dim           = spv::DimSubpassData;
  key.ms            = ir::resourceIsMultisampled(getResourceKind(op)) ? 1U : 0U;
  key.sampled       = 2U;

  defDescriptor(op, getIdForImageType(key), spv::StorageClassUniformConstant);
}

void SpirvBuilder::defDescriptor(const ir::Op& op, uint32t typeId, spv::StorageClass storageClass) {
  const uint32t ArraySize = getDescriptorArraySize(op);
  uint32t       varTypeId = typeId;

  if (ArraySize == 0U) {
    varTypeId = allocId();
    enableCapability(spv::CapabilityRuntimeDescriptorArray);
    pushOp(m_declarations, spv::OpTypeRuntimeArray, varTypeId, typeId);
  } else if (ArraySize != 1U) {
    varTypeId = allocId();
    pushOp(m_declarations, spv::OpTypeArray, varTypeId, typeId, makeConstU32(ArraySize));
  }

  const uint32t PtrTypeId = getIdForPtrType(varTypeId, storageClass);
  const uint32t VarId     = getIdForDef(op.getDef());

  pushOp(m_declarations, spv::OpVariable, PtrTypeId, VarId, storageClass);

  // Map binding and set
  const DescriptorBinding Binding = mapDescriptor(op);

  pushOp(m_decorations, spv::OpDecorate, VarId, spv::DecorationDescriptorSet, Binding.set);
  pushOp(m_decorations, spv::OpDecorate, VarId, spv::DecorationBinding, Binding.binding);

  // Declare resource as read-only or write-only as necessary
  const bool         bIsUav = op.getOpCode() == ir::OpCode::kDclUav;
  const ir::UavFlags Flags  = bIsUav ? getUavFlags(op) : ir::UavFlags();

  const bool         bIsReadOnlyBuffer =
    (op.getOpCode() == ir::OpCode::kDclSrv && declaresPlainBufferResource(op))
    || (op.getOpCode() == ir::OpCode::kDclCbv && isStorageBufferCbv(op));

  if (bIsReadOnlyBuffer || Flags.test(ir::UavFlag::kReadOnly)) {
    pushOp(m_decorations, spv::OpDecorate, VarId, spv::DecorationNonWritable);
  }

  if (Flags.test(ir::UavFlag::kWriteOnly)) {
    pushOp(m_decorations, spv::OpDecorate, VarId, spv::DecorationNonReadable);
  }

  if (op.getOpCode() == ir::OpCode::kDclInputTarget) {
    // Index of the render target follows the resource kind, and is negative if there is none
    constexpr uint32t kIndexOperand = 4U;
    const auto Index = op.getOperand(op.getFirstLiteralOperandIndex() + kIndexOperand).as<int32t>();

    if (Index >= 0) {
      pushOp(m_decorations, spv::OpDecorate, VarId, spv::DecorationInputAttachmentIndex, Index);
    }
  }

  emitDebugName(op.getDef(), VarId);

  addEntryPointId(VarId);

  m_descriptor_types.insert_or_assign(op.getDef(), typeId);
}

auto SpirvBuilder::mapDescriptor(const ir::Op& op) const -> DescriptorBinding {
  // Counters use the registers of the UAV they belong to
  const ir::Op& bindingOp =
    op.getOpCode() == ir::OpCode::kDclUavCounter ? m_builder->getOpForOperand(op, 1U) : op;

  return m_mapping->mapDescriptor(getDescriptorType(op.getOpCode()),
                                  bindingOp.getOperand(1U).as<uint32t>(),
                                  bindingOp.getOperand(2U).as<uint32t>());
}

} // namespace dxbc_spv::spirv

DAKTLIB_END_NAMESPACE_SWVK
