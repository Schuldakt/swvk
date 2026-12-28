/// @file context_pipeline.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Pipeline state of the context: its setters, pipeline lookup and dynamic state
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <span>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/util.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

[[nodiscard]] constexpr auto toBool32(bool value) noexcept -> VkBool32 {
  return value ? VK_TRUE : VK_FALSE;
}

[[nodiscard]] constexpr auto pickFlag(bool            condition,
                                      SwvkContextFlag ifTrue,
                                      SwvkContextFlag ifFalse) noexcept -> SwvkContextFlag {
  return condition ? ifTrue : ifFalse;
}

/// @returns Color of the debug label for a pipeline
[[nodiscard]] auto getPipelineDebugColor(SwvkGraphicsPipelineFlags flags,
                                         SwvkGraphicsPipelineType  type) noexcept -> uint32t {
  constexpr uint32t kStorageColor = 0xF0A2DCU;
  constexpr uint32t kRegularColor = 0xA2DCF0U;
  // The upper six bits of each component
  constexpr uint32t kDarkenMask   = 0xFCFCFCFCU;

  uint32t           color =
    flags.test(SwvkGraphicsPipelineFlag::kHasStorageDescriptors) ? kStorageColor : kRegularColor;

  // Linked pipelines are a quarter darker
  if (type == SwvkGraphicsPipelineType::kBasePipeline) {
    color -= (color & kDarkenMask) >> 2U;
  }

  return color;
}

/// @param op Stencil operation of one face
/// @param writable Whether the stencil aspect may be written
[[nodiscard]] auto convertStencilOp(const SwvkStencilOp& op, bool writable) noexcept
  -> VkStencilOpState {
  VkStencilOpState result = {};
  result.compareOp        = op.compareOp();
  result.compareMask      = op.compareMask();

  if (writable) {
    result.failOp      = op.failOp();
    result.passOp      = op.passOp();
    result.depthFailOp = op.depthFailOp();
    result.writeMask   = op.writeMask();
  }

  return result;
}

[[nodiscard]] auto isSameBinding(const SwvkIlBinding&     oldBinding,
                                 uint32t                  oldExtent,
                                 const SwvkVertexBinding& newBinding) noexcept -> bool {
  return oldBinding.binding()
         == newBinding.binding
         && oldBinding.inputRate()
         == newBinding.inputRate
         && oldBinding.divisor()
         == newBinding.divisor
         && oldExtent
         == newBinding.extent;
}

[[nodiscard]] auto isSameAttribute(const SwvkIlAttribute&     oldAttribute,
                                   const SwvkVertexAttribute& newAttribute) noexcept -> bool {
  return oldAttribute.location()
         == newAttribute.location
         && oldAttribute.binding()
         == newAttribute.binding
         && oldAttribute.format()
         == newAttribute.format
         && oldAttribute.offset()
         == newAttribute.offset;
}

/// @brief Finds the range that a scissor rectangle, a viewport and the render area have in common
/// @param scissorOffset Start of the scissor rectangle
/// @param scissorExtent Size of the scissor rectangle
/// @param viewportLo Start of the viewport
/// @param viewportHi End of the viewport
/// @param renderExtent Size of the render area, which starts at 0
/// @returns Start and end of the range, which is empty if they are equal
[[nodiscard]] auto clampRange(int32t  scissorOffset,
                              uint32t scissorExtent,
                              float   viewportLo,
                              float   viewportHi,
                              uint32t renderExtent) noexcept -> dakt::pair<int32t, int32t> {
  // The end may not fit into 32 bits
  const int64t ScissorHi = int64t{scissorOffset} + int64t{scissorExtent};

  // Need to floor scissor to viewport region to match D3D rules
  const int32t Lo = dakt::max(scissorOffset, static_cast<int32t>(dakt::max(0.0F, viewportLo)));
  const int32t Hi =
    dakt::min(static_cast<int32t>(renderExtent), static_cast<int32t>(dakt::max(0.0F, viewportHi)));

  return {Lo, static_cast<int32t>(dakt::max(int64t{Lo}, dakt::min(int64t{Hi}, ScissorHi)))};
}

/// @brief Clamps a scissor rectangle to its viewport and the render area
///
/// Not clamping against the render area is technically out of spec, even if this doesn't get
/// validated. This also solves problems with potentially invalid scissor rects.
///
/// Upstream keeps the size of a rectangle that begins before the viewport, so that it ends too
/// late.
[[nodiscard]] auto clampScissor(const VkViewport&          viewport,
                                const VkRect2D&            scissor,
                                const SwvkFramebufferSize& renderSize) noexcept -> VkRect2D {
  // The height is negative if the viewport is flipped
  const float fEnd         = viewport.y + viewport.height;

  const auto [Left, Right] = clampRange(scissor.offset.x,
                                        scissor.extent.width,
                                        viewport.x,
                                        viewport.x + viewport.width,
                                        renderSize.width);
  const auto [Top, Bottom] = clampRange(scissor.offset.y,
                                        scissor.extent.height,
                                        dakt::min(viewport.y, fEnd),
                                        dakt::max(viewport.y, fEnd),
                                        renderSize.height);

  return {
   .offset = {                                   .x = Left,.y = Top                                                 },
   .extent = {.width  = static_cast<uint32t>(Right - Left),
              .height = static_cast<uint32t>(Bottom - Top)},
  };
}

} // namespace

struct SwvkContext::PipelineHelpers {
    /// @brief Marks state as dynamic if the bound pipeline takes it from the command buffer
    ///
    /// State that is not dynamic gets marked as dirty instead, since binding the pipeline
    /// invalidates it in the command buffer. Must match @c SwvkGraphicsPipelineDynamicState exactly
    /// for optimized pipelines, and the pipeline libraries for linked ones.
    static void updateDynamicFlags(SwvkContext& context, SwvkGraphicsPipelineType type) {
      if (context.m_state.gp.flags.test(SwvkGraphicsPipelineFlag::kHasRasterizerDiscard)) {
        // If rasterization is disabled, none of the raster-related dynamic state is used either so
        // mark all of that as dirty.
        context.m_flags.set(SwvkContextFlag::kGpDirtyDepthBias,
                            SwvkContextFlag::kGpDirtyDepthBounds,
                            SwvkContextFlag::kGpDirtyDepthClip,
                            SwvkContextFlag::kGpDirtyDepthTest,
                            SwvkContextFlag::kGpDirtyStencilTest,
                            SwvkContextFlag::kGpDirtyStencilRef,
                            SwvkContextFlag::kGpDirtyMultisampleState,
                            SwvkContextFlag::kGpDirtyRasterizerState,
                            SwvkContextFlag::kGpDirtySampleLocations,
                            SwvkContextFlag::kGpDirtyViewport);
        return;
      }

      // Some state is always dynamic when used
      context.m_flags.set(SwvkContextFlag::kGpDynamicRasterizerState,
                          SwvkContextFlag::kGpDynamicDepthBias,
                          SwvkContextFlag::kGpDynamicViewport);

      context.m_flags.set(pickFlag(context.m_state.gp.state.useDynamicBlendConstants(),
                                   SwvkContextFlag::kGpDynamicBlendConstants,
                                   SwvkContextFlag::kGpDirtyBlendConstants));

      if (type == SwvkGraphicsPipelineType::kBasePipeline) {
        updateLinkedDynamicFlags(context);
      } else {
        updateOptimizedDynamicFlags(context);
      }
    }

    static void updateLinkedDynamicFlags(SwvkContext& context) {
      const auto& features = context.m_device->features();
      const auto& dynamic3 = features.extExtendedDynamicState3;

      // For pipelines created from graphics pipeline libraries, we need to apply a bunch of dynamic
      // state that is otherwise static or unused
      context.m_flags.set(SwvkContextFlag::kGpDynamicDepthTest,
                          SwvkContextFlag::kGpDynamicStencilTest);

      if (dynamic3.extendedDynamicState3DepthClipEnable != VK_FALSE) {
        context.m_flags.set(SwvkContextFlag::kGpDynamicDepthClip);
      }

      if (features.core.features.depthBounds != VK_FALSE) {
        context.m_flags.set(SwvkContextFlag::kGpDynamicDepthBounds);
      }

      if (dynamic3.extendedDynamicState3RasterizationSamples
          != VK_FALSE
          && dynamic3.extendedDynamicState3SampleMask
          != VK_FALSE) {
        context.m_flags.set(
          pickFlag(context.m_state.gp.flags.test(SwvkGraphicsPipelineFlag::kHasSampleRateShading),
                   SwvkContextFlag::kGpDynamicMultisampleState,
                   SwvkContextFlag::kGpDirtyMultisampleState));
      }

      if (context.m_device->canUseSampleLocations(0U)) {
        context.m_flags.set(SwvkContextFlag::kGpDynamicSampleLocations);
      }
    }

    static void updateOptimizedDynamicFlags(SwvkContext& context) {
      const auto&                          features = context.m_device->features();
      const SwvkGraphicsPipelineStateInfo& state    = context.m_state.gp.state;

      if (features.core.features.depthBounds != VK_FALSE) {
        context.m_flags.set(pickFlag(state.useDynamicDepthBounds(),
                                     SwvkContextFlag::kGpDynamicDepthBounds,
                                     SwvkContextFlag::kGpDirtyDepthBounds));
      }

      if (context.m_device->canUseSampleLocations(0U)) {
        context.m_flags.set(pickFlag(state.useSampleLocations(),
                                     SwvkContextFlag::kGpDynamicSampleLocations,
                                     SwvkContextFlag::kGpDirtySampleLocations));
      }

      context.m_flags.set(pickFlag(state.useDynamicDepthTest(),
                                   SwvkContextFlag::kGpDynamicDepthTest,
                                   SwvkContextFlag::kGpDirtyDepthTest));

      if (state.useDynamicStencilTest()) {
        context.m_flags.set(SwvkContextFlag::kGpDynamicStencilTest);
      } else {
        context.m_flags.set(SwvkContextFlag::kGpDirtyStencilTest,
                            SwvkContextFlag::kGpDirtyStencilRef);
      }

      // Dirty state that is never dynamic for optimized pipelines
      if (features.extExtendedDynamicState3.extendedDynamicState3DepthClipEnable != VK_FALSE) {
        context.m_flags.set(SwvkContextFlag::kGpDirtyDepthClip);
      }

      context.m_flags.set(SwvkContextFlag::kGpDirtyMultisampleState);
    }

    /// @brief Marks everything dirty that is bound through the pipeline layout
    static void dirtyLayoutBindings(SwvkContext& context) noexcept {
      context.m_descriptor_state.dirtyStages(VK_SHADER_STAGE_ALL_GRAPHICS);
      context.m_flags.set(SwvkContextFlag::kGpDirtySpecDataBlock);
    }

    /// @brief Tests and clears a dirty flag
    /// @returns Whether the state has to be set. If the pipeline does not use it, it stays dirty.
    [[nodiscard]] static auto beginUpdate(SwvkContext&    context,
                                          SwvkContextFlag dirty,
                                          SwvkContextFlag dynamic) noexcept -> bool {
      if (!context.m_flags.all(dirty, dynamic)) [[likely]] {
        return false;
      }

      context.m_flags.clr(dirty);
      return true;
    }

    [[nodiscard]] static auto rasterSamples(const SwvkContext& context) -> VkSampleCountFlagBits {
      // Infer actual sample count from both the multisample state and rasterizer state, just like
      // during pipeline creation
      return context.m_state.gp.state.determineRasterSamples(
        context.m_device->canUseMixedSamples(context.m_state.gp.shaders.fs));
    }

    static void updateViewports(SwvkContext& context) {
      const SwvkViewportState&  vp         = context.m_state.vp;
      const SwvkFramebufferSize RenderSize = context.m_state.om.framebufferInfo.size();

      dakt::array<VkRect2D, kMaxNumViewports> clampedScissors = {};

      for (uint32t i = 0U; i < vp.viewportCount; i++) {
        clampedScissors[i] = clampScissor(vp.viewports[i], vp.scissorRects[i], RenderSize);

        // Extend render area based on the final scissor rect. An empty one may be outside of the
        // render targets, and would make the area too large. Upstream does not check that.
        if (clampedScissors[i].extent.width != 0U && clampedScissors[i].extent.height != 0U) {
          context.m_state.om.adjustRenderArea(clampedScissors[i], false);
        }
      }

      context.m_cmd->cmdSetViewport(dakt::span(vp.viewports).first(vp.viewportCount));
      context.m_cmd->cmdSetScissor(dakt::span(clampedScissors).first(vp.viewportCount));
    }

    static void updateMultisampleState(SwvkContext& context) {
      const SwvkMsInfo& ms      = context.m_state.gp.state.ms;
      const auto        Samples = rasterSamples(context);
      const uint32t     Mask    = (1U << static_cast<uint32t>(Samples)) - 1U;

      context.m_cmd->cmdSetMultisampleState(Samples, ms.sampleMask() & Mask);

      if (context.m_device->features()
            .extExtendedDynamicState3.extendedDynamicState3AlphaToCoverageEnable
          != VK_FALSE
          && !context.m_state.gp.flags.test(SwvkGraphicsPipelineFlag::kHasSampleMaskExport)) {
        context.m_cmd->cmdSetAlphaToCoverageState(ms.enableAlphaToCoverage());
      }
    }

    static void updateSampleLocations(SwvkContext& context) {
      // While technically undefined behaviour according to the Vulkan spec, we do not track whether
      // an image has been rendered to using centered or default sample locations. On AMD hardware,
      // it seems like samples may be reordered depending on their position, and the interpretation
      // of depth-stencil image contents can change depending on the sample locations used for
      // rendering said content. We can generally expect games to render most of its content with
      // regular sample positions and only draw a small portion with centered positions, so we would
      // want the default interpretation to use default sample positions anyway, e.g. for the
      // purpose of copies or resolves.
      const auto& depthView = context.m_state.om.framebufferInfo.attachments().depth.view;
      const auto  Samples   = rasterSamples(context);
      const bool  bCenter   = context.m_state.gp.state.useSampleLocations();
      bool        enable    = context.m_device->canUseSampleLocations(Samples);

      if (enable && depthView != nullptr) {
        enable = (depthView->image()->info().flags
                  & VK_IMAGE_CREATE_SAMPLE_LOCATIONS_COMPATIBLE_DEPTH_BIT_EXT)
                 != 0U;
      }

      context.m_cmd->cmdSetSampleLocations(toBool32(enable && bCenter),
                                           util::setupSampleLocations(Samples, toBool32(bCenter)));
    }

    static void updateDepthTest(SwvkContext& context) {
      const SwvkDepthStencilState& ds = context.m_state.dyn.depthStencilState;

      if (!ds.depthTest()) {
        context.m_cmd->cmdSetDepthTest(VK_FALSE);
        context.m_cmd->cmdSetDepthWrite(VK_FALSE);
        context.m_cmd->cmdSetDepthCompareOp(VK_COMPARE_OP_ALWAYS);
        return;
      }

      const bool bWritten = ds.depthWrite() && isAspectWritable(context, VK_IMAGE_ASPECT_DEPTH_BIT);

      context.m_cmd->cmdSetDepthTest(VK_TRUE);
      context.m_cmd->cmdSetDepthWrite(toBool32(bWritten));
      context.m_cmd->cmdSetDepthCompareOp(ds.depthCompareOp());

      if (bWritten) {
        context.m_state.om.attachmentMask.trackDepthWrite();
      }

      context.m_state.om.attachmentMask.trackDepthRead();
    }

    static void setStencilFaces(const SwvkContext&      context,
                                VkStencilFaceFlags      faces,
                                const VkStencilOpState& state) {
      context.m_cmd->cmdSetStencilOp(faces, state);
      context.m_cmd->cmdSetStencilCompareMask(faces, state.compareMask);
      context.m_cmd->cmdSetStencilWriteMask(faces, state.writeMask);
    }

    static void updateStencilTest(SwvkContext& context) {
      const SwvkDepthStencilState& ds = context.m_state.dyn.depthStencilState;

      if (!ds.stencilTest()) {
        VkStencilOpState state = {};
        state.compareOp        = VK_COMPARE_OP_ALWAYS;

        context.m_cmd->cmdSetStencilTest(VK_FALSE);
        context.m_cmd->cmdSetStencilOp(VK_STENCIL_FACE_FRONT_AND_BACK, state);
        context.m_cmd->cmdSetStencilCompareMask(VK_STENCIL_FACE_FRONT_AND_BACK, 0U);
        context.m_cmd->cmdSetStencilWriteMask(VK_STENCIL_FACE_FRONT_AND_BACK, 0U);
        return;
      }

      const bool             bWritable = isAspectWritable(context, VK_IMAGE_ASPECT_STENCIL_BIT);
      const VkStencilOpState Front     = convertStencilOp(ds.stencilOpFront(), bWritable);
      const VkStencilOpState Back      = convertStencilOp(ds.stencilOpBack(), bWritable);

      context.m_cmd->cmdSetStencilTest(VK_TRUE);

      if (ds.stencilOpFront().eq(ds.stencilOpBack())) [[likely]] {
        // Direct3D 9 has one state for both faces, unless the application asks for two
        setStencilFaces(context, VK_STENCIL_FACE_FRONT_AND_BACK, Front);
      } else {
        setStencilFaces(context, VK_STENCIL_FACE_FRONT_BIT, Front);
        setStencilFaces(context, VK_STENCIL_FACE_BACK_BIT, Back);
      }

      if ((Front.writeMask | Back.writeMask) != 0U) {
        context.m_state.om.attachmentMask.trackStencilWrite();
      }

      context.m_state.om.attachmentMask.trackStencilRead();
    }

    [[nodiscard]] static auto isAspectWritable(const SwvkContext& context,
                                               VkImageAspectFlags aspect) noexcept -> bool {
      return (context.m_state.gp.state.rt.getDepthStencilReadOnlyAspects() & aspect) == 0U;
    }

    static void updateDepthBias(SwvkContext& context) {
      const SwvkDepthBias& bias = context.m_state.dyn.depthBias;

      if (context.m_device->features().extDepthBiasControl.depthBiasControl == VK_FALSE) {
        context.m_cmd->cmdSetDepthBias(
          bias.depthBiasConstant, bias.depthBiasClamp, bias.depthBiasSlope);
        return;
      }

      auto representation = vk::makeStruct<VkDepthBiasRepresentationInfoEXT>(
        VK_STRUCTURE_TYPE_DEPTH_BIAS_REPRESENTATION_INFO_EXT);
      representation.depthBiasRepresentation =
        context.m_state.dyn.depthBiasRepresentation.depthBiasRepresentation;
      representation.depthBiasExact = context.m_state.dyn.depthBiasRepresentation.depthBiasExact;

      auto info  = vk::makeStruct<VkDepthBiasInfoEXT>(VK_STRUCTURE_TYPE_DEPTH_BIAS_INFO_EXT);
      info.pNext = &representation;
      info.depthBiasConstantFactor = bias.depthBiasConstant;
      info.depthBiasClamp          = bias.depthBiasClamp;
      info.depthBiasSlopeFactor    = bias.depthBiasSlope;

      context.m_cmd->cmdSetDepthBias2(info);
    }

    static void updateDepthBounds(SwvkContext& context) {
      const SwvkDepthBounds& bounds = context.m_state.dyn.depthBounds;

      context.m_cmd->cmdSetDepthBounds(bounds.minDepthBounds, bounds.maxDepthBounds);

      if (bounds.minDepthBounds > 0.0F || bounds.maxDepthBounds < 1.0F) {
        context.m_state.om.attachmentMask.trackDepthRead();
      }
    }
};

void SwvkContext::setViewports(dakt::span<const SwvkViewport> viewports) {
  // Vulkan viewports are not allowed to have a width or height of zero, so we fall back to a dummy
  // viewport and instead set an empty scissor rect, which is legal.
  constexpr VkViewport kDummyViewport = {
   .x = 0.0F, .y = 0.0F, .width = 1.0F, .height = 1.0F, .minDepth = 0.0F, .maxDepth = 1.0F};

  for (usize i = 0U; i < viewports.size(); i++) {
    const auto& [viewport, scissor] = viewports[i];
    const bool bEmpty               = viewport.width <= 0.0F || viewport.height == 0.0F;

    m_state.vp.viewports[i]         = bEmpty ? kDummyViewport : viewport;
    m_state.vp.scissorRects[i]      = bEmpty ? VkRect2D{} : scissor;
  }

  m_state.vp.viewportCount = static_cast<uint32t>(viewports.size());
  m_flags.set(SwvkContextFlag::kGpDirtyViewport);
}

void SwvkContext::setBlendConstants(const SwvkBlendConstants& blendConstants) {
  if (m_state.dyn.blendConstants != blendConstants) {
    m_state.dyn.blendConstants = blendConstants;
    m_flags.set(SwvkContextFlag::kGpDirtyBlendConstants);
  }
}

void SwvkContext::setDepthBias(const SwvkDepthBias& depthBias) {
  if (m_state.dyn.depthBias != depthBias) {
    m_state.dyn.depthBias = depthBias;
    m_flags.set(SwvkContextFlag::kGpDirtyDepthBias);
  }
}

void SwvkContext::setDepthBiasRepresentation(
  const SwvkDepthBiasRepresentation& depthBiasRepresentation) {
  if (m_state.dyn.depthBiasRepresentation != depthBiasRepresentation) {
    m_state.dyn.depthBiasRepresentation = depthBiasRepresentation;
    m_flags.set(SwvkContextFlag::kGpDirtyDepthBias);
  }
}

void SwvkContext::setDepthBounds(const SwvkDepthBounds& depthBounds) {
  if (m_state.dyn.depthBounds != depthBounds) {
    m_state.dyn.depthBounds = depthBounds;
    m_flags.set(SwvkContextFlag::kGpDirtyDepthBounds);
  }
}

void SwvkContext::setStencilReference(uint32t reference) {
  if (m_state.dyn.stencilReference != reference) {
    m_state.dyn.stencilReference = reference;
    m_flags.set(SwvkContextFlag::kGpDirtyStencilRef);
  }
}

void SwvkContext::setInputAssemblyState(const SwvkInputAssemblyState& state) {
  m_state.gp.state.ia = SwvkIaInfo(
    state.primitiveTopology(), toBool32(state.primitiveRestart()), state.patchVertexCount());

  m_flags.set(SwvkContextFlag::kGpDirtyPipelineState);
}

void SwvkContext::setInputLayout(dakt::span<const SwvkVertexInput> attributes,
                                 dakt::span<const SwvkVertexInput> bindings) {
  SwvkGraphicsPipelineStateInfo& state          = m_state.gp.state;

  const auto                     AttributeCount = static_cast<uint32t>(attributes.size());
  const auto                     BindingCount   = static_cast<uint32t>(bindings.size());

  // Avoiding redundant input layout setups from the front-end can be hard, but at least avoid
  // rebinding the pipeline redundantly.
  bool dirty =
    state.il.attributeCount() != AttributeCount || state.il.bindingCount() != BindingCount;

  for (uint32t i = 0U; i < BindingCount; i++) {
    const SwvkVertexBinding Binding = bindings[i].binding();

    dirty = dirty || !isSameBinding(state.ilBindings[i], m_state.vi.vertexExtents[i], Binding);

    if (dirty) {
      state.ilBindings[i] = SwvkIlBinding(Binding.binding, 0U, Binding.inputRate, Binding.divisor);
      m_state.vi.vertexExtents[i] = Binding.extent;
    }
  }

  for (uint32t i = BindingCount; i < state.il.bindingCount(); i++) {
    state.ilBindings[i]         = SwvkIlBinding();
    m_state.vi.vertexExtents[i] = 0U;
  }

  for (uint32t i = 0U; i < AttributeCount; i++) {
    const SwvkVertexAttribute Attribute = attributes[i].attribute();

    dirty = dirty || !isSameAttribute(state.ilAttributes[i], Attribute);

    if (dirty) {
      state.ilAttributes[i] =
        SwvkIlAttribute(Attribute.location, Attribute.binding, Attribute.format, Attribute.offset);
    }
  }

  for (uint32t i = AttributeCount; i < state.il.attributeCount(); i++) {
    state.ilAttributes[i] = SwvkIlAttribute();
  }

  state.il = SwvkIlInfo(AttributeCount, BindingCount);

  if (dirty) {
    m_flags.set(SwvkContextFlag::kGpDirtyPipelineState, SwvkContextFlag::kGpDirtyVertexBuffers);
  }
}

void SwvkContext::setRasterizerState(const SwvkRasterizerState& state) {
  const VkCullModeFlags CullMode  = state.cullMode();
  const VkFrontFace     FrontFace = state.frontFace();

  if (m_state.dyn.cullMode != CullMode || m_state.dyn.frontFace != FrontFace) {
    m_state.dyn.cullMode  = CullMode;
    m_state.dyn.frontFace = FrontFace;

    m_flags.set(SwvkContextFlag::kGpDirtyRasterizerState);
  }

  if (state.sampleCount() != m_state.gp.state.rs.sampleCount()) [[unlikely]] {
    m_flags.set(SwvkContextFlag::kGpDirtySampleLocations,
                SwvkContextFlag::kGpDirtyMultisampleState);

    if (!m_features.test(SwvkContextFeature::kVariableMultisampleRate)) {
      m_flags.set(SwvkContextFlag::kGpRenderPassNeedsFlush);
    }
  }

  const SwvkRsInfo RsInfo(toBool32(state.depthClip()),
                          state.polygonMode(),
                          state.sampleCount(),
                          state.conservativeMode(),
                          toBool32(state.flatShading()),
                          state.lineMode());

  if (!m_state.gp.state.rs.eq(RsInfo)) {
    m_flags.set(SwvkContextFlag::kGpDirtyPipelineState, SwvkContextFlag::kGpDirtyDepthClip);
    m_state.gp.state.rs = RsInfo;
  }
}

void SwvkContext::setMultisampleState(const SwvkMultisampleState& state) {
  m_state.gp.state.ms = SwvkMsInfo(
    m_state.gp.state.ms.sampleCount(), state.sampleMask(), toBool32(state.alphaToCoverage()));

  m_flags.set(SwvkContextFlag::kGpDirtyPipelineState, SwvkContextFlag::kGpDirtyMultisampleState);
}

void SwvkContext::setDepthStencilState(const SwvkDepthStencilState& state) {
  const SwvkDepthStencilState& old = m_state.dyn.depthStencilState;

  if (old.depthTest()
      != state.depthTest()
      || old.depthWrite()
      != state.depthWrite()
      || old.depthCompareOp()
      != state.depthCompareOp()) {
    m_flags.set(SwvkContextFlag::kGpDirtyDepthTest);
  }

  if (old.stencilTest()
      != state.stencilTest()
      || !old.stencilOpFront().eq(state.stencilOpFront())
      || !old.stencilOpBack().eq(state.stencilOpBack())) {
    m_flags.set(SwvkContextFlag::kGpDirtyStencilTest);
  }

  m_state.dyn.depthStencilState = state;
}

void SwvkContext::setLogicOpState(const SwvkLogicOpState& state) {
  m_state.gp.state.om = SwvkOmInfo(
    toBool32(state.logicOpEnable()), state.logicOp(), m_state.gp.state.om.feedbackLoop());

  m_flags.set(SwvkContextFlag::kGpDirtyPipelineState);
}

void SwvkContext::setBlendMode(uint32t attachment, const SwvkBlendMode& blendMode) {
  m_state.gp.state.omBlend[attachment] = SwvkOmAttachmentBlend(toBool32(blendMode.blendEnable()),
                                                               blendMode.colorSrcFactor(),
                                                               blendMode.colorDstFactor(),
                                                               blendMode.colorBlendOp(),
                                                               blendMode.alphaSrcFactor(),
                                                               blendMode.alphaDstFactor(),
                                                               blendMode.alphaBlendOp(),
                                                               blendMode.writeMask());

  m_flags.set(SwvkContextFlag::kGpDirtyPipelineState);
}

auto SwvkContext::updateGraphicsPipeline() -> bool {
  SwvkGraphicsPipeline* pPipeline = lookupGraphicsPipeline(m_state.gp.shaders);
  m_state.gp.pipeline             = pPipeline;

  if (pPipeline == nullptr) [[unlikely]] {
    m_state.gp.flags = SwvkGraphicsPipelineFlags();
    return false;
  }

  if (m_features.test(SwvkContextFeature::kTrackGraphicsPipeline)) {
    m_cmd->trackGraphicsPipeline(pPipeline);
  }

  if (const uint32t Mask = pPipeline->getSpecConstantMask(); Mask != m_state.gp.constants.mask)
    [[unlikely]] {
    resetSpecConstants(Mask);
  }

  const SwvkGraphicsPipelineFlags OldFlags = m_state.gp.flags;
  const SwvkGraphicsPipelineFlags NewFlags = pPipeline->flags();

  m_state.gp.flags                         = NewFlags;

  if (OldFlags.test(SwvkGraphicsPipelineFlag::kHasSampleMaskExport)
      != NewFlags.test(SwvkGraphicsPipelineFlag::kHasSampleMaskExport)) {
    m_flags.set(SwvkContextFlag::kGpDirtyMultisampleState);
  }

  if (OldFlags.test(SwvkGraphicsPipelineFlag::kHasRasterizerDiscard)
      != NewFlags.test(SwvkGraphicsPipelineFlag::kHasRasterizerDiscard)) {
    m_flags.set(SwvkContextFlag::kGpDirtyRenderTargets);
  }

  PipelineHelpers::dirtyLayoutBindings(*this);

  m_flags.clr(SwvkContextFlag::kGpDirtyPipeline);
  return true;
}

auto SwvkContext::updateGraphicsPipelineState() -> bool {
  // Retrieve the actual Vulkan pipeline handle. If there is none, the flags below still have to
  // describe the pipeline that is bound: upstream resets them first, and then takes the sets of a
  // linked pipeline for those of an optimized one.
  const SwvkGraphicsPipelineHandle Pipeline =
    m_state.gp.pipeline->getPipelineHandle(m_state.gp.state);

  if (Pipeline.handle == VK_NULL_HANDLE) [[unlikely]] {
    return false;
  }

  const SwvkPipelineLayoutType OldLayoutType = getActivePipelineLayoutType();

  // Check which dynamic states need to be active. States that are not dynamic will be invalidated
  // in the command buffer.
  m_flags.clr(SwvkContextFlag::kGpDynamicBlendConstants,
              SwvkContextFlag::kGpDynamicDepthBias,
              SwvkContextFlag::kGpDynamicDepthBounds,
              SwvkContextFlag::kGpDynamicDepthClip,
              SwvkContextFlag::kGpDynamicDepthTest,
              SwvkContextFlag::kGpDynamicStencilTest,
              SwvkContextFlag::kGpDynamicMultisampleState,
              SwvkContextFlag::kGpDynamicRasterizerState,
              SwvkContextFlag::kGpDynamicSampleLocations,
              SwvkContextFlag::kGpDynamicViewport,
              SwvkContextFlag::kGpHasPushData,
              SwvkContextFlag::kGpIndependentSets);

  m_cmd->cmdBindPipeline(
    SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, Pipeline.handle);

  // Independent pipeline layout affects all resource updates
  if (Pipeline.type == SwvkGraphicsPipelineType::kBasePipeline) {
    m_flags.set(SwvkContextFlag::kGpIndependentSets);
  }

  PipelineHelpers::updateDynamicFlags(*this, Pipeline.type);

  // Update attachment usage info based on the pipeline state
  m_state.om.attachmentMask.merge(Pipeline.attachments);

  // If necessary, dirty descriptor sets due to layout incompatibilities
  const SwvkPipelineLayoutType NewLayoutType = getActivePipelineLayoutType();

  if (NewLayoutType != OldLayoutType) {
    PipelineHelpers::dirtyLayoutBindings(*this);
  }

  // Also update push constant status when we know the final layout
  const SwvkPipelineLayout& layout = *m_state.gp.pipeline->getLayout()->getLayout(NewLayoutType);

  if (!layout.getPushData().isEmpty()) {
    m_flags.set(SwvkContextFlag::kGpHasPushData, SwvkContextFlag::kDirtyPushData);
  }

  // Emit barrier based on pipeline properties, in order to avoid accidental write-after-read
  // hazards after the render pass.
  const SwvkGlobalPipelineBarrier SrcBarrier =
    m_state.gp.pipeline->getGlobalBarrier(m_state.gp.state);
  m_render_pass_barrier_src.stages |= SrcBarrier.stages;
  m_render_pass_barrier_src.access |= SrcBarrier.access;

  if (m_features.test(SwvkContextFeature::kDebugUtils)) [[unlikely]] {
    m_cmd->cmdInsertDebugUtilsLabel(
      SwvkCmdBuffer::kExecBuffer,
      vk::makeLabel(getPipelineDebugColor(m_state.gp.flags, Pipeline.type),
                    m_state.gp.pipeline->debugName()));
  }

  // If the new pipeline uses the global sampler set when the previous one didn't, re-bind it to the
  // static set index 0.
  if (!m_features.test(SwvkContextFeature::kDescriptorHeap) && layout.usesSamplerHeap()) {
    updateSamplerSet(layout);
  }

  // Need to account for layered rendering after the render pass was actually begun, since binding
  // the framebuffer resets this state.
  if (m_state.gp.flags.test(SwvkGraphicsPipelineFlag::kHasLayerExport)) {
    m_state.om.renderLayered = true;
  }

  m_flags.clr(SwvkContextFlag::kGpDirtyPipelineState);
  return true;
}

auto SwvkContext::lookupGraphicsPipeline(const SwvkGraphicsPipelineShaders& shaders)
  -> SwvkGraphicsPipeline* {
  SwvkGraphicsPipeline*& entry = m_gp_lookup_cache[shaders.hash() % m_gp_lookup_cache.size()];

  if (entry == nullptr || !shaders.eq(entry->shaders())) [[unlikely]] {
    entry = m_common->pipelineManager().createGraphicsPipeline(shaders);
  }

  return entry;
}

void SwvkContext::resetSpecConstants(uint32t newMask) {
  // Set all constants to 0 that were used by the previous pipeline but are not used by the new one.
  // Any stale data could otherwise lead to unnecessary pipeline variants being created.
  for (const uint32t Index : bit::BitMask(m_state.gp.constants.mask & ~newMask)) {
    m_state.gp.state.sc.specConstants[Index] = 0U;
  }

  m_state.gp.constants.mask = newMask;

  if (newMask != 0U) {
    m_flags.set(SwvkContextFlag::kGpDirtySpecConstants);
  } else {
    m_flags.clr(SwvkContextFlag::kGpDirtySpecConstants);
  }
}

void SwvkContext::updateSpecConstants() {
  for (const uint32t Index : bit::BitMask(m_state.gp.constants.mask)) {
    m_state.gp.state.sc.specConstants[Index] = m_state.gp.constants.data[Index];
  }

  m_flags.clr(SwvkContextFlag::kGpDirtySpecConstants);
  m_flags.set(SwvkContextFlag::kGpDirtyPipelineState, SwvkContextFlag::kGpDirtySpecDataBlock);
}

void SwvkContext::updateDynamicState() {
  if (PipelineHelpers::beginUpdate(
        *this, SwvkContextFlag::kGpDirtyViewport, SwvkContextFlag::kGpDynamicViewport)) {
    PipelineHelpers::updateViewports(*this);
  }

  if (PipelineHelpers::beginUpdate(
        *this, SwvkContextFlag::kGpDirtyDepthClip, SwvkContextFlag::kGpDynamicDepthClip)) {
    m_cmd->cmdSetDepthClipState(m_state.gp.state.rs.depthClipEnable());
  }

  if (PipelineHelpers::beginUpdate(*this,
                                   SwvkContextFlag::kGpDirtyMultisampleState,
                                   SwvkContextFlag::kGpDynamicMultisampleState)) {
    PipelineHelpers::updateMultisampleState(*this);
  }

  if (PipelineHelpers::beginUpdate(*this,
                                   SwvkContextFlag::kGpDirtySampleLocations,
                                   SwvkContextFlag::kGpDynamicSampleLocations)) {
    PipelineHelpers::updateSampleLocations(*this);
  }

  if (PipelineHelpers::beginUpdate(*this,
                                   SwvkContextFlag::kGpDirtyBlendConstants,
                                   SwvkContextFlag::kGpDynamicBlendConstants)) {
    const SwvkBlendConstants& color = m_state.dyn.blendConstants;
    m_cmd->cmdSetBlendConstants(dakt::array{color.r, color.g, color.b, color.a});
  }

  if (PipelineHelpers::beginUpdate(*this,
                                   SwvkContextFlag::kGpDirtyRasterizerState,
                                   SwvkContextFlag::kGpDynamicRasterizerState)) {
    m_cmd->cmdSetRasterizerState(m_state.dyn.cullMode, m_state.dyn.frontFace);
  }

  if (PipelineHelpers::beginUpdate(
        *this, SwvkContextFlag::kGpDirtyDepthTest, SwvkContextFlag::kGpDynamicDepthTest)) {
    PipelineHelpers::updateDepthTest(*this);
  }

  if (PipelineHelpers::beginUpdate(
        *this, SwvkContextFlag::kGpDirtyStencilTest, SwvkContextFlag::kGpDynamicStencilTest)) {
    PipelineHelpers::updateStencilTest(*this);
  }

  if (PipelineHelpers::beginUpdate(
        *this, SwvkContextFlag::kGpDirtyStencilRef, SwvkContextFlag::kGpDynamicStencilTest)) {
    m_cmd->cmdSetStencilReference(VK_STENCIL_FACE_FRONT_AND_BACK, m_state.dyn.stencilReference);
  }

  if (PipelineHelpers::beginUpdate(
        *this, SwvkContextFlag::kGpDirtyDepthBias, SwvkContextFlag::kGpDynamicDepthBias)) {
    PipelineHelpers::updateDepthBias(*this);
  }

  if (PipelineHelpers::beginUpdate(
        *this, SwvkContextFlag::kGpDirtyDepthBounds, SwvkContextFlag::kGpDynamicDepthBounds)) {
    PipelineHelpers::updateDepthBounds(*this);
  }
}

DAKTLIB_END_NAMESPACE_SWVK
