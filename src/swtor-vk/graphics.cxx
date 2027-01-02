/// @file graphics.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Graphics pipelines, their variants and the state they are compiled from
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <exception>
#include <format>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <config/config.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/compute.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_io.hxx>
#include <swtor-vk/util.hxx>
#include <sync/spinlock.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for the messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Number of characters of each shader name that the name of a pipeline contains
constexpr usize kDebugNameLength               = 10U;
/// Number of dynamic states handled without a heap allocation
constexpr usize kEmbeddedDynamicStates         = 8U;
/// Number of pipeline libraries that a base pipeline is linked from
constexpr usize kLibraryCount                  = 4U;
/// Width of lines that matches what D3D draws
constexpr float kRectangularLineWidth          = 1.4F;
/// Number of probes between two yields while waiting for another thread to compile a pipeline
constexpr uint32t kCompileSpinCount            = 1'000U;
/// Index of the alpha component in a swizzle
constexpr uint32t               kAlphaIndex    = 3U;

constexpr VkColorComponentFlags kRgbaWriteMask = VK_COLOR_COMPONENT_R_BIT
                                                 | VK_COLOR_COMPONENT_G_BIT
                                                 | VK_COLOR_COMPONENT_B_BIT
                                                 | VK_COLOR_COMPONENT_A_BIT;

/// @returns The vertex input locations that the pipeline state provides
auto getProvidedLocations(const SwvkGraphicsPipelineStateInfo& state) noexcept -> uint32t {
  uint32t result = 0U;

  for (uint32t i = 0U; i < state.il.attributeCount(); i++) {
    result |= 1U << state.ilAttributes[i].location();
  }

  return result;
}

/// @returns Flags for render targets that are also read as textures
auto getFeedbackLoopFlags(VkImageAspectFlags feedbackLoop) noexcept -> VkPipelineCreateFlags2 {
  VkPipelineCreateFlags2 result = 0U;

  if ((feedbackLoop & VK_IMAGE_ASPECT_COLOR_BIT) != 0U) {
    result |= VK_PIPELINE_CREATE_2_COLOR_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
  }

  if ((feedbackLoop & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
    result |= VK_PIPELINE_CREATE_2_DEPTH_STENCIL_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
  }

  return result;
}

/// @returns Flags for the binding model of a device
auto getBindingModelFlagsFor(const SwvkDevice& device) noexcept -> VkPipelineCreateFlags2 {
  if (device.canUseDescriptorHeap()) {
    return VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT;
  }

  if (device.canUseDescriptorBuffer()) {
    return VK_PIPELINE_CREATE_2_DESCRIPTOR_BUFFER_BIT_EXT;
  }

  return 0U;
}

/// @returns Whether sample count and sample mask can be dynamic
auto hasDynamicMultisampleState(const SwvkDevice& device) noexcept -> bool {
  const auto& features = device.features().extExtendedDynamicState3;

  return features.extendedDynamicState3RasterizationSamples
         != VK_FALSE
         && features.extendedDynamicState3SampleMask
         != VK_FALSE;
}

/// @returns Whether alpha-to-coverage can be dynamic as well
auto hasDynamicAlphaToCoverage(const SwvkDevice& device) noexcept -> bool {
  return hasDynamicMultisampleState(device)
         && device.features().extExtendedDynamicState3.extendedDynamicState3AlphaToCoverageEnable
         != VK_FALSE;
}

/// @brief Creates a pipeline library for vertex input or fragment output
/// @throws SwvkError if it cannot be created
auto createStateLibrary(const SwvkDevice&                   device,
                        const VkGraphicsPipelineCreateInfo& info,
                        dakt::string_view                   what) -> VkPipeline {
  const auto&    vkd    = device.vkd();

  VkPipeline     Handle = VK_NULL_HANDLE;
  const VkResult Result =
    vkd->vkCreateGraphicsPipelines(vkd->device(), VK_NULL_HANDLE, 1U, &info, nullptr, &Handle);

  if (Result != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to create ", what, " pipeline library: ", Result));
  }

  return Handle;
}

auto isSameBinding(const VkVertexInputBindingDescription& a,
                   const VkVertexInputBindingDescription& b) noexcept -> bool {
  return a.binding == b.binding && a.stride == b.stride && a.inputRate == b.inputRate;
}

auto isSameAttribute(const VkVertexInputAttributeDescription& a,
                     const VkVertexInputAttributeDescription& b) noexcept -> bool {
  return a.location
         == b.location
         && a.binding
         == b.binding
         && a.format
         == b.format
         && a.offset
         == b.offset;
}

auto isSameDivisor(const VkVertexInputBindingDivisorDescription& a,
                   const VkVertexInputBindingDivisorDescription& b) noexcept -> bool {
  return a.binding == b.binding && a.divisor == b.divisor;
}

/// @returns Whether two blend states do the same. Factors do not matter if blending is disabled.
auto isSameBlend(const VkPipelineColorBlendAttachmentState& a,
                 const VkPipelineColorBlendAttachmentState& b) noexcept -> bool {
  if (a.blendEnable != b.blendEnable || a.colorWriteMask != b.colorWriteMask) {
    return false;
  }

  return a.blendEnable
         == VK_FALSE
         || (a.srcColorBlendFactor
             == b.srcColorBlendFactor
             && a.dstColorBlendFactor
             == b.dstColorBlendFactor
             && a.colorBlendOp
             == b.colorBlendOp
             && a.srcAlphaBlendFactor
             == b.srcAlphaBlendFactor
             && a.dstAlphaBlendFactor
             == b.dstAlphaBlendFactor
             && a.alphaBlendOp
             == b.alphaBlendOp);
}

/// @returns Whether the first @p count elements of two arrays are the same
template <typename T, usize N, typename Fn>
auto isSamePrefix(const dakt::array<T, N>& a,
                  const dakt::array<T, N>& b,
                  uint32t                  count,
                  const Fn&                fn) noexcept -> bool {
  return dakt::ranges::equal(dakt::span(a).first(count), dakt::span(b).first(count), fn);
}

auto yesNo(bool value) noexcept -> const char* {
  return value ? "yes" : "no";
}

/// @returns Text for the log about vertex buffers and their attributes
auto describeVertexInput(const SwvkGraphicsPipelineStateInfo& state) -> dakt::string {
  dakt::string result;

  for (const SwvkIlBinding& binding : dakt::span(state.ilBindings).first(state.il.bindingCount())) {
    result += dakt::format("Vertex binding {} [{}]\n", binding.binding(), binding.stride());

    for (const SwvkIlAttribute& attribute :
         dakt::span(state.ilAttributes).first(state.il.attributeCount())) {
      if (attribute.binding() == binding.binding()) {
        result += str::format(
          "  ", attribute.location(), " [", attribute.offset(), "]: ", attribute.format(), "\n");
      }
    }
  }

  return result;
}

/// @returns Text for the log about the depth-stencil attachment
auto describeDepthAttachment(const SwvkRtInfo& rt) -> dakt::string {
  const VkFormat        Format  = rt.getDepthStencilFormat();
  dakt::string          result  = str::format("Depth attachment: ", Format);
  const SwvkFormatInfo* pFormat = lookupFormatInfo(Format);

  if (Format != VK_FORMAT_UNDEFINED && pFormat != nullptr) {
    const VkImageAspectFlags Writable = pFormat->aspectMask & ~rt.getDepthStencilReadOnlyAspects();
    result += dakt::format(" [{}{}]",
                           (Writable & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U ? 'd' : ' ',
                           (Writable & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U ? 's' : ' ');
  }

  return result + "\n";
}

/// @returns Text for the log about the color attachments and how they are blended
auto describeColorAttachments(const SwvkGraphicsPipelineStateInfo& state) -> dakt::string {
  constexpr dakt::string_view kComponents = "rgba";

  dakt::string                result;

  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    const VkFormat Format = state.rt.getColorFormat(i);

    if (Format == VK_FORMAT_UNDEFINED) {
      continue;
    }

    if (result.empty()) {
      result = "Color attachments:\n";
    }

    const SwvkOmAttachmentBlend&   blend    = state.omBlend[i];
    const SwvkOmAttachmentSwizzle& swizzle  = state.omSwizzle[i];

    result                                 += str::format("  ", i, ": ", Format, " [");

    for (const uint32t Component :
         {swizzle.rIndex(), swizzle.gIndex(), swizzle.bIndex(), swizzle.aIndex()}) {
      result += (blend.colorWriteMask() & (1U << Component)) != 0U ? kComponents[Component] : ' ';
    }

    result += "] blend: ";

    if (blend.blendEnable() != VK_FALSE) {
      result += str::format("yes (c:",
                            blend.srcColorBlendFactor(),
                            ",",
                            blend.dstColorBlendFactor(),
                            ",",
                            blend.colorBlendOp(),
                            ";a:",
                            blend.srcAlphaBlendFactor(),
                            ",",
                            blend.dstAlphaBlendFactor(),
                            ",",
                            blend.alphaBlendOp(),
                            ")\n");
    } else {
      result += "no\n";
    }
  }

  return result;
}

} // namespace

SwvkGraphicsPipelineVertexInputState::SwvkGraphicsPipelineVertexInputState(
  const SwvkDevice*                    device,
  const SwvkGraphicsPipelineStateInfo& state,
  const SwvkGraphicsPipelineShaders&   shaders) {
  dakt::array<uint32t, kMaxNumVertexBindings> bindingMap = {};

  iaInfo.topology                                        = state.ia.primitiveTopology();
  iaInfo.primitiveRestartEnable                          = state.ia.primitiveRestart();

  const uint32t AttributeMask = shaders.vs->metadata().inputs.computeMask();
  uint32t       bindingMask   = 0U;

  // Find out which bindings are used based on the attribute mask, and process vertex attributes,
  // filtering out unused ones. Binding numbers follow once the bindings are known.
  for (const SwvkIlAttribute& attribute :
       dakt::span(state.ilAttributes).first(state.il.attributeCount())) {
    if ((AttributeMask & (1U << attribute.location())) != 0U) {
      bindingMask                                            |= 1U << attribute.binding();
      viAttributes[viInfo.vertexAttributeDescriptionCount++]  = attribute.description();
    }
  }

  // Process vertex bindings. We will compact binding numbers on the fly so that vertex buffers can
  // be updated more easily.
  for (uint32t i = 0U; i < state.il.bindingCount(); i++) {
    const SwvkIlBinding& source = state.ilBindings[i];

    if ((bindingMask & (1U << source.binding())) == 0U) {
      continue;
    }

    bindingMap[source.binding()]             = i;

    VkVertexInputBindingDescription& binding = viBindings[viInfo.vertexBindingDescriptionCount++];
    binding                                  = source.description();
    binding.binding                          = i;

    if (source.inputRate() == VK_VERTEX_INPUT_RATE_INSTANCE && source.divisor() != 1U) {
      viDivisors[viDivisorInfo.vertexBindingDivisorCount++] = {.binding = i,
                                                               .divisor = source.divisor()};
    }
  }

  if (viInfo.vertexBindingDescriptionCount != 0U) {
    viInfo.pVertexBindingDescriptions = viBindings.data();

    if (viDivisorInfo.vertexBindingDivisorCount
        != 0U
        && device->features().extVertexAttributeDivisor.vertexAttributeInstanceRateDivisor
        != VK_FALSE) {
      viDivisorInfo.pVertexBindingDivisors = viDivisors.data();
      viInfo.pNext                         = &viDivisorInfo;
    }
  }

  if (viInfo.vertexAttributeDescriptionCount != 0U) {
    for (VkVertexInputAttributeDescription& attribute :
         dakt::span(viAttributes).first(viInfo.vertexAttributeDescriptionCount)) {
      attribute.binding = bindingMap[attribute.binding];
    }

    viInfo.pVertexAttributeDescriptions = viAttributes.data();
  }

  // We need to be consistent with the pipeline state vector since the normalized state may
  // otherwise change behaviour here.
  viUseDynamicVertexStrides = state.useDynamicVertexStrides();
}

auto SwvkGraphicsPipelineVertexInputState::eq(
  const SwvkGraphicsPipelineVertexInputState& other) const noexcept -> bool {
  return iaInfo.topology
         == other.iaInfo.topology
         && iaInfo.primitiveRestartEnable
         == other.iaInfo.primitiveRestartEnable
         && viInfo.vertexBindingDescriptionCount
         == other.viInfo.vertexBindingDescriptionCount
         && viInfo.vertexAttributeDescriptionCount
         == other.viInfo.vertexAttributeDescriptionCount
         && viDivisorInfo.vertexBindingDivisorCount
         == other.viDivisorInfo.vertexBindingDivisorCount
         && viUseDynamicVertexStrides
         == other.viUseDynamicVertexStrides
         && isSamePrefix(
           viBindings, other.viBindings, viInfo.vertexBindingDescriptionCount, isSameBinding)
         && isSamePrefix(viAttributes,
                         other.viAttributes,
                         viInfo.vertexAttributeDescriptionCount,
                         isSameAttribute)
         && isSamePrefix(
           viDivisors, other.viDivisors, viDivisorInfo.vertexBindingDivisorCount, isSameDivisor);
}

auto SwvkGraphicsPipelineVertexInputState::hash() const noexcept -> usize {
  SwvkHashState state;
  state.add(static_cast<usize>(iaInfo.topology));
  state.add(iaInfo.primitiveRestartEnable);
  state.add(viInfo.vertexBindingDescriptionCount);
  state.add(viInfo.vertexAttributeDescriptionCount);
  state.add(viDivisorInfo.vertexBindingDivisorCount);
  state.add(static_cast<usize>(viUseDynamicVertexStrides));

  for (const VkVertexInputBindingDescription& binding :
       dakt::span(viBindings).first(viInfo.vertexBindingDescriptionCount)) {
    state.add(binding.binding);
    state.add(binding.stride);
    state.add(static_cast<usize>(binding.inputRate));
  }

  for (const VkVertexInputAttributeDescription& attribute :
       dakt::span(viAttributes).first(viInfo.vertexAttributeDescriptionCount)) {
    state.add(attribute.location);
    state.add(attribute.binding);
    state.add(static_cast<usize>(attribute.format));
    state.add(attribute.offset);
  }

  for (const VkVertexInputBindingDivisorDescription& divisor :
       dakt::span(viDivisors).first(viDivisorInfo.vertexBindingDivisorCount)) {
    state.add(divisor.binding);
    state.add(divisor.divisor);
  }

  return state.value();
}

SwvkGraphicsPipelineVertexInputLibrary::SwvkGraphicsPipelineVertexInputLibrary(
  SwvkDevice* device, const SwvkGraphicsPipelineVertexInputState& state)
    : m_device(device) {
  constexpr VkDynamicState kDynamicState = VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE;

  auto                     dyInfo        = vk::makeStruct<VkPipelineDynamicStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);

  if (state.viUseDynamicVertexStrides) {
    dyInfo.dynamicStateCount = 1U;
    dyInfo.pDynamicStates    = &kDynamicState;
  }

  auto flags = vk::makeStruct<VkPipelineCreateFlags2CreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);
  flags.flags  = VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR | getBindingModelFlagsFor(*device);

  auto libInfo = vk::makeStruct<VkGraphicsPipelineLibraryCreateInfoEXT>(
    VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT);
  libInfo.pNext = &flags;
  libInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT;

  auto info =
    vk::makeStruct<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
  info.pNext               = &libInfo;
  info.pVertexInputState   = &state.viInfo;
  info.pInputAssemblyState = &state.iaInfo;
  info.pDynamicState       = &dyInfo;
  info.basePipelineIndex   = -1;

  m_pipeline               = createStateLibrary(*device, info, "vertex input");
}

SwvkGraphicsPipelineVertexInputLibrary::~SwvkGraphicsPipelineVertexInputLibrary() {
  const auto& vkd = m_device->vkd();
  vkd->vkDestroyPipeline(vkd->device(), m_pipeline, nullptr);
}

SwvkGraphicsPipelineFragmentOutputState::SwvkGraphicsPipelineFragmentOutputState(
  const SwvkDevice*                    device,
  const SwvkGraphicsPipelineStateInfo& state,
  const SwvkGraphicsPipelineShaders&   shaders) {
  // Fragment output state is not used for pipelines with rasterizer discard, so keep default
  // values.
  if (shaders.hasRasterizerDiscard()) {
    return;
  }

  cbInfo.logicOpEnable = state.om.enableLogicOp();
  cbInfo.logicOp       = state.om.logicOp();

  feedbackLoop         = state.om.feedbackLoop();

  initColorAttachments(state,
                       shaders.fs != nullptr ? shaders.fs->metadata().outputs.computeMask() : 0U);
  initDepthStencilAttachment(state);
  initMultisampleState(device, state, shaders);

  // We need to be fully consistent with the pipeline state here, and while we could consistently
  // infer it, just don't take any chances
  cbUseDynamicBlendConstants = state.useDynamicBlendConstants();
}

void SwvkGraphicsPipelineFragmentOutputState::initColorAttachments(
  const SwvkGraphicsPipelineStateInfo& state, uint32t fsOutputMask) noexcept {
  // Dual-source blending can only write to one render target
  const uint32t RtCount =
    state.useDualSourceBlending() ? 1U : static_cast<uint32t>(kMaxNumRenderTargets);

  for (uint32t i = 0U; i < RtCount; i++) {
    rtColorFormats[i] = state.rt.getColorFormat(i);

    if (rtColorFormats[i] != VK_FORMAT_UNDEFINED) {
      rtInfo.colorAttachmentCount = i + 1U;
      rtSampleCounts[i]           = static_cast<VkSampleCountFlagBits>(state.ms.sampleCount());
      cbAttachments[i]            = getAttachmentBlend(state, i, fsOutputMask);
    }
  }

  if (rtInfo.colorAttachmentCount != 0U) {
    rtInfo.pColorAttachmentFormats = rtColorFormats.data();

    cbInfo.attachmentCount         = rtInfo.colorAttachmentCount;
    cbInfo.pAttachments            = cbAttachments.data();
  }
}

auto SwvkGraphicsPipelineFragmentOutputState::getAttachmentBlend(
  const SwvkGraphicsPipelineStateInfo& state, uint32t index, uint32t fsOutputMask) noexcept
  -> VkPipelineColorBlendAttachmentState {
  constexpr uint32t     kSecondOutput = 0x2U;

  const SwvkFormatInfo* pFormat       = lookupFormatInfo(state.rt.getColorFormat(index));

  // Disable the write mask for any attachment that the fragment shader does not write to
  if ((fsOutputMask & (1U << index)) == 0U || pFormat == nullptr) {
    return {};
  }

  VkColorComponentFlags writeMask = state.omBlend[index].colorWriteMask();

  if (writeMask != kRgbaWriteMask) {
    writeMask = util::remapComponentMask(writeMask, state.omSwizzle[index].mapping());
  }

  writeMask &= pFormat->componentMask;

  if (writeMask == 0U) {
    return {};
  }

  VkPipelineColorBlendAttachmentState result = state.omBlend[index].state();
  result.colorWriteMask = writeMask == pFormat->componentMask ? kRgbaWriteMask : writeMask;

  if (result.blendEnable == VK_FALSE) {
    return result;
  }

  // If we're rendering to an emulated alpha-only render target, fix up blending
  if (pFormat->componentMask
      == VK_COLOR_COMPONENT_R_BIT
      && state.omSwizzle[index].rIndex()
      == kAlphaIndex) {
    result.srcColorBlendFactor = util::remapAlphaToColorBlendFactor(
      dakt::exchange(result.srcAlphaBlendFactor, VK_BLEND_FACTOR_ONE));
    result.dstColorBlendFactor = util::remapAlphaToColorBlendFactor(
      dakt::exchange(result.dstAlphaBlendFactor, VK_BLEND_FACTOR_ZERO));
    result.colorBlendOp = dakt::exchange(result.alphaBlendOp, VK_BLEND_OP_ADD);
  }

  // If we want to use dual-source blending but the fragment shader does not export the second
  // output, replace dual blend factors with zero.
  if (index == 0U && (fsOutputMask & kSecondOutput) == 0U) {
    for (VkBlendFactor* pFactor : {&result.srcColorBlendFactor,
                                   &result.dstColorBlendFactor,
                                   &result.srcAlphaBlendFactor,
                                   &result.dstAlphaBlendFactor}) {
      if (util::isDualSourceBlendFactor(*pFactor)) {
        *pFactor = VK_BLEND_FACTOR_ZERO;
      }
    }
  }

  return result;
}

void SwvkGraphicsPipelineFragmentOutputState::initDepthStencilAttachment(
  const SwvkGraphicsPipelineStateInfo& state) noexcept {
  const VkFormat Format = state.rt.getDepthStencilFormat();

  if (Format == VK_FORMAT_UNDEFINED) {
    return;
  }

  const VkImageAspectFlags Aspects = lookupFormatInfo(Format)->aspectMask;

  if ((Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
    rtInfo.depthAttachmentFormat = Format;
  }

  if ((Aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
    rtInfo.stencilAttachmentFormat = Format;
  }

  rtSamples.depthStencilAttachmentSamples =
    static_cast<VkSampleCountFlagBits>(state.ms.sampleCount());
}

void SwvkGraphicsPipelineFragmentOutputState::initMultisampleState(
  const SwvkDevice*                    device,
  const SwvkGraphicsPipelineStateInfo& state,
  const SwvkGraphicsPipelineShaders&   shaders) {
  // Set up multisample state based on shader info as well as rasterization state and render target
  // sample counts.
  const bool bUseMixedSamples = device->canUseMixedSamples(shaders.fs);

  msInfo.rasterizationSamples = state.determineRasterSamples(bUseMixedSamples);

  if (shaders.hasFragmentFlag(SwvkShaderFlag::kHasSampleRateShading)) {
    msInfo.sampleShadingEnable = VK_TRUE;
    msInfo.minSampleShading    = 1.0F;
  }

  const auto RasterSamples = static_cast<VkSampleCountFlags>(msInfo.rasterizationSamples);

  if (bUseMixedSamples && state.ms.sampleCount() != 0U && state.ms.sampleCount() != RasterSamples) {
    rtSamples.pNext                   = dakt::exchange(rtInfo.pNext, &rtSamples);
    rtSamples.colorAttachmentCount    = rtInfo.colorAttachmentCount;
    rtSamples.pColorAttachmentSamples = rtSampleCounts.data();
  }

  // Alpha to coverage is not supported with sample mask exports.
  cbUseDynamicAlphaToCoverage = !shaders.hasFragmentFlag(SwvkShaderFlag::kExportsSampleMask);

  msSampleMask                = state.ms.sampleMask() & ((1U << RasterSamples) - 1U);
  msInfo.pSampleMask          = &msSampleMask;
  msInfo.alphaToCoverageEnable =
    cbUseDynamicAlphaToCoverage ? state.ms.enableAlphaToCoverage() : VkBool32{VK_FALSE};
}

auto SwvkGraphicsPipelineFragmentOutputState::eq(
  const SwvkGraphicsPipelineFragmentOutputState& other) const noexcept -> bool {
  const bool bSameAttachments = rtInfo.colorAttachmentCount
                                == other.rtInfo.colorAttachmentCount
                                && rtInfo.depthAttachmentFormat
                                == other.rtInfo.depthAttachmentFormat
                                && rtInfo.stencilAttachmentFormat
                                == other.rtInfo.stencilAttachmentFormat
                                && rtSamples.colorAttachmentCount
                                == other.rtSamples.colorAttachmentCount
                                && rtSamples.depthStencilAttachmentSamples
                                == other.rtSamples.depthStencilAttachmentSamples
                                && feedbackLoop
                                == other.feedbackLoop;

  const bool bSameMultisample = msInfo.rasterizationSamples
                                == other.msInfo.rasterizationSamples
                                && msInfo.sampleShadingEnable
                                == other.msInfo.sampleShadingEnable
                                && msInfo.minSampleShading
                                == other.msInfo.minSampleShading
                                && msInfo.alphaToCoverageEnable
                                == other.msInfo.alphaToCoverageEnable
                                && msInfo.alphaToOneEnable
                                == other.msInfo.alphaToOneEnable
                                && msSampleMask
                                == other.msSampleMask;

  const bool bSameBlend       = cbInfo.logicOpEnable
                                == other.cbInfo.logicOpEnable
                                && cbInfo.logicOp
                                == other.cbInfo.logicOp
                                && cbInfo.attachmentCount
                                == other.cbInfo.attachmentCount
                                && cbUseDynamicBlendConstants
                                == other.cbUseDynamicBlendConstants
                                && cbUseDynamicAlphaToCoverage
                                == other.cbUseDynamicAlphaToCoverage;

  return bSameAttachments
         && bSameMultisample
         && bSameBlend
         && isSamePrefix(rtColorFormats,
                         other.rtColorFormats,
                         rtInfo.colorAttachmentCount,
                         dakt::ranges::equal_to())
         && isSamePrefix(rtSampleCounts,
                         other.rtSampleCounts,
                         rtInfo.colorAttachmentCount,
                         dakt::ranges::equal_to())
         && isSamePrefix(cbAttachments, other.cbAttachments, cbInfo.attachmentCount, isSameBlend);
}

auto SwvkGraphicsPipelineFragmentOutputState::hash() const noexcept -> usize {
  SwvkHashState state;
  state.add(rtInfo.colorAttachmentCount);
  state.add(static_cast<usize>(rtInfo.depthAttachmentFormat));
  state.add(static_cast<usize>(rtInfo.stencilAttachmentFormat));
  state.add(cbInfo.logicOpEnable);
  state.add(static_cast<usize>(cbInfo.logicOp));
  state.add(cbInfo.attachmentCount);
  state.add(static_cast<usize>(msInfo.rasterizationSamples));
  state.add(msInfo.alphaToCoverageEnable);
  state.add(msInfo.alphaToOneEnable);
  state.add(msSampleMask);
  state.add(static_cast<usize>(cbUseDynamicBlendConstants));
  state.add(static_cast<usize>(cbUseDynamicAlphaToCoverage));
  state.add(feedbackLoop);

  for (const VkFormat Format : dakt::span(rtColorFormats).first(rtInfo.colorAttachmentCount)) {
    state.add(static_cast<usize>(Format));
  }

  for (const VkPipelineColorBlendAttachmentState& attachment :
       dakt::span(cbAttachments).first(cbInfo.attachmentCount)) {
    state.add(attachment.blendEnable);
    state.add(attachment.colorWriteMask);

    if (attachment.blendEnable != VK_FALSE) {
      state.add(static_cast<usize>(attachment.srcColorBlendFactor));
      state.add(static_cast<usize>(attachment.dstColorBlendFactor));
      state.add(static_cast<usize>(attachment.colorBlendOp));
      state.add(static_cast<usize>(attachment.srcAlphaBlendFactor));
      state.add(static_cast<usize>(attachment.dstAlphaBlendFactor));
      state.add(static_cast<usize>(attachment.alphaBlendOp));
    }
  }

  return state.value();
}

SwvkGraphicsPipelineFragmentOutputLibrary::SwvkGraphicsPipelineFragmentOutputLibrary(
  SwvkDevice* device, const SwvkGraphicsPipelineFragmentOutputState& state)
    : m_device(device) {
  SmallVector<VkDynamicState, kEmbeddedDynamicStates> dynamicStates;

  const bool bSampleShading      = state.msInfo.sampleShadingEnable != VK_FALSE;
  const bool bDynamicMultisample = bSampleShading && hasDynamicMultisampleState(*device);
  const bool bDynamicAlphaToCoverage =
    bSampleShading && state.cbUseDynamicAlphaToCoverage && hasDynamicAlphaToCoverage(*device);

  if (bDynamicMultisample) {
    dynamicStates.push_back(VK_DYNAMIC_STATE_RASTERIZATION_SAMPLES_EXT);
    dynamicStates.push_back(VK_DYNAMIC_STATE_SAMPLE_MASK_EXT);
  }

  if (bDynamicAlphaToCoverage) {
    dynamicStates.push_back(VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT);
  }

  if (device->canUseSampleLocations(0U)) {
    dynamicStates.push_back(VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_ENABLE_EXT);
    dynamicStates.push_back(VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT);
  }

  if (state.cbUseDynamicBlendConstants) {
    dynamicStates.push_back(VK_DYNAMIC_STATE_BLEND_CONSTANTS);
  }

  auto dyInfo = vk::makeStruct<VkPipelineDynamicStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);

  if (!dynamicStates.empty()) {
    dyInfo.dynamicStateCount = static_cast<uint32t>(dynamicStates.size());
    dyInfo.pDynamicStates    = dynamicStates.data();
  }

  // Fix up multisample state based on dynamic state. Needed to silence validation errors in case
  // we hit the full EDS3 path.
  auto msInfo = vk::makeStruct<VkPipelineMultisampleStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
  msInfo.sampleShadingEnable = state.msInfo.sampleShadingEnable;
  msInfo.minSampleShading    = state.msInfo.minSampleShading;

  if (!bDynamicMultisample) {
    msInfo.rasterizationSamples = state.msInfo.rasterizationSamples;
    msInfo.pSampleMask          = state.msInfo.pSampleMask;
  }

  if (!bDynamicAlphaToCoverage) {
    msInfo.alphaToCoverageEnable = state.msInfo.alphaToCoverageEnable;
  }

  auto flags = vk::makeStruct<VkPipelineCreateFlags2CreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);
  flags.pNext  = &state.rtInfo;
  flags.flags  = VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR
                 | getFeedbackLoopFlags(state.feedbackLoop)
                 | getBindingModelFlagsFor(*device);

  auto libInfo = vk::makeStruct<VkGraphicsPipelineLibraryCreateInfoEXT>(
    VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT);
  libInfo.pNext = &flags;
  libInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT;

  auto info =
    vk::makeStruct<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
  info.pNext             = &libInfo;
  info.pColorBlendState  = &state.cbInfo;
  info.pMultisampleState = &msInfo;
  info.pDynamicState     = &dyInfo;
  info.basePipelineIndex = -1;

  m_pipeline             = createStateLibrary(*device, info, "fragment output");
}

SwvkGraphicsPipelineFragmentOutputLibrary::~SwvkGraphicsPipelineFragmentOutputLibrary() {
  const auto& vkd = m_device->vkd();
  vkd->vkDestroyPipeline(vkd->device(), m_pipeline, nullptr);
}

SwvkGraphicsPipelinePreRasterizationState::SwvkGraphicsPipelinePreRasterizationState(
  const SwvkGraphicsPipelineStateInfo& state, const SwvkGraphicsPipelineShaders& shaders) {
  // Nothing more to do if rasterizer discard is enabled. Avoid creating extra permutations in this
  // case.
  if (shaders.hasRasterizerDiscard()) {
    rsInfo.rasterizerDiscardEnable = VK_TRUE;
    return;
  }

  // Set up basic rasterization state
  rsInfo.depthClampEnable         = VK_TRUE;
  rsInfo.polygonMode              = state.rs.polygonMode();
  rsInfo.lineWidth                = 1.0F;

  // Set up depth clip state. Require depth clip support, this is *not* equivalent to disabling
  // depth clamp.
  rsDepthClipInfo.pNext           = dakt::exchange(rsInfo.pNext, &rsDepthClipInfo);
  rsDepthClipInfo.depthClipEnable = state.rs.depthClipEnable();

  // Set up conservative rasterization if requested by the application.
  if (state.rs.conservativeMode() != VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT) {
    rsConservativeInfo.pNext = dakt::exchange(rsInfo.pNext, &rsConservativeInfo);
    rsConservativeInfo.conservativeRasterizationMode = state.rs.conservativeMode();
  }

  // Set up line rasterization mode as requested by the application.
  if (state.rs.lineMode() != VK_LINE_RASTERIZATION_MODE_DEFAULT && isLineRendering(state)) {
    rsLineInfo.pNext                 = dakt::exchange(rsInfo.pNext, &rsLineInfo);
    rsLineInfo.lineRasterizationMode = state.rs.lineMode();

    if (rsLineInfo.lineRasterizationMode == VK_LINE_RASTERIZATION_MODE_RECTANGULAR) {
      // This line width matches expected D3D behaviour, hard-code this so that we don't need to
      // introduce an extra bit of render state.
      rsInfo.lineWidth = kRectangularLineWidth;
    } else if (state.ms.enableAlphaToCoverage()
               != VK_FALSE
               || shaders.hasFragmentFlag(SwvkShaderFlag::kHasSampleRateShading)) {
      // Vulkan does not allow alphaToCoverage or sample rate shading in combination with smooth
      // lines. Override the line mode to rectangular to fix this, but keep the width fixed at 1.0.
      rsLineInfo.lineRasterizationMode = VK_LINE_RASTERIZATION_MODE_RECTANGULAR;
    }
  }
}

auto SwvkGraphicsPipelinePreRasterizationState::eq(
  const SwvkGraphicsPipelinePreRasterizationState& other) const noexcept -> bool {
  return rsInfo.depthClampEnable
         == other.rsInfo.depthClampEnable
         && rsInfo.rasterizerDiscardEnable
         == other.rsInfo.rasterizerDiscardEnable
         && rsInfo.polygonMode
         == other.rsInfo.polygonMode
         && rsInfo.lineWidth
         == other.rsInfo.lineWidth
         && rsDepthClipInfo.depthClipEnable
         == other.rsDepthClipInfo.depthClipEnable
         && rsConservativeInfo.conservativeRasterizationMode
         == other.rsConservativeInfo.conservativeRasterizationMode
         && rsLineInfo.lineRasterizationMode
         == other.rsLineInfo.lineRasterizationMode;
}

auto SwvkGraphicsPipelinePreRasterizationState::hash() const noexcept -> usize {
  SwvkHashState state;
  state.add(rsInfo.depthClampEnable);
  state.add(rsInfo.rasterizerDiscardEnable);
  state.add(static_cast<usize>(rsInfo.polygonMode));
  state.add(dakt::bit_cast<uint32t>(rsInfo.lineWidth));
  state.add(rsDepthClipInfo.depthClipEnable);
  state.add(static_cast<usize>(rsConservativeInfo.conservativeRasterizationMode));
  state.add(static_cast<usize>(rsLineInfo.lineRasterizationMode));
  return state.value();
}

auto SwvkGraphicsPipelinePreRasterizationState::isLineRendering(
  const SwvkGraphicsPipelineStateInfo& state) noexcept -> bool {
  const VkPrimitiveTopology Topology = state.ia.primitiveTopology();

  if (state.rs.polygonMode() == VK_POLYGON_MODE_LINE) {
    return Topology
           != VK_PRIMITIVE_TOPOLOGY_POINT_LIST
           && Topology
           != VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
  }

  return Topology
         == VK_PRIMITIVE_TOPOLOGY_LINE_LIST
         || Topology
         == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP
         || Topology
         == VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY
         || Topology
         == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
}

SwvkGraphicsPipelineDynamicState::SwvkGraphicsPipelineDynamicState(
  const SwvkDevice*                    device,
  const SwvkGraphicsPipelineStateInfo& state,
  const SwvkGraphicsPipelineShaders&   shaders) {
  if (state.useDynamicVertexStrides()) {
    add(VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE);
  }

  if (!shaders.hasRasterizerDiscard()) {
    add(VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT);
    add(VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT);
    add(VK_DYNAMIC_STATE_DEPTH_BIAS);
    add(VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE);
    add(VK_DYNAMIC_STATE_CULL_MODE);
    add(VK_DYNAMIC_STATE_FRONT_FACE);

    if (state.useDynamicDepthBounds() && device->features().core.features.depthBounds != VK_FALSE) {
      add(VK_DYNAMIC_STATE_DEPTH_BOUNDS);
      add(VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE);
    }

    if (state.useDynamicBlendConstants()) {
      add(VK_DYNAMIC_STATE_BLEND_CONSTANTS);
    }

    if (state.useDynamicDepthTest()) {
      add(VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE);
      add(VK_DYNAMIC_STATE_DEPTH_COMPARE_OP);
      add(VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE);
    }

    if (state.useDynamicStencilTest()) {
      add(VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE);
      add(VK_DYNAMIC_STATE_STENCIL_OP);
      add(VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK);
      add(VK_DYNAMIC_STATE_STENCIL_REFERENCE);
      add(VK_DYNAMIC_STATE_STENCIL_WRITE_MASK);
    }

    if (state.useSampleLocations() && device->canUseSampleLocations(0U)) {
      add(VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_ENABLE_EXT);
      add(VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT);
    }
  }

  if (dyInfo.dynamicStateCount != 0U) {
    dyInfo.pDynamicStates = dyStates.data();
  }
}

auto SwvkGraphicsPipelineDynamicState::eq(
  const SwvkGraphicsPipelineDynamicState& other) const noexcept -> bool {
  return dyInfo.dynamicStateCount
         == other.dyInfo.dynamicStateCount
         && isSamePrefix(
           dyStates, other.dyStates, dyInfo.dynamicStateCount, dakt::ranges::equal_to());
}

auto SwvkGraphicsPipelineDynamicState::hash() const noexcept -> usize {
  SwvkHashState state;
  state.add(dyInfo.dynamicStateCount);

  for (const VkDynamicState State : dakt::span(dyStates).first(dyInfo.dynamicStateCount)) {
    state.add(static_cast<usize>(State));
  }

  return state.value();
}

SwvkGraphicsPipelineShaderState::SwvkGraphicsPipelineShaderState(
  const SwvkGraphicsPipelineShaders& shaders, const SwvkGraphicsPipelineStateInfo& state)
    : vsInfo(getVertexLinkage(shaders, state))
    , fsInfo(getFragmentLinkage(shaders, state)) {
}

auto SwvkGraphicsPipelineShaderState::eq(
  const SwvkGraphicsPipelineShaderState& other) const noexcept -> bool {
  return vsInfo.eq(other.vsInfo) && fsInfo.eq(other.fsInfo);
}

auto SwvkGraphicsPipelineShaderState::hash() const noexcept -> usize {
  SwvkHashState state;
  state.add(vsInfo.hash());
  state.add(fsInfo.hash());
  return state.value();
}

auto SwvkGraphicsPipelineShaderState::getVertexLinkage(const SwvkGraphicsPipelineShaders&   shaders,
                                                       const SwvkGraphicsPipelineStateInfo& state)
  -> SwvkShaderLinkage {
  SwvkShaderLinkage result;

  // Deal with undefined shader inputs
  if (shaders.vs != nullptr) {
    result.prevStageOutputs = SwvkShaderIo::forVertexBindings(getProvidedLocations(state));
  }

  return result;
}

auto SwvkGraphicsPipelineShaderState::getFragmentLinkage(const SwvkGraphicsPipelineShaders& shaders,
                                                         const SwvkGraphicsPipelineStateInfo& state)
  -> SwvkShaderLinkage {
  SwvkShaderLinkage result;

  if (shaders.fs == nullptr) {
    return result;
  }

  const SwvkShaderMetadata& metadata     = shaders.fs->metadata();
  const uint32t             FsOutputMask = metadata.outputs.computeMask();

  // Fix up fragment shader outputs for dual-source blending
  result.fsDualSrcBlend                  = state.useDualSourceBlending();
  result.fsFlatShading   = state.rs.flatShading() != VK_FALSE && metadata.flatShadingInputs != 0U;
  result.sampleLocations = state.useSampleLocations();

  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    if ((FsOutputMask & (1U << i)) != 0U && state.writesRenderTarget(i)) {
      result.rtSwizzles[i] = state.omSwizzle[i].mapping();
    }
  }

  // Deal with undefined shader inputs
  const SwvkShaderMetadata& previous = shaders.vs->metadata();

  result.prevStage                   = previous.stage;
  result.prevStageOutputs            = previous.outputs;
  result.semanticIo                  = previous.flags.test(SwvkShaderFlag::kSemanticIo);
  return result;
}

SwvkGraphicsPipeline::SwvkGraphicsPipeline(SwvkDevice*                 device,
                                           SwvkPipelineManager*        manager,
                                           SwvkGraphicsPipelineShaders shaders,
                                           SwvkShaderPipelineLibrary*  vsLibrary,
                                           SwvkShaderPipelineLibrary*  fsLibrary)
    : m_device(device)
    , m_manager(manager)
    , m_shaders(dakt::move(shaders))
    , m_layout(device, manager, buildPipelineLayout())
    , m_barrier(m_layout.getGlobalBarrier())
    , m_vs_library(vsLibrary)
    , m_fs_library(fsLibrary)
    , m_vs_in(m_shaders.vs->metadata().inputs.computeMask())
    , m_flags(computeFlags())
    , m_debug_name(createDebugName()) {
  // Flags must be fully set up at this point
  if (!hasRasterizerDiscard() && m_shaders.fs != nullptr) {
    m_fs_out = m_shaders.fs->metadata().outputs.computeMask();
  }

  m_spec_constant_mask = computeSpecConstantMask();
}

SwvkGraphicsPipeline::~SwvkGraphicsPipeline() {
  try {
    destroyBasePipelines();
  } catch (...) {
    // Releasing a library does not throw
    dakt::terminate();
  }

  destroyOptimizedPipelines();
}

auto SwvkGraphicsPipeline::getGlobalBarrier(
  const SwvkGraphicsPipelineStateInfo& state) const noexcept -> SwvkGlobalPipelineBarrier {
  SwvkGlobalPipelineBarrier barrier = m_barrier;

  if (state.il.bindingCount() != 0U) {
    barrier.stages |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
    barrier.access |= VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
  }

  return barrier;
}

auto SwvkGraphicsPipeline::getPipelineHandle(const SwvkGraphicsPipelineStateInfo& state)
  -> SwvkGraphicsPipelineHandle {
  SwvkGraphicsPipelineInstance* pInstance = m_pipelines.find(state);

  if (pInstance == nullptr) [[unlikely]] {
    // Exit early if the state vector is invalid
    if (!validatePipelineState(state, true)) {
      return {};
    }

    pInstance = getNewInstance(state);
  }

  if (!pInstance->isUsed.load(dakt::memory_order_relaxed)) [[unlikely]] {
    if (!pInstance->isUsed.exchange(true)) {
      m_manager->addUse(m_shaders, state, pInstance->isPrebuilt);
    }
  }

  return pInstance->getHandle();
}

auto SwvkGraphicsPipeline::getNewInstance(const SwvkGraphicsPipelineStateInfo& state)
  -> SwvkGraphicsPipelineInstance* {
  const auto   Start                    = dakt::chrono::steady_clock::now();
  const int64t LinkStart                = SwvkFrameLog::now();
  const bool   bLink                    = canCreateBasePipeline(state);

  // This thread does not compile the libraries. Do not lock the pipeline while it waits, since the
  // optimized pipeline for the state may be finished before them.
  bool                       waited     = false;
  SwvkShaderPipelineLibrary* pFsLibrary = bLink ? waitForLibraries(state, waited) : nullptr;

  // Prevent other threads from adding new instances and check again
  dakt::unique_lock             lock(m_mutex);
  SwvkGraphicsPipelineInstance* pInstance = m_pipelines.find(state);
  const bool                    bNew      = pInstance == nullptr;

  if (bNew) {
    // Keep pipeline object locked, at worst we're going to stall a worker and the current thread
    // needs priority.
    pInstance = createInstance(state, pFsLibrary, bLink);
  }

  // Unlock here since we may dispatch the pipeline to a worker, which will then acquire it to
  // increment the use counter.
  lock.unlock();

  const bool bOptimized = pInstance->fastHandle.load() != VK_NULL_HANDLE;

  if (waited) {
    m_manager->addDrawWait(Start, "the libraries of", m_debug_name);
  } else if (bNew && bOptimized) {
    // It cannot be linked, so there was no way around it
    m_manager->stats().numDrawCompiles += 1U;
    m_manager->addDrawWait(Start, "the whole pipeline of", m_debug_name);
  } else if (SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics();
             bNew && pDiagnostics != nullptr) [[unlikely]] {
    pDiagnostics->addEvent(SwvkFrameEvent::kPipelineLink, LinkStart, 0U, m_debug_name);
  }

  // If necessary, compile an optimized pipeline variant
  if (bNew && !bOptimized) {
    m_manager->workers().compileGraphicsPipeline(this, state, SwvkPipelinePriority::kLow);
  }

  return pInstance;
}

void SwvkGraphicsPipeline::compilePipeline(const SwvkGraphicsPipelineStateInfo& state) {
  if (m_device->config().enableGraphicsPipelineLibrary == Tristate::kTrue) {
    return;
  }

  // Try to find an existing instance that contains a base pipeline
  SwvkGraphicsPipelineInstance* pInstance = m_pipelines.find(state);

  if (pInstance == nullptr) {
    // Exit early if the state vector is invalid. Do not compile if this pipeline can be fast
    // linked either, since that is done quickly when it is needed.
    if (!validatePipelineState(state, false) || canCreateBasePipeline(state)) {
      return;
    }

    // Compiling takes long, and a thread that draws with another state needs the lock
    static_cast<void>(getOptimizedPipeline(state));

    // Prevent other threads from adding new instances and check again
    const dakt::scoped_lock Lock(m_mutex);
    pInstance = m_pipelines.find(state);

    if (pInstance == nullptr) {
      pInstance = createInstance(state, nullptr, false);
    }
  }

  // Exit if another thread is already compiling an optimized version of this pipeline
  if (pInstance->isCompiling.load() || pInstance->isCompiling.exchange(true)) {
    return;
  }

  VkPipeline Pipeline = getOptimizedPipeline(state);
  pInstance->fastHandle.store(Pipeline);

  // Log pipeline state on error
  if (Pipeline == VK_NULL_HANDLE) {
    logPipelineState(LogLevel::kError, state);
  }
}

void SwvkGraphicsPipeline::prebuildPipeline(const SwvkGraphicsPipelineStateInfo& state) {
  if (m_device->config().enableGraphicsPipelineLibrary == Tristate::kTrue) {
    return;
  }

  // Something has been drawn with the state already, and may still use a linked pipeline
  if (m_pipelines.find(state) != nullptr) {
    compilePipeline(state);
    return;
  }

  // The state may be from another graphics card, or from an earlier version of the shaders
  if (!validatePipelineState(state, false)) {
    Logger::debug(str::format("Ignoring known pipeline with invalid state: ", m_debug_name));
    return;
  }

  // Do not lock the pipeline while this compiles
  VkPipeline Pipeline = getOptimizedPipeline(state);

  if (Pipeline == VK_NULL_HANDLE) {
    return;
  }

  const dakt::scoped_lock       Lock(m_mutex);
  SwvkGraphicsPipelineInstance* pInstance = m_pipelines.find(state);

  if (pInstance == nullptr) {
    m_pipelines.add(state, VK_NULL_HANDLE, Pipeline, computeAttachmentMask(state), true);
    m_manager->stats().numGraphicsPipelines += 1U;
    m_manager->stats().numPrebuiltPipelines += 1U;
  } else if (!pInstance->isCompiling.exchange(true)) {
    pInstance->fastHandle.store(Pipeline);
  }
}

void SwvkGraphicsPipeline::acquirePipeline() {
  if (!m_device->mustTrackPipelineLifetime()) {
    return;
  }

  // We need to lock here to make sure that any ongoing pipeline destruction finishes before the
  // calling thread can access the pipeline, and that no pipelines get destroyed afterwards.
  const dakt::scoped_lock Lock(m_mutex);
  m_use_count += 1U;
}

void SwvkGraphicsPipeline::releasePipeline() {
  if (!m_device->mustTrackPipelineLifetime()) {
    return;
  }

  const dakt::scoped_lock Lock(m_mutex);
  m_use_count -= 1U;

  // Don't destroy base pipelines if that's all we're going to use, since that would pretty much
  // ruin the experience.
  if (m_use_count
      != 0U
      || m_device->config().enableGraphicsPipelineLibrary
      == Tristate::kTrue
      || m_base_pipelines.empty()) {
    return;
  }

  // Remove any base pipeline references, but keep the optimized pipelines around.
  m_pipelines.forEach([](SwvkGraphicsPipelineInstance& instance) noexcept -> void {
    instance.baseHandle.store(VK_NULL_HANDLE);
  });

  // Destroy the actual Vulkan pipelines
  destroyBasePipelines();
}

auto SwvkGraphicsPipeline::waitForLibraries(const SwvkGraphicsPipelineStateInfo& state,
                                            bool& didWait) -> SwvkShaderPipelineLibrary* {
  SwvkShaderPipelineLibrary* pGeneric = hasRasterizerDiscard() ? nullptr : m_fs_library;

  if (m_vs_library->isFinished() && (pGeneric == nullptr || pGeneric->isFinished())) {
    return pGeneric;
  }

  // The driver needs a third of the time for a library that only works with the constants of this
  // state, so that one is finished earlier even if a worker has just started with the other one
  SwvkShaderPipelineLibrary* pSpecialized = nullptr;

  if (pGeneric != nullptr && m_shaders.fs != nullptr && !pGeneric->isFinished()) {
    pSpecialized = m_manager->createSpecializedLibrary(m_shaders.fs, state.sc.specConstants);
  }

  didWait = !m_vs_library->isFinished() || pSpecialized == nullptr || !pSpecialized->isFinished();

  if (didWait) {
    m_manager->waitForLibraries(m_vs_library, pGeneric, pSpecialized);
  }

  return pGeneric == nullptr || pGeneric->isFinished() ? pGeneric : pSpecialized;
}

auto SwvkGraphicsPipeline::createInstance(const SwvkGraphicsPipelineStateInfo& state,
                                          SwvkShaderPipelineLibrary*           fsLibrary,
                                          bool                                 doCreateBasePipeline)
  -> SwvkGraphicsPipelineInstance* {
  VkPipeline Base = VK_NULL_HANDLE;
  VkPipeline Fast = VK_NULL_HANDLE;

  if (doCreateBasePipeline) {
    Base = getBasePipeline(state, fsLibrary);
  }

  // Fast-linking may fail in some situations
  if (Base == VK_NULL_HANDLE) {
    Fast = getOptimizedPipeline(state);
  }

  // Log pipeline state on failure
  if (Base == VK_NULL_HANDLE && Fast == VK_NULL_HANDLE) {
    logPipelineState(LogLevel::kError, state);
  }

  m_manager->stats().numGraphicsPipelines += 1U;
  return m_pipelines.add(state, Base, Fast, computeAttachmentMask(state), false);
}

auto SwvkGraphicsPipeline::canCreateBasePipeline(const SwvkGraphicsPipelineStateInfo& state) const
  -> bool {
  if (!m_device->canUseGraphicsPipelineLibrary() || !canLinkVertexStage(state)) {
    return false;
  }

  if (m_shaders.fs != nullptr && !hasRasterizerDiscard() && !canLinkFragmentStage(state)) {
    return false;
  }

  // Remapping fragment shader outputs would require spec constants
  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    if ((m_fs_out & (1U << i))
        != 0U
        && state.writesRenderTarget(i)
        && !util::isIdentityMapping(state.omSwizzle[i].mapping())) {
      return false;
    }
  }

  return true;
}

auto SwvkGraphicsPipeline::canLinkVertexStage(
  const SwvkGraphicsPipelineStateInfo& state) const noexcept -> bool {
  // We do not implement setting certain rarely used render states dynamically since they are
  // generally not used
  if (state.rs.polygonMode()
      != VK_POLYGON_MODE_FILL
      || state.rs.conservativeMode()
      != VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT
      || (state.rs.lineMode()
          != VK_LINE_RASTERIZATION_MODE_DEFAULT
          && SwvkGraphicsPipelinePreRasterizationState::isLineRendering(state))) {
    return false;
  }

  // Depth clip is assumed to be enabled. If the driver does not support dynamic depth clip, we'd
  // have to late-compile anyway unless the pipeline is used multiple times.
  if (m_device->features().extExtendedDynamicState3.extendedDynamicState3DepthClipEnable
      == VK_FALSE
      && state.rs.depthClipEnable()
      == VK_FALSE) {
    return false;
  }

  // If the vertex shader uses any input locations not provided by the input layout, we need to
  // patch the shader.
  return (m_vs_in & ~getProvidedLocations(state)) == 0U;
}

auto SwvkGraphicsPipeline::canLinkFragmentStage(const SwvkGraphicsPipelineStateInfo& state) const
  -> bool {
  const SwvkShaderMetadata& vs = m_shaders.vs->metadata();
  const SwvkShaderMetadata& fs = m_shaders.fs->metadata();

  // If the fragment shader has inputs not produced by the vertex shader, we need to patch the
  // fragment shader
  const bool bSemanticIo =
    vs.flags.test(SwvkShaderFlag::kSemanticIo) && fs.flags.test(SwvkShaderFlag::kSemanticIo);

  if (!SwvkShaderIo::checkStageCompatibility(
        VK_SHADER_STAGE_FRAGMENT_BIT, fs.inputs, vs.stage, vs.outputs, bSemanticIo)) {
    return false;
  }

  // Dual-source blending requires patching the fragment shader
  if (state.useDualSourceBlending()) {
    return false;
  }

  // Flat shading requires patching the fragment shader
  if (state.rs.flatShading() != VK_FALSE && fs.flatShadingInputs != 0U) {
    return false;
  }

  return !fs.flags.test(SwvkShaderFlag::kHasSampleRateShading) || canLinkSampleRateShading(state);
}

auto SwvkGraphicsPipeline::canLinkSampleRateShading(
  const SwvkGraphicsPipelineStateInfo& state) const -> bool {
  // If dynamic multisample state is not supported and sample shading is enabled, the library is
  // compiled with a sample count of 1.
  if (!hasDynamicMultisampleState(*m_device)
      && (state.ms.sampleCount() != VK_SAMPLE_COUNT_1_BIT || state.ms.sampleMask() == 0U)) {
    return false;
  }

  if (!hasDynamicAlphaToCoverage(*m_device)
      && state.ms.enableAlphaToCoverage()
      != VK_FALSE
      && !m_shaders.hasFragmentFlag(SwvkShaderFlag::kExportsSampleMask)) {
    return false;
  }

  // We need to not enable sample rate shading for the shader in case sample locations are used to
  // avoid UB.
  return !state.useSampleLocations();
}

auto SwvkGraphicsPipeline::getBasePipeline(const SwvkGraphicsPipelineStateInfo& state,
                                           SwvkShaderPipelineLibrary* fsLibrary) -> VkPipeline {
  SwvkGraphicsPipelineBaseInstanceKey key;
  key.viLibrary = m_manager->createVertexInputLibrary(
    SwvkGraphicsPipelineVertexInputState(m_device, state, m_shaders));

  if (!hasRasterizerDiscard()) {
    key.fsLibrary = fsLibrary;
    key.foLibrary = m_manager->createFragmentOutputLibrary(
      SwvkGraphicsPipelineFragmentOutputState(m_device, state, m_shaders));
  }

  if (const auto Entry = m_base_pipelines.find(key); Entry != m_base_pipelines.end()) {
    return Entry->second;
  }

  VkPipeline Handle = createBasePipeline(key);
  m_base_pipelines.emplace(key, Handle);
  return Handle;
}

auto SwvkGraphicsPipeline::createBasePipeline(const SwvkGraphicsPipelineBaseInstanceKey& key) const
  -> VkPipeline {
  const SwvkShaderPipelineLibraryHandle Vs       = m_vs_library->acquirePipelineHandle();

  VkPipeline                            Pipeline = VK_NULL_HANDLE;

  if (Vs.handle != VK_NULL_HANDLE) {
    if (key.fsLibrary != nullptr) {
      const SwvkShaderPipelineLibraryHandle Fs = key.fsLibrary->acquirePipelineHandle();

      if (Fs.handle != VK_NULL_HANDLE) {
        Pipeline = linkBasePipeline(key, Vs, Fs);
      }

      if (Pipeline == VK_NULL_HANDLE) {
        key.fsLibrary->releasePipelineHandle();
      }
    } else if (!m_device->adapter()->matchesDriver(VK_DRIVER_ID_MESA_TURNIP)) {
      // Some drivers don't like linking pre-raster-only pipelines
      Pipeline = linkBasePipeline(key, Vs, {});
    }
  }

  // Only a pipeline that exists keeps its libraries in use
  if (Pipeline == VK_NULL_HANDLE) {
    m_vs_library->releasePipelineHandle();
  }

  return Pipeline;
}

auto SwvkGraphicsPipeline::linkBasePipeline(const SwvkGraphicsPipelineBaseInstanceKey& key,
                                            const SwvkShaderPipelineLibraryHandle&     vs,
                                            const SwvkShaderPipelineLibraryHandle&     fs) const
  -> VkPipeline {
  SmallVector<VkPipeline, kLibraryCount> libraries = {key.viLibrary->getHandle(), vs.handle};

  // Without rasterization, there are only the vertex stages
  if (key.foLibrary != nullptr) {
    libraries.push_back(fs.handle);
    libraries.push_back(key.foLibrary->getHandle());
  }

  auto libInfo = vk::makeStruct<VkPipelineLibraryCreateInfoKHR>(
    VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR);
  libInfo.libraryCount = static_cast<uint32t>(libraries.size());
  libInfo.pLibraries   = libraries.data();

  auto flags           = vk::makeStruct<VkPipelineCreateFlags2CreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);
  flags.pNext = &libInfo;
  flags.flags = vs.linkFlags | fs.linkFlags | getBindingModelFlags();

  auto info =
    vk::makeStruct<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
  info.pNext  = &libInfo;
  info.layout = m_layout.getLayout(SwvkPipelineLayoutType::kIndependent)->getPipelineLayout();
  info.basePipelineIndex = -1;

  if (flags.flags != 0U) {
    info.pNext = &flags;
  }

  const auto&    vkd      = m_device->vkd();

  VkPipeline     Pipeline = VK_NULL_HANDLE;
  const VkResult Result   = vkd->vkCreateGraphicsPipelines(
    vkd->device(), m_manager->getDriverCache(), 1U, &info, nullptr, &Pipeline);

  if (Result != VK_SUCCESS && Result != VK_PIPELINE_COMPILE_REQUIRED) {
    Logger::error(str::format("SwvkGraphicsPipeline: Failed to create base pipeline: ", Result));
  }

  return Result == VK_SUCCESS ? Pipeline : VK_NULL_HANDLE;
}

auto SwvkGraphicsPipeline::getOptimizedPipeline(const SwvkGraphicsPipelineStateInfo& state)
  -> VkPipeline {
  const SwvkGraphicsPipelineFastInstanceKey Key(m_device, m_shaders, state, m_spec_constant_mask);

  // Only need to hold the lock to look up or create the instance object, which stays where it is.
  dakt::unique_lock lock(m_fast_mutex);
  const auto [Entry, bIsNew]                     = m_fast_pipelines.try_emplace(Key);
  SwvkGraphicsPipelineFastInstanceObject& object = Entry->second;
  lock.unlock();

  if (bIsNew) {
    // Pipeline doesn't exist yet. Compile it and write the status back last so that other threads
    // can safely read the pipeline handle.
    const BackgroundWork Work(object.priority);

    try {
      object.pipeline = createOptimizedPipeline(Key);
    } catch (...) {
      // Do not let other threads wait forever
      object.isReady.store(true);
      throw;
    }

    object.isReady.store(true);
  } else {
    // Pipeline already exists. Busy-wait until it is ready in order to avoid compiling the same
    // pipeline on multiple threads in parallel, which is problematic on some drivers. This should
    // be quite rare anyway. The other thread may be a worker with a low priority.
    if (!object.isReady.load()) {
      object.priority.hurry();
    }

    sync::spin(kCompileSpinCount, [&object]() noexcept -> bool { return object.isReady.load(); });
  }

  return object.pipeline;
}

auto SwvkGraphicsPipeline::createOptimizedPipeline(
  const SwvkGraphicsPipelineFastInstanceKey& key) const -> VkPipeline {
  const SwvkPipelineLayout* pLayout = m_layout.getLayout(SwvkPipelineLayoutType::kMerged);

  SwvkShaderStageInfo       stageInfo(m_device, pLayout);
  stageInfo.addStage(VK_SHADER_STAGE_VERTEX_BIT,
                     getShaderCode(*m_shaders.vs, key.shState.vsInfo),
                     &key.scState.scInfo);

  if (m_shaders.fs != nullptr && !hasRasterizerDiscard()) {
    stageInfo.addStage(VK_SHADER_STAGE_FRAGMENT_BIT,
                       getShaderCode(*m_shaders.fs, key.shState.fsInfo),
                       &key.scState.scInfo);
  }

  // All depth-stencil state is dynamic if there is an attachment that uses it
  const auto DsInfo = vk::makeStruct<VkPipelineDepthStencilStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);

  auto flags = vk::makeStruct<VkPipelineCreateFlags2CreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);
  flags.flags = getBindingModelFlags();

  auto info =
    vk::makeStruct<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
  info.stageCount          = static_cast<uint32t>(stageInfo.getStageInfos().size());
  info.pStages             = stageInfo.getStageInfos().data();
  info.pVertexInputState   = &key.viState.viInfo;
  info.pInputAssemblyState = &key.viState.iaInfo;
  info.pRasterizationState = &key.prState.rsInfo;
  info.pDynamicState       = &key.dyState.dyInfo;
  info.layout              = pLayout->getPipelineLayout();
  info.basePipelineIndex   = -1;

  if (!hasRasterizerDiscard()) {
    flags.flags             |= getFeedbackLoopFlags(key.foState.feedbackLoop);

    info.pNext               = &key.foState.rtInfo;
    info.pViewportState      = &key.prState.vpInfo;
    info.pMultisampleState   = &key.foState.msInfo;
    info.pDepthStencilState  = &DsInfo;
    info.pColorBlendState    = &key.foState.cbInfo;
  }

  if (flags.flags != 0U) {
    flags.pNext = dakt::exchange(info.pNext, &flags);
  }

  const auto&            vkd = m_device->vkd();
  const LowPriorityScope Low;

  VkPipeline             Pipeline = VK_NULL_HANDLE;
  const VkResult         Result   = vkd->vkCreateGraphicsPipelines(
    vkd->device(), m_manager->getDriverCache(), 1U, &info, nullptr, &Pipeline);

  if (Result != VK_SUCCESS) {
    Logger::error(str::format("SwvkGraphicsPipeline: Failed to compile pipeline: ", Result));
    return VK_NULL_HANDLE;
  }

  return Pipeline;
}

void SwvkGraphicsPipeline::destroyBasePipelines() {
  for (const auto& [key, handle] : m_base_pipelines) {
    // Pipelines that could not be created do not use the libraries
    if (handle == VK_NULL_HANDLE) {
      continue;
    }

    destroyVulkanPipeline(handle);
    m_vs_library->releasePipelineHandle();

    if (key.fsLibrary != nullptr) {
      key.fsLibrary->releasePipelineHandle();
    }
  }

  m_base_pipelines.clear();
}

void SwvkGraphicsPipeline::destroyOptimizedPipelines() noexcept {
  for (const auto& [key, object] : m_fast_pipelines) {
    destroyVulkanPipeline(object.pipeline);
  }

  m_fast_pipelines.clear();
}

void SwvkGraphicsPipeline::destroyVulkanPipeline(VkPipeline pipeline) const noexcept {
  const auto& vkd = m_device->vkd();
  vkd->vkDestroyPipeline(vkd->device(), pipeline, nullptr);
}

auto SwvkGraphicsPipeline::getBindingModelFlags() const noexcept -> VkPipelineCreateFlags2 {
  return getBindingModelFlagsFor(*m_device);
}

auto SwvkGraphicsPipeline::getShaderCode(SwvkShader& shader, const SwvkShaderLinkage& linkage) const
  -> SpirvCodeBuffer {
  const LowPriorityScope Low;
  return shader.getCode(m_layout.getBindingMap(SwvkPipelineLayoutType::kMerged), &linkage);
}

auto SwvkGraphicsPipeline::computeFlags() const -> SwvkGraphicsPipelineFlags {
  using enum SwvkGraphicsPipelineFlag;

  SwvkGraphicsPipelineFlags result;

  if ((m_barrier.access & VK_ACCESS_SHADER_WRITE_BIT) != 0U) {
    result.set(kHasStorageDescriptors);

    if (m_layout.getHazardousStageMask() != 0U) {
      result.set(kUnrollMergedDraws);
    }
  }

  if (m_shaders.hasRasterizerDiscard()) {
    result.set(kHasRasterizerDiscard);
  } else {
    if (m_shaders.hasFragmentFlag(SwvkShaderFlag::kHasSampleRateShading)) {
      result.set(kHasSampleRateShading);
    }

    if (m_shaders.hasFragmentFlag(SwvkShaderFlag::kExportsSampleMask)) {
      result.set(kHasSampleMaskExport);
    }
  }

  if (m_shaders.vs->metadata().flags.test(SwvkShaderFlag::kExportsLayer)) {
    result.set(kHasLayerExport);
  }

  return result;
}

auto SwvkGraphicsPipeline::computeSpecConstantMask() const -> uint32t {
  uint32t mask = m_shaders.vs->metadata().specConstantMask;

  if (m_shaders.fs != nullptr && !hasRasterizerDiscard()) {
    mask |= m_shaders.fs->metadata().specConstantMask;
  }

  return mask;
}

auto SwvkGraphicsPipeline::computeAttachmentMask(
  const SwvkGraphicsPipelineStateInfo& state) const noexcept -> SwvkAttachmentMask {
  // Scan color attachments first, we only need to check if any given attachment is accessed by the
  // shader and has a non-zero write mask. There are no outputs with rasterizer discard.
  SwvkAttachmentMask result;

  for (const uint32t Index : bit::BitMask(m_fs_out)) {
    if (Index < kMaxNumRenderTargets && state.writesRenderTarget(Index)) {
      result.trackColorWrite(Index);
    }
  }

  // Depth buffer access is tracked by the command list
  return result;
}

auto SwvkGraphicsPipeline::validatePipelineState(const SwvkGraphicsPipelineStateInfo& state,
                                                 bool trusted) const -> bool {
  // Patches need tessellation shaders, which are not supported. Also filter out undefined
  // primitive topologies.
  if (state.ia.primitiveTopology()
      == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST
      || state.ia.primitiveTopology()
      == VK_PRIMITIVE_TOPOLOGY_MAX_ENUM) {
    return false;
  }

  // Prevent unintended out-of-bounds access to the IL arrays
  if (state.il.attributeCount()
      > kMaxNumVertexAttributes
      || state.il.bindingCount()
      > kMaxNumVertexBindings) {
    return false;
  }

  // Exit here on the fast path, perform more thorough validation if the state vector comes from an
  // untrusted source
  if (trusted) {
    return true;
  }

  if (!m_shaders.validate()
      || !validateVertexInput(state)
      || !validateRasterizerState(state)
      || !validateRenderTargets(state)) {
    return false;
  }

  // Validate spec constant state
  for (uint32t i = 0U; i < kMaxNumSpecConstants; i++) {
    if (state.sc.specConstants[i] != 0U && (m_spec_constant_mask & (1U << i)) == 0U) {
      return false;
    }
  }

  return true;
}

auto SwvkGraphicsPipeline::validateVertexInput(const SwvkGraphicsPipelineStateInfo& state) const
  -> bool {
  uint32t locationMask = 0U;
  uint32t bindingMask  = 0U;

  for (const SwvkIlBinding& binding : dakt::span(state.ilBindings).first(state.il.bindingCount())) {
    bindingMask |= 1U << binding.binding();
  }

  for (const SwvkIlAttribute& attribute :
       dakt::span(state.ilAttributes).first(state.il.attributeCount())) {
    const uint32t LocationBit = 1U << attribute.location();

    if ((locationMask & LocationBit)
        != 0U
        || (bindingMask & (1U << attribute.binding()))
        == 0U
        || (m_device->getFormatFeatures(attribute.format()).buffer
            & VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT)
        == 0U) {
      return false;
    }

    locationMask |= LocationBit;
  }

  return true;
}

auto SwvkGraphicsPipeline::validateRasterizerState(
  const SwvkGraphicsPipelineStateInfo& state) const noexcept -> bool {
  const VkConservativeRasterizationModeEXT Mode = state.rs.conservativeMode();

  if (Mode == VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT) {
    return true;
  }

  return m_device->features().extConservativeRasterization
         != VK_FALSE
         && (Mode
             != VK_CONSERVATIVE_RASTERIZATION_MODE_UNDERESTIMATE_EXT
             || m_device->properties().extConservativeRasterization.primitiveUnderestimation
             != VK_FALSE);
}

auto SwvkGraphicsPipeline::validateRenderTargets(const SwvkGraphicsPipelineStateInfo& state) const
  -> bool {
  const auto Supports = [this](VkFormat format, VkFormatFeatureFlags2 feature) -> bool {
    return format
           == VK_FORMAT_UNDEFINED
           || (m_device->getFormatFeatures(format).optimal & feature)
           != 0U;
  };

  if (!Supports(state.rt.getDepthStencilFormat(),
                VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT)) {
    return false;
  }

  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    if (!Supports(state.rt.getColorFormat(i), VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT)) {
      return false;
    }
  }

  return true;
}

auto SwvkGraphicsPipeline::buildPipelineLayout() const -> SwvkPipelineLayoutBuilder {
  SwvkPipelineLayoutBuilder builder(VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
  builder.addLayout(m_shaders.vs->getLayout());

  if (m_shaders.fs != nullptr && !m_shaders.hasRasterizerDiscard()) {
    builder.addLayout(m_shaders.fs->getLayout());
  }

  return builder;
}

void SwvkGraphicsPipeline::logPipelineState(LogLevel                             level,
                                            const SwvkGraphicsPipelineStateInfo& state) const {
  dakt::string text = str::format("Shader stages:\n  vs  : ", m_shaders.vs->debugName(), "\n");

  if (m_shaders.fs != nullptr) {
    text += str::format("  fs  : ", m_shaders.fs->debugName(), "\n");
  }

  // Input assembly and vertex input state
  text += str::format("Primitive topology: ",
                      state.ia.primitiveTopology(),
                      " [restart: ",
                      yesNo(state.ia.primitiveRestart() != VK_FALSE),
                      "]\n",
                      describeVertexInput(state));

  // Rasterizer state
  text += str::format(
    "Rasterizer state:\n  discard:         ",
    yesNo(hasRasterizerDiscard()),
    "\n  depth clip:      ",
    yesNo(state.rs.depthClipEnable() != VK_FALSE),
    "\n  polygon mode:    ",
    state.rs.polygonMode(),
    "\n  conservative:    ",
    yesNo(state.rs.conservativeMode() != VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT),
    "\n");

  // Multisample state
  const auto SampleCount = static_cast<VkSampleCountFlags>(
    state.determineRasterSamples(m_device->canUseMixedSamples(m_shaders.fs)));

  text += dakt::format("Sample count: {} [0x{:x}]\n  alphaToCoverage: {}\n",
                       SampleCount,
                       state.ms.sampleMask(),
                       yesNo(state.ms.enableAlphaToCoverage() != VK_FALSE));

  // Logic op state
  if (state.om.enableLogicOp() != VK_FALSE) {
    text += str::format("Logic op:          yes [", state.om.logicOp(), "]\n");
  } else {
    text += "Logic op:          no\n";
  }

  // Render targets, blend state and spec constants
  text += describeDepthAttachment(state.rt);
  text += describeColorAttachments(state);
  text += SwvkPipelineSpecConstantState::describe(state.sc);

  Logger::log(level, text);
}

auto SwvkGraphicsPipeline::createDebugName() const -> dakt::string {
  dakt::string result;

  for (const Rc<SwvkShader>& shader : {m_shaders.vs, m_shaders.fs}) {
    if (shader != nullptr) {
      result += str::format("[", shader->debugName().substr(0U, kDebugNameLength), "] ");
    }
  }

  return result;
}

DAKTLIB_END_NAMESPACE_SWVK
