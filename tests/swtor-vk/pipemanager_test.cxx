/// @file pipemanager_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the pipeline manager and its worker threads on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <swtor-vk/compute.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/driver_cache.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/pipeline_store.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_spirv.hxx>
#include <swtor-vk/shaders/present_vert.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

static_assert(dakt::is_base_of_v<SwvkPipelineLayoutFactory, SwvkPipelineManager>);
static_assert(!dakt::is_move_constructible_v<SwvkPipelineManager>);

namespace descriptor = test::fake::descriptor;
namespace fake       = test::fake::pipeline;

using descriptor::Model;
using ShaderRef         = Rc<fake::TestShader>;

/// How long to wait for a worker before the test fails. Workers have the lowest priority, so they
/// may get hardly any processor time if other programs keep all processors busy.
constexpr auto kTimeout = dakt::chrono::minutes(10);

auto           makeShader(VkShaderStageFlagBits stage) -> ShaderRef {
  SwvkShaderMetadata metadata;
  metadata.stage = stage;
  metadata.flags = SwvkShaderFlag::kExportsPosition;
  return makeRc<fake::TestShader>(metadata);
}

auto makeState(VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
  -> SwvkGraphicsPipelineStateInfo {
  SwvkGraphicsPipelineStateInfo state;
  state.ia = SwvkIaInfo(topology, VK_FALSE, 0U);
  state.rs = SwvkRsInfo(VK_TRUE,
                        VK_POLYGON_MODE_FILL,
                        0U,
                        VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
                        VK_FALSE,
                        VK_LINE_RASTERIZATION_MODE_DEFAULT);
  state.ms = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, 1U, VK_FALSE);
  return state;
}

/// @brief Lets worker threads stop where a pipeline is created, until the test opens it
class Gate {

  public:
    /// @brief Called by the workers. Blocks while the gate is closed.
    void pass() {
      dakt::unique_lock lock(m_mutex);
      m_waiting += 1U;
      m_cond.notifyAll();
      m_cond.wait(lock, [this]() noexcept -> bool { return m_open; });
      m_waiting -= 1U;
    }

    void open() {
      const dakt::scoped_lock Lock(m_mutex);
      m_open = true;
      m_cond.notifyAll();
    }

    /// @returns Whether @p count threads arrived in time
    [[nodiscard]] auto waitFor(uint32t count) -> bool {
      dakt::unique_lock lock(m_mutex);
      return m_cond.waitFor(
        lock, kTimeout, [this, count]() noexcept -> bool { return m_waiting >= count; });
    }

  private:
    Mutex             m_mutex;
    ConditionVariable m_cond;
    uint32t           m_waiting = 0U;
    bool              m_open    = false;
};

/// @brief Waits until the workers have done @p count tasks
/// @returns Whether that happened in time
auto waitForTasks(const SwvkPipelineManager& manager, uint64t count) -> bool {
  const auto Deadline = dakt::chrono::steady_clock::now() + kTimeout;

  while (manager.getWorkerStats().tasksCompleted < count) {
    if (dakt::chrono::steady_clock::now() > Deadline) {
      return false;
    }

    // Do not take processor time away from the workers
    ::Sleep(1U);
  }

  return true;
}

void checkCaches(test::Checker& checker) {
  const Rc<SwvkDevice> Device = fake::makeDevice();

  {
    SwvkPipelineManager manager(Device.ptr());
    const ShaderRef     Vs = makeShader(VK_SHADER_STAGE_VERTEX_BIT);
    const ShaderRef     Fs = makeShader(VK_SHADER_STAGE_FRAGMENT_BIT);
    const ShaderRef     Cs = makeShader(VK_SHADER_STAGE_COMPUTE_BIT);

    checker.check(manager.createComputePipeline({})
                    == nullptr
                    && manager.createGraphicsPipeline({.vs = nullptr, .fs = Fs})
                    == nullptr,
                  "the shader that is needed is missing");

    const auto* pCompute  = manager.createComputePipeline({.cs = Cs});
    const auto* pGraphics = manager.createGraphicsPipeline({.vs = Vs, .fs = Fs});
    const auto* pVertex   = manager.createGraphicsPipeline({.vs = Vs, .fs = nullptr});

    checker.check(pCompute != nullptr && manager.createComputePipeline({.cs = Cs}) == pCompute,
                  "one compute pipeline for a shader");
    checker.check(manager.createGraphicsPipeline({.vs = Vs, .fs = Fs})
                    == pGraphics
                    && pVertex
                    != pGraphics
                    && pGraphics->shaders().fs
                    == Fs,
                  "one graphics pipeline for each pair of shaders");

    SwvkShaderPipelineLibraryKey key;
    const auto*                  pEmpty = manager.createShaderPipelineLibrary(key);
    checker.check(manager.createShaderPipelineLibrary(key) == pEmpty, "library without a shader");
    key.addShader(Vs);
    checker.check(manager.createShaderPipelineLibrary(key)
                    != pEmpty
                    && manager.createShaderPipelineLibrary(key)
                    == manager.createShaderPipelineLibrary(key),
                  "library of a shader");

    const SwvkDescriptorSetLayoutKey SetKey;
    const auto*                      pSet = manager.createDescriptorSetLayout(SetKey);
    checker.check(manager.createDescriptorSetLayout(SetKey) == pSet, "set layouts are unique");

    const SwvkPipelineLayoutKey LayoutKey(SwvkPipelineLayoutType::kMerged, {});
    const auto*                 pLayout = manager.createPipelineLayout(LayoutKey);
    checker.check(manager.createPipelineLayout(LayoutKey) == pLayout, "layouts are unique");

    checker.check(fake::createdCount() == 0U && manager.getWorkerStats().tasksTotal == 0U,
                  "nothing is compiled until it is needed");
    checker.check(manager.getPipelineCount().numGraphicsPipelines
                    == 0U
                    && manager.getPipelineCount().numGraphicsLibraries
                    == 0U
                    && manager.getPipelineCount().numComputePipelines
                    == 0U,
                  "nothing is counted");
  }

  bool destroyed = true;

  // The device has layouts of its own, but they are created before
  for (const auto& layout : descriptor::state().pipelineLayouts) {
    destroyed = destroyed && layout->destroyCalls == 1;
  }

  checker.check(destroyed && !descriptor::state().pipelineLayouts.empty(),
                "layouts are destroyed with the manager");
}

void checkCounters(test::Checker& checker) {
  constexpr uint64t    kTasks = 3U;

  const Rc<SwvkDevice> Device = fake::makeDevice();
  SwvkPipelineManager  manager(Device.ptr());

  const ShaderRef      Vs = makeShader(VK_SHADER_STAGE_VERTEX_BIT);
  const ShaderRef      Fs = makeShader(VK_SHADER_STAGE_FRAGMENT_BIT);

  manager.registerShader(Vs);
  manager.registerShader(Fs);
  manager.registerShader(makeShader(VK_SHADER_STAGE_COMPUTE_BIT));

  checker.check(waitForTasks(manager, kTasks), "registered shaders are compiled");
  checker.check(manager.getWorkerStats().tasksTotal
                  == kTasks
                  && fake::createdCount()
                  == kTasks
                  && !Vs->needsCompile(),
                "one library for each shader");

  SwvkGraphicsPipeline* pPipeline = manager.createGraphicsPipeline({.vs = Vs, .fs = Fs});
  checker.check(pPipeline->getPipelineHandle(makeState()).handle != VK_NULL_HANDLE, "pipeline");
  checker.check(waitForTasks(manager, kTasks + 1U), "the optimized pipeline is compiled");
  checker.check(pPipeline->getPipelineHandle(makeState()).type
                  == SwvkGraphicsPipelineType::kFastPipeline,
                "the optimized pipeline is used");

  const SwvkPipelineCount Count = manager.getPipelineCount();
  checker.check(Count.numGraphicsPipelines
                  == 1U
                  && Count.numGraphicsLibraries
                  == 2U
                  && Count.numComputePipelines
                  == 1U,
                "counters");

  // Vertex input, fragment output, linked and optimized pipeline
  checker.check(fake::createdCount() == kTasks + 4U, "libraries of the shaders are used");
}

/// The layout for specialization data depends on how descriptors are bound
void checkSpecDataLayout(test::Checker& checker) {
  constexpr uint32t kSpecDataSize = kMaxNumSpecConstants * sizeof(uint32t);

  const auto        Create        = [&checker](Model model) -> const descriptor::SetLayout* {
    const Rc<SwvkDevice>        Device = fake::makeDevice({.model = model});
    const usize                 Before = descriptor::state().setLayouts.size();

    const SwvkPipelineManager   Manager(Device.ptr());
    const VkDescriptorSetLayout Layout = Manager.getSpecDataSetLayout();

    checker.check((Layout == VK_NULL_HANDLE)
                    == (model == Model::kHeap)
                    && descriptor::state().setLayouts.size()
                    == Before
                    + (model == Model::kHeap ? 0U : 1U),
                  "there is a layout unless there are descriptor heaps");
    return Layout != VK_NULL_HANDLE ? descriptor::state().setLayouts.back().get() : nullptr;
  };

  static_cast<void>(Create(Model::kHeap));

  const descriptor::SetLayout* pLegacy = Create(Model::kLegacy);
  checker.check(pLegacy->flags
                  == 0U
                  && pLegacy->bindings.size()
                  == 1U
                  && pLegacy->bindings.front().descriptorType
                  == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                  && pLegacy->bindings.front().descriptorCount
                  == 1U
                  && pLegacy->bindings.front().stageFlags
                  == VK_SHADER_STAGE_ALL_GRAPHICS
                  && pLegacy->destroyCalls
                  == 1,
                "uniform buffer in the legacy model");

  const descriptor::SetLayout* pBuffer = Create(Model::kBuffer);
  checker.check(pBuffer->flags
                  == VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT
                  && pBuffer->bindings.front().descriptorType
                  == VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK
                  && pBuffer->bindings.front().descriptorCount
                  == kSpecDataSize
                  && pBuffer->destroyCalls
                  == 1,
                "inline data with descriptor buffers");
}

void checkSpecDataFailure(test::Checker& checker) {
  const Rc<SwvkDevice> Device                  = fake::makeDevice();
  descriptor::state().failures.createSetLayout = 1;

  bool thrown                                  = false;

  try {
    const SwvkPipelineManager Manager(Device.ptr());
  } catch (const SwvkError&) {
    thrown = true;
  }

  checker.check(thrown, "the manager needs the layout");
}

/// Pipeline layouts get the global sampler set of the device
void checkLayoutGlobals(test::Checker& checker) {
  const Rc<SwvkDevice>  Device = fake::makeDevice();
  SwvkPipelineManager   manager(Device.ptr());

  SwvkPipelineLayoutKey key(SwvkPipelineLayoutType::kMerged,
                            SwvkPipelineLayoutFlag::kUsesSamplerHeap);
  key.addStages(VK_SHADER_STAGE_FRAGMENT_BIT);

  VkPipelineLayout Handle = manager.createPipelineLayout(key)->getPipelineLayout();
  const auto&      layout = descriptor::detail::objectOf<descriptor::PipelineLayout>(Handle);

  checker.check(!layout.setLayouts.empty()
                  && layout.setLayouts.front()
                  == Device->getSamplerDescriptorSet().layout,
                "sampler set of the device");
}

/// One worker takes the work in the order of its priority
void checkPriorities(test::Checker& checker) {
  constexpr uint64t    kTasks = 4U;

  const Rc<SwvkDevice> Device = fake::makeDevice({.config = "swvk.numCompilerThreads = 1"});
  SwvkPipelineManager  manager(Device.ptr());
  Gate                 gate;

  // The graphics pipeline, without any work for the workers
  const ShaderRef       First     = makeShader(VK_SHADER_STAGE_VERTEX_BIT);
  const ShaderRef       Low       = makeShader(VK_SHADER_STAGE_VERTEX_BIT);
  const ShaderRef       Normal    = makeShader(VK_SHADER_STAGE_FRAGMENT_BIT);
  const ShaderRef       High      = makeShader(VK_SHADER_STAGE_COMPUTE_BIT);
  SwvkGraphicsPipeline* pPipeline = manager.createGraphicsPipeline({.vs = Low, .fs = nullptr});

  Mutex                 mutex;
  dakt::vector<VkShaderStageFlagBits> order;

  fake::state().onCreate = [&](const fake::Record& record) -> void {
    gate.pass();
    const dakt::scoped_lock Lock(mutex);
    order.push_back(record.stages.front().first);
  };

  manager.registerShader(First);
  checker.check(gate.waitFor(1U), "the worker starts with the first task");

  manager.workers().compileGraphicsPipeline(
    pPipeline, makeState(VK_PRIMITIVE_TOPOLOGY_LINE_LIST), SwvkPipelinePriority::kLow);
  manager.registerShader(Normal);
  manager.requestCompileShader(High);
  manager.requestCompileShader(High);

  const SwvkPipelineWorkerStats Busy = manager.getWorkerStats();
  checker.check(Busy.tasksTotal == kTasks && Busy.tasksCompleted == 0U,
                "tasks are counted, and a shader is only requested once");

  gate.open();
  checker.check(waitForTasks(manager, kTasks), "all tasks are done");

  const dakt::scoped_lock Lock(mutex);
  // The pipeline of low priority can be linked, so that the worker does not compile it
  checker.check(order
                  == dakt::vector<VkShaderStageFlagBits>{VK_SHADER_STAGE_VERTEX_BIT,
                                                         VK_SHADER_STAGE_COMPUTE_BIT,
                                                         VK_SHADER_STAGE_FRAGMENT_BIT},
                "high priority comes first");
}

/// @brief Turns the files of the cache on, in a folder that goes away with the object
class CacheFolder {

  public:
    CacheFolder()
        : m_path(dakt::filesystem::current_path()
                 / str::format("pipemanager_test_", ::GetCurrentProcessId())) {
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

    /// @returns Whether there is a file with this extension. They are always complete.
    [[nodiscard]] auto has(dakt::string_view extension) const -> bool {
      dakt::error_code error;

      return dakt::ranges::any_of(
        dakt::filesystem::directory_iterator(m_path, error),
        [extension](const dakt::filesystem::directory_entry& entry) -> bool {
          return entry.path().extension().string() == extension;
        });
    }

    /// @returns Whether such a file appears in time
    [[nodiscard]] auto waitFor(dakt::string_view extension) const -> bool {
      const auto Deadline = dakt::chrono::steady_clock::now() + kTimeout;

      while (!has(extension)) {
        if (dakt::chrono::steady_clock::now() > Deadline) {
          return false;
        }

        ::Sleep(1U);
      }

      return true;
    }

  private:
    dakt::filesystem::path m_path;

    void                   clear() const {
      dakt::error_code error;
      dakt::filesystem::remove_all(m_path, error);
    }
};

auto makeNamedShader(VkShaderStageFlagBits stage, dakt::string name) -> ShaderRef {
  SwvkShaderMetadata metadata;
  metadata.stage = stage;
  metadata.flags = SwvkShaderFlag::kExportsPosition;
  return makeRc<fake::TestShader>(metadata, dakt::move(name));
}

/// @brief Wire frames cannot be linked, so that somebody has to compile the whole pipeline
auto makeWireState(VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
  -> SwvkGraphicsPipelineStateInfo {
  SwvkGraphicsPipelineStateInfo state = makeState(topology);
  state.rs                            = SwvkRsInfo(VK_TRUE,
                                                   VK_POLYGON_MODE_LINE,
                                                   0U,
                                                   VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
                                                   VK_FALSE,
                                                   VK_LINE_RASTERIZATION_MODE_DEFAULT);
  return state;
}

/// Bound shaders never wait for work that nobody has asked for, and there is less of that while a
/// world is drawn
void checkWorkerLimits(test::Checker& checker) {
  constexpr uint32t kThreads           = 8U;
  /// One of eight threads is kept free for bound shaders
  constexpr uint32t    kLoadingWorkers = 7U;
  constexpr uint32t    kDrawingWorkers = 2U;
  constexpr uint32t    kShaders        = 12U;
  constexpr uint64t    kWorldDraws     = 1000U;
  constexpr uint32t    kLightFrames    = 30U;

  const Rc<SwvkDevice> Device = fake::makeDevice({.config = "swvk.numCompilerThreads = 8"});

  // While the application is loading
  {
    SwvkPipelineManager   manager(Device.ptr());
    Gate                  gate;
    dakt::atomic<uint32t> started = {0U};

    fake::state().onCreate        = [&gate, &started](const fake::Record&) -> void {
      started += 1U;
      gate.pass();
    };

    for (uint32t i = 0U; i < kShaders; i++) {
      manager.registerShader(makeShader(VK_SHADER_STAGE_VERTEX_BIT));
    }

    checker.check(gate.waitFor(kLoadingWorkers), "nearly all threads work while loading");

    // All others are blocked, and the last one must not take their work
    manager.requestCompileShader(makeShader(VK_SHADER_STAGE_COMPUTE_BIT));
    checker.check(gate.waitFor(kThreads) && started == kThreads,
                  "a bound shader gets a thread of its own");

    gate.open();
    checker.check(waitForTasks(manager, kShaders + 1U), "all tasks are done");
    fake::state().onCreate = {};
  }

  // While a world is drawn
  {
    SwvkPipelineManager   manager(Device.ptr());
    Gate                  gate;
    dakt::atomic<uint32t> started = {0U};

    // Only the libraries of vertex shaders are blocked
    fake::state().onCreate        = [&gate, &started](const fake::Record& record) -> void {
      if (record.stages.front().first == VK_SHADER_STAGE_VERTEX_BIT) {
        started += 1U;
        gate.pass();
      }
    };

    // Each bound shader wakes up a thread, which could take the wrong work instead or afterwards
    const auto CompileBoundShaders = [&manager]() -> bool {
      constexpr uint32t kRounds = 200U;
      bool              done    = true;

      for (uint32t i = 0U; done && i < kRounds; i++) {
        const uint64t Before = manager.getWorkerStats().tasksCompleted;
        manager.requestCompileShader(makeShader(VK_SHADER_STAGE_COMPUTE_BIT));
        done = waitForTasks(manager, Before + 1U);
      }

      return done;
    };

    manager.notifyPresent(kWorldDraws);

    for (uint32t i = 0U; i < kShaders; i++) {
      manager.registerShader(makeShader(VK_SHADER_STAGE_VERTEX_BIT));
    }

    checker.check(gate.waitFor(kDrawingWorkers), "a few threads work while a world is drawn");
    checker.check(CompileBoundShaders(), "bound shaders are compiled meanwhile");
    checker.check(started == kDrawingWorkers, "no other thread takes the work");

    // One frame with few draws can be anything, but not many of them
    for (uint32t i = 1U; i < kLightFrames; i++) {
      manager.notifyPresent(0U);
    }

    checker.check(CompileBoundShaders() && started == kDrawingWorkers, "still a world");
    manager.notifyPresent(0U);
    checker.check(gate.waitFor(kLoadingWorkers), "nearly all work again in a loading screen");

    gate.open();
    checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
    fake::state().onCreate = {};
  }

  // Shaders that something was drawn with before are not held back
  {
    const CacheFolder Folder;
    Gate              gate;

    {
      SwvkPipelineManager manager(Device.ptr());
      dakt::string        text = "1\ns 0:1\n";

      for (uint32t i = 0U; i < kShaders; i++) {
        text += dakt::format("p vs.{} - 0\n", i);
      }

      manager.addKnownPipelines(text);
      manager.notifyPresent(kWorldDraws);
      fake::state().onCreate = [&gate](const fake::Record&) -> void { gate.pass(); };

      for (uint32t i = 0U; i < kShaders; i++) {
        manager.registerShader(makeNamedShader(VK_SHADER_STAGE_VERTEX_BIT, str::format("vs.", i)));
      }

      checker.check(gate.waitFor(kLoadingWorkers), "known shaders are compiled at full speed");
      gate.open();
      checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal),
                    "all tasks are done");
      fake::state().onCreate = {};
    }
  }
}

/// Drawing is not blocked by a worker that compiles a whole pipeline with the same shaders
void checkWholePipelineInFlight(test::Checker& checker) {
  const Rc<SwvkDevice>  Device = fake::makeDevice({.config = "swvk.numCompilerThreads = 1"});
  SwvkPipelineManager   manager(Device.ptr());
  Gate                  gate;

  const ShaderRef       Vs        = makeShader(VK_SHADER_STAGE_VERTEX_BIT);
  SwvkGraphicsPipeline* pPipeline = manager.createGraphicsPipeline({.vs = Vs, .fs = nullptr});

  fake::state().onCreate          = [&gate](const fake::Record& record) -> void {
    if (record.rasterization && record.rasterization->polygonMode == VK_POLYGON_MODE_LINE) {
      gate.pass();
    }
  };

  manager.workers().compileGraphicsPipeline(pPipeline, makeWireState(), SwvkPipelinePriority::kLow);
  checker.check(gate.waitFor(1U), "the worker is busy with a pipeline that cannot be linked");

  // This would never return if the worker held the lock
  checker.check(pPipeline->getPipelineHandle(makeState()).handle != VK_NULL_HANDLE,
                "another state of the same shaders is linked");

  gate.open();
  checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
  checker.check(pPipeline->getPipelineHandle(makeWireState()).type
                  == SwvkGraphicsPipelineType::kFastPipeline
                  && manager.stats().numDrawCompiles
                  == 0U,
                "the pipeline of the worker is used");
  fake::state().onCreate = {};
}

/// Stopping waits for the work that has started and drops the rest
void checkShutdown(test::Checker& checker) {
  constexpr uint32t    kShaders = 20U;

  const Rc<SwvkDevice> Device =
    fake::makeDevice({.config = "swvk.numCompilerThreads = 2;swvk.trackPipelineLifetime = True"});

  {
    SwvkPipelineManager   manager(Device.ptr());
    Gate                  gate;

    SwvkGraphicsPipeline* pPipeline =
      manager.createGraphicsPipeline({.vs = makeShader(VK_SHADER_STAGE_VERTEX_BIT), .fs = nullptr});

    fake::state().onCreate = [&gate](const fake::Record&) -> void { gate.pass(); };

    for (uint32t i = 0U; i < kShaders; i++) {
      manager.registerShader(makeShader(VK_SHADER_STAGE_VERTEX_BIT));
      manager.workers().compileGraphicsPipeline(pPipeline, makeState(), SwvkPipelinePriority::kLow);
    }

    checker.check(gate.waitFor(1U), "work has started");

    // Open the gate when the workers are already being stopped, or a little earlier
    Thread opener([&gate] -> void {
      constexpr DWORD kDelay = 20U;
      ::Sleep(kDelay);
      gate.open();
    });

    manager.stopWorkerThreads();
    opener.join();

    const SwvkPipelineWorkerStats Stopped = manager.getWorkerStats();
    checker.check(
      Stopped.tasksTotal == uint64t{2U} * kShaders && Stopped.tasksCompleted < Stopped.tasksTotal,
      "queued work is dropped");

    manager.stopWorkerThreads();
    checker.check(manager.getWorkerStats().tasksCompleted == Stopped.tasksCompleted,
                  "stopping again does nothing");

    // New work starts the threads again, and the dropped work does not come back
    fake::state().onCreate = {};
    manager.registerShader(makeShader(VK_SHADER_STAGE_VERTEX_BIT));
    checker.check(waitForTasks(manager, Stopped.tasksCompleted + 1U), "the workers start again");
    manager.stopWorkerThreads();
    checker.check(manager.getWorkerStats().tasksCompleted == Stopped.tasksCompleted + 1U,
                  "only new work is done");
  }

  checker.check(fake::liveCount() == 0U && !fake::wasDestroyedTwice(), "nothing is left");

  // Destroying the manager stops the threads as well
  {
    SwvkPipelineManager manager(Device.ptr());

    for (uint32t i = 0U; i < kShaders; i++) {
      const ShaderRef Vs = makeShader(VK_SHADER_STAGE_VERTEX_BIT);
      manager.registerShader(Vs);
      static_cast<void>(
        manager.createGraphicsPipeline({.vs = Vs, .fs = nullptr})->getPipelineHandle(makeState()));
    }
  }

  checker.check(fake::liveCount() == 0U && !fake::wasDestroyedTwice(),
                "nothing is left after destroying a busy manager");
}

/// @brief A shader that cannot be compiled
class BrokenShader final : public SwvkShader {

  public:
    [[nodiscard]] auto getLayout() -> SwvkPipelineLayoutBuilder override {
      return SwvkPipelineLayoutBuilder(VK_SHADER_STAGE_VERTEX_BIT);
    }

    [[nodiscard]] auto getShaderMetadata() -> SwvkShaderMetadata override {
      SwvkShaderMetadata result;
      result.stage = VK_SHADER_STAGE_VERTEX_BIT;
      return result;
    }

    void               compile() override { throw SwvkError("broken"); }

    [[nodiscard]] auto getCode(const SwvkShaderBindingMap* /*bindings*/,
                               const SwvkShaderLinkage* /*linkage*/) -> SpirvCodeBuffer override {
      return {};
    }

    void               dump(dakt::ostream& /*outputStream*/) override {}

    [[nodiscard]] auto debugName() -> dakt::string override { return "broken"; }
};

void checkWorkerErrors(test::Checker& checker) {
  const Rc<SwvkDevice> Device = fake::makeDevice({.config = "swvk.numCompilerThreads = 1"});
  SwvkPipelineManager  manager(Device.ptr());

  manager.registerShader(makeRc<BrokenShader>());
  manager.registerShader(makeShader(VK_SHADER_STAGE_VERTEX_BIT));

  checker.check(waitForTasks(manager, 2U) && fake::createdCount() == 1U,
                "the worker survives a shader that cannot be compiled");
}

/// Several threads ask for the same pipelines at once
void checkConcurrency(test::Checker& checker) {
  constexpr uint32t    kThreads    = 6U;
  constexpr uint32t    kShaders    = 10U;
  constexpr auto       kTopologies = dakt::to_array<VkPrimitiveTopology>({
   VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
   VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
   VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
  });

  const Rc<SwvkDevice> Device      = fake::makeDevice();

  {
    SwvkPipelineManager     manager(Device.ptr());
    dakt::vector<ShaderRef> shaders;

    while (shaders.size() < kShaders) {
      shaders.push_back(makeShader(VK_SHADER_STAGE_VERTEX_BIT));
      manager.registerShader(shaders.back());
    }

    dakt::atomic<uint32t> missing = {0U};
    dakt::vector<Thread>  threads;
    threads.reserve(kThreads);

    for (uint32t i = 0U; i < kThreads; i++) {
      threads.emplace_back([&manager, &shaders, &missing, kTopologies] -> void {
        for (const ShaderRef& shader : shaders) {
          SwvkGraphicsPipeline* pPipeline =
            manager.createGraphicsPipeline({.vs = shader, .fs = nullptr});

          for (const VkPrimitiveTopology Topology : kTopologies) {
            if (pPipeline->getPipelineHandle(makeState(Topology)).handle == VK_NULL_HANDLE) {
              missing += 1U;
            }
          }
        }
      });
    }

    for (Thread& thread : threads) {
      thread.join();
    }

    checker.check(missing == 0U, "every thread gets a pipeline");
    checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "workers are done");

    constexpr usize kStates = kShaders * kTopologies.size();
    checker.check(manager.getPipelineCount().numGraphicsPipelines == kStates,
                  "one variant for each state");
    // Per state one linked and one optimized pipeline, a library for each vertex shader and each
    // topology, the fragment output library and the one without a fragment shader
    checker.check(fake::createdCount() == (2U * kStates) + kShaders + kTopologies.size() + 2U,
                  "nothing is compiled twice");
  }

  checker.check(fake::liveCount() == 0U && !fake::wasDestroyedTwice(), "nothing is left");
}

/// A built-in shader, which is real code
void checkBuiltIn(test::Checker& checker) {
  const Rc<SwvkDevice> Device = fake::makeDevice();
  SwvkPipelineManager  manager(Device.ptr());

  const Rc<SwvkShader> Shader =
    makeRc<SwvkSpirvShader>(SwvkSpirvShaderCreateInfo{}, SpirvCodeBuffer(shaders::kPresentVert));

  manager.registerShader(Shader);
  checker.check(waitForTasks(manager, 1U), "library of a real module");
  checker.check(manager.createGraphicsPipeline({.vs = Shader, .fs = nullptr})
                    ->getPipelineHandle(makeState())
                    .handle
                  != VK_NULL_HANDLE,
                "pipeline of a real module");
}

/// @brief Remembers which threads have created pipelines with shaders
class CompileLog {

  public:
    void add(const fake::Record& record) {
      const dakt::scoped_lock Lock(m_mutex);

      if (!record.stages.empty()) {
        m_threads.push_back(this_thread::getId());
        m_whole.push_back(record.stages.size() > 1U);
      }
    }

    /// @returns Whether the calling thread has compiled something
    [[nodiscard]] auto hasThisThread() -> bool {
      const dakt::scoped_lock Lock(m_mutex);
      return dakt::ranges::find(m_threads, this_thread::getId()) != m_threads.end();
    }

    /// @returns For each pipeline whether it is a whole one, in order
    [[nodiscard]] auto wholePipelines() -> dakt::vector<bool> {
      const dakt::scoped_lock Lock(m_mutex);
      return m_whole;
    }

    [[nodiscard]] auto count() -> usize {
      const dakt::scoped_lock Lock(m_mutex);
      return m_threads.size();
    }

  private:
    Mutex                 m_mutex;
    dakt::vector<uint32t> m_threads;
    dakt::vector<bool>    m_whole;
};

/// A draw does not wait for the library that works with all constants, not even if a worker has
/// started with it
void checkSpecializedLibrary(test::Checker& checker) {
  constexpr uint32t  kConstantMask = 0b101U;
  constexpr uint32t  kValue        = 7U;

  SwvkShaderMetadata metadata;
  metadata.stage              = VK_SHADER_STAGE_FRAGMENT_BIT;
  metadata.specConstantMask   = kConstantMask;

  const Rc<SwvkDevice> Device = fake::makeDevice({.config = "swvk.numCompilerThreads = 1"});
  const ShaderRef      Vs     = makeShader(VK_SHADER_STAGE_VERTEX_BIT);
  const ShaderRef      Fs     = makeRc<fake::TestShader>(metadata);

  {
    SwvkPipelineManager manager(Device.ptr());
    Gate                gate;

    /// Libraries of the fragment shader by their constants, apart from the first one
    Mutex                             mutex;
    dakt::vector<fake::SpecConstants> specialized;

    fake::state().onCreate = [&](const fake::Record& record) -> void {
      if (record.stages.size()
          != 1U
          || record.stages.front().first
          != VK_SHADER_STAGE_FRAGMENT_BIT) {
        return;
      }

      if (record.stages.front().second.empty()) {
        gate.pass();
      } else {
        const dakt::scoped_lock Lock(mutex);
        specialized.push_back(record.stages.front().second);
      }
    };

    manager.registerShader(Vs);
    manager.registerShader(Fs);
    checker.check(gate.waitFor(1U), "a worker has started with the library for all constants");

    SwvkGraphicsPipelineStateInfo state = makeState();
    state.sc.specConstants[0U]          = kValue;
    // The shader does not use this one
    state.sc.specConstants[1U]          = kValue;

    SwvkGraphicsPipelineStateInfo other = makeState(VK_PRIMITIVE_TOPOLOGY_LINE_LIST);
    other.sc.specConstants[0U]          = kValue;

    SwvkGraphicsPipeline* pPipeline     = manager.createGraphicsPipeline({.vs = Vs, .fs = Fs});
    checker.check(pPipeline->getPipelineHandle(state).type
                    == SwvkGraphicsPipelineType::kBasePipeline
                    && manager.stats().numDrawWaits
                    == 1U,
                  "linked with a library for the constants of the state");
    checker.check(pPipeline->getPipelineHandle(other).type
                    == SwvkGraphicsPipelineType::kBasePipeline
                    && manager.stats().numDrawWaits
                    == 1U,
                  "a state with the same constants does not wait");

    other.sc.specConstants[2U] = kValue;
    checker.check(pPipeline->getPipelineHandle(other).type
                    == SwvkGraphicsPipelineType::kBasePipeline
                    && manager.stats().numDrawWaits
                    == 2U,
                  "other constants need another library");

    {
      const dakt::scoped_lock Lock(mutex);
      checker.check(specialized
                      == dakt::vector<fake::SpecConstants>{{{0U, kValue}},
                                                           {{0U, kValue}, {2U, kValue}}},
                    "the libraries have the constants that the shader uses");
    }

    checker.check(manager.stats().numDrawCompiles == 0U, "this thread compiles nothing");

    gate.open();
    checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");

    // Any constants work now
    other.sc.specConstants[2U] = 1U;
    checker.check(pPipeline->getPipelineHandle(other).handle
                    != VK_NULL_HANDLE
                    && manager.stats().numDrawWaits
                    == 2U,
                  "the library for all constants is used once it is finished");

    checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
    fake::state().onCreate = {};
  }

  checker.check(fake::liveCount() == 0U && !fake::wasDestroyedTwice(), "nothing is left");
}

/// A thread that draws never compiles a library, whether the workers have started with it or not
void checkDrawingThread(test::Checker& checker) {
  constexpr uint32t    kBusy  = 4U;

  const Rc<SwvkDevice> Device = fake::makeDevice({.config = "swvk.numCompilerThreads = 1"});
  SwvkPipelineManager  manager(Device.ptr());
  Gate                 gate;
  CompileLog           log;
  dakt::atomic<bool>   block = {true};

  // The only worker is busy, and has more to do. Whoever does the urgent work is not blocked.
  fake::state().onCreate     = [&](const fake::Record& record) -> void {
    log.add(record);

    if (block.exchange(false)) {
      gate.pass();
    }
  };

  for (uint32t i = 0U; i < kBusy; i++) {
    manager.registerShader(makeShader(VK_SHADER_STAGE_VERTEX_BIT));
  }

  checker.check(gate.waitFor(1U), "the worker is busy");

  const ShaderRef Vs = makeShader(VK_SHADER_STAGE_VERTEX_BIT);
  const ShaderRef Fs = makeShader(VK_SHADER_STAGE_FRAGMENT_BIT);
  manager.registerShader(Vs);
  manager.registerShader(Fs);

  // Converting the shaders would count as another wait
  static_cast<void>(Vs->metadata());
  static_cast<void>(Fs->metadata());

  SwvkGraphicsPipeline*            pPipeline = manager.createGraphicsPipeline({.vs = Vs, .fs = Fs});
  const SwvkGraphicsPipelineHandle Handle    = pPipeline->getPipelineHandle(makeState());

  checker.check(
    Handle.handle != VK_NULL_HANDLE && Handle.type == SwvkGraphicsPipelineType::kBasePipeline,
    "the pipeline is linked while the worker is busy");
  checker.check(!log.hasThisThread() && log.count() == 3U, "this thread compiles nothing");
  checker.check(manager.stats().numDrawWaits == 1U && manager.stats().numDrawCompiles == 0U,
                "the wait is counted");

  gate.open();
  checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
  checker.check(pPipeline->getPipelineHandle(makeState(VK_PRIMITIVE_TOPOLOGY_LINE_LIST)).handle
                  != VK_NULL_HANDLE
                  && manager.stats().numDrawWaits
                  == 1U
                  && !log.hasThisThread(),
                "other states do not wait");
  checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
  fake::state().onCreate        = {};

  // Nobody waits forever for a library that cannot be compiled
  const Rc<SwvkShader>  Broken  = makeRc<BrokenShader>();
  SwvkGraphicsPipeline* pBroken = manager.createGraphicsPipeline({.vs = Broken, .fs = nullptr});
  bool                  thrown  = false;

  try {
    static_cast<void>(pBroken->getPipelineHandle(makeState()));
  } catch (const SwvkError&) {
    thrown = true;
  }

  checker.check(thrown, "the error of the shader arrives");
}

/// @returns Priority of a thread as Windows counts it
auto getPriority(uint32t threadId) -> int {
  HANDLE    hThread   = ::OpenThread(THREAD_QUERY_INFORMATION, FALSE, threadId);
  const int iPriority = hThread != nullptr ? ::GetThreadPriority(hThread) : THREAD_PRIORITY_IDLE;
  ::CloseHandle(hThread);
  return iPriority;
}

/// Workers have a low priority, except while a drawing thread waits for them
void checkRaisedPriority(test::Checker& checker) {
  const Rc<SwvkDevice>  Device = fake::makeDevice({.config = "swvk.numCompilerThreads = 1"});
  SwvkPipelineManager   manager(Device.ptr());
  Gate                  gate;
  dakt::atomic<uint32t> worker = {0U};

  fake::state().onCreate       = [&](const fake::Record&) -> void {
    if (worker.load() == 0U) {
      worker.store(this_thread::getId());
      gate.pass();
    }
  };

  const ShaderRef Vs = makeShader(VK_SHADER_STAGE_VERTEX_BIT);
  manager.registerShader(Vs);
  checker.check(gate.waitFor(1U) && getPriority(worker) == THREAD_PRIORITY_LOWEST,
                "the worker compiles with a low priority");

  Thread     drawing([&]() -> void {
    static_cast<void>(
      manager.createGraphicsPipeline({.vs = Vs, .fs = nullptr})->getPipelineHandle(makeState()));
  });

  const auto Deadline = dakt::chrono::steady_clock::now() + kTimeout;

  while (
    getPriority(worker) != THREAD_PRIORITY_NORMAL && dakt::chrono::steady_clock::now() < Deadline) {
    ::Sleep(1U);
  }

  checker.check(getPriority(worker) == THREAD_PRIORITY_NORMAL, "it is raised by who waits");

  gate.open();
  drawing.join();
  checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");

  // Between two tasks it uses locks that other threads need
  checker.check(getPriority(worker) == THREAD_PRIORITY_NORMAL, "it is normal while it is idle");
  fake::state().onCreate = {};
}

/// The pipelines of one session are compiled at the start of the next one
void checkKnownPipelines(test::Checker& checker) {
  constexpr auto    kTopologies = dakt::to_array<VkPrimitiveTopology>({
   VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
  });

  const CacheFolder Folder;

  // Draws with two states, and returns how many pipelines that has created on this thread
  const auto Draw =
    [&](SwvkPipelineManager& manager, const ShaderRef& vs, const ShaderRef& fs) -> uint32t {
    SwvkGraphicsPipeline* pPipeline = manager.createGraphicsPipeline({.vs = vs, .fs = fs});
    uint32t               linked    = 0U;

    for (const VkPrimitiveTopology Topology : kTopologies) {
      const SwvkGraphicsPipelineHandle Handle = pPipeline->getPipelineHandle(makeState(Topology));
      linked += Handle.type == SwvkGraphicsPipelineType::kBasePipeline ? 1U : 0U;
      checker.check(Handle.handle != VK_NULL_HANDLE, "pipeline");
    }

    return linked;
  };

  {
    const Rc<SwvkDevice> Device = fake::makeDevice();
    SwvkPipelineManager  manager(Device.ptr());
    const ShaderRef      Vs = makeNamedShader(VK_SHADER_STAGE_VERTEX_BIT, "vs.1");
    const ShaderRef      Fs = makeNamedShader(VK_SHADER_STAGE_FRAGMENT_BIT, "fs.1");
    manager.registerShader(Vs);
    manager.registerShader(Fs);

    // No optimized pipeline can be finished until everything is drawn
    Gate gate;
    fake::state().onCreate = [&gate](const fake::Record& record) -> void {
      if (record.stages.size() > 1U) {
        gate.pass();
      }
    };

    checker.check(Draw(manager, Vs, Fs) == kTopologies.size(), "the first session links");
    gate.open();
    checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
    fake::state().onCreate = {};

    checker.check(manager.stats().numPrebuiltUsed == 0U, "nothing is known yet");
    checker.check(fake::state().cachesCreated != 0U && fake::state().cacheUses != 0U,
                  "the pipeline cache is used");
  }

  const Rc<SwvkDevice> Device = fake::makeDevice({.config = "swvk.numCompilerThreads = 1"});
  SwvkPipelineManager  manager(Device.ptr());
  Gate                 gate;
  CompileLog           log;
  dakt::atomic<bool>   block = {true};

  fake::state().onCreate     = [&](const fake::Record& record) -> void {
    if (block.exchange(false)) {
      gate.pass();
    } else {
      log.add(record);
    }
  };

  const ShaderRef Vs = makeNamedShader(VK_SHADER_STAGE_VERTEX_BIT, "vs.1");
  const ShaderRef Fs = makeNamedShader(VK_SHADER_STAGE_FRAGMENT_BIT, "fs.1");

  // The first one keeps the worker busy until everything is registered
  manager.registerShader(makeNamedShader(VK_SHADER_STAGE_VERTEX_BIT, "other.0"));
  checker.check(gate.waitFor(1U), "the worker is busy");
  manager.registerShader(makeNamedShader(VK_SHADER_STAGE_VERTEX_BIT, "other.1"));
  manager.registerShader(Vs);
  manager.registerShader(Fs);

  checker.check(manager.getWorkerStats().tasksTotal == 4U + kTopologies.size(),
                "known pipelines are queued with the last of their shaders");

  gate.open();
  checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
  checker.check(log.wholePipelines() == dakt::vector<bool>{true, true, false, false, false},
                "known pipelines come before libraries");

  const usize Created = fake::createdCount();
  checker.check(Draw(manager, Vs, Fs) == 0U, "the second session does not link");
  checker.check(fake::createdCount()
                  == Created
                  && manager.stats().numDrawWaits
                  == 0U
                  && manager.stats().numPrebuiltPipelines
                  == kTopologies.size()
                  && manager.stats().numPrebuiltUsed
                  == kTopologies.size(),
                "nothing is created while drawing");
  fake::state().onCreate = {};
}

/// If multisampled targets really have one sample, no pipeline is compiled for more
void checkSingleSampled(test::Checker& checker) {
  constexpr uint32t kAllSamples = 0xFFFFU;

  /// @brief What is known, and how many pipelines are compiled for one sample and for four
  struct Session {
      bool    isSingle = false;
      uint32t single   = 0U;
      uint32t four     = 0U;
  };

  // The same state with both numbers of samples, and another one only with four
  auto single = makeState();
  auto four   = makeState();
  auto lines  = makeState(VK_PRIMITIVE_TOPOLOGY_LINE_LIST);
  single.ms   = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, kAllSamples, VK_FALSE);
  four.ms     = SwvkMsInfo(VK_SAMPLE_COUNT_4_BIT, kAllSamples, VK_FALSE);
  lines.ms    = four.ms;

  const CacheFolder    Folder;
  const Rc<SwvkDevice> Device   = fake::makeDevice();
  const auto           Register = [](SwvkPipelineManager& manager) -> SwvkGraphicsPipeline* {
    const ShaderRef Vs = makeNamedShader(VK_SHADER_STAGE_VERTEX_BIT, "vs.1");
    const ShaderRef Fs = makeNamedShader(VK_SHADER_STAGE_FRAGMENT_BIT, "fs.1");
    manager.registerShader(Vs);
    manager.registerShader(Fs);
    return manager.createGraphicsPipeline({.vs = Vs, .fs = Fs});
  };

  {
    SwvkPipelineManager   manager(Device.ptr());
    SwvkGraphicsPipeline* pPipeline = Register(manager);

    for (const auto& state : {single, four, lines}) {
      checker.check(pPipeline->getPipelineHandle(state).handle != VK_NULL_HANDLE, "a draw");
    }

    checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
  }

  // The one in the middle does not change the file for the last one
  for (const Session& session : {
        Session{.isSingle = false, .single = 1U, .four = 2U},
        Session{ .isSingle = true, .single = 2U, .four = 0U},
        Session{.isSingle = false, .single = 1U, .four = 2U}
  }) {
    SwvkPipelineManager   manager(Device.ptr());
    dakt::atomic<uint32t> singleCount = {0U};
    dakt::atomic<uint32t> fourCount   = {0U};

    fake::state().onCreate            = [&](const fake::Record& record) -> void {
      if (record.stages.size() > 1U && record.multisample) {
        (record.multisample->rasterizationSamples == VK_SAMPLE_COUNT_1_BIT ? singleCount
                                                                           : fourCount) += 1U;
      }
    };

    manager.setSingleSampled(session.isSingle);
    static_cast<void>(Register(manager));
    checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
    fake::state().onCreate = {};

    checker.check(singleCount == session.single && fourCount == session.four,
                  "pipelines for each number of samples");
    checker.check(manager.stats().numPrebuiltPipelines == session.single + session.four,
                  "nothing is compiled twice");
  }
}

/// Drawing with other states goes on while a known pipeline is compiled
void checkKnownPipelineInFlight(test::Checker& checker) {
  const CacheFolder    Folder;
  const Rc<SwvkDevice> Device = fake::makeDevice({.config = "swvk.numCompilerThreads = 1"});

  {
    SwvkPipelineManager manager(Device.ptr());
    Gate                gate;
    dakt::atomic<bool>  isWhole = {false};

    fake::state().onCreate      = [&](const fake::Record& record) -> void {
      if (record.stages.size() > 1U && !isWhole.exchange(true)) {
        gate.pass();
      }
    };

    const auto State =
      dakt::bit_cast<dakt::array<uint32t, sizeof(SwvkGraphicsPipelineStateInfo) / sizeof(uint32t)>>(
        makeState());
    dakt::string text = "1\ns";

    for (usize i = 0U; i < State.size(); i++) {
      if (State[i] != 0U) {
        text += dakt::format(" {}:{:x}", i, State[i]);
      }
    }

    manager.addKnownPipelines("damaged");
    manager.addKnownPipelines(text + "\np vs.1 fs.1 0\n");

    const ShaderRef Vs = makeNamedShader(VK_SHADER_STAGE_VERTEX_BIT, "vs.1");
    const ShaderRef Fs = makeNamedShader(VK_SHADER_STAGE_FRAGMENT_BIT, "fs.1");
    manager.registerShader(Vs);
    manager.registerShader(Fs);
    checker.check(gate.waitFor(1U), "a pipeline that nobody has drawn with is compiled");

    SwvkGraphicsPipeline* pPipeline = manager.createGraphicsPipeline({.vs = Vs, .fs = Fs});
    checker.check(pPipeline->getPipelineHandle(makeState(VK_PRIMITIVE_TOPOLOGY_LINE_LIST)).handle
                    != VK_NULL_HANDLE,
                  "another state of the same shaders");
    checker.check(pPipeline->getPipelineHandle(makeState()).type
                    == SwvkGraphicsPipelineType::kBasePipeline,
                  "the same state is linked");

    gate.open();
    checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
    checker.check(pPipeline->getPipelineHandle(makeState()).type
                    == SwvkGraphicsPipelineType::kFastPipeline,
                  "the optimized pipeline takes over");
    fake::state().onCreate = {};
  }

  checker.check(fake::liveCount() == 0U && !fake::wasDestroyedTwice(), "nothing is left");
}

void setCacheData(usize size) {
  const dakt::scoped_lock Lock(fake::state().mutex);
  fake::state().cacheData.assign(size, dakt::byte{1U});
}

/// The cache of the driver is written while there is still work to do, and nobody waits for that
void checkStoreWhileBusy(test::Checker& checker) {
  constexpr usize      kSize = 1000U;

  const CacheFolder    Folder;
  const Rc<SwvkDevice> Device = fake::makeDevice({.config = "swvk.numCompilerThreads = 2"});
  SwvkPipelineManager  manager(Device.ptr());
  Gate                 busy;
  Gate                 fetch;
  CompileLog           log;
  dakt::atomic<bool>   isForeign  = {true};
  const uint32t        MainThread = this_thread::getId();

  // One worker never finishes its task
  fake::state().onCreate          = [&](const fake::Record& record) -> void {
    log.add(record);

    if (record.stages.size() == 1U && record.stages.front().first == VK_SHADER_STAGE_COMPUTE_BIT) {
      busy.pass();
    }
  };

  fake::state().onFetchCache = [&]() -> void {
    isForeign = isForeign && this_thread::getId() != MainThread && !log.hasThisThread();
    fetch.pass();
  };

  setCacheData(kSize);
  manager.registerShader(makeShader(VK_SHADER_STAGE_COMPUTE_BIT));
  checker.check(busy.waitFor(1U), "one worker is busy");

  for (uint32t i = 0U; i < SwvkDriverCacheSchedule::kBatchSize; i++) {
    manager.registerShader(makeShader(VK_SHADER_STAGE_VERTEX_BIT));
  }

  checker.check(fetch.waitFor(1U), "the cache is fetched before all work is done");

  // Anything that waits for the store would never return
  const ShaderRef Vs = makeNamedShader(VK_SHADER_STAGE_VERTEX_BIT, "vs.1");
  manager.registerShader(Vs);
  checker.check(
    manager.createGraphicsPipeline({.vs = Vs, .fs = nullptr})->getPipelineHandle(makeState()).handle
      != VK_NULL_HANDLE,
    "shaders are created and something is drawn meanwhile");
  checker.check(isForeign && !Folder.has(".driver"), "a thread of its own does it");

  fetch.open();
  checker.check(Folder.waitFor(".driver"), "the file is written");

  const SwvkPipelineWorkerStats Stats = manager.getWorkerStats();
  checker.check(Stats.tasksCompleted < Stats.tasksTotal, "the worker is still busy");

  busy.open();
  checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
}

/// @brief Checks which libraries exist after they were compiled in advance
/// @param config Options of the device
/// @param hasCache Whether there is a pipeline cache to create them from again
/// @param areKept Whether they are to stay
void checkUnusedLibraries(test::Checker& checker, const char* config, bool hasCache, bool areKept) {
  constexpr uint32t                 kPairs     = 5U;
  constexpr uint32t                 kLibraries = 2U * kPairs;

  const dakt::optional<CacheFolder> Folder =
    hasCache ? dakt::optional<CacheFolder>(dakt::in_place) : dakt::nullopt;
  const Rc<SwvkDevice>                      Device = fake::makeDevice({.config = config});
  SwvkPipelineManager                       manager(Device.ptr());
  dakt::vector<SwvkGraphicsPipelineShaders> pairs;

  for (uint32t i = 0U; i < kPairs; i++) {
    pairs.push_back({.vs = makeShader(VK_SHADER_STAGE_VERTEX_BIT),
                     .fs = makeShader(VK_SHADER_STAGE_FRAGMENT_BIT)});
    manager.registerShader(pairs.back().vs);
    manager.registerShader(pairs.back().fs);
  }

  checker.check(waitForTasks(manager, kLibraries), "all libraries are compiled");
  checker.check(
    fake::createdCount() == kLibraries && manager.stats().numGraphicsLibraries == kLibraries,
    "once each");
  checker.check(fake::liveCount() == (areKept ? kLibraries : 0U), "libraries that nothing uses");

  // Something is drawn with one pair, in two states
  dakt::atomic<uint32t> created = {0U};
  fake::state().onCreate        = [&](const fake::Record& record) -> void {
    constexpr VkGraphicsPipelineLibraryFlagsEXT kShaderParts =
      VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT
      | VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;
    created += (record.libraryFlags & kShaderParts) != 0U ? 1U : 0U;
  };

  SwvkGraphicsPipeline* pPipeline = manager.createGraphicsPipeline(pairs.front());
  checker.check(pPipeline->getPipelineHandle(makeState()).handle
                  != VK_NULL_HANDLE
                  && pPipeline->getPipelineHandle(makeState(VK_PRIMITIVE_TOPOLOGY_LINE_LIST)).handle
                  != VK_NULL_HANDLE,
                "linked");
  checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
  checker.check(created == (areKept ? 0U : 2U), "both libraries are created again once, and stay");
  checker.check(
    manager.stats().numDrawWaits == 0U && manager.stats().numGraphicsLibraries == kLibraries,
    "that is neither a wait nor another library");
  fake::state().onCreate = {};
}

void checkUnusedLibraries(test::Checker& checker) {
  checkUnusedLibraries(checker, "", true, false);
  checker.check(fake::liveCount() == 0U && !fake::wasDestroyedTwice(), "nothing is left");
  fake::reset();

  checkUnusedLibraries(checker, "swvk.keepUnusedLibraries = True", true, true);
  fake::reset();

  // The driver would have to compile them again
  checkUnusedLibraries(checker, "", false, true);
  fake::reset();
}

/// Whoever quits before the workers are idle for the first time loses nothing
void checkQuitEarly(test::Checker& checker) {
  constexpr usize      kSize = 1000U;

  const CacheFolder    Folder;
  const Rc<SwvkDevice> Device = fake::makeDevice();
  bool                 isIdle = false;

  {
    SwvkPipelineStore store(Device.ptr(), [&isIdle]() -> void { isIdle = true; });
  }

  checker.check(!Folder.has(".driver") && !Folder.has(".pipelines"), "nothing to write");

  {
    SwvkPipelineStore store(Device.ptr(), [&isIdle]() -> void { isIdle = true; });
    setCacheData(kSize);
    store.notifyCompiled();
    store.addUse({.vs = makeNamedShader(VK_SHADER_STAGE_VERTEX_BIT, "vs.1"), .fs = nullptr},
                 makeState());
  }

  checker.check(Folder.has(".driver") && Folder.has(".pipelines") && !isIdle,
                "a single pipeline is stored at the end");
}

/// The player changes the graphics options: the game resets the device and goes on with the same
/// shaders, but other constants, sample counts and formats
void checkSettingsChange(test::Checker& checker) {
  constexpr uint32t                           kConstant = 7U;

  const CacheFolder                           Folder;

  dakt::vector<SwvkGraphicsPipelineStateInfo> before = {makeState()};
  dakt::vector<SwvkGraphicsPipelineStateInfo> after;

  // Without anti-aliasing at first
  before.back().rt = SwvkRtInfo(dakt::array{VK_FORMAT_B8G8R8A8_UNORM}, VK_FORMAT_D32_SFLOAT, 0U);

  after.push_back(before.back());
  after.back().ms = SwvkMsInfo(VK_SAMPLE_COUNT_4_BIT, 1U, VK_FALSE);
  after.push_back(before.back());
  after.back().rt =
    SwvkRtInfo(dakt::array{VK_FORMAT_R16G16B16A16_SFLOAT}, VK_FORMAT_D32_SFLOAT_S8_UINT, 0U);
  after.push_back(before.back());
  after.back().sc.specConstants[0U] = kConstant;

  SwvkShaderMetadata metadata;
  metadata.stage            = VK_SHADER_STAGE_FRAGMENT_BIT;
  metadata.specConstantMask = 1U;

  const ShaderRef Vs        = makeNamedShader(VK_SHADER_STAGE_VERTEX_BIT, "vs.1");
  const ShaderRef Fs        = makeRc<fake::TestShader>(metadata, dakt::string("fs.1"));

  const auto      Draw      = [&](SwvkPipelineManager& manager, const auto& states) -> void {
    SwvkGraphicsPipeline* pPipeline = manager.createGraphicsPipeline({.vs = Vs, .fs = Fs});

    for (const SwvkGraphicsPipelineStateInfo& state : states) {
      checker.check(pPipeline->getPipelineHandle(state).handle != VK_NULL_HANDLE, "pipeline");
    }
  };

  {
    const Rc<SwvkDevice> Device = fake::makeDevice({.targetFormats = true});
    SwvkPipelineManager  manager(Device.ptr());
    manager.registerShader(Vs);
    manager.registerShader(Fs);

    // The file exists already when the options change
    Draw(manager, before);
    checker.check(Folder.waitFor(".pipelines"), "the first pipeline is stored");
    Draw(manager, after);
    checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");
  }

  const Rc<SwvkDevice> Device = fake::makeDevice({.targetFormats = true});
  SwvkPipelineManager  manager(Device.ptr());
  manager.registerShader(Vs);
  manager.registerShader(Fs);
  checker.check(waitForTasks(manager, manager.getWorkerStats().tasksTotal), "all tasks are done");

  const usize Created = fake::createdCount();
  const auto  Count   = static_cast<uint32t>(before.size() + after.size());
  checker.check(manager.stats().numPrebuiltPipelines == Count, "all variants are compiled early");
  Draw(manager, after);
  Draw(manager, before);
  checker.check(fake::createdCount()
                  == Created
                  && manager.stats().numPrebuiltUsed
                  == Count
                  && manager.stats().numDrawWaits
                  == 0U,
                "the next session draws with both settings without creating anything");
}

/// Known pipelines of shaders that an update of the game has removed cost nothing
void checkRemovedShaders(test::Checker& checker) {
  const CacheFolder    Folder;
  const Rc<SwvkDevice> Device = fake::makeDevice();
  SwvkPipelineManager  manager(Device.ptr());

  manager.addKnownPipelines("1\ns 0:1\np vs.old fs.1 0\np vs.1 fs.old 0\np vs.old fs.old 0\n");
  manager.registerShader(makeNamedShader(VK_SHADER_STAGE_VERTEX_BIT, "vs.1"));
  manager.registerShader(makeNamedShader(VK_SHADER_STAGE_FRAGMENT_BIT, "fs.1"));
  checker.check(waitForTasks(manager, 2U)
                  && manager.getWorkerStats().tasksTotal
                  == 2U
                  && fake::createdCount()
                  == 2U
                  && manager.stats().numPrebuiltPipelines
                  == 0U,
                "only the libraries of the shaders that exist are compiled");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  // Most workers have the lowest priority, and get next to no processor time while other programs
  // keep all processors busy. In this class, that is the priority of an ordinary thread.
  ::SetPriorityClass(::GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);

  checkCaches(checker);
  checkCounters(checker);
  checkSpecDataLayout(checker);
  checkSpecDataFailure(checker);
  checkLayoutGlobals(checker);
  checkPriorities(checker);
  checkWorkerLimits(checker);
  checkWholePipelineInFlight(checker);
  checkShutdown(checker);
  checkWorkerErrors(checker);
  checkConcurrency(checker);
  checkBuiltIn(checker);
  checkDrawingThread(checker);
  checkSpecializedLibrary(checker);
  checkRaisedPriority(checker);
  checkKnownPipelines(checker);
  checkSingleSampled(checker);
  checkKnownPipelineInFlight(checker);
  checkStoreWhileBusy(checker);
  checkUnusedLibraries(checker);
  checkQuitEarly(checker);
  checkSettingsChange(checker);
  checkRemovedShaders(checker);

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
