/// @file hud_renderer_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks how the HUD lays out and draws text, on a fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <hud/hud_renderer.hxx>
#include <hud/shaders/text_frag.hxx>
#include <hud/shaders/text_vert.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_hud.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <support/fake_vulkan_shader.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake      = test::fake::hud;
namespace memory    = test::fake::memory;
namespace pipelines = test::fake::pipeline;

using fake::Line;

constexpr VkExtent2D      kExtent    = {.width = 64U, .height = 32U};
constexpr uint32t         kRed       = 0xFF0000FFU;
constexpr uint32t         kSmallText = 12U;

constexpr hud::HudOptions kOptions   = {.scale = 2.0F, .opacity = 0.5F};

void                      checkLayout(test::Checker& checker) {
  constexpr usize                    kUnit = hud::kHudBufferAlignment;

  constexpr hud::HudTextBufferLayout kOne  = {.textSize       = kUnit,
                                              .drawInfoOffset = kUnit,
                                              .drawInfoSize   = kUnit,
                                              .drawArgsOffset = 2U * kUnit,
                                              .drawArgsSize   = kUnit,
                                              .totalSize      = hud::kHudBufferSizeAlignment};

  // As many entries of 16 bytes fill up one unit
  constexpr usize kEntries                 = 16U;

  checker.check(hud::HudRenderer::computeBufferLayout(1U, 1U) == kOne, "a single character");
  checker.check(hud::HudRenderer::computeBufferLayout(kUnit, kEntries) == kOne, "full units");

  constexpr hud::HudTextBufferLayout kMore = {.textSize       = 5U * kUnit,
                                              .drawInfoOffset = 5U * kUnit,
                                              .drawInfoSize   = 2U * kUnit,
                                              .drawArgsOffset = 7U * kUnit,
                                              .drawArgsSize   = 2U * kUnit,
                                              .totalSize      = 2U * hud::kHudBufferSizeAlignment};
  checker.check(hud::HudRenderer::computeBufferLayout((4U * kUnit) + 1U, kEntries + 1U) == kMore,
                "one more than fits");
}

void checkConstants(test::Checker& checker) {
  const auto Linear = hud::HudRenderer::getSpecConstants(
    {.format = VK_FORMAT_B8G8R8A8_UNORM, .colorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT});
  const auto Srgb = hud::HudRenderer::getSpecConstants({.format = VK_FORMAT_B8G8R8A8_SRGB});

  checker.check(Linear.dstSpace
                  == VK_COLOR_SPACE_HDR10_ST2084_EXT
                  && Linear.dstIsSrgb
                  == VK_FALSE
                  && Srgb.dstSpace
                  == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR
                  && Srgb.dstIsSrgb
                  == VK_TRUE,
                "specialization constants");

  const VkSpecializationInfo Info = hud::HudRenderer::getSpecInfo(Linear);
  const dakt::span           Entries(Info.pMapEntries, Info.mapEntryCount);
  checker.check(Info.pData
                  == &Linear
                  && Info.dataSize
                  == sizeof(Linear)
                  && Entries.size()
                  == 2U
                  && Entries[0U].constantID
                  == 0U
                  && Entries[0U].offset
                  == 0U
                  && Entries[1U].constantID
                  == 1U
                  && Entries[1U].offset
                  == sizeof(uint32t)
                  && Entries[1U].size
                  == sizeof(uint32t),
                "specialization info");

  constexpr hud::HudPipelineKey kKey = {.format = VK_FORMAT_B8G8R8A8_UNORM};
  checker.check(kKey.eq({.format = VK_FORMAT_B8G8R8A8_UNORM})
                  && !kKey.eq({.format = VK_FORMAT_B8G8R8A8_SRGB})
                  && !kKey.eq({.format     = VK_FORMAT_B8G8R8A8_UNORM,
                               .colorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT}),
                "pipeline keys");
}

/// @returns The memory of the text buffer, starting with its characters
auto findText(dakt::string_view text) -> dakt::span<const dakt::byte> {
  // The allocator puts all buffers into large ones, so this looks everywhere
  for (const auto& object : memory::state().memories) {
    if (object->mapPtr == nullptr) {
      continue;
    }

    const dakt::span Bytes(static_cast<const dakt::byte*>(object->mapPtr), object->size);

    for (usize offset  = 0U; offset + hud::kHudBufferSizeAlignment <= Bytes.size();
         offset       += hud::kHudBufferAlignment) {
      if (dakt::memcmp(&Bytes[offset], text.data(), text.size()) == 0) {
        return Bytes.subspan(offset);
      }
    }
  }

  return {};
}

/// @brief Draws a frame with some lines and checks what was written for the GPU
void checkFrame(test::Checker&           checker,
                const fake::Stage&       stage,
                hud::HudRenderer&        renderer,
                const Rc<SwvkImageView>& view,
                dakt::span<const Line>   lines) {
  const Rc<SwvkCommandList> List = stage.list();
  renderer.beginFrame(List, view, kOptions);

  for (const Line& line : lines) {
    renderer.drawText(line.size, {.x = line.x, .y = line.y}, line.color, line.text);
  }

  dakt::string text;

  for (const Line& line : lines) {
    text += line.text;
  }

  checker.check(dakt::ranges::equal(fake::linesOf(renderer), lines) && renderer.textData() == text,
                "the text is collected");

  const hud::HudPushConstants& args = renderer.getPushConstants();
  checker.check(args.surfaceSize.width
                  == kExtent.width
                  && args.surfaceSize.height
                  == kExtent.height
                  && args.scale
                  == kOptions.scale
                  && args.opacity
                  == kOptions.opacity,
                "shader arguments");

  renderer.flushDraws(List, view);
  renderer.endFrame(List);
  checker.check(renderer.textDraws().empty() && renderer.textData().empty(), "the text is gone");
}

void checkDraws(test::Checker& checker) {
  const fake::Stage   Stage;
  const Rc<SwvkImage> Image = fake::createImage(*Stage.device(), VK_FORMAT_B8G8R8A8_UNORM, kExtent);
  const auto          View  = fake::createView(*Image, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  hud::HudRenderer    renderer(Stage.device());

  // Nothing is drawn for empty text
  const Rc<SwvkCommandList> List = Stage.list();
  renderer.beginFrame(List, View, {});
  renderer.drawText(kSmallText, {}, kRed, "");
  renderer.flushDraws(List, View);
  checker.check(pipelines::createdCount() == 0U, "empty text");

  // The font is uploaded with the first frame, and both the buffer and the texture are waited for
  const auto Init = fake::Stage::commands(true);
  checker.check(fake::Stage::names(true).ends_with(
                  "PipelineBarrier2 CopyBuffer2 CopyBufferToImage2 PipelineBarrier2")
                  && Init.back().starts_with(
                    "PipelineBarrier2({[{4096, 4096, 4104, 6176}], [{4096, 4096, 4224, 6176, "),
                "upload of the font");
  Stage.submit();

  constexpr int32t kValueOffset = 100;
  renderer.drawValue({.x = 1, .y = 2}, kRed, "Label:", kValueOffset, "7");
  checker.check(dakt::ranges::equal(
                  fake::linesOf(renderer),
                  dakt::array{
                   Line{               .x = 1, .y = 2,           .color = kRed, .text = "Label:"},
                   Line{.x = 1 + kValueOffset, .y = 2, .color = hud::kHudWhite,      .text = "7"}
  }),
                "a label with a value");
  renderer.flushDraws(Stage.list(), View);
  Stage.submit();

  const auto Lines = dakt::to_array<Line>({
   {.x = 8, .y = 24, .color = hud::kHudWhite, .text = "SWVK"},
   {.x = -30, .y = -7, .color = kRed, .text = "ab", .size = kSmallText},
  });
  checkFrame(checker, Stage, renderer, View, Lines);

  // The characters, the parameters and the draws
  const auto Memory = findText("SWVKab");
  const auto Layout = hud::HudRenderer::computeBufferLayout(6U, Lines.size());
  checker.check(!Memory.empty(), "characters in the buffer");

  if (Memory.empty()) {
    return;
  }

  dakt::array<hud::HudTextDrawInfo, 2U>  infos = {};
  dakt::array<VkDrawIndirectCommand, 2U> draws = {};
  dakt::memcpy(infos.data(), Memory.subspan(Layout.drawInfoOffset).data(), sizeof(infos));
  dakt::memcpy(draws.data(), Memory.subspan(Layout.drawArgsOffset).data(), sizeof(draws));

  constexpr hud::HudTextDrawInfo kFirst  = {.textOffset = 0U,
                                            .textLength = 4U,
                                            .fontSize   = hud::kHudTextSize,
                                            .posX       = 8,
                                            .posY       = 24,
                                            .color      = hud::kHudWhite};
  constexpr hud::HudTextDrawInfo kSecond = {.textOffset = 4U,
                                            .textLength = 2U,
                                            .fontSize   = kSmallText,
                                            .posX       = -30,
                                            .posY       = -7,
                                            .color      = kRed};
  constexpr auto kDrawWords = dakt::to_array<uint32t>({24U, 1U, 0U, 0U, 12U, 1U, 0U, 0U});

  checker.check(infos[0U] == kFirst && infos[1U] == kSecond, "text parameters in the buffer");
  checker.check((dakt::bit_cast<dakt::array<uint32t, kDrawWords.size()>>(draws)) == kDrawWords,
                "draws in the buffer");

  const pipelines::Record& record = pipelines::last();
  checker.check(pipelines::createdCount()
                  == 1U
                  && record.colorFormats
                  == dakt::vector<VkFormat>{VK_FORMAT_B8G8R8A8_UNORM}
                  && record.attachments[0U].blendEnable
                  == VK_TRUE
                  && record.attachments[0U].srcColorBlendFactor
                  == VK_BLEND_FACTOR_ONE
                  && record.attachments[0U].dstColorBlendFactor
                  == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                "one pipeline that blends");

  const auto& stages = test::fake::shader::pipelineOf(pipelines::state().order.back()).stages;
  checker.check(dakt::ranges::equal(stages[0U].code, shaders::kHudTextVert)
                  && dakt::ranges::equal(stages[1U].code, shaders::kHudTextFrag),
                "shaders");
  Stage.submit();
}

/// @brief The buffer is only replaced if it is too small, and gets new memory for every frame
void checkDiscard(test::Checker& checker) {
  const fake::Stage    Stage;
  Rc<SwvkBuffer>       buffer;

  SwvkBufferCreateInfo info;
  info.size          = hud::kHudBufferSizeAlignment;
  info.usage         = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  info.stages        = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
  info.access        = VK_ACCESS_SHADER_READ_BIT;

  const auto Discard = [&]() -> bool {
    return hud::discardHudBuffer(*Stage.device(), Stage.list(), buffer, info);
  };

  checker.check(Discard() && buffer != nullptr && buffer->mapPtr(0U) != nullptr, "a new buffer");

  const Rc<SwvkBuffer> First   = buffer;
  const void*          pMemory = buffer->mapPtr(0U);

  constexpr usize      kOffset = 4U;
  constexpr usize      kSize   = 8U;
  constexpr auto       kExpected =
    dakt::to_array<uint8t>({0xFFU, 0xFFU, 0xFFU, 0xFFU, 'a', 'b', 'c', 0U, 0U, 0U, 0U, 0U, 0xFFU});

  dakt::memset(buffer->mapPtr(0U), ~0, info.size);
  hud::writeHudBuffer(
    *buffer, kOffset, kSize, dakt::as_bytes(dakt::span(dakt::string_view("abc"))));
  checker.check(dakt::memcmp(buffer->mapPtr(0U), kExpected.data(), kExpected.size()) == 0,
                "a part is filled up with zeros");

  checker.check(Discard() && buffer == First && buffer->mapPtr(0U) != pMemory,
                "other memory while the GPU uses the old one");

  info.size *= 2U;
  checker.check(Discard() && buffer != First && buffer->info().size == info.size,
                "a larger buffer");
  Stage.submit();
}

void run(test::Checker& checker) {
  fake::install();
  checkLayout(checker);
  checkConstants(checker);
  checkDraws(checker);
  checkDiscard(checker);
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
