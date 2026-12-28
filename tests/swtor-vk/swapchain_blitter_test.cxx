/// @file swapchain_blitter_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the pipelines and commands of the swap chain blitter on a fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <format>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <hud/hud.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_hud.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <support/fake_vulkan_renderpass.hxx>
#include <support/fake_vulkan_shader.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/shaders/cursor_frag.hxx>
#include <swtor-vk/shaders/cursor_vert.hxx>
#include <swtor-vk/shaders/present_blit_frag.hxx>
#include <swtor-vk/shaders/present_frag.hxx>
#include <swtor-vk/shaders/present_ms_blit_frag.hxx>
#include <swtor-vk/shaders/present_ms_frag.hxx>
#include <swtor-vk/shaders/present_vert.hxx>
#include <swtor-vk/swapchain_blitter.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake                      = test::fake::hud;
namespace passes                    = test::fake::renderpass;
namespace pipelines                 = test::fake::pipeline;
namespace shader                    = test::fake::shader;

using Constants                     = dakt::map<uint32t, uint32t>;

constexpr VkExtent2D      kExtent   = {.width = 64U, .height = 32U};
constexpr VkExtent2D      kOther    = {.width = 80U, .height = 32U};
constexpr VkExtent2D      kCursor   = {.width = 8U, .height = 4U};

constexpr VkFormat        kBgra     = VK_FORMAT_B8G8R8A8_UNORM;
constexpr VkFormat        kSrgbBgra = VK_FORMAT_B8G8R8A8_SRGB;
constexpr VkColorSpaceKHR kSrgb     = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
constexpr VkColorSpaceKHR kScRgb    = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
constexpr VkColorSpaceKHR kHdr10    = VK_COLOR_SPACE_HDR10_ST2084_EXT;
constexpr VkColorSpaceKHR kNone     = VK_COLOR_SPACE_PASS_THROUGH_EXT;

/// @brief Everything that decides about the pipeline
struct Options {
    VkFormat              srcFormat  = kBgra;
    VkSampleCountFlagBits srcSamples = VK_SAMPLE_COUNT_1_BIT;
    VkColorSpaceKHR       srcSpace   = kSrgb;
    VkFormat              dstFormat  = kBgra;
    VkColorSpaceKHR       dstSpace   = kSrgb;
    bool                  scaled     = false;
    bool                  gamma      = false;
    bool                  hud        = false;
    bool                  cursor     = false;
};

/// @returns Whether HUD and cursor are a part of the pixel shader
auto isComposited(const Options& options) -> bool {
  return options.dstSpace
         == kHdr10
         || options.dstSpace
         == kNone
         || (options.dstSpace == kSrgb && options.dstFormat != kSrgbBgra);
}

/// @brief A blitter with everything that can be turned on
class Presentation {

  public:
    explicit Presentation(const fake::DeviceOptions& deviceOptions = {})
        : m_stage(deviceOptions) {
      ::SetEnvironmentVariableA("SWVK_HUD", "version");
      m_hud     = makeRc<hud::Hud>(m_stage.device());
      m_blitter = makeRc<SwvkSwapchainBlitter>(m_stage.device());
    }

    ~Presentation()                                                    = default;

    Presentation(const Presentation&)                                  = delete;
    Presentation(Presentation&&)                                       = delete;
    auto               operator=(const Presentation&) -> Presentation& = delete;
    auto               operator=(Presentation&&) -> Presentation&      = delete;

    [[nodiscard]] auto stage() const noexcept -> const fake::Stage& { return m_stage; }

    [[nodiscard]] auto blitter() const noexcept -> SwvkSwapchainBlitter& { return *m_blitter; }

    [[nodiscard]] auto target() const noexcept -> const Rc<SwvkImage>& { return m_target; }

    void               setGamma(bool enabled) const {
      constexpr dakt::array<SwvkGammaCp, 4U> kRamp = {};
      m_blitter->setGammaRamp(enabled ? dakt::span<const SwvkGammaCp>(kRamp)
                                      : dakt::span<const SwvkGammaCp>());
    }

    void setCursor(bool     enabled,
                   VkRect2D rect = {
                    .offset = {.x = 2, .y = 3},
                      .extent = kCursor
    }) const {
      constexpr dakt::array<uint32t, 32U> kTexels = {};
      m_blitter->setCursorPos(rect);
      m_blitter->setCursorTexture(enabled ? kCursor : VkExtent2D(),
                                  VK_FORMAT_B8G8R8A8_SRGB,
                                  dakt::as_bytes(dakt::span(kTexels)));
    }

    void present(const Options& options, VkRect2D dstRect = {}, VkRect2D srcRect = {}) {
      SwvkDevice& device = *m_stage.device();

      const auto  Source =
        fake::createImage(device, options.srcFormat, kExtent, options.srcSamples, options.srcSpace);
      m_target = fake::createImage(device,
                                   options.dstFormat,
                                   options.scaled ? kOther : kExtent,
                                   VK_SAMPLE_COUNT_1_BIT,
                                   options.dstSpace);

      m_blitter->present(m_stage.list(),
                         options.hud ? m_hud : nullptr,
                         {},
                         fake::createView(*m_target, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT),
                         dstRect,
                         fake::createView(*Source, VK_IMAGE_USAGE_SAMPLED_BIT),
                         srcRect);
    }

  private:
    fake::Stage              m_stage;
    Rc<hud::Hud>             m_hud;
    Rc<SwvkSwapchainBlitter> m_blitter;
    Rc<SwvkImage>            m_target;
};

void checkKeys(test::Checker& checker) {
  constexpr SwvkSwapchainPipelineKey kKey = {
   .srcSpace   = kSrgb,
   .srcSamples = VK_SAMPLE_COUNT_4_BIT,
   .dstSpace   = kSrgb,
   .dstFormat  = kBgra,
  };

  // One difference each, and none in the last one
  constexpr usize                        kKeyCount = 10U;
  dakt::vector<SwvkSwapchainPipelineKey> keys(kKeyCount, kKey);

  usize                                  i = 0U;
  keys[i++].srcSpace                       = kScRgb;
  keys[i++].srcSamples                     = VK_SAMPLE_COUNT_1_BIT;
  keys[i++].dstSpace                       = kHdr10;
  keys[i++].dstFormat                      = kSrgbBgra;
  keys[i++].srcIsSrgb                      = true;
  keys[i++].needsBlit                      = true;
  keys[i++].needsGamma                     = true;
  keys[i++].compositeHud                   = true;
  keys[i++].compositeCursor                = true;

  dakt::set<usize> hashes;

  for (const SwvkSwapchainPipelineKey& key : keys) {
    hashes.insert(key.hash());
    checker.check(key.eq(kKey) == (&key == &keys.back()), "keys are equal if all members are");
  }

  checker.check(hashes.size() == keys.size() && kKey.hash() == keys.back().hash(),
                "hashes depend on all members");

  constexpr SwvkCursorPipelineKey kCursorKey = {.dstSpace = kSrgb, .dstFormat = kBgra};
  checker.check(kCursorKey.eq({.dstSpace = kSrgb, .dstFormat = kBgra})
                  && !kCursorKey.eq({.dstSpace = kScRgb, .dstFormat = kBgra})
                  && !kCursorKey.eq({.dstSpace = kSrgb, .dstFormat = kSrgbBgra}),
                "keys of the cursor");
}

/// @returns Specialization constants for the pixel shader
auto expectedConstants(const Options& options) -> Constants {
  const bool bHud              = options.hud && isComposited(options);
  const bool bCursor           = options.cursor && isComposited(options);
  // Nothing has to be converted
  const bool        bDirect    = options.srcSpace
                                 == options.dstSpace
                                 && options.srcSamples
                                 == VK_SAMPLE_COUNT_1_BIT
                                 && !bHud
                                 && !bCursor;

  constexpr uint32t kDstIsSrgb = 5U;
  constexpr uint32t kHud       = 6U;
  constexpr uint32t kCursorBit = 7U;

  return {
   {        0U,                 static_cast<uint32t>(options.srcSamples)},
   {        1U,     options.gamma && options.srcSpace == kSrgb ? 1U : 0U},
   {        2U, static_cast<uint32t>(bDirect ? kNone : options.srcSpace)},
   {        3U,                 options.srcFormat == kSrgbBgra ? 1U : 0U},
   {        4U, static_cast<uint32t>(bDirect ? kNone : options.dstSpace)},
   {kDstIsSrgb,                 options.dstFormat == kSrgbBgra ? 1U : 0U},
   {      kHud,                                           bHud ? 1U : 0U},
   {kCursorBit,                                        bCursor ? 1U : 0U},
  };
}

/// @returns The code of the pixel shader
auto expectedShader(const Options& options) -> dakt::span<const uint32t> {
  if (options.srcSamples == VK_SAMPLE_COUNT_1_BIT) {
    return options.scaled ? dakt::span<const uint32t>(shaders::kPresentBlitFrag)
                          : dakt::span<const uint32t>(shaders::kPresentFrag);
  }

  return options.scaled ? dakt::span<const uint32t>(shaders::kPresentMsBlitFrag)
                        : dakt::span<const uint32t>(shaders::kPresentMsFrag);
}

/// @returns The pipeline with a vertex shader that was created last
auto findPipeline(dakt::span<const uint32t> vertexShader) -> VkPipeline {
  for (usize i = pipelines::state().order.size(); i != 0U; i--) {
    const VkPipeline Handle = pipelines::state().order[i - 1U];
    const auto&      stages = shader::pipelineOf(Handle).stages;

    if (!stages.empty() && dakt::ranges::equal(stages.front().code, vertexShader)) {
      return Handle;
    }
  }

  return VK_NULL_HANDLE;
}

/// @returns Whether a pipeline blends colors that are multiplied with alpha, or not at all
auto isBlendState(const pipelines::Record& record, bool blends) -> bool {
  constexpr VkColorComponentFlags kAll = VK_COLOR_COMPONENT_R_BIT
                                         | VK_COLOR_COMPONENT_G_BIT
                                         | VK_COLOR_COMPONENT_B_BIT
                                         | VK_COLOR_COMPONENT_A_BIT;

  if (record.attachments.size() != 1U || record.attachments[0U].colorWriteMask != kAll) {
    return false;
  }

  const VkPipelineColorBlendAttachmentState& state = record.attachments[0U];

  if (!blends) {
    return state.blendEnable == VK_FALSE;
  }

  return state.blendEnable
         != VK_FALSE
         && state.srcColorBlendFactor
         == VK_BLEND_FACTOR_ONE
         && state.dstColorBlendFactor
         == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA
         && state.colorBlendOp
         == VK_BLEND_OP_ADD
         && state.srcAlphaBlendFactor
         == VK_BLEND_FACTOR_ONE
         && state.dstAlphaBlendFactor
         == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA
         && state.alphaBlendOp
         == VK_BLEND_OP_ADD;
}

void checkPipeline(test::Checker&            checker,
                   VkPipeline                pipeline,
                   dakt::span<const uint32t> code,
                   VkFormat                  format,
                   const Constants&          constants,
                   bool                      isCursor) {
  const pipelines::Record& record = pipelines::recordOf(pipeline);
  const auto&              stages = shader::pipelineOf(pipeline).stages;

  checker.check(stages.size() == 2U && dakt::ranges::equal(stages[1U].code, code), "pixel shader");
  checker.check(record.stages.size()
                  == 2U
                  && record.stages[0U].second.empty()
                  && record.stages[1U].second
                  == constants,
                "specialization constants");
  checker.check(record.colorFormats == dakt::vector<VkFormat>{format}, "format of the target");
  checker.check(
    record.inputAssembly.has_value()
      && record.inputAssembly->topology
      == (isCursor ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST),
    "topology");
  checker.check(isBlendState(record, isCursor), "blending");
  checker.check(record.multisampleState().rasterizationSamples
                  == VK_SAMPLE_COUNT_1_BIT
                  && !record.depthStencil.has_value(),
                "no samples and no depth");
}

/// @returns Every combination of the options
auto makeOptions() -> dakt::vector<Options> {
  struct Target {
      VkFormat        format;
      VkColorSpaceKHR space;
  };

  constexpr auto        kTargets  = dakt::to_array<Target>({
   {                             .format = kBgra,  .space = kSrgb},
   {                         .format = kSrgbBgra,  .space = kSrgb},
   {     .format = VK_FORMAT_R16G16B16A16_SFLOAT, .space = kScRgb},
   {.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32, .space = kHdr10},
  });

  constexpr uint32t     kSwitches = 5U;
  dakt::vector<Options> result;

  for (const Target& target : kTargets) {
    for (const VkSampleCountFlagBits Samples :
         {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_8_BIT}) {
      for (const VkColorSpaceKHR Space : {kSrgb, kScRgb}) {
        for (uint32t i = 0U; i < (1U << kSwitches); i++) {
          result.push_back({.srcFormat  = (i & 1U) != 0U ? kSrgbBgra : kBgra,
                            .srcSamples = Samples,
                            .srcSpace   = Space,
                            .dstFormat  = target.format,
                            .dstSpace   = target.space,
                            .scaled     = ((i >> 1U) & 1U) != 0U,
                            .gamma      = ((i >> 2U) & 1U) != 0U,
                            .hud        = ((i >> 3U) & 1U) != 0U,
                            .cursor     = ((i >> 4U) & 1U) != 0U});
        }
      }
    }
  }

  return result;
}

void checkPipelines(test::Checker& checker) {
  Presentation          presentation;
  dakt::set<VkPipeline> found;
  usize                 expected = 0U;

  for (const Options& options : makeOptions()) {
    const usize Before = pipelines::createdCount();
    presentation.setGamma(options.gamma);
    presentation.setCursor(options.cursor);
    presentation.present(options);

    // Whether the shader blends HUD and cursor does not matter if it does not do it
    const bool bNew = isComposited(options) || (!options.hud && !options.cursor);

    if (bNew) {
      expected                  += 1U;
      const VkPipeline Pipeline  = findPipeline(shaders::kPresentVert);
      checker.check(found.insert(Pipeline).second, "another key needs another pipeline");
      checkPipeline(checker,
                    Pipeline,
                    expectedShader(options),
                    options.dstFormat,
                    expectedConstants(options),
                    false);
    }

    if (options.cursor && !isComposited(options)) {
      checkPipeline(checker,
                    findPipeline(shaders::kCursorVert),
                    shaders::kCursorFrag,
                    options.dstFormat,
                    {
                     {0U,   static_cast<uint32t>(options.dstSpace)},
                     {1U, options.dstFormat == kSrgbBgra ? 1U : 0U}
      },
                    true);
    }

    const usize After = pipelines::createdCount();
    presentation.present(options);
    checker.check(pipelines::createdCount() == After && After >= Before,
                  "equal keys use the same pipeline");
    presentation.stage().submit();
  }

  checker.check(found.size() == expected, "number of pipelines");
}

void checkFailure(test::Checker& checker) {
  const usize Live = [&checker]() -> usize {
    Presentation presentation;
    pipelines::state().shouldFail = [](const pipelines::Record& /*record*/) -> bool {
      return true;
    };
    bool isThrown = false;

    try {
      presentation.present({});
    } catch (const SwvkError&) {
      isThrown = true;
    }

    checker.check(isThrown, "a pipeline that cannot be created throws");
    pipelines::state().shouldFail = {};
    presentation.stage().submit();
    presentation.setCursor(true);
    presentation.present({.dstFormat = kSrgbBgra, .hud = true});
    presentation.stage().submit();
    return pipelines::liveCount();
  }();

  checker.check(Live != 0U && pipelines::liveCount() == 0U && !pipelines::wasDestroyedTwice(),
                "all pipelines are destroyed once");
}

/// Commands of the parts of a frame
constexpr dakt::string_view kUpload = "PipelineBarrier2 CopyBufferToImage2 PipelineBarrier2 ";
constexpr dakt::string_view kBegin  = "PipelineBarrier2 BeginRendering ";
constexpr dakt::string_view kBlit   = "SetViewportWithCount SetScissorWithCount BindPipeline "
                                      "BindDescriptorSets2KHR PushConstants2KHR Draw ";
constexpr dakt::string_view kHud    = "SetViewportWithCount SetScissorWithCount BindPipeline "
                                      "BindDescriptorSets2KHR PushConstants2KHR DrawIndirect ";
constexpr dakt::string_view kEnd    = "EndRendering PipelineBarrier2";

/// @brief What a frame has
struct Parts {
    bool composite = false;
    bool gamma     = false;
    bool hud       = false;
    bool cursor    = false;
};

/// @param parts What the frame has
/// @param isFirst Whether the textures have to be uploaded
auto expectedCommands(const Parts& parts, bool isFirst) -> dakt::string {
  dakt::string result;
  result += isFirst && parts.gamma ? kUpload : "";
  result += isFirst && parts.cursor ? kUpload : "";

  if (parts.hud && parts.composite) {
    result += dakt::format("{}{}EndRendering PipelineBarrier2 ", kBegin, kHud);
  }

  result += kBegin;
  result += kBlit;

  if (!parts.composite) {
    result += parts.hud ? kHud : "";
    result += parts.cursor ? kBlit : "";
  }

  result += kEnd;
  return result;
}

void checkCommands(test::Checker& checker) {
  constexpr uint32t kCombinations = 16U;
  Presentation      presentation;

  for (uint32t i = 0U; i < kCombinations; i++) {
    const Parts Used = {.composite = (i & 1U) != 0U,
                        .gamma     = ((i >> 1U) & 1U) != 0U,
                        .hud       = ((i >> 2U) & 1U) != 0U,
                        .cursor    = ((i >> 3U) & 1U) != 0U};

    presentation.setGamma(Used.gamma);
    presentation.setCursor(Used.cursor);

    for (const bool bFirst : {true, false}) {
      presentation.present({.dstFormat = Used.composite ? kBgra : kSrgbBgra, .hud = Used.hud});
      checker.check(fake::Stage::names() == expectedCommands(Used, bFirst), "commands of a frame");
      presentation.stage().submit();
    }
  }
}

/// @returns The argument of the last command with a name
auto argumentsOf(dakt::string_view name) -> dakt::string {
  dakt::string result;

  for (const dakt::string& command : fake::Stage::commands()) {
    if (command.starts_with(dakt::format("{}(", name))) {
      result = command.substr(name.size());
    }
  }

  return result;
}

/// @returns Words in the text of a command that ends with bytes
auto wordsOf(const dakt::string& arguments, usize count) -> dakt::vector<uint32t> {
  constexpr usize       kDigits = 8U;
  constexpr int         kHex    = 16;
  const usize           End     = arguments.find_last_of("0123456789abcdef") + 1U;
  dakt::vector<uint32t> result;

  for (usize i = 0U; i < count; i++) {
    const dakt::string Digits = arguments.substr(End - ((count - i) * kDigits), kDigits);
    result.push_back(dakt::byteswap(static_cast<uint32t>(dakt::stoul(Digits, nullptr, kHex))));
  }

  return result;
}

void checkRects(test::Checker& checker) {
  constexpr VkRect2D kTarget = {
   .offset = {    .x = -10,        .y = 8},
     .extent = {.width = 40U, .height = 60U}
  };
  constexpr VkRect2D kSource = {
   .offset = {      .x = 4,        .y = 5},
     .extent = {.width = 20U, .height = 10U}
  };
  constexpr VkRect2D kOutside = {
   .offset = {    .x = 64,       .y = 0},
     .extent = {.width = 8U, .height = 8U}
  };
  // Both rectangles and that of the cursor. The samplers follow.
  constexpr auto kRectWords = dakt::to_array<uint32t>(
    {4U, 5U, 20U, 10U, ~0U - 9U, 8U, 2U, 3U, kCursor.width, kCursor.height});
  constexpr usize kPushWords = kRectWords.size() + 2U;

  const Options   Plain;
  Presentation    presentation;
  presentation.setCursor(true);

  // The shader gets the rectangles as they are, and only the visible part is drawn
  presentation.present(Plain, kTarget, kSource);

  checker.check(argumentsOf("SetViewportWithCount") == "([{-10, 8, 40, 60, 0, 0}])", "viewport");
  checker.check(argumentsOf("SetScissorWithCount").contains("{{0, 8}, {30, 24}}"), "scissor");

  const auto Words = wordsOf(argumentsOf("PushConstants2KHR"), kPushWords);
  checker.check(dakt::ranges::equal(dakt::span(Words).first(kRectWords.size()), kRectWords),
                "rectangles for the shader");

  const passes::Pass& partial = passes::state().passes.back();
  checker.check(partial.area.extent.width
                  == kExtent.width
                  && partial.area.extent.height
                  == kExtent.height
                  && partial.colors[0U].loadOp
                  == VK_ATTACHMENT_LOAD_OP_CLEAR
                  && partial.colors[0U].storeOp
                  == VK_ATTACHMENT_STORE_OP_STORE,
                "what is around the rectangle is cleared");
  presentation.stage().submit();

  // A cursor that is scaled has another sampler
  presentation.setCursor(true, {.offset = {}, .extent = kExtent});
  presentation.present({});
  const auto Scaled = wordsOf(argumentsOf("PushConstants2KHR"), kPushWords);
  checker.check(Scaled[kPushWords - 1U]
                  != Words[kPushWords - 1U]
                  && Scaled[kPushWords - 2U]
                  == Words[kPushWords - 2U],
                "sampler of the cursor");
  checker.check(passes::state().passes.back().colors[0U].loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                "nothing is cleared if everything is covered");
  presentation.stage().submit();

  // Nothing is visible, which still leaves the background
  presentation.present(Plain, kOutside);
  checker.check(fake::Stage::names() == dakt::format("{}{}", kBegin, kEnd), "nothing to draw");
  presentation.stage().submit();
}

/// @brief Debug regions have to be ended in the command buffer they were begun in
void checkLabels(test::Checker& checker) {
  Presentation presentation({.debug = "capture"});
  presentation.setCursor(true);

  for (const VkFormat Format : {kBgra, kSrgbBgra}) {
    for (const int32t Offset : {0, 100}) {
      const Options  Used   = {.dstFormat = Format, .hud = true};
      const VkRect2D Target = {
       .offset = {.x = Offset, .y = 0},
         .extent = kCursor
      };
      presentation.present(Used, Target);

      const auto Commands = fake::Stage::commands();
      const auto Count    = [&Commands](dakt::string_view name) -> int64t {
        return dakt::ranges::count_if(Commands, [name](const dakt::string& command) -> bool {
          return command.starts_with(name);
        });
      };

      // The context keeps one open for the whole command list
      checker.check(Count("BeginDebugUtilsLabelEXT") == Count("EndDebugUtilsLabelEXT") + 1,
                    "every debug label is ended");
      checker.check(Count("BeginDebugUtilsLabelEXT(Swapchain blit)")
                      == (Offset == 0 ? 1 : 0)
                      && Count("BeginDebugUtilsLabelEXT(HUD)")
                      == 1
                      && Count("BeginDebugUtilsLabelEXT(HUD render)")
                      == (Format == kBgra ? 1 : 0)
                      && Count("BeginDebugUtilsLabelEXT(Software cursor)")
                      == (Format == kBgra ? 0 : 1),
                    "names of the debug labels");
      presentation.stage().submit();
    }
  }
}

void run(test::Checker& checker) {
  fake::install();
  checkKeys(checker);
  checkPipelines(checker);
  checkFailure(checker);
  checkCommands(checker);
  checkRects(checker);
  checkLabels(checker);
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
