/// @file hud_item_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the text of the HUD items on a fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <hud/hud_item.hxx>
#include <hud/hud_renderer.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_hud.hxx>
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

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::hud;

using dakt::chrono::microseconds;
using dakt::chrono::seconds;
using fake::Line;
using Lines                  = dakt::vector<Line>;
using Counter                = SwvkStatCounter;
using TimePoint              = HighResolutionClock::time_point;

/// Start of all items
constexpr hud::HudPos kStart = {.x = 8, .y = 8};

/// So long that the text changes, and that the time since the creation of an item does not matter
constexpr seconds      kLong(1'000);
constexpr microseconds kShort(1'000);

constexpr usize        kMaxRows   = 5U;
constexpr usize        kMaxCounts = 4U;

/// Clang wants every field without a default to be written down
constexpr dakt::string_view kNoText;

/// @brief A label with a value, relative to the start of an item
struct Row {
    int32t            y      = 0;
    uint32t           color  = 0U;
    dakt::string_view label  = kNoText;
    int32t            offset = 0;
    dakt::string_view value  = kNoText;
};

/// @brief What is added to a counter
struct Count {
    Counter counter = Counter::kCmdDrawCalls;
    uint64t value   = 0U;
};

/// @brief One update of an item, and what it shows then
struct Step {
    /// Time since the last update
    microseconds                   elapsed = kShort;
    dakt::array<Count, kMaxCounts> counts  = {};
    /// Description of the check. Without one, nothing is checked.
    dakt::string_view what                 = kNoText;
    /// Distance to the next item
    int32t                     height      = 0;
    dakt::array<Row, kMaxRows> rows        = {};
};

/// @brief Draws single items and compares the text
class ItemCheck {

  public:
    explicit ItemCheck(test::Checker& checker)
        : m_checker(&checker)
        , m_renderer(m_stage.device())
        , m_presenter(fake::createPresenter(m_stage.device())) {}

    [[nodiscard]] auto device() const noexcept -> const Rc<SwvkDevice>& { return m_stage.device(); }

    /// @brief Updates a new item a few times
    void run(hud::HudItem& item, dakt::span<const Step> steps) {
      TimePoint time = HighResolutionClock::now();

      for (const Step& step : steps) {
        for (const Count& count : step.counts) {
          device()->addStatCtr(count.counter, count.value);
        }

        time += step.elapsed;
        item.update(*m_presenter, time);

        if (!step.what.empty()) {
          check(item, step.height, makeLines(step.rows), step.what);
        }
      }
    }

    /// @param item The item
    /// @param height Distance to the next item
    /// @param expected Text with positions relative to the start of the item
    /// @param what Description of the check
    void check(hud::HudItem& item, int32t height, Lines expected, dakt::string_view what) {
      for (Line& line : expected) {
        line.x += kStart.x;
        line.y += line.y >= 0 ? kStart.y : 0;
      }

      // The renderer is never flushed, so earlier text is still there
      const usize       Before = m_renderer.textDraws().size();
      const hud::HudPos Next   = item.render(nullptr, {}, m_renderer, kStart);
      const Lines       Found  = fake::linesOf(m_renderer);

      m_checker->check(dakt::ranges::equal(dakt::span(Found).subspan(Before), expected), what);
      m_checker->check(Next == hud::HudPos{.x = kStart.x, .y = kStart.y + height},
                       "position of the next item");
    }

  private:
    test::Checker*            m_checker = nullptr;
    fake::Stage               m_stage;
    hud::HudRenderer          m_renderer;
    Rc<Presenter>             m_presenter;

    [[nodiscard]] static auto makeLines(dakt::span<const Row> rows) -> Lines {
      Lines result;

      for (const Row& row : rows) {
        if (!row.label.empty()) {
          result.push_back({.y = row.y, .color = row.color, .text = dakt::string(row.label)});
        }

        if (!row.value.empty()) {
          result.push_back({.x = row.offset, .y = row.y, .text = dakt::string(row.value)});
        }
      }

      return result;
    }
};

/// @brief An item that remembers when it is drawn
class OrderItem : public hud::HudItem {

  public:
    OrderItem(dakt::string* order, char name)
        : m_order(order)
        , m_name(name) {}

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& /*cmd*/,
                              const hud::HudPipelineKey& /*key*/,
                              hud::HudRenderer& /*renderer*/,
                              hud::HudPos position) -> hud::HudPos override {
      *m_order += m_name;
      return position;
    }

  private:
    dakt::string* m_order = nullptr;
    char          m_name  = ' ';
};

void checkSet(test::Checker& checker, hud::HudRenderer& renderer) {
  constexpr float       kFallback = 7.0F;
  constexpr float       kScale    = 1.5F;
  constexpr int32t      kTooLarge = 9;

  const hud::HudItemSet Set("fps,scale=1.5,,scale=3,opacity=x,big=1e99,a=b=c,memory");
  checker.check(Set.isEnabled("fps")
                  && Set.isEnabled("memory")
                  && !Set.isEnabled("devinfo")
                  && !Set.isEnabled("scale")
                  && !Set.isEnabled("full"),
                "names in the configuration");
  checker.check(Set.getOption("scale", kFallback)
                  == kScale
                  && Set.getOption("opacity", kFallback)
                  == kFallback
                  && Set.getOption("big", kFallback)
                  == kFallback
                  && Set.getOption("fps", kFallback)
                  == kFallback,
                "options in the configuration");

  const hud::HudItemSet One("1");
  checker.check(One.isEnabled("devinfo") && One.isEnabled("fps") && !One.isEnabled("version"),
                "short form");
  checker.check(hud::HudItemSet("full").isEnabled("anything")
                  && !hud::HudItemSet("").isEnabled("fps"),
                "all items and none");

  dakt::string    order;
  hud::HudItemSet items("a,b,c,d");
  checker.check(items.add<OrderItem>("z", -1, &order, 'z') == nullptr && items.empty(),
                "items that are not enabled are not created");
  items.add<OrderItem>("a", -1, &order, 'a');
  items.add<OrderItem>("b", -1, &order, 'b');
  items.add<OrderItem>("c", 1, &order, 'c');
  checker.check(items.add<OrderItem>("d", kTooLarge, &order, 'd') != nullptr, "an item is created");
  items.render(nullptr, {}, renderer);
  checker.check(order == "acbd", "order of the items");
}

void checkInfo(ItemCheck& items) {
  constexpr int32t      kApiHeight    = 24;
  constexpr int32t      kDeviceHeight = 68;
  constexpr int32t      kFirst        = 16;
  constexpr int32t      kSecond       = 40;
  constexpr int32t      kThird        = 60;

  hud::HudClientApiItem api("D3D9");
  items.check(api,
              kApiHeight,
              {
               {.y = kFirst, .text = "D3D9"}
  },
              "client API");

  const SwvkDeviceInfo&  info = items.device()->properties();
  hud::HudDeviceInfoItem device(*items.device());
  const dakt::string     Driver(vk::fixedString(info.vk12.driverInfo));

  items.check(
    device,
    kDeviceHeight,
    {
     {.y = kFirst, .text = dakt::string(vk::fixedString(info.core.properties.deviceName))},
     {.y = kSecond, .text = dakt::format("Driver:  {}", vk::fixedString(info.vk12.driverName))},
     {.y    = kThird,
      .text = dakt::format("Version: {}", Driver.empty() ? info.driverVersion.toString() : Driver)},
  },
    "device info");
}

void checkFps(test::Checker& checker, ItemCheck& items) {
  struct Case {
      uint64t           frames;
      microseconds      duration;
      dakt::string_view text;
  };

  constexpr auto kCases = dakt::to_array<Case>({
   {   .frames = 60U,     .duration = microseconds(1'000'000),   .text = "60.0"},
   {   .frames = 72U,       .duration = microseconds(500'310),  .text = "143.9"},
   {    .frames = 1U, .duration = microseconds(1'000'000'000),    .text = "0.0"},
   {.frames = 2'000U,       .duration = microseconds(500'000), .text = "4000.0"},
  });

  for (const Case& entry : kCases) {
    checker.check(hud::HudFpsItem::formatFrameRate(entry.frames, entry.duration) == entry.text,
                  entry.text);
  }

  constexpr auto  kSteps = dakt::to_array<Step>({
   {.elapsed = kLong,
    .what    = "no frame yet",
    .height  = 24,
    .rows    = {{{.y = 16, .color = 0xFF4040FFU, .label = "FPS:"}}}},
  });

  hud::HudFpsItem fps;
  items.run(fps, kSteps);
}

void checkSubmissions(ItemCheck& items) {
  constexpr Row kSubmissions = {
   .y = 16, .color = 0xFF4080FFU, .label = "Queue submissions:", .offset = 228};
  constexpr Row  kSyncs = {.y = 36, .color = 0xFF4080FFU, .label = "Queue syncs:", .offset = 228};

  constexpr auto kWith  = [](Row row, dakt::string_view value) -> Row {
    row.value = value;
    return row;
  };

  constexpr auto              kSteps = dakt::to_array<Step>({
   {.what = "nothing before the first update", .height = 44, .rows = {{kSubmissions, kSyncs}}},
   // The largest number of a single frame counts
   {.counts = {{{.counter = Counter::kQueueSubmitCount, .value = 5U}}}},
   {.counts = {{{.counter = Counter::kQueueSubmitCount, .value = 9U},
                {.counter = Counter::kGpuSyncCount, .value = 2U},
                {.counter = Counter::kGpuSyncTicks, .value = 12'345U}}}},
   {.elapsed = kLong,
    .counts  = {{{.counter = Counter::kQueueSubmitCount, .value = 3U}}},
    .what    = "largest numbers",
    .height  = 44,
    .rows    = {{kWith(kSubmissions, "9"), kWith(kSyncs, "2 (12.3 ms)")}}},
   {.counts = {{{.counter = Counter::kQueueSubmitCount, .value = 1U}}},
    .what   = "the text stays for a while",
    .height = 44,
    .rows   = {{kWith(kSubmissions, "9"), kWith(kSyncs, "2 (12.3 ms)")}}},
   {.elapsed = kLong,
    .what    = "next period",
    .height  = 44,
    .rows    = {{kWith(kSubmissions, "1"), kWith(kSyncs, "0")}}},
  });

  hud::HudSubmissionStatsItem item(items.device());
  items.run(item, kSteps);
}

void checkDrawCalls(ItemCheck& items) {
  constexpr auto kRows = [](dakt::string_view draws,
                            dakt::string_view passes,
                            dakt::string_view barriers) -> dakt::array<Row, kMaxRows> {
    constexpr uint32t kColor  = 0xFFFF8040U;
    constexpr int32t  kOffset = 192;
    constexpr int32t  kFirst  = 16;
    constexpr int32t  kSecond = 36;
    constexpr int32t  kThird  = 56;
    return {
     {{.y = kFirst, .color = kColor, .label = "Draw calls:", .offset = kOffset, .value = draws},
      {.y      = kSecond,
       .color  = kColor,
       .label  = "Render passes:",
       .offset = kOffset,
       .value  = passes},
      {.y = kThird, .color = kColor, .label = "Barriers:", .offset = kOffset, .value = barriers}}
    };
  };

  constexpr auto            kSteps = dakt::to_array<Step>({
   {.counts = {{{.counter = Counter::kCmdDrawCalls, .value = 100U}}}},
   {.elapsed = kLong,
    .counts  = {{{.counter = Counter::kCmdDrawCalls, .value = 1'363U},
                 {.counter = Counter::kCmdRenderPassCount, .value = 13U},
                 {.counter = Counter::kCmdBarrierCount, .value = 21U}}},
    .what    = "draws of the last frame",
    .height  = 64,
    .rows    = kRows("1363", "13", "21")},
   {.elapsed = kLong,
    .counts  = {{{.counter = Counter::kCmdDrawCalls, .value = 10U},
                 {.counter = Counter::kCmdDrawsMerged, .value = 32U}}},
    .what    = "merged draws",
    .height  = 64,
    .rows    = kRows("10 (42)", "0", "0")},
  });

  hud::HudDrawCallStatsItem item(items.device());
  items.run(item, kSteps);
}

void checkPipelines(ItemCheck& items) {
  constexpr Row kPipelines = {
   .y = 16, .color = 0xFFFF40FFU, .label = "Graphics pipelines:", .offset = 240, .value = "12"};
  constexpr Row kShaders = {
   .y = 36, .color = 0xFFFF40FFU, .label = "Graphics shaders:", .offset = 240, .value = "7"};

  constexpr auto            kSteps = dakt::to_array<Step>({
   {.counts = {{{.counter = Counter::kPipeCountGraphics, .value = 12U}}},
    .what   = "pipelines without libraries",
    .height = 24,
    .rows   = {{kPipelines}}          },
   {  .counts = {{{.counter = Counter::kPipeCountLibrary, .value = 7U}}},
    .what   = "pipelines with libraries",
    .height = 44,
    .rows   = {{kPipelines, kShaders}}},
  });

  hud::HudPipelineStatsItem item(items.device());
  items.run(item, kSteps);
}

void checkDescriptors(ItemCheck& items) {
  constexpr auto kMake = [](int32t y, dakt::string_view label, dakt::string_view value) -> Row {
    constexpr uint32t kColor  = 0xFF8040FFU;
    constexpr int32t  kOffset = 216;
    return {.y = y, .color = kColor, .label = label, .offset = kOffset, .value = value};
  };

  constexpr auto              kSteps = dakt::to_array<Step>({
   {.elapsed = kLong, .what = "no descriptors", .height = 8},
   {.counts = {{{.counter = Counter::kDescriptorPoolCount, .value = 3U},
                {.counter = Counter::kDescriptorSetCount, .value = 40U}}}},
   {.elapsed = kLong,
    .counts  = {{{.counter = Counter::kDescriptorSetCount, .value = 30U}}},
    .what    = "descriptor sets",
    .height  = 44,
    .rows    = {{kMake(16, "Descriptor pools:", "3"), kMake(36, "Descriptor sets:", "40")}}},
   {.counts = {{{.counter = Counter::kDescriptorHeapCount, .value = 2U},
                {.counter = Counter::kDescriptorHeapSize, .value = 16U << 20U},
                {.counter = Counter::kDescriptorHeapUsed, .value = 300U << 10U},
                {.counter = Counter::kDescriptorCopyBusyTicks, .value = 250'500'000U}}}},
   {.elapsed = kLong,
    .what    = "descriptor heaps",
    .height  = 100,
    .rows    = {{kMake(16, "Descriptor pools:", "3"),
                 kMake(36, "Descriptor sets:", "30"),
                 kMake(52, "Descriptor heaps:", "2 (16 MB)"),
                 kMake(72, "Descriptor usage:", "300 kB"),
                 kMake(92, "Copy worker:", "25%")}}},
  });

  hud::HudDescriptorStatsItem item(items.device());
  items.run(item, kSteps);
}

void checkMemory(ItemCheck& items) {
  constexpr uint32t       kColor   = 0xFF40FFFFU;
  constexpr int32t        kOffset  = 168;
  constexpr int32t        kFirst   = 16;
  constexpr int32t        kHeight  = 20;
  constexpr int32t        kGap     = 4;
  constexpr uint32t       kShift   = 20U;
  constexpr uint64t       kPercent = 100U;
  constexpr auto          kStep    = dakt::to_array<Step>({{}});

  hud::HudMemoryStatsItem item(items.device());
  items.run(item, kStep);

  const VkPhysicalDeviceMemoryProperties& memory = items.device()->adapter()->memoryProperties();
  Lines                                   expected;
  int32t                                  y = 0;

  for (uint32t i = 0U; i < memory.memoryHeapCount; i++) {
    const SwvkMemoryStats Heap = items.device()->getMemoryStats(i);
    const uint64t         Percentage =
      (kPercent * Heap.memoryAllocated) / dakt::max<uint64t>(Heap.memoryBudget, 1U);
    const dakt::string Text =
      dakt::format("{:5} MB ({}%)", Heap.memoryAllocated >> kShift, Percentage);
    // The second number ends in the same column, however long the percentage is
    constexpr usize kEnd = 21U;

    expected.push_back(
      {.y     = y + kFirst,
       .color = kColor,
       .text  = dakt::format(
         "{} heap {}: ",
         (dakt::span(memory.memoryHeaps)[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U
           ? "Vidmem"
           : "Sysmem",
         i)});
    expected.push_back({.x    = kOffset,
                        .y    = y + kFirst,
                        .text = dakt::format(
                          "{}{:{}} MB used", Text, Heap.memoryUsed >> kShift, kEnd - Text.size())});
    y += kHeight;
  }

  items.check(item, y + kGap, expected, "memory heaps");
}

void checkThreads(ItemCheck& items) {
  constexpr auto kMake = [](int32t y, dakt::string_view label, dakt::string_view value) -> Row {
    constexpr uint32t kColor  = 0xFF40FF40U;
    constexpr int32t  kOffset = 132;
    return {.y = y, .color = kColor, .label = label, .offset = kOffset, .value = value};
  };

  // Chunks are an average, the wait is the longest of a frame
  constexpr auto       kCsSteps = dakt::to_array<Step>({
   {.counts = {{{.counter = Counter::kCsChunkCount, .value = 30U},
                {.counter = Counter::kCsSyncCount, .value = 1U},
                {.counter = Counter::kCsSyncTicks, .value = 700U}}}},
   {.elapsed = kLong,
    .counts  = {{{.counter = Counter::kCsChunkCount, .value = 11U},
                 {.counter = Counter::kCsIdleTicks, .value = 750'500'000U}}},
    .what    = "command stream thread",
    .height  = 64,
    .rows    = {{kMake(16, "CS chunks:", "20"),
                 kMake(36, "CS syncs:", "1 (0.7 ms)"),
                 kMake(56, "CS load:", "24%")}}},
  });

  hud::HudCsThreadItem cs(items.device());
  items.run(cs, kCsSteps);

  // More idle time than there was
  constexpr auto      kGpuSteps = dakt::to_array<Step>({
   {.elapsed = kLong},
   {.elapsed = kLong,
    .counts  = {{{.counter = Counter::kGpuIdleTicks, .value = 2'000'000'000U}}},
    .what    = "GPU load",
    .height  = 24,
    .rows    = {{{.y = 16, .color = 0xFF408040U, .label = "GPU:", .offset = 60, .value = "0%"}}}},
  });

  hud::HudGpuLoadItem gpu(items.device());
  items.run(gpu, kGpuSteps);
}

void checkCompiler(ItemCheck& items) {
  constexpr auto kText = [](dakt::string_view text) -> dakt::array<Row, kMaxRows> {
    constexpr int32t kFromBottom = -20;
    return {{{.y = kFromBottom, .value = text}}};
  };

  constexpr auto               kSteps = dakt::to_array<Step>({
   {.what = "nothing is compiled"},
   {.counts = {{{.counter = Counter::kPipeTasksTotal, .value = 200U}}},
    .what   = "shaders are compiled",
    .rows   = kText("Compiling shaders...")},
   // The percentage only shows up if it takes a while
   {.counts = {{{.counter = Counter::kPipeTasksDone, .value = 50U}}},
    .what   = "no percentage yet",
    .rows   = kText("Compiling shaders...")},
   {.elapsed = microseconds(310'000),
    .what    = "percentage",
    .rows    = kText("Compiling shaders... (25%)")},
   // Stays long enough to be read
   {.counts = {{{.counter = Counter::kPipeTasksDone, .value = 150U}}},
    .what   = "just done",
    .rows   = kText("Compiling shaders... (100%)")},
   {.elapsed = microseconds(1'510'000), .what = "disappears"},
   // More than half is done before it has taken a while
   {.counts = {{{.counter = Counter::kPipeTasksTotal, .value = 10U},
                {.counter = Counter::kPipeTasksDone, .value = 6U}}}},
   {.elapsed = microseconds(310'000),
    .what    = "almost done from the start",
    .rows    = kText("Compiling shaders...")},
   // Once that has disappeared, only new tasks count
   {.counts = {{{.counter = Counter::kPipeTasksDone, .value = 4U}}}},
   {.elapsed = microseconds(1'510'000), .what = "disappears again"},
   {.counts = {{{.counter = Counter::kPipeTasksTotal, .value = 100U},
                {.counter = Counter::kPipeTasksDone, .value = 10U}}}},
   {.elapsed = microseconds(310'000),
    .what    = "percentage of the new tasks",
    .rows    = kText("Compiling shaders... (10%)")},
  });

  hud::HudCompilerActivityItem item(items.device());
  items.run(item, kSteps);
}

void run(test::Checker& checker) {
  fake::install();

  {
    ItemCheck        items(checker);
    hud::HudRenderer renderer(items.device());
    checkSet(checker, renderer);
    checkInfo(items);
    checkFps(checker, items);
    checkSubmissions(items);
    checkDrawCalls(items);
    checkPipelines(items);
    checkDescriptors(items);
    checkMemory(items);
    checkThreads(items);
    checkCompiler(items);
  }

  checker.check(test::fake::cmd::isClean(), "Vulkan is used correctly");
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;
    dakt::swvk::run(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
