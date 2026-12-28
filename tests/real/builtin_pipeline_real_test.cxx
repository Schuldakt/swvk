/// @file builtin_pipeline_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Creates the pipelines of the checked-in built-in shaders on the driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <iostream>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <hud/shaders/chunk_background_frag.hxx>
#include <hud/shaders/chunk_background_vert.hxx>
#include <hud/shaders/chunk_visualize_frag.hxx>
#include <hud/shaders/chunk_visualize_vert.hxx>
#include <hud/shaders/graph_frag.hxx>
#include <hud/shaders/graph_vert.hxx>
#include <hud/shaders/text_frag.hxx>
#include <hud/shaders/text_vert.hxx>
#include <hud/shaders/time_eval_comp.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shaders/cursor_frag.hxx>
#include <swtor-vk/shaders/cursor_vert.hxx>
#include <swtor-vk/shaders/dummy_frag.hxx>
#include <swtor-vk/shaders/mipgen_comp.hxx>
#include <swtor-vk/shaders/present_blit_frag.hxx>
#include <swtor-vk/shaders/present_frag.hxx>
#include <swtor-vk/shaders/present_ms_blit_frag.hxx>
#include <swtor-vk/shaders/present_ms_frag.hxx>
#include <swtor-vk/shaders/present_vert.hxx>
#include <swtor-vk/stats.hxx>
#include <swtor-vk/util.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::Model;
using test::real::modelOf;
using test::real::RealDevice;
using util::SwvkBuiltInShaderStage;

using Code                             = dakt::span<const uint32t>;
using Binding                          = SwvkDescriptorSetLayoutBinding;

constexpr VkShaderStageFlags kVertex   = VK_SHADER_STAGE_VERTEX_BIT;
constexpr VkShaderStageFlags kFragment = VK_SHADER_STAGE_FRAGMENT_BIT;
constexpr VkShaderStageFlags kCompute  = VK_SHADER_STAGE_COMPUTE_BIT;

constexpr auto               kSampled  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
constexpr auto               kStorage  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;

constexpr auto               kHeap     = SwvkPipelineLayoutFlag::kUsesSamplerHeap;

/// Formats of swap chain images
constexpr auto kColorFormats           = dakt::to_array<VkFormat>({
 VK_FORMAT_B8G8R8A8_UNORM,
 VK_FORMAT_B8G8R8A8_SRGB,
 VK_FORMAT_A2B10G10R10_UNORM_PACK32,
 VK_FORMAT_R16G16B16A16_SFLOAT,
});

/// @brief Specialization constants that are numbered from 0
class SpecConstants {

  public:
    explicit SpecConstants(dakt::vector<uint32t> values)
        : m_values(dakt::move(values)) {
      for (uint32t i = 0U; i < m_values.size(); i++) {
        m_entries.push_back({
         .constantID = i,
         .offset     = i * static_cast<uint32t>(sizeof(uint32t)),
         .size       = sizeof(uint32t),
        });
      }
    }

    /// @returns The constants. Points into this object.
    [[nodiscard]] auto info() const noexcept -> VkSpecializationInfo {
      return {
       .mapEntryCount = static_cast<uint32t>(m_entries.size()),
       .pMapEntries   = m_entries.data(),
       .dataSize      = m_values.size() * sizeof(uint32t),
       .pData         = m_values.data(),
      };
    }

  private:
    dakt::vector<uint32t>                  m_values;
    dakt::vector<VkSpecializationMapEntry> m_entries;
};

/// @brief Checks a new pipeline, binds it so that the validation layer looks at it once more, and
///        destroys it
void checkPipeline(test::Checker&      checker,
                   RealDevice&         real,
                   VkPipelineBindPoint bindPoint,
                   VkPipeline          pipeline,
                   dakt::string_view   what) {
  checker.check(pipeline != VK_NULL_HANDLE, "a pipeline is created");

  test::real::execute(*real.device(),
                      [bindPoint, pipeline](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
                        vkd.vkCmdBindPipeline(cmd, bindPoint, pipeline);
                      });

  const auto& vkd = real.device()->vkd();
  vkd->vkDestroyPipeline(vkd->device(), pipeline, nullptr);
  real.checkMessages(what);
}

/// @brief A graphics pipeline that draws over the image that is presented
struct Program {
    dakt::string_view         name;
    const SwvkPipelineLayout* layout = nullptr;
    Code                      vs;
    Code                      fs;
    /// Specialization constants of the fragment shader
    dakt::vector<uint32t> constants;
    VkPrimitiveTopology   topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    bool                  blend    = false;
};

/// @returns The pipelines of the swap chain blitter
auto presentPrograms(SwvkDevice& device) -> dakt::vector<Program> {
  // Push data as in the shaders
  constexpr uint32t         kBlitPushData   = 48U;
  constexpr uint32t         kCursorPushData = 28U;
  constexpr Binding         kImage(kSampled, 1U, kFragment);
  constexpr uint32t         kSrgb        = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  constexpr uint32t         kPassThrough = VK_COLOR_SPACE_PASS_THROUGH_EXT;

  const SwvkPipelineLayout* pBlit        = device.createBuiltInPipelineLayout(
    kHeap, kFragment, kBlitPushData, dakt::array{kImage, kImage, kImage, kImage});
  const SwvkPipelineLayout* pCursor = device.createBuiltInPipelineLayout(
    kHeap, kVertex | kFragment, kCursorPushData, dakt::array{kImage});

  // Sample count, gamma, source color space and sRGB, the same for the target, HUD, cursor
  const dakt::vector<uint32t> Copy    = {1U, 0U, kPassThrough, 1U, kPassThrough, 1U, 0U, 0U};
  const dakt::vector<uint32t> Full    = {1U, 1U, kSrgb, 1U, kSrgb, 0U, 1U, 1U};
  const dakt::vector<uint32t> Resolve = {4U, 1U, kSrgb, 1U, kSrgb, 1U, 1U, 0U};

  // clang-format off
  return {
    {.name = "present", .layout = pBlit, .vs = shaders::kPresentVert, .fs = shaders::kPresentFrag, .constants = Copy},
    {.name = "present with HUD", .layout = pBlit, .vs = shaders::kPresentVert, .fs = shaders::kPresentFrag, .constants = Full},
    {.name = "scaled present", .layout = pBlit, .vs = shaders::kPresentVert, .fs = shaders::kPresentBlitFrag, .constants = Full},
    {.name = "present with resolve", .layout = pBlit, .vs = shaders::kPresentVert, .fs = shaders::kPresentMsFrag, .constants = Resolve},
    {.name = "scaled present with resolve", .layout = pBlit, .vs = shaders::kPresentVert, .fs = shaders::kPresentMsBlitFrag, .constants = Resolve},
    {.name = "cursor", .layout = pCursor, .vs = shaders::kCursorVert, .fs = shaders::kCursorFrag, .constants = {kSrgb, 1U}, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, .blend = true},
  };
  // clang-format on
}

/// @returns The pipelines of the HUD
auto hudPrograms(SwvkDevice& device) -> dakt::vector<Program> {
  constexpr uint32t           kPushData      = 20U;
  constexpr uint32t           kGraphPushData = 32U;
  constexpr auto              kStrip         = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

  const dakt::vector<uint32t> Constants      = {VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, 1U};

  const SwvkPipelineLayout*   pText          = device.createBuiltInPipelineLayout(
    kHeap,
    kVertex | kFragment,
    kPushData,
    dakt::array{
     Binding(kStorage, 1U, kVertex),
     Binding(kStorage, 1U, kVertex),
     Binding(VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1U, kVertex),
     Binding(kSampled, 1U, kFragment),
    });
  const SwvkPipelineLayout* pGraph = device.createBuiltInPipelineLayout(
    {}, kVertex | kFragment, kGraphPushData, dakt::array{Binding(kStorage, 1U, kFragment)});
  const SwvkPipelineLayout* pChunks = device.createBuiltInPipelineLayout(
    {},
    kVertex | kFragment,
    kPushData,
    dakt::array{Binding(kStorage, 1U, kVertex), Binding(kStorage, 1U, kFragment)});

  // clang-format off
  return {
    {.name = "HUD text", .layout = pText, .vs = shaders::kHudTextVert, .fs = shaders::kHudTextFrag, .constants = Constants, .blend = true},
    {.name = "HUD graph", .layout = pGraph, .vs = shaders::kHudGraphVert, .fs = shaders::kHudGraphFrag, .constants = Constants, .topology = kStrip, .blend = true},
    {.name = "HUD memory background", .layout = pChunks, .vs = shaders::kHudChunkBackgroundVert, .fs = shaders::kHudChunkBackgroundFrag, .constants = Constants, .topology = kStrip, .blend = true},
    {.name = "HUD memory chunks", .layout = pChunks, .vs = shaders::kHudChunkVisualizeVert, .fs = shaders::kHudChunkVisualizeFrag, .constants = Constants, .topology = kStrip, .blend = true},
  };
  // clang-format on
}

/// @returns Blending of an image with premultiplied alpha
auto makeBlendState() noexcept -> VkPipelineColorBlendAttachmentState {
  return {
   .blendEnable         = VK_TRUE,
   .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
   .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
   .colorBlendOp        = VK_BLEND_OP_ADD,
   .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
   .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
   .alphaBlendOp        = VK_BLEND_OP_ADD,
   .colorWriteMask      = VK_COLOR_COMPONENT_R_BIT
                          | VK_COLOR_COMPONENT_G_BIT
                          | VK_COLOR_COMPONENT_B_BIT
                          | VK_COLOR_COMPONENT_A_BIT,
  };
}

void checkPrograms(test::Checker& checker, RealDevice& real, dakt::span<const Program> programs) {
  const VkPipelineColorBlendAttachmentState Blend = makeBlendState();

  for (const Program& program : programs) {
    const SpecConstants        Constants(program.constants);
    const VkSpecializationInfo SpecInfo = Constants.info();

    auto                       iaState  = vk::makeStruct<VkPipelineInputAssemblyStateCreateInfo>(
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    iaState.topology = program.topology;

    for (const VkFormat Format : kColorFormats) {
      util::SwvkBuiltInGraphicsState state;
      state.vs               = SwvkBuiltInShaderStage(program.vs);
      state.fs               = SwvkBuiltInShaderStage(program.fs, &SpecInfo);
      state.colorFormats[0U] = Format;
      state.iaState          = &iaState;
      state.cbAttachment     = program.blend ? &Blend : nullptr;

      checkPipeline(checker,
                    real,
                    VK_PIPELINE_BIND_POINT_GRAPHICS,
                    real.device()->createBuiltInGraphicsPipeline(program.layout, state),
                    program.name);
    }
  }
}

/// @returns Whether a format can be an attachment with the given sample count
auto supportsAttachment(const SwvkDevice&     device,
                        VkFormat              format,
                        VkImageUsageFlags     usage,
                        VkSampleCountFlagBits samples) -> bool {
  const auto Limits = device.getFormatLimits({
   .format = format,
   .type   = VK_IMAGE_TYPE_2D,
   .tiling = VK_IMAGE_TILING_OPTIMAL,
   .usage  = usage,
  });
  return Limits && (Limits->sampleCounts & samples) != 0U;
}

/// @brief Checks the default states with every kind of depth-stencil format and sample count
void checkAttachments(test::Checker& checker, RealDevice& real) {
  constexpr auto kDepthFormats = dakt::to_array<VkFormat>({
   VK_FORMAT_UNDEFINED,
   VK_FORMAT_D16_UNORM,
   VK_FORMAT_D32_SFLOAT,
   VK_FORMAT_D24_UNORM_S8_UINT,
   VK_FORMAT_D32_SFLOAT_S8_UINT,
   VK_FORMAT_S8_UINT,
  });
  constexpr auto kSampleCounts = dakt::to_array<VkSampleCountFlagBits>({
   VK_SAMPLE_COUNT_1_BIT,
   VK_SAMPLE_COUNT_2_BIT,
   VK_SAMPLE_COUNT_4_BIT,
   VK_SAMPLE_COUNT_8_BIT,
  });
  constexpr auto kDynamicStates =
    dakt::to_array<VkDynamicState>({VK_DYNAMIC_STATE_STENCIL_WRITE_MASK});

  SwvkDevice&               device  = *real.device();
  const SwvkPipelineLayout* pLayout = device.createBuiltInPipelineLayout({}, 0U, 0U, {});
  uint32t                   count   = 0U;

  for (const VkFormat Depth : kDepthFormats) {
    for (const VkSampleCountFlagBits Samples : kSampleCounts) {
      if (Depth
          != VK_FORMAT_UNDEFINED
          && !supportsAttachment(
            device, Depth, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, Samples)) {
        continue;
      }

      for (const bool bColor : {false, true}) {
        // Without any attachment, only some sample counts are allowed
        if (Depth == VK_FORMAT_UNDEFINED && !bColor) {
          continue;
        }

        util::SwvkBuiltInGraphicsState state;
        state.vs            = SwvkBuiltInShaderStage(shaders::kPresentVert);
        state.depthFormat   = Depth;
        state.sampleCount   = Samples;
        state.dynamicStates = kDynamicStates;

        if (bColor) {
          // With an attachment in between that is not used. The shader has no outputs.
          state.fs               = SwvkBuiltInShaderStage(shaders::kDummyFrag);
          state.colorFormats[0U] = VK_FORMAT_B8G8R8A8_UNORM;
          state.colorFormats[2U] = VK_FORMAT_R16G16B16A16_SFLOAT;
        }

        checkPipeline(checker,
                      real,
                      VK_PIPELINE_BIND_POINT_GRAPHICS,
                      device.createBuiltInGraphicsPipeline(pLayout, state),
                      "creating a pipeline with default states");
        count += 1U;
      }
    }
  }

  checker.check(count >= 2U * kSampleCounts.size(), "depth formats are supported");
}

void checkCompute(test::Checker& checker, RealDevice& real) {
  constexpr uint32t         kPushData = 16U;
  constexpr uint32t         kMipCount = 6U;

  SwvkDevice&               device    = *real.device();

  const SwvkPipelineLayout* pMipGen   = device.createBuiltInPipelineLayout(
    kHeap,
    kCompute,
    kPushData,
    dakt::array{
     Binding(kSampled, 1U, kCompute),
     Binding(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2U * kMipCount, kCompute),
    });

  // The format, and the number of words for a pixel
  for (const auto& constants : {
        dakt::vector<uint32t>{     VK_FORMAT_R8G8B8A8_UNORM, 1U},
        dakt::vector<uint32t>{VK_FORMAT_R16G16B16A16_SFLOAT, 2U},
  }) {
    const SpecConstants        Constants(constants);
    const VkSpecializationInfo SpecInfo = Constants.info();

    checkPipeline(checker,
                  real,
                  VK_PIPELINE_BIND_POINT_COMPUTE,
                  device.createBuiltInComputePipeline(
                    pMipGen, SwvkBuiltInShaderStage(shaders::kMipgenComp, &SpecInfo)),
                  "creating a pipeline for mip maps");
  }

  const SwvkPipelineLayout* pTimeEval = device.createBuiltInPipelineLayout(
    {},
    kCompute,
    kPushData,
    dakt::array{
     Binding(kStorage, 1U, kCompute),
     Binding(kStorage, 1U, kCompute),
     Binding(kStorage, 1U, kCompute),
     Binding(VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1U, kCompute),
    });

  checkPipeline(checker,
                real,
                VK_PIPELINE_BIND_POINT_COMPUTE,
                device.createBuiltInComputePipeline(
                  pTimeEval, SwvkBuiltInShaderStage(shaders::kHudTimeEvalComp)),
                "creating the pipeline for frame times");
}

void run(test::Checker& checker) {
  test::real::forEachModel(checker, [&checker](RealDevice& real) -> void {
    SwvkDevice& device = *real.device();
    dakt::cout << "  " << test::real::modelName(modelOf(device)) << '\n';

    checker.check((device.getSpecDataSetLayout() == VK_NULL_HANDLE)
                    == (modelOf(device) == Model::kHeap),
                  "layout for specialization data");

    checkPrograms(checker, real, presentPrograms(device));
    checkPrograms(checker, real, hudPrograms(device));
    checkAttachments(checker, real);
    checkCompute(checker, real);

    checker.check(device.getStatCounters().getCtr(SwvkStatCounter::kPipeTasksTotal) == 0U,
                  "built-in pipelines are not compiled by the workers");
  });
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
