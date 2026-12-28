/// @file hud_renderer.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws the text of the HUD
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_HUD_HUD_RENDERER_HXX
#define SWVK_HUD_HUD_RENDERER_HXX

#include <core/config>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/sampler.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

namespace hud {

/// @brief HUD options
struct HudOptions {
    float scale   = 1.0F;
    float opacity = 1.0F;
};

/// @brief HUD coordinates
///
/// Coordinates relative to the top-left corner of the swap chain image, in pixels before scaling.
/// Negative ones are relative to the opposite edge.
struct HudPos {
    int32t         x                                                = 0;
    int32t         y                                                = 0;

    constexpr auto operator==(const HudPos&) const noexcept -> bool = default;
};

/// @brief Draw parameters for text, as the vertex shader reads them
struct HudTextDrawInfo {
    /// Index of the first character
    uint32t textOffset                                                       = 0U;
    uint16t textLength                                                       = 0U;
    uint16t fontSize                                                         = 0U;
    int16t  posX                                                             = 0;
    int16t  posY                                                             = 0;
    /// One byte each for red, green, blue and alpha, starting with the lowest
    uint32t        color                                                     = 0U;

    constexpr auto operator==(const HudTextDrawInfo&) const noexcept -> bool = default;
};

/// @brief Shader arguments that all pipelines of the HUD begin with
struct HudPushConstants {
    VkExtent2D surfaceSize = {};
    float      opacity     = 0.0F;
    float      scale       = 0.0F;
    uint32t    sampler     = 0U;
};

/// @brief Pipeline key
struct HudPipelineKey {
    VkFormat                     format     = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR              colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;

    [[nodiscard]] constexpr auto hash() const noexcept -> usize {
      SwvkHashState state;
      state.add(static_cast<uint32t>(format));
      state.add(static_cast<uint32t>(colorSpace));
      return state.value();
    }

    [[nodiscard]] constexpr auto eq(const HudPipelineKey& other) const noexcept -> bool {
      return format == other.format && colorSpace == other.colorSpace;
    }
};

/// @brief Specialization constants of the fragment shaders
struct HudSpecConstants {
    VkColorSpaceKHR dstSpace  = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkBool32        dstIsSrgb = VK_FALSE;
};

/// @brief Where the parts of the text buffer are, in bytes
///
/// The characters come first, then the @ref HudTextDrawInfo and the indirect draw parameters of
/// each text. Every part takes up whole cache lines, so that they can be written without reading.
struct HudTextBufferLayout {
    usize textSize                                                               = 0U;
    usize drawInfoOffset                                                         = 0U;
    usize drawInfoSize                                                           = 0U;
    usize drawArgsOffset                                                         = 0U;
    usize drawArgsSize                                                           = 0U;
    /// Rounded up a lot, so that the buffer is not created again for every other character
    usize          totalSize                                                     = 0U;

    constexpr auto operator==(const HudTextBufferLayout&) const noexcept -> bool = default;
};

// The shaders read these structures
static_assert(sizeof(HudTextDrawInfo) == 4U * sizeof(uint32t));
static_assert(sizeof(HudPushConstants) == (4U * sizeof(uint32t)) + sizeof(uint32t));
static_assert(dakt::is_trivially_copyable_v<HudTextDrawInfo>);

/// Alignment of the parts of a buffer of the HUD that are bound on their own
inline constexpr usize kHudBufferAlignment       = 256U;
/// Alignment of the size of buffers whose size depends on what is shown
inline constexpr usize   kHudBufferSizeAlignment = 2'048U;

inline constexpr uint32t kHudWhite               = 0xFFFFFFFFU;
/// The font size of most items
inline constexpr uint32t kHudTextSize            = 16U;

/// @returns The blend state for shaders that multiply the color with the alpha value themselves
[[nodiscard]] auto makePremultipliedBlendState() noexcept -> VkPipelineColorBlendAttachmentState;

/// @returns Input assembly state for shaders that draw a rectangle with four vertices
[[nodiscard]] auto makeTriangleStripState() noexcept -> VkPipelineInputAssemblyStateCreateInfo;

/// @brief Makes a buffer ready to be written by the host while the GPU may still read it
/// @param device The device
/// @param cmd Command list that keeps the old memory alive
/// @param buffer The buffer. Created if it is null or too small, otherwise it gets new memory.
/// @param createInfo Properties, with the size that is needed
/// @returns @c false if there is no memory. The buffer must not be written then.
[[nodiscard]] auto discardHudBuffer(SwvkDevice&                 device,
                                    const Rc<SwvkCommandList>&  cmd,
                                    Rc<SwvkBuffer>&             buffer,
                                    const SwvkBufferCreateInfo& createInfo) -> bool;

/// @brief Writes a part of a mapped buffer and fills up the rest of that part with zeros
/// @param buffer The buffer
/// @param offset Where the part begins
/// @param size Size of the part
/// @param data Data to write, at most @p size bytes
void writeHudBuffer(const SwvkBuffer&            buffer,
                    usize                        offset,
                    usize                        size,
                    dakt::span<const dakt::byte> data);

/// @brief Text renderer for the HUD
///
/// Collects the text of a frame and draws all of it at once. Only one thread may use it. The GPU
/// must be done with all of its pipelines before it is destroyed.
class HudRenderer {

  public:
    explicit HudRenderer(Rc<SwvkDevice> device);

    ~HudRenderer();

    HudRenderer(const HudRenderer&)                    = delete;
    HudRenderer(HudRenderer&&)                         = delete;
    auto operator=(const HudRenderer&) -> HudRenderer& = delete;
    auto operator=(HudRenderer&&) -> HudRenderer&      = delete;

    /// @brief Prepares drawing, inside of a render pass
    /// @param cmd Command list
    /// @param dstView The render target
    /// @param options HUD options
    void beginFrame(const Rc<SwvkCommandList>& cmd,
                    const Rc<SwvkImageView>&   dstView,
                    const HudOptions&          options);

    /// @brief Ends what @ref beginFrame began
    void endFrame(const Rc<SwvkCommandList>& cmd);

    /// @brief Adds text to the current frame
    /// @param size Font size
    /// @param pos Left end of the baseline
    /// @param color Color, see @ref HudTextDrawInfo
    /// @param text The text, in ASCII. Nothing is drawn for other characters.
    void drawText(uint32t size, HudPos pos, uint32t color, dakt::string_view text);

    /// @brief Adds a colored label and a white value next to it, both in the regular size
    /// @param pos Left end of the baseline
    /// @param color Color of the label
    /// @param label The label
    /// @param valueOffset Distance between the left ends of label and value
    /// @param value The value
    void drawValue(HudPos            pos,
                   uint32t           color,
                   dakt::string_view label,
                   int32t            valueOffset,
                   dakt::string_view value);

    /// @brief Draws text whose characters and parameters are in buffers
    /// @param cmd Command list
    /// @param key Properties of the render target
    /// @param drawArgs Indirect draw parameters
    /// @param drawInfos Text draw parameters
    /// @param textView View of the characters
    /// @param drawCount Number of texts
    void drawTextIndirect(const Rc<SwvkCommandList>&    cmd,
                          const HudPipelineKey&         key,
                          const SwvkResourceBufferInfo& drawArgs,
                          const SwvkResourceBufferInfo& drawInfos,
                          const Rc<SwvkBufferView>&     textView,
                          uint32t                       drawCount);

    /// @brief Draws the text that was added, and forgets it
    void flushDraws(const Rc<SwvkCommandList>& cmd, const Rc<SwvkImageView>& dstView);

    /// @returns The text that was added since the last flush
    [[nodiscard]] auto textDraws() const noexcept -> dakt::span<const HudTextDrawInfo> {
      return m_text_draws;
    }

    /// @returns The characters that @ref textDraws refers to
    [[nodiscard]] auto textData() const noexcept -> dakt::string_view { return m_text_data; }

    /// @returns The shader arguments of the current frame
    [[nodiscard]] auto getPushConstants() const noexcept -> const HudPushConstants& {
      return m_push_constants;
    }

    [[nodiscard]] static auto getPipelineKey(const Rc<SwvkImageView>& dstView) noexcept
      -> HudPipelineKey;

    [[nodiscard]] static auto getSpecConstants(const HudPipelineKey& key) noexcept
      -> HudSpecConstants;

    /// @returns Specialization info that points to @p constants
    [[nodiscard]] static auto getSpecInfo(const HudSpecConstants& constants) noexcept
      -> VkSpecializationInfo;

    /// @param textSize Number of characters
    /// @param drawCount Number of texts
    [[nodiscard]] static auto computeBufferLayout(usize textSize, usize drawCount) noexcept
      -> HudTextBufferLayout;

  private:
    Rc<SwvkDevice>                m_device;

    Rc<SwvkBuffer>                m_font_buffer;
    Rc<SwvkImage>                 m_font_texture;
    Rc<SwvkImageView>             m_font_texture_view;
    Rc<SwvkSampler>               m_font_sampler;

    Rc<SwvkBuffer>                m_text_buffer;
    Rc<SwvkBufferView>            m_text_buffer_view;

    dakt::vector<HudTextDrawInfo> m_text_draws;
    dakt::string                  m_text_data;

    const SwvkPipelineLayout*     m_text_pipeline_layout = nullptr;

    HudPushConstants              m_push_constants;

    dakt::unordered_map<HudPipelineKey, VkPipeline, SwvkHash, SwvkEq> m_text_pipelines;

    void                                                              createFontResources();

    void uploadFontResources(const Rc<SwvkCommandList>& cmd);

    /// @brief Writes text and draw parameters to the text buffer
    /// @returns @c false if there is no memory for it
    [[nodiscard]] auto uploadText(const Rc<SwvkCommandList>& cmd, const HudTextBufferLayout& layout)
      -> bool;

    [[nodiscard]] auto createPipelineLayout() const -> const SwvkPipelineLayout*;

    [[nodiscard]] auto createPipeline(const HudPipelineKey& key) const -> VkPipeline;

    [[nodiscard]] auto getPipeline(const HudPipelineKey& key) -> VkPipeline;
};

} // namespace hud

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_HUD_HUD_RENDERER_HXX
