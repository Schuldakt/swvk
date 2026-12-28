/// @file meta_clear.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compute pipelines that clear storage images
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_META_CLEAR_HXX
#define SWVK_SWTOR_VK_META_CLEAR_HXX

#include <core/config>

#include <unordered_map>

#include <swtor-vk/hash.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Clear pipeline info
///
/// Used to clear images that cannot be rendered to, or not in the format of the view. The only
/// binding is the storage image view, for the compute stage.
struct SwvkMetaClear {
    /// @brief Shader arguments for clear pipeline
    struct Args {
        VkClearColorValue clearValue = {};
        VkOffset3D        offset     = {};
        VkExtent3D        extent     = {};
    };

    /// @brief Look-up info for clear pipeline
    struct Key {
        /// View type. Cube maps have to be cleared through an array view.
        VkImageViewType              viewType = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        VkFormat                     format   = VK_FORMAT_UNDEFINED;

        [[nodiscard]] constexpr auto eq(const Key& other) const noexcept -> bool {
          return viewType == other.viewType && format == other.format;
        }

        [[nodiscard]] constexpr auto hash() const noexcept -> usize {
          SwvkHashState state;
          state.add(static_cast<uint32t>(viewType));
          state.add(static_cast<uint32t>(format));
          return state.value();
        }
    };

    const SwvkPipelineLayout* layout   = nullptr;
    VkPipeline                pipeline = VK_NULL_HANDLE;
    /// The number of workgroups is the extent divided by this. For array views, the third
    /// component of it is the number of layers.
    VkExtent3D workgroupSize           = {};
};

/// @brief Clear shaders and related objects
///
/// Creates the shaders, pipeline layouts, and compute pipelines that are going to be used for
/// clear operations.
class SwvkMetaClearObjects {

  public:
    explicit SwvkMetaClearObjects(SwvkDevice* device);

    ~SwvkMetaClearObjects();

    SwvkMetaClearObjects(const SwvkMetaClearObjects&)                    = delete;
    SwvkMetaClearObjects(SwvkMetaClearObjects&&)                         = delete;
    auto operator=(const SwvkMetaClearObjects&) -> SwvkMetaClearObjects& = delete;
    auto operator=(SwvkMetaClearObjects&&) -> SwvkMetaClearObjects&      = delete;

    /// @brief Creates or retrieves clear pipeline
    ///
    /// Thread-safe. The pipeline belongs to this object.
    /// @param key Required pipeline properties
    /// @returns Pipeline and layout
    /// @throws SwvkError if the pipeline cannot be created
    [[nodiscard]] auto getPipeline(const SwvkMetaClear::Key& key) -> SwvkMetaClear;

  private:
    SwvkDevice*                                                              m_device = nullptr;

    Mutex                                                                    m_mutex;
    dakt::unordered_map<SwvkMetaClear::Key, SwvkMetaClear, SwvkHash, SwvkEq> m_pipelines;

    [[nodiscard]] auto createPipeline(const SwvkMetaClear::Key& key) const -> SwvkMetaClear;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_META_CLEAR_HXX
