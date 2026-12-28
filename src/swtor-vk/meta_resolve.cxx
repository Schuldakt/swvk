/// @file meta_resolve.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Views and graphics pipelines that resolve multisampled images
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <log/log.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/meta_resolve.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader_builtin.hxx>
#include <swtor-vk/util.hxx>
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
using ir::OpCode;
using ir::ScalarType;
using ir::SsaDef;
using ir::Type;
using Shader = SwvkBuiltInShader;

/// @brief The loaded shader arguments
struct PushArgs {
    SsaDef srcOffset;
    SsaDef extent;
    SsaDef layer;
    SsaDef stencilBit;
};

auto loadPushArgs(ir::Builder& builder) -> PushArgs {
  using Args = SwvkMetaResolve::Args;

  constexpr BasicType kScalar(ScalarType::kU32);
  constexpr BasicType kCoord(ScalarType::kU32, 2U);

  // Evaluated in order, like everything in a braced initializer
  return {
   .srcOffset  = Shader::declarePushData(builder, kCoord, offsetof(Args, srcOffset), "srcOffset"),
   .extent     = Shader::declarePushData(builder, kCoord, offsetof(Args, extent), "extent"),
   .layer      = Shader::declarePushData(builder, kScalar, offsetof(Args, layer), "layer"),
   .stencilBit = Shader::declarePushData(builder, kScalar, offsetof(Args, stencilBit), "mask"),
  };
}

auto getModeName(VkResolveModeFlagBits mode) noexcept -> dakt::string_view {
  switch (mode) {
    case VK_RESOLVE_MODE_NONE           : return "none";
    case VK_RESOLVE_MODE_SAMPLE_ZERO_BIT: return "sz";
    case VK_RESOLVE_MODE_MIN_BIT        : return "min";
    case VK_RESOLVE_MODE_MAX_BIT        : return "max";
    case VK_RESOLVE_MODE_AVERAGE_BIT    : return "avg";
    default                             : return "unknown";
  }
}

auto getName(const SwvkMetaResolve::Key& key, dakt::string_view type) -> dakt::string {
  constexpr dakt::string_view kViewPrefix   = "VK_IMAGE_VIEW_TYPE_";
  constexpr dakt::string_view kFormatPrefix = "VK_FORMAT_";

  const VkImageAspectFlags    Aspects       = lookupFormatInfo(key.format)->aspectMask;

  dakt::string name = str::format("meta_",
                                  type,
                                  "_resolve_",
                                  str::format(key.viewType).substr(kViewPrefix.size()),
                                  "_",
                                  str::format(key.format).substr(kFormatPrefix.size()),
                                  "_x",
                                  static_cast<uint32t>(key.samples));

  if ((Aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0U) {
    name += str::format("_color_", getModeName(key.mode));
  }

  if ((Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
    name += str::format("_depth_", getModeName(key.mode));
  }

  if ((Aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
    name += str::format("_stencil_", getModeName(key.modeStencil));
  }

  if (key.sample != 0U) {
    name += str::format("_sample_", key.sample);
  }

  return str::toLower(dakt::move(name));
}

auto getAspectName(VkImageAspectFlagBits aspect) noexcept -> dakt::string_view {
  switch (aspect) {
    case VK_IMAGE_ASPECT_DEPTH_BIT  : return "depth";
    case VK_IMAGE_ASPECT_STENCIL_BIT: return "stencil";
    default                         : return "color";
  }
}

auto getMinMaxOp(ScalarType type, bool isMax) noexcept -> OpCode {
  switch (type) {
    case ScalarType::kF32: return isMax ? OpCode::kFMax : OpCode::kFMin;
    case ScalarType::kU32: return isMax ? OpCode::kUMax : OpCode::kUMin;
    // Sampled types are nothing else
    default              : return isMax ? OpCode::kSMax : OpCode::kSMin;
  }
}

/// @brief Combines a sample with those before it
auto emitAccumulate(ir::Builder&          builder,
                    VkResolveModeFlagBits mode,
                    BasicType             pixelType,
                    SsaDef                sample,
                    SsaDef                accum) -> SsaDef {
  switch (mode) {
    case VK_RESOLVE_MODE_AVERAGE_BIT:
      return builder.add(Op::makeFAdd(Type(pixelType), sample, accum));

    case VK_RESOLVE_MODE_MIN_BIT:
    case VK_RESOLVE_MODE_MAX_BIT:
      {
        const OpCode Code = getMinMaxOp(pixelType.getBaseType(), mode == VK_RESOLVE_MODE_MAX_BIT);
        return builder.add(Op(Code, Type(pixelType)).addOperands(sample, accum));
      }

    case VK_RESOLVE_MODE_SAMPLE_ZERO_BIT: return accum;

    default:
      Logger::error(str::format("SwvkMetaResolveObjects: Unhandled resolve mode: ",
                                static_cast<uint32t>(mode)));
      return accum;
  }
}

/// @brief Adds a function that resolves one aspect of a pixel, and calls it
/// @param builder Shader builder
/// @param key Pipeline properties
/// @param coordArg Pixel coordinate, a 2D uint vector
/// @param layerArg Array layer. Null if the image is not layered.
/// @param aspect The aspect
/// @returns A vector for color. For depth-stencil, a scalar that can be exported as-is.
auto emitResolve(ir::Builder&                builder,
                 const SwvkMetaResolve::Key& key,
                 SsaDef                      coordArg,
                 SsaDef                      layerArg,
                 VkImageAspectFlagBits       aspect) -> SsaDef {
  const bool                  bStencil = aspect == VK_IMAGE_ASPECT_STENCIL_BIT;
  const ScalarType            BaseType = Shader::determineSampledType(key.format, aspect);
  const BasicType             PixelBasicType(BaseType, 4U);
  const Type                  PixelType(PixelBasicType);
  const Type                  ResultType(BaseType, aspect == VK_IMAGE_ASPECT_COLOR_BIT ? 4U : 1U);

  const VkResolveModeFlagBits Mode       = bStencil ? key.modeStencil : key.mode;
  const auto                  Samples    = static_cast<uint32t>(key.samples);
  const dakt::string_view     AspectName = getAspectName(aspect);

  // Declare new function at the start of the shader
  const auto   Code                      = builder.getCode();
  const SsaDef CodeStart  = Code.begin() != Code.end() ? Code.begin()->getDef() : SsaDef();

  Op           functionOp = Op::makeFunction(ResultType);

  // Declare coordinate and, if necessary, layer parameters
  SsaDef coord            = builder.add(Op::makeDclParam(Type(ScalarType::kU32, 2U)));
  builder.add(Op::makeDebugName(coord, "coord"));
  functionOp.addOperand(coord);

  SsaDef layer;

  if (layerArg) {
    layer = builder.add(Op::makeDclParam(Type(ScalarType::kU32)));
    builder.add(Op::makeDebugName(layer, "layer"));
    functionOp.addOperand(layer);
  }

  const SsaDef Function = builder.addBefore(CodeStart, dakt::move(functionOp));
  const SsaDef Cursor   = builder.setCursor(Function);

  // Debug name for readability
  builder.add(Op::makeDebugName(Function, str::format("resolve_", AspectName)));
  builder.add(Op::makeLabel());

  // Load function parameters
  coord = builder.add(Op::makeParamLoad(builder.getOp(coord).getType(), Function, coord));

  if (layer) {
    layer = builder.add(Op::makeParamLoad(builder.getOp(layer).getType(), Function, layer));
  }

  // Declare resource. Stencil uses binding index 1, everything else is 0.
  const SsaDef Resource = Shader::declareImageSrv(builder,
                                                  bStencil ? 1U : 0U,
                                                  str::format(AspectName, "_ms"),
                                                  key.viewType,
                                                  key.format,
                                                  aspect,
                                                  key.samples);

  const auto   Load     = [&](uint32t index) -> SsaDef {
    return builder.add(Op::makeImageLoad(
      PixelType, Resource, SsaDef(), layer, coord, builder.makeConstant(index), SsaDef()));
  };

  // Load first sample as-is, we're going to need it regardless of the resolve mode
  SsaDef accum = Load(Mode == VK_RESOLVE_MODE_SAMPLE_ZERO_BIT ? key.sample : 0U);

  for (uint32t i = 1U; i < Samples; i++) {
    accum = emitAccumulate(builder, Mode, PixelBasicType, Load(i), accum);
  }

  // For AVERAGE resolves, divide by sample count right away
  if (Mode == VK_RESOLVE_MODE_AVERAGE_BIT) {
    const float  fFactor = 1.0F / static_cast<float>(Samples);
    const SsaDef Factor  = builder.makeConstant(fFactor, fFactor, fFactor, fFactor);
    accum                = builder.add(Op::makeFMul(PixelType, accum, Factor));
  }

  // Only return components that are needed for the format
  accum = Shader::emitFormatVector(builder, key.format, accum);
  builder.add(Op::makeReturn(ResultType, accum));
  builder.add(Op::makeFunctionEnd());

  // Emit function call
  builder.setCursor(Cursor);

  Op callOp = Op::makeFunctionCall(ResultType, Function);
  callOp.addParam(coordArg);

  if (layerArg) {
    callOp.addParam(layerArg);
  }

  return builder.add(dakt::move(callOp));
}

auto createVs(const SwvkMetaResolve::Key& key, const SwvkPipelineLayout* layout)
  -> dakt::vector<uint32t> {
  const Type                    CoordType(ScalarType::kF32, 2U);

  ir::Builder                   builder;

  Shader                        helper(layout, getName(key, "vs"));
  const SwvkBuiltInVertexShader Vertex = helper.buildFullscreenVertexShader(builder);

  // Only export layer if the resolve is actually layered. The destination layer count must match
  // the source layer count for this to work anyway.
  const PushArgs Args                  = loadPushArgs(builder);

  if (ir::resourceIsLayered(Shader::determineResourceKind(key.viewType, key.samples))) {
    Shader::exportBuiltIn(builder, ir::BuiltIn::kLayerIndex, Args.layer);
  }

  // Apply source offset and extent before exporting image coordinate
  const SsaDef Offset = builder.add(Op::makeConvertItoF(CoordType, Args.srcOffset));
  const SsaDef Extent = builder.add(Op::makeConvertItoF(CoordType, Args.extent));
  const SsaDef Coord  = builder.add(Op::makeFMad(CoordType, Vertex.coord, Extent, Offset));

  Shader::exportOutput(builder, 0U, Coord, "coord");
  return helper.buildShader(builder);
}

/// @brief Writes a stencil value, or only the bit that is selected by the shader arguments
void exportStencil(ir::Builder& builder, SsaDef value, SsaDef stencilBit) {
  if (!stencilBit) {
    // Export stencil ref directly on devices that support this
    Shader::exportBuiltIn(builder, ir::BuiltIn::kStencilRef, value);
    return;
  }

  // In discard mode, check if the current bit is set in the returned stencil mask and discard the
  // fragment if not. This requires that stencil is resolved separately from depth, otherwise this
  // will break the depth resolve.
  const SsaDef Zero       = builder.makeConstant(0U);
  const SsaDef Masked     = builder.add(Op::makeIAnd(Type(ScalarType::kU32), value, stencilBit));
  const SsaDef Cond       = builder.add(Op::makeIEq(Type(ScalarType::kBool), Masked, Zero));

  const SsaDef MergeBlock = Shader::emitConditionalBlock(builder, Cond);
  builder.add(Op::makeDemote());
  builder.setCursor(MergeBlock);
}

auto createPs(const SwvkMetaResolve::Key& key, const SwvkPipelineLayout* layout)
  -> dakt::vector<uint32t> {
  ir::Builder builder;

  Shader      helper(layout, getName(key, "ps"));
  helper.buildPixelShader(builder);

  const PushArgs Args = loadPushArgs(builder);

  // Load source image coordinate as integers
  SsaDef coord        = Shader::declareInput(builder, BasicType(ScalarType::kF32, 2U), 0U, "coord");
  coord               = builder.add(Op::makeConvertFtoI(Type(ScalarType::kU32, 2U), coord));

  const ir::ResourceKind Kind      = Shader::determineResourceKind(key.viewType, key.samples);
  const SsaDef           Layer     = ir::resourceIsLayered(Kind) ? Args.layer : SsaDef();

  // Emit code for the actual resolves and export to the respective output, depending on the aspects
  // being resolved
  const VkImageAspectFlags Aspects = lookupFormatInfo(key.format)->aspectMask;

  if ((Aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0U) {
    const SsaDef Value = emitResolve(builder, key, coord, Layer, VK_IMAGE_ASPECT_COLOR_BIT);
    Shader::exportOutput(builder, 0U, Value, "color");
    return helper.buildShader(builder);
  }

  if ((Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U && key.mode != VK_RESOLVE_MODE_NONE) {
    const SsaDef Value = emitResolve(builder, key, coord, Layer, VK_IMAGE_ASPECT_DEPTH_BIT);
    Shader::exportBuiltIn(builder, ir::BuiltIn::kDepth, Value);
  }

  if ((Aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U && key.modeStencil != VK_RESOLVE_MODE_NONE) {
    const SsaDef Value = emitResolve(builder, key, coord, Layer, VK_IMAGE_ASPECT_STENCIL_BIT);
    exportStencil(builder, Value, key.bitwiseStencil != VK_FALSE ? Args.stencilBit : SsaDef());
  }

  return helper.buildShader(builder);
}

} // namespace

SwvkMetaResolveViews::SwvkMetaResolveViews(SwvkImage&                      dstImage,
                                           const VkImageSubresourceLayers& dstSubresources,
                                           VkFormat                        dstFormat,
                                           SwvkImage&                      srcImage,
                                           const VkImageSubresourceLayers& srcSubresources,
                                           VkFormat                        srcFormat,
                                           VkShaderStageFlags              shaderStage) {
  SwvkImageViewKey viewInfo;
  viewInfo.format     = dstFormat;
  viewInfo.aspects    = dstSubresources.aspectMask;
  viewInfo.mipIndex   = static_cast<uint8t>(dstSubresources.mipLevel);
  viewInfo.mipCount   = 1U;
  viewInfo.layerIndex = static_cast<uint16t>(dstSubresources.baseArrayLayer);
  viewInfo.layerCount = static_cast<uint16t>(dstSubresources.layerCount);

  if ((shaderStage & VK_SHADER_STAGE_COMPUTE_BIT) != 0U) {
    viewInfo.usage = VK_IMAGE_USAGE_STORAGE_BIT;
  } else if ((lookupFormatInfo(dstFormat)->aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) != 0U) {
    viewInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  } else {
    viewInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  }

  viewInfo.viewType   = viewType(dstImage, dstSubresources, viewInfo.usage);
  dstView             = dstImage.createView(viewInfo);

  viewInfo.format     = srcFormat;
  viewInfo.aspects    = srcSubresources.aspectMask;
  viewInfo.mipIndex   = static_cast<uint8t>(srcSubresources.mipLevel);
  viewInfo.layerIndex = static_cast<uint16t>(srcSubresources.baseArrayLayer);
  viewInfo.layerCount = static_cast<uint16t>(srcSubresources.layerCount);

  if (shaderStage != 0U) {
    // A shader can only read one aspect through a view. If stencil is all there is, upstream
    // creates a view without any aspect here, which is invalid.
    if (viewInfo.aspects != VK_IMAGE_ASPECT_STENCIL_BIT) {
      viewInfo.aspects &= ~VkImageAspectFlags{VK_IMAGE_ASPECT_STENCIL_BIT};
    }

    viewInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
  }

  viewInfo.viewType = viewType(srcImage, srcSubresources, viewInfo.usage);
  srcView           = srcImage.createView(viewInfo);

  if (shaderStage != 0U && (srcSubresources.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
    viewInfo.aspects = VK_IMAGE_ASPECT_STENCIL_BIT;
    srcStencilView   = srcImage.createView(viewInfo);
  }
}

auto SwvkMetaResolveViews::viewType(const SwvkImage&                image,
                                    const VkImageSubresourceLayers& subresources,
                                    VkImageUsageFlags usage) noexcept -> VkImageViewType {
  constexpr VkImageUsageFlags kRenderTarget =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

  const bool bLayered = subresources.layerCount > 1U;

  switch (image.info().type) {
    case VK_IMAGE_TYPE_1D: return bLayered ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
    case VK_IMAGE_TYPE_2D: return bLayered ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    case VK_IMAGE_TYPE_3D:
      return (usage & kRenderTarget) != 0U ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_3D;
    default: return VK_IMAGE_VIEW_TYPE_MAX_ENUM;
  }
}

SwvkMetaResolveObjects::SwvkMetaResolveObjects(SwvkDevice* device)
    : m_device(device) {
}

SwvkMetaResolveObjects::~SwvkMetaResolveObjects() {
  const auto& vkd = m_device->vkd();

  for (const auto& [key, meta] : m_pipelines) {
    vkd->vkDestroyPipeline(vkd->device(), meta.pipeline, nullptr);
  }
}

auto SwvkMetaResolveObjects::getPipeline(const SwvkMetaResolve::Key& key) -> SwvkMetaResolve {
  const dakt::scoped_lock Lock(m_mutex);

  if (const auto Entry = m_pipelines.find(key); Entry != m_pipelines.end()) {
    return Entry->second;
  }

  return m_pipelines.try_emplace(key, createPipeline(key)).first->second;
}

auto SwvkMetaResolveObjects::createPipeline(const SwvkMetaResolve::Key& key) const
  -> SwvkMetaResolve {
  constexpr uint32t     kStencilMask = 0xFFU;

  constexpr dakt::array kBindings    = {
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT),
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT),
  };

  constexpr dakt::array    kDynamicStates = {VK_DYNAMIC_STATE_STENCIL_WRITE_MASK};

  const VkImageAspectFlags Aspects        = lookupFormatInfo(key.format)->aspectMask;
  const bool               bDepth         = key.mode != VK_RESOLVE_MODE_NONE;
  const bool               bStencil       = key.modeStencil != VK_RESOLVE_MODE_NONE;

  SwvkMetaResolve          result;
  result.layout =
    m_device->createBuiltInPipelineLayout({},
                                          VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT,
                                          sizeof(SwvkMetaResolve::Args),
                                          kBindings);

  VkStencilOpState stencilOp = {};
  stencilOp.failOp           = VK_STENCIL_OP_REPLACE;
  stencilOp.passOp           = VK_STENCIL_OP_REPLACE;
  stencilOp.depthFailOp      = VK_STENCIL_OP_REPLACE;
  stencilOp.compareOp        = VK_COMPARE_OP_ALWAYS;
  stencilOp.writeMask        = kStencilMask;
  stencilOp.reference        = kStencilMask;

  auto dsState               = vk::makeStruct<VkPipelineDepthStencilStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
  dsState.depthTestEnable               = bDepth ? VK_TRUE : VK_FALSE;
  dsState.depthWriteEnable              = bDepth ? VK_TRUE : VK_FALSE;
  dsState.depthCompareOp                = VK_COMPARE_OP_ALWAYS;
  dsState.stencilTestEnable             = bStencil ? VK_TRUE : VK_FALSE;
  dsState.front                         = stencilOp;
  dsState.back                          = stencilOp;

  const dakt::vector<uint32t>    VsCode = createVs(key, result.layout);
  const dakt::vector<uint32t>    PsCode = createPs(key, result.layout);

  util::SwvkBuiltInGraphicsState state;
  state.vs = util::SwvkBuiltInShaderStage(VsCode);
  state.fs = util::SwvkBuiltInShaderStage(PsCode);

  if ((Aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0U) {
    state.colorFormats[0U] = key.format;
  }

  if ((Aspects & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0U) {
    state.depthFormat = key.format;
    state.dsState     = &dsState;
  }

  if ((Aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U && bStencil && key.bitwiseStencil != VK_FALSE) {
    // When resolving stencil in discard mode, we essentially write one bit at a time by adjusting
    // the write mask. Add the corresponding dynamic state.
    state.dynamicStates = kDynamicStates;
  }

  result.pipeline = m_device->createBuiltInGraphicsPipeline(result.layout, state);
  return result;
}

DAKTLIB_END_NAMESPACE_SWVK
