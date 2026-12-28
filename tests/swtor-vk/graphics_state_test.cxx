/// @file graphics_state_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the packed pipeline state and the pipeline variant table
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <span>

#include <support/check.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/limits.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Round trips of the packed state classes
void checkPacking(test::Checker& checker) {
  constexpr uint32t kPatchVertices = 3U;
  constexpr uint32t kOffset        = 1'000U;
  constexpr uint32t kStride        = 2'047U;
  constexpr uint32t kDivisor       = 16'383U;
  constexpr uint32t kSampleMask    = 0xFFFFU;
  constexpr uint32t kLocation      = 31U;

  const SwvkIaInfo  Ia(VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, VK_TRUE, kPatchVertices);
  checker.check(Ia.primitiveTopology()
                  == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST
                  && Ia.primitiveRestart()
                  == VK_TRUE
                  && Ia.patchVertexCount()
                  == kPatchVertices,
                "input assembly state");
  checker.check(SwvkIaInfo().primitiveTopology() == VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                "default state is zero");

  const SwvkIlAttribute Attribute(kLocation, 2U, VK_FORMAT_R32G32B32_SFLOAT, kOffset);
  checker.check(Attribute.location()
                  == kLocation
                  && Attribute.binding()
                  == 2U
                  && Attribute.format()
                  == VK_FORMAT_R32G32B32_SFLOAT
                  && Attribute.description().offset
                  == kOffset,
                "vertex attribute");

  const SwvkIlBinding Binding(1U, kStride, VK_VERTEX_INPUT_RATE_INSTANCE, kDivisor);
  const SwvkIlBinding TooLarge(1U, kStride, VK_VERTEX_INPUT_RATE_INSTANCE, kDivisor + 1U);
  checker.check(Binding.stride()
                  == kStride
                  && Binding.divisor()
                  == kDivisor
                  && Binding.inputRate()
                  == VK_VERTEX_INPUT_RATE_INSTANCE
                  && TooLarge.divisor()
                  == 0U,
                "vertex binding; a divisor that does not fit becomes 0");

  const SwvkRsInfo Rs(VK_TRUE,
                      VK_POLYGON_MODE_LINE,
                      VK_SAMPLE_COUNT_4_BIT,
                      VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE_EXT,
                      VK_TRUE,
                      VK_LINE_RASTERIZATION_MODE_RECTANGULAR_EXT);
  checker.check(Rs.polygonMode()
                  == VK_POLYGON_MODE_LINE
                  && Rs.sampleCount()
                  == VK_SAMPLE_COUNT_4_BIT
                  && Rs.lineMode()
                  == VK_LINE_RASTERIZATION_MODE_RECTANGULAR_EXT
                  && Rs.eq(Rs)
                  && !Rs.eq(SwvkRsInfo()),
                "rasterizer state");

  const SwvkMsInfo Ms(VK_SAMPLE_COUNT_8_BIT, kSampleMask, VK_TRUE);
  checker.check(Ms.sampleCount()
                  == VK_SAMPLE_COUNT_8_BIT
                  && Ms.sampleMask()
                  == kSampleMask
                  && Ms.enableAlphaToCoverage()
                  == VK_TRUE,
                "multisample state");

  const SwvkOmInfo Om(VK_TRUE, VK_LOGIC_OP_XOR, VK_IMAGE_ASPECT_DEPTH_BIT);
  checker.check(Om.logicOp() == VK_LOGIC_OP_XOR && Om.feedbackLoop() == VK_IMAGE_ASPECT_DEPTH_BIT,
                "output merger state");

  const SwvkOmAttachmentBlend Blend(VK_TRUE,
                                    VK_BLEND_FACTOR_SRC1_ALPHA,
                                    VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                    VK_BLEND_OP_MAX,
                                    VK_BLEND_FACTOR_ONE,
                                    VK_BLEND_FACTOR_ZERO,
                                    VK_BLEND_OP_ADD,
                                    VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_A_BIT);
  checker.check(Blend.state().srcColorBlendFactor
                  == VK_BLEND_FACTOR_SRC1_ALPHA
                  && Blend.colorBlendOp()
                  == VK_BLEND_OP_MAX
                  && Blend.colorWriteMask()
                  == (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_A_BIT),
                "attachment blend state");

  const VkComponentMapping Mapping = {
   .r = VK_COMPONENT_SWIZZLE_B,
   .g = VK_COMPONENT_SWIZZLE_IDENTITY,
   .b = VK_COMPONENT_SWIZZLE_R,
   .a = VK_COMPONENT_SWIZZLE_A,
  };
  const SwvkOmAttachmentSwizzle Swizzle(Mapping);
  checker.check(Swizzle.rIndex()
                  == 2U
                  && Swizzle.gIndex()
                  == 1U
                  && Swizzle.mapping().g
                  == VK_COMPONENT_SWIZZLE_G
                  && Swizzle.mapping().b
                  == VK_COMPONENT_SWIZZLE_R,
                "attachment swizzle; identity becomes the component itself");
}

/// @brief Render target formats and the predicates of the whole state
void checkState(test::Checker& checker) {
  constexpr auto   kFormats   = dakt::to_array<VkFormat>({
   VK_FORMAT_R8G8B8A8_UNORM,
   VK_FORMAT_UNDEFINED,
   VK_FORMAT_A4R4G4B4_UNORM_PACK16,
   VK_FORMAT_A8_UNORM,
   VK_FORMAT_E5B9G9R9_UFLOAT_PACK32,
  });
  constexpr usize  kStateSize = 416U;

  const SwvkRtInfo Rt(kFormats, VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_ASPECT_STENCIL_BIT);

  bool             bFormats = true;

  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    const VkFormat Expected = i < kFormats.size() ? dakt::span(kFormats)[i] : VK_FORMAT_UNDEFINED;
    bFormats                = bFormats && Rt.getColorFormat(i) == Expected;
  }

  checker.check(bFormats, "color formats of every format range round-trip");
  checker.check(Rt.getDepthStencilFormat()
                  == VK_FORMAT_D24_UNORM_S8_UINT
                  && Rt.getDepthStencilReadOnlyAspects()
                  == VK_IMAGE_ASPECT_STENCIL_BIT
                  && SwvkRtInfo().getDepthStencilFormat()
                  == VK_FORMAT_UNDEFINED,
                "depth-stencil format and read-only aspects");

  checker.check(sizeof(SwvkGraphicsPipelineStateInfo) == kStateSize,
                "the state has the size of the DXVK state");

  SwvkGraphicsPipelineStateInfo state;
  SwvkGraphicsPipelineStateInfo other;

  checker.check(state.eq(other) && state.hash() == other.hash(), "default states are equal");
  checker.check(!state.useDynamicDepthTest()
                  && !state.useDynamicVertexStrides()
                  && !state.useDualSourceBlending()
                  && !state.writesRenderTarget(0U)
                  && state.determineRasterSamples(true)
                  == VK_SAMPLE_COUNT_1_BIT,
                "predicates of the default state");

  state.rt         = Rt;
  state.il         = SwvkIlInfo(1U, 1U);
  state.omBlend[0] = SwvkOmAttachmentBlend(VK_TRUE,
                                           VK_BLEND_FACTOR_SRC1_COLOR,
                                           VK_BLEND_FACTOR_CONSTANT_ALPHA,
                                           VK_BLEND_OP_ADD,
                                           VK_BLEND_FACTOR_ONE,
                                           VK_BLEND_FACTOR_ZERO,
                                           VK_BLEND_OP_ADD,
                                           VK_COLOR_COMPONENT_R_BIT);
  state.ms         = SwvkMsInfo(VK_SAMPLE_COUNT_4_BIT, 1U, VK_FALSE);
  state.rs         = SwvkRsInfo(VK_TRUE,
                                VK_POLYGON_MODE_FILL,
                                VK_SAMPLE_COUNT_1_BIT,
                                VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
                                VK_FALSE,
                                VK_LINE_RASTERIZATION_MODE_DEFAULT_EXT);

  checker.check(!state.eq(other) && state.hash() != other.hash(), "a changed state differs");
  checker.check(state.useDynamicDepthTest()
                  && state.useDynamicStencilTest()
                  && state.useDynamicVertexStrides()
                  && state.useDynamicBlendConstants()
                  && state.useDualSourceBlending()
                  && state.useSampleLocations()
                  && state.writesRenderTarget(0U)
                  && !state.writesRenderTarget(1U),
                "predicates of a state that uses everything");
  checker.check(state.determineRasterSamples(false) == VK_SAMPLE_COUNT_4_BIT,
                "the render target sample count wins");

  other = state;
  checker.check(state.eq(other) && state.hash() == other.hash(), "a copy is equal");

  state.ilBindings[0].setStride(4U);
  checker.check(!state.useDynamicVertexStrides() && !state.eq(other),
                "a binding with a stride disables dynamic strides");
}

/// @brief The variant table with enough entries to use several levels
void checkVariantTable(test::Checker& checker) {
  constexpr uint32t                                               kEntries = 500U;

  SwvkPipelineVariantTable<SwvkComputePipelineStateInfo, uint32t> table;
  SwvkComputePipelineStateInfo                                    key;

  checker.check(table.find(key) == nullptr, "an empty table finds nothing");

  bool bAdded = true;

  for (uint32t i = 0U; i < kEntries; i++) {
    key.sc.specConstants[0] = i;
    bAdded                  = bAdded && *table.add(key, i) == i;
  }

  bool bFound = bAdded;

  for (uint32t i = 0U; i < kEntries; i++) {
    key.sc.specConstants[0] = i;
    const uint32t* pValue   = table.find(key);
    bFound                  = bFound && pValue != nullptr && *pValue == i;
  }

  checker.check(bFound, "every added variant is found again");

  key.sc.specConstants[0] = kEntries;
  checker.check(table.find(key) == nullptr, "a state without a variant is not found");

  uint32t count = 0U;
  uint32t sum   = 0U;
  table.forEach([&count, &sum](uint32t value) -> void {
    count += 1U;
    sum   += value;
  });

  checker.check(count == kEntries && sum == kEntries * (kEntries - 1U) / 2U,
                "forEach visits every variant once");
}

auto run() -> int {
  test::Checker checker;

  checkPacking(checker);
  checkState(checker);
  checkVariantTable(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
