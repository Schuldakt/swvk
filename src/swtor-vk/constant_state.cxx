/// @file constant_state.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Fixed-function state that client APIs set on a context
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <swtor-vk/constant_state.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

auto SwvkStencilOp::normalize(VkCompareOp depthOp) noexcept -> bool {
  if (writeMask() != 0U) {
    // If the depth test always passes, this is irrelevant
    if (depthOp == VK_COMPARE_OP_ALWAYS) {
      setDepthFailOp(VK_STENCIL_OP_KEEP);
    }

    // Also mask out unused ops if the stencil test always passes or always fails
    if (compareOp() == VK_COMPARE_OP_ALWAYS) {
      setFailOp(VK_STENCIL_OP_KEEP);
    } else if (compareOp() == VK_COMPARE_OP_NEVER) {
      setPassOp(VK_STENCIL_OP_KEEP);
    }

    // If all stencil ops are no-ops, clear write mask
    if (passOp()
        == VK_STENCIL_OP_KEEP
        && failOp()
        == VK_STENCIL_OP_KEEP
        && depthFailOp()
        == VK_STENCIL_OP_KEEP) {
      setWriteMask(0U);
    }
  } else {
    // Normalize stencil ops if write mask is 0
    setPassOp(VK_STENCIL_OP_KEEP);
    setFailOp(VK_STENCIL_OP_KEEP);
    setDepthFailOp(VK_STENCIL_OP_KEEP);
  }

  // Check if the stencil test for this face is a no-op
  return writeMask() != 0U || compareOp() != VK_COMPARE_OP_ALWAYS;
}

void SwvkDepthStencilState::normalize() noexcept {
  if (depthTest()) {
    // If depth func is equal or if the depth test always fails, depth writes will not have any
    // observable effect so we can skip them.
    if (depthCompareOp() == VK_COMPARE_OP_EQUAL || depthCompareOp() == VK_COMPARE_OP_NEVER) {
      setDepthWrite(false);
    }

    // If the depth test always passes and no writes are performed, the depth test as a whole is a
    // no-op and can safely be disabled.
    if (depthCompareOp() == VK_COMPARE_OP_ALWAYS && !depthWrite()) {
      setDepthTest(false);
    }
  } else {
    setDepthWrite(false);
    setDepthCompareOp(VK_COMPARE_OP_ALWAYS);
  }

  if (stencilTest()) {
    // Normalize both stencil ops and disable stencil testing if both are no-ops.
    const bool bFrontActive = m_stencil_op_front.normalize(depthCompareOp());
    const bool bBackActive  = m_stencil_op_back.normalize(depthCompareOp());

    setStencilTest(bFrontActive || bBackActive);
  }

  // Normalize stencil ops if stencil test is disabled
  if (!stencilTest()) {
    setStencilOpFront(SwvkStencilOp());
    setStencilOpBack(SwvkStencilOp());
  }
}

void SwvkBlendMode::normalize() noexcept {
  constexpr VkColorComponentFlags kColorMask =
    VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
  constexpr VkColorComponentFlags kAlphaMask   = VK_COLOR_COMPONENT_A_BIT;

  VkColorComponentFlags           newWriteMask = writeMask();

  if (newWriteMask == 0U) {
    setBlendEnable(false);
  }

  if (blendEnable()) {
    // If alpha or color are effectively not modified given the blend function, set the
    // corresponding part of the write mask to 0.
    if (colorBlendOp()
        == VK_BLEND_OP_ADD
        && colorSrcFactor()
        == VK_BLEND_FACTOR_ZERO
        && colorDstFactor()
        == VK_BLEND_FACTOR_ONE) {
      newWriteMask &= ~kColorMask;
    }

    if (alphaBlendOp()
        == VK_BLEND_OP_ADD
        && alphaSrcFactor()
        == VK_BLEND_FACTOR_ZERO
        && alphaDstFactor()
        == VK_BLEND_FACTOR_ONE) {
      newWriteMask &= ~kAlphaMask;
    }

    // Check whether blending is equivalent to passing through the source data as if blending was
    // disabled.
    const bool bColorBlends = colorSrcFactor()
                              != VK_BLEND_FACTOR_ONE
                              || colorDstFactor()
                              != VK_BLEND_FACTOR_ZERO
                              || colorBlendOp()
                              != VK_BLEND_OP_ADD;
    const bool bAlphaBlends = alphaSrcFactor()
                              != VK_BLEND_FACTOR_ONE
                              || alphaDstFactor()
                              != VK_BLEND_FACTOR_ZERO
                              || alphaBlendOp()
                              != VK_BLEND_OP_ADD;

    setBlendEnable(((newWriteMask & kColorMask) != 0U && bColorBlends)
                   || ((newWriteMask & kAlphaMask) != 0U && bAlphaBlends));
  }

  if (!blendEnable() || (newWriteMask & kColorMask) == 0U) {
    setColorOp(VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
  }

  if (!blendEnable() || (newWriteMask & kAlphaMask) == 0U) {
    setAlphaOp(VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
  }

  setWriteMask(newWriteMask);
}

DAKTLIB_END_NAMESPACE_SWVK
