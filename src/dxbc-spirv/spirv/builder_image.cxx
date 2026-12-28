/// @file builder_image.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Translates the intermediate representation to a SPIR-V module: images
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/types.hxx>
#include <spirv/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::spirv {

namespace {

// Operands of an image load
constexpr uint32t kLoadMip         = 1U;
constexpr uint32t kLoadLayer       = 2U;
constexpr uint32t kLoadCoord       = 3U;
constexpr uint32t kLoadSample      = 4U;
constexpr uint32t kLoadOffset      = 5U;

// Operands of an image sample. Gather has the same ones up to the offset.
constexpr uint32t kSampleLayer     = 2U;
constexpr uint32t kSampleCoord     = 3U;
constexpr uint32t kSampleOffset    = 4U;
constexpr uint32t kSampleLodIndex  = 5U;
constexpr uint32t kSampleLodBias   = 6U;
constexpr uint32t kSampleLodClamp  = 7U;
constexpr uint32t kSampleDerivX    = 8U;
constexpr uint32t kSampleDerivY    = 9U;
constexpr uint32t kSampleDepthRef  = 10U;

constexpr uint32t kGatherDepthRef  = 5U;
constexpr uint32t kGatherComponent = 6U;

/// Opcode token, result type, result, image and coordinate
constexpr usize kImageWordCount    = 5U;

auto            getSampleOp(bool isDepthCompare, bool isExplicitLod, bool isSparse) -> spv::Op {
  if (isDepthCompare) {
    if (isExplicitLod) {
      return isSparse ? spv::OpImageSparseSampleDrefExplicitLod : spv::OpImageSampleDrefExplicitLod;
    }

    return isSparse ? spv::OpImageSparseSampleDrefImplicitLod : spv::OpImageSampleDrefImplicitLod;
  }

  if (isExplicitLod) {
    return isSparse ? spv::OpImageSparseSampleExplicitLod : spv::OpImageSampleExplicitLod;
  }

  return isSparse ? spv::OpImageSparseSampleImplicitLod : spv::OpImageSampleImplicitLod;
}

auto getGatherOp(bool isDepthCompare, bool isSparse) -> spv::Op {
  if (isDepthCompare) {
    return isSparse ? spv::OpImageSparseDrefGather : spv::OpImageDrefGather;
  }

  return isSparse ? spv::OpImageSparseGather : spv::OpImageGather;
}

} // namespace

auto SpirvBuilder::getImageDescriptorPointer(const ir::Op& op) -> uint32t {
  const ir::Op& dclOp = m_builder->getOpForOperand(op, 0U);
  assert(!declaresPlainBufferResource(dclOp));

  const uint32t ResourceId = getIdForDef(dclOp.getDef());
  const uint32t IndexId    = getDescriptorArrayIndex(op);

  if (IndexId == 0U) {
    return ResourceId;
  }

  const uint32t PtrTypeId =
    getIdForPtrType(m_descriptor_types.at(dclOp.getDef()), spv::StorageClassUniformConstant);
  const uint32t PtrId = allocId();

  pushOp(m_code, spv::OpAccessChain, PtrTypeId, PtrId, ResourceId, IndexId);
  return PtrId;
}

auto SpirvBuilder::emitSampledImage(ir::SsaDef imageDef, ir::SsaDef samplerDef) -> uint32t {
  // Determine image type for given image descriptor
  const ir::Op& imageOp = m_builder->getOp(imageDef);
  assert(imageOp.getType() == ir::ScalarType::kSrv);

  const uint32t ImageTypeId = m_descriptor_types.at(imageOp.getOperand(0U).as<ir::SsaDef>());
  const uint32t TypeId      = getIdForSampledImageType(ImageTypeId);
  const uint32t Id          = allocId();

  pushOp(m_code, spv::OpSampledImage, TypeId, Id, getIdForDef(imageDef), getIdForDef(samplerDef));

  decorateNonUniform(imageOp.getFlags() | m_builder->getOp(samplerDef).getFlags(), Id);
  return Id;
}

auto SpirvBuilder::emitMergeImageCoordLayer(ir::SsaDef coordDef, ir::SsaDef layerDef) -> uint32t {
  if (!layerDef) {
    return getIdForDef(coordDef);
  }

  const ir::Type& coordType = m_builder->getOp(coordDef).getType();

  assert(coordType.isBasicType());
  assert(m_builder->getOp(layerDef).getType().isScalarType());

  // SPIR-V explicitly allows concatenating vectors with CompositeConstruct
  const ir::BasicType Coord = coordType.getBaseType(0U);
  const ir::BasicType Merged(Coord.getBaseType(), Coord.getVectorSize() + 1U);
  const uint32t       Id = allocId();

  pushOp(m_code,
         spv::OpCompositeConstruct,
         getIdForType(Merged),
         Id,
         getIdForDef(coordDef),
         getIdForDef(layerDef));
  return Id;
}

void SpirvBuilder::emitImageLoad(const ir::Op& op) {
  const ir::Op& descriptorOp = m_builder->getOpForOperand(op, 0U);
  const uint32t Id           = getIdForDef(op.getDef());

  // Set up image operands
  SpirvImageOperands imageOperands;

  if (descriptorOp.getType() == ir::ScalarType::kUav) {
    setUavImageReadOperands(imageOperands, m_builder->getOpForOperand(descriptorOp, 0U), op);
  }

  if (const uint32t MipId = getIdForOperand(op, kLoadMip); MipId != 0U) {
    imageOperands.setLodIndex(MipId);
  }

  if (const uint32t SampleId = getIdForOperand(op, kLoadSample); SampleId != 0U) {
    imageOperands.setSample(SampleId);
  }

  if (const uint32t OffsetId = getIdForOperand(op, kLoadOffset); OffsetId != 0U) {
    imageOperands.setConstOffset(OffsetId);
  }

  const uint32t CoordId = emitMergeImageCoordLayer(op.getOperand(kLoadCoord).as<ir::SsaDef>(),
                                                   op.getOperand(kLoadLayer).as<ir::SsaDef>());

  emitImageRead(op, CoordId, imageOperands);

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitImageRead(const ir::Op&             op,
                                 uint32t                   coordId,
                                 const SpirvImageOperands& operands) {
  const ir::Op& descriptorOp = m_builder->getOpForOperand(op, 0U);

  const bool    bIsUav       = descriptorOp.getType() == ir::ScalarType::kUav;
  const bool    bIsSparse    = op.getFlags().test(ir::OpFlag::kSparseFeedback);

  spv::Op       opCode       = bIsUav ? spv::OpImageRead : spv::OpImageFetch;

  if (bIsSparse) {
    enableCapability(spv::CapabilitySparseResidency);
    opCode = bIsUav ? spv::OpImageSparseRead : spv::OpImageSparseFetch;
  }

  m_code.push_back(makeOpcodeToken(opCode, kImageWordCount + operands.getWordCount()));
  m_code.push_back(getIdForType(op.getType()));
  m_code.push_back(getIdForDef(op.getDef()));
  m_code.push_back(getIdForDef(descriptorOp.getDef()));
  m_code.push_back(coordId);
  operands.pushTo(m_code);
}

void SpirvBuilder::emitImageStore(const ir::Op& op) {
  const ir::Op& descriptorOp = m_builder->getOpForOperand(op, 0U);

  const uint32t CoordId      = emitMergeImageCoordLayer(op.getOperand(2U).as<ir::SsaDef>(),
                                                        op.getOperand(1U).as<ir::SsaDef>());

  emitImageWrite(m_builder->getOpForOperand(descriptorOp, 0U),
                 getIdForDef(descriptorOp.getDef()),
                 CoordId,
                 getIdForOperand(op, 3U));
}

void SpirvBuilder::emitImageWrite(const ir::Op& uavOp,
                                  uint32t       imageId,
                                  uint32t       coordId,
                                  uint32t       valueId) {
  // Opcode token, image, coordinate and value
  constexpr usize    kBaseWordCount = 4U;

  SpirvImageOperands imageOperands;

  if (getUavCoherentScope(getUavFlags(uavOp)) != spv::ScopeInvocation) {
    imageOperands.addFlag(spv::ImageOperandsNonPrivateTexelMask);
  }

  m_code.push_back(
    makeOpcodeToken(spv::OpImageWrite, kBaseWordCount + imageOperands.getWordCount()));
  m_code.push_back(imageId);
  m_code.push_back(coordId);
  m_code.push_back(valueId);
  imageOperands.pushTo(m_code);
}

void SpirvBuilder::setUavImageReadOperands(SpirvImageOperands& operands,
                                           const ir::Op&       uavOp,
                                           const ir::Op&       loadOp) const {
  const ir::UavFlags Flags = getUavFlags(uavOp);

  if (getUavCoherentScope(Flags) != spv::ScopeInvocation) {
    operands.addFlag(spv::ImageOperandsNonPrivateTexelMask);
  }

  // If the UAV is not read-only and the load is marked as precise, we need to mark the load as
  // volatile
  if (!Flags.test(ir::UavFlag::kReadOnly) && loadOp.getFlags().test(ir::OpFlag::kPrecise)) {
    operands.addFlag(spv::ImageOperandsVolatileTexelMask);
  }
}

void SpirvBuilder::emitImageAtomic(const ir::Op& op) {
  const uint32t CoordId = emitMergeImageCoordLayer(op.getOperand(2U).as<ir::SsaDef>(),
                                                   op.getOperand(1U).as<ir::SsaDef>());

  emitTexelAtomic(op, CoordId, op.getOperand(3U).as<ir::SsaDef>());
}

void SpirvBuilder::emitTexelAtomic(const ir::Op& op, uint32t coordId, ir::SsaDef operandDef) {
  const ir::Op&   descriptorOp = m_builder->getOpForOperand(op, 0U);
  const ir::Type& type         = m_builder->getOpForOperand(descriptorOp, 0U).getType();

  const uint32t   PtrTypeId    = getIdForPtrType(getIdForType(type), spv::StorageClassImage);
  const uint32t   PtrId        = allocId();

  // OpImageTexelPointer takes a pointer to an image descriptor, rather than an actually loaded
  // image descriptor, so we have to evaluate the descriptor load again
  pushOp(m_code,
         spv::OpImageTexelPointer,
         PtrTypeId,
         PtrId,
         getImageDescriptorPointer(descriptorOp),
         coordId,
         makeConstU32(0U));

  // The pointer that we pass to the atomic has to be declared as non-uniform
  decorateNonUniform(descriptorOp.getFlags(), PtrId);

  emitAtomic(op, type, getIdForDef(op.getDef()), operandDef, PtrId, spv::ScopeQueueFamily);
}

void SpirvBuilder::emitImageSample(const ir::Op& op) {
  const uint32t SampledImageId =
    emitSampledImage(op.getOperand(0U).as<ir::SsaDef>(), op.getOperand(1U).as<ir::SsaDef>());
  const uint32t CoordId = emitMergeImageCoordLayer(op.getOperand(kSampleCoord).as<ir::SsaDef>(),
                                                   op.getOperand(kSampleLayer).as<ir::SsaDef>());

  // Set up image operands with optional arguments
  SpirvImageOperands imageOperands;

  if (const uint32t OffsetId = getIdForOperand(op, kSampleOffset); OffsetId != 0U) {
    imageOperands.setConstOffset(OffsetId);
  }

  if (const uint32t LodIndexId = getIdForOperand(op, kSampleLodIndex); LodIndexId != 0U) {
    imageOperands.setLodIndex(LodIndexId);
  }

  if (const uint32t LodBiasId = getIdForOperand(op, kSampleLodBias); LodBiasId != 0U) {
    imageOperands.setLodBias(LodBiasId);
  }

  if (const uint32t LodClampId = getIdForOperand(op, kSampleLodClamp); LodClampId != 0U) {
    enableCapability(spv::CapabilityMinLod);
    imageOperands.setMinLod(LodClampId);
  }

  const uint32t DerivXId = getIdForOperand(op, kSampleDerivX);
  const uint32t DerivYId = getIdForOperand(op, kSampleDerivY);

  if (DerivXId != 0U && DerivYId != 0U) {
    imageOperands.setGradients(DerivXId, DerivYId);
  }

  const bool bIsSparse = op.getFlags().test(ir::OpFlag::kSparseFeedback);

  if (bIsSparse) {
    enableCapability(spv::CapabilitySparseResidency);
  }

  // Depth reference. If not null, this is a depth-compare op.
  const uint32t DepthRefId      = getIdForOperand(op, kSampleDepthRef);
  const bool    bIsDepthCompare = DepthRefId != 0U;

  // Emit actual image sample instruction
  const uint32t Id              = getIdForDef(op.getDef());

  m_code.push_back(
    makeOpcodeToken(getSampleOp(bIsDepthCompare, imageOperands.hasExplicitLod(), bIsSparse),
                    kImageWordCount + (bIsDepthCompare ? 1U : 0U) + imageOperands.getWordCount()));
  m_code.push_back(getIdForType(op.getType()));
  m_code.push_back(Id);
  m_code.push_back(SampledImageId);
  m_code.push_back(CoordId);

  if (bIsDepthCompare) {
    m_code.push_back(DepthRefId);
  }

  imageOperands.pushTo(m_code);

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitImageGather(const ir::Op& op) {
  const uint32t SampledImageId =
    emitSampledImage(op.getOperand(0U).as<ir::SsaDef>(), op.getOperand(1U).as<ir::SsaDef>());
  const uint32t CoordId = emitMergeImageCoordLayer(op.getOperand(kSampleCoord).as<ir::SsaDef>(),
                                                   op.getOperand(kSampleLayer).as<ir::SsaDef>());

  // The offset does not have to be constant here
  SpirvImageOperands imageOperands;

  if (const uint32t OffsetId = getIdForOperand(op, kSampleOffset); OffsetId != 0U) {
    if (m_builder->getOpForOperand(op, kSampleOffset).isConstant()) {
      imageOperands.setConstOffset(OffsetId);
    } else {
      enableCapability(spv::CapabilityImageGatherExtended);
      imageOperands.setDynamicOffset(OffsetId);
    }
  }

  const bool bIsSparse = op.getFlags().test(ir::OpFlag::kSparseFeedback);

  if (bIsSparse) {
    enableCapability(spv::CapabilitySparseResidency);
  }

  // Depth reference. If not null, this is a depth-compare op.
  const uint32t DepthRefId = getIdForOperand(op, kGatherDepthRef);

  // Emit actual image gather instruction
  const uint32t Id         = getIdForDef(op.getDef());

  m_code.push_back(makeOpcodeToken(getGatherOp(DepthRefId != 0U, bIsSparse),
                                   kImageWordCount + 1U + imageOperands.getWordCount()));
  m_code.push_back(getIdForType(op.getType()));
  m_code.push_back(Id);
  m_code.push_back(SampledImageId);
  m_code.push_back(CoordId);
  m_code.push_back(DepthRefId != 0U ? DepthRefId
                                    : makeConstU32(op.getOperand(kGatherComponent).as<uint32t>()));
  imageOperands.pushTo(m_code);

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitImageComputeLod(const ir::Op& op) {
  enableCapability(spv::CapabilityImageQuery);

  const uint32t SampledImageId =
    emitSampledImage(op.getOperand(0U).as<ir::SsaDef>(), op.getOperand(1U).as<ir::SsaDef>());
  const uint32t Id = getIdForDef(op.getDef());

  pushOp(m_code,
         spv::OpImageQueryLod,
         getIdForType(op.getType()),
         Id,
         SampledImageId,
         getIdForOperand(op, 2U));

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitImageQuerySize(const ir::Op& op) {
  enableCapability(spv::CapabilityImageQuery);

  const ir::Op&          descriptorOp = m_builder->getOpForOperand(op, 0U);
  const ir::ResourceKind Kind     = getResourceKind(m_builder->getOpForOperand(descriptorOp, 0U));

  // Use image dimension rather than component counts, they differ for cubes
  const uint32t Dimensions        = ir::resourceDimensions(Kind);

  // The result is a struct of the size and the layer count
  const ir::Type       SizeType   = op.getType().getSubType(0U);
  const ir::Type       LayerType  = op.getType().getSubType(1U);
  const ir::ScalarType ScalarType = SizeType.getBaseType(0U).getBaseType();

  assert(SizeType.isBasicType() && LayerType == ScalarType);

  // SPIR-V returns a vector with the layer count in the last component. We also need to specify the
  // mip level to query for resources that can support mips.
  const uint32t QueryTypeId =
    getIdForType(ir::BasicType(ScalarType, Dimensions + (ir::resourceIsLayered(Kind) ? 1U : 0U)));
  const uint32t QueryId = allocId();
  const uint32t ImageId = getIdForDef(descriptorOp.getDef());

  if (descriptorOp.getType() == ir::ScalarType::kSrv && !ir::resourceIsMultisampled(Kind)) {
    assert(op.getOperand(1U).as<ir::SsaDef>());
    pushOp(
      m_code, spv::OpImageQuerySizeLod, QueryTypeId, QueryId, ImageId, getIdForOperand(op, 1U));
  } else {
    pushOp(m_code, spv::OpImageQuerySize, QueryTypeId, QueryId, ImageId);
  }

  // Without layers, assign constant 1 as the layer count and use size as-is
  uint32t sizeId  = QueryId;
  uint32t layerId = 0U;

  if (ir::resourceIsLayered(Kind)) {
    sizeId                    = emitImageSizeWithoutLayers(QueryId, SizeType);

    const uint32t LayerTypeId = getIdForType(LayerType);
    layerId                   = allocId();
    pushOp(m_code, spv::OpCompositeExtract, LayerTypeId, layerId, QueryId, Dimensions);
  } else {
    layerId = makeConstWord(ScalarType, 1U);
  }

  // Assemble final result struct
  const uint32t ResultTypeId = getIdForType(op.getType());
  const uint32t Id           = getIdForDef(op.getDef());

  pushOp(m_code, spv::OpCompositeConstruct, ResultTypeId, Id, sizeId, layerId);

  emitDebugName(op.getDef(), Id);
}

auto SpirvBuilder::emitImageSizeWithoutLayers(uint32t queryId, const ir::Type& sizeType)
  -> uint32t {
  const uint32t Dimensions = sizeType.getBaseType(0U).getVectorSize();
  const uint32t TypeId     = getIdForType(sizeType);
  const uint32t Id         = allocId();

  if (Dimensions == 1U) {
    pushOp(m_code, spv::OpCompositeExtract, TypeId, Id, queryId, 0U);
    return Id;
  }

  // Both vectors to pick components from are the same
  m_code.push_back(makeOpcodeToken(spv::OpVectorShuffle, kImageWordCount + Dimensions));
  m_code.push_back(TypeId);
  m_code.push_back(Id);
  m_code.push_back(queryId);
  m_code.push_back(queryId);

  for (uint32t i = 0U; i < Dimensions; i++) {
    m_code.push_back(i);
  }

  return Id;
}

void SpirvBuilder::emitImageQueryMips(const ir::Op& op) {
  const ir::Op& descriptorOp = m_builder->getOpForOperand(op, 0U);

  assert(descriptorOp.getType() == ir::ScalarType::kSrv);
  assert(
    !ir::resourceIsMultisampled(getResourceKind(m_builder->getOpForOperand(descriptorOp, 0U))));

  emitImageQuery(op, spv::OpImageQueryLevels, getIdForDef(descriptorOp.getDef()));
}

void SpirvBuilder::emitImageQuerySamples(const ir::Op& op) {
  const ir::Op& descriptorOp = m_builder->getOpForOperand(op, 0U);

  assert(ir::resourceIsMultisampled(getResourceKind(m_builder->getOpForOperand(descriptorOp, 0U))));

  emitImageQuery(op, spv::OpImageQuerySamples, getIdForDef(descriptorOp.getDef()));
}

void SpirvBuilder::emitImageQuery(const ir::Op& op, spv::Op query, uint32t imageId) {
  enableCapability(spv::CapabilityImageQuery);

  const uint32t Id = getIdForDef(op.getDef());
  pushOp(m_code, query, getIdForType(op.getType()), Id, imageId);

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitInputTargetLoad(const ir::Op& op) {
  const ir::Op& descriptorOp = m_builder->getOpForOperand(op, 0U);
  const uint32t Id           = getIdForDef(op.getDef());

  // Set up sample operand as necessary
  SpirvImageOperands imageOperands;

  if (const uint32t SampleId = getIdForOperand(op, 1U); SampleId != 0U) {
    imageOperands.setSample(SampleId);
  }

  // The coordinate merely acts as an offset and must be 0
  SpirvConstant coord  = {.op     = spv::OpConstantComposite,
                          .typeId = getIdForType(ir::BasicType(ir::ScalarType::kI32, 2U))};
  const uint32t ZeroId = makeConstWord(ir::ScalarType::kI32, 0U);
  coord.constituents   = {ZeroId, ZeroId};

  // Emit actual image read
  m_code.push_back(
    makeOpcodeToken(spv::OpImageRead, kImageWordCount + imageOperands.getWordCount()));
  m_code.push_back(getIdForType(op.getType()));
  m_code.push_back(Id);
  m_code.push_back(getIdForDef(descriptorOp.getDef()));
  m_code.push_back(getIdForConstant(coord, 2U));
  imageOperands.pushTo(m_code);

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitCheckSparseAccess(const ir::Op& op) {
  const uint32t Id = getIdForDef(op.getDef());

  pushOp(m_code,
         spv::OpImageSparseTexelsResident,
         getIdForType(op.getType()),
         Id,
         getIdForOperand(op, 0U));

  emitDebugName(op.getDef(), Id);
}

} // namespace dxbc_spv::spirv

DAKTLIB_END_NAMESPACE_SWVK
