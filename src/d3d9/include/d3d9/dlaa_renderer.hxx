/// @file dlaa_renderer.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Replaces the picture of the scene with the one that DLAA makes of it
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_D3D9_DLAA_RENDERER_HXX
#define SWVK_D3D9_DLAA_RENDERER_HXX

#include <core/config>

#include <atomic>
#include <memory>
#include <optional>
#include <string>

#include <d3d9/dlaa_jitter.hxx>
#include <d3d9/dlaa_pass.hxx>
#include <d3d9/options.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/motion_vectors.hxx>
#include <swtor-vk/ngx.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <swtor-vk/object_motion.hxx>
#include <swtor-vk/options.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief One frame for @ref DlaaRenderer::draw
struct DlaaRenderArgs {
    SwvkMotionVectorInfo motion;
    /// What has moved on its own
    SwvkObjectMotionInfo objects;
    /// What the picture was moved by
    DlaaOffset jitter;
    /// Whether to forget the frames before
    bool reset = false;
    /// Start of the names of files for the images, empty for none
    dakt::string dumpPath;
};

/// @brief Motion vectors, NVIDIA's runtime, and the way back into the image of the game
///
/// Belongs to the CS thread, which has to call everything that has no other thread in its
/// description.
class DlaaRenderer {

  public:
    /// @brief Does not call NVIDIA's runtime
    /// @param api The runtime, or what a test has instead. Null in a build without it.
    DlaaRenderer(const Rc<SwvkDevice>&        device,
                 const D3D9Options&           options,
                 dakt::unique_ptr<SwvkNgxApi> api);

    /// @brief Starts the runtime, which takes more than a second
    ///
    /// Without @c d3d9.dlaaEvaluate, there is nothing to start. The reason of a failure is in the
    /// log.
    /// @returns Whether there can be DLAA in this session
    [[nodiscard]] auto start() -> bool;

    /// @brief Gets ready for pictures of a size, also after a failure
    ///
    /// Keeps everything if size and model are the same. Otherwise, it may wait for the GPU.
    /// @param preset The model. If the runtime cannot have it, K is tried in its place.
    /// @returns The model that @ref draw works with, or nothing if it does not. The reason of a
    ///          failure is in the log.
    [[nodiscard]] auto configure(SwvkContext& context, VkExtent2D extent, SwvkNgxPreset preset)
      -> dakt::optional<SwvkNgxPreset>;

    /// @brief Frees the memory of the runtime and all images, until the next @ref configure
    ///
    /// The runtime itself stays, since a start of it takes more than a second.
    void release(SwvkContext& context);

    /// @brief Replaces the color of a picture, and keeps its alpha
    ///
    /// Leaves it as it is after a failure, see @ref hasFailed.
    /// @param color The scene, with the size of @ref configure and one sample
    /// @param depth Its depth, likewise
    void draw(SwvkContext&          context,
              const Rc<SwvkImage>&  color,
              const Rc<SwvkImage>&  depth,
              const DlaaRenderArgs& args);

    /// @brief Ends the runtime. All commands have to be submitted, and nothing works after it.
    void stop();

    /// @returns Whether the runtime has failed since the last @ref configure. For any thread.
    [[nodiscard]] auto hasFailed() const noexcept -> bool { return m_has_failed.load(); }

  private:
    Rc<SwvkDevice> m_device;
    /// Null if it is not to be used
    Rc<SwvkNgx>   m_ngx;
    DlaaPass      m_compose;
    bool          m_shows_motion;

    VkExtent2D    m_extent = {};
    Rc<SwvkImage> m_motion;
    /// Only with the runtime
    Rc<SwvkImage>      m_output;
    dakt::atomic<bool> m_has_failed = {false};

    [[nodiscard]] auto createImage(SwvkContext&      context,
                                   VkFormat          format,
                                   VkImageUsageFlags attachmentUsage,
                                   const char*       name) const -> Rc<SwvkImage>;

    /// @returns The model of the feature that exists now, or nothing if there is none
    [[nodiscard]] auto createFeature(SwvkContext& context, VkExtent2D extent, SwvkNgxPreset preset)
      -> dakt::optional<SwvkNgxPreset>;

    [[nodiscard]] auto createImages(SwvkContext& context, VkExtent2D extent) -> bool;

    /// @returns Whether there is a new picture
    [[nodiscard]] auto evaluate(SwvkContext&          context,
                                const Rc<SwvkImage>&  color,
                                const Rc<SwvkImage>&  depth,
                                const DlaaRenderArgs& args) -> bool;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DLAA_RENDERER_HXX
