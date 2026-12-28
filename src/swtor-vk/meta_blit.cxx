/// @file meta_blit.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Graphics pipelines that scale, convert and resolve images
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/meta_blit.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader_builtin.hxx>
#include <swtor-vk/util.hxx>
#include <util/bit.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operators for the shader names)

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace ir = dxbc_spv::ir;

// Instructions are added in the order in which upstream's nested calls are evaluated on Windows,
// which is the last argument first. The IDs in the SPIR-V code depend on it.

namespace {

using ir::BasicType;
using ir::Op;
using ir::ScalarType;
using ir::SsaDef;
using ir::Type;
using Shader = SwvkBuiltInShader;

/// @brief The loaded shader arguments
struct PushArgs {
    SsaDef srcCoord0;
    SsaDef srcCoord1;
    SsaDef sampler;
    SsaDef layerIndex;
    SsaDef layerCount;
};

auto loadPushArgs(ir::Builder& builder) -> PushArgs {
  using Args = SwvkMetaBlit::Args;

  constexpr BasicType kScalar(ScalarType::kU32);
  constexpr BasicType kCoord(ScalarType::kU32, 3U);

  // Evaluated in order, like everything in a braced initializer
  return {
   .srcCoord0 = Shader::declarePushData(builder, kCoord, offsetof(Args, srcCoord0), "coord0"),
   .srcCoord1 = Shader::declarePushData(builder, kCoord, offsetof(Args, srcCoord1), "coord1"),
   .sampler   = Shader::declareSampler(builder, offsetof(Args, sampler), "filter"),
   .layerIndex =
     Shader::declarePushData(builder, kScalar, offsetof(Args, layerIndex), "layerIndex"),
   .layerCount =
     Shader::declarePushData(builder, kScalar, offsetof(Args, layerCount), "layerCount"),
  };
}

auto getName(const SwvkMetaBlit::Key& key, dakt::string_view type) -> dakt::string {
  constexpr dakt::string_view kViewPrefix   = "VK_IMAGE_VIEW_TYPE_";
  constexpr dakt::string_view kFormatPrefix = "VK_FORMAT_";

  dakt::string name = str::format("meta_",
                                  type,
                                  "_blit_",
                                  str::format(key.srcViewType).substr(kViewPrefix.size()),
                                  "_",
                                  str::format(key.dstFormat).substr(kFormatPrefix.size()));

  if (key.dstSamples > VK_SAMPLE_COUNT_1_BIT) {
    name += str::format("_msx", static_cast<uint32t>(key.dstSamples));
  }

  if (key.srcSamples > VK_SAMPLE_COUNT_1_BIT) {
    name += str::format("_msx", static_cast<uint32t>(key.srcSamples));

    switch (key.resolveMode) {
      case SwvkMetaBlitResolveMode::kFilterNearest : name += "_nearest"; break;
      case SwvkMetaBlitResolveMode::kFilterLinear  : name += "_linear"; break;
      case SwvkMetaBlitResolveMode::kResolveAverage: name += "_resolve"; break;
    }
  }

  return str::toLower(dakt::move(name));
}

auto declareSource(ir::Builder& builder, const SwvkMetaBlit::Key& key, VkImageAspectFlagBits aspect)
  -> SsaDef {
  return Shader::declareImageSrv(
    builder, 0U, "srcImage", key.srcViewType, key.dstFormat, aspect, key.srcSamples);
}

/// @returns Type of a pixel that is read from the source
auto getPixelType(const SwvkMetaBlit::Key& key, VkImageAspectFlagBits aspect) -> BasicType {
  return BasicType(Shader::determineSampledType(key.dstFormat, aspect), 4U);
}

/// @brief Writes the components that are part of the format to the render target
void exportPixel(ir::Builder&             builder,
                 const SwvkMetaBlit::Key& key,
                 VkImageAspectFlagBits    aspect,
                 SsaDef                   value) {
  value = Shader::emitFormatVector(builder, key.dstFormat, value);

  if (aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
    Shader::exportBuiltIn(builder, ir::BuiltIn::kDepth, value);
  } else {
    Shader::exportOutput(builder, 0U, value, "color");
  }
}

auto createVs(const SwvkMetaBlit::Key&  key,
              VkImageAspectFlagBits     aspect,
              const SwvkPipelineLayout* layout) -> dakt::vector<uint32t> {
  constexpr float               kHalf = 0.5F;
  const Type                    Float(ScalarType::kF32);

  ir::Builder                   builder;

  Shader                        helper(layout, getName(key, "vs"));
  const SwvkBuiltInVertexShader Vertex = helper.buildFullscreenVertexShader(builder);

  const SsaDef                  Srv    = declareSource(builder, key, aspect);
  const ir::ResourceKind SrcKind = Shader::determineResourceKind(key.srcViewType, key.srcSamples);

  // 3D blits are instanced, so forward the instance ID as the layer index. Arrayed images will
  // use multiple draw calls with a push constant index instead, which we will ignore in the 3D
  // case.
  const PushArgs Args            = loadPushArgs(builder);
  const SsaDef   Layer =
    SrcKind == ir::ResourceKind::kImage3D ? Vertex.instanceIndex : Args.layerIndex;

  Shader::exportBuiltIn(builder, ir::BuiltIn::kLayerIndex, Layer);

  // Compute texture coordinates to forward to the pixel shader. For 3D images, use the layer
  // index to compute the Z coord.
  const uint32t   CoordDim = ir::resourceCoordComponentCount(SrcKind);

  const BasicType UintCoord(ScalarType::kU32, CoordDim);
  const Type      FloatCoord(ScalarType::kF32, CoordDim);

  SsaDef          coordZ  = builder.add(Op::makeConvertItoF(Float, Layer));
  coordZ                  = builder.add(Op::makeFAdd(Float, coordZ, builder.makeConstant(kHalf)));
  const SsaDef LayerCount = builder.add(Op::makeConvertItoF(Float, Args.layerCount));
  coordZ                  = builder.add(Op::makeFDiv(Float, coordZ, LayerCount));

  SsaDef coord            = Shader::emitConcatVector(builder, Vertex.coord, coordZ);
  coord                   = Shader::emitExtractVector(builder, coord, 0U, CoordDim);

  // Scale normalized coordinate by the source coordinate points
  SsaDef srcCoord0        = Shader::emitExtractVector(builder, Args.srcCoord0, 0U, CoordDim);
  SsaDef srcCoord1        = Shader::emitExtractVector(builder, Args.srcCoord1, 0U, CoordDim);

  srcCoord0               = builder.add(Op::makeConvertItoF(FloatCoord, srcCoord0));
  srcCoord1               = builder.add(Op::makeConvertItoF(FloatCoord, srcCoord1));

  const SsaDef Size       = builder.add(Op::makeFSub(FloatCoord, srcCoord1, srcCoord0));
  coord                   = builder.add(Op::makeFMad(FloatCoord, coord, Size, srcCoord0));

  // The resolve shader expects raw pixel coordinates, the regular sampling path requires
  // normalized coordinates. Divide by the image size in that case in order to keep the shader
  // interface consistent.
  if (!ir::resourceIsMultisampled(SrcKind)) {
    Type infoType;
    infoType.addStructMember(UintCoord).addStructMember(ScalarType::kU32);

    SsaDef imageSize = builder.add(Op::makeImageQuerySize(infoType, Srv, builder.makeConstant(0U)));
    imageSize =
      builder.add(Op::makeCompositeExtract(Type(UintCoord), imageSize, builder.makeConstant(0U)));
    imageSize = builder.add(Op::makeConvertItoF(FloatCoord, imageSize));

    coord     = builder.add(Op::makeFDiv(FloatCoord, coord, imageSize));
  }

  Shader::exportOutput(builder, 0U, coord, "coord");
  return helper.buildShader(builder);
}

/// @brief Samples an image that is not multisampled
auto createPsSimple(const SwvkMetaBlit::Key&  key,
                    VkImageAspectFlagBits     aspect,
                    const SwvkPipelineLayout* layout) -> dakt::vector<uint32t> {
  ir::Builder builder;

  Shader      helper(layout, getName(key, "ps"));
  helper.buildPixelShader(builder);

  const SsaDef   Srv             = declareSource(builder, key, aspect);
  const PushArgs Args            = loadPushArgs(builder);

  // Load texture coordinates that we can feed into the sampler operation as-is. Use array layer
  // from push data for arrayed inputs as necessary.
  const ir::ResourceKind SrcKind = Shader::determineResourceKind(key.srcViewType, key.srcSamples);
  const BasicType        CoordType(ScalarType::kF32, ir::resourceCoordComponentCount(SrcKind));

  const SsaDef           Coord = Shader::declareInput(builder, CoordType, 0U, "coord");
  const SsaDef Layer = ir::resourceIsLayered(SrcKind)
                         ? builder.add(Op::makeConvertItoF(Type(ScalarType::kF32), Args.layerIndex))
                         : SsaDef();

  // Sample input texture at LOD 0 with the appropriate component type
  const SsaDef Value = builder.add(Op::makeImageSample(Type(getPixelType(key, aspect)),
                                                       Srv,
                                                       Args.sampler,
                                                       Layer,
                                                       Coord,
                                                       SsaDef(),
                                                       builder.makeConstant(0.0F),
                                                       SsaDef(),
                                                       SsaDef(),
                                                       SsaDef(),
                                                       SsaDef(),
                                                       SsaDef()));

  exportPixel(builder, key, aspect, Value);
  return helper.buildShader(builder);
}

/// @brief Computes the average of all samples of a pixel
///
/// If the destination is multisampled as well, each of its samples gets its share of them.
auto createPsResolve(const SwvkMetaBlit::Key&  key,
                     VkImageAspectFlagBits     aspect,
                     const SwvkPipelineLayout* layout) -> dakt::vector<uint32t> {
  const Type                   Uint(ScalarType::kU32);

  ir::Builder                  builder;

  Shader                       helper(layout, getName(key, "ps"));
  const SwvkBuiltInPixelShader Pixel = helper.buildPixelShader(builder);

  const SsaDef                 Srv   = declareSource(builder, key, aspect);
  const PushArgs               Args  = loadPushArgs(builder);

  // Load interpolated texture coordinates as integers
  const ir::ResourceKind SrcKind  = Shader::determineResourceKind(key.srcViewType, key.srcSamples);
  const uint32t          CoordDim = ir::resourceCoordComponentCount(SrcKind);

  SsaDef coord = Shader::declareInput(builder, BasicType(ScalarType::kF32, CoordDim), 0U, "coord");
  coord        = builder.add(Op::makeConvertFtoI(Type(ScalarType::kI32, CoordDim), coord));

  const SsaDef Layer          = ir::resourceIsLayered(SrcKind) ? Args.layerIndex : SsaDef();

  // Number of samples to load
  const auto    SrcSamples    = static_cast<uint32t>(key.srcSamples);
  const auto    DstSamples    = static_cast<uint32t>(key.dstSamples);
  const uint32t Iterations    = dakt::max(1U, SrcSamples / DstSamples);

  const SsaDef  SrcSamplesDef = builder.makeConstant(SrcSamples);
  const SsaDef  DstSamplesDef = builder.makeConstant(DstSamples);

  // Base sample index for the current output sample. This allows partial resolves to be performed.
  SsaDef baseSample;

  if (key.dstSamples > VK_SAMPLE_COUNT_1_BIT) {
    baseSample = builder.add(Op::makeIMul(Uint, Pixel.sampleId, SrcSamplesDef));
    baseSample = builder.add(Op::makeUDiv(Uint, baseSample, DstSamplesDef));
  }

  // Emit unrolled sampling loop
  const BasicType PixelBasicType = getPixelType(key, aspect);
  const Type      PixelType(PixelBasicType);

  SsaDef          result;

  for (uint32t i = 0U; i < Iterations; i++) {
    SsaDef sampleIndex = builder.makeConstant(i);

    if (baseSample) {
      sampleIndex = builder.add(Op::makeIAdd(Uint, baseSample, sampleIndex));
    }

    const SsaDef Sample =
      builder.add(Op::makeImageLoad(PixelType, Srv, SsaDef(), Layer, coord, sampleIndex, SsaDef()));

    result = result ? builder.add(Op::makeFAdd(PixelType, result, Sample)) : Sample;
  }

  // Compute average and export
  const SsaDef Factor = Shader::emitReplicateScalar(
    builder, PixelBasicType, builder.makeConstant(1.0F / static_cast<float>(Iterations)));

  result = builder.add(Op::makeFMul(PixelType, result, Factor));

  exportPixel(builder, key, aspect, result);
  return helper.buildShader(builder);
}

/// @brief How the samples of a pixel are arranged in a grid
struct SampleGrid {
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    uint32t               scaleX  = 1U;
    uint32t               scaleY  = 1U;
    /// Index of the sample in each cell, row by row, with four bits per cell
    uint64t mapping               = 0U;
};

auto getSampleGrid(VkSampleCountFlagBits samples) -> SampleGrid {
  // Follows from the standard sample locations
  constexpr auto kGrids = dakt::to_array<SampleGrid>({
   { .samples = VK_SAMPLE_COUNT_1_BIT,.scaleX = 1U,.scaleY = 1U,.mapping = 0x0000000000000000ULL                                                                  },
   { .samples = VK_SAMPLE_COUNT_2_BIT, .scaleX = 2U, .scaleY = 1U, .mapping = 0x0000000000000001ULL},
   { .samples = VK_SAMPLE_COUNT_4_BIT, .scaleX = 2U, .scaleY = 2U, .mapping = 0x0000000000003210ULL},
   { .samples = VK_SAMPLE_COUNT_8_BIT, .scaleX = 4U, .scaleY = 2U, .mapping = 0x0000000026147035ULL},
   {.samples = VK_SAMPLE_COUNT_16_BIT,
    .scaleX  = 4U,
    .scaleY  = 4U,
    .mapping = 0xE58B602C3714D9AFULL                                                               },
  });

  const auto     Grid   = dakt::ranges::find(kGrids, samples, &SampleGrid::samples);
  return Grid != kGrids.end() ? *Grid : kGrids.front();
}

/// @brief Finds the sample in a cell of the grid that all samples of the image form
/// @returns Index of the sample within its pixel
auto emitSampleIndex(ir::Builder& builder, const SampleGrid& grid, SsaDef cell) -> SsaDef {
  constexpr uint32t kIndexMask = 0xFU;

  const Type        Uint(ScalarType::kU32);
  const Type        CoordType(ScalarType::kU32, 2U);

  // Position within the pixel from the LSB of the integer coordinate
  const SsaDef Mask     = builder.makeConstant(grid.scaleX - 1U, grid.scaleY - 1U);
  const SsaDef UintCell = builder.add(Op::makeCast(CoordType, cell));
  const SsaDef Position = builder.add(Op::makeIAnd(CoordType, UintCell, Mask));

  const SsaDef PositionX =
    builder.add(Op::makeCompositeExtract(Uint, Position, builder.makeConstant(0U)));
  const SsaDef PositionY =
    builder.add(Op::makeCompositeExtract(Uint, Position, builder.makeConstant(1U)));

  const SsaDef Row  = builder.add(Op::makeIMul(Uint, PositionY, builder.makeConstant(grid.scaleX)));
  const SsaDef Flat = builder.add(Op::makeIAdd(Uint, PositionX, Row));

  // Look up actual sample index from the sample mapping for the given sample count using the
  // flattened sample index
  const SsaDef Map  = builder.makeConstant(grid.mapping);
  const SsaDef Shift =
    builder.add(Op::makeIMul(Uint, Flat, builder.makeConstant(bit::kBitsPerNibble)));

  SsaDef index = builder.add(Op::makeUShr(Type(ScalarType::kU64), Map, Shift));
  index        = builder.add(Op::makeConvertItoI(Uint, index));
  return builder.add(Op::makeIAnd(Uint, index, builder.makeConstant(kIndexMask)));
}

/// @brief Computes the weight of one of the four samples of a linear filter
/// @param fraction Fractional part of the source coordinate, a 2D vector
/// @param offsetX Offset of the sample, 0 or 1
/// @param offsetY Offset of the sample, 0 or 1
/// @param pixelType Type of the pixel, a 4D float vector
/// @returns The weight in every component
auto emitLinearWeight(ir::Builder& builder,
                      SsaDef       fraction,
                      SsaDef       offsetX,
                      SsaDef       offsetY,
                      const Type&  pixelType) -> SsaDef {
  const Type   Float(ScalarType::kF32);
  const Type   Bool(ScalarType::kBool);

  const SsaDef PickX = builder.add(Op::makeINe(Bool, offsetX, builder.makeConstant(0)));
  const SsaDef PickY = builder.add(Op::makeINe(Bool, offsetY, builder.makeConstant(0)));

  const SsaDef FractionX =
    builder.add(Op::makeCompositeExtract(Float, fraction, builder.makeConstant(0U)));
  const SsaDef FractionY =
    builder.add(Op::makeCompositeExtract(Float, fraction, builder.makeConstant(1U)));

  // The selection should be resolved at compile time
  const auto Select = [&builder, &Float](SsaDef pick, SsaDef value) -> SsaDef {
    const SsaDef Inverse = builder.add(Op::makeFSub(Float, builder.makeConstant(1.0F), value));
    return builder.add(Op::makeSelect(Float, pick, value, Inverse));
  };

  const SsaDef FactorX = Select(PickX, FractionX);
  const SsaDef FactorY = Select(PickY, FractionY);
  const SsaDef Factor  = builder.add(Op::makeFMul(Float, FactorX, FactorY));

  return builder.add(Op::makeCompositeConstruct(pixelType, Factor, Factor, Factor, Factor));
}

/// @brief Samples a multisampled image
///
/// The idea behind this shader is to view the multisampled image as an enlarged, single-sampled
/// surface and perform linear interpolation on that surface. To get reasonably accurate results,
/// we need to take sample locations into account and map each sample to the appropriate coordinate
/// inside the pixel grid.
auto createPsSampleMs(const SwvkMetaBlit::Key&  key,
                      VkImageAspectFlagBits     aspect,
                      const SwvkPipelineLayout* layout) -> dakt::vector<uint32t> {
  const bool  bLinear = key.resolveMode == SwvkMetaBlitResolveMode::kFilterLinear;
  const Type  Int(ScalarType::kI32);

  ir::Builder builder;

  Shader      helper(layout, getName(key, "ps"));
  helper.buildPixelShader(builder);

  const SsaDef   Srv             = declareSource(builder, key, aspect);
  const PushArgs Args            = loadPushArgs(builder);

  // Load interpolated texture coordinates. Use sample interpolation for the incoming coordinate to
  // get more accurate results.
  const ir::ResourceKind SrcKind = Shader::determineResourceKind(key.srcViewType, key.srcSamples);
  const BasicType        FloatCoord(ScalarType::kF32, ir::resourceCoordComponentCount(SrcKind));
  const Type             IntCoord(ScalarType::kI32, ir::resourceCoordComponentCount(SrcKind));

  SsaDef                 coord =
    Shader::declareInput(builder, FloatCoord, 0U, "coord", ir::InterpolationMode::kSample);
  const SsaDef Layer    = ir::resourceIsLayered(SrcKind) ? Args.layerIndex : SsaDef();

  // Scale input coordinate by the appropriate amount for the input sample count
  const SampleGrid Grid = getSampleGrid(key.srcSamples);
  const SsaDef     Scale =
    builder.makeConstant(static_cast<float>(Grid.scaleX), static_cast<float>(Grid.scaleY));
  coord               = builder.add(Op::makeFMul(Type(FloatCoord), coord, Scale));

  // Split coordinate vector into integral and fractional part. Ignore the latter when using
  // nearest-neighbour filtering.
  const SsaDef CoordI = builder.add(Op::makeConvertFtoI(IntCoord, coord));
  const SsaDef CoordF = bLinear ? builder.add(Op::makeFFract(Type(FloatCoord), coord)) : SsaDef();

  const BasicType PixelBasicType = getPixelType(key, aspect);
  const Type      PixelType(PixelBasicType);

  // When using a linear filter, iterate over all four pixels in the quad, otherwise only do a
  // single iteration to handle the first pixel. The loop counter uses a signed type since we feed
  // it into signed arithmetic.
  const int32t IterationCount = bLinear ? 4 : 1;

  // Set up blocks for the loop in reverse order
  const SsaDef MergeBlock     = builder.add(Op::makeLabel());
  const SsaDef ContinueBlock  = builder.addBefore(MergeBlock, Op::makeLabel());
  const SsaDef LoopBody       = builder.addBefore(ContinueBlock, Op::makeLabel());
  const SsaDef LoopHeader =
    builder.addBefore(LoopBody, Op::makeLabelLoop(MergeBlock, ContinueBlock));

  const SsaDef LoopBranch = builder.addBefore(LoopHeader, Op::makeBranch(LoopHeader));
  const SsaDef LoopParent = ir::findContainingBlock(builder, LoopBranch);

  builder.addAfter(ContinueBlock, Op::makeBranch(LoopHeader));

  // Declare placeholder phis in loop header, for the counter and the accumulated value
  builder.setCursor(LoopHeader);

  Op countOp = Op::makePhi(Int);
  countOp.addPhi(LoopParent, builder.makeConstant(0));

  Op accumOp = Op::makePhi(PixelType);
  accumOp.addPhi(LoopParent, builder.makeConstantZero(PixelType));

  const SsaDef CountPhi = builder.add(countOp);
  const SsaDef AccumPhi = builder.add(accumOp);

  builder.add(Op::makeBranch(LoopBody));

  // Implement actual loop body. Offset integer pixel coordinate for the current iteration.
  builder.setCursor(LoopBody);

  const SsaDef OffsetX     = builder.add(Op::makeIAnd(Int, CountPhi, builder.makeConstant(1)));
  const SsaDef OffsetY     = builder.add(Op::makeSShr(Int, CountPhi, builder.makeConstant(1)));

  const SsaDef Offset      = builder.add(Op::makeCompositeConstruct(IntCoord, OffsetX, OffsetY));
  const SsaDef Cell        = builder.add(Op::makeIAdd(IntCoord, CoordI, Offset));

  const SsaDef SampleIndex = emitSampleIndex(builder, Grid, Cell);

  // Compute pixel coordinate from the higher bits of the integer coordinate, and read the sample
  const SsaDef CellShift   = builder.makeConstant(bit::tzCnt(Grid.scaleX), bit::tzCnt(Grid.scaleY));
  const SsaDef PixelCoord  = builder.add(Op::makeSShr(IntCoord, Cell, CellShift));

  SsaDef       sample      = builder.add(
    Op::makeImageLoad(PixelType, Srv, SsaDef(), Layer, PixelCoord, SampleIndex, SsaDef()));

  // When performing linear filtering, scale the output value using the fractional part of the
  // input coordinate
  if (bLinear) {
    const SsaDef Weight = emitLinearWeight(builder, CoordF, OffsetX, OffsetY, PixelType);
    sample              = builder.add(Op::makeFMul(PixelType, sample, Weight));
  }

  // Accumulate pixel value into result
  const SsaDef Accum = PixelBasicType.isFloatType()
                         ? builder.add(Op::makeFAdd(PixelType, AccumPhi, sample))
                         : builder.add(Op::makeIAdd(PixelType, AccumPhi, sample));

  // Increment loop counter and exit loop if necessary
  const SsaDef Count = builder.add(Op::makeIAdd(Int, CountPhi, builder.makeConstant(1)));
  const SsaDef Cond =
    builder.add(Op::makeSLt(Type(ScalarType::kBool), Count, builder.makeConstant(IterationCount)));
  builder.add(Op::makeBranchConditional(Cond, ContinueBlock, MergeBlock));

  // Rewrite phis and export the final pixel value
  builder.setCursor(MergeBlock);

  countOp.addPhi(ContinueBlock, Count);
  accumOp.addPhi(ContinueBlock, Accum);
  builder.rewriteOp(CountPhi, dakt::move(countOp));
  builder.rewriteOp(AccumPhi, dakt::move(accumOp));

  exportPixel(builder, key, aspect, Accum);
  return helper.buildShader(builder);
}

auto createPs(const SwvkMetaBlit::Key&  key,
              VkImageAspectFlagBits     aspect,
              const SwvkPipelineLayout* layout) -> dakt::vector<uint32t> {
  if (key.srcSamples == VK_SAMPLE_COUNT_1_BIT) {
    return createPsSimple(key, aspect, layout);
  }

  return key.resolveMode == SwvkMetaBlitResolveMode::kResolveAverage
           ? createPsResolve(key, aspect, layout)
           : createPsSampleMs(key, aspect, layout);
}

} // namespace

SwvkMetaBlitObjects::SwvkMetaBlitObjects(SwvkDevice* device)
    : m_device(device) {
}

SwvkMetaBlitObjects::~SwvkMetaBlitObjects() {
  const auto& vkd = m_device->vkd();

  for (const auto& [key, meta] : m_pipelines) {
    vkd->vkDestroyPipeline(vkd->device(), meta.pipeline, nullptr);
  }
}

auto SwvkMetaBlitObjects::getPipeline(const SwvkMetaBlit::Key& key) -> SwvkMetaBlit {
  const dakt::scoped_lock Lock(m_mutex);

  if (const auto Entry = m_pipelines.find(key); Entry != m_pipelines.end()) {
    return Entry->second;
  }

  return m_pipelines.try_emplace(key, createPipeline(key)).first->second;
}

auto SwvkMetaBlitObjects::createPipeline(const SwvkMetaBlit::Key& key) const -> SwvkMetaBlit {
  constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;
  constexpr dakt::array        kBindings = {
   SwvkDescriptorSetLayoutBinding(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, kStages),
  };

  SwvkMetaBlit result;
  result.layout = m_device->createBuiltInPipelineLayout(
    SwvkPipelineLayoutFlag::kUsesSamplerHeap, kStages, sizeof(SwvkMetaBlit::Args), kBindings);

  // Stencil cannot be blitted
  const auto Aspect =
    static_cast<VkImageAspectFlagBits>(lookupFormatInfo(key.dstFormat)->aspectMask
                                       & (VK_IMAGE_ASPECT_COLOR_BIT | VK_IMAGE_ASPECT_DEPTH_BIT));

  const dakt::vector<uint32t>    VsCode = createVs(key, Aspect, result.layout);
  const dakt::vector<uint32t>    PsCode = createPs(key, Aspect, result.layout);

  util::SwvkBuiltInGraphicsState state;
  state.vs          = util::SwvkBuiltInShaderStage(VsCode);
  state.fs          = util::SwvkBuiltInShaderStage(PsCode);
  state.sampleCount = key.dstSamples;

  if (Aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
    state.colorFormats[0U] = key.dstFormat;
  } else if (Aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
    state.depthFormat = key.dstFormat;
  }

  result.pipeline = m_device->createBuiltInGraphicsPipeline(result.layout, state);
  return result;
}

DAKTLIB_END_NAMESPACE_SWVK
