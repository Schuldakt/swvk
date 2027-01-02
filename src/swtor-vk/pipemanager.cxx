/// @file pipemanager.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Owns all pipelines, pipeline libraries and layouts, and compiles them in the background
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <format>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <string_view>
#include <utility>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/compute.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/pipeline_store.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/shader.hxx>
#include <util/bit.hxx>
#include <util/env.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for the error message)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Largest number of threads that is picked automatically
constexpr uint32t kMaxAutomaticWorkers   = 64U;

/// Number of threads that only do urgent work
constexpr uint32t kUrgentWorkers         = 2U;

/// Share of the threads that is kept free for bound shaders while the application is loading: 1/8
constexpr uint32t kReservedShare         = 8U;

/// Share of the threads that do work that may never be needed while a world is drawn: 1/4. That
/// is every second core if each has two hardware threads. The other half is what the threads of
/// the game, this library and the driver need. Beyond that, frames take up to 1.7 times as long.
constexpr uint32t kDrawingShare          = 4U;

/// Number of draws from which on a frame shows a world. Loading screens and menus have fewer.
constexpr uint64t kMinWorldDraws         = 500U;

/// The application is loading after this many frames without a world
constexpr uint32t kMinLightFrames        = 30U;

/// Shorter waits of a drawing thread are not worth a line in the log
constexpr auto kMinLoggedWait            = dakt::chrono::milliseconds(5);

/// Statistics are written to the log after this many tasks, once the workers are idle
constexpr uint64t kMinLoggedTasks        = 100U;

constexpr double  kMillisecondsPerSecond = 1000.0;

/// @param time Time in microseconds
auto toMilliseconds(uint64t time) noexcept -> double {
  constexpr double kMicrosecondsPerMillisecond = 1000.0;
  return static_cast<double>(time) / kMicrosecondsPerMillisecond;
}

/// @returns Microseconds since a point in time
auto getElapsed(dakt::chrono::steady_clock::time_point start) noexcept -> uint64t {
  const auto Elapsed = dakt::chrono::steady_clock::now() - start;
  return static_cast<uint64t>(
    dakt::chrono::duration_cast<dakt::chrono::microseconds>(Elapsed).count());
}

/// @brief Makes sure that the metadata of all shaders is known
void convertShaders(const SwvkGraphicsPipelineShaders& shaders) {
  static_cast<void>(shaders.vs->metadata());

  if (shaders.fs != nullptr) {
    static_cast<void>(shaders.fs->metadata());
  }
}

} // namespace

SwvkPipelineWorkers::SwvkPipelineWorkers(SwvkDevice* device, SwvkPipelineManager* manager)
    : m_device(device)
    , m_manager(manager) {
}

SwvkPipelineWorkers::~SwvkPipelineWorkers() {
  try {
    stopWorkers();
  } catch (...) {
    // A thread that cannot be joined would still use this object
    dakt::terminate();
  }
}

void SwvkPipelineWorkers::addLibrary(SwvkShaderPipelineLibrary* library, bool isUsed) {
  const dakt::scoped_lock Lock(m_lock);

  if (m_libraries.add(library, isUsed)) {
    addTaskLocked(SwvkPipelinePriority::kNormal);
  }
}

void SwvkPipelineWorkers::requestLibrary(SwvkShaderPipelineLibrary* library,
                                         SwvkPipelinePriority       priority) {
  const dakt::scoped_lock Lock(m_lock);

  m_libraries.markUsed(library);

  // It is the same task, so do not count it twice
  if (m_libraries.remove(library)) {
    m_tasks_total -= 1U;
  }

  pushLocked({.graphicsState    = {},
              .pipelineLibrary  = library,
              .graphicsPipeline = nullptr,
              .priority         = priority});
}

void SwvkPipelineWorkers::compileGraphicsPipeline(SwvkGraphicsPipeline*                pipeline,
                                                  const SwvkGraphicsPipelineStateInfo& state,
                                                  SwvkPipelinePriority                 priority) {
  // Released when the work is done
  pipeline->acquirePipeline();

  const dakt::scoped_lock Lock(m_lock);
  pushLocked({.graphicsState    = state,
              .pipelineLibrary  = nullptr,
              .graphicsPipeline = pipeline,
              .priority         = priority});
}

void SwvkPipelineWorkers::compileKnownPipelines(usize count) {
  const dakt::scoped_lock Lock(m_lock);

  for (; count != 0U; count--) {
    pushLocked({.graphicsState    = {},
                .pipelineLibrary  = nullptr,
                .graphicsPipeline = nullptr,
                .priority         = SwvkPipelinePriority::kKnown});
  }
}

void SwvkPipelineWorkers::setDrawing(bool isDrawing) {
  const dakt::scoped_lock Lock(m_lock);

  if (dakt::exchange(m_is_drawing, isDrawing) && !isDrawing) {
    m_cond.notifyAll();
  }
}

void SwvkPipelineWorkers::stopWorkers() {
  {
    const dakt::scoped_lock Lock(m_lock);

    if (!m_workers_running) {
      return;
    }

    m_workers_running = false;
    m_urgent_cond.notifyAll();
    m_cond.notifyAll();
  }

  for (Thread& worker : m_workers) {
    worker.join();
  }

  m_workers.clear();

  // Nothing else takes work out of the queues now
  for (dakt::queue<PipelineEntry>& queue : m_queues) {
    while (!queue.empty()) {
      if (queue.front().graphicsPipeline != nullptr) {
        queue.front().graphicsPipeline->releasePipeline();
      }

      queue.pop();
    }
  }

  m_libraries.clear();
}

void SwvkPipelineWorkers::pushLocked(const PipelineEntry& entry) {
  m_queues[static_cast<usize>(entry.priority)].push(entry);
  addTaskLocked(entry.priority);
}

void SwvkPipelineWorkers::addTaskLocked(SwvkPipelinePriority priority) {
  startWorkersLocked();
  m_tasks_total += 1U;

  // If all threads are busy, one of them takes the work when it is done with its own
  (priority == SwvkPipelinePriority::kUrgent ? m_urgent_cond : m_cond).notifyOne();
}

auto SwvkPipelineWorkers::getWorkerCount() const noexcept -> uint32t {
  const int32t Configured = m_device->config().numCompilerThreads;

  // Extremely high core counts are not tested, and parallelism may be limited past a certain point
  return Configured > 0 ? static_cast<uint32t>(Configured)
                        : dakt::clamp(Thread::hardwareConcurrency(), 1U, kMaxAutomaticWorkers);
}

auto SwvkPipelineWorkers::getUnaskedLimitLocked(SwvkPipelinePriority priority) const noexcept
  -> uint32t {
  const uint32t Count = getWorkerCount();
  const bool bLikely  = priority
                        == SwvkPipelinePriority::kKnown
                        || (priority == SwvkPipelinePriority::kNormal && m_libraries.isNextUsed());

  return m_is_drawing && !bLikely ? dakt::max(Count / kDrawingShare, 1U)
                                  : Count - (Count / kReservedShare);
}

void SwvkPipelineWorkers::startWorkersLocked() {
  if (dakt::exchange(m_workers_running, true)) {
    return;
  }

  const uint32t Count = getWorkerCount();
  m_workers.reserve(usize{Count} + kUrgentWorkers);

  for (uint32t i = 0U; i < kUrgentWorkers; i++) {
    m_workers.emplace_back([this] -> void { runWorker(true); });
  }

  for (uint32t i = 0U; i < Count; i++) {
    m_workers.emplace_back([this] -> void { runWorker(false); });
  }

  Logger::info(str::format("SWVK: Using ", Count, " compiler threads"));
}

void SwvkPipelineWorkers::runWorker(bool isUrgent) {
  env::setThreadName(isUrgent ? "swvk-shader-u" : "swvk-shader");

  if (!isUrgent) {
    this_thread::setBackground();
  }

  ConditionVariable& cond = isUrgent ? m_urgent_cond : m_cond;

  while (true) {
    PipelineEntry entry;

    {
      dakt::unique_lock lock(m_lock);

      // Skip pending work when stopping, exiting early is more important in this case
      cond.wait(lock, [this, isUrgent, &entry] -> bool {
        return !m_workers_running || takeWorkLocked(isUrgent, entry);
      });

      if (!m_workers_running) {
        return;
      }
    }

    const auto Start = dakt::chrono::steady_clock::now();
    processEntry(entry);
    m_manager->stats().workerTime += getElapsed(Start);

    m_manager->notifyCompiled();

    // This thread looks for the next piece of work itself, so there is nobody to notify
    if (isUnasked(entry.priority)) {
      const dakt::scoped_lock Lock(m_lock);
      m_unasked_count -= 1U;
    }

    // Exactly one of the threads that finish at the same time sees the last task
    if (m_tasks_completed.fetch_add(1U) + 1U == m_tasks_total.load()) {
      m_manager->notifyIdle();
    }
  }
}

auto SwvkPipelineWorkers::takeWorkLocked(bool isUrgent, PipelineEntry& entry) -> bool {
  for (usize i = 0U; i < m_queues.size(); i++) {
    const auto Priority = static_cast<SwvkPipelinePriority>(i);

    // The other threads would do urgent work with a low priority
    if (isUrgent != (Priority == SwvkPipelinePriority::kUrgent)) {
      continue;
    }

    if (isUnasked(Priority) && m_unasked_count >= getUnaskedLimitLocked(Priority)) {
      return false;
    }

    dakt::queue<PipelineEntry>& queue = m_queues[i];

    if (Priority == SwvkPipelinePriority::kNormal && !m_libraries.empty()) {
      entry = {.graphicsState    = {},
               .pipelineLibrary  = m_libraries.take(),
               .graphicsPipeline = nullptr,
               .priority         = Priority};
    } else if (!queue.empty()) {
      entry = queue.front();
      queue.pop();
    } else {
      continue;
    }

    m_unasked_count += isUnasked(Priority) ? 1U : 0U;
    return true;
  }

  return false;
}

void SwvkPipelineWorkers::processEntry(const PipelineEntry& entry) {
  // An exception would end the thread, and all others with it once they run into the same problem
  try {
    if (entry.pipelineLibrary != nullptr) {
      entry.pipelineLibrary->compilePipeline();
    } else if (entry.graphicsPipeline == nullptr) {
      m_manager->compileNextKnownPipeline();
    } else {
      entry.graphicsPipeline->compilePipeline(entry.graphicsState);
    }
  } catch (const dakt::exception& e) {
    Logger::error(str::format("SwvkPipelineWorkers: Failed to compile pipeline: ", e.what()));
  }

  if (entry.graphicsPipeline != nullptr) {
    entry.graphicsPipeline->releasePipeline();
  }
}

SwvkPipelineManager::SwvkPipelineManager(SwvkDevice* device)
    : m_device(device)
    , m_workers(device, this) {
  Logger::info(
    str::format("Graphics pipeline libraries ",
                m_device->canUseGraphicsPipelineLibrary() ? "supported" : "not supported"));

  if (!m_device->canUseDescriptorHeap()) {
    m_spec_layout = createSpecDataSetLayout();
  }

  if (SwvkPipelineStore::isEnabled()) {
    m_store = dakt::make_unique<SwvkPipelineStore>(m_device, [this]() -> void { logStats(); });
  }
}

SwvkPipelineManager::~SwvkPipelineManager() {
  // The workers use the pipelines, which are destroyed before them
  try {
    m_workers.stopWorkers();

    // Its thread uses the statistics
    m_store.reset();
  } catch (...) {
    dakt::terminate();
  }

  const auto& vkd = m_device->vkd();
  vkd->vkDestroyDescriptorSetLayout(vkd->device(), m_spec_layout, nullptr);
}

auto SwvkPipelineManager::createComputePipeline(const SwvkComputePipelineShaders& shaders)
  -> SwvkComputePipeline* {
  if (shaders.cs == nullptr) {
    return nullptr;
  }

  const dakt::scoped_lock Lock(m_pipeline_mutex);

  if (const auto Entry = m_compute_pipelines.find(shaders); Entry != m_compute_pipelines.end()) {
    return &Entry->second;
  }

  SwvkShaderPipelineLibrary* pLibrary = getShaderLibraryLocked(shaders.cs);

  return &m_compute_pipelines.try_emplace(shaders, m_device, this, &m_stats, shaders, pLibrary)
            .first->second;
}

auto SwvkPipelineManager::createGraphicsPipeline(const SwvkGraphicsPipelineShaders& shaders)
  -> SwvkGraphicsPipeline* {
  if (shaders.vs == nullptr) {
    return nullptr;
  }

  {
    const dakt::scoped_lock Lock(m_pipeline_mutex);

    if (const auto Entry = m_graphics_pipelines.find(shaders);
        Entry != m_graphics_pipelines.end()) {
      return &Entry->second;
    }
  }

  // The new pipeline needs the metadata of the shaders. Converting them takes long, so do not let
  // everybody else wait for it.
  const bool bConverted =
    shaders.vs->hasMetadata() && (shaders.fs == nullptr || shaders.fs->hasMetadata());

  if (!bConverted) {
    // The workers have done this before they come here, so this thread draws
    const auto Start = dakt::chrono::steady_clock::now();
    convertShaders(shaders);
    addDrawWait(Start,
                "the conversion of",
                str::format("[",
                            shaders.vs->debugName(),
                            "] [",
                            shaders.fs != nullptr ? shaders.fs->debugName() : dakt::string(),
                            "]"));
  }

  const dakt::scoped_lock Lock(m_pipeline_mutex);

  // Do not dispatch new libraries to a worker thread since they should be compiled on demand anyway
  SwvkShaderPipelineLibrary* pVsLibrary = getShaderLibraryLocked(shaders.vs);
  SwvkShaderPipelineLibrary* pFsLibrary = getShaderLibraryLocked(shaders.fs);

  return &m_graphics_pipelines.try_emplace(shaders, m_device, this, shaders, pVsLibrary, pFsLibrary)
            .first->second;
}

auto SwvkPipelineManager::createShaderPipelineLibrary(const SwvkShaderPipelineLibraryKey& key)
  -> SwvkShaderPipelineLibrary* {
  const dakt::scoped_lock Lock(m_pipeline_mutex);
  return getShaderLibraryLocked(key);
}

auto SwvkPipelineManager::createVertexInputLibrary(
  const SwvkGraphicsPipelineVertexInputState& state) -> SwvkGraphicsPipelineVertexInputLibrary* {
  const dakt::scoped_lock Lock(m_pipeline_mutex);
  return &m_vertex_input_libraries.try_emplace(state, m_device, state).first->second;
}

auto SwvkPipelineManager::createFragmentOutputLibrary(
  const SwvkGraphicsPipelineFragmentOutputState& state)
  -> SwvkGraphicsPipelineFragmentOutputLibrary* {
  const dakt::scoped_lock Lock(m_pipeline_mutex);
  return &m_fragment_output_libraries.try_emplace(state, m_device, state).first->second;
}

auto SwvkPipelineManager::createDescriptorSetLayout(const SwvkDescriptorSetLayoutKey& key)
  -> const SwvkDescriptorSetLayout* {
  const dakt::scoped_lock Lock(m_layout_mutex);
  return &m_descriptor_set_layouts.try_emplace(key, m_device, key).first->second;
}

auto SwvkPipelineManager::createPipelineLayout(const SwvkPipelineLayoutKey& key)
  -> const SwvkPipelineLayout* {
  const dakt::scoped_lock Lock(m_layout_mutex);
  return &m_pipeline_layouts.try_emplace(key, m_device, key, getLayoutGlobals()).first->second;
}

void SwvkPipelineManager::registerShader(const Rc<SwvkShader>& shader) {
  SwvkShaderPipelineLibraryKey key;
  key.addShader(shader);

  if (m_store != nullptr) {
    m_workers.compileKnownPipelines(m_store->addShader(shader));
  }

  m_workers.addLibrary(createShaderPipelineLibrary(key),
                       m_store != nullptr && m_store->usesShader(*shader));
}

void SwvkPipelineManager::addKnownPipelines(dakt::string_view text) {
  if (m_store != nullptr) {
    m_store->addSeed(text);
  }
}

void SwvkPipelineManager::setSingleSampled(bool isSingleSampled) {
  if (m_store != nullptr) {
    m_workers.compileKnownPipelines(m_store->setSingleSampled(isSingleSampled));
  }
}

void SwvkPipelineManager::compileNextKnownPipeline() {
  const auto Pipeline = m_store->takeNext();

  if (!Pipeline) {
    return;
  }

  convertShaders(Pipeline->shaders);

  SwvkGraphicsPipeline* pPipeline = createGraphicsPipeline(Pipeline->shaders);
  pPipeline->acquirePipeline();

  try {
    pPipeline->prebuildPipeline(Pipeline->state);
  } catch (...) {
    pPipeline->releasePipeline();
    throw;
  }

  pPipeline->releasePipeline();
}

auto SwvkPipelineManager::createSpecializedLibrary(const Rc<SwvkShader>&    shader,
                                                   const SwvkSpecConstants& constants)
  -> SwvkShaderPipelineLibrary* {
  // The other constants would only make different keys for the same code
  SwvkSpecConstants used = {};

  for (const uint32t Id :
       bit::BitMask(shader->metadata().specConstantMask & kUserSpecConstantMask)) {
    used[Id] = constants[Id];
  }

  SwvkShaderPipelineLibraryKey key;
  key.addShader(shader);
  key.setSpecConstants(used);
  return createShaderPipelineLibrary(key);
}

void SwvkPipelineManager::waitForLibraries(SwvkShaderPipelineLibrary* vs,
                                           SwvkShaderPipelineLibrary* fs,
                                           SwvkShaderPipelineLibrary* specialized) {
  const auto IsFinished = [](const SwvkShaderPipelineLibrary* library) -> bool {
    return library != nullptr && library->isFinished();
  };

  const auto Request = [this](SwvkShaderPipelineLibrary* library) -> void {
    if (library == nullptr || library->isFinished()) {
      return;
    }

    library->hurry();

    if (!library->isStarted()) {
      m_workers.requestLibrary(library, SwvkPipelinePriority::kUrgent);
    }
  };

  Request(vs);
  Request(specialized);

  if (specialized == nullptr || fs->isStarted()) {
    Request(fs);
  }

  while (true) {
    // Before looking at the results, so that none is missed
    const uint32t Progress = m_stats.progress.load();

    if (vs->isFinished() && (fs == nullptr || IsFinished(fs) || IsFinished(specialized))) {
      return;
    }

    m_stats.progress.wait(Progress);
  }
}

void SwvkPipelineManager::notifyPresent(uint64t drawCount) {
  if (drawCount >= kMinWorldDraws) {
    m_light_frames = 0U;
    m_workers.setDrawing(true);
  } else if (++m_light_frames == kMinLightFrames) {
    m_workers.setDrawing(false);
  }
}

void SwvkPipelineManager::addUse(const SwvkGraphicsPipelineShaders&   shaders,
                                 const SwvkGraphicsPipelineStateInfo& state,
                                 bool                                 isPrebuilt) {
  if (isPrebuilt) {
    m_stats.numPrebuiltUsed += 1U;
  }

  if (m_store != nullptr) {
    m_store->addUse(shaders, state);
  }
}

void SwvkPipelineManager::addDrawWait(dakt::chrono::steady_clock::time_point start,
                                      dakt::string_view                      reason,
                                      dakt::string_view                      name) {
  const uint64t Elapsed  = getElapsed(start);

  m_stats.numDrawWaits  += 1U;
  m_stats.drawWaitTime  += Elapsed;

  if (SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics(); pDiagnostics != nullptr)
    [[unlikely]] {
    const int64t Time = dakt::chrono::nanoseconds(dakt::chrono::microseconds(Elapsed)).count();
    pDiagnostics->addEvent(SwvkFrameEvent::kPipelineWait,
                           SwvkFrameLog::now() - Time,
                           0U,
                           dakt::format("{} {}", reason, name));
  }

  if (dakt::chrono::microseconds(Elapsed) >= kMinLoggedWait) {
    Logger::info(dakt::format("Frame {}: drawing waited {:.1f} ms for {}: {}",
                              m_device->getCurrentFrameId(),
                              toMilliseconds(Elapsed),
                              reason,
                              name));
  }
}

void SwvkPipelineManager::notifyCompiled() {
  if (m_store != nullptr) {
    m_store->notifyCompiled();
  }
}

void SwvkPipelineManager::notifyIdle() {
  if (m_store != nullptr) {
    m_store->notifyIdle();
  }
}

void SwvkPipelineManager::logStats() {
  const uint64t Tasks = m_workers.getStats().tasksTotal;

  if (Tasks < m_logged_tasks + kMinLoggedTasks) {
    return;
  }

  m_logged_tasks = Tasks;

  Logger::info(dakt::format(
    "Pipelines: {} libraries, {} variants, {} of {} known ones used, {:.1f} s of worker time. "
    "Drawing waited {} times, {:.1f} ms, and compiled {}.",
    m_stats.numGraphicsLibraries.load(),
    m_stats.numGraphicsPipelines.load(),
    m_stats.numPrebuiltUsed.load(),
    m_stats.numPrebuiltPipelines.load(),
    toMilliseconds(m_stats.workerTime.load()) / kMillisecondsPerSecond,
    m_stats.numDrawWaits.load(),
    toMilliseconds(m_stats.drawWaitTime.load()),
    m_stats.numDrawCompiles.load()));
}

void SwvkPipelineManager::requestCompileShader(const Rc<SwvkShader>& shader) {
  // Notify immediately so that this only gets called once, even if compilation does not start
  // immediately
  if (!shader->notifyCompile()) {
    return;
  }

  // Dispatch high-priority compile job
  SwvkShaderPipelineLibraryKey key;
  key.addShader(shader);

  m_workers.requestLibrary(createShaderPipelineLibrary(key), SwvkPipelinePriority::kHigh);
}

auto SwvkPipelineManager::getPipelineCount() const noexcept -> SwvkPipelineCount {
  return {
   .numGraphicsPipelines = m_stats.numGraphicsPipelines.load(),
   .numGraphicsLibraries = m_stats.numGraphicsLibraries.load(),
   .numComputePipelines  = m_stats.numComputePipelines.load(),
  };
}

auto SwvkPipelineManager::getShaderLibraryLocked(const SwvkShaderPipelineLibraryKey& key)
  -> SwvkShaderPipelineLibrary* {
  return &m_shader_libraries.try_emplace(key, m_device, this, &m_stats, key).first->second;
}

auto SwvkPipelineManager::getShaderLibraryLocked(const Rc<SwvkShader>& shader)
  -> SwvkShaderPipelineLibrary* {
  SwvkShaderPipelineLibraryKey key;

  if (shader != nullptr) {
    key.addShader(shader);
  }

  return getShaderLibraryLocked(key);
}

auto SwvkPipelineManager::getLayoutGlobals() const -> SwvkPipelineLayoutGlobals {
  // The sampler pool belongs to the device and exists before the first layout is created
  return {
   .samplerSetLayout        = m_device->getSamplerDescriptorSet().layout,
   .specDataSetLayout       = m_spec_layout,
   .samplerHeapReservedSize = m_device->getSamplerDescriptorHeap().reservedSize,
  };
}

auto SwvkPipelineManager::createSpecDataSetLayout() const -> VkDescriptorSetLayout {
  const bool                   bInline = m_device->canUseDescriptorBuffer();

  VkDescriptorSetLayoutBinding binding = {};
  binding.stageFlags                   = VK_SHADER_STAGE_ALL_GRAPHICS;
  binding.descriptorType =
    bInline ? VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  // The size in bytes for inline data
  binding.descriptorCount = bInline ? static_cast<uint32t>(sizeof(SwvkScInfo)) : 1U;

  auto info               = vk::makeStruct<VkDescriptorSetLayoutCreateInfo>(
    VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
  info.bindingCount = 1U;
  info.pBindings    = &binding;

  if (bInline) {
    info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
  }

  const auto&           vkd    = m_device->vkd();

  VkDescriptorSetLayout Layout = VK_NULL_HANDLE;
  const VkResult Result = vkd->vkCreateDescriptorSetLayout(vkd->device(), &info, nullptr, &Layout);

  if (Result != VK_SUCCESS) {
    throw SwvkError(str::format("SWVK: Failed to create spec data fallback layout: ", Result));
  }

  return Layout;
}

DAKTLIB_END_NAMESPACE_SWVK
