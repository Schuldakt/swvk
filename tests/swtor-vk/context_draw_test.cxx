/// @file context_draw_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the commands that the context records for draws, on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <format>
#include <iostream>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_access.hxx>
#include <support/context_shaders.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_renderpass.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/shader.hxx>
#include <util/library.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace test::context {

struct SpecBuffer {
    using Type = Rc<SwvkBuffer> SwvkContext::*;
    friend auto                 memberOf(SpecBuffer tag) noexcept -> Type;
};

template struct Expose<SpecBuffer, &SwvkContext::m_spec_buffer>;

} // namespace test::context

namespace {

namespace fake = test::fake::renderpass;
namespace cmd  = test::fake::cmd;

using test::context::Access;
using test::draws::Feature;
using test::draws::Features;
using Lines                        = dakt::vector<dakt::string>;

constexpr VkExtent3D   kSize       = {.width = 64U, .height = 32U, .depth = 1U};
constexpr uint32t      kVertexSize = 16U;
constexpr VkDeviceSize kBufferSize = 1'024U;
constexpr VkDeviceSize kRange      = 256U;

/// @brief What the driver was asked for, apart from commands
struct DriverState {
    Mutex                                   mutex;
    dakt::vector<dakt::unique_ptr<uint32t>> pipelines;
    /// The next pipelines that are not libraries cannot be created
    bool    failPipelines         = false;
    uint32t setWrites             = 0U;
    /// Read by every submission, if there is any
    const SwvkBuffer*     watched = nullptr;
    dakt::vector<uint32t> values;
};

auto driverState() -> DriverState& {
  static DriverState instance;
  return instance;
}

VKAPI_ATTR auto VKAPI_CALL createGraphicsPipelines(VkDevice /*device*/,
                                                   VkPipelineCache /*cache*/,
                                                   uint32t /*count*/,
                                                   const VkGraphicsPipelineCreateInfo* info,
                                                   const VkAllocationCallbacks* /*allocator*/,
                                                   VkPipeline* pipeline) -> VkResult {
  DriverState&            state = driverState();
  const dakt::scoped_lock Lock(state.mutex);

  // Only pipelines that draw have render targets and shaders, or libraries
  const bool bLibrary =
    vk::scanChain(info->pNext, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT)
    != nullptr;

  if (state.failPipelines && !bLibrary) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  state.pipelines.push_back(dakt::make_unique<uint32t>(0U));
  void* pHandle = state.pipelines.back().get();
  *pipeline     = static_cast<VkPipeline>(pHandle);
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroyPipeline(VkDevice /*device*/,
                                           VkPipeline /*pipeline*/,
                                           const VkAllocationCallbacks* /*allocator*/) {
}

VKAPI_ATTR void VKAPI_CALL updateDescriptorSets(VkDevice /*device*/,
                                                uint32t writeCount,
                                                const VkWriteDescriptorSet* /*writes*/,
                                                uint32t /*copyCount*/,
                                                const VkCopyDescriptorSet* /*copies*/) {
  driverState().setWrites += writeCount;
}

/// @brief Reads the watched buffer when the GPU would
VKAPI_ATTR auto VKAPI_CALL queueSubmit(VkQueue              queue,
                                       uint32t              count,
                                       const VkSubmitInfo2* submits,
                                       VkFence              fence) -> VkResult {
  constexpr VkDeviceSize kOffset = test::draws::kSpecConstantId * sizeof(uint32t);
  DriverState&           state   = driverState();

  if (state.watched != nullptr) {
    uint32t value = 0U;
    dakt::memcpy(&value, state.watched->mapPtr(kOffset), sizeof(value));
    state.values.push_back(value);
  }

  return cmd::detail::queueSubmit(queue, count, submits, fence);
}

/// @brief Which pipelines there are
using Model = test::fake::descriptor::Model;

enum class Pipelines : uint8t {
  kLinked    = 0U,
  kOptimized = 1U,
  kBoth      = 2U, ///< Linked ones first, and optimized ones once they are compiled
};

void adjustFeatures(VkPhysicalDeviceFeatures2& features) {
  fake::detail::adjustFeatures(features);

  // Only there with the extension
  if (auto* pDynamic = test::fake::findStruct<VkPhysicalDeviceExtendedDynamicState3FeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT);
      pDynamic != nullptr) {
    pDynamic->extendedDynamicState3DepthClipEnable       = VK_TRUE;
    pDynamic->extendedDynamicState3RasterizationSamples  = VK_TRUE;
    pDynamic->extendedDynamicState3SampleMask            = VK_TRUE;
    pDynamic->extendedDynamicState3AlphaToCoverageEnable = VK_TRUE;
    pDynamic->extendedDynamicState3SampleLocationsEnable = VK_TRUE;
  }
}

void adjustProperties(VkPhysicalDeviceProperties2& properties) {
  fake::detail::adjustProperties(properties);

  if (auto* pLocations = test::fake::findStruct<VkPhysicalDeviceSampleLocationsPropertiesEXT>(
        properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT);
      pLocations != nullptr) {
    pLocations->sampleLocationSampleCounts = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;
    pLocations->variableSampleLocations    = VK_TRUE;
  }
}

/// @param pipelines Which pipelines there are
/// @param dynamicState Whether more state can be dynamic
/// @param tiler Whether render passes are recorded into secondary command buffers
/// @param model How descriptors are bound
auto createDevice(Pipelines pipelines, bool dynamicState, bool tiler, Model model)
  -> Rc<SwvkDevice> {
  constexpr VkDeviceSize kHeapSize = 256U * test::fake::memory::kMib;

  cmd::reset();
  fake::state() = fake::State();

  test::fake::Device device;
  test::fake::descriptor::useModel(device, model, pipelines != Pipelines::kOptimized);
  device.driverId         = VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS;
  device.adjustFeatures   = &adjustFeatures;
  device.adjustProperties = &adjustProperties;

  if (dynamicState) {
    device.extensions.emplace_back(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
    device.extensions.emplace_back(VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME);
  }

  for (VkMemoryHeap& heap : device.heaps) {
    heap.size = kHeapSize;
  }

  dakt::string config = tiler ? "swvk.tilerMode = True;" : "";

  if (model != Model::kLegacy) {
    // By default, only some drivers use these
    config += model == Model::kHeap ? "swvk.enableDescriptorHeap = True;"
                                    : "swvk.enableDescriptorBuffer = True;";
  }

  if (pipelines != Pipelines::kBoth) {
    config += "swvk.enableGraphicsPipelineLibrary = ";
    config += pipelines == Pipelines::kLinked ? "True" : "False";
  }

  ::SetEnvironmentVariableA("SWVK_CONFIG", config.c_str());
  ::SetEnvironmentVariableA("SWVK_DEBUG", "");
  test::fake::driver().devices = {device};

  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &cmd::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @brief A context with everything that a draw needs
class Setup {

  public:
    Setup(Pipelines pipelines,
          Features  features,
          bool      dynamicState = false,
          bool      tiler        = false,
          Model     model        = Model::kLegacy)
        : m_device(createDevice(pipelines, dynamicState, tiler, model))
        , m_context(m_device->createContext())
        , m_access(*m_context)
        , m_programs(m_device)
        , m_vertices(createBuffer(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT))
        , m_indices(createBuffer(VK_BUFFER_USAGE_INDEX_BUFFER_BIT))
        , m_constants(createBuffer(VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) {
      m_context->beginRecording(m_device->createCommandList());

      bindTargets(true);
      bindShaders(features);
      setState();
    }

    [[nodiscard]] auto operator->() const noexcept -> SwvkContext* { return m_context.ptr(); }

    [[nodiscard]] auto access() const noexcept -> const Access& { return m_access; }

    [[nodiscard]] auto device() const noexcept -> SwvkDevice& { return *m_device; }

    [[nodiscard]] auto constants() const noexcept -> const Rc<SwvkBuffer>& { return m_constants; }

    [[nodiscard]] auto indices() const noexcept -> const Rc<SwvkBuffer>& { return m_indices; }

    [[nodiscard]] auto vertices() const noexcept -> const Rc<SwvkBuffer>& { return m_vertices; }

    [[nodiscard]] auto specBuffer() const noexcept -> const Rc<SwvkBuffer>& {
      return (*m_context).*memberOf(test::context::SpecBuffer{});
    }

    /// @brief Binds new render targets
    void bindTargets(bool hasDepth) const {
      SwvkRenderTargets targets;
      targets.color[0U].view = createTarget(VK_FORMAT_R8G8B8A8_UNORM);
      targets.depth.view     = hasDepth ? createTarget(VK_FORMAT_D24_UNORM_S8_UINT) : nullptr;
      m_context->bindRenderTargets(dakt::move(targets), 0U);
    }

    [[nodiscard]] auto createColorTarget() const -> Rc<SwvkImageView> {
      return createTarget(VK_FORMAT_R8G8B8A8_UNORM);
    }

    /// @brief Binds a render target, without a depth buffer
    void bindColorTarget(const Rc<SwvkImageView>& view) const {
      SwvkRenderTargets targets;
      targets.color[0U].view = view;
      m_context->bindRenderTargets(dakt::move(targets), 0U);
    }

    /// @returns An image that shaders can read
    [[nodiscard]] auto createTexture() const -> Rc<SwvkImageView> {
      SwvkImageCreateInfo info;
      info.format      = VK_FORMAT_R8G8B8A8_UNORM;
      info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
      info.extent      = kSize;
      info.numLayers   = 1U;
      info.mipLevels   = 1U;
      info.usage       = VK_IMAGE_USAGE_SAMPLED_BIT;
      info.stages      = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      info.access      = VK_ACCESS_SHADER_READ_BIT;
      info.layout      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

      SwvkImageViewKey key;
      key.viewType   = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
      key.format     = info.format;
      key.usage      = info.usage;
      key.aspects    = VK_IMAGE_ASPECT_COLOR_BIT;
      key.mipCount   = 1U;
      key.layerCount = 1U;
      return m_device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)->createView(key);
    }

    void bindTexture(const Rc<SwvkImageView>& view) const {
      m_context->bindResourceImageView(
        VK_SHADER_STAGE_FRAGMENT_BIT, test::draws::kTextureSlot, Rc<SwvkImageView>(view));
    }

    void bindShaders(Features features) {
      const auto& program = m_programs.get(features);
      m_context->bindShader<VK_SHADER_STAGE_VERTEX_BIT>(Rc<SwvkShader>(program.vs));
      m_context->bindShader<VK_SHADER_STAGE_FRAGMENT_BIT>(Rc<SwvkShader>(program.fs));
    }

    void setSpecConstant(uint32t value) const {
      m_context->setSpecConstants(test::draws::kSpecConstantId, dakt::span(&value, 1U));
    }

    /// @brief Draws a triangle
    /// @returns The names of the commands from the render pass on if the draw begins one, otherwise
    ///          only those of the draw
    [[nodiscard]] auto draw(bool indexed = false) const -> Lines {
      const auto& passes = fake::state().passes;
      const usize Passes = passes.size();
      const usize First  = Passes != 0U ? cmd::commandsOf(passes.back().commands).size() : 0U;

      if (indexed) {
        constexpr VkDrawIndexedIndirectCommand kDraw = {.indexCount    = 3U,
                                                        .instanceCount = 1U,
                                                        .firstIndex    = 0U,
                                                        .vertexOffset  = 0,
                                                        .firstInstance = 0U};
        m_context->drawIndexed(dakt::span(&kDraw, 1U));
      } else {
        constexpr VkDrawIndirectCommand kDraw = {
         .vertexCount = 3U, .instanceCount = 1U, .firstVertex = 0U, .firstInstance = 0U};
        m_context->draw(dakt::span(&kDraw, 1U));
      }

      if (passes.empty()) {
        return {};
      }

      const Lines& all   = cmd::commandsOf(passes.back().commands);
      usize        start = First;

      if (passes.size() != Passes) {
        start = all.size();

        while (start != 0U && !all[start - 1U].starts_with("BeginRendering")) {
          start -= 1U;
        }

        start -= 1U;
      }

      Lines lines(all.begin() + static_cast<ptrdifft>(start), all.end());

      for (dakt::string& line : lines) {
        line.resize(dakt::min(line.find('('), line.size()));
      }

      return lines;
    }

    /// @brief Waits until optimized pipelines have replaced the linked ones
    void waitForPipelines() const {
      const auto& manager = m_device->objects().pipelineManager();

      for (SwvkPipelineWorkerStats stats = manager.getWorkerStats();
           stats.tasksCompleted != stats.tasksTotal;
           stats = manager.getWorkerStats()) {
        this_thread::yield();
      }
    }

    void setWriteMask(VkColorComponentFlags mask) const {
      SwvkBlendMode blend;
      blend.setWriteMask(mask);
      m_context->setBlendMode(0U, blend);
    }

    void finish(test::Checker& checker) const {
      m_context->flushCommandList(nullptr, 0U);
      m_device->waitForIdle();
      checker.check(cmd::state().errors == 0 && test::fake::memory::state().errors == 0U,
                    "Vulkan is used correctly");
    }

  private:
    Rc<SwvkDevice>        m_device;
    Rc<SwvkContext>       m_context;
    Access                m_access;
    test::draws::Programs m_programs;
    Rc<SwvkBuffer>        m_vertices;
    Rc<SwvkBuffer>        m_indices;
    Rc<SwvkBuffer>        m_constants;

    [[nodiscard]] auto    createBuffer(VkBufferUsageFlags usage) const -> Rc<SwvkBuffer> {
      return m_device->createBuffer(
        {
         .size   = kBufferSize,
         .usage  = usage,
         .stages = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT
                   | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                   | VK_PIPELINE_STAGE_TRANSFER_BIT,
         .access = VK_ACCESS_TRANSFER_READ_BIT
                   | VK_ACCESS_TRANSFER_WRITE_BIT
                   | VK_ACCESS_INDEX_READ_BIT
                   | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT
                   | VK_ACCESS_UNIFORM_READ_BIT,
        },
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }

    [[nodiscard]] auto createTarget(VkFormat format) const -> Rc<SwvkImageView> {
      const bool          bDepth = format == VK_FORMAT_D24_UNORM_S8_UINT;

      SwvkImageCreateInfo info;
      info.format      = format;
      info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
      info.extent      = kSize;
      info.numLayers   = 1U;
      info.mipLevels   = 1U;
      info.usage =
        bDepth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      info.stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      info.access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      info.layout = bDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                           : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

      SwvkImageViewKey key;
      key.viewType   = VK_IMAGE_VIEW_TYPE_2D;
      key.format     = format;
      key.usage      = info.usage;
      key.layout     = info.layout;
      key.aspects    = bDepth ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT
                              : VkImageAspectFlags{VK_IMAGE_ASPECT_COLOR_BIT};
      key.mipCount   = 1U;
      key.layerCount = 1U;
      return m_device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)->createView(key);
    }

    void setState() const {
      const dakt::array Attributes = {
       SwvkVertexInput(SwvkVertexAttribute{.location = test::draws::kPositionInput,
                                           .binding  = 0U,
                                           .format   = VK_FORMAT_R32G32B32A32_SFLOAT,
                                           .offset   = 0U}),
       SwvkVertexInput(SwvkVertexAttribute{.location = test::draws::kColorInput,
                                           .binding  = 0U,
                                           .format   = VK_FORMAT_R32G32B32A32_SFLOAT,
                                           .offset   = 0U}),
      };
      const SwvkVertexInput Binding(SwvkVertexBinding{.binding = 0U, .extent = kVertexSize});

      m_context->setInputLayout(Attributes, dakt::span(&Binding, 1U));
      m_context->setInputAssemblyState(
        SwvkInputAssemblyState(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false));
      m_context->bindVertexBuffer(0U, SwvkBufferSlice(m_vertices), kVertexSize);
      m_context->bindIndexBuffer(SwvkBufferSlice(m_indices), VK_INDEX_TYPE_UINT16);
      m_context->bindUniformBuffer(VK_SHADER_STAGE_FRAGMENT_BIT,
                                   test::draws::kPsConstantSlot,
                                   SwvkBufferSlice(m_constants, 0U, kRange));

      SwvkRasterizerState rasterizer;
      rasterizer.setDepthClip(true);
      m_context->setRasterizerState(rasterizer);

      SwvkMultisampleState multisample;
      multisample.setSampleMask(1U);
      m_context->setMultisampleState(multisample);

      SwvkBlendMode blend;
      blend.setWriteMask(VK_COLOR_COMPONENT_R_BIT);
      m_context->setBlendMode(0U, blend);

      const SwvkViewport Viewport = {
       .viewport = {.x        = 0.0F,
                    .y        = 0.0F,
                    .width    = static_cast<float>(kSize.width),
                    .height   = static_cast<float>(kSize.height),
                    .minDepth = 0.0F,
                    .maxDepth = 1.0F},
       .scissor  = {.offset = {}, .extent = {.width = kSize.width, .height = kSize.height}},
      };
      m_context->setViewports(dakt::span(&Viewport, 1U));
    }
};

/// The dynamic state that every pipeline of these tests has, in the order in which it is set
auto allState() -> const Lines& {
  static const Lines kLines = {
   "SetViewportWithCount",
   "SetScissorWithCount",
   "SetCullMode",
   "SetFrontFace",
   "SetDepthTestEnable",
   "SetDepthWriteEnable",
   "SetDepthCompareOp",
   "SetStencilTestEnable",
   "SetStencilOp",
   "SetStencilCompareMask",
   "SetStencilWriteMask",
   "SetStencilReference",
   "SetDepthBiasEnable",
   "SetDepthBias",
   "SetDepthBoundsTestEnable",
   "SetDepthBounds",
  };
  return kLines;
}

[[nodiscard]] auto concat(const dakt::vector<Lines>& parts) -> Lines {
  Lines result;

  for (const Lines& part : parts) {
    result.insert(result.end(), part.begin(), part.end());
  }

  return result;
}

/// @brief Compares commands, and prints them if they differ
void checkLines(test::Checker&    checker,
                const Lines&      lines,
                const Lines&      expected,
                dakt::string_view what) {
  if (lines != expected) {
    dakt::cout << what << ":";

    for (const dakt::string& line : lines) {
      dakt::cout << ' ' << line;
    }

    dakt::cout << '\n';
  }

  checker.check(lines == expected, what);
}

/// @brief The order of commands, and that only what has changed is set again
void checkCommands(test::Checker& checker, Pipelines pipelines) {
  const bool  bLinked  = pipelines == Pipelines::kLinked;
  const Lines Draw     = {"Draw"};
  const Lines Sets     = {"BindDescriptorSets2KHR"};
  const Lines Push     = {"PushConstants2KHR"};
  // Linked pipelines always have the set of all samplers, and read specialization constants from a
  // buffer with a set of its own
  const Lines Samplers = bLinked ? Sets : Lines();
  const Lines AllSets  = bLinked ? concat({Sets, Sets, Sets}) : Sets;

  Setup       setup(pipelines,
                    Features(Feature::kPsConstants, Feature::kVsPushData, Feature::kSpecConstant));
  setup.setSpecConstant(1U);

  checkLines(
    checker,
    setup.draw(),
    concat({
     {"BeginRendering", "BindVertexBuffers2", "BindPipeline"},
     AllSets, allState(), Push, Draw
  }),
    "the first draw");
  checkLines(checker, setup.draw(), Draw, "the same draw");
  checkLines(checker, setup.draw(true), {"BindIndexBuffer2KHR", "DrawIndexed"}, "an indexed draw");
  checkLines(checker, setup.draw(true), {"DrawIndexed"}, "the same indexed draw");

  // State that does not change
  setup->setDepthBias({});
  setup->setBlendConstants({});
  setup->setStencilReference(0U);
  setup->setDepthStencilState({});
  setup.setSpecConstant(1U);
  checkLines(checker, setup.draw(), Draw, "the same state");

  constexpr dakt::array kColor = {1.0F, 0.0F, 0.0F, 0.0F};
  setup->pushData(VK_SHADER_STAGE_VERTEX_BIT, 0U, dakt::as_bytes(dakt::span(kColor)));
  checkLines(checker, setup.draw(), concat({Push, Draw}), "push data");

  const uint32t Writes = driverState().setWrites;
  setup->bindUniformBufferRange(
    VK_SHADER_STAGE_FRAGMENT_BIT, test::draws::kPsConstantSlot, kRange, kRange);
  checkLines(checker, setup.draw(), concat({Sets, Draw}), "a range of a uniform buffer");
  checker.check(driverState().setWrites == Writes + 1U, "only one descriptor is written");

  setup->bindVertexBufferRange(0U, kVertexSize, kRange, kVertexSize);
  checkLines(checker, setup.draw(), concat({{"BindVertexBuffers2"}, Draw}), "a vertex buffer");

  // A stride that is smaller than an attribute has to be a part of the pipeline
  setup->bindVertexBufferRange(0U, 0U, kRange, kVertexSize / 2U);
  checkLines(checker,
             setup.draw(),
             concat({
              {"BindVertexBuffers2", "BindPipeline"},
              Samplers, Push, Draw
  }),
             "a stride that is not dynamic");
  setup->bindVertexBufferRange(0U, 0U, kRange, kVertexSize / 4U);
  checkLines(checker,
             setup.draw(),
             concat({
              {"BindVertexBuffers2", "BindPipeline"},
              Samplers, Push, Draw
  }),
             "another stride");
  setup->bindVertexBufferRange(0U, 0U, kRange, kVertexSize);
  checkLines(checker,
             setup.draw(),
             concat({
              {"BindVertexBuffers2", "BindPipeline"},
              Samplers, Push, Draw
  }),
             "a dynamic stride");

  setup->setStencilReference(3U);
  checkLines(checker, setup.draw(), concat({{"SetStencilReference"}, Draw}), "stencil reference");

  // Not used by the pipeline
  setup->setBlendConstants({.r = 1.0F, .g = 1.0F, .b = 1.0F, .a = 1.0F});
  checkLines(checker, setup.draw(), Draw, "blend constants that nothing uses");

  setup.finish(checker);
}

/// @brief Fills the memory that a buffer comes from
auto exhaustMemory(SwvkBuffer& buffer) -> dakt::vector<Rc<SwvkResourceAllocation>> {
  // More than any function is called, so that the device cannot get further memory
  constexpr uint32t                        kAlwaysFails = 1'000'000U;
  dakt::vector<Rc<SwvkResourceAllocation>> allocations;

  test::fake::memory::state().allocateFailures = kAlwaysFails;

  while (Rc<SwvkResourceAllocation> allocation = buffer.allocateStorage()) {
    allocations.push_back(dakt::move(allocation));
  }

  return allocations;
}

/// @brief Changes specialization constants between draws, with and without memory for them
void checkSpecData(test::Checker& checker, bool hasMemory) {
  constexpr uint32t kFirst  = 11U;
  constexpr uint32t kSecond = 22U;

  Setup             setup(Pipelines::kLinked, Features(Feature::kSpecConstant));
  setup.setSpecConstant(kFirst);
  checker.check(setup.draw().back() == "Draw", "a draw with memory");

  const Rc<SwvkBuffer>& buffer  = setup.specBuffer();
  const auto            Storage = buffer->storage();
  driverState().watched         = buffer.ptr();
  driverState().values.clear();

  dakt::vector<Rc<SwvkResourceAllocation>> hoard;

  if (!hasMemory) {
    hoard = exhaustMemory(*buffer);
    checker.check(!hoard.empty() && buffer->allocateStorage() == nullptr, "no memory is left");
  }

  const usize Submissions = cmd::state().submissions.size();
  setup.setSpecConstant(kSecond);
  const Lines Second                           = setup.draw();

  test::fake::memory::state().allocateFailures = 0U;
  setup.finish(checker);
  driverState().watched = nullptr;

  checker.check((buffer->storage() == Storage) != hasMemory, "new storage if there is memory");
  checker.check(Second.back() == "Draw" && (Second.front() == "BeginRendering") != hasMemory,
                "without memory, the draw is in a new render pass");

  if (hasMemory) {
    checker.check(
      cmd::state().submissions.size() == Submissions + 1U && driverState().values.back() == kSecond,
      "one submission for both draws");
  } else {
    checker.check(cmd::state().submissions.size()
                    == Submissions
                    + 2U
                    && driverState().values
                    == dakt::vector{kFirst, kSecond},
                  "the first draw is done before its data is overwritten");
  }
}

/// @brief A pipeline that cannot be created, in between draws with different types of pipelines
void checkMissingPipeline(test::Checker& checker) {
  Setup setup(Pipelines::kLinked, Features(Feature::kPsConstants, Feature::kSpecConstant));
  checker.check(setup.draw().back() == "Draw", "a draw");

  driverState().failPipelines = true;

  SwvkBlendMode blend;
  blend.setWriteMask(VK_COLOR_COMPONENT_G_BIT);
  setup->setBlendMode(0U, blend);
  checker.check(setup.draw().empty(), "no commands without a pipeline");
  checker.check(setup.access().flags().test(SwvkContextFlag::kGpIndependentSets),
                "the type of the sets that are bound is still known");

  driverState().failPipelines = false;
  blend.setWriteMask(VK_COLOR_COMPONENT_R_BIT);
  setup->setBlendMode(0U, blend);
  checkLines(checker,
             setup.draw(),
             {"BindPipeline", "BindDescriptorSets2KHR", "PushConstants2KHR", "Draw"},
             "only the set of all samplers is bound again");
  setup.finish(checker);
}

[[nodiscard]] auto contains(const Lines& lines, dakt::string_view name) -> bool {
  return dakt::ranges::find(lines, name) != lines.end();
}

/// @brief State that a pipeline does not take from the command buffer is lost when it is bound
void checkLostState(test::Checker& checker) {
  {
    Setup         setup(Pipelines::kOptimized, Features(Feature::kPsConstants));
    SwvkBlendMode blend;
    blend.setWriteMask(VK_COLOR_COMPONENT_R_BIT);
    blend.setBlendEnable(true);
    blend.setColorOp(VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);

    setup->setBlendMode(0U, blend);
    checker.check(contains(setup.draw(), "SetBlendConstants"), "constants are set");
    checker.check(!contains(setup.draw(), "SetBlendConstants"), "but only once");
    setup.setWriteMask(VK_COLOR_COMPONENT_R_BIT);
    checker.check(!contains(setup.draw(), "SetBlendConstants"), "without constants");
    setup->setBlendMode(0U, blend);
    checker.check(contains(setup.draw(), "SetBlendConstants"), "constants are set again");
    setup.finish(checker);
  }

  // Linked, optimized and linked pipelines in one render pass. Only linked ones have this state.
  // Without a depth buffer, that includes everything about depth and stencil.
  Setup setup(Pipelines::kBoth, Features(Feature::kSampleRate), true);
  setup.bindTargets(false);
  const Lines First = setup.draw();
  setup.waitForPipelines();
  setup.setWriteMask(VK_COLOR_COMPONENT_R_BIT);
  const Lines Second = setup.draw();
  setup.setWriteMask(VK_COLOR_COMPONENT_G_BIT);
  const Lines Third = setup.draw();

  for (const dakt::string_view Name : {"SetDepthClipEnableEXT",
                                       "SetRasterizationSamplesEXT",
                                       "SetSampleMaskEXT",
                                       "SetAlphaToCoverageEnableEXT",
                                       "SetSampleLocationsEnableEXT",
                                       "SetDepthTestEnable",
                                       "SetStencilTestEnable",
                                       "SetStencilReference",
                                       "SetDepthBoundsTestEnable"}) {
    checker.check(contains(First, Name) && !contains(Second, Name) && contains(Third, Name), Name);
  }

  setup.finish(checker);
}

/// @returns A state that tests depth and stencil
[[nodiscard]] auto makeDepthStencil(bool depth, bool depthWrite, bool stencil, uint8t stencilMask)
  -> SwvkDepthStencilState {
  SwvkStencilOp op;
  op.setCompareOp(VK_COMPARE_OP_EQUAL);
  op.setPassOp(VK_STENCIL_OP_INVERT);
  op.setCompareMask(1U);
  op.setWriteMask(stencilMask);

  SwvkDepthStencilState state;
  state.setDepthTest(depth);
  state.setDepthWrite(depthWrite);
  state.setDepthCompareOp(VK_COMPARE_OP_LESS);
  state.setStencilTest(stencil);
  state.setStencilOpFront(op);
  state.setStencilOpBack(op);
  return state;
}

/// @brief What render passes on tilers load and store, which follows from the draws
void checkStoreOps(test::Checker& checker) {
  constexpr auto     kStore   = VK_ATTACHMENT_STORE_OP_STORE;
  constexpr auto     kNone    = VK_ATTACHMENT_STORE_OP_NONE;
  constexpr VkRect2D kScissor = {
   .offset = {      .x = 8,       .y = 4},
   .extent = {.width = 16U, .height = 8U},
  };

  Setup setup(Pipelines::kLinked, Features(Feature::kPsConstants), false, true);

  // So that there is something to load
  static_cast<void>(setup.draw());
  setup->setDepthStencilState(makeDepthStencil(true, true, true, 1U));
  static_cast<void>(setup.draw());

  // @returns The render pass that the last draws were in
  const auto End = [&setup]() -> const fake::Pass& {
    setup.access().endRenderPass(true);
    return fake::state().passes.back();
  };

  const auto Check = [&](VkAttachmentStoreOp color,
                         VkAttachmentStoreOp depth,
                         VkAttachmentLoadOp  depthLoad,
                         VkAttachmentStoreOp stencil,
                         dakt::string_view   what) -> void {
    const fake::Pass& pass = End();
    checker.check(pass.colors.size()
                    == 1U
                    && pass.colors.front().storeOp
                    == color
                    && pass.depth.storeOp
                    == depth
                    && pass.depth.loadOp
                    == depthLoad
                    && pass.stencil.storeOp
                    == stencil,
                  what);
  };

  constexpr auto kLoad = VK_ATTACHMENT_LOAD_OP_LOAD;

  Check(kStore, kStore, VK_ATTACHMENT_LOAD_OP_DONT_CARE, kStore, "a draw that writes everything");

  setup->setDepthStencilState(makeDepthStencil(true, true, false, 0U));
  static_cast<void>(setup.draw());
  Check(kStore, kStore, kLoad, kStore, "only depth is written");

  setup->setDepthStencilState(makeDepthStencil(true, false, false, 0U));
  static_cast<void>(setup.draw());
  Check(kStore, kNone, kLoad, kNone, "a depth test without writes");

  setup->setDepthStencilState(makeDepthStencil(false, false, false, 0U));
  static_cast<void>(setup.draw());
  Check(kStore, kNone, VK_ATTACHMENT_LOAD_OP_NONE, kNone, "no depth test");

  setup->setDepthBounds({.minDepthBounds = 0.0F, .maxDepthBounds = test::draws::kCompareReference});
  static_cast<void>(setup.draw());
  Check(kStore, kNone, kLoad, kNone, "depth bounds");
  setup->setDepthBounds({.minDepthBounds = 0.0F, .maxDepthBounds = 1.0F});

  setup->setDepthStencilState(makeDepthStencil(false, false, true, 1U));
  setup.setWriteMask(0U);
  static_cast<void>(setup.draw());
  // The device does not access the two aspects separately
  Check(kNone, kStore, kLoad, kStore, "only stencil is written");

  SwvkViewport viewport = {
   .viewport = {.x        = 0.0F,
                .y        = 0.0F,
                .width    = static_cast<float>(kSize.width),
                .height   = static_cast<float>(kSize.height),
                .minDepth = 0.0F,
                .maxDepth = 1.0F},
   .scissor  = kScissor,
  };
  setup->setViewports(dakt::span(&viewport, 1U));
  static_cast<void>(setup.draw());

  // Outside of the targets, so that nothing is added to the area
  viewport.scissor.offset.x = static_cast<int32t>(2U * kSize.width);
  setup->setViewports(dakt::span(&viewport, 1U));
  static_cast<void>(setup.draw());

  const VkRect2D Area = End().area;
  checker.check(Area.offset == kScissor.offset && Area.extent == kScissor.extent,
                "the area that is rendered to");
  setup.finish(checker);
}

/// @brief Render targets are not bound without rasterization
void checkRasterizerDiscard(test::Checker& checker) {
  Setup setup(Pipelines::kOptimized, Features(Feature::kPsConstants));
  checker.check(setup.draw().back() == "Draw" && fake::state().passes.back().colors.size() == 1U,
                "a draw with a render target");

  setup.bindShaders(Features(Feature::kNoPosition, Feature::kDepthOnly));
  checker.check(setup.draw().back() == "Draw" && fake::state().passes.back().colors.empty(),
                "a draw without rasterization");

  setup.bindShaders(Features(Feature::kPsConstants));
  const Lines Last = setup.draw();
  checker.check(fake::state().passes.back().colors.size()
                  == 1U
                  && contains(Last, "SetViewportWithCount")
                  && contains(Last, "SetCullMode"),
                "another draw with a render target");
  setup.finish(checker);
}

/// @returns Whether there is a barrier between the last two commands with the given names
[[nodiscard]] auto hasBarrierBetween(dakt::string_view first, dakt::string_view second) -> bool {
  const auto Is = [](dakt::string_view name) -> auto {
    return [name](const dakt::string& line) -> bool { return line.starts_with(name); };
  };
  const Lines& all  = cmd::commandsOf(fake::state().passes.back().commands);
  const auto   End  = dakt::ranges::find_last_if(all, Is(second)).begin();
  const auto   From = dakt::ranges::find_last_if(all.begin(), End, Is(first)).begin();
  return From != End && dakt::ranges::any_of(From, End, Is("PipelineBarrier2"));
}

/// @brief Passes that are not synchronized as a whole need barriers for single buffers
///
/// Only one buffer changes, and nothing is bound again.
void checkBufferBarriers(test::Checker& checker) {
  struct Case {
      const Rc<SwvkBuffer>& (Setup::*buffer)() const noexcept;
      dakt::string_view     what;
  };

  for (const Case& test : {
        Case{.buffer = &Setup::constants, .what = "uniform buffer"},
        Case{  .buffer = &Setup::indices,   .what = "index buffer"},
        Case{ .buffer = &Setup::vertices,  .what = "vertex buffer"}
  }) {
    Setup setup(Pipelines::kOptimized, Features(Feature::kPsConstants));

    // The second pass has another target, which would need a barrier of its own otherwise. Both are
    // initialized and not in use by earlier commands of the command list.
    const dakt::array Targets = {setup.createColorTarget(), setup.createColorTarget()};

    for (const auto& target : Targets) {
      setup.bindColorTarget(target);
      static_cast<void>(setup.draw(true));
    }

    setup->flushCommandList(nullptr, 0U);
    setup.bindColorTarget(Targets[0U]);

    const Rc<SwvkBuffer>& buffer  = (setup.*test.buffer)();
    const auto            Staging = setup.device().createBuffer(
      buffer->info(), VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

    static_cast<void>(setup.draw(true));
    static_cast<void>(setup.draw(true));
    checker.check(setup.access().flags().test(SwvkContextFlag::kGpRenderPassUnsynchronized),
                  "the pass is not synchronized");

    setup->copyBuffer(buffer, 0U, Staging, 0U, kRange);
    setup.bindColorTarget(Targets[1U]);
    checker.check(setup.draw(true).front() == "BeginRendering", "another pass");
    checker.check(hasBarrierBetween("EndRendering", "CopyBuffer2"),
                  dakt::format("{}: the copy waits for the draws", test.what));
    checker.check(hasBarrierBetween("CopyBuffer2", "BeginRendering"),
                  dakt::format("{}: the draw waits for the copy", test.what));
    setup.finish(checker);
  }
}

/// @returns The last commands that bind sets in the heap, without the offsets of the sets
[[nodiscard]] auto lastSets(usize count) -> Lines {
  const Lines& all = cmd::commandsOf(fake::state().passes.back().commands);
  Lines        result;

  for (usize i = all.size() - count; i < all.size(); i++) {
    const dakt::string& line = all[i];

    if (line.starts_with("SetDescriptorBufferOffsets2EXT")) {
      // The pipeline layout, the first set and the index of the buffer for each one
      result.push_back(line.substr(0U, line.rfind('[')));
    } else if (line.starts_with("PushDataEXT")) {
      // The offset of the first set, and the size of the text for all
      result.push_back(dakt::format("{} {}", line.substr(0U, line.find(',')), line.size()));
    }
  }

  return result;
}

/// @brief Draws until another descriptor heap is bound. All sets have to be in that one.
///
/// Only the texture changes, not the other sets and not the specialization data.
void checkNewHeap(test::Checker& checker, Model model) {
  constexpr uint32t       kMaxDraws = 200'000U;
  const dakt::string_view Bind =
    model == Model::kHeap ? "BindResourceHeapEXT" : "BindDescriptorBuffersEXT";

  Setup setup(
    Pipelines::kLinked,
    Features(
      Feature::kVsConstants, Feature::kPsConstants, Feature::kTexture, Feature::kSpecConstant),
    false,
    false,
    model);
  setup.setSpecConstant(3U);

  // Take all parts of the first heap but one, which is what draws would do
  constexpr uint32t kTaken   = 7U;
  bool              hasSpace = true;

  for (uint32t i = 0U; i < kTaken; i++) {
    hasSpace = setup.access().list().createDescriptorRange() && hasSpace;
  }

  const dakt::array Textures = {setup.createTexture(), setup.createTexture()};
  setup.bindTexture(Textures[0U]);

  const Lines All   = lastSets(setup.draw().size());
  bool        found = false;

  for (uint32t i = 1U; i < kMaxDraws && !found; i++) {
    setup.bindTexture(Textures[i % Textures.size()]);
    const Lines Commands = setup.draw();
    found                = contains(Commands, Bind);

    if (found) {
      checker.check(lastSets(Commands.size()) == All, "all sets are in the new heap");
    }
  }

  checker.check(hasSpace && All.size() >= 2U && found, "there is a new heap");
  setup.finish(checker);
}

auto run() -> int {
  using util::functionCast;

  test::Checker checker;

  // The first of two functions with the same name is used
  test::fake::addDeviceFunctions(dakt::to_array<test::fake::FunctionEntry>({
   {"vkCreateGraphicsPipelines", functionCast<PFN_vkVoidFunction>(&createGraphicsPipelines)},
   {        "vkDestroyPipeline",         functionCast<PFN_vkVoidFunction>(&destroyPipeline)},
   {   "vkUpdateDescriptorSets",    functionCast<PFN_vkVoidFunction>(&updateDescriptorSets)},
   {           "vkQueueSubmit2",             functionCast<PFN_vkVoidFunction>(&queueSubmit)},
  }));
  fake::install();

  checkCommands(checker, Pipelines::kLinked);
  checkCommands(checker, Pipelines::kOptimized);
  checkSpecData(checker, true);
  checkSpecData(checker, false);
  checkMissingPipeline(checker);
  checkLostState(checker);
  checkStoreOps(checker);
  checkRasterizerDiscard(checker);
  checkBufferBarriers(checker);

  for (const Model Kind : {Model::kBuffer, Model::kHeap}) {
    checkNewHeap(checker, Kind);
  }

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
