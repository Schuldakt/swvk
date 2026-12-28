/// @file implicit_resolve.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Resolves multisampled images that a shader samples as if they were not
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_IMPLICIT_RESOLVE_HXX
#define SWVK_SWTOR_VK_IMPLICIT_RESOLVE_HXX

#include <core/config>

#include <vector>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/image.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief A multisampled view and the view that replaces it
struct SwvkImplicitResolveView {
    Rc<SwvkImageView> inputView;
    Rc<SwvkImageView> resolveView;
    /// Whether the resolve image is up to date, or will be after the pending resolves
    bool resolveDone = false;
};

/// @brief Parameters of a resolve operation
struct SwvkImplicitResolveOp {
    Rc<SwvkImage>  inputImage;
    Rc<SwvkImage>  resolveImage;
    VkImageResolve resolveRegion = {};
    VkFormat       resolveFormat = VK_FORMAT_UNDEFINED;
};

/// @brief Implicit resolve tracker
///
/// Keeps a resolve image for each multisampled view that is bound where the shader expects an image
/// without multisampling, and lists the resolves that bring these images up to date.
class SwvkImplicitResolveTracker {

  public:
    explicit SwvkImplicitResolveTracker(Rc<SwvkDevice> device) noexcept;

    ~SwvkImplicitResolveTracker();

    SwvkImplicitResolveTracker(const SwvkImplicitResolveTracker&)                    = delete;
    SwvkImplicitResolveTracker(SwvkImplicitResolveTracker&&)                         = delete;
    auto operator=(const SwvkImplicitResolveTracker&) -> SwvkImplicitResolveTracker& = delete;
    auto operator=(SwvkImplicitResolveTracker&&) -> SwvkImplicitResolveTracker&      = delete;

    /// @brief Checks whether there are pending resolves
    /// @returns @c true if there are any resolves that must be executed prior to submitting the
    ///          current draw
    [[nodiscard]] auto hasPendingResolves() const noexcept -> bool {
      return !m_resolve_ops.empty();
    }

    /// @brief Retrieves resolve image view for a given input view
    ///
    /// Adds a resolve operation if the resolve image is not up to date. The caller has to track the
    /// returned image with @p trackingId, or a later call may drop it from the cache.
    /// @param view Multisampled view bound to the context
    /// @param trackingId Current context command list ID
    /// @returns Non-multisampled view to replace the bound view with
    /// @throws SwvkError if the resolve image cannot be created
    [[nodiscard]] auto getResolveView(SwvkImageView& view, uint64t trackingId) -> Rc<SwvkImageView>;

    /// @brief Extracts a resolve operation to execute
    /// @param resolve Extracted resolve parameters. Reset if there is none.
    /// @returns @c true if a resolve was extracted, @c false if all resolves have already been
    ///          processed
    [[nodiscard]] auto extractResolve(SwvkImplicitResolveOp& resolve) -> bool;

    /// @brief Invalidates resolve cache for a given set of image subresources
    ///
    /// Must be called any time the given set of subresources of this resource is written, so that
    /// the corresponding resolve image can get updated the next time it is read. Must not be called
    /// for any subresource that is only being read, since that may cause problems with read-only
    /// depth-stencil access.
    /// @param image The multisampled image
    /// @param subresources Image subresources written
    void invalidate(const SwvkImage& image, const VkImageSubresourceRange& subresources) noexcept;

    /// @brief Cleans up resolve image cache
    ///
    /// Destroys resolve images that have not been used in a while in order to reduce memory wasted
    /// on unused images.
    /// @param trackingId Current context command list ID
    void cleanup(uint64t trackingId);

  private:
    Rc<SwvkDevice>                        m_device;

    dakt::vector<SwvkImplicitResolveView> m_resolve_views;
    dakt::vector<SwvkImplicitResolveOp>   m_resolve_ops;

    void                                  addResolveOp(SwvkImplicitResolveView& view);

    /// @brief Creates an image for the array layers that @p view covers
    [[nodiscard]] auto createResolveImage(const SwvkImageView& view) const -> Rc<SwvkImage>;

    /// @param allocationSize Size of a resolve image that is about to be added
    /// @param trackingId Current context command list ID
    void cleanup(VkDeviceSize allocationSize, uint64t trackingId);
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_IMPLICIT_RESOLVE_HXX
