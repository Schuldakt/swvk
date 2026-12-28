/// @file pipeline_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Creates pipelines from the built-in shaders on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <d3d9/shaders/convert_l6v5u5_comp.hxx>
#include <d3d9/shaders/fixed_function_frag.hxx>
#include <d3d9/shaders/fixed_function_sample_frag.hxx>
#include <d3d9/shaders/fixed_function_vert.hxx>
#include <hud/shaders/time_eval_comp.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/compute.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_spirv.hxx>
#include <swtor-vk/shaders/present_vert.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::RealDevice;

using State                                  = SwvkGraphicsPipelineStateInfo;
using NamedStates                            = dakt::vector<dakt::pair<dakt::string_view, State>>;

// How the D3D9 frontend numbers the sets of the fixed-function shaders
constexpr uint32t               kSamplerSet  = 0U;
constexpr uint32t               kTextureSet  = 1U;
constexpr uint32t               kConstantSet = 2U;
constexpr uint32t               kSpecDataSet = 3U;

constexpr VkColorComponentFlags kAll         = VK_COLOR_COMPONENT_R_BIT
                                               | VK_COLOR_COMPONENT_G_BIT
                                               | VK_COLOR_COMPONENT_B_BIT
                                               | VK_COLOR_COMPONENT_A_BIT;

constexpr VkFormat              kColor       = VK_FORMAT_B8G8R8A8_UNORM;
constexpr VkFormat              kDepth       = VK_FORMAT_D32_SFLOAT_S8_UINT;
constexpr uint32t               kFullMask    = 0xFFFFU;

/// @returns A constant buffer of the fixed-function shaders
auto makeConstantBuffer(uint32t binding, VkDescriptorType type) -> SwvkBindingInfo {
  SwvkBindingInfo info;
  info.set            = kConstantSet;
  info.binding        = binding;
  info.resourceIndex  = binding;
  info.descriptorType = type;
  info.access         = type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? VK_ACCESS_UNIFORM_READ_BIT
                                                                  : VK_ACCESS_SHADER_READ_BIT;
  info.flags.set(SwvkDescriptorFlag::kUniformBuffer);
  return info;
}

/// @returns A resource that is accessed through a view
auto makeResource(uint32t          binding,
                  VkDescriptorType type,
                  VkImageViewType  view,
                  VkAccessFlags    access) -> SwvkBindingInfo {
  SwvkBindingInfo info;
  info.binding        = binding;
  info.resourceIndex  = binding;
  info.descriptorType = type;
  info.viewType       = view;
  info.access         = access;
  return info;
}

/// Push data that all graphics stages share: fog and alpha test parameters
constexpr SwvkPushDataBlock kSharedPushData(0U, 16U, 4U, 0U);

/// @returns The fixed-function vertex shader, as the D3D9 frontend creates it
auto makeFixedFunctionVs() -> Rc<SwvkShader> {
  constexpr uint32t kPushDataSize = 20U;

  const dakt::array Bindings      = {
   makeConstantBuffer(0U, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER),
   makeConstantBuffer(1U, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER),
   makeConstantBuffer(2U, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
  };

  SwvkSpirvShaderCreateInfo info;
  info.bindings       = Bindings;
  info.sharedPushData = kSharedPushData;
  info.localPushData =
    SwvkPushDataBlock(VK_SHADER_STAGE_VERTEX_BIT, kMaxSharedPushDataSize, kPushDataSize, 4U, 0U);
  info.specDataBuffer = SwvkShaderBinding(VK_SHADER_STAGE_VERTEX_BIT, kSpecDataSet, 0U);
  info.debugName      = "FF VS";

  return makeRc<SwvkSpirvShader>(info, SpirvCodeBuffer(shaders::kD3d9FixedFunctionVert));
}

/// @returns The fixed-function pixel shader, as the D3D9 frontend creates it
auto makeFixedFunctionFs(dakt::span<const uint32t> code) -> Rc<SwvkShader> {
  constexpr uint32t kTextures               = 8U;
  constexpr uint32t kSharedBinding          = 5U;
  // The texture factor, then a 16-bit sampler index for each texture
  constexpr uint32t kSamplerOffset          = kMaxSharedPushDataSize + 4U;
  constexpr uint32t kPushDataSize           = 20U;
  constexpr uint64t kSamplerDwords          = 0x1EU;
  // The two colors
  constexpr uint32t             kFlatInputs = (1U << 9U) | (1U << 10U);

  dakt::vector<SwvkBindingInfo> bindings;
  bindings.push_back(makeConstantBuffer(kSharedBinding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER));

  SwvkBindingInfo& textures = bindings.emplace_back();
  textures.set              = kTextureSet;
  textures.descriptorType   = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  textures.access           = VK_ACCESS_SHADER_READ_BIT;
  textures.descriptorCount  = kTextures;

  for (uint32t i = 0U; i < kTextures; i++) {
    SwvkBindingInfo& sampler = bindings.emplace_back();
    sampler.resourceIndex    = i;
    sampler.descriptorType   = VK_DESCRIPTOR_TYPE_SAMPLER;
    sampler.blockOffset      = kSamplerOffset + (2U * i);
    sampler.flags.set(SwvkDescriptorFlag::kPushData);
  }

  SwvkSpirvShaderCreateInfo info;
  info.bindings          = bindings;
  info.flatShadingInputs = kFlatInputs;
  info.sharedPushData    = kSharedPushData;
  info.localPushData     = SwvkPushDataBlock(
    VK_SHADER_STAGE_FRAGMENT_BIT, kMaxSharedPushDataSize, kPushDataSize, 4U, kSamplerDwords);
  info.samplerHeap    = SwvkShaderBinding(VK_SHADER_STAGE_FRAGMENT_BIT, kSamplerSet, 0U);
  info.specDataBuffer = SwvkShaderBinding(VK_SHADER_STAGE_FRAGMENT_BIT, kSpecDataSet, 0U);
  info.debugName      = "FF FS";

  return makeRc<SwvkSpirvShader>(info, SpirvCodeBuffer(code));
}

/// @returns A vertex shader without any resources or inputs
auto makePlainVs() -> Rc<SwvkShader> {
  return makeRc<SwvkSpirvShader>(SwvkSpirvShaderCreateInfo{},
                                 SpirvCodeBuffer(shaders::kPresentVert));
}

/// @returns A shader that converts a texture format
auto makeConvertCs() -> Rc<SwvkShader> {
  const dakt::array Bindings = {
   makeResource(
     0U, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_IMAGE_VIEW_TYPE_2D, VK_ACCESS_SHADER_WRITE_BIT),
   makeResource(1U,
                VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
                VK_IMAGE_VIEW_TYPE_MAX_ENUM,
                VK_ACCESS_SHADER_READ_BIT),
  };

  constexpr uint32t         kPushDataSize = 8U;

  SwvkSpirvShaderCreateInfo info;
  info.bindings      = Bindings;
  info.localPushData = SwvkPushDataBlock(VK_SHADER_STAGE_COMPUTE_BIT, 0U, kPushDataSize, 4U, 0U);

  return makeRc<SwvkSpirvShader>(info, SpirvCodeBuffer(shaders::kD3d9ConvertL6v5u5Comp));
}

/// @returns A shader with storage buffers
auto makeStorageCs() -> Rc<SwvkShader> {
  constexpr VkAccessFlags kReadWrite = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  constexpr auto          kStorage   = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  constexpr auto          kNoView    = VK_IMAGE_VIEW_TYPE_MAX_ENUM;

  const dakt::array       Bindings   = {
   makeResource(0U, kStorage, kNoView, kReadWrite),
   makeResource(1U, kStorage, kNoView, VK_ACCESS_SHADER_WRITE_BIT),
   makeResource(2U, kStorage, kNoView, VK_ACCESS_SHADER_WRITE_BIT),
   makeResource(3U, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, kNoView, VK_ACCESS_SHADER_WRITE_BIT),
  };

  constexpr uint32t         kPushDataSize = 16U;

  SwvkSpirvShaderCreateInfo info;
  info.bindings      = Bindings;
  info.localPushData = SwvkPushDataBlock(VK_SHADER_STAGE_COMPUTE_BIT, 0U, kPushDataSize, 4U, 0U);

  return makeRc<SwvkSpirvShader>(info, SpirvCodeBuffer(shaders::kHudTimeEvalComp));
}

auto makeRasterizer(VkPolygonMode              polygonMode = VK_POLYGON_MODE_FILL,
                    VkSampleCountFlags         sampleCount = 0U,
                    VkBool32                   flatShading = VK_FALSE,
                    VkLineRasterizationModeEXT lineMode    = VK_LINE_RASTERIZATION_MODE_DEFAULT)
  -> SwvkRsInfo {
  return {VK_TRUE,
          polygonMode,
          sampleCount,
          VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
          flatShading,
          lineMode};
}

auto makeBlend(VkBlendFactor src, VkBlendFactor dst, VkColorComponentFlags mask = kAll)
  -> SwvkOmAttachmentBlend {
  return {VK_TRUE, src, dst, VK_BLEND_OP_ADD, src, dst, VK_BLEND_OP_ADD, mask};
}

auto makeTargets(dakt::span<const VkFormat> colors, VkFormat depth) -> SwvkRtInfo {
  return {colors, depth, 0U};
}

/// @returns A state that draws a textured triangle list with depth test, and nothing special
auto makeState() -> State {
  constexpr uint32t kElementSize = 16U;
  constexpr uint32t kFog         = 14U;
  constexpr uint32t kPointSize   = 15U;
  constexpr uint32t kLocations   = 18U;

  State             state;
  state.ia = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE, 0U);
  state.rs = makeRasterizer();
  state.ms = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, kFullMask, VK_FALSE);
  state.rt = makeTargets(dakt::array{kColor}, kDepth);

  // Every input of the fixed-function vertex shader
  state.il = SwvkIlInfo(kLocations, 1U);
  state.ilBindings[0U] =
    SwvkIlBinding(0U, kLocations * kElementSize, VK_VERTEX_INPUT_RATE_VERTEX, 0U);

  for (uint32t i = 0U; i < kLocations; i++) {
    const VkFormat Format =
      i == kFog || i == kPointSize ? VK_FORMAT_R32_SFLOAT : VK_FORMAT_R32G32B32A32_SFLOAT;
    state.ilAttributes[i] = SwvkIlAttribute(i, 0U, Format, i * kElementSize);
  }

  state.omSwizzle.fill(SwvkOmAttachmentSwizzle({.r = VK_COMPONENT_SWIZZLE_R,
                                                .g = VK_COMPONENT_SWIZZLE_G,
                                                .b = VK_COMPONENT_SWIZZLE_B,
                                                .a = VK_COMPONENT_SWIZZLE_A}));
  state.omBlend.fill(SwvkOmAttachmentBlend(VK_FALSE,
                                           VK_BLEND_FACTOR_ZERO,
                                           VK_BLEND_FACTOR_ZERO,
                                           VK_BLEND_OP_ADD,
                                           VK_BLEND_FACTOR_ZERO,
                                           VK_BLEND_FACTOR_ZERO,
                                           VK_BLEND_OP_ADD,
                                           kAll));
  return state;
}

/// @returns States for topologies, vertex buffers and the rasterizer
auto geometryStates() -> NamedStates {
  NamedStates states;

  const auto  Add = [&states](dakt::string_view name) -> State& {
    return states.emplace_back(name, makeState()).second;
  };

  Add("triangle list");

  Add("triangle strip").ia = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_FALSE, 0U);
  Add("triangle fan").ia   = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, VK_FALSE, 0U);
  Add("points").ia         = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_FALSE, 0U);
  Add("lines").ia          = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_FALSE, 0U);
  Add("restart").ia        = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_TRUE, 0U);

  Add("wire frame").rs     = makeRasterizer(VK_POLYGON_MODE_LINE);
  Add("point fill").rs     = makeRasterizer(VK_POLYGON_MODE_POINT);
  Add("flat shading").rs   = makeRasterizer(VK_POLYGON_MODE_FILL, 0U, VK_TRUE);

  Add("dynamic strides").ilBindings[0U].setStride(0U);
  Add("no vertex buffers").il    = SwvkIlInfo(0U, 0U);
  Add("position only").il        = SwvkIlInfo(1U, 1U);

  constexpr uint32t kStride      = 16U;

  // An unused vertex buffer in front, and two that advance per instance
  State& instanced               = Add("instancing");
  instanced.il                   = SwvkIlInfo(3U, 4U);
  instanced.ilBindings[0U]       = SwvkIlBinding(3U, 4U, VK_VERTEX_INPUT_RATE_VERTEX, 0U);
  instanced.ilBindings[1U]       = SwvkIlBinding(0U, kStride, VK_VERTEX_INPUT_RATE_VERTEX, 0U);
  instanced.ilBindings[2U]       = SwvkIlBinding(1U, kStride, VK_VERTEX_INPUT_RATE_INSTANCE, 1U);
  instanced.ilBindings[3U]       = SwvkIlBinding(2U, kStride, VK_VERTEX_INPUT_RATE_INSTANCE, 3U);
  instanced.ilAttributes[0U]     = SwvkIlAttribute(0U, 0U, VK_FORMAT_R32G32B32_SFLOAT, 0U);
  instanced.ilAttributes[1U]     = SwvkIlAttribute(1U, 1U, VK_FORMAT_R32G32B32_SFLOAT, 0U);
  instanced.ilAttributes[2U]     = SwvkIlAttribute(4U, 2U, VK_FORMAT_R32G32_SFLOAT, 0U);

  State& constants               = Add("specialization constants");
  constants.sc.specConstants[0U] = 1U;
  constants.sc.specConstants[3U] = kFullMask;

  return states;
}

/// @returns States for render targets, blending and multisampling
auto outputStates() -> NamedStates {
  NamedStates states;

  const auto  Add = [&states](dakt::string_view name) -> State& {
    return states.emplace_back(name, makeState()).second;
  };

  Add("no depth").rt     = makeTargets(dakt::array{kColor}, VK_FORMAT_UNDEFINED);
  Add("only depth").rt   = makeTargets({}, kDepth);
  Add("no stencil").rt   = makeTargets(dakt::array{kColor}, VK_FORMAT_D32_SFLOAT);
  Add("nothing").rt      = SwvkRtInfo();
  Add("four targets").rt = makeTargets(
    dakt::array{kColor, VK_FORMAT_UNDEFINED, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32_SFLOAT},
    kDepth);
  Add("sRGB").rt = makeTargets(dakt::array{VK_FORMAT_B8G8R8A8_SRGB}, kDepth);

  Add("alpha blending").omBlend[0U] =
    makeBlend(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
  Add("blend constants").omBlend[0U] =
    makeBlend(VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR);
  Add("second blend source").omBlend[0U] =
    makeBlend(VK_BLEND_FACTOR_SRC1_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR);
  Add("write mask").omBlend[0U] =
    makeBlend(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_COLOR_COMPONENT_R_BIT);

  // D3DFMT_A8 is stored in the red channel
  State& alpha                = Add("alpha-only target");
  alpha.rt                    = makeTargets(dakt::array{VK_FORMAT_R8_UNORM}, kDepth);
  alpha.omBlend[0U]           = makeBlend(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE);
  alpha.omSwizzle[0U]         = SwvkOmAttachmentSwizzle({.r = VK_COMPONENT_SWIZZLE_A,
                                                         .g = VK_COMPONENT_SWIZZLE_G,
                                                         .b = VK_COMPONENT_SWIZZLE_B,
                                                         .a = VK_COMPONENT_SWIZZLE_R});

  Add("four samples").ms      = SwvkMsInfo(VK_SAMPLE_COUNT_4_BIT, kFullMask, VK_FALSE);
  Add("sample mask").ms       = SwvkMsInfo(VK_SAMPLE_COUNT_4_BIT, 3U, VK_FALSE);
  Add("alpha to coverage").ms = SwvkMsInfo(VK_SAMPLE_COUNT_4_BIT, kFullMask, VK_TRUE);

  // D3DRS_MULTISAMPLEANTIALIAS off with a multisampled target
  State& locations            = Add("multisampling disabled");
  locations.ms                = SwvkMsInfo(VK_SAMPLE_COUNT_4_BIT, kFullMask, VK_FALSE);
  locations.rs                = makeRasterizer(VK_POLYGON_MODE_FILL, VK_SAMPLE_COUNT_1_BIT);

  // A target that is read as a texture at the same time
  Add("color feedback loop").om.setFeedbackLoop(VK_IMAGE_ASPECT_COLOR_BIT);
  Add("depth feedback loop").om.setFeedbackLoop(VK_IMAGE_ASPECT_DEPTH_BIT);

  return states;
}

/// @brief Waits until the workers have done everything
/// @returns Whether that happened in time
auto waitForWorkers(const SwvkPipelineManager& manager) -> bool {
  const auto Deadline = dakt::chrono::steady_clock::now() + dakt::chrono::minutes(10);

  while (dakt::chrono::steady_clock::now() < Deadline) {
    const SwvkPipelineWorkerStats Stats = manager.getWorkerStats();

    if (Stats.tasksCompleted == Stats.tasksTotal) {
      return true;
    }

    this_thread::yield();
  }

  return false;
}

/// @brief What the driver and the configuration allow
struct Expected {
    /// Whether pipelines are linked from libraries first
    bool linked    = false;
    /// Whether optimized pipelines replace them
    bool optimized = true;
};

void checkGraphics(test::Checker&       checker,
                   RealDevice&          real,
                   SwvkPipelineManager& manager,
                   const Expected&      expected) {
  struct Program {
      dakt::string_view name;
      Rc<SwvkShader>    vs;
      Rc<SwvkShader>    fs;
  };

  const Rc<SwvkShader> Vs    = makeFixedFunctionVs();
  const Rc<SwvkShader> Fs    = makeFixedFunctionFs(shaders::kD3d9FixedFunctionFrag);

  // The fixed-function pixel shader is not combined with the plain vertex shader: SPIR-V shaders
  // are not patched for inputs that the vertex shader does not write, so that is not valid
  const dakt::array Programs = {
   Program{     .name = "fixed function",.vs = Vs,                           .fs = Fs                                                              },
   Program{.name = "sample rate shading",
           .vs   = Vs,
           .fs   = makeFixedFunctionFs(shaders::kD3d9FixedFunctionSampleFrag)                                         },
   Program{   .name = "no vertex inputs", .vs = makePlainVs(),                                           .fs = nullptr},
   Program{ .name = "no fragment shader",            .vs = Vs,                                           .fs = nullptr},
  };

  // As the frontend does when a shader is created and when it is first bound
  manager.registerShader(Vs);
  manager.requestCompileShader(Fs);

  uint32t count  = 0U;
  uint32t linked = 0U;

  for (const Program& program : Programs) {
    SwvkGraphicsPipeline* pPipeline =
      manager.createGraphicsPipeline({.vs = program.vs, .fs = program.fs});

    for (const NamedStates& states : {geometryStates(), outputStates()}) {
      for (const auto& [name, state] : states) {
        // Alpha to coverage needs the alpha output of a pixel shader, which D3D9 always has
        if (program.fs == nullptr && state.ms.enableAlphaToCoverage() != VK_FALSE) {
          continue;
        }

        pPipeline->acquirePipeline();

        const SwvkGraphicsPipelineHandle First = pPipeline->getPipelineHandle(state);
        checker.check(First.handle != VK_NULL_HANDLE, "a pipeline for every state");

        const bool                       bDone = waitForWorkers(manager);
        const SwvkGraphicsPipelineHandle Final = pPipeline->getPipelineHandle(state);
        pPipeline->releasePipeline();

        checker.check(bDone && Final.handle != VK_NULL_HANDLE, "the pipeline that is kept");
        checker.check(!expected.optimized || Final.type == SwvkGraphicsPipelineType::kFastPipeline,
                      "the optimized pipeline is there in the end");

        const bool bLinked  = Final.type
                              == SwvkGraphicsPipelineType::kBasePipeline
                              || First.type
                              == SwvkGraphicsPipelineType::kBasePipeline;
        linked             += bLinked ? 1U : 0U;
        count              += 1U;

        checker.check(!bLinked || expected.linked, "only what can be linked");

        dakt::string what(program.name);
        what.append(", ").append(name);
        real.checkMessages(what);
      }
    }
  }

  checker.check((linked != 0U) == expected.linked, "some pipelines are linked from libraries");
  checker.check(manager.getPipelineCount().numGraphicsPipelines == count, "pipelines are counted");

  dakt::cout << "  " << count << " graphics states, " << linked << " linked first\n";
}

void checkCompute(test::Checker& checker, RealDevice& real, SwvkPipelineManager& manager) {
  for (const Rc<SwvkShader>& shader : {makeConvertCs(), makeStorageCs()}) {
    manager.registerShader(shader);
    checker.check(waitForWorkers(manager), "the library is compiled");

    SwvkComputePipeline* pPipeline = manager.createComputePipeline({.cs = shader});
    VkPipeline           Handle    = pPipeline->getPipelineHandle({});
    checker.check(Handle != VK_NULL_HANDLE && pPipeline->getPipelineHandle({}) == Handle,
                  "compute pipeline");
    real.checkMessages("creating a compute pipeline");

    // Binding it makes the validation layer look at it once more
    test::real::execute(*real.device(),
                        [Handle](const vk::DeviceFn& vkd, VkCommandBuffer commands) -> void {
                          vkd.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, Handle);
                        });
    real.checkMessages("binding a compute pipeline");
  }
}

/// @brief Destroys a manager whose workers have a lot to do
void checkShutdown(test::Checker& checker, RealDevice& real) {
  SwvkPipelineManager   manager(real.device().ptr());
  SwvkGraphicsPipeline* pPipeline = manager.createGraphicsPipeline(
    {.vs = makeFixedFunctionVs(), .fs = makeFixedFunctionFs(shaders::kD3d9FixedFunctionFrag)});

  // Without this, the first worker that is done would destroy the linked pipelines if their
  // lifetime is tracked
  pPipeline->acquirePipeline();

  for (const auto& [name, state] : geometryStates()) {
    checker.check(pPipeline->getPipelineHandle(state).handle != VK_NULL_HANDLE,
                  "a pipeline for every state");
  }

  pPipeline->releasePipeline();
}

void checkManager(test::Checker& checker, dakt::string_view config, const Expected& expected) {
  const dakt::string Config(config);

  test::real::forEachModel(checker,
                           [&checker, &config, &expected](RealDevice& real) -> void {
                             const bool bLibraries = real.device()->canUseGraphicsPipelineLibrary();
                             dakt::cout
                               << "  "
                               << test::real::modelName(test::real::modelOf(*real.device()))
                               << ", \""
                               << config
                               << "\""
                               << (bLibraries ? "" : ", no pipeline libraries")
                               << '\n';

                             {
                               SwvkPipelineManager manager(real.device().ptr());
                               checkCompute(checker, real, manager);
                               checkGraphics(checker,
                                             real,
                                             manager,
                                             {.linked    = expected.linked && bLibraries,
                                              .optimized = expected.optimized || !bLibraries});
                             }

                             real.checkMessages("destroying the pipeline manager");
                             checkShutdown(checker, real);
                             real.checkMessages("destroying a busy pipeline manager");
                           },
                           {.config = Config.c_str()});
}

/// @brief Turns the files of the cache on, in a folder that goes away with the object
class CacheFolder {

  public:
    CacheFolder()
        : m_path(dakt::filesystem::current_path()
                 / dakt::format("pipeline_real_test_{}", ::GetCurrentProcessId())) {
      clear();
      ::SetEnvironmentVariableA("SWVK_SHADER_CACHE", "1");
      ::SetEnvironmentVariableA("SWVK_SHADER_CACHE_PATH", m_path.string().c_str());
    }

    ~CacheFolder() {
      try {
        ::SetEnvironmentVariableA("SWVK_SHADER_CACHE", "0");
        ::SetEnvironmentVariableA("SWVK_SHADER_CACHE_PATH", nullptr);
        clear();
      } catch (...) {
        dakt::terminate();
      }
    }

    CacheFolder(const CacheFolder&)                    = delete;
    CacheFolder(CacheFolder&&)                         = delete;
    auto operator=(const CacheFolder&) -> CacheFolder& = delete;
    auto operator=(CacheFolder&&) -> CacheFolder&      = delete;

  private:
    dakt::filesystem::path m_path;

    void                   clear() const {
      dakt::error_code error;
      dakt::filesystem::remove_all(m_path, error);
    }
};

/// @returns The state as the context passes it: constants that the shaders do not use are 0
auto clearUnusedConstants(State state, uint32t mask) -> State {
  for (uint32t i = 0U; i < kMaxNumSpecConstants; i++) {
    if ((mask & (1U << i)) == 0U) {
      state.sc.specConstants[i] = 0U;
    }
  }

  return state;
}

/// @brief What drawing with all states has used
struct SessionResult {
    uint32t count     = 0U;
    uint32t optimized = 0U;
};

/// @brief Draws with all states in the first or a later session
auto runSession(test::Checker& checker, RealDevice& real, bool isLater) -> SessionResult {
  SwvkPipelineManager  manager(real.device().ptr());
  const Rc<SwvkShader> Vs = makeFixedFunctionVs();
  const Rc<SwvkShader> Fs = makeFixedFunctionFs(shaders::kD3d9FixedFunctionFrag);
  manager.registerShader(Vs);
  manager.registerShader(Fs);

  // The loading screen of a game
  checker.check(!isLater || waitForWorkers(manager), "known pipelines are compiled in time");

  const uint32t         Prebuilt  = manager.stats().numPrebuiltPipelines;
  SwvkGraphicsPipeline* pPipeline = manager.createGraphicsPipeline({.vs = Vs, .fs = Fs});
  SessionResult         result;

  for (const NamedStates& states : {geometryStates(), outputStates()}) {
    for (const auto& [name, state] : states) {
      const SwvkGraphicsPipelineHandle Handle =
        pPipeline->getPipelineHandle(clearUnusedConstants(state, pPipeline->getSpecConstantMask()));
      checker.check(Handle.handle != VK_NULL_HANDLE, "a pipeline for every state");
      result.optimized += Handle.type == SwvkGraphicsPipelineType::kFastPipeline ? 1U : 0U;
      result.count     += 1U;
    }
  }

  checker.check(Prebuilt == (isLater ? result.count : 0U), "every pipeline is known later");
  checker.check(manager.stats().numPrebuiltUsed == Prebuilt, "and all of them are used");
  checker.check(!isLater
                  || (manager.stats().numDrawWaits == 0U && manager.stats().numDrawCompiles == 0U),
                "drawing does not wait for anything later");
  checker.check(manager.getDriverCache() != VK_NULL_HANDLE, "cache of the driver");
  checker.check(waitForWorkers(manager), "the workers finish");
  return result;
}

/// The second session draws with every state of the first one without creating a pipeline
void checkSessions(test::Checker& checker) {
  test::real::forEachModel(checker, [&checker](RealDevice& real) -> void {
    const CacheFolder   Folder;
    const SessionResult First  = runSession(checker, real, false);
    const SessionResult Second = runSession(checker, real, true);

    // How many of the first session are optimized already depends on the speed of the workers
    checker.check(First.count == Second.count, "both sessions draw the same");
    checker.check(Second.optimized == Second.count, "the second one has all optimized pipelines");
    dakt::cout << "  second session: " << Second.optimized << " pipelines\n";

    real.checkMessages("two sessions");
  });
}

void run(test::Checker& checker) {
  // Pipelines of an earlier session
  checkSessions(checker);
  // The usual case: linked first and replaced later
  checkManager(checker, "", {.linked = true, .optimized = true});
  // Linked pipelines are destroyed once they are replaced
  checkManager(checker, "swvk.trackPipelineLifetime = True", {.linked = true, .optimized = true});
  // Only linked pipelines, where possible
  checkManager(
    checker, "swvk.enableGraphicsPipelineLibrary = True", {.linked = true, .optimized = false});
  // Only complete pipelines
  checkManager(
    checker, "swvk.enableGraphicsPipelineLibrary = False", {.linked = false, .optimized = true});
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
