/// @file renderpass.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Load operations and clear values of render pass attachments
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_RENDERPASS_HXX
#define SWVK_SWTOR_VK_RENDERPASS_HXX

#include <core/config>

#include <array>

#include <swtor-vk/limits.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Color attachment transitions
///
/// Stores the load operation and clear value of a color attachment.
struct SwvkColorAttachmentOps {
    VkAttachmentLoadOp loadOp     = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    VkClearColorValue  clearValue = {};
};

/// @brief Depth attachment transitions
///
/// Stores the load operations of the depth and stencil aspects, and the clear value.
struct SwvkDepthAttachmentOps {
    VkAttachmentLoadOp       loadOpD    = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    VkAttachmentLoadOp       loadOpS    = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    VkClearDepthStencilValue clearValue = {};
};

/// @brief Render pass transitions
///
/// Stores transitions for all depth and color attachments.
struct SwvkRenderPassOps {
    SwvkDepthAttachmentOps                                    depthOps;
    dakt::array<SwvkColorAttachmentOps, kMaxNumRenderTargets> colorOps = {};
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_RENDERPASS_HXX
