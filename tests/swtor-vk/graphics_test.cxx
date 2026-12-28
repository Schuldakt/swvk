/// @file graphics_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks graphics pipelines and their state on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <support/fake_vulkan_shader.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_io.hxx>
#include <sync/spinlock.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

static_assert(!dakt::is_move_constructible_v<SwvkGraphicsPipeline>);

// The bits are upstream's bit indices
constexpr uint32t kLastFlag = 1U << 6U;
static_assert(SwvkGraphicsPipelineFlags(SwvkGraphicsPipelineFlag::kUnrollMergedDraws).raw()
              == kLastFlag);

namespace fake = test::fake::pipeline;

using test::fake::descriptor::Model;

using State                              = SwvkGraphicsPipelineStateInfo;
using ShaderRef                          = Rc<fake::TestShader>;

constexpr VkColorComponentFlags kRed     = VK_COLOR_COMPONENT_R_BIT;
constexpr VkColorComponentFlags kGreen   = VK_COLOR_COMPONENT_G_BIT;
constexpr VkColorComponentFlags kBlue    = VK_COLOR_COMPONENT_B_BIT;
constexpr VkColorComponentFlags kAlpha   = VK_COLOR_COMPONENT_A_BIT;
constexpr VkColorComponentFlags kAll     = kRed | kGreen | kBlue | kAlpha;

constexpr VkFormat              kColor   = VK_FORMAT_B8G8R8A8_UNORM;
constexpr VkFormat              kDepth   = VK_FORMAT_D24_UNORM_S8_UINT;
constexpr uint32t               kStride  = 16U;
constexpr uint32t               kLowMask = 0xFFFFU;

/// @returns One output or input of four components for every bit
auto makeIo(uint32t mask) -> SwvkShaderIo {
  SwvkShaderIo result;

  for (uint8t i = 0U; i < kMaxNumVertexAttributes; i++) {
    if ((mask & (1U << i)) != 0U) {
      SwvkShaderIoVar var;
      var.location       = i;
      var.componentCount = 4U;
      result.add(var);
    }
  }

  return result;
}

/// @brief What a test shader looks like
struct ShaderDesc {
    uint32t         inputs        = 0U;
    uint32t         outputs       = 0U;
    SwvkShaderFlags flags         = SwvkShaderFlags(uint16t{0U});
    uint32t         specConstants = 0U;
    uint32t         flatInputs    = 0U;
    bool            storage       = false;
};

auto makeShader(VkShaderStageFlagBits stage, const ShaderDesc& desc) -> ShaderRef {
  SwvkShaderMetadata metadata;
  metadata.stage             = stage;
  metadata.inputs            = makeIo(desc.inputs);
  metadata.outputs           = makeIo(desc.outputs);
  metadata.flags             = desc.flags;
  metadata.specConstantMask  = desc.specConstants;
  metadata.flatShadingInputs = desc.flatInputs;

  return makeRc<fake::TestShader>(
    metadata, stage == VK_SHADER_STAGE_VERTEX_BIT ? "vertex_shader" : "fragment", desc.storage);
}

/// @returns A vertex shader that writes a position
auto makeVs(ShaderDesc desc = {}) -> ShaderRef {
  desc.flags.set(SwvkShaderFlag::kExportsPosition);
  return makeShader(VK_SHADER_STAGE_VERTEX_BIT, desc);
}

/// @returns A fragment shader that writes the first render target
auto makeFs(ShaderDesc desc = {.outputs = 1U}) -> ShaderRef {
  return makeShader(VK_SHADER_STAGE_FRAGMENT_BIT, desc);
}

constexpr VkComponentMapping kIdentity  = {.r = VK_COMPONENT_SWIZZLE_R,
                                           .g = VK_COMPONENT_SWIZZLE_G,
                                           .b = VK_COMPONENT_SWIZZLE_B,
                                           .a = VK_COMPONENT_SWIZZLE_A};

constexpr VkComponentMapping kSwapped   = {.r = VK_COMPONENT_SWIZZLE_B,
                                           .g = VK_COMPONENT_SWIZZLE_G,
                                           .b = VK_COMPONENT_SWIZZLE_R,
                                           .a = VK_COMPONENT_SWIZZLE_A};

/// An alpha-only render target that is stored in the red channel
constexpr VkComponentMapping kAlphaOnly = {.r = VK_COMPONENT_SWIZZLE_A,
                                           .g = VK_COMPONENT_SWIZZLE_G,
                                           .b = VK_COMPONENT_SWIZZLE_B,
                                           .a = VK_COMPONENT_SWIZZLE_R};

auto makeRasterizer(VkPolygonMode              polygonMode = VK_POLYGON_MODE_FILL,
                    VkLineRasterizationModeEXT lineMode    = VK_LINE_RASTERIZATION_MODE_DEFAULT)
  -> SwvkRsInfo {
  return {
   VK_TRUE, polygonMode, 0U, VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT, VK_FALSE, lineMode};
}

/// @returns A state that draws triangles without vertex buffers to one color target
auto makeState() -> State {
  State state;
  state.ia = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE, 0U);
  state.rs = makeRasterizer();
  state.ms = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, kLowMask, VK_FALSE);
  state.rt = SwvkRtInfo(dakt::array{kColor}, VK_FORMAT_UNDEFINED, 0U);
  state.omSwizzle.fill(SwvkOmAttachmentSwizzle(kIdentity));
  state.omBlend[0U] = SwvkOmAttachmentBlend(VK_FALSE,
                                            VK_BLEND_FACTOR_ZERO,
                                            VK_BLEND_FACTOR_ZERO,
                                            VK_BLEND_OP_ADD,
                                            VK_BLEND_FACTOR_ZERO,
                                            VK_BLEND_FACTOR_ZERO,
                                            VK_BLEND_OP_ADD,
                                            kAll);
  return state;
}

/// @returns Blend state with the same operation for color and alpha
auto makeBlend(VkBlendFactor src, VkBlendFactor dst, VkColorComponentFlags mask = kAll)
  -> SwvkOmAttachmentBlend {
  return {VK_TRUE, src, dst, VK_BLEND_OP_ADD, src, dst, VK_BLEND_OP_ADD, mask};
}

/// @brief A device with a pipeline manager
struct Setup {
    explicit Setup(const fake::Options& options = {})
        : device(fake::makeDevice(options))
        , manager(device.ptr()) {}

    Rc<SwvkDevice>      device;
    SwvkPipelineManager manager;

    /// @brief Waits until the workers have done everything
    void wait() const {
      constexpr uint32t kSpins = 100U;
      sync::spin(kSpins, [this]() noexcept -> bool {
        const SwvkPipelineWorkerStats Stats = manager.getWorkerStats();
        return Stats.tasksCompleted == Stats.tasksTotal;
      });
    }

    /// @returns The pipeline for a state, and the record of what it was created with
    auto get(const SwvkGraphicsPipelineShaders& shaders, const State& state)
      -> dakt::pair<SwvkGraphicsPipelineHandle, fake::Record> {
      const SwvkGraphicsPipelineHandle Handle =
        manager.createGraphicsPipeline(shaders)->getPipelineHandle(state);
      fake::Record record =
        Handle.handle != VK_NULL_HANDLE ? fake::recordOf(Handle.handle) : fake::Record();
      wait();
      return {Handle, dakt::move(record)};
    }
};

/// Fragment output state for one fragment shader
auto makeOutput(const Setup& setup, const State& state, const ShaderRef& fs)
  -> dakt::vector<VkPipelineColorBlendAttachmentState> {
  const SwvkGraphicsPipelineFragmentOutputState Output(
    setup.device.ptr(), state, {.vs = makeVs(), .fs = fs});
  return {Output.cbAttachments.begin(), Output.cbAttachments.end()};
}

void checkVertexInput(test::Checker& checker) {
  constexpr uint32t kSlot     = 7U;
  constexpr uint32t kLocation = 5U;
  constexpr uint32t kOffset   = 12U;

  const Setup       Plain;

  State             state = makeState();
  state.il                = SwvkIlInfo(3U, 3U);
  // The second binding is only used by an attribute that the shader does not read
  state.ilBindings[0U]    = SwvkIlBinding(1U, kStride, VK_VERTEX_INPUT_RATE_VERTEX, 0U);
  state.ilBindings[1U]    = SwvkIlBinding(2U, kStride, VK_VERTEX_INPUT_RATE_VERTEX, 0U);
  state.ilBindings[2U]    = SwvkIlBinding(kSlot, kStride, VK_VERTEX_INPUT_RATE_INSTANCE, 3U);
  state.ilAttributes[0U]  = SwvkIlAttribute(0U, 1U, VK_FORMAT_R32G32B32_SFLOAT, 0U);
  state.ilAttributes[1U]  = SwvkIlAttribute(1U, 2U, VK_FORMAT_R32G32_SFLOAT, 0U);
  state.ilAttributes[2U]  = SwvkIlAttribute(kLocation, kSlot, VK_FORMAT_R8G8B8A8_UNORM, kOffset);

  const SwvkGraphicsPipelineShaders Shaders{.vs = makeVs({.inputs = 1U | (1U << kLocation)}),
                                            .fs = nullptr};

  const SwvkGraphicsPipelineVertexInputState Input(Plain.device.ptr(), state, Shaders);

  checker.check(Input.viInfo.vertexBindingDescriptionCount
                  == 2U
                  && Input.viInfo.vertexAttributeDescriptionCount
                  == 2U
                  && Input.viInfo.pVertexBindingDescriptions
                  == Input.viBindings.data()
                  && Input.viInfo.pVertexAttributeDescriptions
                  == Input.viAttributes.data(),
                "unused attributes and bindings are left out");
  checker.check(Input.viBindings[0U].binding
                  == 0U
                  && Input.viBindings[1U].binding
                  == 2U
                  && Input.viBindings[1U].inputRate
                  == VK_VERTEX_INPUT_RATE_INSTANCE
                  && Input.viBindings[1U].stride
                  == kStride,
                "bindings are numbered in the order of the state");
  checker.check(Input.viAttributes[1U].location
                  == kLocation
                  && Input.viAttributes[1U].binding
                  == 2U
                  && Input.viAttributes[1U].format
                  == VK_FORMAT_R8G8B8A8_UNORM
                  && Input.viAttributes[1U].offset
                  == kOffset,
                "attributes use the new numbers");
  checker.check(Input.viDivisorInfo.vertexBindingDivisorCount
                  == 1U
                  && Input.viDivisors[0U].binding
                  == 2U
                  && Input.viDivisors[0U].divisor
                  == 3U
                  && Input.viInfo.pNext
                  == nullptr,
                "divisors are only passed if the device supports them");
  checker.check(!Input.viUseDynamicVertexStrides, "the strides are known");

  const SwvkGraphicsPipelineVertexInputState Copy = Input;
  checker.check(Copy.eq(Input) && Copy.hash() == Input.hash(), "a copy is equal");

  using Change                 = void (*)(State&);
  constexpr auto      kChanges = dakt::to_array<Change>({
   [](State& other) -> void { other.ia = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_LINE_LIST, 0U, 0U); },
   [](State& other) -> void {
     other.ia = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_TRUE, 0U);
   },
   [](State& other) -> void { other.ilBindings[0U].setStride(4U); },
   [](State& other) -> void {
     other.ilBindings[2U] = SwvkIlBinding(kSlot, kStride, VK_VERTEX_INPUT_RATE_INSTANCE, 2U);
   },
   [](State& other) -> void {
     other.ilBindings[2U] = SwvkIlBinding(kSlot, kStride, VK_VERTEX_INPUT_RATE_INSTANCE, 1U);
   },
   [](State& other) -> void {
     other.ilAttributes[0U] = SwvkIlAttribute(0U, 1U, VK_FORMAT_R32G32_SFLOAT, 0U);
   },
   [](State& other) -> void {
     other.ilAttributes[0U] = SwvkIlAttribute(0U, 1U, VK_FORMAT_R32G32B32_SFLOAT, 4U);
   },
   [](State& other) -> void { other.il = SwvkIlInfo(2U, 3U); },
  });

  for (const Change& modify : kChanges) {
    State other = state;
    modify(other);

    const SwvkGraphicsPipelineVertexInputState Other(Plain.device.ptr(), other, Shaders);
    checker.check(!Other.eq(Input) && Other.hash() != Input.hash(), "every property matters");
  }

  State unused            = state;
  unused.ilAttributes[1U] = SwvkIlAttribute(1U, 2U, VK_FORMAT_R8G8B8A8_UNORM, 4U);
  checker.check(SwvkGraphicsPipelineVertexInputState(Plain.device.ptr(), unused, Shaders).eq(Input),
                "unused attributes do not matter");
}

void checkVertexLibrary(test::Checker& checker) {
  Setup setup({.model = Model::kBuffer, .divisor = true});

  State state            = makeState();
  state.il               = SwvkIlInfo(1U, 1U);
  state.ilBindings[0U]   = SwvkIlBinding(0U, 0U, VK_VERTEX_INPUT_RATE_INSTANCE, 0U);
  state.ilAttributes[0U] = SwvkIlAttribute(0U, 0U, VK_FORMAT_R32G32B32_SFLOAT, 0U);

  const SwvkGraphicsPipelineShaders          Shaders{.vs = makeVs({.inputs = 1U}), .fs = nullptr};
  const SwvkGraphicsPipelineVertexInputState Input(setup.device.ptr(), state, Shaders);

  const auto*         pLibrary = setup.manager.createVertexInputLibrary(Input);
  const fake::Record& record   = fake::recordOf(pLibrary->getHandle());

  checker.check(
    record.libraryFlags
      == VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT
      && record.flags
      == (VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_2_DESCRIPTOR_BUFFER_BIT_EXT)
      && record.baseIndex
      == -1
      && record.stages.empty()
      && record.layout
      == VK_NULL_HANDLE,
    "flags of the vertex input library");
  checker.check(record.bindings.size()
                  == 1U
                  && record.attributes.size()
                  == 1U
                  && record.divisors.size()
                  == 1U
                  && record.inputAssembly.has_value()
                  && !record.rasterization.has_value()
                  && !record.multisample.has_value(),
                "state of the vertex input library");
  checker.check(record.dynamicStates
                  == dakt::vector<VkDynamicState>{VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE},
                "unknown strides are dynamic");
  checker.check(setup.manager.createVertexInputLibrary(Input) == pLibrary, "libraries are kept");
}

void checkBlendMasks(test::Checker& checker) {
  const Setup Plain;
  State       state = makeState();

  auto        blend = makeOutput(Plain, state, makeFs());
  checker.check(blend[0U].colorWriteMask == kAll && blend[1U].colorWriteMask == 0U,
                "all components of the one render target");
  checker.check(makeOutput(Plain, state, makeFs({.outputs = 2U}))[0U].colorWriteMask
                  == 0U
                  && makeOutput(Plain, state, nullptr)[0U].colorWriteMask
                  == 0U,
                "targets that the shader does not write");

  state.omBlend[0U] = makeBlend(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, kRed);
  checker.check(makeOutput(Plain, state, makeFs())[0U].colorWriteMask == kRed, "partial mask");

  state.omSwizzle[0U] = SwvkOmAttachmentSwizzle(kSwapped);
  checker.check(makeOutput(Plain, state, makeFs())[0U].colorWriteMask == kBlue,
                "the mask is swizzled like the output");

  // A format without all components
  state.rt            = SwvkRtInfo(dakt::array{VK_FORMAT_R8G8_UNORM}, VK_FORMAT_UNDEFINED, 0U);
  state.omSwizzle[0U] = SwvkOmAttachmentSwizzle(kIdentity);
  state.omBlend[0U]   = makeBlend(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, kRed | kGreen | kBlue);
  checker.check(makeOutput(Plain, state, makeFs())[0U].colorWriteMask == kAll,
                "every component that exists is the same as all");

  state.omBlend[0U] = makeBlend(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, kAlpha);
  blend             = makeOutput(Plain, state, makeFs());
  checker.check(blend[0U].colorWriteMask == 0U && blend[0U].blendEnable == VK_FALSE,
                "no component that exists");
}

void checkBlendFactors(test::Checker& checker) {
  const Setup Plain;
  State       state   = makeState();

  // Alpha-only target
  state.rt            = SwvkRtInfo(dakt::array{VK_FORMAT_R8_UNORM}, VK_FORMAT_UNDEFINED, 0U);
  state.omSwizzle[0U] = SwvkOmAttachmentSwizzle(kAlphaOnly);
  state.omBlend[0U]   = SwvkOmAttachmentBlend(VK_TRUE,
                                              VK_BLEND_FACTOR_ZERO,
                                              VK_BLEND_FACTOR_ZERO,
                                              VK_BLEND_OP_ADD,
                                              VK_BLEND_FACTOR_SRC_ALPHA,
                                              VK_BLEND_FACTOR_DST_ALPHA,
                                              VK_BLEND_OP_MAX,
                                              kAll);
  auto blend          = makeOutput(Plain, state, makeFs());
  checker.check(blend[0U].srcColorBlendFactor
                  == VK_BLEND_FACTOR_SRC_COLOR
                  && blend[0U].dstColorBlendFactor
                  == VK_BLEND_FACTOR_DST_COLOR
                  && blend[0U].colorBlendOp
                  == VK_BLEND_OP_MAX
                  && blend[0U].srcAlphaBlendFactor
                  == VK_BLEND_FACTOR_ONE
                  && blend[0U].dstAlphaBlendFactor
                  == VK_BLEND_FACTOR_ZERO
                  && blend[0U].alphaBlendOp
                  == VK_BLEND_OP_ADD,
                "alpha is blended as the red channel");

  // Dual-source blending
  state             = makeState();
  state.rt          = SwvkRtInfo(dakt::array{kColor, kColor}, VK_FORMAT_UNDEFINED, 0U);
  state.omBlend[0U] = makeBlend(VK_BLEND_FACTOR_SRC1_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR);
  state.omBlend[1U] = makeBlend(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE);

  blend             = makeOutput(Plain, state, makeFs());
  checker.check(blend[0U].srcColorBlendFactor
                  == VK_BLEND_FACTOR_ZERO
                  && blend[0U].dstColorBlendFactor
                  == VK_BLEND_FACTOR_ZERO
                  && blend[0U].srcAlphaBlendFactor
                  == VK_BLEND_FACTOR_ZERO
                  && blend[0U].dstAlphaBlendFactor
                  == VK_BLEND_FACTOR_ZERO,
                "a second source that the shader does not write is zero");

  blend = makeOutput(Plain, state, makeFs({.outputs = 3U}));
  checker.check(
    blend[0U].srcColorBlendFactor == VK_BLEND_FACTOR_SRC1_COLOR && blend[1U].colorWriteMask == 0U,
    "dual-source blending uses one target");
}

void checkFragmentOutput(test::Checker& checker) {
  const Setup Plain({.mixedSamples = true});

  State       state = makeState();
  state.rt          = SwvkRtInfo(dakt::array{VK_FORMAT_UNDEFINED, kColor}, kDepth, 0U);
  state.ms          = SwvkMsInfo(VK_SAMPLE_COUNT_4_BIT, kLowMask, VK_TRUE);
  state.om          = SwvkOmInfo(VK_TRUE, VK_LOGIC_OP_XOR, VK_IMAGE_ASPECT_COLOR_BIT);

  const SwvkGraphicsPipelineShaders Shaders{.vs = makeVs(), .fs = makeFs({.outputs = 2U})};
  const SwvkGraphicsPipelineFragmentOutputState Output(Plain.device.ptr(), state, Shaders);

  constexpr VkSampleMask                        kFourSamples = 0xFU;

  checker.check(Output.rtInfo.colorAttachmentCount
                  == 2U
                  && Output.rtColorFormats[0U]
                  == VK_FORMAT_UNDEFINED
                  && Output.rtColorFormats[1U]
                  == kColor
                  && Output.rtInfo.pColorAttachmentFormats
                  == Output.rtColorFormats.data()
                  && Output.rtInfo.depthAttachmentFormat
                  == kDepth
                  && Output.rtInfo.stencilAttachmentFormat
                  == kDepth
                  && Output.rtInfo.pNext
                  == nullptr,
                "render targets, one of them unused");
  checker.check(Output.cbInfo.logicOpEnable
                  == VK_TRUE
                  && Output.cbInfo.logicOp
                  == VK_LOGIC_OP_XOR
                  && Output.cbInfo.attachmentCount
                  == 2U
                  && Output.feedbackLoop
                  == VK_IMAGE_ASPECT_COLOR_BIT,
                "blend state");
  checker.check(Output.msInfo.rasterizationSamples
                  == VK_SAMPLE_COUNT_4_BIT
                  && *Output.msInfo.pSampleMask
                  == kFourSamples
                  && Output.msInfo.alphaToCoverageEnable
                  == VK_TRUE
                  && Output.msInfo.sampleShadingEnable
                  == VK_FALSE
                  && Output.cbUseDynamicAlphaToCoverage,
                "multisample state");

  const SwvkGraphicsPipelineFragmentOutputState Copy = Output;
  checker.check(Copy.eq(Output) && Copy.hash() == Output.hash(), "a copy is equal");

  // Sample rate shading and exported sample masks
  const SwvkGraphicsPipelineFragmentOutputState SampleRate(
    Plain.device.ptr(),
    state,
    {.vs = Shaders.vs,
     .fs = makeFs(
       {.outputs = 2U,
        .flags   = SwvkShaderFlag::kHasSampleRateShading | SwvkShaderFlag::kExportsSampleMask})});
  checker.check(SampleRate.msInfo.sampleShadingEnable
                  == VK_TRUE
                  && SampleRate.msInfo.minSampleShading
                  == 1.0F
                  && SampleRate.msInfo.alphaToCoverageEnable
                  == VK_FALSE
                  && !SampleRate.cbUseDynamicAlphaToCoverage
                  && !SampleRate.eq(Output),
                "a shader that runs per sample and writes the sample mask");

  // More rasterization samples than render target samples
  state.rs = SwvkRsInfo(VK_TRUE,
                        VK_POLYGON_MODE_FILL,
                        VK_SAMPLE_COUNT_8_BIT,
                        VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
                        VK_FALSE,
                        VK_LINE_RASTERIZATION_MODE_DEFAULT);
  const SwvkGraphicsPipelineFragmentOutputState Mixed(
    Plain.device.ptr(),
    state,
    {.vs = Shaders.vs, .fs = makeFs({.outputs = 2U, .flags = SwvkShaderFlag::kUsesSampleMask})});

  checker.check(Mixed.msInfo.rasterizationSamples
                  == VK_SAMPLE_COUNT_8_BIT
                  && Mixed.rtInfo.pNext
                  == &Mixed.rtSamples
                  && Mixed.rtSamples.colorAttachmentCount
                  == 2U
                  && Mixed.rtSampleCounts[1U]
                  == VK_SAMPLE_COUNT_4_BIT
                  && Mixed.rtSamples.pColorAttachmentSamples
                  == Mixed.rtSampleCounts.data()
                  && Mixed.rtSamples.depthStencilAttachmentSamples
                  == VK_SAMPLE_COUNT_4_BIT,
                "mixed samples");
  checker.check(SwvkGraphicsPipelineFragmentOutputState(Plain.device.ptr(), state, Shaders)
                    .msInfo.rasterizationSamples
                  == VK_SAMPLE_COUNT_4_BIT,
                "only shaders that use the sample mask get mixed samples");

  // Without rasterization
  const SwvkGraphicsPipelineFragmentOutputState Discard(
    Plain.device.ptr(),
    state,
    {.vs = makeShader(VK_SHADER_STAGE_VERTEX_BIT, {}), .fs = Shaders.fs});
  checker.check(
    Discard.eq({}) && Discard.hash() == SwvkGraphicsPipelineFragmentOutputState().hash(),
    "nothing is set without rasterization");
}

void checkOutputDifferences(test::Checker& checker) {
  using Change                               = void               (*)(State&);
  constexpr auto                    kChanges = dakt::to_array<Change>({
   [](State& state) -> void { state.rt = SwvkRtInfo(dakt::array{kColor, kColor}, kDepth, 0U); },
   [](State& state) -> void {
     state.rt = SwvkRtInfo(dakt::array{VK_FORMAT_R8G8B8A8_UNORM}, kDepth, 0U);
   },
   [](State& state) -> void {
     state.rt = SwvkRtInfo(dakt::array{kColor}, VK_FORMAT_D32_SFLOAT, 0U);
   },
   [](State& state) -> void { state.ms.setSampleCount(VK_SAMPLE_COUNT_2_BIT); },
   [](State& state) -> void { state.ms = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, 0U, VK_FALSE); },
   [](State& state) -> void { state.ms = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, 1U, VK_TRUE); },
   [](State& state) -> void { state.om = SwvkOmInfo(VK_TRUE, VK_LOGIC_OP_COPY, 0U); },
   [](State& state) -> void { state.om.setFeedbackLoop(VK_IMAGE_ASPECT_DEPTH_BIT); },
   [](State& state) -> void {
     state.omBlend[0U] = makeBlend(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO);
   },
   [](State& state) -> void {
     state.omBlend[0U] = makeBlend(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ZERO);
   },
   [](State& state) -> void {
     state.omBlend[0U] = makeBlend(VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE);
   },
   [](State& state) -> void {
     state.omBlend[0U] = makeBlend(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, kRed);
   },
  });

  const Setup                       Plain;
  const SwvkGraphicsPipelineShaders Shaders{.vs = makeVs(), .fs = makeFs()};

  State                             base = makeState();
  base.rt                                = SwvkRtInfo(dakt::array{kColor}, kDepth, 0U);
  base.omBlend[0U]                       = makeBlend(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE);

  const SwvkGraphicsPipelineFragmentOutputState Base(Plain.device.ptr(), base, Shaders);

  for (const Change& modify : kChanges) {
    State other = base;
    modify(other);

    const SwvkGraphicsPipelineFragmentOutputState Other(Plain.device.ptr(), other, Shaders);
    checker.check(!Other.eq(Base) && Other.hash() != Base.hash(), "every property matters");
  }

  // Blend factors that are not used
  State disabled      = makeState();
  State ignored       = disabled;
  ignored.omBlend[0U] = SwvkOmAttachmentBlend(VK_FALSE,
                                              VK_BLEND_FACTOR_ONE,
                                              VK_BLEND_FACTOR_ONE,
                                              VK_BLEND_OP_MAX,
                                              VK_BLEND_FACTOR_ONE,
                                              VK_BLEND_FACTOR_ONE,
                                              VK_BLEND_OP_MAX,
                                              kAll);
  const SwvkGraphicsPipelineFragmentOutputState A(Plain.device.ptr(), disabled, Shaders);
  const SwvkGraphicsPipelineFragmentOutputState B(Plain.device.ptr(), ignored, Shaders);
  checker.check(A.eq(B) && A.hash() == B.hash(), "factors do not matter without blending");
}

void checkFragmentLibrary(test::Checker& checker) {
  Setup setup({.model = Model::kHeap, .dynamicState3 = true, .sampleLocations = true});

  State state = makeState();
  state.om =
    SwvkOmInfo(VK_FALSE, VK_LOGIC_OP_CLEAR, VK_IMAGE_ASPECT_COLOR_BIT | VK_IMAGE_ASPECT_DEPTH_BIT);
  state.ms          = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, 1U, VK_TRUE);
  state.omBlend[0U] = makeBlend(VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE);

  const auto Create = [&setup, &state](SwvkShaderFlags flags) -> const fake::Record& {
    const SwvkGraphicsPipelineFragmentOutputState Output(
      setup.device.ptr(), state, {.vs = makeVs(), .fs = makeFs({.outputs = 1U, .flags = flags})});
    return fake::recordOf(setup.manager.createFragmentOutputLibrary(Output)->getHandle());
  };

  const fake::Record& plain = Create({});
  checker.check(plain.libraryFlags
                  == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT
                  && plain.flags
                  == (VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR
                      | VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT
                      | VK_PIPELINE_CREATE_2_COLOR_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT
                      | VK_PIPELINE_CREATE_2_DEPTH_STENCIL_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT)
                  && plain.colorFormats
                  == dakt::vector<VkFormat>{kColor}
                  && plain.baseIndex
                  == -1,
                "flags of the fragment output library");
  checker.check(plain.dynamicStates
                  == dakt::vector<VkDynamicState>{VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_ENABLE_EXT,
                                                  VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT,
                                                  VK_DYNAMIC_STATE_BLEND_CONSTANTS}
                  && plain.sampleMask
                  == 1U
                  && plain.multisampleState().alphaToCoverageEnable
                  == VK_TRUE
                  && plain.multisampleState().rasterizationSamples
                  == VK_SAMPLE_COUNT_1_BIT,
                "multisample state is baked in without sample rate shading");

  const fake::Record& sampleRate = Create(SwvkShaderFlag::kHasSampleRateShading);
  checker.check(sampleRate.isDynamic(VK_DYNAMIC_STATE_RASTERIZATION_SAMPLES_EXT)
                  && sampleRate.isDynamic(VK_DYNAMIC_STATE_SAMPLE_MASK_EXT)
                  && sampleRate.isDynamic(VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT)
                  && !sampleRate.sampleMask.has_value()
                  && sampleRate.multisampleState().alphaToCoverageEnable
                  == VK_FALSE
                  && sampleRate.multisampleState().sampleShadingEnable
                  == VK_TRUE,
                "multisample state is dynamic with sample rate shading");

  const fake::Record& exportsMask =
    Create(SwvkShaderFlag::kHasSampleRateShading | SwvkShaderFlag::kExportsSampleMask);
  checker.check(exportsMask.isDynamic(VK_DYNAMIC_STATE_SAMPLE_MASK_EXT)
                  && !exportsMask.isDynamic(VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT),
                "alpha to coverage is never used with an exported sample mask");
}

void checkPreRasterization(test::Checker& checker) {
  const SwvkGraphicsPipelineShaders               Shaders{.vs = makeVs(), .fs = makeFs()};
  State                                           state = makeState();

  const SwvkGraphicsPipelinePreRasterizationState Plain(state, Shaders);
  checker.check(Plain.rsInfo.depthClampEnable
                  == VK_TRUE
                  && Plain.rsInfo.lineWidth
                  == 1.0F
                  && Plain.rsInfo.pNext
                  == &Plain.rsDepthClipInfo
                  && Plain.rsDepthClipInfo.depthClipEnable
                  == VK_TRUE
                  && Plain.rsDepthClipInfo.pNext
                  == nullptr
                  && Plain.rsInfo.rasterizerDiscardEnable
                  == VK_FALSE,
                "filled triangles");

  const SwvkGraphicsPipelinePreRasterizationState Discard(
    state, {.vs = makeShader(VK_SHADER_STAGE_VERTEX_BIT, {}), .fs = nullptr});
  checker.check(Discard.rsInfo.rasterizerDiscardEnable
                  == VK_TRUE
                  && Discard.rsInfo.pNext
                  == nullptr
                  && !Discard.eq(Plain),
                "no rasterization");

  state.rs = SwvkRsInfo(VK_FALSE,
                        VK_POLYGON_MODE_FILL,
                        0U,
                        VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE_EXT,
                        VK_FALSE,
                        VK_LINE_RASTERIZATION_MODE_RECTANGULAR);
  const SwvkGraphicsPipelinePreRasterizationState Conservative(state, Shaders);
  checker.check(Conservative.rsInfo.pNext
                  == &Conservative.rsConservativeInfo
                  && Conservative.rsConservativeInfo.pNext
                  == &Conservative.rsDepthClipInfo
                  && Conservative.rsDepthClipInfo.depthClipEnable
                  == VK_FALSE
                  && Conservative.rsInfo.lineWidth
                  == 1.0F,
                "conservative rasterization, and a line mode that does not matter");
  checker.check(!Conservative.eq(Plain) && Conservative.hash() != Plain.hash(), "other state");

  constexpr float kWideLine = 1.4F;

  state.rs = makeRasterizer(VK_POLYGON_MODE_LINE, VK_LINE_RASTERIZATION_MODE_RECTANGULAR);
  const SwvkGraphicsPipelinePreRasterizationState Lines(state, Shaders);
  checker.check(Lines.rsInfo.pNext
                  == &Lines.rsLineInfo
                  && Lines.rsLineInfo.lineRasterizationMode
                  == VK_LINE_RASTERIZATION_MODE_RECTANGULAR
                  && Lines.rsInfo.lineWidth
                  == kWideLine,
                "rectangular lines are wider");

  state.rs = makeRasterizer(VK_POLYGON_MODE_LINE, VK_LINE_RASTERIZATION_MODE_RECTANGULAR_SMOOTH);
  checker.check(
    SwvkGraphicsPipelinePreRasterizationState(state, Shaders).rsLineInfo.lineRasterizationMode
      == VK_LINE_RASTERIZATION_MODE_RECTANGULAR_SMOOTH,
    "smooth lines");

  state.ms = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, 1U, VK_TRUE);
  const SwvkGraphicsPipelinePreRasterizationState Coverage(state, Shaders);
  checker.check(Coverage.rsLineInfo.lineRasterizationMode
                  == VK_LINE_RASTERIZATION_MODE_RECTANGULAR
                  && Coverage.rsInfo.lineWidth
                  == 1.0F,
                "smooth lines cannot be combined with alpha to coverage");
}

void checkLineRendering(test::Checker& checker) {
  const auto IsLine = [](VkPrimitiveTopology topology, VkPolygonMode mode) -> bool {
    State state = makeState();
    state.ia    = SwvkIaInfo(topology, VK_FALSE, 0U);
    state.rs    = makeRasterizer(mode);
    return SwvkGraphicsPipelinePreRasterizationState::isLineRendering(state);
  };

  checker.check(IsLine(VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_POLYGON_MODE_FILL)
                  && IsLine(VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, VK_POLYGON_MODE_FILL)
                  && IsLine(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, VK_POLYGON_MODE_LINE),
                "lines and wire frames");
  checker.check(!IsLine(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_POLYGON_MODE_FILL)
                  && !IsLine(VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_POLYGON_MODE_LINE)
                  && !IsLine(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_POLYGON_MODE_POINT),
                "triangles and points");
}

void checkDynamicState(test::Checker& checker) {
  constexpr uint32t                      kBaseCount = 6U;

  const Setup                            Plain({.dynamicState3 = true, .sampleLocations = true});
  const SwvkGraphicsPipelineShaders      Shaders{.vs = makeVs(), .fs = makeFs()};

  State                                  state = makeState();
  const SwvkGraphicsPipelineDynamicState Base(Plain.device.ptr(), state, Shaders);
  checker.check(Base.dyInfo.dynamicStateCount
                  == kBaseCount
                  && Base.dyInfo.pDynamicStates
                  == Base.dyStates.data()
                  && Base.dyStates[0U]
                  == VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
                "state that is always dynamic");

  const auto CountOf = [&Plain, &Shaders](const State& other) -> uint32t {
    return SwvkGraphicsPipelineDynamicState(Plain.device.ptr(), other, Shaders)
      .dyInfo.dynamicStateCount;
  };

  State depth          = state;
  depth.rt             = SwvkRtInfo(dakt::array{kColor}, VK_FORMAT_D32_SFLOAT, 0U);

  const uint32t Bounds = Plain.device->features().core.features.depthBounds != VK_FALSE ? 2U : 0U;
  checker.check(CountOf(depth) == kBaseCount + 3U + Bounds, "depth test");

  constexpr uint32t kStencilCount = 5U;
  depth.rt                        = SwvkRtInfo(dakt::array{kColor}, kDepth, 0U);
  checker.check(CountOf(depth) == kBaseCount + 3U + Bounds + kStencilCount, "stencil test");

  State blend       = state;
  blend.omBlend[0U] = makeBlend(VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE);
  checker.check(CountOf(blend) == kBaseCount + 1U, "blend constants");

  State locations = state;
  locations.ms.setSampleCount(VK_SAMPLE_COUNT_4_BIT);
  locations.rs = SwvkRsInfo(VK_TRUE,
                            VK_POLYGON_MODE_FILL,
                            VK_SAMPLE_COUNT_1_BIT,
                            VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
                            VK_FALSE,
                            VK_LINE_RASTERIZATION_MODE_DEFAULT);
  checker.check(CountOf(locations) == kBaseCount + 2U, "sample locations");

  // Everything at once has to fit
  State all          = depth;
  all.omBlend        = blend.omBlend;
  all.rs             = locations.rs;
  all.ms             = locations.ms;
  all.il             = SwvkIlInfo(0U, 1U);
  all.ilBindings[0U] = SwvkIlBinding(0U, 0U, VK_VERTEX_INPUT_RATE_VERTEX, 0U);
  checker.check(CountOf(all) == SwvkGraphicsPipelineDynamicState::kMaxStates - 2U + Bounds,
                "all of them");

  const SwvkGraphicsPipelineDynamicState All(Plain.device.ptr(), all, Shaders);
  const SwvkGraphicsPipelineDynamicState Copy = All;
  checker.check(All.eq(Copy) && All.hash() == Copy.hash() && !All.eq(Base), "comparison");

  checker.check(
    SwvkGraphicsPipelineDynamicState(
      Plain.device.ptr(), state, {.vs = makeShader(VK_SHADER_STAGE_VERTEX_BIT, {}), .fs = nullptr})
        .dyInfo.dynamicStateCount
      == 0U,
    "no dynamic state without rasterization");
}

void checkLinkage(test::Checker& checker) {
  State state            = makeState();
  state.il               = SwvkIlInfo(1U, 1U);
  state.ilAttributes[0U] = SwvkIlAttribute(3U, 0U, VK_FORMAT_R32G32_SFLOAT, 0U);
  state.omSwizzle[0U]    = SwvkOmAttachmentSwizzle(kSwapped);
  state.omSwizzle[1U]    = SwvkOmAttachmentSwizzle(kSwapped);

  const ShaderRef Vs     = makeVs({.outputs = 1U, .flags = SwvkShaderFlag::kSemanticIo});
  const ShaderRef Fs     = makeFs({.outputs = 3U, .flatInputs = 1U});

  const SwvkGraphicsPipelineShaderState Linkage({.vs = Vs, .fs = Fs}, state);

  checker.check(Linkage.vsInfo.prevStageOutputs.computeMask() == 1U << 3U,
                "the vertex shader gets the locations of the vertex input");
  checker.check(Linkage.fsInfo.prevStage
                  == VK_SHADER_STAGE_VERTEX_BIT
                  && Linkage.fsInfo.prevStageOutputs.computeMask()
                  == 1U
                  && Linkage.fsInfo.semanticIo
                  && !Linkage.fsInfo.fsFlatShading
                  && !Linkage.fsInfo.fsDualSrcBlend
                  && !Linkage.fsInfo.sampleLocations,
                "the fragment shader gets the outputs of the vertex shader");
  checker.check(Linkage.fsInfo.rtSwizzles[0U].r
                  == VK_COMPONENT_SWIZZLE_B
                  && Linkage.fsInfo.rtSwizzles[1U].r
                  == VK_COMPONENT_SWIZZLE_IDENTITY,
                "only render targets that are bound are swizzled");

  state.rs          = SwvkRsInfo(VK_TRUE,
                                 VK_POLYGON_MODE_FILL,
                                 VK_SAMPLE_COUNT_1_BIT,
                                 VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
                                 VK_TRUE,
                                 VK_LINE_RASTERIZATION_MODE_DEFAULT);
  state.omBlend[0U] = makeBlend(VK_BLEND_FACTOR_SRC1_COLOR, VK_BLEND_FACTOR_ONE);
  state.ms.setSampleCount(VK_SAMPLE_COUNT_2_BIT);

  const SwvkGraphicsPipelineShaderState Special({.vs = Vs, .fs = Fs}, state);
  checker.check(Special.fsInfo.fsFlatShading
                  && Special.fsInfo.fsDualSrcBlend
                  && Special.fsInfo.sampleLocations
                  && !Special.eq(Linkage)
                  && Special.hash()
                  != Linkage.hash(),
                "state that the fragment shader is patched for");

  checker.check(SwvkGraphicsPipelineShaderState({.vs = Vs, .fs = nullptr}, state)
                  .fsInfo.eq(SwvkShaderLinkage()),
                "no fragment shader");
}

void checkShaders(test::Checker& checker) {
  const ShaderRef                   Vs = makeVs();
  const ShaderRef                   Fs = makeFs();
  const SwvkGraphicsPipelineShaders Both{.vs = Vs, .fs = Fs};

  checker.check(Both.validate() && !SwvkGraphicsPipelineShaders{.vs = Fs, .fs = nullptr}.validate(),
                "shaders have to be of their stage");
  checker.check(Both.eq({.vs = Vs, .fs = Fs})
                  && !Both.eq({.vs = Vs, .fs = nullptr})
                  && Both.hash()
                  != SwvkGraphicsPipelineShaders{.vs = Vs, .fs = nullptr}.hash(),
                "comparison of shaders");
}

/// The pipeline that is linked first, and the optimized one that replaces it
void checkVariants(test::Checker& checker, Model model, VkPipelineCreateFlags2 flags) {
  constexpr usize       kLibraries = 4U;

  Setup                 setup({.model = model});
  const ShaderRef       Vs        = makeVs({.outputs = 1U, .specConstants = 1U});
  const ShaderRef       Fs        = makeFs({.inputs = 1U, .outputs = 1U, .specConstants = 2U});
  SwvkGraphicsPipeline* pPipeline = setup.manager.createGraphicsPipeline({.vs = Vs, .fs = Fs});

  constexpr uint32t     kValue    = 9U;
  State                 state     = makeState();
  state.sc.specConstants[1U]      = kValue;
  // Not used by any shader
  state.sc.specConstants[2U]      = kValue;

  const SwvkGraphicsPipelineHandle Base = pPipeline->getPipelineHandle(state);
  setup.wait();
  const SwvkGraphicsPipelineHandle Fast   = pPipeline->getPipelineHandle(state);
  const fake::Record&              linked = fake::recordOf(Base.handle);
  const fake::Record&              full   = fake::recordOf(Fast.handle);

  // The worker may be faster than this thread
  if (Base.type == SwvkGraphicsPipelineType::kBasePipeline) {
    checker.check(linked.libraries.size()
                    == kLibraries
                    && linked.stages.empty()
                    && linked.flags
                    == flags
                    && linked.libraryFlags
                    == 0U
                    && linked.baseIndex
                    == -1
                    && linked.layout
                    == pPipeline->getLayout()
                         ->getLayout(SwvkPipelineLayoutType::kIndependent)
                         ->getPipelineLayout(),
                  "the first pipeline is linked from libraries");
    checker.check(fake::recordOf(linked.libraries[0U]).libraryFlags
                    == VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT
                    && fake::recordOf(linked.libraries[1U]).libraryFlags
                    == VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT
                    && fake::recordOf(linked.libraries[2U]).libraryFlags
                    == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT
                    && fake::recordOf(linked.libraries[3U]).libraryFlags
                    == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT,
                  "one library for each part");
  }

  checker.check(
    Fast.type
      == SwvkGraphicsPipelineType::kFastPipeline
      && !full.isLinked()
      && full.flags
      == flags
      && full.stages.size()
      == 2U
      && full.layout
      == pPipeline->getLayout()->getLayout(SwvkPipelineLayoutType::kMerged)->getPipelineLayout(),
    "the optimized pipeline is complete");
  checker.check(full.stages[0U].second
                  == fake::SpecConstants{{1U, kValue}}
                  && full.stages[1U].second
                  == full.stages[0U].second,
                "both stages get the constants that one of them uses");
  checker.check(full.vertexInput.has_value()
                  && full.inputAssembly.has_value()
                  && full.rasterization.has_value()
                  && full.multisample.has_value()
                  && full.depthStencil.has_value()
                  && full.colorBlend.has_value()
                  && full.rendering.has_value()
                  && full.hasViewport
                  && !full.hasTessellation,
                "all state is given");
  checker.check(Fs->linkage().has_value() && Vs->linkage().has_value(),
                "the code is made for the pipeline state");
  checker.check(Fast.attachments.getColorAccess(0U)
                  == SwvkAccess::kWrite
                  && Fast.attachments.getColorAccess(1U)
                  == SwvkAccess::kNone
                  && Fast.attachments.getDepthAccess()
                  == SwvkAccess::kNone,
                "attachments that are written");
  checker.check(pPipeline->getSpecConstantMask() == 3U, "constants of both shaders");

  // Another state with the same pipelines
  const usize Created        = fake::createdCount();
  state.sc.specConstants[2U] = 0U;
  checker.check(pPipeline->getPipelineHandle(state).handle != VK_NULL_HANDLE, "another state");
  setup.wait();
  checker.check(pPipeline->getPipelineHandle(state).handle
                  == Fast.handle
                  && fake::createdCount()
                  == Created
                  && setup.manager.getPipelineCount().numGraphicsPipelines
                  == 2U,
                "states that only differ in unused constants share all pipelines");
}

/// Which states can use the libraries
void checkLinkConditions(test::Checker& checker) {
  struct Case {
      const char*   what              = nullptr;
      ShaderDesc    vs                = {.inputs = 0U};
      ShaderDesc    fs                = {.outputs = 1U};
      void          (*change)(State&) = nullptr;
      bool          expected          = false;
      fake::Options options           = {.model = Model::kLegacy};
  };

  constexpr auto kSampleRate = SwvkShaderFlag::kHasSampleRateShading;

  const auto Cases = dakt::to_array<Case>({
   {.what = "plain state", .change = [](State&) -> void {}, .expected = true},
   {.what   = "wire frame",
    .change = [](State& s) -> void { s.rs = makeRasterizer(VK_POLYGON_MODE_LINE); }},
   {.what   = "line mode for triangles",
    .change = [](State& s) -> void {
      s.rs = makeRasterizer(VK_POLYGON_MODE_FILL, VK_LINE_RASTERIZATION_MODE_BRESENHAM);
    },
    .expected = true},
   {.what   = "line mode for lines",
    .change = [](State& s) -> void {
      s.ia = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_FALSE, 0U);
      s.rs = makeRasterizer(VK_POLYGON_MODE_FILL, VK_LINE_RASTERIZATION_MODE_BRESENHAM);
    }},
   {.what = "no depth clip", .change = [](State& s) -> void { s.rs = SwvkRsInfo(); }},
   {.what     = "dynamic depth clip",
    .change   = [](State& s) -> void { s.rs = SwvkRsInfo(); },
    .expected = true,
    .options  = {.dynamicState3 = true}},
   {.what = "missing vertex input", .vs = {.inputs = 1U}, .change = [](State&) -> void {}},
   {.what = "missing fragment input",
    .fs   = {.inputs = 1U, .outputs = 1U},
    .change = [](State&) -> void {}},
   {.what   = "dual-source blending",
    .change = [](State& s) -> void {
      s.omBlend[0U] = makeBlend(VK_BLEND_FACTOR_SRC1_COLOR, VK_BLEND_FACTOR_ONE);
    }},
   {.what   = "swizzled render target",
    .change = [](State& s) -> void { s.omSwizzle[0U] = SwvkOmAttachmentSwizzle(kSwapped); }},
   {.what     = "swizzled render target that is not written",
    .fs       = {},
    .change   = [](State& s) -> void { s.omSwizzle[0U] = SwvkOmAttachmentSwizzle(kSwapped); },
    .expected = true},
   {.what     = "sample rate shading with one sample",
    .fs       = {.outputs = 1U, .flags = kSampleRate},
    .change   = [](State&) -> void {},
    .expected = true},
   {.what   = "sample rate shading with an empty mask",
    .fs     = {.outputs = 1U, .flags = kSampleRate},
    .change = [](State& s) -> void { s.ms = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, 0U, VK_FALSE); }},
   {.what   = "sample rate shading with more samples",
    .fs     = {.outputs = 1U, .flags = kSampleRate},
    .change = [](State& s) -> void { s.ms.setSampleCount(VK_SAMPLE_COUNT_4_BIT); }},
   {.what     = "sample rate shading with a dynamic sample count",
    .fs       = {.outputs = 1U, .flags = kSampleRate},
    .change   = [](State& s) -> void { s.ms.setSampleCount(VK_SAMPLE_COUNT_4_BIT); },
    .expected = true,
    .options  = {.dynamicState3 = true}},
   {.what   = "sample rate shading with alpha to coverage",
    .fs     = {.outputs = 1U, .flags = kSampleRate},
    .change = [](State& s) -> void { s.ms = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, 1U, VK_TRUE); }},
   {.what     = "alpha to coverage does not matter with an exported mask",
    .fs       = {.outputs = 1U, .flags = kSampleRate | SwvkShaderFlag::kExportsSampleMask},
    .change   = [](State& s) -> void { s.ms = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, 1U, VK_TRUE); },
    .expected = true},
   {.what   = "sample rate shading with sample locations",
    .fs     = {.outputs = 1U, .flags = kSampleRate},
    .change = [](State& s) -> void {
      s.ms.setSampleCount(VK_SAMPLE_COUNT_4_BIT);
      s.rs = SwvkRsInfo(VK_TRUE,
                        VK_POLYGON_MODE_FILL,
                        VK_SAMPLE_COUNT_1_BIT,
                        VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
                        VK_FALSE,
                        VK_LINE_RASTERIZATION_MODE_DEFAULT);
    },
    .options = {.dynamicState3 = true}},
   {.what   = "flat shading of an input that needs it",
    .vs     = {.outputs = 1U},
    .fs     = {.inputs = 1U, .outputs = 1U, .flatInputs = 1U},
    .change = [](State& s) -> void {
      s.rs = SwvkRsInfo(VK_TRUE,
                        VK_POLYGON_MODE_FILL,
                        0U,
                        VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
                        VK_TRUE,
                        VK_LINE_RASTERIZATION_MODE_DEFAULT);
    }},
   {.what   = "conservative rasterization",
    .change = [](State& s) -> void {
      s.rs = SwvkRsInfo(VK_TRUE,
                        VK_POLYGON_MODE_FILL,
                        0U,
                        VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE_EXT,
                        VK_FALSE,
                        VK_LINE_RASTERIZATION_MODE_DEFAULT);
    }},
   {.what    = "no library support",
    .change  = [](State&) -> void {},
    .options = {.pipelineLibraries = false}},
  });

  for (const Case& test : Cases) {
    Setup setup(test.options);
    State state = makeState();
    test.change(state);

    setup.get({.vs = makeVs(test.vs), .fs = makeFs(test.fs)}, state);

    bool linked   = false;
    bool complete = false;

    for (VkPipeline Handle : fake::state().order) {
      const fake::Record& record = fake::recordOf(Handle);
      linked                     = linked || record.isLinked();
      complete                   = complete || record.stages.size() == 2U;
    }

    checker.check(linked == test.expected && complete, test.what);
  }
}

void checkFlags(test::Checker& checker) {
  using enum SwvkGraphicsPipelineFlag;

  Setup      setup;

  const auto FlagsOf = [&setup](const ShaderRef& vs,
                                const ShaderRef& fs) -> SwvkGraphicsPipelineFlags {
    return setup.manager.createGraphicsPipeline({.vs = vs, .fs = fs})->flags();
  };

  constexpr auto kSampleFlags =
    SwvkShaderFlag::kHasSampleRateShading | SwvkShaderFlag::kExportsSampleMask;

  const ShaderRef Discard = makeShader(VK_SHADER_STAGE_VERTEX_BIT, {});

  checker.check(FlagsOf(makeVs(), makeFs()).isClear(), "no flags");
  checker.check(FlagsOf(makeVs(), makeFs({.flags = kSampleFlags}))
                  == (kHasSampleRateShading | kHasSampleMaskExport),
                "flags of the fragment shader");
  checker.check(FlagsOf(Discard, makeFs({.flags = kSampleFlags}))
                  == SwvkGraphicsPipelineFlags(kHasRasterizerDiscard),
                "the fragment shader does not matter without rasterization");
  checker.check(FlagsOf(makeVs({.flags = SwvkShaderFlag::kExportsLayer}), nullptr)
                  == SwvkGraphicsPipelineFlags(kHasLayerExport),
                "layered rendering");

  SwvkGraphicsPipeline* pStorage =
    setup.manager.createGraphicsPipeline({.vs = makeVs(), .fs = makeFs({.storage = true})});
  checker.check(pStorage->flags() == (kHasStorageDescriptors | kUnrollMergedDraws),
                "shader that writes a buffer");
  checker.check(dakt::string_view(pStorage->debugName()) == "[vertex_sha] [fragment] ",
                "debug name");

  State                           state   = makeState();
  const SwvkGlobalPipelineBarrier Barrier = pStorage->getGlobalBarrier(state);
  checker.check((Barrier.stages & VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT)
                  != 0U
                  && (Barrier.stages & VK_PIPELINE_STAGE_VERTEX_INPUT_BIT)
                  == 0U
                  && (Barrier.access & VK_ACCESS_SHADER_WRITE_BIT)
                  != 0U,
                "barrier for the resources of the shaders");

  state.il = SwvkIlInfo(0U, 1U);
  checker.check(
    (pStorage->getGlobalBarrier(state).stages & VK_PIPELINE_STAGE_VERTEX_INPUT_BIT)
      != 0U
      && (pStorage->getGlobalBarrier(state).access & VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT)
      != 0U,
    "barrier for vertex buffers");
}

void checkDiscard(test::Checker& checker) {
  Setup                            setup;
  const SwvkGraphicsPipelineHandle Handle =
    setup.get({.vs = makeShader(VK_SHADER_STAGE_VERTEX_BIT, {}), .fs = makeFs()}, makeState())
      .first;

  checker.check(
    Handle.handle != VK_NULL_HANDLE && Handle.attachments.getColorAccess(0U) == SwvkAccess::kNone,
    "a pipeline without rasterization writes nothing");

  bool linked   = false;
  bool complete = false;

  for (VkPipeline Pipeline : fake::state().order) {
    const fake::Record& record = fake::recordOf(Pipeline);
    linked                     = linked || record.libraries.size() == 2U;
    complete                   = complete
                                 || (record.stages.size()
                                     == 1U
                                     && record.libraryFlags
                                     == 0U
                                     && record.rasterizationState().rasterizerDiscardEnable
                                     == VK_TRUE
                                     && !record.multisample.has_value()
                                     && !record.colorBlend.has_value()
                                     && !record.rendering.has_value()
                                     && !record.hasViewport);
  }

  checker.check(linked && complete, "only the vertex stages are used");
}

void checkValidation(test::Checker& checker) {
  Setup                 setup({.config = "swvk.numCompilerThreads = 1"});
  SwvkGraphicsPipeline* pPipeline = setup.manager.createGraphicsPipeline(
    {.vs = makeVs(), .fs = makeFs({.outputs = 1U, .specConstants = 1U})});

  State patches    = makeState();
  patches.ia       = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, VK_FALSE, 3U);

  State undefined  = makeState();
  undefined.ia     = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_MAX_ENUM, VK_FALSE, 0U);

  State attributes = makeState();
  attributes.il    = SwvkIlInfo(kMaxNumVertexAttributes + 1U, 0U);

  State bindings   = makeState();
  bindings.il      = SwvkIlInfo(0U, kMaxNumVertexBindings + 1U);

  for (const State& state : {patches, undefined, attributes, bindings}) {
    checker.check(pPipeline->getPipelineHandle(state).handle == VK_NULL_HANDLE, "invalid state");
  }

  // The wire frame mode makes linking impossible, so that anything valid is compiled
  const auto Compiles = [pPipeline](const State& state) -> bool {
    const usize Before = fake::createdCount();
    pPipeline->compilePipeline(state);
    return fake::createdCount() != Before;
  };

  checker.check(!Compiles(makeState()), "a state that can be linked is not compiled in advance");

  State wire                     = makeState();
  wire.rt                        = SwvkRtInfo();
  wire.rs                        = makeRasterizer(VK_POLYGON_MODE_LINE);

  State constants                = wire;
  constants.sc.specConstants[3U] = 1U;

  State conservative             = wire;
  conservative.rs                = SwvkRsInfo(VK_TRUE,
                                              VK_POLYGON_MODE_LINE,
                                              0U,
                                              VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE_EXT,
                                              VK_FALSE,
                                              VK_LINE_RASTERIZATION_MODE_DEFAULT);

  State unbound                  = wire;
  unbound.il                     = SwvkIlInfo(1U, 0U);
  unbound.ilAttributes[0U]       = SwvkIlAttribute(0U, 0U, VK_FORMAT_R32G32_SFLOAT, 0U);

  State target                   = wire;
  target.rt                      = makeState().rt;
  checker.check(!Compiles(target), "a render target format that the fake device does not support");

  checker.check(!Compiles(constants) && !Compiles(conservative) && !Compiles(unbound),
                "states that the device or the shaders do not support");
  checker.check(Compiles(wire) && !Compiles(wire), "a valid state is compiled once");
}

/// A failed optimized pipeline, a failed link and a failed state library
void checkFailures(test::Checker& checker) {
  Setup      setup;

  const auto IsLinked   = [](const fake::Record& record) -> bool { return record.isLinked(); };
  const auto IsComplete = [](const fake::Record& record) -> bool {
    return record.stages.size() == 2U;
  };

  fake::state().shouldFail = IsLinked;
  checker.check(setup.get({.vs = makeVs(), .fs = makeFs()}, makeState()).first.type
                  == SwvkGraphicsPipelineType::kFastPipeline,
                "the optimized pipeline is used if linking fails");

  fake::state().shouldFail = IsComplete;
  const SwvkGraphicsPipelineShaders Shaders{.vs = makeVs(), .fs = makeFs()};
  setup.get(Shaders, makeState());
  checker.check(setup.get(Shaders, makeState()).second.isLinked(),
                "the linked pipeline stays if the optimized one fails");

  fake::state().shouldFail = [](const fake::Record&) -> bool { return true; };
  checker.check(setup.get({.vs = makeVs(), .fs = makeFs()}, makeState()).first.handle
                  == VK_NULL_HANDLE,
                "nothing works");

  State other = makeState();
  other.ia    = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_FALSE, 0U);
  bool thrown = false;

  try {
    setup.get(Shaders, other);
  } catch (const SwvkError&) {
    thrown = true;
  }

  fake::state().shouldFail = {};
  checker.check(thrown && setup.get(Shaders, other).first.handle != VK_NULL_HANDLE,
                "a state library that failed is tried again");
}

/// Linked pipelines are destroyed once nothing uses them, if they are tracked
void checkLifetime(test::Checker& checker) {
  {
    Setup                 setup({.config = "swvk.trackPipelineLifetime = True"});
    SwvkGraphicsPipeline* pPipeline =
      setup.manager.createGraphicsPipeline({.vs = makeVs(), .fs = makeFs()});

    pPipeline->acquirePipeline();
    static_cast<void>(pPipeline->getPipelineHandle(makeState()));
    setup.wait();

    const auto CountLinked = []() -> usize {
      usize result = 0U;

      for (VkPipeline Handle : fake::state().order) {
        if (fake::recordOf(Handle).isLinked()
            && test::fake::shader::pipelineOf(Handle).destroyCalls
            == 0) {
          result += 1U;
        }
      }

      return result;
    };

    checker.check(CountLinked() == 1U, "a linked pipeline in use");
    const usize Before = fake::liveCount();
    pPipeline->releasePipeline();
    // The linked pipeline and the libraries of both shaders
    checker.check(CountLinked() == 0U && fake::liveCount() == Before - 3U,
                  "the linked pipeline and its libraries go when they are not needed");
    checker.check(pPipeline->getPipelineHandle(makeState()).type
                    == SwvkGraphicsPipelineType::kFastPipeline,
                  "the optimized pipeline stays");
  }

  checker.check(fake::liveCount() == 0U && !fake::wasDestroyedTwice(), "nothing is left");

  {
    // If linked pipelines are all there is, they have to stay
    Setup                 setup({.config = "swvk.trackPipelineLifetime = True;"
                                           "swvk.enableGraphicsPipelineLibrary = True"});
    SwvkGraphicsPipeline* pPipeline =
      setup.manager.createGraphicsPipeline({.vs = makeVs(), .fs = makeFs()});

    pPipeline->acquirePipeline();
    VkPipeline Handle = pPipeline->getPipelineHandle(makeState()).handle;
    setup.wait();
    pPipeline->releasePipeline();
    checker.check(pPipeline->getPipelineHandle(makeState()).handle
                    == Handle
                    && fake::recordOf(Handle).isLinked(),
                  "only linked pipelines are used");
  }

  checker.check(fake::liveCount() == 0U && !fake::wasDestroyedTwice(), "nothing is left");
}

/// A pipeline without rasterization, or one that failed, must not release a library it never used
void checkLibraryUse(test::Checker& checker) {
  Setup           setup({.config = "swvk.trackPipelineLifetime = True"});
  const ShaderRef Fs  = makeFs();

  const auto      Use = [&setup, &Fs](const ShaderRef& vs) -> SwvkGraphicsPipeline* {
    SwvkGraphicsPipeline* pPipeline = setup.manager.createGraphicsPipeline({.vs = vs, .fs = Fs});
    pPipeline->acquirePipeline();
    static_cast<void>(pPipeline->getPipelineHandle(makeState()));
    setup.wait();
    return pPipeline;
  };

  const auto CountFragmentLibraries = []() -> usize {
    usize result = 0U;

    for (VkPipeline Handle : fake::state().order) {
      if (fake::recordOf(Handle).libraryFlags
          == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT
          && test::fake::shader::pipelineOf(Handle).destroyCalls
          == 0) {
        result += 1U;
      }
    }

    return result;
  };

  SwvkGraphicsPipeline* pFirst  = Use(makeVs());
  SwvkGraphicsPipeline* pSecond = Use(makeVs());
  SwvkGraphicsPipeline* pOther  = Use(makeShader(VK_SHADER_STAGE_VERTEX_BIT, {}));

  pOther->releasePipeline();
  pFirst->releasePipeline();
  checker.check(CountFragmentLibraries() == 1U, "the library is still in use by one pipeline");

  pSecond->releasePipeline();
  checker.check(CountFragmentLibraries() == 0U, "the last pipeline releases it");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  checkShaders(checker);
  checkVertexInput(checker);
  checkVertexLibrary(checker);
  checkBlendMasks(checker);
  checkBlendFactors(checker);
  checkFragmentOutput(checker);
  checkOutputDifferences(checker);
  checkFragmentLibrary(checker);
  checkPreRasterization(checker);
  checkLineRendering(checker);
  checkDynamicState(checker);
  checkLinkage(checker);
  checkVariants(checker, Model::kLegacy, 0U);
  checkVariants(checker, Model::kBuffer, VK_PIPELINE_CREATE_2_DESCRIPTOR_BUFFER_BIT_EXT);
  checkVariants(checker, Model::kHeap, VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT);
  checkLinkConditions(checker);
  checkFlags(checker);
  checkDiscard(checker);
  checkValidation(checker);
  checkFailures(checker);
  checkLifetime(checker);
  checkLibraryUse(checker);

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
