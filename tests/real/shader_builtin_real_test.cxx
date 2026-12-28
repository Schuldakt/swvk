/// @file shader_builtin_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Creates pipelines from built-in shaders on the Vulkan driver of the machine, and runs one
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <span>
#include <string_view>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_pool.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader_builtin.hxx>
#include <swtor-vk/util.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace ir = dxbc_spv::ir;

using ir::BasicType;
using ir::Op;
using ir::ScalarType;
using ir::SsaDef;
using ir::Type;
using test::real::Model;
using test::real::RealDevice;
using Shader                            = SwvkBuiltInShader;
using Color                             = dakt::array<float, 4U>;

constexpr VkShaderStageFlags kGraphics  = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

constexpr uint32t            kGroupSize = 64U;
/// Threads of the only workgroup that are within the extent
constexpr uint32t kThreads              = 48U;
constexpr uint32t kPushSize             = 32U;

/// @returns The layout of a built-in pipeline with one binding
auto createLayout(const RealDevice&       real,
                  VkDescriptorType        type,
                  VkShaderStageFlags      stages,
                  SwvkPipelineLayoutFlags flags) -> const SwvkPipelineLayout* {
  return real.device()->createBuiltInPipelineLayout(
    flags, stages, kPushSize, dakt::array{SwvkDescriptorSetLayoutBinding(type, 1U, stages)});
}

/// @brief Builds a shader that converts a color per thread to sRGB and writes it to a buffer
auto buildCompute(const SwvkPipelineLayout* layout) -> dakt::vector<uint32t> {
  const BasicType Vector(ScalarType::kF32, 4U);

  ir::Builder     builder;
  Shader          helper(layout, "compute");
  const auto      Compute =
    helper.buildComputeShader(builder, {.width = kGroupSize, .height = 1U, .depth = 1U});

  const SsaDef Target = Shader::declareBufferUav(builder, 0U, "target", Vector);
  const SsaDef Scale  = Shader::declarePushData(builder, Vector, 0U, "scale");
  const SsaDef Extent =
    Shader::declarePushData(builder, BasicType(ScalarType::kU32), sizeof(Color), "extent");
  const SsaDef Function = Shader::buildLinearToSrgbFn(builder, Type(Vector));

  Shader::emitConditionalBlock(builder,
                               Shader::emitBoundCheck(builder, Compute.globalId, Extent, 1U));

  const SsaDef Index  = Shader::emitExtractVector(builder, Compute.globalId, 0U, 1U);
  const SsaDef Float  = builder.add(Op::makeConvertItoF(Type(ScalarType::kF32), Index));
  const SsaDef Linear = builder.add(
    Op::makeFMul(Type(Vector), Scale, Shader::emitReplicateScalar(builder, Vector, Float)));
  const SsaDef Srgb = builder.add(Op::makeFunctionCall(Type(Vector), Function).addOperand(Linear));
  builder.add(Op::makeBufferStore(Target, Index, Srgb, sizeof(float)));

  return helper.buildShader(builder);
}

auto linearToSrgb(float value) -> float {
  constexpr float kLimit    = 0.0031308F;
  constexpr float kFactor   = 12.92F;
  constexpr float kScale    = 1.055F;
  constexpr float kOffset   = 0.055F;
  constexpr float kExponent = 2.4F;

  return value <= kLimit ? value * kFactor
                         : (kScale * dakt::pow(value, 1.0F / kExponent)) - kOffset;
}

/// @brief Runs the shader on legacy descriptor sets and compares the colors
void runCompute(test::Checker&            checker,
                const RealDevice&         real,
                const SwvkPipelineLayout* layout,
                VkPipeline                pipeline) {
  constexpr float kStep         = 1.0F / float{kGroupSize};
  constexpr float kUntouched    = -1.0F;
  constexpr float kTolerance    = 1.0e-4F;
  // The green component stays in the linear part of the curve
  constexpr Color        kScale = {kStep, kStep / float{kGroupSize * 8U}, kStep / 2.0F, kStep};
  constexpr VkDeviceSize kSize  = kGroupSize * sizeof(Color);

  const Rc<SwvkBuffer>   Target = real.device()->createBuffer(
    {
     .size   = kSize,
     .usage  = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
     .stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
     .access = VK_ACCESS_SHADER_WRITE_BIT,
    },
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

  const dakt::span<Color> Colors(static_cast<Color*>(Target->mapPtr(0U)), kGroupSize);
  dakt::ranges::fill(Colors, Color{kUntouched, kUntouched, kUntouched, kUntouched});

  const Rc<SwvkDescriptorPool>     Pool = makeRc<SwvkDescriptorPool>(real.device().ptr());
  dakt::array<VkDescriptorSet, 1U> sets = {};
  Pool->alloc(1U, layout, 1U, sets);

  const SwvkLegacyDescriptor Descriptor = Target->getDescriptor(0U, kSize);

  test::real::execute(*real.device(), [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
    const VkPipelineLayout Handle = layout->getPipelineLayout();

    vkd.vkUpdateDescriptorSetWithTemplate(
      vkd.device(),
      sets[0U],
      layout->getDescriptorSetLayout(0U)->getSetUpdateTemplate(),
      &Descriptor);
    vkd.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkd.vkCmdBindDescriptorSets(
      cmd, VK_PIPELINE_BIND_POINT_COMPUTE, Handle, 0U, 1U, sets.data(), 0U, nullptr);
    vkd.vkCmdPushConstants(
      cmd, Handle, VK_SHADER_STAGE_COMPUTE_BIT, 0U, sizeof(kScale), kScale.data());
    vkd.vkCmdPushConstants(
      cmd, Handle, VK_SHADER_STAGE_COMPUTE_BIT, sizeof(kScale), sizeof(kThreads), &kThreads);
    vkd.vkCmdDispatch(cmd, 1U, 1U, 1U);
    test::real::fullBarrier(vkd, cmd);
  });

  for (uint32t i = 0U; i < kGroupSize; i++) {
    for (uint32t c = 0U; c < 4U; c++) {
      const float fLinear   = static_cast<float>(i) * kScale[c];
      const float fInside   = c < 3U ? linearToSrgb(fLinear) : fLinear;
      const float fExpected = i < kThreads ? fInside : kUntouched;
      checker.check(dakt::abs(Colors[i][c] - fExpected) <= kTolerance, "color of a thread");
    }
  }
}

void checkCompute(test::Checker& checker, const RealDevice& real) {
  const auto&               vkd = real.device()->vkd();
  const SwvkPipelineLayout* pLayout =
    createLayout(real, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_SHADER_STAGE_COMPUTE_BIT, {});

  const dakt::vector<uint32t> Code = buildCompute(pLayout);
  VkPipeline                  Handle =
    real.device()->createBuiltInComputePipeline(pLayout, util::SwvkBuiltInShaderStage(Code));
  checker.check(Handle != VK_NULL_HANDLE, "a compute pipeline is created");

  if (test::real::modelOf(*real.device()) == Model::kLegacy) {
    runCompute(checker, real, pLayout, Handle);
  }

  vkd->vkDestroyPipeline(vkd->device(), Handle, nullptr);
}

/// @brief The two shaders of a blit from a layer of an image
struct BlitShaders {
    dakt::vector<uint32t> vs;
    dakt::vector<uint32t> fs;
};

auto buildBlit(const SwvkPipelineLayout* layout) -> BlitShaders {
  constexpr VkFormat kFormat = VK_FORMAT_R8G8B8A8_UNORM;

  ir::Builder        vsBuilder;
  Shader             vs(layout, "blit_vs");
  const auto         Vertex = vs.buildFullscreenVertexShader(vsBuilder);
  Shader::exportOutput(vsBuilder, 0U, Vertex.coord, "coord");

  ir::Builder psBuilder;
  Shader      ps(layout, "blit_ps");
  ps.buildPixelShader(psBuilder);

  const SsaDef Srv     = Shader::declareImageSrv(psBuilder,
                                                 0U,
                                                 "image",
                                                 VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                                 kFormat,
                                                 VK_IMAGE_ASPECT_COLOR_BIT,
                                                 VK_SAMPLE_COUNT_1_BIT);
  const SsaDef Sampler = Shader::declareSampler(psBuilder, 0U, "sampler");
  const SsaDef Layer =
    Shader::declarePushData(psBuilder, BasicType(ScalarType::kF32), sizeof(uint32t), "layer");
  const SsaDef Coord =
    Shader::declareInput(psBuilder, BasicType(ScalarType::kF32, 2U), 0U, "coord");

  const SsaDef Value = psBuilder.add(Op::makeImageSample(Type(ScalarType::kF32, 4U),
                                                         Srv,
                                                         Sampler,
                                                         Layer,
                                                         Coord,
                                                         SsaDef(),
                                                         psBuilder.makeConstant(0.0F),
                                                         SsaDef(),
                                                         SsaDef(),
                                                         SsaDef(),
                                                         SsaDef(),
                                                         SsaDef()));
  Shader::exportOutput(psBuilder, 0U, Shader::emitFormatVector(psBuilder, kFormat, Value), "color");

  return {.vs = vs.buildShader(vsBuilder), .fs = ps.buildShader(psBuilder)};
}

void checkGraphics(test::Checker& checker, const RealDevice& real) {
  const auto&               vkd     = real.device()->vkd();
  const SwvkPipelineLayout* pLayout = createLayout(
    real, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kGraphics, SwvkPipelineLayoutFlag::kUsesSamplerHeap);
  const BlitShaders              Shaders = buildBlit(pLayout);

  util::SwvkBuiltInGraphicsState state;
  state.vs               = util::SwvkBuiltInShaderStage(Shaders.vs);
  state.fs               = util::SwvkBuiltInShaderStage(Shaders.fs);
  state.colorFormats[0U] = VK_FORMAT_R8G8B8A8_UNORM;

  VkPipeline Handle      = real.device()->createBuiltInGraphicsPipeline(pLayout, state);
  checker.check(Handle != VK_NULL_HANDLE, "a graphics pipeline is created");

  vkd->vkDestroyPipeline(vkd->device(), Handle, nullptr);
}

void run(test::Checker& checker) {
  test::real::forEachModel(checker, [&checker](const RealDevice& real) -> void {
    checkCompute(checker, real);
    checkGraphics(checker, real);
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
