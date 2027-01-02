/// @file pipeline_store.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Connects the pipelines of a device with what is known about them from earlier sessions
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_SWTOR_VK_PIPELINE_STORE_HXX
#define SWVK_SWTOR_VK_PIPELINE_STORE_HXX

#include <core/config>

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/driver_cache.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/pipeline_database.hxx>
#include <swtor-vk/shader.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Pipeline store
///
/// Owns the database of known pipelines and the cache of the driver, and writes both to their files
/// on a thread of its own. Without that thread, a program that ends its process without releasing
/// the device would lose everything. Nothing can be written while a process ends: the thread does
/// not exist anymore, and a lock of the driver may never be released. So changes of the database
/// are written after two seconds, and for the cache of the driver see @ref SwvkDriverCacheSchedule.
///
/// The locks are never held while a file is written or the driver is called.
class SwvkPipelineStore {

  public:
    /// @brief Shaders and state of a pipeline
    struct Pipeline {
        SwvkGraphicsPipelineShaders   shaders;
        SwvkGraphicsPipelineStateInfo state;
    };

    /// @brief Opens the files in the folder of the shader cache
    /// @param device The device
    /// @param idleCallback Called on the thread of the store some time after @ref notifyIdle
    SwvkPipelineStore(SwvkDevice* device, dakt::function<void()> idleCallback);

    /// @brief Writes what is left
    ~SwvkPipelineStore();

    SwvkPipelineStore(const SwvkPipelineStore&)                    = delete;
    SwvkPipelineStore(SwvkPipelineStore&&)                         = delete;
    auto operator=(const SwvkPipelineStore&) -> SwvkPipelineStore& = delete;
    auto operator=(SwvkPipelineStore&&) -> SwvkPipelineStore&      = delete;

    /// @returns Whether files may be used, which @c SWVK_SHADER_CACHE=0 turns off
    [[nodiscard]] static auto isEnabled() -> bool;

    /// @returns The cache to create pipelines with, which may be null
    [[nodiscard]] auto driverCache() const noexcept -> VkPipelineCache {
      return m_driver_cache.handle();
    }

    /// @brief Adds the pipelines of @ref SwvkPipelineDatabase::parseText
    void addSeed(dakt::string_view text);

    /// @copydoc SwvkPipelineDatabase::setSingleSampled
    [[nodiscard]] auto setSingleSampled(bool isSingleSampled) -> usize {
      return m_database.setSingleSampled(isSingleSampled);
    }

    /// @brief Makes a shader available
    /// @returns The number of known pipelines that can be compiled now, see @ref takeNext
    [[nodiscard]] auto addShader(const Rc<SwvkShader>& shader) -> usize;

    /// @returns Whether a known pipeline uses the shader
    [[nodiscard]] auto usesShader(SwvkShader& shader) const -> bool;

    /// @brief Takes the next known pipeline to compile
    [[nodiscard]] auto takeNext() -> dakt::optional<Pipeline>;

    /// @brief Notes that a pipeline is drawn with for the first time in this session
    void addUse(const SwvkGraphicsPipelineShaders&   shaders,
                const SwvkGraphicsPipelineStateInfo& state);

    /// @brief Notes that something was compiled that the cache of the driver may not have yet
    void notifyCompiled();

    /// @brief Notes that no pipelines are being compiled, after some were
    void notifyIdle();

  private:
    SwvkPipelineDatabase                              m_database;
    SwvkDriverCache                                   m_driver_cache;
    dakt::function<void()>                            m_idle_callback;

    Mutex                                             m_mutex;
    ConditionVariable                                 m_cond;
    dakt::unordered_map<dakt::string, Rc<SwvkShader>> m_shaders;
    dakt::vector<Pipeline>                            m_uses;
    bool                                              m_is_idle = false;
    bool                                              m_stop    = false;

    SwvkDriverCacheSchedule                           m_schedule;
    /// When to write the database again after that did not work
    dakt::optional<dakt::chrono::steady_clock::time_point> m_retry;
    /// Whether the log has a message about a file that cannot be written. Only used by the thread.
    bool m_has_warned = false;

    /// Of everything the thread does. Whoever destroys the store waits for it.
    WorkPriority m_priority;
    Thread       m_writer;

    void         startWriterLocked();

    void         runWriter();

    /// @brief Waits until there is something to write
    /// @returns Whether the thread has to stop
    [[nodiscard]] auto waitForWork() -> bool;

    /// @brief Writes what has changed
    /// @param isLast Whether the thread is about to end
    void write(bool isLast);

    /// @brief Writes to the log that a file cannot be written, but only once
    void warn(dakt::string_view message);
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_PIPELINE_STORE_HXX
