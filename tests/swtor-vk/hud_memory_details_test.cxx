/// @file hud_memory_details_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the picture of the memory chunks on a fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <hud/hud_memory_details.hxx>
#include <hud/hud_renderer.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_hud.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake               = test::fake::hud;
namespace pipelines          = test::fake::pipeline;

using Item                   = hud::HudMemoryDetailsItem;
using Chunks                 = dakt::vector<SwvkMemoryChunkStats>;

constexpr VkExtent2D kExtent = {.width = 640U, .height = 360U};
constexpr int32t     kLeft   = -564;
constexpr int32t     kRow    = 34;
/// 256 MiB, which are 258 pixels
constexpr uint16t kLargeSize = 4'096U;
constexpr int32t  kLargeStep = 258 + 6;

auto              makeChunk(uint16t pages, bool mapped) -> SwvkMemoryChunkStats {
  SwvkMemoryChunkStats result;
  result.pageCount = pages;
  result.mapped    = mapped;
  return result;
}

void checkArrangement(test::Checker& checker) {
  const auto Check = [&checker](const Chunks&                    chunks,
                                const dakt::vector<hud::HudPos>& positions,
                                int32t                           height,
                                dakt::string_view                what) -> void {
    const Item::ChunkLayout Layout = Item::arrangeChunks(chunks, kLeft);
    checker.check(Layout.positions == positions && Layout.height == height, what);
  };

  const auto Large = makeChunk(kLargeSize, false);

  Check({}, {}, 0, "no chunks");
  Check({Large}, {{}}, kRow, "one chunk");
  Check(
    {
     Large, Large
  },
    {{}, {.x = kLargeStep, .y = 0}},
    kRow,
    "two chunks in a row");
  Check(
    {
     Large, Large, Large
  },
    {{}, {.x = kLargeStep, .y = 0}, {.x = 0, .y = kRow}},
    2 * kRow,
    "a chunk that does not fit");
  // 1 to 16 pages share a pixel, the border has two, and there are six between chunks
  constexpr uint16t kPage  = 16U;
  constexpr int32t  kStep1 = 1 + 2 + 6;
  constexpr int32t  kStep2 = 2 + 2 + 6;

  Check(
    {
     makeChunk(1U, false), makeChunk(kPage + 1U, false), makeChunk(kPage, false)
  },
    {{}, {.x = kStep1, .y = 0}, {.x = kStep1 + kStep2, .y = 0}},
    kRow,
    "width of small chunks");
  Check(
    {
     makeChunk(kPage, false),
     makeChunk(kPage, true),
     makeChunk(kPage, true),
     makeChunk(kPage, false)
  },
    {{}, {.x = 0, .y = kRow}, {.x = kStep1, .y = kRow}, {.x = 0, .y = 2 * kRow}},
    3 * kRow,
    "mapped chunks have rows of their own");

  // The space ends 8 pixels before the edge, which two chunks can use up exactly
  constexpr uint16t kRest = (556 - kLargeStep - 2) * kPage;
  Check(
    {
     Large, makeChunk(kRest, false)
  },
    {{}, {.x = kLargeStep, .y = 0}},
    kRow,
    "exact fit");
  Check(
    {
     Large, makeChunk(kRest + 1U, false)
  },
    {{}, {.x = 0, .y = kRow}},
    2 * kRow,
    "one pixel too wide");
}

void checkText(test::Checker& checker) {
  constexpr VkMemoryPropertyFlags kLocal  = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
  constexpr VkMemoryPropertyFlags kMapped = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
  constexpr VkMemoryPropertyFlags kCached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

  constexpr uint32t               kBlue   = 0xFF804020U;
  constexpr uint32t               kYellow = 0xFF208080U;
  constexpr uint32t               kRed    = 0xFF202080U;
  constexpr uint32t               kGreen  = 0xFF208020U;
  constexpr uint32t               kGrey   = 0xFF201C18U;

  checker.check(Item::getChunkColor(kLocal, false) == kBlue, "video memory is blue");
  checker.check(Item::getChunkColor(kLocal | kMapped, true) == kYellow,
                "mapped video memory is yellow");
  checker.check(Item::getChunkColor(kMapped, true) == kRed, "system memory is red");
  checker.check(Item::getChunkColor(kMapped | kCached, true)
                  == kGreen
                  && Item::getChunkColor(kLocal | kMapped | kCached, true)
                  == kGreen,
                "cached memory is green");
  checker.check(Item::getChunkColor(kMapped, false)
                  == kGrey
                  && Item::getChunkColor(kMapped | kCached, false)
                  == kGrey,
                "system memory instead of video memory is grey");

  SwvkMemoryTypeStats type;
  type.properties.heapIndex         = 1U;
  type.chunkCount                   = 1U;

  constexpr VkDeviceSize kCapacity0 = 64U << 20U;
  constexpr VkDeviceSize kCapacity1 = 16U << 20U;
  constexpr VkDeviceSize kUsed0     = 900U << 10U;
  constexpr VkDeviceSize kUsed1     = 200U << 10U;
  constexpr usize        kTypeIndex = 10U;

  Chunks                 chunks(2U);
  chunks[0U].capacity = kCapacity0;
  chunks[0U].used     = kUsed0;
  chunks[1U].capacity = kCapacity1;
  chunks[1U].used     = kUsed1;

  checker.check(Item::formatHeadline(3U, type, dakt::span(chunks).first(1U))
                  == "Mem type 3 [1]: 1 chunk (64 MB, 900 kB used)",
                "a single chunk");
  type.chunkCount = 2U;
  checker.check(Item::formatHeadline(kTypeIndex, type, chunks)
                  == "Mem type 10 [1]: 2 chunks (80 MB, 1 MB used)",
                "several chunks");
}

void checkDraws(test::Checker& checker) {
  const fake::Stage   Stage;
  const Rc<SwvkImage> Image = fake::createImage(*Stage.device(), VK_FORMAT_B8G8R8A8_UNORM, kExtent);
  const auto          View  = fake::createView(*Image, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  const auto          Presenter = fake::createPresenter(Stage.device());
  const auto          Key       = hud::HudRenderer::getPipelineKey(View);
  const auto          Start     = HighResolutionClock::now();

  hud::HudRenderer    renderer(Stage.device());
  Item                item(Stage.device());

  const auto          Draw = [&]() -> void {
    const hud::HudPos Next = item.render(Stage.list(), Key, renderer, {});
    checker.check(Next == hud::HudPos(), "the item does not take up space");
  };

  Draw();
  checker.check(renderer.textDraws().empty() && pipelines::createdCount() == 0U,
                "nothing before the first update");

  item.update(*Presenter, Start);

  SwvkMemoryAllocationStats stats;
  static_cast<void>(Stage.device()->getMemoryAllocationStats(stats));
  const auto Types =
    dakt::ranges::count_if(stats.memoryTypes, [](const SwvkMemoryTypeStats& type) -> bool {
      return type.chunkCount != 0U;
    });

  Draw();

  // Two pipelines with the same layout draw all chunks each
  constexpr dakt::string_view kNames = "BindDescriptorSets2KHR PushConstants2KHR BindPipeline Draw "
                                       "BindPipeline Draw";
  const dakt::string          Expected = dakt::format("Draw(4, {}, 0, 0)", stats.chunks.size());

  // Without a render pass, all commands are found with the others
  const auto Commands                  = fake::Stage::commands(true);
  checker.check(
    fake::Stage::names(true).contains(kNames) && dakt::ranges::count(Commands, Expected) == 2,
    "all chunks are drawn");
  checker.check(Types
                  != 0
                  && fake::linesOf(renderer).size()
                  == static_cast<usize>(Types)
                  && fake::linesOf(renderer).back().x
                  == kLeft,
                "a headline per memory type");
  checker.check(pipelines::createdCount() == 2U, "two pipelines");
  Stage.submit();

  Draw();
  checker.check(pipelines::createdCount() == 2U, "the pipelines are used again");
  Stage.submit();
}

void run(test::Checker& checker) {
  fake::install();
  checkArrangement(checker);
  checkText(checker);
  checkDraws(checker);
  checker.check(pipelines::liveCount() == 0U && !pipelines::wasDestroyedTwice(),
                "pipelines are destroyed");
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
