/// @file hud_item.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The parts of the HUD that only consist of text
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <chrono>
#include <format>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <hud/hud_item.hxx>
#include <hud/hud_renderer.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/stats.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace hud {

namespace {

// Colors of the labels. The lowest byte is red.
constexpr uint32t kColorFps         = 0xFF4040FFU;
constexpr uint32t kColorSubmissions = 0xFF4080FFU;
constexpr uint32t kColorDrawCalls   = 0xFFFF8040U;
constexpr uint32t kColorPipelines   = 0xFFFF40FFU;
constexpr uint32t kColorDescriptors = 0xFF8040FFU;
constexpr uint32t kColorMemory      = 0xFF40FFFFU;
constexpr uint32t kColorCsThread    = 0xFF40FF40U;
constexpr uint32t kColorGpuLoad     = 0xFF408040U;

// Where the values begin, relative to the labels
constexpr int32t  kValueFps         = 60;
constexpr int32t  kValueSubmissions = 228;
constexpr int32t  kValueDrawCalls   = 192;
constexpr int32t  kValuePipelines   = 240;
constexpr int32t  kValueDescriptors = 216;
constexpr int32t  kValueMemory      = 168;
constexpr int32t  kValueCsThread    = 132;
constexpr int32t  kValueGpuLoad     = 60;

constexpr uint64t kPercent          = 100U;
constexpr uint64t kDecimal          = 10U;

constexpr uint32t kKibShift         = 10U;
constexpr uint32t kMibShift         = 20U;

/// @returns Whole microseconds between two points in time
[[nodiscard]] auto elapsedUs(HighResolutionClock::time_point from,
                             HighResolutionClock::time_point to) noexcept
  -> dakt::chrono::microseconds {
  return dakt::chrono::duration_cast<dakt::chrono::microseconds>(to - from);
}

/// @brief Formats how often something was waited for, and how long
/// @param count Number of times
/// @param ticks Microseconds. Only shown if @p count is not 0.
[[nodiscard]] auto formatSync(uint64t count, uint64t ticks) -> dakt::string {
  constexpr uint64t kTicksPerTenth = 100U;

  if (count == 0U) {
    return "0";
  }

  const uint64t Tenths = ticks / kTicksPerTenth;
  return dakt::format("{} ({}.{} ms)", count, Tenths / kDecimal, Tenths % kDecimal);
}

/// @brief Formats how busy a thread or queue was
/// @param ticks Length of the period in microseconds, not 0
/// @param idleTicks Time in it without work, in microseconds
[[nodiscard]] auto formatLoad(uint64t ticks, uint64t idleTicks) -> dakt::string {
  const uint64t BusyTicks = ticks > idleTicks ? ticks - idleTicks : 0U;
  return dakt::format("{}%", (kPercent * BusyTicks) / ticks);
}

} // namespace

void HudItem::update(Presenter& /*presenter*/, HighResolutionClock::time_point /*time*/) {
  // Some items won't need this
}

HudItemSet::HudItemSet(dakt::string_view config) {
  while (!config.empty()) {
    const usize             End   = config.find(',');
    const dakt::string_view Entry = config.substr(0U, End);

    if (const usize Mid = Entry.find('='); Mid != dakt::string_view::npos) {
      m_options.push_back({.name  = dakt::string(Entry.substr(0U, Mid)),
                           .value = dakt::string(Entry.substr(Mid + 1U))});
    } else {
      m_enabled.emplace_back(Entry);
    }

    config.remove_prefix(End == dakt::string_view::npos ? config.size() : End + 1U);
  }

  m_enable_full = dakt::ranges::contains(m_enabled, "full");

  if (dakt::ranges::contains(m_enabled, "1")) {
    m_enabled.emplace_back("devinfo");
    m_enabled.emplace_back("fps");
  }
}

void HudItemSet::update(Presenter& presenter) {
  const auto Time = HighResolutionClock::now();

  for (const Rc<HudItem>& item : m_items) {
    item->update(presenter, Time);
  }
}

void HudItemSet::render(const Rc<SwvkCommandList>& cmd,
                        const HudPipelineKey&      key,
                        HudRenderer&               renderer) {
  constexpr int32t kMargin  = 8;
  HudPos           position = {.x = kMargin, .y = kMargin};

  for (const Rc<HudItem>& item : m_items) {
    position = item->render(cmd, key, renderer, position);
  }
}

auto HudItemSet::isEnabled(dakt::string_view name) const noexcept -> bool {
  return m_enable_full || dakt::ranges::contains(m_enabled, name);
}

auto HudItemSet::getOption(dakt::string_view option, float fallback) const -> float {
  // The first one counts if there are several
  const auto Entry = dakt::ranges::find(m_options, option, &Option::name);

  if (Entry == m_options.end()) {
    return fallback;
  }

  try {
    return dakt::stof(Entry->value);
  } catch (const dakt::logic_error&) {
    // Not a number, or out of range
    return fallback;
  }
}

auto HudVersionItem::render(const Rc<SwvkCommandList>& /*cmd*/,
                            const HudPipelineKey& /*key*/,
                            HudRenderer& renderer,
                            HudPos       position) -> HudPos {
  position.y += kHudFirstLine;
  renderer.drawText(kHudTextSize, position, kHudWhite, "SWVK " SWVK_VERSION);

  position.y += kHudItemGap;
  return position;
}

HudClientApiItem::HudClientApiItem(dakt::string api)
    : m_api(dakt::move(api)) {
}

auto HudClientApiItem::render(const Rc<SwvkCommandList>& /*cmd*/,
                              const HudPipelineKey& /*key*/,
                              HudRenderer& renderer,
                              HudPos       position) -> HudPos {
  position.y += kHudFirstLine;
  renderer.drawText(kHudTextSize, position, kHudWhite, m_api);

  position.y += kHudItemGap;
  return position;
}

HudDeviceInfoItem::HudDeviceInfoItem(const SwvkDevice& device) {
  const SwvkDeviceInfo& info = device.properties();
  dakt::string          version(vk::fixedString(info.vk12.driverInfo));

  if (version.empty()) {
    version = info.driverVersion.toString();
  }

  m_device_name    = vk::fixedString(info.core.properties.deviceName);
  m_driver_name    = dakt::format("Driver:  {}", vk::fixedString(info.vk12.driverName));
  m_driver_version = dakt::format("Version: {}", version);
}

auto HudDeviceInfoItem::render(const Rc<SwvkCommandList>& /*cmd*/,
                               const HudPipelineKey& /*key*/,
                               HudRenderer& renderer,
                               HudPos       position) -> HudPos {
  constexpr int32t kAfterName  = 24;

  position.y                  += kHudFirstLine;
  renderer.drawText(kHudTextSize, position, kHudWhite, m_device_name);

  position.y += kAfterName;
  renderer.drawText(kHudTextSize, position, kHudWhite, m_driver_name);

  position.y += kHudNextLine;
  renderer.drawText(kHudTextSize, position, kHudWhite, m_driver_version);

  position.y += kHudItemGap;
  return position;
}

void HudFpsItem::update(Presenter& presenter, HighResolutionClock::time_point time) {
  if (elapsedUs(m_last_update, time) < kHudUpdateInterval) {
    return;
  }

  const PresenterTimingFeedback Feedback = presenter.queryPresentTiming();

  if (Feedback.frameId > m_last_feedback.frameId) {
    const auto Duration = elapsedUs(
      HighResolutionClock::getTimeFromCounter(static_cast<int64t>(m_last_feedback.presentTimeHost)),
      HighResolutionClock::getTimeFromCounter(static_cast<int64t>(Feedback.presentTimeHost)));

    // Without a time between the frames there is no frame rate
    if (Duration.count() > 0) [[likely]] {
      m_frame_rate = formatFrameRate(Feedback.frameId - m_last_feedback.frameId, Duration);
    }

    m_last_feedback = Feedback;
  } else if (Feedback.frameId < m_last_feedback.frameId) {
    // Reset if there's inconsistencies and re-query as soon as possible. Might happen if the
    // presenter randomly changes for some reason.
    m_last_feedback = Feedback;
    m_frame_rate.clear();
  }

  m_last_update = time;
}

auto HudFpsItem::render(const Rc<SwvkCommandList>& /*cmd*/,
                        const HudPipelineKey& /*key*/,
                        HudRenderer& renderer,
                        HudPos       position) -> HudPos {
  position.y += kHudFirstLine;
  renderer.drawValue(position, kColorFps, "FPS:", kValueFps, m_frame_rate);

  position.y += kHudItemGap;
  return position;
}

auto HudFpsItem::formatFrameRate(uint64t frameCount, dakt::chrono::microseconds duration)
  -> dakt::string {
  constexpr double kTenthsPerSecond = 10'000'000.0;

  const auto Tenths = static_cast<uint64t>((static_cast<double>(frameCount) * kTenthsPerSecond)
                                           / static_cast<double>(duration.count()));

  return dakt::format("{}.{}", Tenths / kDecimal, Tenths % kDecimal);
}

HudSubmissionStatsItem::HudSubmissionStatsItem(Rc<SwvkDevice> device)
    : m_device(dakt::move(device)) {
}

void HudSubmissionStatsItem::update(Presenter& /*presenter*/,
                                    HighResolutionClock::time_point time) {
  const SwvkStatCounters Counters    = m_device->getStatCounters();

  const uint64t          SubmitCount = Counters.getCtr(SwvkStatCounter::kQueueSubmitCount);
  const uint64t          SyncCount   = Counters.getCtr(SwvkStatCounter::kGpuSyncCount);
  const uint64t          SyncTicks   = Counters.getCtr(SwvkStatCounter::kGpuSyncTicks);

  m_max_submit_count  = dakt::max(m_max_submit_count, SubmitCount - m_prev_submit_count);
  m_max_sync_count    = dakt::max(m_max_sync_count, SyncCount - m_prev_sync_count);
  m_max_sync_ticks    = dakt::max(m_max_sync_ticks, SyncTicks - m_prev_sync_ticks);

  m_prev_submit_count = SubmitCount;
  m_prev_sync_count   = SyncCount;
  m_prev_sync_ticks   = SyncTicks;

  if (elapsedUs(m_last_update, time) >= kHudUpdateInterval) {
    m_submit_string    = dakt::to_string(m_max_submit_count);
    m_sync_string      = formatSync(m_max_sync_count, m_max_sync_ticks);

    m_max_submit_count = 0U;
    m_max_sync_count   = 0U;
    m_max_sync_ticks   = 0U;

    m_last_update      = time;
  }
}

auto HudSubmissionStatsItem::render(const Rc<SwvkCommandList>& /*cmd*/,
                                    const HudPipelineKey& /*key*/,
                                    HudRenderer& renderer,
                                    HudPos       position) -> HudPos {
  position.y += kHudFirstLine;
  renderer.drawValue(
    position, kColorSubmissions, "Queue submissions:", kValueSubmissions, m_submit_string);

  position.y += kHudNextLine;
  renderer.drawValue(position, kColorSubmissions, "Queue syncs:", kValueSubmissions, m_sync_string);

  position.y += kHudItemGap;
  return position;
}

HudDrawCallStatsItem::HudDrawCallStatsItem(Rc<SwvkDevice> device)
    : m_device(dakt::move(device)) {
}

void HudDrawCallStatsItem::update(Presenter& /*presenter*/, HighResolutionClock::time_point time) {
  const SwvkStatCounters Counters = m_device->getStatCounters();

  if (elapsedUs(m_last_update, time) >= kHudUpdateInterval) {
    const SwvkStatCounters Diff = Counters.diff(m_prev_counters);

    m_draw_call_count           = Diff.getCtr(SwvkStatCounter::kCmdDrawCalls);
    m_draw_count                = Diff.getCtr(SwvkStatCounter::kCmdDrawsMerged) + m_draw_call_count;
    m_render_pass_count         = Diff.getCtr(SwvkStatCounter::kCmdRenderPassCount);
    m_barrier_count             = Diff.getCtr(SwvkStatCounter::kCmdBarrierCount);

    m_last_update               = time;
  }

  m_prev_counters = Counters;
}

auto HudDrawCallStatsItem::render(const Rc<SwvkCommandList>& /*cmd*/,
                                  const HudPipelineKey& /*key*/,
                                  HudRenderer& renderer,
                                  HudPos       position) -> HudPos {
  const dakt::string DrawCount  = m_draw_count > m_draw_call_count
                                    ? dakt::format("{} ({})", m_draw_call_count, m_draw_count)
                                    : dakt::to_string(m_draw_call_count);

  position.y                   += kHudFirstLine;
  renderer.drawValue(position, kColorDrawCalls, "Draw calls:", kValueDrawCalls, DrawCount);

  position.y += kHudNextLine;
  renderer.drawValue(position,
                     kColorDrawCalls,
                     "Render passes:",
                     kValueDrawCalls,
                     dakt::to_string(m_render_pass_count));

  position.y += kHudNextLine;
  renderer.drawValue(
    position, kColorDrawCalls, "Barriers:", kValueDrawCalls, dakt::to_string(m_barrier_count));

  position.y += kHudItemGap;
  return position;
}

HudPipelineStatsItem::HudPipelineStatsItem(Rc<SwvkDevice> device)
    : m_device(dakt::move(device)) {
}

void HudPipelineStatsItem::update(Presenter& /*presenter*/,
                                  HighResolutionClock::time_point /*time*/) {
  const SwvkStatCounters Counters = m_device->getStatCounters();

  m_graphics_pipelines            = Counters.getCtr(SwvkStatCounter::kPipeCountGraphics);
  m_graphics_libraries            = Counters.getCtr(SwvkStatCounter::kPipeCountLibrary);
}

auto HudPipelineStatsItem::render(const Rc<SwvkCommandList>& /*cmd*/,
                                  const HudPipelineKey& /*key*/,
                                  HudRenderer& renderer,
                                  HudPos       position) -> HudPos {
  position.y += kHudFirstLine;
  renderer.drawValue(position,
                     kColorPipelines,
                     "Graphics pipelines:",
                     kValuePipelines,
                     dakt::to_string(m_graphics_pipelines));

  if (m_graphics_libraries != 0U) {
    position.y += kHudNextLine;
    renderer.drawValue(position,
                       kColorPipelines,
                       "Graphics shaders:",
                       kValuePipelines,
                       dakt::to_string(m_graphics_libraries));
  }

  position.y += kHudItemGap;
  return position;
}

HudDescriptorStatsItem::HudDescriptorStatsItem(Rc<SwvkDevice> device)
    : m_device(dakt::move(device)) {
}

void HudDescriptorStatsItem::update(Presenter& /*presenter*/,
                                    HighResolutionClock::time_point time) {
  const auto             Elapsed  = elapsedUs(m_last_update, time);
  const SwvkStatCounters Counters = m_device->getStatCounters();

  if (Elapsed >= kHudUpdateInterval) {
    const uint64t BusyTicks = Counters.getCtr(SwvkStatCounter::kDescriptorCopyBusyTicks);

    m_copy_thread_load =
      static_cast<uint32t>(static_cast<double>(kPercent * (BusyTicks - m_copy_thread_busy_ticks))
                           / static_cast<double>(Elapsed.count()));
    m_copy_thread_busy_ticks       = BusyTicks;

    m_descriptor_set_count_display = dakt::exchange(m_descriptor_set_count_max, 0U);
    m_descriptor_heap_used         = dakt::exchange(m_descriptor_heap_max, 0U);

    m_last_update                  = time;
  }

  m_descriptor_pool_count = Counters.getCtr(SwvkStatCounter::kDescriptorPoolCount);
  m_descriptor_heap_count = Counters.getCtr(SwvkStatCounter::kDescriptorHeapCount);
  m_descriptor_heap_alloc = Counters.getCtr(SwvkStatCounter::kDescriptorHeapSize);

  // Highest numbers of a single frame
  const uint64t SetCount  = Counters.getCtr(SwvkStatCounter::kDescriptorSetCount);
  m_descriptor_set_count_max =
    dakt::max(m_descriptor_set_count_max, SetCount - m_descriptor_set_count);
  m_descriptor_set_count = SetCount;

  const uint64t HeapUsed = Counters.getCtr(SwvkStatCounter::kDescriptorHeapUsed);
  m_descriptor_heap_max  = dakt::max(m_descriptor_heap_max, HeapUsed - m_descriptor_heap_prev);
  m_descriptor_heap_prev = HeapUsed;
}

auto HudDescriptorStatsItem::render(const Rc<SwvkCommandList>& /*cmd*/,
                                    const HudPipelineKey& /*key*/,
                                    HudRenderer& renderer,
                                    HudPos       position) -> HudPos {
  if (m_descriptor_pool_count != 0U) {
    position.y += kHudFirstLine;
    renderer.drawValue(position,
                       kColorDescriptors,
                       "Descriptor pools:",
                       kValueDescriptors,
                       dakt::to_string(m_descriptor_pool_count));

    position.y += kHudNextLine;
    renderer.drawValue(position,
                       kColorDescriptors,
                       "Descriptor sets:",
                       kValueDescriptors,
                       dakt::to_string(m_descriptor_set_count_display));
  }

  if (m_descriptor_heap_alloc != 0U) {
    position.y += kHudFirstLine;
    renderer.drawValue(
      position,
      kColorDescriptors,
      "Descriptor heaps:",
      kValueDescriptors,
      dakt::format("{} ({} MB)", m_descriptor_heap_count, m_descriptor_heap_alloc >> kMibShift));

    position.y += kHudNextLine;
    renderer.drawValue(position,
                       kColorDescriptors,
                       "Descriptor usage:",
                       kValueDescriptors,
                       dakt::format("{} kB", m_descriptor_heap_used >> kKibShift));

    position.y += kHudNextLine;
    renderer.drawValue(position,
                       kColorDescriptors,
                       "Copy worker:",
                       kValueDescriptors,
                       dakt::format("{}%", m_copy_thread_load));
  }

  position.y += kHudItemGap;
  return position;
}

HudMemoryStatsItem::HudMemoryStatsItem(Rc<SwvkDevice> device)
    : m_device(dakt::move(device))
    , m_memory(m_device->adapter()->memoryProperties()) {
}

void HudMemoryStatsItem::update(Presenter& /*presenter*/,
                                HighResolutionClock::time_point /*time*/) {
  for (uint32t i = 0U; i < m_memory.memoryHeapCount; i++) {
    m_heaps[i] = m_device->getMemoryStats(i);
  }
}

auto HudMemoryStatsItem::render(const Rc<SwvkCommandList>& /*cmd*/,
                                const HudPipelineKey& /*key*/,
                                HudRenderer& renderer,
                                HudPos       position) -> HudPos {
  constexpr int32t kHeapGap     = 4;
  /// Width of the second number together with the percentage, so that it does not move
  constexpr usize  kSecondWidth = 8U;

  const dakt::span Heaps(m_memory.memoryHeaps);

  for (uint32t i = 0U; i < m_memory.memoryHeapCount; i++) {
    const SwvkMemoryStats& stats        = m_heaps[i];
    const bool             bDeviceLocal = (Heaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U;

    const dakt::string     Percentage   = dakt::to_string(
      stats.memoryBudget != 0U ? (kPercent * stats.memoryAllocated) / stats.memoryBudget : 0U);

    // At least as wide as five digits next to a percentage of three
    const usize Width  = kSecondWidth - dakt::min<usize>(Percentage.size(), 3U);

    position.y        += kHudFirstLine;
    renderer.drawValue(position,
                       kColorMemory,
                       dakt::format("{} heap {}: ", bDeviceLocal ? "Vidmem" : "Sysmem", i),
                       kValueMemory,
                       dakt::format("{:5} MB ({}%) {:{}} MB used",
                                    stats.memoryAllocated >> kMibShift,
                                    Percentage,
                                    stats.memoryUsed >> kMibShift,
                                    Width));

    position.y += kHeapGap;
  }

  position.y += kHeapGap;
  return position;
}

HudCsThreadItem::HudCsThreadItem(Rc<SwvkDevice> device)
    : m_device(dakt::move(device)) {
}

void HudCsThreadItem::update(Presenter& /*presenter*/, HighResolutionClock::time_point time) {
  const auto Elapsed                = elapsedUs(m_last_update, time);

  // Capture the maximum here since it's more useful to identify stutters than using any sort of
  // average
  const SwvkStatCounters Counters   = m_device->getStatCounters();
  const uint64t          SyncCount  = Counters.getCtr(SwvkStatCounter::kCsSyncCount);
  const uint64t          SyncTicks  = Counters.getCtr(SwvkStatCounter::kCsSyncTicks);

  m_max_sync_count                  = dakt::max(m_max_sync_count, SyncCount - m_prev_sync_count);
  m_max_sync_ticks                  = dakt::max(m_max_sync_ticks, SyncTicks - m_prev_sync_ticks);

  m_prev_sync_count                 = SyncCount;
  m_prev_sync_ticks                 = SyncTicks;

  m_update_count                   += 1U;

  if (Elapsed >= kHudUpdateInterval) {
    const uint64t Chunks    = Counters.getCtr(SwvkStatCounter::kCsChunkCount);
    const uint64t IdleTicks = Counters.getCtr(SwvkStatCounter::kCsIdleTicks);

    m_chunk_string          = dakt::to_string((Chunks - m_prev_chunks) / m_update_count);
    m_sync_string           = formatSync(m_max_sync_count, m_max_sync_ticks);
    m_load_string =
      formatLoad(static_cast<uint64t>(Elapsed.count()), IdleTicks - m_prev_idle_ticks);

    m_prev_chunks     = Chunks;
    m_prev_idle_ticks = IdleTicks;

    m_max_sync_count  = 0U;
    m_max_sync_ticks  = 0U;

    m_update_count    = 0U;
    m_last_update     = time;
  }
}

auto HudCsThreadItem::render(const Rc<SwvkCommandList>& /*cmd*/,
                             const HudPipelineKey& /*key*/,
                             HudRenderer& renderer,
                             HudPos       position) -> HudPos {
  position.y += kHudFirstLine;
  renderer.drawValue(position, kColorCsThread, "CS chunks:", kValueCsThread, m_chunk_string);

  position.y += kHudNextLine;
  renderer.drawValue(position, kColorCsThread, "CS syncs:", kValueCsThread, m_sync_string);

  position.y += kHudNextLine;
  renderer.drawValue(position, kColorCsThread, "CS load:", kValueCsThread, m_load_string);

  position.y += kHudItemGap;
  return position;
}

HudGpuLoadItem::HudGpuLoadItem(Rc<SwvkDevice> device)
    : m_device(dakt::move(device)) {
}

void HudGpuLoadItem::update(Presenter& /*presenter*/, HighResolutionClock::time_point time) {
  const auto Elapsed = elapsedUs(m_last_update, time);

  if (Elapsed >= kHudUpdateInterval) {
    const uint64t IdleTicks = m_device->getStatCounters().getCtr(SwvkStatCounter::kGpuIdleTicks);

    m_gpu_load_string =
      formatLoad(static_cast<uint64t>(Elapsed.count()), IdleTicks - m_prev_gpu_idle_ticks);

    m_prev_gpu_idle_ticks = IdleTicks;
    m_last_update         = time;
  }
}

auto HudGpuLoadItem::render(const Rc<SwvkCommandList>& /*cmd*/,
                            const HudPipelineKey& /*key*/,
                            HudRenderer& renderer,
                            HudPos       position) -> HudPos {
  position.y += kHudFirstLine;
  renderer.drawValue(position, kColorGpuLoad, "GPU:", kValueGpuLoad, m_gpu_load_string);

  position.y += kHudItemGap;
  return position;
}

HudCompilerActivityItem::HudCompilerActivityItem(Rc<SwvkDevice> device)
    : m_device(dakt::move(device)) {
}

void HudCompilerActivityItem::update(Presenter& /*presenter*/,
                                     HighResolutionClock::time_point time) {
  constexpr dakt::chrono::milliseconds kMinShowDuration(1'500);
  /// How long the compiler has to be busy before the percentage is shown
  constexpr dakt::chrono::milliseconds kMinWorkDuration(300);
  constexpr uint32t                    kMaxInitialPercentage = 50U;

  const SwvkStatCounters               Counters              = m_device->getStatCounters();
  m_tasks_done  = Counters.getCtr(SwvkStatCounter::kPipeTasksDone);
  m_tasks_total = Counters.getCtr(SwvkStatCounter::kPipeTasksTotal);

  bool show     = m_tasks_done < m_tasks_total;

  if (!show) {
    m_time_done = time;
  }

  if (!m_show) {
    m_time_shown      = time;
    m_show_percentage = false;
  } else {
    if (!show) {
      m_offset = m_tasks_total;

      // Ensure the item stays up long enough to be legible
      show     = dakt::chrono::duration_cast<dakt::chrono::milliseconds>(time - m_time_shown)
                 <= kMinShowDuration;
    }

    // Don't show percentage if it's just going to be stuck at 99% because the workers are not being
    // fed tasks fast enough
    m_show_percentage =
      m_show_percentage
      || (time - m_time_done >= kMinWorkDuration && computePercentage() < kMaxInitialPercentage);
  }

  m_show = show;
}

auto HudCompilerActivityItem::render(const Rc<SwvkCommandList>& /*cmd*/,
                                     const HudPipelineKey& /*key*/,
                                     HudRenderer& renderer,
                                     HudPos       position) -> HudPos {
  constexpr int32t kFromBottom = -20;

  if (m_show) {
    dakt::string text = "Compiling shaders...";

    if (m_show_percentage) {
      text += dakt::format(" ({}%)", computePercentage());
    }

    renderer.drawText(kHudTextSize, {.x = position.x, .y = kFromBottom}, kHudWhite, text);
  }

  return position;
}

auto HudCompilerActivityItem::computePercentage() const noexcept -> uint32t {
  if (m_offset == m_tasks_total) {
    return kPercent;
  }

  return static_cast<uint32t>(((m_tasks_done - m_offset) * kPercent) / (m_tasks_total - m_offset));
}

} // namespace hud

DAKTLIB_END_NAMESPACE_SWVK
