/// @file cmdlist_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks command recording, descriptor binding, tracking and submission on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <ios>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <support/fake_vulkan_hang.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <support/fake_vulkan_sampler.hxx>
#include <support/fake_vulkan_shader.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/descriptor_pool.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/hang.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/stats.hxx>
#include <sync/signal.hxx>
#include <sync/spinlock.hxx>
#include <util/env.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns The directory that the log is written to, next to the test
auto outputDirectory() -> dakt::filesystem::path {
  return str::toPath(env::getExePath()).parent_path() / "cmdlist_test_output";
}

/// @brief Removes the output directory at the end of the program
///
/// The logger keeps its file open until it is destroyed. This object is defined before the
/// logger, so it is destroyed after it.
class OutputCleaner {

  public:
    constexpr OutputCleaner() noexcept                     = default;

    OutputCleaner(const OutputCleaner&)                    = delete;
    OutputCleaner(OutputCleaner&&)                         = delete;
    auto operator=(const OutputCleaner&) -> OutputCleaner& = delete;
    auto operator=(OutputCleaner&&) -> OutputCleaner&      = delete;

    ~OutputCleaner() {
      try {
        dakt::filesystem::remove_all(outputDirectory());
      } catch (...) {
        dakt::terminate();
      }
    }
};

const OutputCleaner kOutputCleaner;

} // namespace

// The descriptions of commands only show up in the log
Logger Logger::instance(dakt::string_view("test.log"));

namespace {

namespace fake = test::fake::cmd;

using fake::Model;
using fake::name;
using Lines = dakt::vector<dakt::string>;
using Cmd   = SwvkCmdBuffer;

static_assert(!dakt::is_copy_constructible_v<SwvkCommandList>
              && !dakt::is_move_constructible_v<SwvkCommandList>);
static_assert(!dakt::is_convertible_v<SwvkDevice*, SwvkCommandList>);

constexpr dakt::array kModels     = {Model::kLegacy, Model::kBuffer, Model::kHeap};
constexpr dakt::array kCmdBuffers = {
 Cmd::kExecBuffer,
 Cmd::kInitBuffer,
 Cmd::kInitBarriers,
 Cmd::kSdmaBuffer,
 Cmd::kSdmaBarriers,
};
static_assert(kCmdBuffers.size() == kCmdBufferCount);

/// @returns The commands that a new command buffer starts with
auto prefixOf(const SwvkDevice& device, VkCommandBuffer handle) -> usize {
  const auto Count = [handle](dakt::string_view command) -> usize {
    const Lines& commands = fake::commandsOf(handle);
    return static_cast<usize>(dakt::ranges::count_if(
      commands, [command](const dakt::string& line) -> bool { return line.starts_with(command); }));
  };

  if (device.canUseDescriptorHeap()) {
    return Count("BindSamplerHeapEXT") + Count("BindResourceHeapEXT");
  }

  return device.canUseDescriptorBuffer() ? Count("BindDescriptorBuffersEXT") : 0U;
}

/// @brief A device with a command list that is recording
class Setup {

  public:
    explicit Setup(const fake::DeviceOptions& options = {})
        : m_device((fake::reset(), fake::createDevice(options)))
        , m_list(makeRc<SwvkCommandList>(m_device.ptr())) {
      if (options.model == Model::kLegacy) {
        m_pool = makeRc<SwvkDescriptorPool>(m_device.ptr());
      } else {
        m_heap = makeRc<SwvkResourceDescriptorHeap>(m_device.ptr());
      }

      begin();
    }

    /// @brief Begins recording as the context does it
    void begin() {
      m_tracking_id += 1U;

      m_list->init();
      m_list->setTrackingId(m_tracking_id);

      if (m_pool != nullptr) {
        m_list->setDescriptorPool(m_pool);
      } else {
        m_list->setDescriptorHeap(m_heap);
      }
    }

    [[nodiscard]] auto device() const noexcept -> SwvkDevice& { return *m_device; }

    [[nodiscard]] auto list() const noexcept -> SwvkCommandList& { return *m_list; }

    [[nodiscard]] auto rc() const noexcept -> const Rc<SwvkCommandList>& { return m_list; }

    [[nodiscard]] auto heap() const noexcept -> const Rc<SwvkResourceDescriptorHeap>& {
      return m_heap;
    }

    /// @brief Submits without any synchronization to look at
    [[nodiscard]] auto submit() -> VkResult {
      if (m_graphics == nullptr) {
        m_graphics = m_device->createFence({});
        m_transfer = m_device->createFence({});
      }

      return m_list->submit({.graphics = m_graphics->handle(), .transfer = m_transfer->handle()},
                            m_timelines);
    }

  private:
    Rc<SwvkDevice>                 m_device;
    Rc<SwvkDescriptorPool>         m_pool;
    Rc<SwvkResourceDescriptorHeap> m_heap;
    Rc<SwvkCommandList>            m_list;
    Rc<SwvkFence>                  m_graphics;
    Rc<SwvkFence>                  m_transfer;
    SwvkTimelineSemaphoreValues    m_timelines;
    uint64t                        m_tracking_id = 0U;
};

/// @returns The primary or secondary command buffers of a pool, in the order of allocation
auto buffersOf(usize pool) -> const dakt::vector<dakt::unique_ptr<fake::CommandBuffer>>& {
  return fake::state().pools[pool]->buffers;
}

/// @returns The handle of a command buffer
auto handleAt(usize pool, usize index) -> VkCommandBuffer {
  return static_cast<VkCommandBuffer>(static_cast<void*>(buffersOf(pool)[index].get()));
}

void checkSubmission(test::Checker& checker) {
  constexpr uint64t     kValue = 7U;

  const Setup           Created;
  const auto&           device = Created.device();
  VkQueue               Queue  = device.queues().graphics.queueHandle;
  const Rc<SwvkFence>   First  = Created.device().createFence({});
  const Rc<SwvkFence>   Second = Created.device().createFence({});

  SwvkCommandSubmission submission;
  checker.check(submission.isEmpty()
                  && submission.submit(&device, Queue)
                  == VK_SUCCESS
                  && fake::state().submissions.empty(),
                "an empty submission does not reach the queue");

  submission.waitSemaphore(First->handle(), 1U, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT);
  checker.check(!submission.isEmpty(), "a semaphore to wait on");
  submission.signalSemaphore(Second->handle(), kValue, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
  submission.signalSemaphore(First->handle(), 2U, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
  checker.check(submission.submit(&device, Queue) == VK_SUCCESS && submission.isEmpty(),
                "a submission is empty afterwards");

  const fake::Submission Expected = {
   .queue   = Queue,
   .waits   = {{.semaphore = First->handle(),
                .value     = 1U,
                .stages    = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT}},
   .buffers = {},
   .signals = {{.semaphore = Second->handle(),
                .value     = kValue,
                .stages    = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT},
               {.semaphore = First->handle(),
                .value     = 2U,
                .stages    = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT}},
  };
  checker.check(fake::state().submissions == dakt::vector{Expected}, "what reaches the queue");

  fake::state().submitResults = {VK_ERROR_DEVICE_LOST};
  submission.signalSemaphore(First->handle(), 3U, 0U);
  checker.check(submission.submit(&device, Queue) == VK_ERROR_DEVICE_LOST && submission.isEmpty(),
                "a failed submission is reported and forgotten");

  submission.signalSemaphore(First->handle(), 3U, 0U);
  submission.reset();
  checker.check(submission.isEmpty(), "reset");
}

/// @returns Whether the function throws the error of the backend
template <typename Fn> auto throws(const Fn& fn) -> bool {
  try {
    fn();
    return false;
  } catch (const SwvkError&) {
    return true;
  }
}

void checkPool(test::Checker& checker) {
  Setup setup;
  auto& failures = fake::state().failures;

  {
    const Rc<SwvkCommandPool> Pool        = makeRc<SwvkCommandPool>(&setup.device(), 1U);
    const auto&               object      = *fake::state().pools.back();
    const auto                Inheritance = vk::makeStruct<VkCommandBufferInheritanceInfo>(
      VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO);

    checker.check(object.queueFamily == 1U, "queue family of a pool");
    Pool->reset();
    checker.check(object.resetCalls == 0, "a pool that was not used is not reset");

    VkCommandBuffer Primary   = Pool->getCommandBuffer(Cmd::kExecBuffer);
    VkCommandBuffer Other     = Pool->getCommandBuffer(Cmd::kInitBuffer);
    VkCommandBuffer Secondary = Pool->getSecondaryCommandBuffer(Inheritance);
    checker.check(Primary != Other && object.buffers.size() == 3U, "every call gives a new one");
    checker.check(object.buffers[0U]->level
                    == VK_COMMAND_BUFFER_LEVEL_PRIMARY
                    && object.buffers[0U]->usage
                    == VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT
                    && object.buffers[2U]->level
                    == VK_COMMAND_BUFFER_LEVEL_SECONDARY
                    && object.buffers[2U]->usage
                    == (VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT
                        | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT),
                  "level and usage");

    Pool->reset();
    checker.check(object.resetCalls
                    == 1
                    && Pool->getSecondaryCommandBuffer(Inheritance)
                    == Secondary
                    && Pool->getCommandBuffer(Cmd::kExecBuffer)
                    == Primary
                    && object.buffers.size()
                    == 3U,
                  "command buffers are used again after a reset");

    failures.resetPool = 1;
    checker.check(throws([&Pool]() -> void { Pool->reset(); }), "a failed reset");
    Pool->reset();

    failures.beginBuffer = 2;
    checker.check(throws([&Pool]() -> void {
                    static_cast<void>(Pool->getCommandBuffer(Cmd::kExecBuffer));
                  }) && throws([&Pool, &Inheritance]() -> void {
                    static_cast<void>(Pool->getSecondaryCommandBuffer(Inheritance));
                  }),
                  "a command buffer that cannot be begun");
    Pool->reset();

    static_cast<void>(Pool->getSecondaryCommandBuffer(Inheritance));
    failures.allocateBuffers = 1;
    checker.check(throws([&Pool, &Inheritance]() -> void {
                    static_cast<void>(Pool->getSecondaryCommandBuffer(Inheritance));
                  }),
                  "a command buffer that cannot be allocated");
  }

  failures.createPool = 1;
  checker.check(
    throws([&setup]() -> void { static_cast<void>(makeRc<SwvkCommandPool>(&setup.device(), 0U)); }),
    "a pool that cannot be created");
}

// Arguments for commands. Every one is different, so that none can be mistaken for another.
constexpr uint32t kA          = 11U;
constexpr uint32t kB          = 12U;
constexpr uint32t kC          = 13U;
constexpr uint32t kD          = 14U;
constexpr uint32t kE          = 15U;
constexpr float   kHalf       = 0.5F;
constexpr float   kQuarter    = 0.25F;

constexpr uint64t kBufferId   = 0xB0U;
constexpr uint64t kOtherId    = 0xB1U;
constexpr uint64t kImageId    = 0xE0U;
constexpr uint64t kQueryId    = 0xC0U;
constexpr uint64t kPipelineId = 0xF0U;
constexpr uint64t kEventId    = 0xD0U;

/// @brief Commands that go into the execution command buffer, and what they should record
struct ExecCase {
    ExecCase(bool used, dakt::function<void(SwvkCommandList&)> recordFn, Lines lines)
        : isUsed(used)
        , record(dakt::move(recordFn))
        , expected(dakt::move(lines)) {}

    /// Whether the command alone makes the list submit the command buffer
    bool                                   isUsed = false;
    dakt::function<void(SwvkCommandList&)> record;
    Lines                                  expected;
};

/// @brief Commands that go into any command buffer
struct AnyCase {
    AnyCase(bool used, dakt::function<void(SwvkCommandList&, Cmd)> recordFn, Lines lines)
        : isUsed(used)
        , record(dakt::move(recordFn))
        , expected(dakt::move(lines)) {}

    bool                                        isUsed = false;
    dakt::function<void(SwvkCommandList&, Cmd)> record;
    Lines                                       expected;
};

template <typename T> auto structOf(VkStructureType type) -> T {
  return vk::makeStruct<T>(type);
}

auto drawCases() -> dakt::vector<ExecCase> {
  using List                                       = SwvkCommandList;

  auto* const                             pBuffer  = fake::makeHandle<VkBuffer>(kBufferId);
  auto* const                             pOther   = fake::makeHandle<VkBuffer>(kOtherId);
  constexpr auto                          kDraws   = dakt::to_array<VkMultiDrawInfoEXT>({
   {.firstVertex = kA, .vertexCount = kB},
   {.firstVertex = kC, .vertexCount = kD},
  });
  constexpr auto                          kIndexed = dakt::to_array<VkMultiDrawIndexedInfoEXT>({
   {.firstIndex = kA, .indexCount = kB, .vertexOffset = -1},
  });
  constexpr dakt::array<VkDeviceSize, 2U> kOffsets = {kA, kB};
  constexpr dakt::array<VkDeviceSize, 2U> kSizes   = {kC, kD};
  constexpr dakt::array<VkDeviceSize, 2U> kStrides = {kE, 0U};

  return {
   {false,                      [](List& list) -> void { list.cmdDraw(kA, kB, kC, kD); },{"Draw(11, 12, 13, 14)"}      },
   {false,
    [=](List& list) -> void { list.cmdDrawMulti(kDraws, kE, 1U); },
    {"DrawMultiEXT([{11, 12}, {13, 14}], 15, 1, 8)"}                      },
   {false,
    [=](List& list) -> void { list.cmdDrawIndirect(pBuffer, kA, kB, kC); },
    {"DrawIndirect(#b0, 11, 12, 13)"}                                     },
   {false,
    [=](List& list) -> void { list.cmdDrawIndirectCount(pBuffer, kA, pOther, kB, kC, kD); },
    {"DrawIndirectCount(#b0, 11, #b1, 12, 13, 14)"}                       },
   {false,
    [](List& list) -> void { list.cmdDrawIndexed(kA, kB, kC, -1, kD); },
    {"DrawIndexed(11, 12, 13, -1, 14)"}                                   },
   {false,
    [=](List& list) -> void { list.cmdDrawMultiIndexed(kIndexed, kD, kE); },
    {"DrawMultiIndexedEXT([{11, 12, -1}], 14, 15, 12)"}                   },
   {false,
    [=](List& list) -> void { list.cmdDrawIndexedIndirect(pBuffer, kA, kB, kC); },
    {"DrawIndexedIndirect(#b0, 11, 12, 13)"}                              },
   {false,
    [=](List& list) -> void { list.cmdDrawIndexedIndirectCount(pBuffer, kA, pOther, kB, kC, kD); },
    {"DrawIndexedIndirectCount(#b0, 11, #b1, 12, 13, 14)"}                },
   {false,
    [=](List& list) -> void { list.cmdBindIndexBuffer2(pBuffer, kA, kB, VK_INDEX_TYPE_UINT32); },
    {"BindIndexBuffer2KHR(#b0, 11, 12, 1)"}                               },
   {false,
    [=](List& list) -> void {
    list.cmdBindVertexBuffers(kA, dakt::array{pBuffer, pOther}, kOffsets, kSizes, kStrides);
    }, {"BindVertexBuffers2(11, [#b0, #b1], [11, 12], [13, 14], [15, 0])"}},
   {false,
    [=](List& list) -> void {
    list.cmdBindVertexBuffers(0U, dakt::array{pBuffer, pOther}, kOffsets, {}, {});
    },         {"BindVertexBuffers2(0, [#b0, #b1], [11, 12], null, null)"}},
  };
}

auto stateCases() -> dakt::vector<ExecCase> {
  using List                                = SwvkCommandList;

  constexpr dakt::array<float, 4U> kColor   = {kHalf, kQuarter, 0.0F, 1.0F};
  constexpr VkRect2D               kScissor = {
   .offset = {     .x = 1,       .y = 2},
     .extent = {.width = kA, .height = kB}
  };
  constexpr VkViewport kViewport = {
   .x = 1.0F, .y = kHalf, .width = kQuarter, .height = 1.0F, .minDepth = 0.0F, .maxDepth = kHalf};
  constexpr VkStencilOpState kStencil = {.failOp      = VK_STENCIL_OP_REPLACE,
                                         .passOp      = VK_STENCIL_OP_INVERT,
                                         .depthFailOp = VK_STENCIL_OP_ZERO,
                                         .compareOp   = VK_COMPARE_OP_GREATER,
                                         .compareMask = kA,
                                         .writeMask   = kB,
                                         .reference   = kC};

  auto bias           = structOf<VkDepthBiasInfoEXT>(VK_STRUCTURE_TYPE_DEPTH_BIAS_INFO_EXT);
  bias.depthBiasClamp = kHalf;
  auto slopeBias      = bias;
  slopeBias.depthBiasSlopeFactor = 1.0F;

  auto locations = structOf<VkSampleLocationsInfoEXT>(VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT);
  locations.sampleLocationsPerPixel = VK_SAMPLE_COUNT_4_BIT;
  locations.sampleLocationsCount    = 4U;

  return {
   {false,
    [](List& list) -> void { list.cmdSetAlphaToCoverageState(VK_TRUE); },
    {"SetAlphaToCoverageEnableEXT(1)"}                                                                                             },
   {false,
    [=](List& list) -> void { list.cmdSetBlendConstants(kColor); },
    {"SetBlendConstants([0.5, 0.25, 0, 1])"}                                                                                       },
   {false,
    [](List& list) -> void { list.cmdSetDepthClipState(VK_TRUE); },
    {"SetDepthClipEnableEXT(1)"}                                                                                                   },
   {false,
    [](List& list) -> void { list.cmdSetDepthBias(0.0F, kHalf, 0.0F); },
    {"SetDepthBiasEnable(0)", "SetDepthBias(0, 0.5, 0)"}                                                                           },
   {false,
    [](List& list) -> void { list.cmdSetDepthBias(1.0F, kHalf, 0.0F); },
    {"SetDepthBiasEnable(1)", "SetDepthBias(1, 0.5, 0)"}                                                                           },
   {false,
    [](List& list) -> void { list.cmdSetDepthBias(0.0F, 0.0F, -kHalf); },
    {"SetDepthBiasEnable(1)", "SetDepthBias(0, 0, -0.5)"}                                                                          },
   {false,
    [=](List& list) -> void { list.cmdSetDepthBias2(bias); },
    {"SetDepthBiasEnable(0)", "SetDepthBias2EXT({0, 0.5, 0})"}                                                                     },
   {false,
    [=](List& list) -> void { list.cmdSetDepthBias2(slopeBias); },
    {"SetDepthBiasEnable(1)", "SetDepthBias2EXT({0, 0.5, 1})"}                                                                     },
   {false,
    [](List& list) -> void { list.cmdSetDepthBounds(0.0F, 1.0F); },
    {"SetDepthBoundsTestEnable(0)", "SetDepthBounds(0, 1)"}                                                                        },
   {false,
    [](List& list) -> void { list.cmdSetDepthBounds(kHalf, 1.0F); },
    {"SetDepthBoundsTestEnable(1)", "SetDepthBounds(0.5, 1)"}                                                                      },
   {false,
    [](List& list) -> void { list.cmdSetDepthBounds(0.0F, kHalf); },
    {"SetDepthBoundsTestEnable(1)", "SetDepthBounds(0, 0.5)"}                                                                      },
   {false,                         [](List& list) -> void { list.cmdSetDepthTest(VK_TRUE); },             {"SetDepthTestEnable(1)"}},
   {false,                        [](List& list) -> void { list.cmdSetDepthWrite(VK_TRUE); },            {"SetDepthWriteEnable(1)"}},
   {false,
    [](List& list) -> void { list.cmdSetDepthCompareOp(VK_COMPARE_OP_GREATER); },
    {"SetDepthCompareOp(4)"}                                                                                                       },
   {false,
    [](List& list) -> void { list.cmdSetMultisampleState(VK_SAMPLE_COUNT_4_BIT, kA); },
    {"SetRasterizationSamplesEXT(4)", "SetSampleMaskEXT(4, 11)"}                                                                   },
   {false,
    [](List& list) -> void {
    list.cmdSetRasterizerState(VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_CLOCKWISE);
    }, {"SetCullMode(2)", "SetFrontFace(1)"}                                                                                       },
   {false,
    [=](List& list) -> void { list.cmdSetSampleLocations(VK_TRUE, locations); },
    {"SetSampleLocationsEnableEXT(1)", "SetSampleLocationsEXT({4, 4})"}                                                            },
   {false,
    [=](List& list) -> void { list.cmdSetSampleLocations(VK_FALSE, locations); },
    {"SetSampleLocationsEnableEXT(0)"}                                                                                             },
   {false,
    [=](List& list) -> void { list.cmdSetScissor(dakt::array{kScissor, VkRect2D{}}); },
    {"SetScissorWithCount([{{1, 2}, {11, 12}}, {{0, 0}, {0, 0}}])"}                                                                },
   {false,
    [=](List& list) -> void { list.cmdSetViewport(dakt::array{kViewport}); },
    {"SetViewportWithCount([{1, 0.5, 0.25, 1, 0, 0.5}])"}                                                                          },
   {false,
    [](List& list) -> void { list.cmdSetStencilTest(VK_TRUE); },
    {"SetStencilTestEnable(1)"}                                                                                                    },
   {false,
    [=](List& list) -> void { list.cmdSetStencilOp(VK_STENCIL_FACE_BACK_BIT, kStencil); },
    {"SetStencilOp(2, 2, 5, 1, 4)"}                                                                                                },
   {false,
    [](List& list) -> void { list.cmdSetStencilCompareMask(VK_STENCIL_FACE_FRONT_BIT, kA); },
    {"SetStencilCompareMask(1, 11)"}                                                                                               },
   {false,
    [](List& list) -> void { list.cmdSetStencilReference(VK_STENCIL_FACE_FRONT_BIT, kA); },
    {"SetStencilReference(1, 11)"}                                                                                                 },
   {false,
    [](List& list) -> void { list.cmdSetStencilWriteMask(VK_STENCIL_FACE_FRONT_BIT, kA); },
    {"SetStencilWriteMask(1, 11)"}                                                                                                 },
  };
}

/// Commands that only the execution command buffer gets, besides draws and state
auto otherCases() -> dakt::vector<ExecCase> {
  using List           = SwvkCommandList;

  auto* const pImage   = fake::makeHandle<VkImage>(kImageId);
  auto* const pPool    = fake::makeHandle<VkQueryPool>(kQueryId);
  auto* const pEvent   = fake::makeHandle<VkEvent>(kEventId);

  auto        blitInfo = structOf<VkBlitImageInfo2>(VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2);
  blitInfo.srcImage    = pImage;
  blitInfo.filter      = VK_FILTER_LINEAR;

  auto resolveInfo     = structOf<VkResolveImageInfo2>(VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2);
  resolveInfo.dstImage = pImage;

  const auto DepInfo   = structOf<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);

  return {
   { true,
    [=](List& list) -> void { list.cmdBlitImage(blitInfo); },
    {"BlitImage2({#e0, #0, 0, 1})"}                                                                                },
   { true,
    [=](List& list) -> void { list.cmdResolveImage(resolveInfo); },
    {"ResolveImage2({#0, #e0, 0})"}                                                                                },
   { true,
    [=](List& list) -> void { list.cmdBeginQuery(pPool, kA, VK_QUERY_CONTROL_PRECISE_BIT); },
    {"BeginQuery(#c0, 11, 1)"}                                                                                     },
   {false,                          [=](List& list) -> void { list.cmdEndQuery(pPool, kA); }, {"EndQuery(#c0, 11)"}},
   { true,
    [=](List& list) -> void { list.cmdSetEvent(pEvent, DepInfo); },
    {"SetEvent2(#d0, {null, null})"}                                                                               },
  };
}

/// Copies, clears and barriers
auto transferCases() -> dakt::vector<AnyCase> {
  using List                             = SwvkCommandList;

  auto* const                    pBuffer = fake::makeHandle<VkBuffer>(kBufferId);
  auto* const                    pOther  = fake::makeHandle<VkBuffer>(kOtherId);
  auto* const                    pImage  = fake::makeHandle<VkImage>(kImageId);

  static constexpr VkBufferCopy2 kRegion = {.sType     = VK_STRUCTURE_TYPE_BUFFER_COPY_2,
                                            .pNext     = nullptr,
                                            .srcOffset = kA,
                                            .dstOffset = kB,
                                            .size      = kC};

  auto copyInfo        = structOf<VkCopyBufferInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2);
  copyInfo.srcBuffer   = pBuffer;
  copyInfo.dstBuffer   = pOther;
  copyInfo.regionCount = 1U;
  copyInfo.pRegions    = &kRegion;

  auto toImage = structOf<VkCopyBufferToImageInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2);
  toImage.srcBuffer      = pBuffer;
  toImage.dstImage       = pImage;
  toImage.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;

  auto toBuffer = structOf<VkCopyImageToBufferInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2);
  toBuffer.srcImage       = pImage;
  toBuffer.srcImageLayout = VK_IMAGE_LAYOUT_GENERAL;
  toBuffer.dstBuffer      = pBuffer;

  auto imageCopy          = structOf<VkCopyImageInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2);
  imageCopy.srcImage      = pImage;

  const auto Color = dakt::bit_cast<VkClearColorValue>(dakt::array<uint32t, 4U>{kA, kB, kC, kD});
  constexpr VkImageSubresourceRange        kRange = {.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                                                     .baseMipLevel   = kA,
                                                     .levelCount     = kB,
                                                     .baseArrayLayer = kC,
                                                     .layerCount     = kD};
  constexpr VkClearDepthStencilValue       kDepth = {.depth = kHalf, .stencil = kA};

  static constexpr dakt::array<uint8t, 4U> kData  = {1U, 2U, 3U, 4U};

  return {
   {true,
    [=](List& list,            Cmd cmd) -> void { list.cmdCopyBuffer(cmd, copyInfo); },
    {"CopyBuffer2({#b0, #b1, [{11, 12, 13}]})"}                                                                                                          },
   {true,
    [=](List& list,      Cmd cmd) -> void { list.cmdCopyBufferToImage(cmd, toImage); },
    {"CopyBufferToImage2({#b0, #e0, 1, 0})"}                                                                                                             },
   {true,
    [=](List& list,     Cmd cmd) -> void { list.cmdCopyImageToBuffer(cmd, toBuffer); },
    {"CopyImageToBuffer2({#e0, 1, #b0, 0})"}                                                                                                             },
   {true,
    [=](List& list,            Cmd cmd) -> void { list.cmdCopyImage(cmd, imageCopy); },
    {"CopyImage2({#e0, #0, 0})"}                                                                                                                         },
   {true,
    [=](List& list,                                                               Cmd cmd) -> void {
                                                               list.cmdClearColorImage(cmd, pImage, VK_IMAGE_LAYOUT_GENERAL, Color, dakt::array{kRange});
                                                               }, {"ClearColorImage(#e0, 1, {11, 12, 13, 14}, [{1, 11, 12, 13, 14}])"}},
   {true,
    [=](List& list,                                                               Cmd cmd) -> void {
                                                               list.cmdClearDepthStencilImage(
                                                               cmd, pImage, VK_IMAGE_LAYOUT_GENERAL, kDepth, dakt::array{kRange});
                                                               }, {"ClearDepthStencilImage(#e0, 1, {0.5, 11}, [{1, 11, 12, 13, 14}])"}},
   {true,
    [=](List& list, Cmd cmd) -> void { list.cmdFillBuffer(cmd, pBuffer, kA, kB, kC); },
    {"FillBuffer(#b0, 11, 12, 13)"}                                                                                                                      },
   {true,
    [=](List& list,                                                               Cmd cmd) -> void {
                                                               list.cmdUpdateBuffer(cmd, pBuffer, kA, dakt::as_bytes(dakt::span(kData)));
                                                               },                                  {"UpdateBuffer(#b0, 11, 01020304)"}},
  };
}

auto anyCases() -> dakt::vector<AnyCase> {
  using List                                  = SwvkCommandList;

  auto* const                       pBuffer   = fake::makeHandle<VkBuffer>(kBufferId);
  auto* const                       pPool     = fake::makeHandle<VkQueryPool>(kQueryId);
  auto* const                       pPipeline = fake::makeHandle<VkPipeline>(kPipelineId);
  const auto                        Label     = vk::makeLabel(kA, "label");

  static constexpr VkMemoryBarrier2 kBarrier  = {.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                                 .pNext         = nullptr,
                                                 .srcStageMask  = kA,
                                                 .srcAccessMask = kB,
                                                 .dstStageMask  = kC,
                                                 .dstAccessMask = kD};

  auto depInfo                   = structOf<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  depInfo.memoryBarrierCount     = 1U;
  depInfo.pMemoryBarriers        = &kBarrier;

  auto rendering                 = structOf<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
  rendering.layerCount           = 1U;

  static constexpr uint32t kData = kA;
  auto pushInfo       = structOf<VkPushConstantsInfo>(VK_STRUCTURE_TYPE_PUSH_CONSTANTS_INFO);
  pushInfo.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
  pushInfo.size       = sizeof(kData);
  pushInfo.pValues    = &kData;

  constexpr VkClearAttachment kAttachment = {
   .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, .colorAttachment = kA, .clearValue = {}};
  constexpr VkClearRect kRect = {.rect = {}, .baseArrayLayer = kB, .layerCount = kC};

  return {
   { true,
    [=](List& list,      Cmd cmd) -> void { list.cmdPipelineBarrier(cmd, depInfo); },
    {"PipelineBarrier2({[{11, 12, 13, 14}], null})"}                                                                                                                                 },
   { true,
    [=](List& list,     Cmd cmd) -> void { list.cmdBeginRendering(cmd, rendering); },
    {"BeginRendering({0, {{0, 0}, {0, 0}}, 1, 0})"}                                                                                                                                  },
   {false, [](List& list,                  Cmd cmd) -> void { list.cmdEndRendering(cmd); },                                                                        {"EndRendering()"}},
   {false,
    [=](List& list,                                                             Cmd cmd) -> void {
                                                             list.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pPipeline);
                                                             },                                                                  {"BindPipeline(1, #f0)"}         },
   {false,
    [=](List& list,                                                             Cmd cmd) -> void {
                                                             list.cmdClearAttachments(cmd, dakt::array{kAttachment}, dakt::array{kRect, kRect});
                                                             }, {"ClearAttachments([{2, 11}], [{{{0, 0}, {0, 0}}, 12, 13}, {{{0, 0}, {0, 0}}, 12, 13}])"}         },
   { true,
    [](List& list,          Cmd cmd) -> void { list.cmdDispatch(cmd, kA, kB, kC); },
    {"Dispatch(11, 12, 13)"}                                                                                                                                                         },
   { true,
    [=](List& list, Cmd cmd) -> void { list.cmdDispatchIndirect(cmd, pBuffer, kA); },
    {"DispatchIndirect(#b0, 11)"}                                                                                                                                                    },
   {false,
    [=](List& list,       Cmd cmd) -> void { list.cmdPushConstants(cmd, pushInfo); },
    {"PushConstants2KHR({#0, 1, 0, 0b000000})"}                                                                                                                                      },
   { true,
    [=](List& list, Cmd cmd) -> void { list.cmdResetQueryPool(cmd, pPool, kA, kB); },
    {"ResetQueryPool(#c0, 11, 12)"}                                                                                                                                                  },
   { true,
    [=](List& list,                                                             Cmd cmd) -> void {
                                                             list.cmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, pPool, kA);
                                                             },                                                        {"WriteTimestamp2(8192, #c0, 11)"}         },
   { true,
    [=](List& list,                                                             Cmd cmd) -> void {
                                                             list.cmdCopyQueryPoolResults(
                                                             cmd, pPool, kA, kB, pBuffer, kC, kD, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
                                                             },                                     {"CopyQueryPoolResults(#c0, 11, 12, #b0, 13, 14, 3)"}         },
   { true,
    [=](List& list,   Cmd cmd) -> void { list.cmdBeginDebugUtilsLabel(cmd, Label); },
    {"BeginDebugUtilsLabelEXT(label)"}                                                                                                                                               },
   { true,
    [=](List& list,  Cmd cmd) -> void { list.cmdInsertDebugUtilsLabel(cmd, Label); },
    {"InsertDebugUtilsLabelEXT(label)"}                                                                                                                                              },
   { true,
    [](List& list,            Cmd cmd) -> void { list.cmdEndDebugUtilsLabel(cmd); },
    {"EndDebugUtilsLabelEXT()"}                                                                                                                                                      },
  };
}

/// @brief Records one case in a list of its own, and checks the commands and where they went
template <typename Fn>
void checkCase(test::Checker& checker,
               Setup&         setup,
               Cmd            cmdBuffer,
               bool           isUsed,
               const Lines&   expected,
               const Fn&      record) {
  SwvkCommandList& list = setup.list();
  record(list);
  list.finalize();

  fake::state().submissions.clear();
  checker.check(setup.submit() == VK_SUCCESS, "the commands are submitted");

  const bool  bTransfer = cmdBuffer >= Cmd::kSdmaBuffer;
  const bool  bExec     = cmdBuffer == Cmd::kExecBuffer;
  const auto& pool      = *fake::state().pools[bTransfer ? 1U : 0U];

  // The execution command buffer always is the first one
  const auto& buffer    = *pool.buffers[bTransfer || bExec ? 0U : 1U];
  checker.check(buffer.commands == expected, expected.front());

  if (buffer.commands != expected) {
    for (const dakt::string& line : buffer.commands) {
      checker.check(false, line);
    }
  }

  usize submitted = 0U;

  for (const fake::Submission& submission : fake::state().submissions) {
    submitted += submission.buffers.size();
  }

  checker.check(submitted == (isUsed || !bExec ? 1U : 0U),
                "an execution command buffer without any work is not submitted");

  list.notifyObjects();
  list.reset();
  setup.begin();
}

void checkCommands(test::Checker& checker) {
  Setup setup;

  for (const auto& cases : {drawCases(), stateCases(), otherCases()}) {
    for (const ExecCase& item : cases) {
      checkCase(checker, setup, Cmd::kExecBuffer, item.isUsed, item.expected, item.record);
    }
  }

  for (const auto& cases : {transferCases(), anyCases()}) {
    for (const AnyCase& item : cases) {
      for (const Cmd CmdBuffer : kCmdBuffers) {
        checkCase(
          checker,
          setup,
          CmdBuffer,
          item.isUsed,
          item.expected,
          [&item, CmdBuffer](SwvkCommandList& list) -> void { item.record(list, CmdBuffer); });
      }
    }
  }
}

/// @brief The submissions upstream makes, written down as rules
class SubmitModel {

  public:
    SubmitModel(const SwvkDevice& device, SwvkTimelineSemaphores semaphores) noexcept
        : m_graphics(device.queues().graphics.queueHandle)
        , m_transfer(device.queues().transfer.queueHandle)
        , m_semaphores(semaphores) {}

    void setFences(dakt::vector<fake::SemaphoreOp> waits,
                   dakt::vector<fake::SemaphoreOp> signals) noexcept {
      m_fence_waits   = dakt::move(waits);
      m_fence_signals = dakt::move(signals);
    }

    void setWsi(const PresenterSync& wsi) noexcept { m_wsi = wsi; }

    /// @brief Adds one set of command buffers
    /// @param sdma Commands for the transfer queue
    /// @param graphics Commands for the graphics queue
    /// @param syncSdma Whether the transfer queue waits afterwards
    /// @param isLast Whether this is the last set
    void add(dakt::span<const VkCommandBuffer> sdma,
             dakt::span<const VkCommandBuffer> graphics,
             bool                              syncSdma,
             bool                              isLast) {
      if (m_is_first) {
        m_next.waits = m_fence_waits;
      }

      m_next.buffers.insert(m_next.buffers.end(), sdma.begin(), sdma.end());

      if (m_transfer != m_graphics && (!m_next.waits.empty() || !m_next.buffers.empty())) {
        m_values.transfer += 1U;
        m_next.signals.push_back(bottom(m_semaphores.transfer, m_values.transfer));
        flush(m_transfer);
        m_next.waits.push_back(waitFor(m_semaphores.transfer, m_values.transfer));
      }

      if (m_is_first && m_wsi.acquire != VK_NULL_HANDLE) {
        m_next.waits.push_back(waitFor(m_wsi.acquire, 0U));
      }

      m_next.buffers.insert(m_next.buffers.end(), graphics.begin(), graphics.end());

      if (isLast) {
        m_next.signals = m_fence_signals;

        if (m_wsi.present != VK_NULL_HANDLE) {
          m_next.signals.push_back(bottom(m_wsi.present, 0U));
        }
      }

      signalGraphics();

      if (isLast && (m_wsi.present != VK_NULL_HANDLE || m_wsi.acquire != VK_NULL_HANDLE)) {
        signalGraphics();
      }

      if (syncSdma) {
        m_next.waits.push_back(waitFor(m_semaphores.graphics, m_values.graphics));

        if (isLast) {
          flush(m_transfer);
        }
      }

      m_is_first = false;
    }

    [[nodiscard]] auto submissions() const noexcept -> const dakt::vector<fake::Submission>& {
      return m_submissions;
    }

    [[nodiscard]] auto values() const noexcept -> SwvkTimelineSemaphoreValues { return m_values; }

  private:
    VkQueue                         m_graphics = VK_NULL_HANDLE;
    VkQueue                         m_transfer = VK_NULL_HANDLE;
    SwvkTimelineSemaphores          m_semaphores;
    SwvkTimelineSemaphoreValues     m_values;
    dakt::vector<fake::SemaphoreOp> m_fence_waits;
    dakt::vector<fake::SemaphoreOp> m_fence_signals;
    PresenterSync                   m_wsi;

    dakt::vector<fake::Submission>  m_submissions;
    fake::Submission                m_next;
    bool                            m_is_first = true;

    static auto waitFor(VkSemaphore semaphore, uint64t value) -> fake::SemaphoreOp {
      return {
       .semaphore = semaphore, .value = value, .stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    }

    static auto bottom(VkSemaphore semaphore, uint64t value) -> fake::SemaphoreOp {
      return {
       .semaphore = semaphore, .value = value, .stages = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT};
    }

    void flush(VkQueue queue) {
      m_next.queue = queue;
      m_submissions.push_back(dakt::exchange(m_next, {}));
    }

    void signalGraphics() {
      m_values.graphics += 1U;
      m_next.signals.push_back(bottom(m_semaphores.graphics, m_values.graphics));
      flush(m_graphics);
    }
};

/// @returns The next free command buffer of a pool, given how many are in use
auto takeBuffer(usize pool, usize& used) -> VkCommandBuffer {
  const VkCommandBuffer Commands  = handleAt(pool, used);

  used                           += 1U;
  return Commands;
}

constexpr uint32t kBitsPerSet = 6U;
constexpr uint32t kSyncBit    = 5U;

/// @brief Records one set of command buffers, and adds it to the model
/// @param list The list
/// @param model The model
/// @param mask Which command buffers to use, and in @ref kSyncBit whether the transfer queue waits
/// @param used Numbers of command buffers in use, for each pool
/// @param isLast Whether to finish the list
void recordSet(SwvkCommandList&        list,
               SubmitModel&            model,
               uint32t                 mask,
               dakt::array<usize, 2U>& used,
               bool                    isLast) {
  const bool                                    bOwnPool = fake::state().pools.size() > 1U;
  dakt::array<VkCommandBuffer, kCmdBufferCount> handles  = {};

  // The execution command buffer exists already
  VkCommandBuffer Exec                                   = takeBuffer(0U, used[0U]);

  for (const Cmd CmdBuffer : kCmdBuffers) {
    const auto Index = static_cast<usize>(CmdBuffer);

    if (((mask >> Index) & 1U) == 0U) {
      continue;
    }

    list.cmdDispatch(CmdBuffer, 1U, 1U, 1U);

    const usize Pool = bOwnPool && CmdBuffer >= Cmd::kSdmaBuffer ? 1U : 0U;
    handles[Index]   = CmdBuffer == Cmd::kExecBuffer ? Exec : takeBuffer(Pool, used[Pool]);
  }

  const bool bSync = ((mask >> kSyncBit) & 1U) != 0U;

  if (bSync) {
    list.setSubmissionBarrier();
  }

  if (isLast) {
    list.finalize();
  } else {
    list.next();
  }

  const auto Select = [&handles](dakt::span<const Cmd> order) -> dakt::vector<VkCommandBuffer> {
    dakt::vector<VkCommandBuffer> result;

    for (const Cmd CmdBuffer : order) {
      if (VkCommandBuffer Handle = handles[static_cast<usize>(CmdBuffer)];
          Handle != VK_NULL_HANDLE) {
        result.push_back(Handle);
      }
    }

    return result;
  };

  // Barriers first
  model.add(Select(dakt::array{Cmd::kSdmaBarriers, Cmd::kSdmaBuffer}),
            Select(dakt::array{Cmd::kInitBarriers, Cmd::kInitBuffer, Cmd::kExecBuffer}),
            bSync,
            isLast);
}

/// @brief Submits a list for one combination of everything that matters for the submission
/// @param checker Counts the checks
/// @param setup The device and list
/// @param bits @ref kBitsPerSet bits for each set of command buffers, see @ref recordSet. Then one
///             bit each for a fence to wait for, one to signal, and a WSI semaphore.
/// @param sets Number of sets of command buffers
void checkSubmit(test::Checker& checker, Setup& setup, uint32t bits, uint32t sets) {
  SwvkDevice&                     device     = setup.device();
  SwvkCommandList&                list       = setup.list();

  const Rc<SwvkFence>             Graphics   = device.createFence({});
  const Rc<SwvkFence>             Transfer   = device.createFence({});
  const Rc<SwvkFence>             Wait       = device.createFence({});
  const Rc<SwvkFence>             Signal     = device.createFence({});
  const SwvkTimelineSemaphores    Semaphores = {.graphics = Graphics->handle(),
                                                .transfer = Transfer->handle()};
  const uint32t                   Options    = bits >> (kBitsPerSet * sets);

  SubmitModel                     model(device, Semaphores);
  dakt::vector<fake::SemaphoreOp> waits;
  dakt::vector<fake::SemaphoreOp> signals;

  if ((Options & 1U) != 0U) {
    // The first value is reached already
    list.waitFence(Wait, 0U);
    list.waitFence(Wait, 2U);
    waits.push_back(
      {.semaphore = Wait->handle(), .value = 2U, .stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT});
  }

  if ((Options & 2U) != 0U) {
    list.signalFence(Signal, 1U);
    signals.push_back({.semaphore = Signal->handle(),
                       .value     = 1U,
                       .stages    = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT});
  }

  model.setFences(dakt::move(waits), dakt::move(signals));

  if ((Options & 4U) != 0U) {
    // Any semaphore will do: its value is ignored
    PresenterSync sync;
    sync.acquire = Wait->handle();
    model.setWsi(sync);
    list.setWsiSemaphores(sync);
  }

  dakt::array<usize, 2U> used = {};

  for (uint32t i = 0U; i < sets; i++) {
    recordSet(list, model, bits >> (kBitsPerSet * i), used, i + 1U == sets);
  }

  checker.check(list.statCounters().getCtr(SwvkStatCounter::kQueueSubmitCount) == sets,
                "the number of submissions is counted");

  fake::state().submissions.clear();
  SwvkTimelineSemaphoreValues timelines;
  checker.check(list.submit(Semaphores, timelines) == VK_SUCCESS, "a list is submitted");
  checker.check(fake::state().submissions == model.submissions(), "the submissions of a list");
  checker.check(
    timelines.graphics == model.values().graphics && timelines.transfer == model.values().transfer,
    "the timeline values of a list");

  list.reset();
  setup.begin();
}

void checkSubmits(test::Checker& checker) {
  constexpr uint32t kOneSet  = 1U << 9U;
  constexpr uint32t kTwoSets = 1U << 15U;
  /// Odd, so that the steps reach combinations of every kind
  constexpr uint32t kStep    = 13U;
  constexpr uint32t kSetMask = 0x1FU;

  for (const bool bTransferQueue : {false, true}) {
    {
      Setup setup({.transferQueue = bTransferQueue});
      checker.check(setup.device().hasDedicatedTransferQueue()
                      == bTransferQueue
                      && fake::state().pools.size()
                      == (bTransferQueue ? 2U : 1U),
                    "queues with the same family share a pool");

      for (uint32t bits = 0U; bits < kOneSet; bits++) {
        checkSubmit(checker, setup, bits, 1U);
      }

      // Without any commands, there is no second set
      for (uint32t bits = 0U; bits < kTwoSets; bits += kStep) {
        if ((bits & kSetMask) != 0U) {
          checkSubmit(checker, setup, bits, 2U);
        }
      }
    }

    checker.check(fake::isClean(), "nothing is left behind");
  }
}

/// Presenting, with a semaphore on both ends
void checkPresent(test::Checker& checker) {
  Setup               setup;
  SwvkDevice&         device   = setup.device();
  SwvkCommandList&    list     = setup.list();

  const Rc<SwvkFence> Graphics = device.createFence({});
  const Rc<SwvkFence> Transfer = device.createFence({});

  const auto          BinaryInfo =
    vk::makeStruct<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
  const auto&   vkd = device.vkd();
  PresenterSync sync;
  vkd->vkCreateSemaphore(vkd->device(), &BinaryInfo, nullptr, &sync.acquire);
  vkd->vkCreateSemaphore(vkd->device(), &BinaryInfo, nullptr, &sync.present);

  const SwvkTimelineSemaphores Semaphores = {.graphics = Graphics->handle(),
                                             .transfer = Transfer->handle()};
  SubmitModel                  model(device, Semaphores);
  model.setWsi(sync);

  // The image is acquired before the first submission and presented after the last
  usize                            used     = 0U;
  dakt::array<VkCommandBuffer, 2U> commands = {};

  list.setWsiSemaphores(sync);

  for (VkCommandBuffer& cmd : commands) {
    cmd = takeBuffer(0U, used);
    list.cmdDispatch(Cmd::kExecBuffer, 1U, 1U, 1U);
    list.next();
  }

  const VkCommandBuffer Unused = takeBuffer(0U, used);
  checker.check(fake::commandsOf(Unused).empty(), "a new command buffer after next()");
  list.finalize();

  model.add({}, dakt::span(commands).first(1U), false, false);
  model.add({}, dakt::span(commands).last(1U), false, false);
  model.add({}, {}, false, true);

  SwvkTimelineSemaphoreValues timelines;
  checker.check(list.submit(Semaphores, timelines)
                  == VK_SUCCESS
                  && fake::state().submissions
                  == model.submissions()
                  && timelines.graphics
                  == 4U,
                "a frame with an image to present");

  // The semaphores are only used once
  list.reset();
  setup.begin();
  list.finalize();
  fake::state().submissions.clear();
  checker.check(list.submit(Semaphores, timelines)
                  == VK_SUCCESS
                  && fake::state().submissions.size()
                  == 1U
                  && fake::state().submissions[0U].waits.empty()
                  && fake::state().submissions[0U].signals.size()
                  == 1U,
                "a reset list forgets the semaphores");

  vkd->vkDestroySemaphore(vkd->device(), sync.acquire, nullptr);
  vkd->vkDestroySemaphore(vkd->device(), sync.present, nullptr);
}

/// Every submission of a list can fail
void checkSubmitFailures(test::Checker& checker) {
  constexpr usize kSubmissions = 6U;

  for (usize failing = 0U; failing < kSubmissions; failing++) {
    Setup               setup;
    SwvkCommandList&    list   = setup.list();
    const Rc<SwvkFence> Signal = setup.device().createFence({});

    // Transfer and graphics twice, the submission after presenting, and the wait
    PresenterSync sync;
    sync.acquire = Signal->handle();
    list.setWsiSemaphores(sync);
    list.cmdDispatch(Cmd::kSdmaBuffer, 1U, 1U, 1U);
    list.next();
    list.cmdDispatch(Cmd::kSdmaBuffer, 1U, 1U, 1U);
    list.setSubmissionBarrier();
    list.finalize();

    fake::state().submitResults.assign(failing, VK_SUCCESS);
    fake::state().submitResults.push_back(VK_ERROR_DEVICE_LOST);

    checker.check(
      setup.submit() == VK_ERROR_DEVICE_LOST && fake::state().submissions.size() == failing,
      "nothing is submitted after an error");
  }
}

/// @brief Counts how often it is waited for
class CountingSignal final : public sync::Signal {

  public:
    [[nodiscard]] auto value() const -> uint64t override { return m_value; }

    void               signal(uint64t value) override { m_value = value; }

    void               wait(uint64t value) override { m_waits.push_back(value); }

    [[nodiscard]] auto waits() const noexcept -> const dakt::vector<uint64t>& { return m_waits; }

  private:
    uint64t               m_value = 0U;
    dakt::vector<uint64t> m_waits;
};

auto makeBuffer(SwvkDevice& device, VkDeviceSize size, VkBufferUsageFlags usage) -> Rc<SwvkBuffer> {
  return device.createBuffer(
    {
     .size   = size,
     .usage  = usage,
     .stages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
     .access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
    },
    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

/// @returns The number of references to an object that counts them in the usual way
template <typename T> auto referencesOf(const Rc<T>& object) -> uint32t {
  object->incRef();
  return object->decRef();
}

void checkTracking(test::Checker& checker) {
  constexpr VkDeviceSize kSize  = 256U;
  constexpr uint64t      kValue = 9U;

  Setup                  setup;
  SwvkDevice&            device = setup.device();
  SwvkCommandList&       list   = setup.list();

  Rc<SwvkBuffer>         buffer = makeBuffer(device, kSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

  list.track(buffer, SwvkAccess::kRead);
  checker.check(buffer->isInUse(SwvkAccess::kRead) && !buffer->isInUse(SwvkAccess::kWrite),
                "a buffer that is read");
  list.track(buffer.ptr(), SwvkAccess::kWrite);
  checker.check(buffer->isInUse(SwvkAccess::kWrite), "a buffer that is written");
  list.track(Rc<SwvkBuffer>(buffer), SwvkAccess::kRead);
  list.track(buffer, SwvkAccess::kWrite);

  const Rc<SwvkFence> Object = device.createFence({});
  list.track(Object);
  checker.check(referencesOf(Object) == 2U, "any object can be kept alive");

  SwvkSamplerKey key;
  key.setFilter(VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_LINEAR);
  const Rc<SwvkSampler> Sampler = device.createSampler(key);
  list.track(Sampler);
  list.track(Sampler);
  list.track(Rc<SwvkSampler>(Sampler));
  checker.check(!Sampler->trackId(1U), "a sampler is tracked with the ID of the list");

  const Rc<CountingSignal> Signal = makeRc<CountingSignal>();
  list.queueSignal(Signal, kValue);

  // Submitting waits for the descriptors, but only once
  const Rc<CountingSignal> Descriptors = makeRc<CountingSignal>();
  list.setDescriptorSyncHandle(sync::SyncPoint(Descriptors, kValue));
  list.finalize();
  checker.check(Descriptors->waits().empty()
                  && setup.submit()
                  == VK_SUCCESS
                  && setup.submit()
                  == VK_SUCCESS
                  && Descriptors->waits()
                  == dakt::vector<uint64t>{kValue},
                "submitting waits for descriptor copies");

  checker.check(Signal->value() == 0U, "a signal is not notified before the list is done");
  list.notifyObjects();
  checker.check(
    Signal->value() == kValue && !buffer->isInUse(SwvkAccess::kRead) && referencesOf(Object) == 1U,
    "everything is released when the list is done");

  // Without notification, which happens after device loss, resetting releases as well
  list.reset();
  setup.begin();
  list.track(dakt::move(buffer), SwvkAccess::kWrite);
  list.queueSignal(Signal, kValue + 1U);
  const usize Before = test::fake::memory::state().buffers.size();
  list.finalize();
  list.reset();
  checker.check(test::fake::memory::state().buffers.size() <= Before && Signal->value() == kValue,
                "resetting releases without signaling");
}

/// @returns A layout for a built-in pipeline
class Layout {

  public:
    static constexpr uint32t kPushSize = 8U;

    Layout(SwvkDevice* device, dakt::span<const VkDescriptorType> types, bool hasSampler)
        : m_set(device, makeSetKey(types))
        , m_samplers(device, makeSetKey(dakt::array{VK_DESCRIPTOR_TYPE_SAMPLER}))
        , m_layout(device,
                   makeKey(hasSampler),
                   {.samplerSetLayout        = m_samplers.getSetLayout(),
                    .specDataSetLayout       = VK_NULL_HANDLE,
                    .samplerHeapReservedSize = 0U}) {}

    [[nodiscard]] auto set() const noexcept -> const SwvkDescriptorSetLayout& { return m_set; }

    [[nodiscard]] auto ptr() const noexcept -> const SwvkPipelineLayout* { return &m_layout; }

  private:
    SwvkDescriptorSetLayout m_set;
    SwvkDescriptorSetLayout m_samplers;
    SwvkPipelineLayout      m_layout;

    static auto makeSetKey(dakt::span<const VkDescriptorType> types) -> SwvkDescriptorSetLayoutKey {
      SwvkDescriptorSetLayoutKey key;

      for (const VkDescriptorType Type : types) {
        key.add(SwvkDescriptorSetLayoutBinding(Type, 1U, VK_SHADER_STAGE_COMPUTE_BIT));
      }

      return key;
    }

    [[nodiscard]] auto makeKey(bool hasSampler) const -> SwvkPipelineLayoutKey {
      SwvkPipelineLayoutKey key(SwvkPipelineLayoutType::kBuiltIn,
                                hasSampler ? SwvkPipelineLayoutFlag::kUsesSamplerHeap
                                           : SwvkPipelineLayoutFlags());
      key.addStages(VK_SHADER_STAGE_COMPUTE_BIT);
      key.addPushData(
        SwvkPushDataBlock(VK_SHADER_STAGE_COMPUTE_BIT, 0U, kPushSize, sizeof(uint32t), 0U));
      key.setDescriptorSetLayouts(dakt::array<const SwvkDescriptorSetLayout*, 1U>{&m_set});
      return key;
    }
};

constexpr auto kAllTypes = dakt::to_array<VkDescriptorType>({
 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
 VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
 VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
 VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
 VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
});

/// @returns A descriptor that is different from all others
auto makeView(uint32t index) -> SwvkDescriptor {
  SwvkDescriptor result;
  result.legacy = SwvkLegacyDescriptor(fake::makeHandle<VkBufferView>(kImageId + index));
  result.descriptor.fill(static_cast<char>(index + 1U));
  return result;
}

/// @brief Descriptors for @ref kAllTypes: buffers, views, and one of each that is null
class Writes {

  public:
    explicit Writes(const SwvkBuffer& buffer) {
      constexpr VkDeviceSize kSlice = 64U;

      for (uint32t i = 0U; i < kAllTypes.size(); i++) {
        m_views[i]                 = makeView(i);
        m_writes[i].descriptorType = kAllTypes[i];

        // The texel buffers have a null descriptor, and so does the last uniform buffer
        if (isBuffer(i)) {
          if (i + 1U < kAllTypes.size()) {
            m_writes[i].buffer = buffer.getSliceInfo(i * kSlice, kSlice);
          }
        } else if (kAllTypes[i] != VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) {
          m_writes[i].descriptor = &m_views[i];
        }
      }
    }

    [[nodiscard]] static auto isBuffer(usize index) noexcept -> bool {
      return kAllTypes[index]
             == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
             || kAllTypes[index]
             == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    }

    [[nodiscard]] auto get() const noexcept -> dakt::span<const SwvkDescriptorWrite> {
      return m_writes;
    }

  private:
    dakt::array<SwvkDescriptor, kAllTypes.size()>      m_views = {};
    dakt::array<SwvkDescriptorWrite, kAllTypes.size()> m_writes;
};

void checkLegacyUpdate(test::Checker&                        checker,
                       const Layout&                         layout,
                       dakt::span<const SwvkDescriptorWrite> writes) {
  const fake::TemplateUpdate& update = fake::state().templateUpdates.back();

  checker.check(update.updateTemplate
                  == layout.set().getSetUpdateTemplate()
                  && update.data.size()
                  == writes.size(),
                "the set is written with the template of its layout");

  for (usize i = 0U; i < writes.size(); i++) {
    if (writes[i].descriptor != nullptr) {
      checker.check(update.data[i] == writes[i].descriptor->legacy, "the descriptor of a view");
    } else if (writes[i].buffer.buffer != VK_NULL_HANDLE) {
      const VkDescriptorBufferInfo Info = update.data[i].buffer();
      checker.check(Info.buffer
                      == writes[i].buffer.buffer
                      && Info.offset
                      == writes[i].buffer.offset
                      && Info.range
                      == writes[i].buffer.size,
                    "the descriptor of a buffer");
    } else if (Writes::isBuffer(i)) {
      const VkDescriptorBufferInfo Info = update.data[i].buffer();
      checker.check(Info.buffer == VK_NULL_HANDLE && Info.range == VK_WHOLE_SIZE,
                    "a null buffer has no range");
    } else {
      checker.check(update.data[i] == SwvkLegacyDescriptor(), "a null view");
    }
  }
}

/// @brief Checks the bytes of a set in descriptor memory
void checkSetMemory(test::Checker&                        checker,
                    const SwvkDevice&                     device,
                    const Layout&                         layout,
                    dakt::span<const SwvkDescriptorWrite> writes,
                    const SwvkResourceBufferInfo&         storage) {
  const dakt::span Memory(static_cast<const char*>(storage.mapPtr),
                          static_cast<usize>(storage.size));

  for (uint32t i = 0U; i < writes.size(); i++) {
    const usize Offset = layout.set().getBindingInfo(i).offset;
    const usize Size =
      device.getDescriptorProperties().getDescriptorTypeInfo(writes[i].descriptorType).size;
    const auto Bytes = Memory.subspan(Offset, Size);

    if (Writes::isBuffer(i) && writes[i].buffer.size == 0U && device.canUseDescriptorBuffer()) {
      const auto Pattern =
        static_cast<char>(test::fake::descriptor_info::descriptorByte(writes[i].descriptorType));
      checker.check(
        dakt::ranges::all_of(Bytes, [Pattern](char value) -> bool { return value == Pattern; }),
        "a null buffer has no address info");
    } else if (Writes::isBuffer(i)) {
      test::fake::sampler::ResourceContent content;
      dakt::memcpy(&content, Bytes.data(), sizeof(content));
      checker.check(content.address
                      == writes[i].buffer.gpuAddress
                      && content.size
                      == writes[i].buffer.size
                      && content.type
                      == static_cast<uint64t>(writes[i].descriptorType),
                    "a buffer descriptor in descriptor memory");
    } else {
      const SwvkDescriptor* pSource =
        writes[i].descriptor != nullptr
          ? writes[i].descriptor
          : device.getDescriptorProperties().getNullDescriptor(writes[i].descriptorType);
      checker.check(dakt::ranges::equal(Bytes, dakt::span(pSource->descriptor).first(Size)),
                    "a view descriptor in descriptor memory");
    }
  }
}

/// @brief Binds resources in every way, and checks the commands
void checkBinding(test::Checker& checker, Model model, bool hasSampler) {
  constexpr VkDeviceSize            kSize      = 4'096U;
  constexpr dakt::array<uint8t, 8U> kPushBytes = {1U, 2U, 3U, 4U, 1U, 2U, 3U, 4U};
  const auto                        PushData   = dakt::as_bytes(dakt::span(kPushBytes));

  Setup                             setup({.model = model});
  SwvkDevice&                       device = setup.device();
  SwvkCommandList&                  list   = setup.list();

  {
    const Layout              Used(&device, kAllTypes, hasSampler);
    const SwvkPipelineLayout* pLayout = Used.ptr();
    const Rc<SwvkBuffer>      Buffer  = makeBuffer(
      device, kSize, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    const Writes Descriptors(*Buffer);

    // Where the set will go
    SwvkResourceBufferInfo storage;

    if (setup.heap() != nullptr) {
      const auto Range = setup.heap()->getRange();
      storage          = Range->getRangeInfo();
      storage.size     = Used.set().getMemorySize();
      checker.check(Range->getAllocationOffset() == 0U, "an empty range");
    }

    VkCommandBuffer Commands = handleAt(0U, 0U);
    const usize     Prefix   = fake::commandsOf(Commands).size();
    const auto      Recorded = [Commands, Prefix]() -> Lines {
      const Lines& all = fake::commandsOf(Commands);
      return {all.begin() + static_cast<ptrdifft>(Prefix), all.end()};
    };

    list.bindResources(Cmd::kExecBuffer, pLayout, Descriptors.get(), PushData);

    const auto Handle = name(pLayout->getPipelineLayout());
    const auto PushLine =
      dakt::format("PushConstants2KHR({{{}, 32, 0, 0102030401020304}})", Handle);
    Lines expected;

    if (model == Model::kLegacy) {
      const auto Set     = name(test::fake::descriptor::state().sets.back().get());
      const auto Sampler = name(device.getSamplerDescriptorSet().set);
      expected           = {dakt::format("BindDescriptorSets2KHR({{32, {}, 0, [{}{}]}})",
                                         Handle,
                                         hasSampler ? Sampler + ", " : dakt::string(),
                                         Set),
                            PushLine};
      checkLegacyUpdate(checker, Used, Descriptors.get());
    } else if (model == Model::kBuffer) {
      expected = {dakt::format("SetDescriptorBufferOffsets2EXT({{32, {}, 0, [{}1], [{}{}]}})",
                               Handle,
                               hasSampler ? "0, " : "",
                               hasSampler ? "0, " : "",
                               storage.offset),
                  PushLine};
      checkSetMemory(checker, device, Used, Descriptors.get(), storage);
    } else {
      const auto Offset = dakt::bit_cast<dakt::array<uint8t, sizeof(uint32t)>>(
        static_cast<uint32t>(storage.offset >> pLayout->getDescriptorOffsetShift()));
      expected = {"PushDataEXT({0, 0102030401020304})",
                  dakt::format("PushDataEXT({{8, {:02x}{:02x}{:02x}{:02x}}})",
                               Offset[0U],
                               Offset[1U],
                               Offset[2U],
                               Offset[3U])};
      checkSetMemory(checker, device, Used, Descriptors.get(), storage);
    }

    checker.check(Recorded() == expected, "the commands that bind resources");

    // Only push data, only descriptors, and nothing
    list.bindResources(Cmd::kExecBuffer, pLayout, {}, PushData);
    expected.push_back(model == Model::kHeap ? expected.front() : PushLine);
    checker.check(Recorded() == expected, "only push data");

    list.bindResources(Cmd::kExecBuffer, pLayout, Descriptors.get(), {});
    checker.check(Recorded().size() == expected.size() + 1U, "only descriptors");

    list.bindResources(Cmd::kExecBuffer, pLayout, {}, {});
    checker.check(Recorded().size() == expected.size() + 1U, "nothing");

    // Too little data is filled up with zeros, except with heaps, where it is taken as it is
    list.bindResources(Cmd::kExecBuffer, pLayout, {}, PushData.first(4U));
    checker.check(
      Recorded().back()
        == (model == Model::kHeap
              ? "PushDataEXT({0, 01020304})"
              : dakt::format("PushConstants2KHR({{{}, 32, 0, 0102030400000000}})", Handle)),
      "less push data than the layout has");
  }

  list.finalize();

  if (model != Model::kLegacy) {
    checker.check(list.statCounters().getCtr(SwvkStatCounter::kDescriptorHeapUsed) != 0U,
                  "descriptor memory is counted");
  } else {
    checker.check(list.statCounters().getCtr(SwvkStatCounter::kDescriptorSetCount) == 2U,
                  "descriptor sets are counted");
  }

  list.reset();
}

/// @brief Fills more than one descriptor range, and then more than one descriptor buffer
void checkDescriptorRanges(test::Checker& checker, Model model) {
  Setup            setup({.model = model});
  SwvkDevice&      device = setup.device();
  SwvkCommandList& list   = setup.list();

  const Layout     Used(&device, kAllTypes, false);
  const auto       BindLine = [model](const Lines& commands) -> usize {
    return static_cast<usize>(
      dakt::ranges::count_if(commands, [model](const dakt::string& line) -> bool {
        return line.starts_with(model == Model::kHeap ? "BindResourceHeapEXT"
                                                      : "BindDescriptorBuffersEXT");
      }));
  };

  const VkCommandBuffer Exec = handleAt(0U, 0U);

  // The initialization command buffer gets the same bindings from now on
  list.cmdDispatch(Cmd::kInitBuffer, 1U, 1U, 1U);
  const VkCommandBuffer Init = handleAt(0U, 1U);

  checker.check(BindLine(fake::commandsOf(Exec)) == 1U && BindLine(fake::commandsOf(Init)) == 1U,
                "descriptor memory is bound once");

  usize ranges             = 1U;
  usize binds              = 1U;
  auto  address            = setup.heap()->getRange()->getHeapInfo().gpuAddress;

  // Enough for a second buffer
  constexpr usize kBuffers = 3U;

  while (binds < kBuffers) {
    while (list.canAllocateDescriptors(Used.ptr())) {
      static_cast<void>(list.allocateDescriptors(&Used.set()));
    }

    checker.check(list.createDescriptorRange() && list.canAllocateDescriptors(Used.ptr()),
                  "a new range has space");
    ranges             += 1U;

    const auto Address  = setup.heap()->getRange()->getHeapInfo().gpuAddress;
    binds              += dakt::exchange(address, Address) != Address ? 1U : 0U;

    checker.check(
      BindLine(fake::commandsOf(Exec)) == binds && BindLine(fake::commandsOf(Init)) == binds,
      "descriptor memory is bound again when its address changes");
  }

  checker.check(ranges > binds, "ranges share a buffer");

  // Setting the same heap again changes nothing
  list.setDescriptorHeap(setup.heap());
  checker.check(BindLine(fake::commandsOf(Exec)) == binds, "a heap that is set already");
  list.finalize();
}

void checkSecondary(test::Checker& checker, Model model) {
  Setup                 setup({.model = model});
  SwvkCommandList&      list      = setup.list();

  const VkCommandBuffer Exec      = handleAt(0U, 0U);

  auto                  rendering = vk::makeStruct<VkCommandBufferInheritanceRenderingInfo>(
    VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO);
  auto inheritance = vk::makeStruct<VkCommandBufferInheritanceInfo>(
    VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO);
  inheritance.pNext  = &rendering;

  const usize Before = fake::commandsOf(Exec).size();

  list.beginSecondaryCommandBuffer(inheritance);
  list.cmdDraw(kA, kB, kC, kD);
  list.invalidateDescriptorHeapBinding();
  checker.check(!list.ensureDescriptorHeapBinding(), "heaps cannot be bound in a secondary one");

  if (model != Model::kLegacy) {
    // The next ranges are in the same buffer at first, and then in another one
    bool wasBound = false;

    while (list.createDescriptorRange()) {
      wasBound = true;
    }

    checker.check(wasBound, "a range of the same buffer can be used in a secondary one");
  }

  const VkCommandBuffer Secondary = list.endSecondaryCommandBuffer();
  const auto&           buffer    = *buffersOf(0U)[1U];

  Lines                 expected  = {"Draw(11, 12, 13, 14)"};

  if (model == Model::kBuffer) {
    checker.check(buffer.commands.front().starts_with("BindDescriptorBuffersEXT"),
                  "descriptor buffers are bound in a secondary command buffer");
    expected.insert(expected.begin(), buffer.commands.front());
  }

  checker.check(buffer.commands == expected && fake::commandsOf(Exec).size() == Before,
                "commands go into the secondary command buffer");
  checker.check(buffer.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY, "a secondary command buffer");
  checker.check(
    buffer.inheritanceChain
      == (model == Model::kHeap
            ? dakt::vector<
                VkStructureType>{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_DESCRIPTOR_HEAP_INFO_EXT,
                                 VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO}
            : dakt::vector<
                VkStructureType>{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO}),
    "descriptor heaps are inherited");

  if (model != Model::kLegacy) {
    checker.check(list.createDescriptorRange(), "a new buffer can be bound in the primary one");
  }

  list.cmdExecuteCommands(dakt::array{Secondary});
  const Lines& commands = fake::commandsOf(Exec);
  const auto   Execute  = dakt::format("ExecuteCommands([{}])", name(Secondary));

  if (model == Model::kBuffer) {
    checker.check(commands.back().starts_with("BindDescriptorBuffersEXT")
                    && commands[commands.size() - 2U]
                    == Execute,
                  "descriptor buffers are bound again");
  } else {
    checker.check(commands.back() == Execute, "a secondary command buffer is executed");
  }

  if (model == Model::kHeap) {
    checker.check(list.ensureDescriptorHeapBinding()
                    && commands[commands.size() - 2U].starts_with("BindSamplerHeapEXT")
                    && commands.back().starts_with("BindResourceHeapEXT"),
                  "heaps are bound again when that is possible");
    const usize Count = commands.size();
    checker.check(list.ensureDescriptorHeapBinding() && commands.size() == Count, "but only once");
  }

  list.finalize();
  checker.check(setup.submit() == VK_SUCCESS, "the list is submitted");

  if (model == Model::kLegacy) {
    list.reset();
    setup.begin();
    list.beginSecondaryCommandBuffer(inheritance);
    fake::state().failures.endBuffer = 1;
    checker.check(
      throws([&list]() -> void { static_cast<void>(list.endSecondaryCommandBuffer()); }),
      "a secondary command buffer that cannot be ended");
    static_cast<void>(list.endSecondaryCommandBuffer());
    fake::state().failures.endBuffer = 1;
    checker.check(throws([&list]() -> void { list.finalize(); }),
                  "a command buffer that cannot be ended");
  }
}

/// Which command buffers get descriptor heaps or buffers when they are created
void checkInitialBindings(test::Checker& checker, Model model) {
  Setup setup({.model = model});

  for (const Cmd CmdBuffer : kCmdBuffers) {
    setup.list().cmdDispatch(CmdBuffer, 1U, 1U, 1U);
  }

  const auto PrefixOf = [&setup](usize pool, usize index) -> usize {
    return prefixOf(setup.device(), handleAt(pool, index));
  };

  // For heaps, the execution command buffer got its sampler heap before there was a resource heap
  const usize Bindings = model == Model::kHeap ? 2U : 1U;
  checker.check(PrefixOf(0U, 0U) == Bindings && PrefixOf(0U, 1U) == Bindings,
                "descriptor memory is bound for draws and initialization");
  checker.check(PrefixOf(0U, 2U) == (model == Model::kHeap ? Bindings : 0U),
                "only heaps are bound for barriers");
  checker.check(PrefixOf(1U, 0U) == 0U && PrefixOf(1U, 1U) == 0U,
                "nothing is bound on the transfer queue");
}

/// A command list that is split without having any commands
void checkNext(test::Checker& checker) {
  Setup            setup;
  SwvkCommandList& list = setup.list();

  list.next();
  list.cmdDraw(1U, 1U, 0U, 0U);
  list.next();
  checker.check(buffersOf(0U).size() == 1U, "there is nothing to submit yet");

  list.cmdDispatch(Cmd::kSdmaBuffer, 1U, 1U, 1U);
  list.next();
  checker.check(buffersOf(0U).size() == 2U && buffersOf(1U).size() == 1U,
                "commands on the transfer queue are enough");

  list.cmdPipelineBarrier(Cmd::kExecBuffer,
                          vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO));
  checker.check(list.statCounters().getCtr(SwvkStatCounter::kCmdBarrierCount) == 1U,
                "barriers are counted");
  list.addStatCtr(SwvkStatCounter::kCmdBarrierCount, 2U);
  checker.check(list.statCounters().getCtr(SwvkStatCounter::kCmdBarrierCount) == 3U,
                "other statistics are added");
  list.finalize();
  list.reset();
  checker.check(list.statCounters().getCtr(SwvkStatCounter::kCmdBarrierCount) == 0U,
                "statistics are reset");
}

void checkCaptureLabels(test::Checker& checker) {
  test::fake::driver().instanceExtensions.emplace_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

  Setup setup({.debug = "capture"});

  for (const Cmd CmdBuffer : kCmdBuffers) {
    setup.list().cmdDispatch(CmdBuffer, 1U, 1U, 1U);
  }

  setup.list().finalize();

  const auto CheckLabel = [&checker](usize pool, usize index, dakt::string_view label) -> void {
    checker.check(buffersOf(pool)[index]->commands
                    == Lines{dakt::format("BeginDebugUtilsLabelEXT({})", label),
                             "Dispatch(1, 1, 1)",
                             "EndDebugUtilsLabelEXT()"},
                  label);
  };

  CheckLabel(0U, 0U, "Graphics commands");
  CheckLabel(0U, 1U, "Init commands");
  CheckLabel(0U, 2U, "Init barriers");
  CheckLabel(1U, 0U, "Upload commands");
  CheckLabel(1U, 1U, "Upload barriers");

  test::fake::driver().instanceExtensions.pop_back();
}

/// @returns Everything that was logged so far
auto readLog() -> dakt::string {
  dakt::ifstream file(outputDirectory() / (env::getExeBaseName() + "_test.log"), dakt::ios::binary);
  dakt::ostringstream text;
  text << file.rdbuf();

  dakt::string result = text.str();
  dakt::erase(result, '\r');
  return result;
}

/// @brief Checks the checkpoints for hang debugging: their text, and that they form one chain for
///        each command buffer
void checkCheckpoints(test::Checker& checker) {
  constexpr auto kTexts = dakt::to_array<dakt::string_view>({
   "Draw (11, 12)",
   "DrawMulti (2)",
   "DrawIndirect (12, 13)",
   "DrawIndirectCount (13, 14)",
   "DrawIndexed (11, 12)",
   "DrawMultiIndexed (1)",
   "DrawIndexedIndirect (12, 13)",
   "DrawIndexedIndirectCount (13, 14)",
   "BlitImage",
   "ResolveImage",
   "CopyBuffer",
   "CopyBufferToImage",
   "CopyImageToBuffer",
   "CopyImage",
   "ClearColorImage",
   "ClearDepthStencilImage",
   "FillBuffer",
   "UpdateBuffer",
   "Barrier (1, 0): 0xb:0xc -> 0xd:0xe",
   "BeginRendering",
   "EndRendering",
   "ClearAttachments",
   "Dispatch (11, 12, 13)",
   "DispatchIndirect",
   "label",
   "label",
  });

  namespace gpu         = test::fake::hang;

  Setup setup({.debug = "hang", .extension = VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME});
  SwvkCommandList& list = setup.list();
  gpu::state()          = {};

  for (const auto& cases : {drawCases(), stateCases(), otherCases()}) {
    for (const ExecCase& item : cases) {
      item.record(list);
    }
  }

  for (const auto& cases : {transferCases(), anyCases()}) {
    for (const AnyCase& item : cases) {
      item.record(list, Cmd::kExecBuffer);
    }
  }

  // Each marker has the number of the command before it
  const auto CheckMarkers = [&checker](dakt::span<const int32t> expected) -> void {
    const auto& commands = gpu::state().commands;
    bool        isEqual  = commands.size() == expected.size();

    for (usize i = 0U; isEqual && i < expected.size(); i++) {
      isEqual = dakt::cmp_equal(static_cast<int32t>(commands[i].checkpoint), expected[i]);
    }

    checker.check(isEqual, "every checkpoint has the previous one as its marker");
  };

  constexpr auto       kCount = static_cast<int32t>(kTexts.size());
  dakt::vector<int32t> markers;

  for (int32t i = -1; i + 1 < kCount; i++) {
    markers.push_back(i);
  }

  CheckMarkers(markers);

  // Uploads are a chain of their own, and the chain goes on after next()
  list.cmdDispatch(Cmd::kSdmaBuffer, 1U, 1U, 1U);
  list.next();
  list.cmdDispatch(Cmd::kExecBuffer, 2U, 2U, 2U);
  list.finalize();
  markers.insert(markers.end(), {-1, kCount - 1, kCount + 1});
  CheckMarkers(markers);

  // A new list starts over
  list.reset();
  setup.begin();
  list.cmdDispatch(Cmd::kExecBuffer, 3U, 3U, 3U);
  markers.push_back(-1);
  CheckMarkers(markers);

  gpu::state().checkpoints = {
   {.queue  = setup.device().queues().graphics.queueHandle,
    .stage  = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
    .marker = 0},
  };
  setup.device().getCheckpointBuffer()->printHangInfo();
  const dakt::string Log = readLog();
  dakt::string       expected;

  for (usize i = 0U; i < kTexts.size(); i++) {
    expected += dakt::format("error: {:>6}: {}\n", i, kTexts[i]);

    if (i == 0U) {
      expected += "error: !!! Potential hang region END !!!\n";
    }
  }

  checker.check(Log.contains(expected), "descriptions of commands:\n" + Log);
}

/// A tracked pipeline is in use until the list is reset
void checkPipelineTracking(test::Checker& checker) {
  namespace pipeline = test::fake::pipeline;

  {
    const Rc<SwvkDevice> Device =
      pipeline::makeDevice({.config = "swvk.trackPipelineLifetime = True"});
    SwvkPipelineManager manager(Device.ptr());

    SwvkShaderMetadata  metadata;
    metadata.stage = VK_SHADER_STAGE_VERTEX_BIT;
    metadata.flags.set(SwvkShaderFlag::kExportsPosition);
    const Rc<SwvkShader> Vs           = makeRc<pipeline::TestShader>(metadata);
    metadata                          = {};
    metadata.stage                    = VK_SHADER_STAGE_FRAGMENT_BIT;
    const Rc<SwvkShader>  Fs          = makeRc<pipeline::TestShader>(metadata);

    SwvkGraphicsPipeline* pPipeline   = manager.createGraphicsPipeline({.vs = Vs, .fs = Fs});

    const auto            LinkedAlive = []() -> usize {
      return static_cast<usize>(
        dakt::ranges::count_if(pipeline::state().order, [](VkPipeline handle) -> bool {
          return pipeline::recordOf(handle).isLinked()
                 && test::fake::shader::pipelineOf(handle).destroyCalls
                 == 0;
        }));
    };

    const Rc<SwvkCommandList> List = makeRc<SwvkCommandList>(Device.ptr());
    List->init();
    List->trackGraphicsPipeline(pPipeline);
    List->trackGraphicsPipeline(pPipeline);

    SwvkGraphicsPipelineStateInfo state;
    state.ia = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE, 0U);
    state.rs = SwvkRsInfo(VK_TRUE,
                          VK_POLYGON_MODE_FILL,
                          0U,
                          VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
                          VK_FALSE,
                          VK_LINE_RASTERIZATION_MODE_DEFAULT);
    state.ms = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, 1U, VK_FALSE);
    state.rt = SwvkRtInfo(dakt::array{VK_FORMAT_B8G8R8A8_UNORM}, VK_FORMAT_UNDEFINED, 0U);
    static_cast<void>(pPipeline->getPipelineHandle(state));

    constexpr uint32t kSpins = 100U;
    sync::spin(kSpins, [&manager]() noexcept -> bool {
      const SwvkPipelineWorkerStats Stats = manager.getWorkerStats();
      return Stats.tasksCompleted == Stats.tasksTotal;
    });

    List->finalize();
    checker.check(LinkedAlive() == 1U, "a tracked pipeline stays");
    List->reset();
    checker.check(LinkedAlive() == 0U, "a pipeline is released with the list");
  }

  ::SetEnvironmentVariableA("SWVK_CONFIG", "");
}

void run(test::Checker& checker) {
  fake::install();
  test::fake::hang::install();

  checkSubmission(checker);
  checkPool(checker);
  checkCommands(checker);
  checkSubmits(checker);
  checkPresent(checker);
  checkSubmitFailures(checker);
  checkTracking(checker);
  checkNext(checker);
  checkCaptureLabels(checker);
  checkCheckpoints(checker);

  for (const Model Used : kModels) {
    checkBinding(checker, Used, false);
    checkBinding(checker, Used, true);
    checkSecondary(checker, Used);
    checker.check(fake::isClean(), "nothing is left behind");

    if (Used != Model::kLegacy) {
      checkDescriptorRanges(checker, Used);
      checkInitialBindings(checker, Used);
    }

    checker.check(fake::isClean(), "nothing is left behind");
  }

  // Last, because it replaces how pipelines and shaders are created
  test::fake::pipeline::install();
  checkPipelineTracking(checker);
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;

    const dakt::string        Directory =
      dakt::swvk::str::fromWs(dakt::swvk::outputDirectory().generic_wstring());
    dakt::filesystem::remove_all(dakt::swvk::outputDirectory());
    checker.check(dakt::swvk::env::createDirectory(Directory), "the output directory is created");
    ::SetEnvironmentVariableA("SWVK_LOG_PATH", Directory.c_str());

    dakt::swvk::run(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
