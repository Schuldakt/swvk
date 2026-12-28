/// @file context_helpers.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What several source files of the context need. Not part of the interface.
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_SWTOR_VK_CONTEXT_HELPERS_HXX
#define SWVK_SWTOR_VK_CONTEXT_HELPERS_HXX

#include <core/config>

#include <initializer_list>
#include <span>
#include <string>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

inline constexpr VkImageAspectFlags kDepthStencilAspects =
  VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

inline constexpr VkPipelineStageFlags2 kDepthStages =
  VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;

/// Number of stencil bits, each of which takes a draw if shaders cannot export stencil
inline constexpr uint32t kStencilBits      = 8U;

/// Color of the debug labels of copies, blits, resolves and clears of a view
inline constexpr uint32t kMetaOpLabelColor = 0xF0DCDCU;

/// @returns The name of a resource for a debug label
[[nodiscard]] inline auto labelName(const char* debugName) noexcept -> const char* {
  return debugName != nullptr ? debugName : "unknown";
}

/// @brief Changes an offset to blocks of a plane
[[nodiscard]] constexpr auto planeOffset(VkOffset3D                 offset,
                                         const SwvkPlaneFormatInfo& plane) noexcept -> VkOffset3D {
  return {
   .x = offset.x / static_cast<int32t>(plane.blockSize.width),
   .y = offset.y / static_cast<int32t>(plane.blockSize.height),
   .z = offset.z,
  };
}

[[nodiscard]] inline auto makeArea(VkOffset3D offset, VkExtent3D extent) noexcept -> VkRect2D {
  return {
   .offset = {        .x = offset.x,           .y = offset.y},
   .extent = {.width = extent.width, .height = extent.height},
  };
}

/// @returns The range of some layers with all aspects of the image
///
/// Depth and stencil of an image are always in the same layout, so both go through a transition
/// also if only one of them is used. Upstream leaves the other one out, which is invalid without
/// @c separateDepthStencilLayouts.
[[nodiscard]] inline auto barrierRange(const SwvkImage&                image,
                                       const VkImageSubresourceLayers& subresource) noexcept
  -> VkImageSubresourceRange {
  VkImageSubresourceRange result = vk::makeSubresourceRange(subresource);
  result.aspectMask              = image.formatInfo()->aspectMask;
  return result;
}

/// @returns The access of a draw to the layers it renders to
/// @param image The image
/// @param subresource Layers and aspects to write
/// @param layout Layout of the attachment
/// @param discard Whether nothing of the previous contents is needed
[[nodiscard]] inline auto makeTargetAccess(SwvkImage&                      image,
                                           const VkImageSubresourceLayers& subresource,
                                           VkImageLayout                   layout,
                                           bool discard) noexcept -> SwvkResourceAccess {
  VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  VkAccessFlags2        access = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  VkAccessFlags2        read   = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;

  if ((subresource.aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) == 0U) {
    stages = kDepthStages;
    access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    read   = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
  }

  if (!discard) {
    access |= read;
  }

  return {image, barrierRange(image, subresource), layout, stages, access, discard};
}

/// @brief Does not touch an aspect that an operation leaves alone
inline void preserveAspect(VkRenderingAttachmentInfo& attachment, bool separateAccess) noexcept {
  attachment.loadOp  = separateAccess ? VK_ATTACHMENT_LOAD_OP_NONE : VK_ATTACHMENT_LOAD_OP_LOAD;
  attachment.storeOp = separateAccess ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;
}

/// @brief The attachments for all aspects of one view
struct SwvkViewAttachments {
    /// Color or depth
    VkRenderingAttachmentInfo main;
    /// Only used if the view has stencil
    VkRenderingAttachmentInfo stencil;
};

/// @returns Attachments that are overwritten without loading what they had
[[nodiscard]] inline auto makeViewAttachments(SwvkImageView& view) -> SwvkViewAttachments {
  auto attachment =
    vk::makeStruct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
  attachment.imageView   = view.handle();
  attachment.imageLayout = view.getLayout();
  attachment.loadOp      = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attachment.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
  return {.main = attachment, .stencil = attachment};
}

/// @returns Attachments for a copy
/// @param view The view
/// @param aspects Aspects that the copy writes. Others are preserved.
/// @param clearStencil Whether stencil has to be zero at first, for writing it bit by bit
[[nodiscard]] inline auto makeCopyAttachments(SwvkImageView&     view,
                                              VkImageAspectFlags aspects,
                                              bool clearStencil) -> SwvkViewAttachments {
  SwvkViewAttachments result = makeViewAttachments(view);

  // Don't bother optimizing load/store ops for partial copies, as that should not happen in
  // practice.
  if ((aspects & VK_IMAGE_ASPECT_STENCIL_BIT) == 0U) {
    result.stencil.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    return result;
  }

  if (clearStencil) {
    result.stencil.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  }

  if ((aspects & VK_IMAGE_ASPECT_DEPTH_BIT) == 0U) {
    result.main.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  }

  return result;
}

/// @brief The helpers that take a context
struct SwvkContext::SharedHelpers {
    /// @brief Begins a debug label if they are enabled
    /// @param context The context
    /// @param color Color of the label
    /// @param operation What is done
    /// @param names Debug names of the resources, which may be null
    /// @param cmdBuffer The command buffer
    static void beginLabel(const SwvkContext&                  context,
                           uint32t                             color,
                           const char*                         operation,
                           dakt::initializer_list<const char*> names,
                           SwvkCmdBuffer cmdBuffer = SwvkCmdBuffer::kExecBuffer) {
      if (!context.m_features.test(SwvkContextFeature::kDebugUtils)) [[likely]] {
        return;
      }

      dakt::string text        = str::format(operation, " (");
      const char*  szSeparator = "";

      for (const char* szName : names) {
        text        += str::format(szSeparator, labelName(szName));
        szSeparator  = ", ";
      }

      text += ")";
      context.m_cmd->cmdBeginDebugUtilsLabel(cmdBuffer, vk::makeLabel(color, text.c_str()));
    }

    /// @brief Ends a debug label if they are enabled
    static void endLabel(const SwvkContext& context,
                         SwvkCmdBuffer      cmdBuffer = SwvkCmdBuffer::kExecBuffer) {
      if (context.m_features.test(SwvkContextFeature::kDebugUtils)) [[unlikely]] {
        context.m_cmd->cmdEndDebugUtilsLabel(cmdBuffer);
      }
    }

    /// @returns Whether an access to one of depth and stencil leaves the other one alone
    [[nodiscard]] static auto hasSeparateAccess(const SwvkContext& context) noexcept -> bool {
      return context.m_device->properties().khrMaintenance7.separateDepthStencilAttachmentAccess
             != VK_FALSE;
    }

    /// @brief Sets the viewport and the scissor rectangle
    static void setArea(const SwvkContext& context, const VkRect2D& area) {
      const VkViewport Viewport = {
       .x        = static_cast<float>(area.offset.x),
       .y        = static_cast<float>(area.offset.y),
       .width    = static_cast<float>(area.extent.width),
       .height   = static_cast<float>(area.extent.height),
       .minDepth = 0.0F,
       .maxDepth = 1.0F,
      };

      context.m_cmd->cmdSetViewport(dakt::span(&Viewport, 1U));
      context.m_cmd->cmdSetScissor(dakt::span(&area, 1U));
    }

    /// @brief Begins a render pass with all aspects of a view, outside of the context's own passes
    /// @param context The context
    /// @param view The view
    /// @param area Render area, viewport and scissor rectangle
    /// @param layerCount Number of layers
    /// @param attachments Attachments of the view
    static void beginRendering(const SwvkContext&         context,
                               const SwvkImageView&       view,
                               const VkRect2D&            area,
                               uint32t                    layerCount,
                               const SwvkViewAttachments& attachments) {
      auto renderingInfo       = vk::makeStruct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
      renderingInfo.renderArea = area;
      renderingInfo.layerCount = layerCount;

      const VkImageAspectFlags Aspects = view.formatInfo()->aspectMask;

      if ((Aspects & kDepthStencilAspects) == 0U) {
        renderingInfo.colorAttachmentCount = 1U;
        renderingInfo.pColorAttachments    = &attachments.main;
      }

      if ((Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
        renderingInfo.pDepthAttachment = &attachments.main;
      }

      if ((Aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
        renderingInfo.pStencilAttachment = &attachments.stencil;
      }

      context.m_cmd->cmdBeginRendering(SwvkCmdBuffer::kExecBuffer, renderingInfo);
      setArea(context, area);
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_CONTEXT_HELPERS_HXX
