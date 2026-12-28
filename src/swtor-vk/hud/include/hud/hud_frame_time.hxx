/// @file hud_frame_time.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Graph of the time between frames on the GPU
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_HUD_HUD_FRAME_TIME_HXX
#define SWVK_HUD_HUD_FRAME_TIME_HXX

#include <core/config>

#include <unordered_map>

#include <hud/hud_item.hxx>
#include <hud/hud_renderer.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

namespace hud {

/// @brief HUD item to display the frame times
///
/// Writes a timestamp per frame and lets a compute shader work out the time between them, the
/// lowest and the highest one, and the text for these two. Nothing is read back, so the graph
/// belongs to the frame that it is drawn on. It is in the bottom left corner.
class HudFrameTimeItem : public HudItem {

  public:
    /// Number of frames in the graph, one pixel each. The shaders have the same constant.
    static constexpr uint32t kDataPointCount = 420U;

    /// @brief Where the parts of the GPU buffer are, in bytes
    struct BufferLayout {
        usize          timestampSize                                          = 0U;
        usize          drawInfoOffset                                         = 0U;
        usize          drawInfoSize                                           = 0U;
        usize          drawParamOffset                                        = 0U;
        usize          drawParamSize                                          = 0U;
        usize          textOffset                                             = 0U;
        usize          textSize                                               = 0U;
        usize          totalSize                                              = 0U;

        constexpr auto operator==(const BufferLayout&) const noexcept -> bool = default;
    };

    /// @throws SwvkError if the compute pipeline cannot be created
    explicit HudFrameTimeItem(Rc<SwvkDevice> device);

    ~HudFrameTimeItem() override;

    HudFrameTimeItem(const HudFrameTimeItem&)                                         = delete;
    HudFrameTimeItem(HudFrameTimeItem&&)                                              = delete;
    auto                      operator=(const HudFrameTimeItem&) -> HudFrameTimeItem& = delete;
    auto                      operator=(HudFrameTimeItem&&) -> HudFrameTimeItem&      = delete;

    [[nodiscard]] auto        render(const Rc<SwvkCommandList>& cmd,
                                     const HudPipelineKey&      key,
                                     HudRenderer&               renderer,
                                     HudPos                     position) -> HudPos override;

    [[nodiscard]] static auto computeBufferLayout() noexcept -> BufferLayout;

  private:
    Rc<SwvkDevice>            m_device;

    Rc<SwvkBuffer>            m_gpu_buffer;
    Rc<SwvkBufferView>        m_text_write_view;
    Rc<SwvkBufferView>        m_text_read_view;
    Rc<SwvkGpuQuery>          m_query;

    const SwvkPipelineLayout* m_compute_layout   = nullptr;
    const SwvkPipelineLayout* m_graphics_layout  = nullptr;

    VkPipeline                m_compute_pipeline = VK_NULL_HANDLE;
    dakt::unordered_map<HudPipelineKey, VkPipeline, SwvkHash, SwvkEq> m_graphics_pipelines;

    uint32t                                                           m_next_data_point = 0U;

    void createResources(const Rc<SwvkCommandList>& cmd);

    /// @brief Copies the current time on the GPU to the buffer
    void writeTimestamp(const Rc<SwvkCommandList>& cmd, uint32t dataPoint);

    /// @brief Has the shader update the statistics and the text
    /// @param cmd Command list
    /// @param dataPoint Index of the frame in the graph
    /// @param minPos Position of the lowest frame time
    /// @param maxPos Position of the highest frame time
    void               processFrameTimes(const Rc<SwvkCommandList>& cmd,
                                         uint32t                    dataPoint,
                                         HudPos                     minPos,
                                         HudPos                     maxPos);

    void               drawFrameTimeGraph(const Rc<SwvkCommandList>& cmd,
                                          const HudPipelineKey&      key,
                                          const HudRenderer&         renderer,
                                          uint32t                    dataPoint);

    [[nodiscard]] auto createComputeLayout() const -> const SwvkPipelineLayout*;

    [[nodiscard]] auto createGraphicsLayout() const -> const SwvkPipelineLayout*;

    [[nodiscard]] auto createPipeline(const HudPipelineKey& key) const -> VkPipeline;

    [[nodiscard]] auto getPipeline(const HudPipelineKey& key) -> VkPipeline;
};

} // namespace hud

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_HUD_HUD_FRAME_TIME_HXX
