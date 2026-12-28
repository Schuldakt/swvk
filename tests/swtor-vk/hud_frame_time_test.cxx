/// @file hud_frame_time_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the graph of the frame times on a fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <format>
#include <string>
#include <string_view>

#include <hud/hud_frame_time.hxx>
#include <hud/hud_renderer.hxx>
#include <hud/shaders/time_eval_comp.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_hud.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <support/fake_vulkan_shader.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake      = test::fake::hud;
namespace pipelines = test::fake::pipeline;

using fake::Line;
using Item                      = hud::HudFrameTimeItem;

constexpr VkExtent2D  kExtent   = {.width = 640U, .height = 360U};
constexpr uint32t     kColor    = 0xFF4040FFU;
constexpr uint32t     kFontSize = 12U;
constexpr hud::HudPos kPosition = {.x = 3, .y = 4};

/// @returns Number of commands with a text in them
auto count(dakt::string_view text, bool isInit) -> int64t {
  return dakt::ranges::count_if(
    fake::Stage::commands(isInit),
    [text](const dakt::string& command) -> bool { return command.contains(text); });
}

/// @returns Where the timestamp of the frame is copied to
auto getCopyOffset() -> usize {
  constexpr int kOffsetArgument = 4;

  for (const dakt::string& command : fake::Stage::commands(true)) {
    if (command.starts_with("CopyQueryPoolResults")) {
      usize begin = 0U;

      for (int i = 0; i < kOffsetArgument; i++) {
        begin = command.find(", ", begin) + 2U;
      }

      return dakt::stoul(command.substr(begin));
    }
  }

  return 0U;
}

void checkLayout(test::Checker& checker) {
  constexpr usize kUnit        = hud::kHudBufferAlignment;
  // Two timestamps, a number per frame, and three results. The rest has one unit each.
  constexpr uint32t kFrames    = 420U;
  constexpr usize   kDataSize  = (2U * sizeof(uint64t)) + ((kFrames + 3U) * sizeof(float));
  constexpr usize   kDataUnits = 7U;
  constexpr Item::BufferLayout kExpected = {.timestampSize   = kDataUnits * kUnit,
                                            .drawInfoOffset  = kDataUnits * kUnit,
                                            .drawInfoSize    = kUnit,
                                            .drawParamOffset = (kDataUnits + 1U) * kUnit,
                                            .drawParamSize   = kUnit,
                                            .textOffset      = (kDataUnits + 2U) * kUnit,
                                            .textSize        = kUnit,
                                            .totalSize       = (kDataUnits + 3U) * kUnit};
  static_assert(Item::kDataPointCount == kFrames && kDataSize <= kExpected.timestampSize);

  checker.check(Item::computeBufferLayout() == kExpected, "layout of the buffer");
}

void checkFrames(test::Checker& checker) {
  const fake::Stage   Stage;
  const Rc<SwvkImage> Image = fake::createImage(*Stage.device(), VK_FORMAT_B8G8R8A8_UNORM, kExtent);
  const auto          View  = fake::createView(*Image, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);

  hud::HudRenderer    renderer(Stage.device());
  Item                item(Stage.device());

  checker.check(pipelines::createdCount()
                  == 1U
                  && dakt::ranges::equal(
                    test::fake::shader::pipelineOf(pipelines::state().order[0U]).stages[0U].code,
                    shaders::kHudTimeEvalComp),
                "the compute pipeline is created with the item");

  const VkRenderingInfo Info       = {.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                      .pNext                = nullptr,
                                      .flags                = 0U,
                                      .renderArea           = {},
                                      .layerCount           = 1U,
                                      .viewMask             = 0U,
                                      .colorAttachmentCount = 0U,
                                      .pColorAttachments    = nullptr,
                                      .pDepthAttachment     = nullptr,
                                      .pStencilAttachment   = nullptr};

  usize                 firstPlace = 0U;

  for (uint32t frame = 0U; frame < Item::kDataPointCount + 2U; frame++) {
    const Rc<SwvkCommandList> List = Stage.list();
    List->cmdBeginRendering(SwvkCmdBuffer::kExecBuffer, Info);
    renderer.beginFrame(List, View, {});

    const hud::HudPos Next =
      item.render(List, hud::HudRenderer::getPipelineKey(View), renderer, kPosition);

    const auto Lines = dakt::to_array<Line>({
     { .x = 12, .y = -128, .color = kColor, .text = "min:", .size = kFontSize},
     {.x = 162, .y = -128, .color = kColor, .text = "max:", .size = kFontSize},
    });

    checker.check(Next == kPosition, "the item does not take up space");
    checker.check(dakt::ranges::equal(fake::linesOf(renderer), Lines), "labels of the numbers");

    renderer.flushDraws(List, View);
    renderer.endFrame(List);
    List->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);

    // Before the render pass: a timestamp, and the shader that evaluates it
    checker.check(
      fake::Stage::names(true).ends_with(
        "ResetQueryPool WriteTimestamp2 CopyQueryPoolResults PipelineBarrier2 BindPipeline "
        "BindDescriptorSets2KHR PushConstants2KHR Dispatch PipelineBarrier2")
        && count("Dispatch(1, 1, 1)", true)
        == 1,
      "commands before the render pass");
    checker.check(count("FillBuffer", true) == (frame == 0U ? 1 : 0), "the buffer is cleared once");

    // In it: the numbers, the graph and the labels
    checker.check(count("DrawIndirect", false) == 2 && count("Draw(4, 1, 0, 0)", false) == 1,
                  "draws");
    checker.check(count("Dispatch", false) == 0 && count("CopyQuery", false) == 0,
                  "nothing else in the render pass");

    // The timestamps of this frame and the last one take turns, and the shader is told the frame
    const uint32t Point = frame % Item::kDataPointCount;
    const usize   Place = getCopyOffset();
    firstPlace          = frame == 0U ? Place : firstPlace;

    checker.check(Place == firstPlace + (usize{Point % 2U} * sizeof(uint64t)),
                  "place of the timestamp");
    checker.check(count(dakt::format("{:08x}3c0080ffd20080ff", dakt::byteswap(Point)), true) == 1,
                  "arguments of the shader");

    // Position and size of the graph come before that
    checker.check(count(dakt::format("080088ffa4015000{:08x}", dakt::byteswap(Point)), false) == 1,
                  "arguments of the graph");

    Stage.submit();
  }

  checker.check(pipelines::createdCount() == 3U, "one pipeline each for shader, text and graph");
}

void checkNoQuery(test::Checker& checker) {
  constexpr int     kFailures = 4;

  const fake::Stage Stage;
  hud::HudRenderer  renderer(Stage.device());
  Item              item(Stage.device());

  test::fake::cmd::state().failures.createQueryPool = kFailures;
  const Rc<SwvkCommandList> List                    = Stage.list();
  checker.check(item.render(List, {}, renderer, kPosition)
                  == kPosition
                  && renderer.textDraws().empty()
                  && fake::Stage::commands(true).empty(),
                "nothing is shown without a query");
  test::fake::cmd::state().failures.createQueryPool = 0;
  Stage.submit();
}

void run(test::Checker& checker) {
  fake::install();
  checkLayout(checker);
  checkFrames(checker);
  checkNoQuery(checker);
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
