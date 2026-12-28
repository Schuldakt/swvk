/// @file meta_mipgen.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Views and compute pipelines for mip map generation
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_META_MIPGEN_HXX
#define SWVK_SWTOR_VK_META_MIPGEN_HXX

#include <core/config>

#include <unordered_map>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <util/small_vector.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Image views for mip map generation
///
/// Stores a pair of views for each mip level that is generated from the one above it. This must be
/// created per image view.
class SwvkMetaMipGenViews {

  public:
    /// @param view The view whose top level the others are generated from. Has to have at least one
    ///             mip level.
    /// @param bindPoint Whether the levels are written as render targets or as storage images
    SwvkMetaMipGenViews(Rc<SwvkImageView> view, VkPipelineBindPoint bindPoint);

    /// @brief Source image view type
    ///
    /// Use this to figure out which type the resource descriptor needs to have.
    /// @returns Source image view type
    [[nodiscard]] auto getSrcViewType() const noexcept -> VkImageViewType {
      return m_src_view_type;
    }

    /// @brief Render pass count
    /// @returns Number of mip levels to generate
    [[nodiscard]] auto getPassCount() const noexcept -> uint32t {
      return static_cast<uint32t>(m_passes.size());
    }

    /// @brief Source image view
    /// @param pass Render pass index
    /// @returns Source image view for the given pass
    [[nodiscard]] auto getSrcView(uint32t pass) const noexcept -> const Rc<SwvkImageView>& {
      return m_passes[pass].src;
    }

    /// @brief Destination image view
    /// @param pass Render pass index
    /// @returns Destination image view for the given pass
    [[nodiscard]] auto getDstView(uint32t pass) const noexcept -> const Rc<SwvkImageView>& {
      return m_passes[pass].dst;
    }

    /// @brief Framebuffer size for a given pass
    /// @param pass Render pass index
    /// @returns Width, height, and layer count of the framebuffer for the given pass. The depth of
    ///          3D images is their layer count.
    [[nodiscard]] auto computePassExtent(uint32t pass) const noexcept -> VkExtent3D;

  private:
    struct PassViews {
        Rc<SwvkImageView> src;
        Rc<SwvkImageView> dst;
    };

    static constexpr usize                  kEmbeddedPasses = 16U;

    Rc<SwvkImageView>                       m_view;
    VkImageViewType                         m_src_view_type = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
    SmallVector<PassViews, kEmbeddedPasses> m_passes;

    [[nodiscard]] auto createViews(uint32t pass, VkPipelineBindPoint bindPoint) const -> PassViews;
};

/// @brief Push data layout for mip gen pass
struct SwvkMetaMipGenPushConstants {
    /// Address of one zeroed @c uint32t per layer
    VkDeviceAddress atomicCounterVa = 0U;
    /// Index of a linear sampler in the sampler heap
    uint32t samplerIndex            = 0U;
    /// Number of mip levels to generate, up to twice @ref SwvkMetaMipGenObjects::kMipCount
    uint32t mipCount                = 0U;
};

/// @brief Mip gen pipeline info
///
/// Binding 0 is the sampled source level. Binding 1 is an array of storage images for the levels to
/// generate, twice @c mipsPerStep, of which unused ones must be null descriptors.
struct SwvkMetaMipGenPipeline {
    const SwvkPipelineLayout* layout      = nullptr;
    VkPipeline                pipeline    = VK_NULL_HANDLE;
    uint32t                   mipsPerStep = 0U;
};

/// @brief Mip gen pipeline objects
class SwvkMetaMipGenObjects {

  public:
    /// Number of mip levels that one workgroup generates
    static constexpr uint32t kMipCount = 6U;

    explicit SwvkMetaMipGenObjects(SwvkDevice* device);

    ~SwvkMetaMipGenObjects();

    SwvkMetaMipGenObjects(const SwvkMetaMipGenObjects&)                    = delete;
    SwvkMetaMipGenObjects(SwvkMetaMipGenObjects&&)                         = delete;
    auto operator=(const SwvkMetaMipGenObjects&) -> SwvkMetaMipGenObjects& = delete;
    auto operator=(SwvkMetaMipGenObjects&&) -> SwvkMetaMipGenObjects&      = delete;

    /// @brief Checks format-specific support
    ///
    /// Thread-safe.
    /// @param viewFormat Format to query
    /// @returns @c true if compute mip-gen can and should be used for the given format on the given
    ///          device
    [[nodiscard]] auto checkFormatSupport(VkFormat viewFormat) -> bool;

    /// @brief Queries pipeline and properties of that pipeline
    ///
    /// Must only be called for supported formats. Thread-safe. The pipeline belongs to this object.
    /// @param viewFormat Format to create the pipeline for
    /// @returns Pipeline properties
    /// @throws SwvkError if the pipeline cannot be created
    [[nodiscard]] auto getPipeline(VkFormat viewFormat) -> SwvkMetaMipGenPipeline;

  private:
    SwvkDevice*                                           m_device = nullptr;
    const SwvkPipelineLayout*                             m_layout = nullptr;

    Mutex                                                 m_mutex;
    dakt::unordered_map<VkFormat, bool>                   m_format_support;
    dakt::unordered_map<VkFormat, SwvkMetaMipGenPipeline> m_pipelines;

    [[nodiscard]] auto createPipeline(VkFormat format) const -> SwvkMetaMipGenPipeline;

    [[nodiscard]] auto queryFormatSupport(VkFormat viewFormat) const -> bool;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_META_MIPGEN_HXX
