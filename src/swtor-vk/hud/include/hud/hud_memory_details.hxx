/// @file hud_memory_details.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Picture of all memory chunks and their free space
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_HUD_HUD_MEMORY_DETAILS_HXX
#define SWVK_HUD_HUD_MEMORY_DETAILS_HXX

#include <core/config>

#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <hud/hud_item.hxx>
#include <hud/hud_renderer.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/presenter.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

namespace hud {

/// @brief HUD item to display detailed memory allocation info
///
/// One bar per chunk, grouped by memory type, in the bottom right corner.
class HudMemoryDetailsItem : public HudItem {

  public:
    /// @brief A chunk, as the shaders read it
    struct DrawInfo {
        int16t x                                                          = 0;
        int16t y                                                          = 0;
        int16t w                                                          = 0;
        int16t h                                                          = 0;
        /// Index of the first page mask
        uint16t pageMask                                                  = 0U;
        /// The highest bit is set for active chunks
        uint16t        pageCountAndActiveBit                              = 0U;
        uint32t        color                                              = 0U;

        constexpr auto operator==(const DrawInfo&) const noexcept -> bool = default;
    };

    /// @brief Where the chunks of a memory type are
    struct ChunkLayout {
        /// Relative to the top-left corner of all chunks
        dakt::vector<HudPos> positions;
        int32t               height = 0;
    };

    explicit HudMemoryDetailsItem(Rc<SwvkDevice> device);

    ~HudMemoryDetailsItem() override;

    HudMemoryDetailsItem(const HudMemoryDetailsItem&)                                  = delete;
    HudMemoryDetailsItem(HudMemoryDetailsItem&&)                                       = delete;
    auto               operator=(const HudMemoryDetailsItem&) -> HudMemoryDetailsItem& = delete;
    auto               operator=(HudMemoryDetailsItem&&) -> HudMemoryDetailsItem&      = delete;

    void               update(Presenter& presenter, HighResolutionClock::time_point time) override;

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;

    /// @brief Arranges chunks in rows
    ///
    /// Mapped chunks do not share a row with others.
    /// @param chunks The chunks of a memory type
    /// @param x Horizontal position of the rows, relative to the right edge and thus negative
    [[nodiscard]] static auto arrangeChunks(dakt::span<const SwvkMemoryChunkStats> chunks, int32t x)
      -> ChunkLayout;

    /// @returns The color for a chunk, which tells the kind of its memory
    [[nodiscard]] static auto getChunkColor(VkMemoryPropertyFlags properties, bool mapped) noexcept
      -> uint32t;

    /// @returns The text above the chunks of a memory type
    [[nodiscard]] static auto formatHeadline(usize                                  typeIndex,
                                             const SwvkMemoryTypeStats&             type,
                                             dakt::span<const SwvkMemoryChunkStats> chunks)
      -> dakt::string;

  private:
    struct PipelinePair {
        VkPipeline background = VK_NULL_HANDLE;
        VkPipeline visualize  = VK_NULL_HANDLE;
    };

    /// @brief The two parts of the data buffer
    struct DataSlices {
        SwvkResourceBufferInfo drawInfos;
        SwvkResourceBufferInfo pageMasks;
    };

    Rc<SwvkDevice>                  m_device;

    SwvkMemoryAllocationStats       m_stats;
    SwvkSharedAllocationCacheStats  m_cache_stats;
    HighResolutionClock::time_point m_last_update;

    /// Set for good once the cache was used
    bool                      m_display_cache_stats = false;

    Rc<SwvkBuffer>            m_data_buffer;
    dakt::vector<DrawInfo>    m_draw_infos;

    const SwvkPipelineLayout* m_pipeline_layout = nullptr;
    dakt::unordered_map<HudPipelineKey, PipelinePair, SwvkHash, SwvkEq> m_pipelines;

    void drawChunk(HudPos pos, uint32t color, const SwvkMemoryChunkStats& chunk);

    void flushDraws(const Rc<SwvkCommandList>& cmd,
                    const HudPipelineKey&      key,
                    const HudRenderer&         renderer);

    /// @returns @c false if there is no memory for the buffer
    [[nodiscard]] auto updateDataBuffer(const Rc<SwvkCommandList>& cmd, DataSlices& slices) -> bool;

    [[nodiscard]] auto createPipelineLayout() const -> const SwvkPipelineLayout*;

    [[nodiscard]] auto getPipelines(const HudPipelineKey& key) -> const PipelinePair&;
};

static_assert(sizeof(HudMemoryDetailsItem::DrawInfo) == 4U * sizeof(uint32t));

} // namespace hud

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_HUD_HUD_MEMORY_DETAILS_HXX
