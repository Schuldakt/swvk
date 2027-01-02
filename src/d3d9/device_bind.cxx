/// @file device_bind.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What a draw of the Direct3D 9 device does for each part of the state that has changed
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <span>
#include <utility>

#include <com/include.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/constant_buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/fixed_function.hxx>
#include <d3d9/fixed_function_state.hxx>
#include <d3d9/include.hxx>
#include <d3d9/input_layout.hxx>
#include <d3d9/options.hxx>
#include <d3d9/shader.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/spec_data.hxx>
#include <d3d9/state.hxx>
#include <d3d9/stencil_bits.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/util.hxx>
#include <d3d9/vertex_declaration.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/sampler.hxx>
#include <util/bit.hxx>
#include <util/flush.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

using enum D3D9DeviceDirtyFlag;

constexpr auto isEnabled(DWORD value) noexcept -> bool {
  return value != 0U;
}

// Pipeline state

/// @brief The render states that describe the stencil operations of one face
struct StencilStates {
    D3DRENDERSTATETYPE fail;
    D3DRENDERSTATETYPE pass;
    D3DRENDERSTATETYPE depthFail;
    D3DRENDERSTATETYPE compare;
};

/// Also the states of both faces unless the application asks for two
constexpr StencilStates kFrontStencil = {
 .fail      = D3DRS_STENCILFAIL,
 .pass      = D3DRS_STENCILPASS,
 .depthFail = D3DRS_STENCILZFAIL,
 .compare   = D3DRS_STENCILFUNC,
};

constexpr StencilStates kBackStencil = {
 .fail      = D3DRS_CCW_STENCILFAIL,
 .pass      = D3DRS_CCW_STENCILPASS,
 .depthFail = D3DRS_CCW_STENCILZFAIL,
 .compare   = D3DRS_CCW_STENCILFUNC,
};

auto decodeStencil(const D3D9RenderStates& states, const StencilStates& names) noexcept
  -> SwvkStencilOp {
  SwvkStencilOp result;
  result.setFailOp(decodeStencilOp(dakt::bit_cast<D3DSTENCILOP>(states[names.fail])));
  result.setPassOp(decodeStencilOp(dakt::bit_cast<D3DSTENCILOP>(states[names.pass])));
  result.setDepthFailOp(decodeStencilOp(dakt::bit_cast<D3DSTENCILOP>(states[names.depthFail])));
  result.setCompareOp(decodeCompareOp(dakt::bit_cast<D3DCMPFUNC>(states[names.compare])));
  result.setCompareMask(static_cast<uint8t>(states[D3DRS_STENCILMASK]));
  result.setWriteMask(static_cast<uint8t>(states[D3DRS_STENCILWRITEMASK]));
  return result;
}

auto decodeBlend(DWORD src, DWORD dst, DWORD op) noexcept -> D3D9BlendState {
  D3D9BlendState result = {
   .src = dakt::bit_cast<D3DBLEND>(src),
   .dst = dakt::bit_cast<D3DBLEND>(dst),
   .op  = dakt::bit_cast<D3DBLENDOP>(op),
  };
  fixupBlendState(result);
  return result;
}

/// @returns The factor for a target whose alpha channel reads as 1
constexpr auto withoutDstAlpha(VkBlendFactor factor) noexcept -> VkBlendFactor {
  switch (factor) {
    case VK_BLEND_FACTOR_DST_ALPHA          : return VK_BLEND_FACTOR_ONE;
    case VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ZERO;
    default                                 : return factor;
  }
}

// Samplers

/// @brief What a sampler depends on besides its states
struct SamplerTexture {
    bool isCube           = false;
    bool isVolume         = false;
    bool hasMultiMip      = false;
    bool isDepth          = false;
    /// Least anisotropy of a linear filter with mip maps, whatever the application asks for
    uint32t minAnisotropy = 0U;
    /// Bias for DLAA
    float dlaaLodBias     = 0.0F;
    /// Only if the border color is used, which some devices swizzle like the view
    Rc<SwvkImageView> view;
};

/// Least anisotropy for @c D3D9Options::anisotropyLodBias. Below it, the mips differ by less.
constexpr uint32t kLeastBiasedAnisotropy = 8U;

auto              makeSamplerKey(const D3D9SamplerInfo& state,
                                 const SamplerTexture&  texture,
                                 const D3D9Options&     options) -> SwvkSamplerKey {
  SwvkSamplerKey key;
  key.setFilter(
    decodeFilter(state.minFilter), decodeFilter(state.magFilter), decodeMipFilter(state.mipFilter));

  if (texture.isCube) {
    key.setAddressModes(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    key.setLegacyCubeFilter(!options.seamlessCubes);
  } else {
    key.setAddressModes(decodeAddressMode(state.addressU),
                        decodeAddressMode(state.addressV),
                        decodeAddressMode(state.addressW));
  }

  key.setDepthCompare(texture.isDepth, VK_COMPARE_OP_LESS_OR_EQUAL);

  uint32t anisotropy = state.minFilter == D3DTEXF_ANISOTROPIC ? state.maxAnisotropy : 0U;

  if (!texture.hasMultiMip || state.mipFilter == D3DTEXF_NONE) {
    if (!texture.hasMultiMip) {
      // For some reason, using the 0.0 - 0.0 range breaks linear filtering in some cases
      key.setLodRange(0.0F, 1.0F, 0.0F);
    }

    // Microsoft's Direct3D 9 filters a single level as well if the application asks for it, but not
    // of cube maps. Upstream never does. The option does not count here: a profile of Nvidia's
    // driver that forces the filter leaves textures with one level alone, too.
    key.setAniso(texture.isCube ? 0U : anisotropy);
  } else {
    constexpr float kMaxLod = 16.0F;

    // The game only has a negative bias where it draws its interface. Textures are sharp and face
    // the screen there, so there is nothing to gain. The driver's profile leaves volume
    // textures alone as well.
    if (!texture.isVolume && state.minFilter > D3DTEXF_POINT && state.mipLodBias >= 0.0F) {
      anisotropy = dakt::max(anisotropy, texture.minAnisotropy);
    }

    key.setAniso(anisotropy);

    float lodBias = state.mipLodBias + options.samplerLodBias;

    if (options.clampNegativeLodBias) {
      lodBias = dakt::max(lodBias, 0.0F);
    }

    // Makes the driver take the same mips as Microsoft's Direct3D 9, so it is not affected by the
    // limit above
    if (anisotropy >= kLeastBiasedAnisotropy) {
      lodBias += options.anisotropyLodBias;
    }

    // Not for the interface, as above: it is drawn after DLAA
    if (state.mipLodBias >= 0.0F) {
      lodBias += texture.dlaaLodBias;
    }

    key.setLodRange(static_cast<float>(state.maxMipLevel), kMaxLod, lodBias);
  }

  if (key.properties.hasBorder != 0U) {
    key.setBorderColor(dakt::bit_cast<VkClearColorValue>(unpackColor(state.borderColor)));

    if (texture.view != nullptr) {
      key.setViewProperties(texture.view->info().unpackSwizzle(), texture.view->info().format);
    }
  }

  return key;
}

} // namespace

// Render targets

auto D3D9DeviceEx::determineHazardLayout() const noexcept -> VkImageLayout {
  return m_device->features().extAttachmentFeedbackLoopLayout.attachmentFeedbackLoopLayout
             != VK_FALSE
           ? VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT
           : VK_IMAGE_LAYOUT_GENERAL;
}

void D3D9DeviceEx::emitFeedbackLoopBarriers() {
  const uint32t        TargetSlots = m_texture_slot_tracking.unresolvableHazardRt;
  const uint32t        DepthSlots  = m_texture_slot_tracking.unresolvableHazardDs;
  VkPipelineStageFlags stages      = 0U;
  VkAccessFlags        access      = 0U;

  if (TargetSlots != 0U) {
    stages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    access |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  }

  if (DepthSlots != 0U) {
    stages |=
      VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    access |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  }

  emitCs([cStages = stages, cAccess = access](SwvkContext* context) -> void {
    context->emitGraphicsBarrier(
      cStages, cAccess, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
  });

  for (const uint32t Slot : bit::BitMask(TargetSlots | DepthSlots)) {
    D3D9CommonTexture& texture = *m_bound_textures[Slot];

    if (texture.markTransitionedToHazardLayout()) [[likely]] {
      continue;
    }

    // Recreate image with feedback loop usage and layout
    emitCs([cImage = texture.getImage(), cLayout = m_hazard_layout](SwvkContext* context) -> void {
      SwvkImageUsageInfo usage;
      usage.layout = cLayout;

      if (cLayout == VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT) {
        usage.usage = VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
      }

      context->ensureImageCompatibility(cImage, usage);
    });

    m_dirty.set(kFramebuffer);
  }
}

auto D3D9DeviceEx::getFeedbackLoopAspects() const noexcept -> VkImageAspectFlags {
  VkImageAspectFlags result = 0U;

  if (m_hazard_layout == VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT) {
    if (m_texture_slot_tracking.unresolvableHazardRt != 0U) {
      result |= VK_IMAGE_ASPECT_COLOR_BIT;
    }

    if (m_texture_slot_tracking.unresolvableHazardDs != 0U) {
      result |= VK_IMAGE_ASPECT_DEPTH_BIT;
    }
  }

  return result;
}

auto D3D9DeviceEx::canIgnoreRenderTarget(VkExtent2D extent) const noexcept -> bool {
  // D3D9 has a special case for 1x1 textures. (Tested on Windows on the Nvidia D3D9 driver.)
  if (extent.width != 1U || extent.height != 1U) [[likely]] {
    return false;
  }

  // NULL format textures are counted
  const auto BoundCount = dakt::ranges::count_if(
    m_state.renderTargets, [](const auto& target) -> bool { return target != nullptr; });

  return BoundCount
         == 1
         && ((psShaderMasks().rtMask & 1U)
             == 0U
             || !isEnabled(m_state.renderStates[D3DRS_COLORWRITEENABLE]));
}

auto D3D9DeviceEx::canSkipRenderTarget(uint32t index) const noexcept -> bool {
  const D3D9Surface& surface = *m_state.renderTargets[index].ptr();

  if (surface.getMipLevel() != 0U) {
    return false;
  }

  bool hasHazard = false;

  for (const uint32t Slot : bit::BitMask(m_texture_slot_tracking.hazardRt)) {
    hasHazard = hasHazard || surface.getBaseTexture() == m_state.textures[Slot].get();
  }

  if (!hasHazard) [[likely]] {
    return false;
  }

  return (psShaderMasks().rtMask & (1U << index))
         == 0U
         || !isEnabled(m_state.renderStates[colorWriteIndex(index)]);
}

void D3D9DeviceEx::bindFramebuffer() {
  m_dirty.clr(kFramebuffer);
  m_dirty.set(kStencilBits);

  // The extents and sample counts of all render targets need to match. There's a few exceptions for
  // mismatching extents of depth stencil surfaces:
  //   - It is allowed to be larger than RT0.
  //   - It is allowed to be smaller than RT0 IF only one render target is bound, RT0 has the NULL
  //     format or the extents 1x1 and the color write mask for RT0 is 0.

  // Dead Space uses this behavior to render shadow maps if it detects AMD hardware. It detects AMD
  // hardware by checking whether DF texture formats are supported. That's only the case on the AMD
  // D3D9 driver. On AMD hardware Dead Space renders shadow maps by binding a 1x1 RT and setting the
  // color write mask to 0. On Nvidia hardware it uses a render target with the NULL texture format.

  // We also unbind render targets if they aren't used for rendering but get sampled. But we want to
  // minimize frame buffer changes because those break up the current render pass, so we dont unbind
  // for disabled color write masks unless the RT gets sampled.

  SwvkRenderTargets     attachments;
  VkSampleCountFlagBits samples    = VK_SAMPLE_COUNT_1_BIT;
  VkExtent2D            renderArea = {};

  const bool            bHasTarget = hasRenderTargetBound(0U);

  if (bHasTarget) [[likely]] {
    renderArea = m_state.renderTargets[0]->getSurfaceExtent();
    samples    = m_state.renderTargets[0]->getCommonTexture()->getImage()->info().sampleCount;
  }

  if (D3D9Surface* pDepth = m_state.depthStencil.ptr(); pDepth != nullptr) {
    const D3D9CommonTexture&    texture       = *pDepth->getCommonTexture();
    const VkExtent2D            Extent        = pDepth->getSurfaceExtent();
    const VkSampleCountFlagBits Samples       = texture.getImage()->info().sampleCount;

    const bool                  bIgnoreTarget = !bHasTarget || canIgnoreRenderTarget(renderArea);

    if (bIgnoreTarget) [[unlikely]] {
      renderArea = Extent;
      samples    = Samples;
    }

    // The depth stencil surface is allowed to be larger than the RTs
    if (Extent.width
        >= renderArea.width
        && Extent.height
        >= renderArea.height
        && Samples
        == samples) [[likely]] {
      // If the DS is also bound as a texture for sampling and it's either unused as DS or not
      // written to, use the readonly layout. The layout of the view will be ignored by the backend
      // anyway if it has been transitioned to the feedback loop layout.
      const bool bReadOnly   = m_texture_slot_tracking.hazardDs
                               != 0U
                               && (!isEnabled(m_state.renderStates[D3DRS_ZENABLE])
                                   || !isEnabled(m_state.renderStates[D3DRS_ZWRITEENABLE]))
                               && !texture.hasBeenTransitionedToHazardLayout();

      attachments.depth.view = pDepth->getDepthStencilView(!bReadOnly);
    }
  }

  const bool bSrgb = isEnabled(m_state.renderStates[D3DRS_SRGBWRITEENABLE]);

  for (uint32t i = 0U; i < caps::kMaxSimultaneousRenderTargets; i++) {
    if (!hasRenderTargetBound(i)) {
      continue;
    }

    D3D9Surface&     surface = *m_state.renderTargets[i].ptr();
    const VkExtent2D Extent  = surface.getSurfaceExtent();

    if (Extent.width
        != renderArea.width
        || Extent.height
        != renderArea.height
        || surface.getCommonTexture()->getImage()->info().sampleCount
        != samples) [[unlikely]] {
      continue;
    }

    // Check if the render target is also bound as a texture for sampling. If that's the case, check
    // whether we can skip binding the render target because writing to it is disabled anyway (using
    // the color write mask or by the current pixel shader).
    if (!canSkipRenderTarget(i)) [[likely]] {
      attachments.color[i].view = surface.getRenderTargetView(bSrgb);
    }
  }

  // Create and bind the framebuffer object to the context
  emitCs([cAttachments = dakt::move(attachments),
          cAspects     = getFeedbackLoopAspects()](SwvkContext* context) mutable -> void {
    context->bindRenderTargets(dakt::move(cAttachments), cAspects);
  });
}

void D3D9DeviceEx::bindViewportAndScissor() {
  m_dirty.clr(kViewportScissor);

  // D3D9's coordinate system has its origin in the bottom left, but the viewport coordinates are
  // aligned to the top-left corner so we can get away with flipping the viewport.
  const D3DVIEWPORT9& viewport   = m_state.viewport;

  // Correctness Factor for 1/2 texel offset
  constexpr float kPixelCenter   = 0.5F;

  // How much to bias MinZ by to avoid a depth degenerate viewport. Tests show that the bias is only
  // applied below minZ values of 0.5.
  constexpr float kDepthBias     = 0.001F;
  constexpr float kUnbiasedDepth = 0.5F;
  const float     fMinMaxZ =
    viewport.MinZ >= kUnbiasedDepth ? viewport.MinZ : viewport.MinZ + kDepthBias;

  SwvkViewport state;
  state.viewport = {
   .x        = static_cast<float>(viewport.X) + kPixelCenter,
   .y        = static_cast<float>(viewport.Height + viewport.Y) + kPixelCenter,
   .width    = static_cast<float>(viewport.Width),
   .height   = -static_cast<float>(viewport.Height),
   .minDepth = dakt::clamp(viewport.MinZ, 0.0F, 1.0F),
   .maxDepth = dakt::clamp(dakt::max(viewport.MaxZ, fMinMaxZ), 0.0F, 1.0F),
  };

  // The jitter of the scene. The lower edge moves down with the picture, so y has the same sign.
  if (m_dlaa != nullptr) [[unlikely]] {
    state.viewport.x += m_dlaa->viewportOffset.x;
    state.viewport.y += m_dlaa->viewportOffset.y;
  }

  // Vulkan does not provide an easy way to disable the scissor test, so we'll have to set scissor
  // rects that are at least as large as the framebuffer.
  const VkOffset2D First = {.x = static_cast<int32t>(viewport.X),
                            .y = static_cast<int32t>(viewport.Y)};
  state.scissor          = {
   .offset = First,
   .extent = {.width = viewport.Width, .height = viewport.Height},
  };

  if (isEnabled(m_state.renderStates[D3DRS_SCISSORTESTENABLE])) {
    const RECT&      scissor = m_state.scissorRect;

    const VkOffset2D Last    = {.x = static_cast<int32t>(viewport.X + viewport.Width),
                                .y = static_cast<int32t>(viewport.Y + viewport.Height)};
    const VkOffset2D Begin   = {.x = dakt::max({0, First.x, int32t{scissor.left}}),
                                .y = dakt::max({0, First.y, int32t{scissor.top}})};
    // Nothing is left if the rectangle does not touch the viewport
    const VkOffset2D End     = {.x = dakt::max(Begin.x, dakt::min(Last.x, int32t{scissor.right})),
                                .y = dakt::max(Begin.y, dakt::min(Last.y, int32t{scissor.bottom}))};

    state.scissor            = {
     .offset = Begin,
     .extent = {.width  = static_cast<uint32t>(End.x - Begin.x),
                .height = static_cast<uint32t>(End.y - Begin.y)},
    };
  }

  emitCs([cViewport = state](SwvkContext* context) -> void {
    context->setViewports(dakt::span(&cViewport, 1U));
  });
}

// Pipeline state

void D3D9DeviceEx::bindMultiSampleState() {
  constexpr uint16t kAllSamples = 0xFFFFU;

  m_dirty.clr(kMultiSampleState);

  SwvkMultisampleState state;
  state.setSampleMask(m_valid_sample_mask
                        ? static_cast<uint16t>(m_state.renderStates[D3DRS_MULTISAMPLEMASK])
                        : kAllSamples);
  state.setAlphaToCoverage(m_atoc_enabled);

  emitCs([cState = state](SwvkContext* context) -> void { context->setMultisampleState(cState); });
}

void D3D9DeviceEx::bindBlendState() {
  using WriteMasks = dakt::array<VkColorComponentFlags, caps::kMaxSimultaneousRenderTargets>;

  m_dirty.clr(kBlendState);

  const D3D9RenderStates& states = *m_state.renderStates;

  const D3D9BlendState    Color =
    decodeBlend(states[D3DRS_SRCBLEND], states[D3DRS_DESTBLEND], states[D3DRS_BLENDOP]);
  const D3D9BlendState Alpha = isEnabled(states[D3DRS_SEPARATEALPHABLENDENABLE])
                                 ? decodeBlend(states[D3DRS_SRCBLENDALPHA],
                                               states[D3DRS_DESTBLENDALPHA],
                                               states[D3DRS_BLENDOPALPHA])
                                 : Color;

  SwvkBlendMode        mode;
  mode.setBlendEnable(isEnabled(states[D3DRS_ALPHABLENDENABLE]));
  mode.setColorOp(decodeBlendFactor(Color.src, false),
                  decodeBlendFactor(Color.dst, false),
                  decodeBlendOp(Color.op));
  mode.setAlphaOp(decodeBlendFactor(Alpha.src, true),
                  decodeBlendFactor(Alpha.dst, true),
                  decodeBlendOp(Alpha.op));

  WriteMasks writeMasks = {};

  for (uint32t i = 0U; i < writeMasks.size(); i++) {
    constexpr DWORD kAllComponents = 0xFU;
    writeMasks[i]                  = states[colorWriteIndex(i)] & kAllComponents;
  }

  emitCs([cMode = mode, cWriteMasks = writeMasks, cAlphaMasks = m_rt_slot_tracking.hasAlphaSwizzle](
           SwvkContext* context) -> void {
    for (uint32t i = 0U; i < cWriteMasks.size(); i++) {
      SwvkBlendMode targetMode = cMode;
      targetMode.setWriteMask(cWriteMasks[i]);

      // Adjust the blend factor based on the render target alpha swizzle bit mask. Specific formats
      // such as the XRGB ones require a ONE swizzle for alpha which cannot be directly applied with
      // the image view of the attachment.
      if ((cAlphaMasks & (1U << i)) != 0U) {
        targetMode.setColorOp(withoutDstAlpha(cMode.colorSrcFactor()),
                              withoutDstAlpha(cMode.colorDstFactor()),
                              cMode.colorBlendOp());
        targetMode.setAlphaOp(withoutDstAlpha(cMode.alphaSrcFactor()),
                              withoutDstAlpha(cMode.alphaDstFactor()),
                              cMode.alphaBlendOp());
      }

      targetMode.normalize();
      context->setBlendMode(i, targetMode);
    }
  });
}

void D3D9DeviceEx::trackStencilBits() noexcept {
  m_dirty.clr(kStencilBits);

  const D3D9RenderStates& states = *m_state.renderStates;

  if (m_state.depthStencil == nullptr || !isEnabled(states[D3DRS_STENCILENABLE])) {
    return;
  }

  const D3D9StencilMasks Masks = {
   .reference = states[D3DRS_STENCILREF] & kAllStencilBits,
   .read      = states[D3DRS_STENCILMASK] & kAllStencilBits,
   .write     = states[D3DRS_STENCILWRITEMASK] & kAllStencilBits,
  };

  const auto Face = [&states](const StencilStates& names) -> D3D9StencilFace {
    return {
     .fail  = dakt::bit_cast<D3DSTENCILOP>(states[names.fail]),
     .zFail = dakt::bit_cast<D3DSTENCILOP>(states[names.depthFail]),
     .pass  = dakt::bit_cast<D3DSTENCILOP>(states[names.pass]),
     .func  = dakt::bit_cast<D3DCMPFUNC>(states[names.compare]),
    };
  };

  uint32t bits = getStencilBits(Face(kFrontStencil), Masks);

  if (isEnabled(states[D3DRS_TWOSIDEDSTENCILMODE])) {
    bits |= getStencilBits(Face(kBackStencil), Masks);
  }

  m_state.depthStencil->getCommonTexture()->addStencilBits(bits);
}

void D3D9DeviceEx::bindDepthStencilState() {
  m_dirty.clr(kDepthStencilState);
  m_dirty.set(kStencilBits);

  const D3D9RenderStates& states   = *m_state.renderStates;
  const bool              bStencil = isEnabled(states[D3DRS_STENCILENABLE]);

  SwvkDepthStencilState   state;
  state.setDepthTest(isEnabled(states[D3DRS_ZENABLE]));
  state.setDepthWrite(isEnabled(states[D3DRS_ZWRITEENABLE]));
  state.setStencilTest(bStencil);
  state.setDepthCompareOp(decodeCompareOp(dakt::bit_cast<D3DCMPFUNC>(states[D3DRS_ZFUNC])));

  if (bStencil) {
    const SwvkStencilOp Front = decodeStencil(states, kFrontStencil);

    state.setStencilOpFront(Front);
    state.setStencilOpBack(
      isEnabled(states[D3DRS_TWOSIDEDSTENCILMODE]) ? decodeStencil(states, kBackStencil) : Front);
  }

  state.normalize();

  emitCs([cState = state](SwvkContext* context) -> void { context->setDepthStencilState(cState); });
}

void D3D9DeviceEx::bindRasterizerState() {
  m_dirty.clr(kRasterizerState);

  const D3D9RenderStates& states = *m_state.renderStates;

  SwvkRasterizerState     state;
  state.setCullMode(decodeCullMode(dakt::bit_cast<D3DCULL>(states[D3DRS_CULLMODE])));
  state.setDepthClip(true);
  state.setFrontFace(VK_FRONT_FACE_CLOCKWISE);
  state.setPolygonMode(decodeFillMode(dakt::bit_cast<D3DFILLMODE>(states[D3DRS_FILLMODE])));
  state.setFlatShading(states[D3DRS_SHADEMODE] == D3DSHADE_FLAT);
  state.setSampleCount(isEnabled(states[D3DRS_MULTISAMPLEANTIALIAS]) ? 0U : VK_SAMPLE_COUNT_1_BIT);

  emitCs([cState = state](SwvkContext* context) -> void { context->setRasterizerState(cState); });
}

void D3D9DeviceEx::bindDepthBias() {
  m_dirty.clr(kDepthBias);

  const D3D9RenderStates& states = *m_state.renderStates;

  const SwvkDepthBias     Bias   = {
   .depthBiasConstant = dakt::bit_cast<float>(states[D3DRS_DEPTHBIAS]) * m_depth_bias_scale,
   .depthBiasSlope    = dakt::bit_cast<float>(states[D3DRS_SLOPESCALEDEPTHBIAS]),
   .depthBiasClamp    = 0.0F,
  };

  emitCs([cBias = Bias](SwvkContext* context) -> void { context->setDepthBias(cBias); });
}

void D3D9DeviceEx::bindAlphaTestState() {
  m_dirty.clr(kAlphaTestState);

  const VkCompareOp Compare =
    m_alpha_test_enabled
      ? decodeCompareOp(dakt::bit_cast<D3DCMPFUNC>(m_state.renderStates[D3DRS_ALPHAFUNC]))
      : VK_COMPARE_OP_ALWAYS;

  if (m_spec_data.setAlphaCompareOp(Compare)) {
    m_dirty.set(kSpecializationEntries);
  }
}

void D3D9DeviceEx::bindDepthBounds() {
  constexpr SwvkDepthBounds kDisabled = {.minDepthBounds = 0.0F, .maxDepthBounds = 1.0F};

  m_dirty.clr(kDepthBounds);

  SwvkDepthBounds bounds = kDisabled;

  if (m_nvdb_enabled) {
    const D3D9RenderStates& states = *m_state.renderStates;

    bounds                         = {
     .minDepthBounds = dakt::clamp(dakt::bit_cast<float>(states[D3DRS_ADAPTIVETESS_Z]), 0.0F, 1.0F),
     .maxDepthBounds = dakt::clamp(dakt::bit_cast<float>(states[D3DRS_ADAPTIVETESS_W]), 0.0F, 1.0F),
    };

    if (bounds.maxDepthBounds < bounds.minDepthBounds) {
      bounds = kDisabled;
    }
  }

  emitCs([cBounds = bounds](SwvkContext* context) -> void { context->setDepthBounds(cBounds); });
}

// Input assembly

auto D3D9DeviceEx::findInputLayout() -> const D3D9InputLayout& {
  const D3D9VertexDecl& declaration   = *m_state.vertexDecl.ptr();
  const bool            bProgrammable = useProgrammableVs();
  const uint32t         Shader        = bProgrammable ? m_state.vertexShader->getObjectId() : 0U;
  const uint32t         Streams       = declaration.getStreamMask() & m_vb_slot_tracking.instanced;

  // Whether every stream with the data of instances has new data for each instance, which is all
  // that the game does
  bool isRegular                      = true;

  for (const uint32t Stream : bit::BitMask(Streams)) {
    isRegular = isRegular && m_state.streamFreq[Stream] == (D3DSTREAMSOURCE_INSTANCEDATA | 1U);
  }

  if (isRegular) [[likely]] {
    if (const auto* pLayout =
          m_input_layouts.findRecent(declaration.getObjectId(), Shader, Streams);
        pLayout != nullptr) [[likely]] {
      return *pLayout;
    }
  }

  const D3D9InputLayout& layout =
    m_input_layouts.get(declaration.getElements(),
                        bProgrammable ? m_state.vertexShader->getCommonShader().getInputSignature()
                                      : kFixedFunctionInputSignature,
                        m_state.streamFreq,
                        Streams);

  if (isRegular) {
    m_input_layouts.addRecent(declaration.getObjectId(), Shader, Streams, layout);
  }

  return layout;
}

void D3D9DeviceEx::bindInputLayout() {
  m_dirty.clr(kInputLayout);

  const D3D9InputLayout& layout    = findInputLayout();
  const uint16t          Instanced = m_vb_slot_tracking.instanced;

  // Another shader or declaration often comes with the same layout
  if (m_bound_input_layout == &layout && m_bound_instanced == Instanced) {
    return;
  }

  m_bound_input_layout = &layout;
  m_bound_instanced    = Instanced;

  emitCs([this, &layout, cInstanced = Instanced](SwvkContext* context) -> void {
    applyInputLayout(*context, layout, cInstanced);
  });
}

void D3D9DeviceEx::applyInputLayout(SwvkContext&           context,
                                    const D3D9InputLayout& layout,
                                    uint32t                instanced) {
  context.setInputLayout(dakt::span(layout.attributes).first(layout.attributeCount),
                         dakt::span(layout.bindings).first(layout.bindingCount));

  // Write feedback. This is only used on the CS thread.
  m_ia_state.streamsInstanced = instanced;
  m_ia_state.streamsUsed      = layout.streamMask;
}

void D3D9DeviceEx::bindPrimitiveType(D3DPRIMITIVETYPE primitiveType) {
  const auto Type = static_cast<uint32t>(primitiveType);

  if (m_ia_state.primitiveType == Type) [[likely]] {
    return;
  }

  m_ia_state.primitiveType = Type;

  emitCs([cType = primitiveType](SwvkContext* context) -> void {
    context->setInputAssemblyState(decodeInputAssemblyState(cType));
  });
}

// Constants

void D3D9DeviceEx::bindSpecConstants() {
  using Words = dakt::array<uint32t, kMaxNumSpecConstants>;

  m_dirty.clr(kSpecializationEntries);

  emitCs([cWords = dakt::bit_cast<Words>(m_spec_data)](SwvkContext* context) -> void {
    context->setSpecConstants(0U, cWords);
  });
}

void D3D9DeviceEx::bindPushData() {
  const auto Push = [this]<typename T>(D3D9DeviceDirtyFlag flag, const T& block) -> void {
    if (m_dirty.test(flag)) {
      emitCs([cBlock = block](SwvkContext* context) -> void {
        context->pushData(T::kStages, T::kOffset, dakt::as_bytes(dakt::span(&cBlock, 1U)));
      });
    }
  };

  Push(kPushDataShared, m_push_data.shared);
  Push(kPushDataVs, m_push_data.vs);
  Push(kPushDataFfvs, m_push_data.ffvs);
  Push(kPushDataFfps, m_push_data.ffps);

  m_dirty.clr(kPushDataShared, kPushDataVs, kPushDataFfvs, kPushDataFfps);
}

void D3D9DeviceEx::bindSharedPixelShaderData() {
  using enum D3D9TextureStageStateType;

  m_dirty.clr(kSharedPixelShaderData);

  D3D9SharedPs data;

  for (uint32t i = 0U; i < caps::kTextureStageCount; i++) {
    const auto Get = [&states = m_state.textureStages[i]](D3D9TextureStageStateType type) -> float {
      return dakt::bit_cast<float>(states[dakt::to_underlying(type)]);
    };

    D3D9SharedPs::Stage& stage = data.stages[i];
    stage.constant             = m_state.textureStages[i][dakt::to_underlying(kConstant)];

    // Flip major-ness so we can get away with a nice easy dot in the shader without complex access
    stage.bumpEnvMat           = {
     {{Get(kBumpEnvMat00), Get(kBumpEnvMat10)}, {Get(kBumpEnvMat01), Get(kBumpEnvMat11)}}
    };
    stage.bumpEnvLScale  = Get(kBumpEnvLScale);
    stage.bumpEnvLOffset = Get(kBumpEnvLOffset);
  }

  getConstantBuffer(D3D9ConstantBufferIndex::kPsShared).allocTyped<D3D9SharedPs>(1U).front() = data;
}

// Textures and samplers

void D3D9DeviceEx::bindSampler(uint32t sampler) {
  m_sampler_bind_count++;

  const D3D9SamplerState&  state    = m_state.samplerStates[sampler];
  const D3D9CommonTexture* pTexture = m_bound_textures[sampler];

  SamplerTexture           texture;
  texture.isDepth         = (m_texture_slot_tracking.depth & (1U << sampler)) != 0U;
  texture.minAnisotropy   = m_is_data_target ? 0U : getMinAnisotropy();

  // Vulkan adds the bias of a sampler to a level that the shader chooses, too. In the game, that is
  // the blur of a reflection, from the gloss of the surface, and level 1 of the palette maps. Both
  // are meant as they are, and not as the level that fits the size of a pixel.
  const bool bExplicitLod = (m_texture_slot_tracking.explicitLod & (1U << sampler)) != 0U;
  texture.dlaaLodBias     = m_is_data_target || bExplicitLod ? 0.0F : m_dlaa_lod_bias;

  if (pTexture != nullptr) {
    texture.isCube      = pTexture->isCube();
    texture.isVolume    = pTexture->isVolume();
    texture.hasMultiMip = pTexture->desc().mipLevels > 1U;

    if (samplerUsesBorderColor(sampler)) {
      texture.view = pTexture->getSampleView((state[D3DSAMP_SRGBTEXTURE] & 1U) != 0U);
    }
  }

  emitCs([this,
          cSampler = sampler,
          cState   = D3D9SamplerInfo(state),
          cTexture = dakt::move(texture),
          cBindId  = m_sampler_bind_count](SwvkContext* context) -> void {
    const D3D9TextureSlot Slot = getTextureSlot(cSampler);

    context->bindResourceSampler(
      Slot.stage, Slot.index, m_device->createSampler(makeSamplerKey(cState, cTexture, m_options)));

    // Let the main thread know about current sampler stats
    const uint64t LiveCount = m_device->getSamplerStats().liveCount;
    m_last_sampler_stats.store(LiveCount | (cBindId << kSamplerCountBits));
  });
}

void D3D9DeviceEx::applyDlaaActivity(bool isActive) {
  const float fBias = isActive ? m_options.dlaaLodBias : 0.0F;

  // An extended device keeps its states in a reset
  if (dakt::exchange(m_dlaa_lod_bias, fBias) != fBias) {
    m_texture_slot_tracking.samplerStateDirty = (1U << kD3D9SamplerCount) - 1U;
  }

  m_device->setSingleSampled(isActive);
}

void D3D9DeviceEx::trackExplicitLod(uint32t explicitLodMask, uint32t usedTextures) noexcept {
  // What a shader does not read may stay as it is
  const uint32t Changed = (m_texture_slot_tracking.explicitLod ^ explicitLodMask) & usedTextures;

  m_texture_slot_tracking.explicitLod       ^= Changed;
  m_texture_slot_tracking.samplerStateDirty |= Changed;
}

void D3D9DeviceEx::undirtySamplers(uint32t mask) {
  ensureSamplerLimit();

  for (const uint32t Sampler : bit::BitMask(mask)) {
    bindSampler(Sampler);
  }

  m_texture_slot_tracking.samplerStateDirty &= ~mask;
}

void D3D9DeviceEx::undirtyTextures(uint32t usedMask) {
  const uint32t Active   = usedMask & m_texture_slot_tracking.bound;
  const uint32t Inactive = usedMask & ~m_texture_slot_tracking.bound;

  for (const uint32t Sampler : bit::BitMask(Active)) {
    const bool bSrgb = (m_state.samplerStates[Sampler][D3DSAMP_SRGBTEXTURE] & 1U) != 0U;

    emitCs([cSampler = Sampler, cView = m_bound_textures[Sampler]->getSampleView(bSrgb)](
             SwvkContext* context) mutable -> void {
      const D3D9TextureSlot Slot = getTextureSlot(cSampler);
      context->bindResourceImageView(Slot.stage, Slot.index, dakt::move(cView));
    });
  }

  if (Inactive != 0U) {
    emitCs([cMask = Inactive](SwvkContext* context) -> void {
      for (const uint32t Sampler : bit::BitMask(cMask)) {
        const D3D9TextureSlot Slot = getTextureSlot(Sampler);
        context->bindResourceImageView(Slot.stage, Slot.index, nullptr);
      }
    });
  }

  m_texture_slot_tracking.textureDirty &= ~usedMask;
}

auto D3D9DeviceEx::isBelowSamplerLimit() const noexcept -> bool {
  constexpr uint64t kLimit = SwvkSamplerPool::kMaxSamplerCount - kD3D9SamplerCount;

  // Maximum possible number of live samplers we can have since last reading back from the CS thread
  return m_last_sampler_live_count + m_sampler_bind_count - m_last_sampler_bind_count <= kLimit;
}

void D3D9DeviceEx::updateSamplerStats() noexcept {
  const uint64t Stats       = m_last_sampler_stats.load();
  m_last_sampler_live_count = Stats & kSamplerCountMask;
  m_last_sampler_bind_count = Stats >> kSamplerCountBits;
}

void D3D9DeviceEx::ensureSamplerLimit() {
  if (isBelowSamplerLimit()) [[likely]] {
    return;
  }

  // Update current stats from CS thread and check again. We don't want to do this every time due to
  // potential cache thrashing.
  updateSamplerStats();

  if (isBelowSamplerLimit()) [[likely]] {
    return;
  }

  // If we have a large number of sampler updates in flight, wait for the CS thread to complete some
  // and re-evaluate. We should not hit this path under normal gameplay conditions.
  considerFlush(GpuFlushType::kImplicitSynchronization);

  uint64t sequenceNumber = m_cs_thread.lastSequenceNumber();

  while (++sequenceNumber <= getCurrentSequenceNumber()) {
    synchronizeCsThread(sequenceNumber);
    updateSamplerStats();

    if (isBelowSamplerLimit()) {
      return;
    }
  }

  // If we end up here, the game somehow managed to queue up so many samplers that we need to wait
  // for the GPU to free some. We should absolutely never hit this path in the real world.
  Logger::warn("Sampler pool exhausted, synchronizing with GPU.");

  executeFlush(false);
  synchronizeCsThread(SwvkCsThread::kSynchronizeAll);

  uint64t submissionId = m_submission_fence->value();

  while (++submissionId <= m_submission_id) {
    m_submission_fence->wait(submissionId);

    // Need to manually update sampler stats here since we might otherwise hit this path again the
    // next time
    const uint64t LiveCount = m_device->getSamplerStats().liveCount;
    m_last_sampler_stats.store(LiveCount | (m_sampler_bind_count << kSamplerCountBits));
    updateSamplerStats();

    if (isBelowSamplerLimit()) {
      return;
    }
  }

  // If we end up *here*, good luck.
  Logger::warn("Sampler pool exhausted, cannot create any new samplers.");
}

DAKTLIB_END_NAMESPACE_SWVK
