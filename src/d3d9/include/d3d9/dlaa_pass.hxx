/// @file dlaa_pass.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief A compute shader that writes to the picture of the scene
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_D3D9_DLAA_PASS_HXX
#define SWVK_D3D9_DLAA_PASS_HXX

#include <core/config>

#include <cstddef>
#include <span>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @returns A view of a whole image in the general layout
[[nodiscard]] auto createDlaaImageView(SwvkImage& image, VkImageUsageFlagBits usage)
  -> Rc<SwvkImageView>;

/// @brief Makes sure that shaders can read an image, or write it with @c VK_IMAGE_USAGE_STORAGE_BIT
///
/// The game's images were not created for this. They keep their contents.
/// @returns @c false if that is not possible
[[nodiscard]] auto
prepareDlaaImage(SwvkContext& context, const Rc<SwvkImage>& image, VkImageUsageFlagBits usage)
  -> bool;

/// @brief The pipeline of a compute shader with groups of 8x8 pixels
///
/// Binding 0 is the storage image that it writes, and the others are images that it reads.
class DlaaPass {

  public:
    /// @param device The device
    /// @param code The shader, which has to stay
    /// @param sourceCount Number of images that it reads, at most @ref kMaxSources
    /// @param argsSize Size of its push constants in bytes
    DlaaPass(Rc<SwvkDevice>            device,
             dakt::span<const uint32t> code,
             uint32t                   sourceCount,
             uint32t                   argsSize) noexcept;

    /// @brief Destroys the pipeline. The GPU must not use it any more.
    ~DlaaPass();

    DlaaPass(const DlaaPass&)                    = delete;
    DlaaPass(DlaaPass&&)                         = delete;
    auto operator=(const DlaaPass&) -> DlaaPass& = delete;
    auto operator=(DlaaPass&&) -> DlaaPass&      = delete;

    /// @brief Creates the pipeline if there is none yet
    /// @returns @c false if the driver fails
    [[nodiscard]] auto prepare() -> bool;

    /// @brief Runs the shader once for each pixel of the target, on the CS thread
    ///
    /// Does nothing if an image cannot be used like this.
    /// @param target The image to write
    /// @param sources The images to read. The target can be one of them.
    /// @param args The push constants
    void run(SwvkContext&                    context,
             const Rc<SwvkImage>&            target,
             dakt::span<const Rc<SwvkImage>> sources,
             dakt::span<const dakt::byte>    args) const;

    static constexpr usize kMaxSources = 2U;

  private:
    Rc<SwvkDevice>            m_device;
    dakt::span<const uint32t> m_code;
    uint32t                   m_source_count = 0U;
    uint32t                   m_args_size    = 0U;
    const SwvkPipelineLayout* m_layout       = nullptr;
    VkPipeline                m_pipeline     = VK_NULL_HANDLE;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DLAA_PASS_HXX
