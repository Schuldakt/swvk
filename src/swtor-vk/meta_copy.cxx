/// @file meta_copy.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Pipelines that copy between images, and between images and buffers
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstddef>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <log/log.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/meta_copy.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader_builtin.hxx>
#include <swtor-vk/util.hxx>
#include <util/bit.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operators for the shader names)
#include <vulkan/util.hxx>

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

constexpr VkImageAspectFlags kDepthStencilAspects =
  VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

constexpr VkShaderStageFlags kGraphicsStages =
  VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;

/// Bits of the depth component of formats with 24 bits
constexpr uint32t kDepth24Bits  = 24U;
/// Largest value of depth components
constexpr float     kMaxUnorm16 = 65'535.0F;
constexpr float     kMaxUnorm24 = 16'777'215.0F;

constexpr BasicType kUintScalar(ScalarType::kU32);
constexpr BasicType kUintVector2(ScalarType::kU32, 2U);
constexpr BasicType kUintVector3(ScalarType::kU32, 3U);

/// @brief A color or depth value, and a stencil value. Either may be null.
struct Texel {
    SsaDef value;
    SsaDef stencil;
};

/// @returns Aspects of a format that is not stencil. There is at most one.
auto withoutStencil(VkImageAspectFlags aspects) noexcept -> VkImageAspectFlagBits {
  return static_cast<VkImageAspectFlagBits>(aspects
                                            & ~VkImageAspectFlags{VK_IMAGE_ASPECT_STENCIL_BIT});
}

auto nameOf(VkImageViewType viewType) -> dakt::string {
  constexpr dakt::string_view kPrefix = "VK_IMAGE_VIEW_TYPE_";
  return str::format(viewType).substr(kPrefix.size());
}

auto nameOf(VkFormat format) -> dakt::string {
  constexpr dakt::string_view kPrefix = "VK_FORMAT_";
  return str::format(format).substr(kPrefix.size());
}

auto getName(const SwvkMetaImageCopy::Key& key, dakt::string_view type) -> dakt::string {
  dakt::string name =
    str::format("meta_", type, "_copy_image_", nameOf(key.srcViewType), "_", nameOf(key.dstFormat));

  if (key.samples > VK_SAMPLE_COUNT_1_BIT) {
    name += str::format("_msx", static_cast<uint32t>(key.samples));
  }

  return str::toLower(dakt::move(name));
}

auto getName(const SwvkMetaInputAttachmentImageCopy::Key& key, dakt::string_view type)
  -> dakt::string {
  return str::toLower(str::format("meta_",
                                  type,
                                  "_copy_input_attachment_",
                                  nameOf(key.srcViewType),
                                  "_to_",
                                  nameOf(key.dstViewType),
                                  "_",
                                  nameOf(key.colorFormats[key.srcAttachment]),
                                  "_rt",
                                  key.srcAttachment));
}

auto getName(const SwvkMetaBufferToImageCopy::Key& key, dakt::string_view type) -> dakt::string {
  dakt::string name = str::format(
    "meta_", type, "_copy_buffer_to_image_", nameOf(key.dstViewType), "_", nameOf(key.srcFormat));

  if (key.samples > VK_SAMPLE_COUNT_1_BIT) {
    name += str::format("_msx", static_cast<uint32t>(key.samples));
  }

  return str::toLower(dakt::move(name));
}

auto getName(const SwvkMetaImageToBufferCopy::Key& key) -> dakt::string {
  return str::toLower(str::format(
    "meta_cs_copy_image_to_buffer_", nameOf(key.srcViewType), "_", nameOf(key.srcFormat)));
}

/// @brief The loaded arguments of image to image copies
struct ImageCopyArgs {
    SsaDef srcOffset;
    SsaDef srcExtent;
    SsaDef layerIndex;
    SsaDef stencilBit;
};

/// @brief The loaded arguments of input attachment copies
struct InputAttachmentCopyArgs {
    SsaDef srcOffset;
    SsaDef dstOffset;
    SsaDef srcLayer;
    SsaDef dstLayer;
};

/// @brief The loaded arguments of buffer to image copies
struct BufferToImageCopyArgs {
    SsaDef srcOffset;
    SsaDef srcExtent;
    SsaDef dstExtent;
    SsaDef layerIndex;
    SsaDef stencilBit;
};

// The members of a braced initializer are evaluated in order

auto loadImageCopyArgs(ir::Builder& builder) -> ImageCopyArgs {
  using Args      = SwvkMetaImageCopy::Args;
  const auto Load = [&builder](BasicType type, usize offset, dakt::string_view name) -> SsaDef {
    return Shader::declarePushData(builder, type, static_cast<uint32t>(offset), name);
  };

  return {
   .srcOffset  = Load(kUintVector3, offsetof(Args, srcOffset), "src_offset"),
   .srcExtent  = Load(kUintVector3, offsetof(Args, srcExtent), "src_extent"),
   .layerIndex = Load(kUintScalar, offsetof(Args, layerIndex), "layer_index"),
   .stencilBit = Load(kUintScalar, offsetof(Args, stencilBit), "stencil_bit"),
  };
}

auto loadInputAttachmentCopyArgs(ir::Builder& builder) -> InputAttachmentCopyArgs {
  using Args      = SwvkMetaInputAttachmentImageCopy::Args;
  const auto Load = [&builder](BasicType type, usize offset, dakt::string_view name) -> SsaDef {
    return Shader::declarePushData(builder, type, static_cast<uint32t>(offset), name);
  };

  return {
   .srcOffset = Load(kUintVector2, offsetof(Args, srcOffset), "src_offset"),
   .dstOffset = Load(kUintVector2, offsetof(Args, dstOffset), "dst_offset"),
   .srcLayer  = Load(kUintScalar, offsetof(Args, srcLayer), "src_layer"),
   .dstLayer  = Load(kUintScalar, offsetof(Args, dstLayer), "dst_layer"),
  };
}

auto loadBufferToImageCopyArgs(ir::Builder& builder) -> BufferToImageCopyArgs {
  using Args      = SwvkMetaBufferToImageCopy::Args;
  const auto Load = [&builder](BasicType type, usize offset, dakt::string_view name) -> SsaDef {
    return Shader::declarePushData(builder, type, static_cast<uint32t>(offset), name);
  };

  return {
   .srcOffset  = Load(kUintVector3, offsetof(Args, srcOffset), "src_offset"),
   .srcExtent  = Load(kUintVector2, offsetof(Args, srcExtent), "src_extent"),
   .dstExtent  = Load(kUintVector3, offsetof(Args, dstExtent), "dst_extent"),
   .layerIndex = Load(kUintScalar, offsetof(Args, layerIndex), "layer_index"),
   .stencilBit = Load(kUintScalar, offsetof(Args, stencilBit), "stencil_bit"),
  };
}

/// @brief Writes a texel to the render target
/// @param builder Shader builder
/// @param aspects Aspects to write
/// @param texel The value of each aspect
/// @param stencilBit The only stencil bit to write. If null, the shader exports stencil.
void exportTexel(ir::Builder&       builder,
                 VkImageAspectFlags aspects,
                 const Texel&       texel,
                 SsaDef             stencilBit) {
  if ((aspects & kDepthStencilAspects) == 0U) {
    // Assume color format and export data as-is
    Shader::exportOutput(builder, 0U, texel.value, "color");
    return;
  }

  // Export depth directly through the built-in
  if ((aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
    Shader::exportBuiltIn(builder, ir::BuiltIn::kDepth, texel.value);
  }

  if ((aspects & VK_IMAGE_ASPECT_STENCIL_BIT) == 0U) {
    return;
  }

  if (!stencilBit) {
    // Export stencil directly if supported by the device
    Shader::exportBuiltIn(builder, ir::BuiltIn::kStencilRef, texel.stencil);
    return;
  }

  // Check whether stencil bit is set and discard if not
  const SsaDef Zero       = builder.makeConstant(0U);
  const SsaDef Masked     = builder.add(Op::makeIAnd(Type(kUintScalar), texel.stencil, stencilBit));
  const SsaDef Cond       = builder.add(Op::makeIEq(Type(ScalarType::kBool), Masked, Zero));

  const SsaDef MergeBlock = Shader::emitConditionalBlock(builder, Cond);
  builder.add(Op::makeDemote());
  builder.setCursor(MergeBlock);
}

/// @brief Computes the index of a texel in a linear buffer
/// @param builder Shader builder
/// @param coord Coordinate of the texel, a scalar or vector
/// @param layer Array layer, may be null
/// @param extent Row length and number of rows per layer
/// @returns The index, a scalar uint
auto emitTexelIndex(ir::Builder& builder, SsaDef coord, SsaDef layer, SsaDef extent) -> SsaDef {
  const Type    Uint(kUintScalar);
  const uint32t CoordDims = builder.getOp(coord).getType().getBaseType(0U).getVectorSize();

  // Work through the coordinate backwards, and treat the layer index as a coordinate of the highest
  // dimension. This logic works because 3D images can never be layered.
  SsaDef index            = layer;

  for (uint32t i = CoordDims; i != 0U; i--) {
    if (index) {
      const SsaDef Size = Shader::emitExtractVector(builder, extent, i - 1U, 1U);
      index             = builder.add(Op::makeIMul(Uint, index, Size));
    }

    const SsaDef Scalar = Shader::emitExtractVector(builder, coord, i - 1U, 1U);
    index               = index ? builder.add(Op::makeIAdd(Uint, Scalar, index)) : Scalar;
  }

  return index;
}

/// @brief Completes a vertex shader that passes the source coordinate to the pixel shader
void emitCopyVertex(ir::Builder&                   builder,
                    const SwvkBuiltInVertexShader& vertex,
                    ir::ResourceKind               kind,
                    SsaDef                         srcOffset,
                    SsaDef                         extent,
                    SsaDef                         layerIndex) {
  const Type    CoordType2D(ScalarType::kF32, 2U);
  const Type    CoordType3D(ScalarType::kF32, 3U);

  const uint32t CoordDims = ir::resourceCoordComponentCount(kind);
  const bool    bVolume   = CoordDims > 2U;

  // Use instance index as layer for 3D images, otherwise use the per-draw push constant
  const SsaDef Layer      = bVolume ? vertex.instanceIndex : layerIndex;

  if (ir::resourceIsLayered(kind) || bVolume) {
    Shader::exportBuiltIn(builder, ir::BuiltIn::kLayerIndex, Layer);
  }

  // Apply source offset and extent to the normalized vertex coordinate
  const SsaDef FloatExtent = builder.add(Op::makeConvertItoF(CoordType3D, extent));
  const SsaDef FloatOffset = builder.add(Op::makeConvertItoF(CoordType3D, srcOffset));

  const SsaDef Offset2D    = Shader::emitExtractVector(builder, FloatOffset, 0U, 2U);
  const SsaDef Extent2D    = Shader::emitExtractVector(builder, FloatExtent, 0U, 2U);
  SsaDef       coord = builder.add(Op::makeFMad(CoordType2D, vertex.coord, Extent2D, Offset2D));

  // Use layer index as Z coordinate for 3D images
  SsaDef coordZ      = Shader::emitExtractVector(builder, srcOffset, 2U, 1U);
  coordZ             = builder.add(Op::makeIAdd(Type(kUintScalar), coordZ, Layer));
  coordZ             = builder.add(Op::makeConvertItoF(Type(ScalarType::kF32), coordZ));
  coord              = Shader::emitConcatVector(builder, coord, coordZ);

  // Export only the coordinate components required for the given view type
  coord              = Shader::emitExtractVector(builder, coord, 0U, CoordDims);
  Shader::exportOutput(builder, 0U, coord, "coord");
}

auto createVs(const SwvkMetaImageCopy::Key& key, const SwvkPipelineLayout* layout)
  -> dakt::vector<uint32t> {
  ir::Builder                   builder;

  Shader                        helper(layout, getName(key, "vs"));
  const SwvkBuiltInVertexShader Vertex = helper.buildFullscreenVertexShader(builder);
  const ImageCopyArgs           Args   = loadImageCopyArgs(builder);

  emitCopyVertex(builder,
                 Vertex,
                 Shader::determineResourceKind(key.srcViewType, key.samples),
                 Args.srcOffset,
                 Args.srcExtent,
                 Args.layerIndex);
  return helper.buildShader(builder);
}

auto createVs(const SwvkMetaInputAttachmentImageCopy::Key& key, const SwvkPipelineLayout* layout)
  -> dakt::vector<uint32t> {
  ir::Builder builder;

  Shader      helper(layout, getName(key, "vs"));
  helper.buildFullscreenVertexShader(builder);

  if (ir::resourceIsLayered(
        Shader::determineResourceKind(key.srcViewType, VK_SAMPLE_COUNT_1_BIT))) {
    const InputAttachmentCopyArgs Args = loadInputAttachmentCopyArgs(builder);
    Shader::exportBuiltIn(builder, ir::BuiltIn::kLayerIndex, Args.srcLayer);
  }

  return helper.buildShader(builder);
}

auto createVs(const SwvkMetaBufferToImageCopy::Key& key, const SwvkPipelineLayout* layout)
  -> dakt::vector<uint32t> {
  ir::Builder                   builder;

  Shader                        helper(layout, getName(key, "vs"));
  const SwvkBuiltInVertexShader Vertex = helper.buildFullscreenVertexShader(builder);
  const BufferToImageCopyArgs   Args   = loadBufferToImageCopyArgs(builder);

  emitCopyVertex(builder,
                 Vertex,
                 Shader::determineResourceKind(key.dstViewType, key.samples),
                 Args.srcOffset,
                 Args.dstExtent,
                 Args.layerIndex);
  return helper.buildShader(builder);
}

auto createPs(const SwvkMetaImageCopy::Key& key, const SwvkPipelineLayout* layout)
  -> dakt::vector<uint32t> {
  const bool                   bStencil   = (key.dstAspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U;
  const bool                   bMainPlane = key.dstAspects != VK_IMAGE_ASPECT_STENCIL_BIT;

  ir::Builder                  builder;

  Shader                       helper(layout, getName(key, "ps"));
  const SwvkBuiltInPixelShader Pixel = helper.buildPixelShader(builder);
  const ImageCopyArgs          Args  = loadImageCopyArgs(builder);

  SsaDef                       srv;
  SsaDef                       srvStencil;

  if (bMainPlane) {
    srv = Shader::declareImageSrv(builder,
                                  0U,
                                  "src",
                                  key.srcViewType,
                                  key.dstFormat,
                                  withoutStencil(key.dstAspects),
                                  key.samples);
  }

  if (bStencil) {
    srvStencil = Shader::declareImageSrv(builder,
                                         1U,
                                         "src_stencil",
                                         key.srcViewType,
                                         key.dstFormat,
                                         VK_IMAGE_ASPECT_STENCIL_BIT,
                                         key.samples);
  }

  // Load coordinate, layer and, if necessary, sample ID as integers
  const ir::ResourceKind Kind      = Shader::determineResourceKind(key.srcViewType, key.samples);
  const uint32t          CoordDims = ir::resourceCoordComponentCount(Kind);

  SsaDef coord = Shader::declareInput(builder, BasicType(ScalarType::kF32, CoordDims), 0U, "coord");
  coord        = builder.add(Op::makeConvertFtoI(Type(ScalarType::kU32, CoordDims), coord));

  const bool   bMultisampled = ir::resourceIsMultisampled(Kind);
  const SsaDef Layer         = ir::resourceIsLayered(Kind) ? Args.layerIndex : SsaDef();
  const SsaDef Sample        = bMultisampled ? Pixel.sampleId : SsaDef();
  const SsaDef Mip           = bMultisampled ? SsaDef() : builder.makeConstant(0U);

  // Load raw pixel data from respective image
  const auto Load            = [&](ScalarType type, SsaDef descriptor) -> SsaDef {
    const SsaDef Value = builder.add(
      Op::makeImageLoad(Type(type, 4U), descriptor, Mip, Layer, coord, Sample, SsaDef()));
    return Shader::emitFormatVector(builder, key.dstFormat, Value);
  };

  Texel texel;

  if (bMainPlane) {
    texel.value = Load((key.dstAspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U
                         ? ScalarType::kF32
                         : Shader::determineSampledType(key.dstFormat, VK_IMAGE_ASPECT_COLOR_BIT),
                       srv);
  }

  if (bStencil) {
    texel.stencil = Load(ScalarType::kU32, srvStencil);
  }

  exportTexel(
    builder, key.dstAspects, texel, key.bitwiseStencil != VK_FALSE ? Args.stencilBit : SsaDef());
  return helper.buildShader(builder);
}

auto createPs(const SwvkMetaInputAttachmentImageCopy::Key& key, const SwvkPipelineLayout* layout)
  -> dakt::vector<uint32t> {
  const VkFormat SrcFormat = key.colorFormats[key.srcAttachment];

  ir::Builder    builder;

  Shader         helper(layout, getName(key, "ps"));
  helper.buildPixelShader(builder);

  const InputAttachmentCopyArgs Args = loadInputAttachmentCopyArgs(builder);

  const ir::ResourceKind        Kind =
    Shader::determineResourceKind(key.dstViewType, VK_SAMPLE_COUNT_1_BIT);
  const uint32t CoordDims = ir::resourceCoordComponentCount(Kind);
  const Type    CoordType(ScalarType::kU32, CoordDims);

  // Compute the destination coordinate from the pixel position
  SsaDef coord =
    Shader::declareBuiltInInput(builder, BasicType(ScalarType::kF32, 4U), ir::BuiltIn::kPosition);
  coord                  = Shader::emitExtractVector(builder, coord, 0U, CoordDims);
  coord                  = builder.add(Op::makeConvertFtoI(CoordType, coord));

  const SsaDef SrcOffset = Shader::emitExtractVector(builder, Args.srcOffset, 0U, CoordDims);
  coord                  = builder.add(Op::makeISub(CoordType, coord, SrcOffset));

  const SsaDef DstOffset = Shader::emitExtractVector(builder, Args.dstOffset, 0U, CoordDims);
  coord                  = builder.add(Op::makeIAdd(CoordType, coord, DstOffset));

  const SsaDef Layer     = ir::resourceIsLayered(Kind) ? Args.dstLayer : SsaDef();

  const SsaDef Source    = Shader::declareInputTarget(
    builder, 0U, "img_src", key.srcAttachment, SrcFormat, VK_SAMPLE_COUNT_1_BIT);
  const SsaDef Target =
    Shader::declareImageUav(builder, 1U, "img_dst", key.dstViewType, key.dstFormat);

  const Type ValueType(Shader::determineSampledType(key.dstFormat, VK_IMAGE_ASPECT_COLOR_BIT), 4U);

  SsaDef     value = builder.add(Op::makeInputTargetLoad(ValueType, Source, SsaDef()));
  value            = Shader::emitFormatVector(builder, key.dstFormat, value);

  // Emit linear to sRGB conversion as necessary
  if (lookupFormatInfo(SrcFormat)->flags.test(SwvkFormatFlag::kColorSpaceSrgb)
      && !lookupFormatInfo(key.dstFormat)->flags.test(SwvkFormatFlag::kColorSpaceSrgb)) {
    const Type   ResultType = builder.getOp(value).getType();
    const SsaDef Function   = Shader::buildLinearToSrgbFn(builder, ResultType);
    value = builder.add(Op::makeFunctionCall(ResultType, Function).addOperand(value));
  }

  builder.add(Op::makeImageStore(Target, Layer, coord, value));
  return helper.buildShader(builder);
}

// Packed 16-bit color formats, which are read from and written to buffers as integers

constexpr uint32t kMaxPackedComponents = 4U;

/// @brief Components of a packed 16-bit format, red first
struct PackedFormat {
    uint32t                                    componentCount = 0U;
    dakt::array<uint32t, kMaxPackedComponents> bitCounts      = {};
    bool                                       isBgr          = false;
};

auto getPackedFormat(VkFormat format) noexcept -> PackedFormat {
  constexpr dakt::array<uint32t, kMaxPackedComponents> k565  = {5U, 6U, 5U, 0U};
  constexpr dakt::array<uint32t, kMaxPackedComponents> k5551 = {5U, 5U, 5U, 1U};

  switch (format) {
    case VK_FORMAT_R5G6B5_UNORM_PACK16:
      return {.componentCount = 3U, .bitCounts = k565, .isBgr = true};
    case VK_FORMAT_A1B5G5R5_UNORM_PACK16:
      return {.componentCount = 4U, .bitCounts = k5551, .isBgr = false};
    case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
      return {.componentCount = 4U, .bitCounts = k5551, .isBgr = true};
    default: return {.componentCount = 3U, .bitCounts = k565, .isBgr = false};
  }
}

/// @returns Largest value of a normalized integer
auto getMaxUnorm(uint32t bitCount) noexcept -> float {
  return static_cast<float>((1U << bitCount) - 1U);
}

/// @brief Converts a scalar with a packed color to a vector
auto emitUnpackColor(ir::Builder& builder, VkFormat srcFormat, SsaDef packed) -> SsaDef {
  const Type                                Float(ScalarType::kF32);
  const PackedFormat                        Format = getPackedFormat(srcFormat);

  dakt::array<SsaDef, kMaxPackedComponents> components;
  uint32t                                   bitIndex = 0U;

  for (uint32t i = 0U; i < Format.componentCount; i++) {
    const uint32t BitCount = Format.bitCounts[i];
    const SsaDef  Scale    = builder.makeConstant(1.0F / getMaxUnorm(BitCount));

    const SsaDef  Count    = builder.makeConstant(BitCount);
    const SsaDef  First    = builder.makeConstant(bitIndex);
    SsaDef channel  = builder.add(Op::makeUBitExtract(Type(kUintScalar), packed, First, Count));
    channel         = builder.add(Op::makeConvertItoF(Float, channel));
    components[i]   = builder.add(Op::makeFMul(Float, channel, Scale));

    bitIndex       += BitCount;
  }

  if (Format.isBgr) {
    dakt::swap(components[0U], components[2U]);
  }

  // Pack vector in correct component order
  SsaDef color = components[0U];

  for (uint32t i = 1U; i < Format.componentCount; i++) {
    color = Shader::emitConcatVector(builder, color, components[i]);
  }

  return color;
}

/// @brief Converts a color vector to a scalar with a packed color
auto emitPackColor(ir::Builder& builder, VkFormat dstFormat, SsaDef color) -> SsaDef {
  const Type         Float(ScalarType::kF32);
  const Type         Uint(kUintScalar);
  const PackedFormat Format   = getPackedFormat(dstFormat);

  SsaDef             packed   = builder.makeConstant(0U);
  uint32t            bitIndex = 0U;

  for (uint32t i = 0U; i < Format.componentCount; i++) {
    const uint32t BitCount = Format.bitCounts[i];
    const bool    bMirror  = Format.isBgr && i < 3U;
    const uint32t BitShift = bMirror ? bit::kBitsPerWord - bitIndex - BitCount : bitIndex;

    SsaDef        channel  = Shader::emitExtractVector(builder, color, i, 1U);
    const SsaDef  Scale    = builder.makeConstant(getMaxUnorm(BitCount));

    channel                = builder.add(Op::makeFMul(Float, channel, Scale));
    channel             = builder.add(Op::makeFRound(Float, channel, ir::RoundMode::kNearestEven));
    channel             = builder.add(Op::makeConvertFtoI(Uint, channel));

    const SsaDef Count  = builder.makeConstant(BitCount);
    const SsaDef First  = builder.makeConstant(BitShift);
    packed              = builder.add(Op::makeIBitInsert(Uint, packed, channel, First, Count));

    bitIndex           += BitCount;
  }

  return packed;
}

/// @brief Extracts bits of a scalar uint
auto emitBitExtract(ir::Builder& builder, SsaDef value, uint32t first, uint32t count) -> SsaDef {
  const SsaDef Count = builder.makeConstant(count);
  const SsaDef First = builder.makeConstant(first);
  return builder.add(Op::makeUBitExtract(Type(kUintScalar), value, First, Count));
}

/// @brief Converts a normalized integer to a float
auto emitUnormToFloat(ir::Builder& builder, SsaDef value, float maximum) -> SsaDef {
  const Type   Float(ScalarType::kF32);
  const SsaDef Converted = builder.add(Op::makeConvertItoF(Float, value));
  return builder.add(Op::makeFMul(Float, Converted, builder.makeConstant(1.0F / maximum)));
}

/// @brief Converts a float to a normalized integer. As upstream, this does not round.
auto emitFloatToUnorm(ir::Builder& builder, SsaDef value, float maximum) -> SsaDef {
  const SsaDef Scaled =
    builder.add(Op::makeFMul(Type(ScalarType::kF32), value, builder.makeConstant(maximum)));
  return builder.add(Op::makeConvertFtoI(Type(kUintScalar), Scaled));
}

/// @brief Converts what is read from a buffer to what is written to an image
/// @param builder Shader builder
/// @param key Pipeline properties
/// @param value The texel in the buffer, a vector with four components
/// @returns Color, or depth and stencil
auto emitDecodeTexel(ir::Builder& builder, const SwvkMetaBufferToImageCopy::Key& key, SsaDef value)
  -> Texel {
  const Type Float(ScalarType::kF32);

  const auto Component = [&builder, value](uint32t index) -> SsaDef {
    return Shader::emitExtractVector(builder, value, index, 1U);
  };

  Texel result;

  switch (key.srcFormat) {
    case VK_FORMAT_S8_UINT: result.stencil = Component(0U); break;

    case VK_FORMAT_D16_UNORM:
      result.value = emitUnormToFloat(builder, Component(0U), kMaxUnorm16);
      break;

    case VK_FORMAT_D16_UNORM_S8_UINT:
      {
        const SsaDef Depth = Component(0U);
        result.stencil     = Component(1U);
        result.value       = emitUnormToFloat(builder, Depth, kMaxUnorm16);
      }
      break;

    case VK_FORMAT_X8_D24_UNORM_PACK32:
      {
        const SsaDef Depth = emitBitExtract(builder, Component(0U), 0U, kDepth24Bits);
        result.value       = emitUnormToFloat(builder, Depth, kMaxUnorm24);
      }
      break;

    case VK_FORMAT_D24_UNORM_S8_UINT:
      {
        const SsaDef Packed = Component(0U);
        const SsaDef Depth  = emitBitExtract(builder, Packed, 0U, kDepth24Bits);
        result.value        = emitUnormToFloat(builder, Depth, kMaxUnorm24);
        result.stencil      = emitBitExtract(builder, Packed, kDepth24Bits, bit::kBitsPerByte);
      }
      break;

    case VK_FORMAT_D32_SFLOAT:
      result.value = builder.add(Op::makeCast(Float, Component(0U)));
      break;

    case VK_FORMAT_D32_SFLOAT_S8_UINT:
      {
        const SsaDef Depth = Component(0U);
        result.stencil     = Component(1U);
        result.value       = builder.add(Op::makeCast(Float, Depth));
      }
      break;

    case VK_FORMAT_A8_UNORM:
      {
        const SsaDef Alpha = Component(0U);
        const SsaDef Zero  = builder.makeConstant(0.0F);
        result.value       = builder.add(
          Op::makeCompositeConstruct(Type(ScalarType::kF32, 4U), Zero, Zero, Zero, Alpha));
      }
      break;

    case VK_FORMAT_B5G6R5_UNORM_PACK16:
    case VK_FORMAT_R5G6B5_UNORM_PACK16:
    case VK_FORMAT_A1B5G5R5_UNORM_PACK16:
    case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
      result.value = emitUnpackColor(builder, key.srcFormat, Component(0U));
      break;

    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
    case VK_FORMAT_A2R10G10B10_SNORM_PACK32:
      {
        const Type   ColorType(builder.getOp(value).getType().getBaseType(0U));
        const SsaDef Blue  = Component(0U);
        const SsaDef Green = Component(1U);
        const SsaDef Red   = Component(2U);
        const SsaDef Alpha = Component(3U);
        result.value = builder.add(Op::makeCompositeConstruct(ColorType, Red, Green, Blue, Alpha));
      }
      break;

    default: result.value = Shader::emitFormatVector(builder, key.dstFormat, value); break;
  }

  return result;
}

/// @brief Converts what is read from an image to what is written to a buffer
/// @param builder Shader builder
/// @param key Pipeline properties
/// @param texel The texel in the image, one or two vectors with four components
/// @returns The texel in the buffer, a vector with four components
auto emitEncodeTexel(ir::Builder&                          builder,
                     const SwvkMetaImageToBufferCopy::Key& key,
                     const Texel&                          texel) -> SsaDef {
  const Type Uint(kUintScalar);
  const Type OutputType(Shader::determineSampledType(key.dstFormat, VK_IMAGE_ASPECT_COLOR_BIT), 4U);

  const auto Component = [&builder, &texel](uint32t index) -> SsaDef {
    return Shader::emitExtractVector(builder, texel.value, index, 1U);
  };

  const auto Stencil = [&builder, &texel]() -> SsaDef {
    return Shader::emitExtractVector(builder, texel.stencil, 0U, 1U);
  };

  const auto Pad = [&builder, &OutputType](SsaDef first, SsaDef second, SsaDef zero) -> SsaDef {
    return builder.add(Op::makeCompositeConstruct(OutputType, first, second, zero, zero));
  };

  switch (key.srcFormat) {
    case VK_FORMAT_D16_UNORM:
      {
        const SsaDef Zero  = builder.makeConstant(0U);
        const SsaDef Depth = emitFloatToUnorm(builder, Component(0U), kMaxUnorm16);
        return Pad(Depth, Zero, Zero);
      }

    case VK_FORMAT_D16_UNORM_S8_UINT:
      {
        const SsaDef Zero  = builder.makeConstant(0U);
        const SsaDef Depth = emitFloatToUnorm(builder, Component(0U), kMaxUnorm16);
        return Pad(Depth, Stencil(), Zero);
      }

    case VK_FORMAT_X8_D24_UNORM_PACK32:
      {
        const SsaDef Zero  = builder.makeConstant(0U);
        const SsaDef Depth = emitFloatToUnorm(builder, Component(0U), kMaxUnorm24);
        return Pad(Depth, Zero, Zero);
      }

    case VK_FORMAT_D24_UNORM_S8_UINT:
      {
        const SsaDef Zero   = builder.makeConstant(0U);
        const SsaDef Depth  = emitFloatToUnorm(builder, Component(0U), kMaxUnorm24);
        const SsaDef Value  = Stencil();
        const SsaDef Count  = builder.makeConstant(bit::kBitsPerByte);
        const SsaDef First  = builder.makeConstant(kDepth24Bits);
        const SsaDef Packed = builder.add(Op::makeIBitInsert(Uint, Depth, Value, First, Count));
        return Pad(Packed, Zero, Zero);
      }

    case VK_FORMAT_D32_SFLOAT:
      {
        const SsaDef Zero  = builder.makeConstant(0U);
        const SsaDef Depth = builder.add(Op::makeCast(Uint, Component(0U)));
        return Pad(Depth, Zero, Zero);
      }

    case VK_FORMAT_D32_SFLOAT_S8_UINT:
      {
        const SsaDef Zero  = builder.makeConstant(0U);
        const SsaDef Depth = builder.add(Op::makeCast(Uint, Component(0U)));
        return Pad(Depth, Stencil(), Zero);
      }

    case VK_FORMAT_A8_UNORM:
      {
        const Type   ColorType(builder.getOp(texel.value).getType().getBaseType(0U));
        const SsaDef Alpha = Component(3U);
        const SsaDef Zero  = builder.makeConstant(0.0F);
        return builder.add(Op::makeCompositeConstruct(ColorType, Alpha, Zero, Zero, Zero));
      }

    case VK_FORMAT_B5G6R5_UNORM_PACK16:
    case VK_FORMAT_R5G6B5_UNORM_PACK16:
    case VK_FORMAT_A1B5G5R5_UNORM_PACK16:
    case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
      {
        const SsaDef Packed = emitPackColor(builder, key.srcFormat, texel.value);
        const SsaDef Zero   = builder.makeConstant(0U);
        return Pad(Packed, Zero, Zero);
      }

    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
    case VK_FORMAT_A2R10G10B10_SNORM_PACK32:
      {
        const Type   ColorType(builder.getOp(texel.value).getType().getBaseType(0U));
        const SsaDef Red   = Component(0U);
        const SsaDef Green = Component(1U);
        const SsaDef Blue  = Component(2U);
        const SsaDef Alpha = Component(3U);
        return builder.add(Op::makeCompositeConstruct(ColorType, Blue, Green, Red, Alpha));
      }

    // Eliminate components not part of the format
    default: return Shader::emitFormatVector(builder, key.srcFormat, texel.value);
  }
}

auto createPs(const SwvkMetaBufferToImageCopy::Key& key, const SwvkPipelineLayout* layout)
  -> dakt::vector<uint32t> {
  ir::Builder builder;

  Shader      helper(layout, getName(key, "ps"));
  helper.buildPixelShader(builder);

  const BufferToImageCopyArgs Args = loadBufferToImageCopyArgs(builder);
  const SsaDef Srv            = Shader::declareTexelBufferSrv(builder, 0U, "buf", key.bufferFormat);

  // Load source coordinate and flatten it according to the buffer image dimensions supplied via
  // push data
  const ir::ResourceKind Kind = Shader::determineResourceKind(key.dstViewType, key.samples);
  const uint32t          CoordDims = ir::resourceCoordComponentCount(Kind);

  SsaDef coord = Shader::declareInput(builder, BasicType(ScalarType::kF32, CoordDims), 0U, "coord");
  coord        = builder.add(Op::makeConvertFtoI(Type(ScalarType::kU32, CoordDims), coord));

  const SsaDef Layer = ir::resourceIsLayered(Kind) ? Args.layerIndex : SsaDef();
  const SsaDef Index = emitTexelIndex(builder, coord, Layer, Args.srcExtent);

  // Load source texel and do some format-specific processing
  const Type   ValueType(Shader::determineSampledType(key.bufferFormat, VK_IMAGE_ASPECT_COLOR_BIT),
                         4U);
  const SsaDef Value = builder.add(Op::makeBufferLoad(ValueType, Srv, Index, 0U));

  exportTexel(builder,
              key.dstAspects,
              emitDecodeTexel(builder, key, Value),
              key.bitwiseStencil != VK_FALSE ? Args.stencilBit : SsaDef());
  return helper.buildShader(builder);
}

auto determineWorkgroupSize(VkImageViewType viewType) -> VkExtent3D {
  constexpr VkExtent3D kLinear = {.width = 64U, .height = 1U, .depth = 1U};
  constexpr VkExtent3D kPlane  = {.width = 8U, .height = 8U, .depth = 1U};
  constexpr VkExtent3D kVolume = {.width = 4U, .height = 4U, .depth = 4U};

  switch (viewType) {
    case VK_IMAGE_VIEW_TYPE_1D:
    case VK_IMAGE_VIEW_TYPE_1D_ARRAY: return kLinear;
    case VK_IMAGE_VIEW_TYPE_2D      :
    case VK_IMAGE_VIEW_TYPE_2D_ARRAY: return kPlane;
    case VK_IMAGE_VIEW_TYPE_3D      : return kVolume;

    default:
      Logger::error(str::format("SwvkMetaCopyObjects: Unhandled view type: ", viewType));
      return kLinear;
  }
}

auto createCs(const SwvkMetaImageToBufferCopy::Key& key, const SwvkPipelineLayout* layout)
  -> dakt::vector<uint32t> {
  using Args                                = SwvkMetaImageToBufferCopy::Args;

  const VkImageAspectFlags       SrcAspects = lookupFormatInfo(key.srcFormat)->aspectMask;
  const VkImageAspectFlagBits    MainAspect = withoutStencil(SrcAspects);
  const Type                     CoordType(kUintVector3);

  ir::Builder                    builder;

  Shader                         helper(layout, getName(key));
  const SwvkBuiltInComputeShader Compute =
    helper.buildComputeShader(builder, determineWorkgroupSize(key.srcViewType));

  const SsaDef Uav = Shader::declareTexelBufferUav(builder, 0U, "buf", key.dstFormat);
  const SsaDef Srv = Shader::declareImageSrv(
    builder, 1U, "img", key.srcViewType, key.srcFormat, MainAspect, VK_SAMPLE_COUNT_1_BIT);
  SsaDef srvStencil;

  if ((SrcAspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
    srvStencil = Shader::declareImageSrv(builder,
                                         2U,
                                         "img_stencil",
                                         key.srcViewType,
                                         key.srcFormat,
                                         VK_IMAGE_ASPECT_STENCIL_BIT,
                                         VK_SAMPLE_COUNT_1_BIT);
  }

  const SsaDef DstOffset =
    Shader::declarePushData(builder, kUintVector3, offsetof(Args, dstOffset), "dst_offset");
  const SsaDef DstExtent =
    Shader::declarePushData(builder, kUintVector2, offsetof(Args, dstExtent), "dst_extent");
  const SsaDef SrcOffset =
    Shader::declarePushData(builder, kUintVector3, offsetof(Args, srcOffset), "src_offset");
  const SsaDef SrcExtent =
    Shader::declarePushData(builder, kUintVector3, offsetof(Args, srcExtent), "src_extent");

  const ir::ResourceKind Kind =
    Shader::determineResourceKind(key.srcViewType, VK_SAMPLE_COUNT_1_BIT);
  const uint32t CoordDims = ir::resourceCoordComponentCount(Kind);

  Shader::emitConditionalBlock(
    builder, Shader::emitBoundCheck(builder, Compute.globalId, SrcExtent, CoordDims));

  const SsaDef Layer    = ir::resourceIsLayered(Kind)
                            ? Shader::emitExtractVector(builder, Compute.globalId, 2U, 1U)
                            : SsaDef();
  const SsaDef Mip      = builder.makeConstant(0U);

  SsaDef       srcCoord = builder.add(Op::makeIAdd(CoordType, SrcOffset, Compute.globalId));
  SsaDef       dstCoord = builder.add(Op::makeIAdd(CoordType, DstOffset, Compute.globalId));

  srcCoord              = Shader::emitExtractVector(builder, srcCoord, 0U, CoordDims);
  dstCoord              = Shader::emitExtractVector(builder, dstCoord, 0U, CoordDims);

  // Perform actual image loads
  const auto Load       = [&](SsaDef descriptor, VkImageAspectFlagBits aspect) -> SsaDef {
    const Type ValueType(Shader::determineSampledType(key.srcFormat, aspect), 4U);
    return builder.add(
      Op::makeImageLoad(ValueType, descriptor, Mip, Layer, srcCoord, SsaDef(), SsaDef()));
  };

  Texel texel;
  texel.value = Load(Srv, MainAspect);

  if (srvStencil) {
    texel.stencil = Load(srvStencil, VK_IMAGE_ASPECT_STENCIL_BIT);
  }

  const SsaDef Index  = emitTexelIndex(builder, dstCoord, Layer, DstExtent);
  const SsaDef Result = emitEncodeTexel(builder, key, texel);

  // Upstream uses the image instruction for the texel buffer, with the layer of the image
  builder.add(Op::makeImageStore(Uav, Layer, Index, Result));
  return helper.buildShader(builder);
}

/// @brief Creates a pipeline that draws to the destination image of a copy
auto createCopyToImagePipeline(SwvkDevice&               device,
                               const SwvkPipelineLayout* layout,
                               dakt::span<const uint32t> vsCode,
                               dakt::span<const uint32t> fsCode,
                               VkFormat                  dstFormat,
                               VkImageAspectFlags        dstAspects,
                               VkSampleCountFlagBits     samples,
                               bool                      bitwiseStencil) -> VkPipeline {
  constexpr uint32t     kStencilMask   = 0xFFU;
  constexpr dakt::array kDynamicStates = {VK_DYNAMIC_STATE_STENCIL_WRITE_MASK};

  const bool            bDepth         = (dstAspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U;
  const bool            bStencil       = (dstAspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U;

  VkStencilOpState      stencilOp      = {};
  stencilOp.failOp                     = VK_STENCIL_OP_REPLACE;
  stencilOp.passOp                     = VK_STENCIL_OP_REPLACE;
  stencilOp.depthFailOp                = VK_STENCIL_OP_REPLACE;
  stencilOp.compareOp                  = VK_COMPARE_OP_ALWAYS;
  stencilOp.writeMask                  = kStencilMask;
  stencilOp.reference                  = kStencilMask;

  auto dsState                         = vk::makeStruct<VkPipelineDepthStencilStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
  dsState.depthTestEnable   = bDepth ? VK_TRUE : VK_FALSE;
  dsState.depthWriteEnable  = bDepth ? VK_TRUE : VK_FALSE;
  dsState.depthCompareOp    = VK_COMPARE_OP_ALWAYS;
  dsState.stencilTestEnable = bStencil ? VK_TRUE : VK_FALSE;
  dsState.front             = stencilOp;
  dsState.back              = stencilOp;

  util::SwvkBuiltInGraphicsState state;
  state.vs          = util::SwvkBuiltInShaderStage(vsCode);
  state.fs          = util::SwvkBuiltInShaderStage(fsCode);
  state.sampleCount = samples;

  if (bDepth || bStencil) {
    state.depthFormat = dstFormat;
    state.dsState     = &dsState;
  } else {
    state.colorFormats[0U] = dstFormat;
  }

  if (bStencil && bitwiseStencil) {
    state.dynamicStates = kDynamicStates;
  }

  return device.createBuiltInGraphicsPipeline(layout, state);
}

/// @returns The pipeline for a key, which @p create creates if there is none yet
template <typename Map, typename Create>
auto getOrCreate(Map& map, const typename Map::key_type& key, const Create& create)
  -> Map::mapped_type {
  if (const auto Entry = map.find(key); Entry != map.end()) {
    return Entry->second;
  }

  return map.try_emplace(key, create()).first->second;
}

template <typename Map> void destroyPipelines(const vk::DeviceFn& vkd, const Map& map) {
  for (const auto& [key, meta] : map) {
    vkd.vkDestroyPipeline(vkd.device(), meta.pipeline, nullptr);
  }
}

} // namespace

SwvkMetaCopyObjects::SwvkMetaCopyObjects(SwvkDevice* device)
    : m_device(device) {
}

SwvkMetaCopyObjects::~SwvkMetaCopyObjects() {
  const vk::DeviceFn& vkd = *m_device->vkd();

  destroyPipelines(vkd, m_image_copy_pipelines);
  destroyPipelines(vkd, m_input_attachment_copy_pipelines);
  destroyPipelines(vkd, m_buffer_to_image_copy_pipelines);
  destroyPipelines(vkd, m_image_to_buffer_copy_pipelines);
}

auto SwvkMetaCopyObjects::getPipeline(const SwvkMetaImageCopy::Key& key) -> SwvkMetaImageCopy {
  const dakt::scoped_lock Lock(m_mutex);
  return getOrCreate(m_image_copy_pipelines, key, [this, &key]() -> SwvkMetaImageCopy {
    return createPipeline(key);
  });
}

auto SwvkMetaCopyObjects::getPipeline(const SwvkMetaInputAttachmentImageCopy::Key& key)
  -> SwvkMetaInputAttachmentImageCopy {
  const dakt::scoped_lock Lock(m_mutex);
  return getOrCreate(
    m_input_attachment_copy_pipelines, key, [this, &key]() -> SwvkMetaInputAttachmentImageCopy {
      return createPipeline(key);
    });
}

auto SwvkMetaCopyObjects::getPipeline(const SwvkMetaBufferToImageCopy::Key& key)
  -> SwvkMetaBufferToImageCopy {
  const dakt::scoped_lock Lock(m_mutex);
  return getOrCreate(m_buffer_to_image_copy_pipelines,
                     key,
                     [this, &key]() -> SwvkMetaBufferToImageCopy { return createPipeline(key); });
}

auto SwvkMetaCopyObjects::getPipeline(const SwvkMetaImageToBufferCopy::Key& key)
  -> SwvkMetaImageToBufferCopy {
  const dakt::scoped_lock Lock(m_mutex);
  return getOrCreate(m_image_to_buffer_copy_pipelines,
                     key,
                     [this, &key]() -> SwvkMetaImageToBufferCopy { return createPipeline(key); });
}

auto SwvkMetaCopyObjects::getCopyImageFormats(VkFormat           dstFormat,
                                              VkImageAspectFlags dstAspect,
                                              VkFormat           srcFormat,
                                              VkImageAspectFlags srcAspect) noexcept
  -> SwvkMetaCopyFormats {
  constexpr VkDeviceSize kSmallBlock = 8U;

  const SwvkFormatInfo*  pSrcFormat  = lookupFormatInfo(srcFormat);
  const SwvkFormatInfo*  pDstFormat  = lookupFormatInfo(dstFormat);

  if (pDstFormat->flags.test(SwvkFormatFlag::kBlockCompressed)
      || pSrcFormat->flags.test(SwvkFormatFlag::kBlockCompressed)) {
    const VkFormat UintFormat =
      pDstFormat->elementSize > kSmallBlock ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32_UINT;
    return {.dstFormat = UintFormat, .srcFormat = UintFormat};
  }

  if (dstAspect == srcAspect) {
    return {.dstFormat = dstFormat, .srcFormat = dstFormat};
  }

  if (dstAspect == VK_IMAGE_ASPECT_COLOR_BIT && srcAspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
    switch (srcFormat) {
      case VK_FORMAT_D16_UNORM:
        return {.dstFormat = VK_FORMAT_R16_UNORM, .srcFormat = VK_FORMAT_D16_UNORM};
      case VK_FORMAT_D32_SFLOAT:
        return {.dstFormat = VK_FORMAT_R32_SFLOAT, .srcFormat = VK_FORMAT_D32_SFLOAT};
      default: return {};
    }
  }

  if (dstAspect == VK_IMAGE_ASPECT_DEPTH_BIT && srcAspect == VK_IMAGE_ASPECT_COLOR_BIT) {
    switch (dstFormat) {
      case VK_FORMAT_D16_UNORM:
        return {.dstFormat = VK_FORMAT_D16_UNORM, .srcFormat = VK_FORMAT_R16_UNORM};
      case VK_FORMAT_D32_SFLOAT:
        return {.dstFormat = VK_FORMAT_D32_SFLOAT, .srcFormat = VK_FORMAT_R32_SFLOAT};
      default: return {};
    }
  }

  return {};
}

auto SwvkMetaCopyObjects::createPipeline(const SwvkMetaImageCopy::Key& key) const
  -> SwvkMetaImageCopy {
  constexpr dakt::array kBindings = {
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT),
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT),
  };

  SwvkMetaImageCopy result;
  result.layout = m_device->createBuiltInPipelineLayout(
    {}, kGraphicsStages, sizeof(SwvkMetaImageCopy::Args), kBindings);

  const dakt::vector<uint32t> VsCode = createVs(key, result.layout);
  const dakt::vector<uint32t> PsCode = createPs(key, result.layout);

  result.pipeline                    = createCopyToImagePipeline(*m_device,
                                                                 result.layout,
                                                                 VsCode,
                                                                 PsCode,
                                                                 key.dstFormat,
                                                                 key.dstAspects,
                                                                 key.samples,
                                                                 key.bitwiseStencil != VK_FALSE);
  return result;
}

auto SwvkMetaCopyObjects::createPipeline(const SwvkMetaInputAttachmentImageCopy::Key& key) const
  -> SwvkMetaInputAttachmentImageCopy {
  constexpr dakt::array kBindings = {
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1U, VK_SHADER_STAGE_FRAGMENT_BIT),
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT),
  };

  SwvkMetaInputAttachmentImageCopy result;
  result.layout = m_device->createBuiltInPipelineLayout(
    {}, kGraphicsStages, sizeof(SwvkMetaInputAttachmentImageCopy::Args), kBindings);

  const dakt::vector<uint32t> VsCode = createVs(key, result.layout);
  const dakt::vector<uint32t> PsCode = createPs(key, result.layout);

  // Disable depth-stencil writes and all color writes
  const auto DsState                 = vk::makeStruct<VkPipelineDepthStencilStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
  constexpr dakt::array<VkPipelineColorBlendAttachmentState, kMaxNumRenderTargets> kAttachments =
    {};

  util::SwvkBuiltInGraphicsState state;
  state.vs           = util::SwvkBuiltInShaderStage(VsCode);
  state.fs           = util::SwvkBuiltInShaderStage(PsCode);
  state.dsState      = &DsState;
  state.cbAttachment = kAttachments.data();
  state.depthFormat  = key.depthFormat;
  state.colorFormats = key.colorFormats;

  result.pipeline    = m_device->createBuiltInGraphicsPipeline(result.layout, state);
  return result;
}

auto SwvkMetaCopyObjects::createPipeline(const SwvkMetaBufferToImageCopy::Key& key) const
  -> SwvkMetaBufferToImageCopy {
  constexpr dakt::array kBindings = {
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1U, VK_SHADER_STAGE_FRAGMENT_BIT),
  };

  SwvkMetaBufferToImageCopy result;
  result.layout = m_device->createBuiltInPipelineLayout(
    {}, kGraphicsStages, sizeof(SwvkMetaBufferToImageCopy::Args), kBindings);

  const dakt::vector<uint32t> VsCode = createVs(key, result.layout);
  const dakt::vector<uint32t> PsCode = createPs(key, result.layout);

  result.pipeline                    = createCopyToImagePipeline(*m_device,
                                                                 result.layout,
                                                                 VsCode,
                                                                 PsCode,
                                                                 key.dstFormat,
                                                                 key.dstAspects,
                                                                 key.samples,
                                                                 key.bitwiseStencil != VK_FALSE);
  return result;
}

auto SwvkMetaCopyObjects::createPipeline(const SwvkMetaImageToBufferCopy::Key& key) const
  -> SwvkMetaImageToBufferCopy {
  constexpr dakt::array kBindings = {
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1U, VK_SHADER_STAGE_COMPUTE_BIT),
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT),
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT),
  };

  SwvkMetaImageToBufferCopy result;
  result.layout = m_device->createBuiltInPipelineLayout(
    {}, VK_SHADER_STAGE_COMPUTE_BIT, sizeof(SwvkMetaImageToBufferCopy::Args), kBindings);

  const dakt::vector<uint32t> Code = createCs(key, result.layout);

  result.pipeline =
    m_device->createBuiltInComputePipeline(result.layout, util::SwvkBuiltInShaderStage(Code));
  result.workgroupSize = determineWorkgroupSize(key.srcViewType);
  return result;
}

DAKTLIB_END_NAMESPACE_SWVK
