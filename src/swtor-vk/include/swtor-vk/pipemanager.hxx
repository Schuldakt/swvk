/// @file pipemanager.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Owns all pipelines, pipeline libraries and layouts, and compiles them in the background
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_PIPEMANAGER_HXX
#define SWVK_SWTOR_VK_PIPEMANAGER_HXX

#include <core/config>

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <queue>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/compute.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/library_queue.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/pipeline_store.hxx>
#include <swtor-vk/shader.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;
class SwvkPipelineManager;

/// @brief Pipeline count
///
/// Stores number of graphics and compute pipelines, individually.
struct SwvkPipelineCount {
    uint32t numGraphicsPipelines = 0U;
    uint32t numGraphicsLibraries = 0U;
    uint32t numComputePipelines  = 0U;
};

/// @brief Numbers of background compiler tasks
struct SwvkPipelineWorkerStats {
    uint64t tasksCompleted = 0U;
    uint64t tasksTotal     = 0U;
};

/// @brief Pipeline priority
enum class SwvkPipelinePriority : uint8t {
  kUrgent = 0U, ///< A drawing thread waits for it
  kHigh   = 1U, ///< The shader is bound, so it is likely to be needed at once
  kKnown  = 2U, ///< A pipeline that was drawn with in an earlier session
  kNormal = 3U, ///< The library of any other shader, see @ref SwvkLibraryQueue for their order
  kLow    = 4U, ///< The optimized version of a pipeline that can be drawn with already
};

/// @brief Pipeline manager worker threads
///
/// Spawns worker threads to compile shader pipeline libraries and optimized pipelines
/// asynchronously. The threads are started when there is work for the first time.
///
/// Two threads only do urgent work, with normal priority. The others compile with the lowest
/// priority, but that does not keep them from slowing down a game: they share the processor cores
/// with its threads. So only a few of them do work that may never be needed while a world is drawn,
/// and nearly all of them otherwise, when the game is loading. What earlier sessions have drawn
/// with is always compiled at full speed: that is not much, and drawing would wait for it.
class SwvkPipelineWorkers {

  public:
    /// @param device The device
    /// @param manager Compiles the known pipelines. Must outlive this object.
    SwvkPipelineWorkers(SwvkDevice* device, SwvkPipelineManager* manager);

    ~SwvkPipelineWorkers();

    SwvkPipelineWorkers(const SwvkPipelineWorkers&)                    = delete;
    SwvkPipelineWorkers(SwvkPipelineWorkers&&)                         = delete;
    auto operator=(const SwvkPipelineWorkers&) -> SwvkPipelineWorkers& = delete;
    auto operator=(SwvkPipelineWorkers&&) -> SwvkPipelineWorkers&      = delete;

    /// @brief Queries worker statistics
    /// @returns Worker statistics, which may be immediately out of date
    [[nodiscard]] auto getStats() const noexcept -> SwvkPipelineWorkerStats {
      return {.tasksCompleted = m_tasks_completed.load(), .tasksTotal = m_tasks_total.load()};
    }

    /// @brief Compiles the library of a new shader when there is time
    /// @param library The pipeline library. Must exist until the workers are stopped.
    /// @param isUsed Whether something was drawn with the shader in an earlier session
    void addLibrary(SwvkShaderPipelineLibrary* library, bool isUsed);

    /// @brief Compiles a library that somebody has asked for
    /// @param library The pipeline library. Must exist until the workers are stopped.
    /// @param priority @c kUrgent or @c kHigh
    void requestLibrary(SwvkShaderPipelineLibrary* library, SwvkPipelinePriority priority);

    /// @brief Compiles an optimized graphics pipeline
    /// @param pipeline Graphics pipeline. Must exist until the workers are stopped.
    /// @param state Pipeline state
    /// @param priority Pipeline priority
    void compileGraphicsPipeline(SwvkGraphicsPipeline*                pipeline,
                                 const SwvkGraphicsPipelineStateInfo& state,
                                 SwvkPipelinePriority                 priority);

    /// @brief Compiles known pipelines
    ///
    /// Asynchronously calls @ref SwvkPipelineManager::compileNextKnownPipeline.
    /// @param count How many times
    void compileKnownPipelines(usize count);

    /// @brief Sets whether the processor is needed for something else
    /// @param isDrawing Whether a world is drawn. It is not at first.
    void setDrawing(bool isDrawing);

    /// @brief Stops all worker threads
    ///
    /// Stops threads and waits for their current work to complete. Queued work will be discarded.
    /// New work starts the threads again.
    void stopWorkers();

  private:
    static constexpr usize kPriorityCount = 5U;

    /// At most one of the pointers is set. If none is, the next known pipeline gets compiled.
    struct PipelineEntry {
        SwvkGraphicsPipelineStateInfo graphicsState;
        SwvkShaderPipelineLibrary*    pipelineLibrary  = nullptr;
        SwvkGraphicsPipeline*         graphicsPipeline = nullptr;
        SwvkPipelinePriority          priority         = SwvkPipelinePriority::kNormal;
    };

    SwvkDevice*           m_device          = nullptr;
    SwvkPipelineManager*  m_manager         = nullptr;

    dakt::atomic<uint64t> m_tasks_total     = {0U};
    dakt::atomic<uint64t> m_tasks_completed = {0U};

    Mutex                 m_lock;
    /// For the threads that only do urgent work
    ConditionVariable m_urgent_cond;
    /// For all others
    ConditionVariable m_cond;

    /// Nothing is in the queue of normal priority, since @ref m_libraries takes its place
    dakt::array<dakt::queue<PipelineEntry>, kPriorityCount> m_queues;
    SwvkLibraryQueue                                        m_libraries;

    bool                                                    m_is_drawing = false;
    /// Number of threads that do work that nobody has asked for
    uint32t              m_unasked_count                                 = 0U;

    bool                 m_workers_running                               = false;
    dakt::vector<Thread> m_workers;

    /// @returns Whether nobody has asked for work of a priority
    [[nodiscard]] static constexpr auto isUnasked(SwvkPipelinePriority priority) noexcept -> bool {
      return priority > SwvkPipelinePriority::kHigh;
    }

    /// @returns How many threads may do work that nobody has asked for, for the next piece of it
    ///          with this priority
    [[nodiscard]] auto getUnaskedLimitLocked(SwvkPipelinePriority priority) const noexcept
      -> uint32t;

    /// @returns Number of threads that do not only do urgent work
    [[nodiscard]] auto getWorkerCount() const noexcept -> uint32t;

    void               startWorkersLocked();

    void               runWorker(bool isUrgent);

    /// @brief Takes the next piece of work out of the queues
    /// @param isUrgent Whether to look for urgent work only
    /// @param entry Set to the work
    /// @returns @c false if there is none for this thread
    [[nodiscard]] auto takeWorkLocked(bool isUrgent, PipelineEntry& entry) -> bool;

    void               pushLocked(const PipelineEntry& entry);

    /// @brief Counts a new piece of work, and wakes up a thread for it
    void addTaskLocked(SwvkPipelinePriority priority);

    /// @brief Compiles one pipeline, and logs errors
    void processEntry(const PipelineEntry& entry);
};

/// @brief Pipeline manager
///
/// Creates and stores graphics pipelines and compute pipelines for each combination of shaders
/// that is used within the application. This is necessary because the concept of shader pipeline
/// objects is not exposed to the client API. Everything it returns lives as long as it does.
class SwvkPipelineManager : public SwvkPipelineLayoutFactory {

  public:
    explicit SwvkPipelineManager(SwvkDevice* device);

    virtual ~SwvkPipelineManager();

    SwvkPipelineManager(const SwvkPipelineManager&)                    = delete;
    SwvkPipelineManager(SwvkPipelineManager&&)                         = delete;
    auto operator=(const SwvkPipelineManager&) -> SwvkPipelineManager& = delete;
    auto operator=(SwvkPipelineManager&&) -> SwvkPipelineManager&      = delete;

    /// @brief Retrieves a compute pipeline object
    ///
    /// If a pipeline for the given shader stage object already exists, it will be returned.
    /// Otherwise, a new pipeline will be created.
    /// @param shaders Shaders for the pipeline
    /// @returns Compute pipeline object, null if there is no shader
    [[nodiscard]] auto createComputePipeline(const SwvkComputePipelineShaders& shaders)
      -> SwvkComputePipeline*;

    /// @brief Retrieves a graphics pipeline object
    ///
    /// If a pipeline for the given shader stage objects already exists, it will be returned.
    /// Otherwise, a new pipeline will be created.
    /// @param shaders Shaders for the pipeline
    /// @returns Graphics pipeline object, null if there is no vertex shader
    [[nodiscard]] auto createGraphicsPipeline(const SwvkGraphicsPipelineShaders& shaders)
      -> SwvkGraphicsPipeline*;

    /// @brief Creates a pipeline library with a given set of shaders
    ///
    /// If a pipeline library already exists, it will be returned. Otherwise, a new pipeline
    /// library will be created.
    /// @param key Shader set
    /// @returns Pipeline library object
    [[nodiscard]] auto createShaderPipelineLibrary(const SwvkShaderPipelineLibraryKey& key)
      -> SwvkShaderPipelineLibrary*;

    /// @brief Retrieves a vertex input pipeline library
    /// @param state Vertex input state, as constructed from the pipeline state and not a copy
    /// @returns Pipeline library object
    /// @throws SwvkError if the library cannot be created
    [[nodiscard]] auto createVertexInputLibrary(const SwvkGraphicsPipelineVertexInputState& state)
      -> SwvkGraphicsPipelineVertexInputLibrary*;

    /// @brief Retrieves a fragment output pipeline library
    /// @param state Fragment output state, as constructed from the pipeline state and not a copy
    /// @returns Pipeline library object
    /// @throws SwvkError if the library cannot be created
    [[nodiscard]] auto
    createFragmentOutputLibrary(const SwvkGraphicsPipelineFragmentOutputState& state)
      -> SwvkGraphicsPipelineFragmentOutputLibrary*;

    [[nodiscard]] auto createDescriptorSetLayout(const SwvkDescriptorSetLayoutKey& key)
      -> const SwvkDescriptorSetLayout* override;

    [[nodiscard]] auto createPipelineLayout(const SwvkPipelineLayoutKey& key)
      -> const SwvkPipelineLayout* override;

    [[nodiscard]] auto getDriverCache() const noexcept -> VkPipelineCache override {
      return m_store != nullptr ? m_store->driverCache() : VK_NULL_HANDLE;
    }

    /// @brief Registers a shader
    ///
    /// Starts compiling the pipeline library of the shader asynchronously.
    /// @param shader Newly created shader
    void registerShader(const Rc<SwvkShader>& shader);

    /// @brief Adds pipelines that the application is known to use
    ///
    /// They get compiled as soon as their shaders are registered. Does nothing if the caches on the
    /// disk are turned off.
    /// @param text See @ref SwvkPipelineDatabase::parseText
    void addKnownPipelines(dakt::string_view text);

    /// @brief Sets whether multisampled targets really have one sample
    ///
    /// Known pipelines are compiled for one sample then, see
    /// @ref SwvkPipelineDatabase::setSingleSampled. Can be changed at any time.
    void setSingleSampled(bool isSingleSampled);

    /// @brief Compiles the most important one of the known pipelines whose shaders are registered
    ///
    /// For the workers.
    void compileNextKnownPipeline();

    /// @brief Retrieves the library of a fragment shader for certain specialization constants
    /// @param shader The shader
    /// @param constants Values of the constants. Those that the shader does not use do not matter.
    /// @returns Pipeline library object. Nobody compiles it unless it is asked for.
    [[nodiscard]] auto createSpecializedLibrary(const Rc<SwvkShader>&    shader,
                                                const SwvkSpecConstants& constants)
      -> SwvkShaderPipelineLibrary*;

    /// @brief Waits until the libraries of the shaders of a pipeline are compiled
    ///
    /// The workers compile them with the highest priority, all at the same time. For threads that
    /// draw, which do not compile shaders themselves. Must not be called while the workers are
    /// being stopped, since they drop their work then.
    /// @param vs Library of the vertex shader
    /// @param fs Library of the fragment shader, may be null
    /// @param specialized Another library of the fragment shader, see
    ///        @ref createSpecializedLibrary. One of the two is enough. If this is null, @p fs is
    ///        compiled with the highest priority, and otherwise only sped up if it has started.
    void waitForLibraries(SwvkShaderPipelineLibrary* vs,
                          SwvkShaderPipelineLibrary* fs,
                          SwvkShaderPipelineLibrary* specialized);

    /// @brief Notes that a frame was presented
    ///
    /// Decides whether the application is loading or draws a world, see @ref SwvkPipelineWorkers.
    /// Must not be called by several threads at the same time.
    /// @param drawCount Number of draws in the frame
    void notifyPresent(uint64t drawCount);

    /// @brief Notes that a pipeline is drawn with for the first time in this session
    /// @param shaders Shaders of the pipeline
    /// @param state State of the pipeline
    /// @param isPrebuilt Whether it was compiled before that
    void addUse(const SwvkGraphicsPipelineShaders&   shaders,
                const SwvkGraphicsPipelineStateInfo& state,
                bool                                 isPrebuilt);

    /// @brief Notes that a drawing thread had to wait for a pipeline, and writes long waits to the
    ///        log
    /// @param start When the wait began
    /// @param reason What had to be done
    /// @param name Name of the pipeline
    void addDrawWait(dakt::chrono::steady_clock::time_point start,
                     dakt::string_view                      reason,
                     dakt::string_view                      name);

    /// @brief Notes that a worker has finished a task
    void notifyCompiled();

    /// @brief Notes that the workers have nothing left to do
    void notifyIdle();

    /// @brief Prioritizes compilation of a given shader
    ///
    /// Adds the pipeline library for the given shader to the high-priority queue of the background
    /// workers to make sure it gets compiled quickly. Does nothing if compilation has started.
    /// @param shader The shader
    void requestCompileShader(const Rc<SwvkShader>& shader);

    /// @brief Retrieves total pipeline count
    /// @returns Number of compute/graphics pipelines
    [[nodiscard]] auto getPipelineCount() const noexcept -> SwvkPipelineCount;

    /// @brief Checks whether async compiler is busy
    /// @returns Numbers of tasks. Some are not completed while shaders are being compiled.
    [[nodiscard]] auto getWorkerStats() const noexcept -> SwvkPipelineWorkerStats {
      return m_workers.getStats();
    }

    /// @brief Queries descriptor layout for spec data UBO
    /// @returns Descriptor set layout with an inline UBO or, in the legacy model, a uniform
    ///          buffer. Null with descriptor heaps.
    [[nodiscard]] auto getSpecDataSetLayout() const noexcept -> VkDescriptorSetLayout {
      return m_spec_layout;
    }

    /// @brief Stops async compiler threads
    void stopWorkerThreads() { m_workers.stopWorkers(); }

    /// @brief Accesses the worker threads. For the pipelines.
    [[nodiscard]] auto workers() noexcept -> SwvkPipelineWorkers& { return m_workers; }

    /// @brief Accesses the pipeline counters. For the pipelines.
    [[nodiscard]] auto stats() noexcept -> SwvkPipelineStats& { return m_stats; }

  private:
    template <typename Key, typename Value>
    using ObjectMap              = dakt::unordered_map<Key, Value, SwvkHash, SwvkEq>;

    SwvkDevice*         m_device = nullptr;
    SwvkPipelineWorkers m_workers;
    SwvkPipelineStats   m_stats;

    /// Null if nothing may be stored
    dakt::unique_ptr<SwvkPipelineStore> m_store;
    /// Number of finished tasks when the statistics were written to the log
    uint64t m_logged_tasks               = 0U;

    /// Number of frames in a row that do not look like a world
    uint32t               m_light_frames = 0U;

    VkDescriptorSetLayout m_spec_layout  = VK_NULL_HANDLE;

    // Destroyed last to first: pipelines use libraries, which use pipeline layouts, which use set
    // layouts
    Mutex                                                          m_layout_mutex;
    ObjectMap<SwvkDescriptorSetLayoutKey, SwvkDescriptorSetLayout> m_descriptor_set_layouts;
    ObjectMap<SwvkPipelineLayoutKey, SwvkPipelineLayout>           m_pipeline_layouts;

    Mutex                                                          m_pipeline_mutex;
    ObjectMap<SwvkGraphicsPipelineVertexInputState, SwvkGraphicsPipelineVertexInputLibrary>
      m_vertex_input_libraries;
    ObjectMap<SwvkGraphicsPipelineFragmentOutputState, SwvkGraphicsPipelineFragmentOutputLibrary>
                                                                       m_fragment_output_libraries;
    ObjectMap<SwvkShaderPipelineLibraryKey, SwvkShaderPipelineLibrary> m_shader_libraries;
    ObjectMap<SwvkComputePipelineShaders, SwvkComputePipeline>         m_compute_pipelines;
    ObjectMap<SwvkGraphicsPipelineShaders, SwvkGraphicsPipeline>       m_graphics_pipelines;

    /// @brief Writes the statistics to the log, unless not much has changed
    void               logStats();

    [[nodiscard]] auto getShaderLibraryLocked(const SwvkShaderPipelineLibraryKey& key)
      -> SwvkShaderPipelineLibrary*;

    /// @returns The library of a single shader, or the one without a shader if it is null
    [[nodiscard]] auto getShaderLibraryLocked(const Rc<SwvkShader>& shader)
      -> SwvkShaderPipelineLibrary*;

    /// @returns The set layouts and offsets that every pipeline layout may need
    [[nodiscard]] auto getLayoutGlobals() const -> SwvkPipelineLayoutGlobals;

    [[nodiscard]] auto createSpecDataSetLayout() const -> VkDescriptorSetLayout;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_PIPEMANAGER_HXX
