/// @file swapchain_blitter.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws a rendered image, the HUD and the cursor to a swap chain image
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_SWTOR_VK_SWAPCHAIN_BLITTER_HXX
#define SWVK_SWTOR_VK_SWAPCHAIN_BLITTER_HXX

#include <core/config>

#include <cstddef>
#include <span>
#include <unordered_map>

#include <hud/hud.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/sampler.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Gamma control point
struct SwvkGammaCp {
    uint16t r = 0U;
    uint16t g = 0U;
    uint16t b = 0U;
    uint16t a = 0U;
};

/// @brief Swap chain blitter pipeline key
///
/// Used to look up specific pipelines.
struct SwvkSwapchainPipelineKey {
    /// Input color space. If this does not match the output color space, the input will be
    /// converted to match the output.
    VkColorSpaceKHR srcSpace                     = VK_COLOR_SPACE_MAX_ENUM_KHR;
    /// Source image sample count. Used to determine the shader to use, and passed to it via a spec
    /// constant.
    VkSampleCountFlagBits srcSamples             = VK_SAMPLE_COUNT_FLAG_BITS_MAX_ENUM;
    /// Output color space.
    VkColorSpaceKHR dstSpace                     = VK_COLOR_SPACE_MAX_ENUM_KHR;
    /// Output image format. Used as pipeline state, but also to determine the sRGB-ness of the
    /// format.
    VkFormat dstFormat                           = VK_FORMAT_UNDEFINED;
    /// Whether the source image uses an sRGB format. Relevant for automatic color space
    /// conversion.
    bool srcIsSrgb                               = false;
    /// Whether the input and output dimensions differ.
    bool needsBlit                               = false;
    /// Whether a gamma curve is to be applied.
    bool needsGamma                              = false;
    /// Whether the HUD needs to be composited
    bool compositeHud                            = false;
    /// Whether the software cursor needs to be composited
    bool                         compositeCursor = false;

    [[nodiscard]] constexpr auto hash() const noexcept -> usize {
      SwvkHashState state;
      state.add(static_cast<uint32t>(srcSpace));
      state.add(static_cast<uint32t>(srcSamples));
      state.add(srcIsSrgb ? 1U : 0U);
      state.add(static_cast<uint32t>(dstSpace));
      state.add(static_cast<uint32t>(dstFormat));
      state.add(needsBlit ? 1U : 0U);
      state.add(needsGamma ? 1U : 0U);
      state.add(compositeHud ? 1U : 0U);
      state.add(compositeCursor ? 1U : 0U);
      return state.value();
    }

    constexpr auto operator==(const SwvkSwapchainPipelineKey&) const noexcept -> bool = default;

    [[nodiscard]] constexpr auto eq(const SwvkSwapchainPipelineKey& other) const noexcept -> bool {
      return *this == other;
    }
};

/// @brief Swap chain cursor pipeline key
struct SwvkCursorPipelineKey {
    /// Output color space.
    VkColorSpaceKHR dstSpace               = VK_COLOR_SPACE_MAX_ENUM_KHR;
    /// Output image format. Used as pipeline state, but also to determine the sRGB-ness of the
    /// format.
    VkFormat                     dstFormat = VK_FORMAT_UNDEFINED;

    [[nodiscard]] constexpr auto hash() const noexcept -> usize {
      SwvkHashState state;
      state.add(static_cast<uint32t>(dstSpace));
      state.add(static_cast<uint32t>(dstFormat));
      return state.value();
    }

    [[nodiscard]] constexpr auto eq(const SwvkCursorPipelineKey& other) const noexcept -> bool {
      return dstSpace == other.dstSpace && dstFormat == other.dstFormat;
    }
};

/// @brief Swap chain blitter
///
/// Provides common rendering code for blitting rendered images to a swap chain image. All methods
/// are thread-safe. The GPU must be done with everything that was recorded before the object is
/// destroyed.
class SwvkSwapchainBlitter : public RcObject {

  public:
    explicit SwvkSwapchainBlitter(Rc<SwvkDevice> device);

    ~SwvkSwapchainBlitter();

    SwvkSwapchainBlitter(const SwvkSwapchainBlitter&)                    = delete;
    SwvkSwapchainBlitter(SwvkSwapchainBlitter&&)                         = delete;
    auto operator=(const SwvkSwapchainBlitter&) -> SwvkSwapchainBlitter& = delete;
    auto operator=(SwvkSwapchainBlitter&&) -> SwvkSwapchainBlitter&      = delete;

    /// @brief Records presentation commands
    ///
    /// Blits the source image onto the swap chain image, resolving it if necessary, and adds HUD
    /// and cursor. The source image has to be in its regular layout, which is where
    /// @c SwvkContext::beginExternalRendering leaves it. The previous contents of the destination
    /// are lost, and it is in its regular layout afterwards.
    /// @param cmd Command list
    /// @param hud The HUD, may be null
    /// @param clearColor Background color, for the area around the destination rectangle
    /// @param dstView Swap chain image view
    /// @param dstRect Destination rectangle. Without an area, it is the whole image.
    /// @param srcView Image to present
    /// @param srcRect Source rectangle to present. Without an area, it is the whole image.
    /// @throws SwvkError if a pipeline or resource cannot be created
    void present(const Rc<SwvkCommandList>& cmd,
                 const Rc<hud::Hud>&        hud,
                 const VkClearColorValue&   clearColor,
                 const Rc<SwvkImageView>&   dstView,
                 VkRect2D                   dstRect,
                 const Rc<SwvkImageView>&   srcView,
                 VkRect2D                   srcRect);

    /// @brief Sets gamma ramp
    ///
    /// Only used for images in the regular sRGB color space.
    /// @param controlPoints Control points that are spread evenly over the range of sRGB values.
    ///        Without any, no gamma ramp is applied.
    void setGammaRamp(dakt::span<const SwvkGammaCp> controlPoints);

    /// @brief Sets software cursor texture
    ///
    /// The cursor image is assumed to be in sRGB color space.
    /// @param extent Texture size, in pixels
    /// @param format Texture format
    /// @param data Texture data, tightly packed according to the format. If there is less than the
    ///        texture needs, there is no cursor.
    void setCursorTexture(VkExtent2D extent, VkFormat format, dakt::span<const dakt::byte> data);

    /// @brief Sets cursor position
    ///
    /// If the size does not match the texture size, the cursor will be rendered with a linear
    /// filter.
    /// @param rect Cursor rectangle, in pixels of the swap chain image
    void setCursorPos(VkRect2D rect);

  private:
    Rc<SwvkDevice> m_device;

    Mutex          m_mutex;

    /// Data that still has to be uploaded
    Rc<SwvkBuffer>    m_gamma_buffer;
    Rc<SwvkImage>     m_gamma_image;
    Rc<SwvkImageView> m_gamma_view;
    uint32t           m_gamma_cp_count = 0U;

    /// Data that still has to be uploaded
    Rc<SwvkBuffer>            m_cursor_buffer;
    Rc<SwvkImage>             m_cursor_image;
    Rc<SwvkImageView>         m_cursor_view;
    VkRect2D                  m_cursor_rect = {};

    Rc<SwvkSampler>           m_sampler_gamma;
    Rc<SwvkSampler>           m_sampler_cursor_linear;
    Rc<SwvkSampler>           m_sampler_cursor_nearest;

    Rc<SwvkImage>             m_hud_image;
    Rc<SwvkImageView>         m_hud_target;
    Rc<SwvkImageView>         m_hud_view;

    const SwvkPipelineLayout* m_blit_layout   = nullptr;
    const SwvkPipelineLayout* m_cursor_layout = nullptr;

    dakt::unordered_map<SwvkSwapchainPipelineKey, VkPipeline, SwvkHash, SwvkEq> m_pipelines;
    dakt::unordered_map<SwvkCursorPipelineKey, VkPipeline, SwvkHash, SwvkEq>    m_cursor_pipelines;

    void performDraw(const Rc<SwvkCommandList>& cmd,
                     const Rc<SwvkImageView>&   dstView,
                     VkRect2D                   dstRect,
                     const Rc<SwvkImageView>&   srcView,
                     VkRect2D                   srcRect,
                     bool                       composite);

    void renderHudImage(const Rc<SwvkCommandList>& cmd, const Rc<hud::Hud>& hud, VkExtent3D extent);

    void createHudImage(VkExtent3D extent);

    void destroyHudImage() noexcept;

    void renderCursor(const Rc<SwvkCommandList>& cmd, const Rc<SwvkImageView>& dstView);

    void uploadGammaImage(const Rc<SwvkCommandList>& cmd);

    void uploadCursorImage(const Rc<SwvkCommandList>& cmd);

    [[nodiscard]] auto createUploadBuffer(dakt::span<const dakt::byte> data) const
      -> Rc<SwvkBuffer>;

    void createSamplers();

    /// @returns The sampler to use for the cursor at its current size
    [[nodiscard]] auto getCursorSampler() const noexcept -> const Rc<SwvkSampler>&;

    [[nodiscard]] auto createBlitPipelineLayout() const -> const SwvkPipelineLayout*;

    [[nodiscard]] auto createCursorPipelineLayout() const -> const SwvkPipelineLayout*;

    [[nodiscard]] auto createBlitPipeline(const SwvkSwapchainPipelineKey& key) const -> VkPipeline;

    [[nodiscard]] auto getBlitPipeline(const SwvkSwapchainPipelineKey& key) -> VkPipeline;

    [[nodiscard]] auto createCursorPipeline(const SwvkCursorPipelineKey& key) const -> VkPipeline;

    [[nodiscard]] auto getCursorPipeline(const SwvkCursorPipelineKey& key) -> VkPipeline;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_SWAPCHAIN_BLITTER_HXX
