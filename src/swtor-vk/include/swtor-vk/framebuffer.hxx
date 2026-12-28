/// @file framebuffer.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Render target sets, and what the pipeline and render pass need to know about them
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_FRAMEBUFFER_HXX
#define SWVK_SWTOR_VK_FRAMEBUFFER_HXX

#include <core/config>

#include <array>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Framebuffer size
///
/// Stores the width, height and number of layers of a framebuffer. This can be used in case a
/// framebuffer does not have any attachments.
struct SwvkFramebufferSize {
    uint32t            width  = 0U;
    uint32t            height = 0U;
    uint32t            layers = 0U;

    [[nodiscard]] auto operator==(const SwvkFramebufferSize& other) const noexcept
      -> bool = default;
};

/// @brief Framebuffer attachment
struct SwvkAttachment {
    Rc<SwvkImageView>  view;

    [[nodiscard]] auto operator==(const SwvkAttachment& other) const noexcept -> bool = default;
};

/// @brief Render targets
///
/// Stores all depth-stencil and color attachments attached to a framebuffer.
struct SwvkRenderTargets {
    SwvkAttachment                                    depth;
    dakt::array<SwvkAttachment, kMaxNumRenderTargets> color;

    /// @brief Checks whether both sets consist of the same view objects
    [[nodiscard]] auto operator==(const SwvkRenderTargets& other) const noexcept -> bool = default;
};

/// @brief Rendering info
///
/// Storage for the structures that begin a render pass. They point to each other once they are
/// filled in, so a copy still refers to the original.
struct SwvkRenderingInfo {
    dakt::array<VkRenderingAttachmentFlagsInfoKHR, kMaxNumRenderTargets> colorAttachmentFlags = {};
    dakt::array<VkAttachmentFeedbackLoopInfoEXT, kMaxNumRenderTargets>   colorFeedbackLoop    = {};
    dakt::array<VkRenderingAttachmentInfo, kMaxNumRenderTargets>         color                = {};
    VkAttachmentFeedbackLoopInfoEXT depthStencilFeedbackLoop                                  = {};
    VkRenderingAttachmentInfo       depth                                                     = {};
    VkRenderingAttachmentInfo       stencil                                                   = {};
    VkRenderingInfo                 rendering                                                 = {};
};

/// @brief Framebuffer info
///
/// Stores metadata about the current framebuffer, without actually creating a framebuffer object.
class SwvkFramebufferInfo {

  public:
    /// @brief A framebuffer without attachments and without a size
    SwvkFramebufferInfo() = default;

    /// @param renderTargets Render targets
    /// @param defaultSize Upper limit of the size, which is also the size if there are no
    ///                    attachments
    SwvkFramebufferInfo(SwvkRenderTargets renderTargets, const SwvkFramebufferSize& defaultSize);

    /// @brief Retrieves all attachments
    /// @returns Render targets
    [[nodiscard]] auto attachments() const noexcept -> const SwvkRenderTargets& {
      return m_render_targets;
    }

    /// @brief Framebuffer size
    /// @returns Framebuffer size
    [[nodiscard]] auto size() const noexcept -> SwvkFramebufferSize { return m_render_size; }

    /// @brief Framebuffer sample count
    /// @returns The sample count of the color and depth-stencil attachments, or 0 if there are no
    ///          attachments
    [[nodiscard]] auto getSampleCount() const noexcept -> VkSampleCountFlags {
      return m_sample_count;
    }

    /// @brief Depth-stencil target
    /// @returns Depth-stencil target
    [[nodiscard]] auto getDepthTarget() const noexcept -> const SwvkAttachment& {
      return m_render_targets.depth;
    }

    /// @brief Queries depth-stencil format
    /// @returns The depth-stencil format
    [[nodiscard]] auto getDepthFormat() const noexcept -> VkFormat {
      return getFormat(getDepthTarget());
    }

    /// @brief Color target
    /// @param id Target index
    /// @returns The color target
    [[nodiscard]] auto getColorTarget(uint32t id) const noexcept -> const SwvkAttachment& {
      return m_render_targets.color[id];
    }

    /// @brief Queries color format
    /// @param id Target index
    /// @returns The color target format
    [[nodiscard]] auto getColorFormat(uint32t id) const noexcept -> VkFormat {
      return getFormat(getColorTarget(id));
    }

    /// @brief Number of framebuffer attachments
    /// @returns Total attachment count
    [[nodiscard]] auto numAttachments() const noexcept -> uint32t { return m_attachment_count; }

    /// @brief Queries color attachment index of a given attachment
    /// @param id Framebuffer attachment ID, less than @ref numAttachments
    /// @returns The index, or -1 if the given attachment is the depth attachment
    [[nodiscard]] auto getColorAttachmentIndex(uint32t id) const noexcept -> int32t {
      return m_attachments[id];
    }

    /// @brief Retrieves attachment by index
    /// @param id Framebuffer attachment ID, less than @ref numAttachments
    /// @returns The framebuffer attachment
    [[nodiscard]] auto getAttachment(uint32t id) const noexcept -> const SwvkAttachment& {
      const int32t Index = getColorAttachmentIndex(id);
      return Index < 0 ? m_render_targets.depth : m_render_targets.color[static_cast<usize>(Index)];
    }

    /// @brief Finds attachment index by view
    ///
    /// Color attachments start at 0.
    /// @param view Image view, not null
    /// @returns Framebuffer attachment ID, or -1 if no attachment matches the view
    [[nodiscard]] auto findAttachment(const Rc<SwvkImageView>& view) const noexcept -> int32t;

    /// @brief Checks whether view and framebuffer sizes match
    ///
    /// Tests whether the size of the framebuffer is the same as the size of one of its views. This
    /// may be @c false when mixing attachments with mismatched dimensions.
    /// @param view Image view to test, not null
    /// @returns @c true if @p view has the same size as the framebuffer
    [[nodiscard]] auto isFullSize(const Rc<SwvkImageView>& view) const noexcept -> bool;

    /// @brief Checks whether an attachment is writable
    ///
    /// Needed for certain clear optimizations.
    /// @param attachmentIndex Attachment to check
    /// @param aspects Aspect mask to check
    /// @returns @c true if all aspects can be written for the given attachment
    [[nodiscard]] auto isWritable(uint32t attachmentIndex, VkImageAspectFlags aspects) const
      -> bool;

    /// @brief Generates render target state
    /// @returns Render target state info
    [[nodiscard]] auto getRtInfo() const -> SwvkRtInfo;

  private:
    SwvkRenderTargets   m_render_targets;
    SwvkFramebufferSize m_render_size;
    VkSampleCountFlags  m_sample_count                          = 0U;

    uint32t             m_attachment_count                      = 0U;
    /// Color target index by attachment ID, or -1 for the depth-stencil target
    dakt::array<int32t, kMaxNumRenderTargets + 1> m_attachments = {};

    [[nodiscard]] static auto getFormat(const SwvkAttachment& attachment) noexcept -> VkFormat {
      return attachment.view != nullptr ? attachment.view->info().format : VK_FORMAT_UNDEFINED;
    }

    void addAttachment(const SwvkAttachment& attachment, int32t colorIndex) noexcept;
};

/// @brief Attachment mask
///
/// Convenience class to track attachment access.
class SwvkAttachmentMask {

  public:
    [[nodiscard]] constexpr auto getColorAccess(uint32t index) const noexcept -> SwvkAccess {
      return getAccess(kColorRead << index, kColorWrite << index);
    }

    [[nodiscard]] constexpr auto getDepthAccess() const noexcept -> SwvkAccess {
      return getAccess(kDepthRead, kDepthWrite);
    }

    [[nodiscard]] constexpr auto getStencilAccess() const noexcept -> SwvkAccess {
      return getAccess(kStencilRead, kStencilWrite);
    }

    constexpr void trackColorRead(uint32t index) noexcept { m_mask |= kColorRead << index; }

    constexpr void trackColorWrite(uint32t index) noexcept { m_mask |= kColorWrite << index; }

    constexpr void trackDepthRead() noexcept { m_mask |= kDepthRead; }

    constexpr void trackDepthWrite() noexcept { m_mask |= kDepthWrite; }

    constexpr void trackStencilRead() noexcept { m_mask |= kStencilRead; }

    constexpr void trackStencilWrite() noexcept { m_mask |= kStencilWrite; }

    /// @brief Extends an access to one of depth and stencil to both
    constexpr void unifyDepthStencilAccess() noexcept {
      if ((m_mask & (kDepthRead | kStencilRead)) != 0U) {
        m_mask |= kDepthRead | kStencilRead;
      }

      if ((m_mask & (kDepthWrite | kStencilWrite)) != 0U) {
        m_mask |= kDepthWrite | kStencilWrite;
      }
    }

    /// @brief Adds the accesses of another mask
    constexpr void merge(const SwvkAttachmentMask& other) noexcept { m_mask |= other.m_mask; }

    constexpr void clear() noexcept { m_mask = 0U; }

  private:
    // One bit per color target, starting at these
    static constexpr uint32t     kColorRead    = 1U << 0U;
    static constexpr uint32t     kColorWrite   = 1U << 8U;
    static constexpr uint32t     kDepthRead    = 1U << 16U;
    static constexpr uint32t     kDepthWrite   = 1U << 17U;
    static constexpr uint32t     kStencilRead  = 1U << 18U;
    static constexpr uint32t     kStencilWrite = 1U << 19U;

    uint32t                      m_mask        = 0U;

    [[nodiscard]] constexpr auto getAccess(uint32t readBit, uint32t writeBit) const noexcept
      -> SwvkAccess {
      if ((m_mask & writeBit) != 0U) {
        return SwvkAccess::kWrite;
      }

      return (m_mask & readBit) != 0U ? SwvkAccess::kRead : SwvkAccess::kNone;
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_FRAMEBUFFER_HXX
