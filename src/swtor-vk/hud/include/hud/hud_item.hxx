/// @file hud_item.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The parts of the HUD, and those that only consist of text
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_HUD_HUD_ITEM_HXX
#define SWVK_HUD_HUD_ITEM_HXX

#include <core/config>

#include <array>
#include <chrono>
#include <concepts>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <hud/hud_renderer.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/stats.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

namespace hud {

/// How long a number is shown before it changes. Most items show the highest value of a single
/// frame within that time, which is what makes stutter visible.
inline constexpr dakt::chrono::microseconds kHudUpdateInterval{500'000};

// Distances between the base offset of an item, the baselines of its lines and the next item

inline constexpr int32t kHudFirstLine = 16;
inline constexpr int32t kHudNextLine  = 20;
inline constexpr int32t kHudItemGap   = 8;

/// @brief HUD item
///
/// A single named item in the HUD that can be enabled by the user.
class HudItem : public RcObject {

  public:
    HudItem()                                  = default;
    virtual ~HudItem()                         = default;

    HudItem(const HudItem&)                    = delete;
    HudItem(HudItem&&)                         = delete;
    auto operator=(const HudItem&) -> HudItem& = delete;
    auto operator=(HudItem&&) -> HudItem&      = delete;

    /// @brief Updates the HUD item
    ///
    /// Called once per frame. Does nothing by default, since some items don't need this.
    /// @param presenter The presenter of the frame
    /// @param time Current time
    virtual void update(Presenter& presenter, HighResolutionClock::time_point time);

    /// @brief Renders the HUD item
    /// @param cmd Command list, inside of the render pass
    /// @param key Properties of the render target
    /// @param renderer HUD renderer for text rendering
    /// @param position Base offset
    /// @returns Base offset for next item
    [[nodiscard]] virtual auto render(const Rc<SwvkCommandList>& cmd,
                                      const HudPipelineKey&      key,
                                      HudRenderer&               renderer,
                                      HudPos                     position) -> HudPos = 0;
};

/// @brief HUD item set
///
/// Manages HUD items.
class HudItemSet {

  public:
    /// @param config Names of items to enable and options like @c scale=2, separated by commas.
    ///        "full" enables all items, and "1" device info and frame rate.
    explicit HudItemSet(dakt::string_view config);

    /// @brief Updates all enabled HUD items
    void update(Presenter& presenter);

    /// @brief Renders all enabled HUD items, one below the other
    void render(const Rc<SwvkCommandList>& cmd, const HudPipelineKey& key, HudRenderer& renderer);

    /// @brief Checks whether the item set is empty
    /// @returns @c true if there are no items
    [[nodiscard]] auto empty() const noexcept -> bool { return m_items.empty(); }

    /// @returns Whether the user has enabled an item
    [[nodiscard]] auto isEnabled(dakt::string_view name) const noexcept -> bool;

    /// @brief Creates a HUD item if enabled
    /// @tparam T The HUD item type
    /// @param name HUD item name
    /// @param at Position at which to insert the item, or a negative number to add it at the end
    /// @param args Constructor arguments
    /// @returns The item, or null if it is not enabled
    template <dakt::derived_from<HudItem> T, typename... Args>
    auto add(dakt::string_view name, int32t at, Args&&... args) -> Rc<T> {
      if (!isEnabled(name)) {
        return nullptr;
      }

      const auto Count = static_cast<int32t>(m_items.size());
      const auto Item  = makeRc<T>(dakt::forward<Args>(args)...);

      m_items.insert(dakt::next(m_items.begin(), at < 0 || at > Count ? Count : at), Item);
      return Item;
    }

    /// @brief Looks up a number
    /// @param option Name of the option
    /// @param fallback Returned if the option is not set or not a number
    [[nodiscard]] auto getOption(dakt::string_view option, float fallback) const -> float;

  private:
    struct Option {
        dakt::string name;
        dakt::string value;
    };

    bool                       m_enable_full = false;
    dakt::vector<dakt::string> m_enabled;
    dakt::vector<Option>       m_options;
    dakt::vector<Rc<HudItem>>  m_items;
};

/// @brief HUD item to display the version of this library
class HudVersionItem : public HudItem {

  public:
    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;
};

/// @brief HUD item to display the client API
class HudClientApiItem : public HudItem {

  public:
    explicit HudClientApiItem(dakt::string api);

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;

  private:
    dakt::string m_api;
};

/// @brief HUD item to display device info
class HudDeviceInfoItem : public HudItem {

  public:
    explicit HudDeviceInfoItem(const SwvkDevice& device);

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;

  private:
    dakt::string m_device_name;
    dakt::string m_driver_name;
    dakt::string m_driver_version;
};

/// @brief HUD item to display the frame rate
///
/// It is computed from the times at which frames were presented.
class HudFpsItem : public HudItem {

  public:
    void               update(Presenter& presenter, HighResolutionClock::time_point time) override;

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;

    /// @param frameCount Number of frames
    /// @param duration The time they took, more than 0
    /// @returns Frames per second, with one decimal place
    [[nodiscard]] static auto formatFrameRate(uint64t                    frameCount,
                                              dakt::chrono::microseconds duration) -> dakt::string;

  private:
    PresenterTimingFeedback         m_last_feedback;
    HighResolutionClock::time_point m_last_update = HighResolutionClock::now();
    dakt::string                    m_frame_rate;
};

/// @brief HUD item to display queue statistics
class HudSubmissionStatsItem : public HudItem {

  public:
    explicit HudSubmissionStatsItem(Rc<SwvkDevice> device);

    void               update(Presenter& presenter, HighResolutionClock::time_point time) override;

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;

  private:
    Rc<SwvkDevice>                  m_device;

    uint64t                         m_prev_submit_count = 0U;
    uint64t                         m_prev_sync_count   = 0U;
    uint64t                         m_prev_sync_ticks   = 0U;

    uint64t                         m_max_submit_count  = 0U;
    uint64t                         m_max_sync_count    = 0U;
    uint64t                         m_max_sync_ticks    = 0U;

    dakt::string                    m_submit_string;
    dakt::string                    m_sync_string;

    HighResolutionClock::time_point m_last_update = HighResolutionClock::now();
};

/// @brief HUD item to display draw call counts
///
/// Those of a single frame, twice per second.
class HudDrawCallStatsItem : public HudItem {

  public:
    explicit HudDrawCallStatsItem(Rc<SwvkDevice> device);

    void               update(Presenter& presenter, HighResolutionClock::time_point time) override;

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;

  private:
    Rc<SwvkDevice>                  m_device;

    SwvkStatCounters                m_prev_counters;

    uint64t                         m_draw_call_count   = 0U;
    uint64t                         m_draw_count        = 0U;
    uint64t                         m_render_pass_count = 0U;
    uint64t                         m_barrier_count     = 0U;

    HighResolutionClock::time_point m_last_update       = HighResolutionClock::now();
};

/// @brief HUD item to display pipeline counts
class HudPipelineStatsItem : public HudItem {

  public:
    explicit HudPipelineStatsItem(Rc<SwvkDevice> device);

    void               update(Presenter& presenter, HighResolutionClock::time_point time) override;

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;

  private:
    Rc<SwvkDevice> m_device;

    uint64t        m_graphics_pipelines = 0U;
    uint64t        m_graphics_libraries = 0U;
};

/// @brief HUD item to display descriptor stats
class HudDescriptorStatsItem : public HudItem {

  public:
    explicit HudDescriptorStatsItem(Rc<SwvkDevice> device);

    void               update(Presenter& presenter, HighResolutionClock::time_point time) override;

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;

  private:
    Rc<SwvkDevice> m_device;

    uint64t        m_descriptor_pool_count             = 0U;
    uint64t        m_descriptor_set_count              = 0U;
    uint64t        m_descriptor_set_count_display      = 0U;
    uint64t        m_descriptor_set_count_max          = 0U;

    uint64t        m_descriptor_heap_count             = 0U;
    uint64t        m_descriptor_heap_alloc             = 0U;
    uint64t        m_descriptor_heap_used              = 0U;
    uint64t        m_descriptor_heap_max               = 0U;
    uint64t        m_descriptor_heap_prev              = 0U;

    uint64t        m_copy_thread_busy_ticks            = 0U;
    /// In percent
    uint32t                         m_copy_thread_load = 0U;

    HighResolutionClock::time_point m_last_update;
};

/// @brief HUD item to display memory usage
class HudMemoryStatsItem : public HudItem {

  public:
    explicit HudMemoryStatsItem(Rc<SwvkDevice> device);

    void               update(Presenter& presenter, HighResolutionClock::time_point time) override;

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;

  private:
    Rc<SwvkDevice>                                    m_device;
    VkPhysicalDeviceMemoryProperties                  m_memory = {};
    dakt::array<SwvkMemoryStats, VK_MAX_MEMORY_HEAPS> m_heaps;
};

/// @brief HUD item to display CS thread statistics
class HudCsThreadItem : public HudItem {

  public:
    explicit HudCsThreadItem(Rc<SwvkDevice> device);

    void               update(Presenter& presenter, HighResolutionClock::time_point time) override;

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;

  private:
    Rc<SwvkDevice> m_device;

    uint64t        m_prev_sync_count               = 0U;
    uint64t        m_prev_sync_ticks               = 0U;
    uint64t        m_prev_chunks                   = 0U;
    uint64t        m_prev_idle_ticks               = 0U;

    uint64t        m_max_sync_count                = 0U;
    uint64t        m_max_sync_ticks                = 0U;

    /// Number of frames since the text was changed
    uint64t                         m_update_count = 0U;

    dakt::string                    m_sync_string;
    dakt::string                    m_chunk_string;
    dakt::string                    m_load_string;

    HighResolutionClock::time_point m_last_update = HighResolutionClock::now();
};

/// @brief HUD item to display GPU load
class HudGpuLoadItem : public HudItem {

  public:
    explicit HudGpuLoadItem(Rc<SwvkDevice> device);

    void               update(Presenter& presenter, HighResolutionClock::time_point time) override;

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;

  private:
    Rc<SwvkDevice>                  m_device;

    uint64t                         m_prev_gpu_idle_ticks = 0U;
    dakt::string                    m_gpu_load_string;

    HighResolutionClock::time_point m_last_update = HighResolutionClock::now();
};

/// @brief HUD item to display pipeline compiler activity
///
/// Only visible while shaders or pipelines are compiled, in the bottom left corner. That is when
/// the game may stutter.
class HudCompilerActivityItem : public HudItem {

  public:
    explicit HudCompilerActivityItem(Rc<SwvkDevice> device);

    void               update(Presenter& presenter, HighResolutionClock::time_point time) override;

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos override;

  private:
    Rc<SwvkDevice> m_device;

    bool           m_show                        = false;
    bool           m_show_percentage             = false;

    uint64t        m_tasks_done                  = 0U;
    uint64t        m_tasks_total                 = 0U;
    /// Number of tasks before the current activity
    uint64t                         m_offset     = 0U;

    HighResolutionClock::time_point m_time_shown = HighResolutionClock::now();
    HighResolutionClock::time_point m_time_done  = HighResolutionClock::now();

    [[nodiscard]] auto              computePercentage() const noexcept -> uint32t;
};

} // namespace hud

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_HUD_HUD_ITEM_HXX
