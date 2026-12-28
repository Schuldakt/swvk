/// @file driver_cache.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The pipeline cache of the driver, stored in a file of our own
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_SWTOR_VK_DRIVER_CACHE_HXX
#define SWVK_SWTOR_VK_DRIVER_CACHE_HXX

#include <core/config>

#include <chrono>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Decides when the cache of the driver is written
///
/// A game can end its process at any time without releasing the device, and what is not written by
/// then is lost: less than @ref kBatchSize pipelines that are at most @ref kMaxDelay old, plus what
/// is compiled within @ref kMinInterval. On the other hand, the driver only has all of the data at
/// once. For 75 MB, that takes 3 ms, in which other threads cannot use the cache, and 55 ms more
/// for the checksum and the file.
///
/// Does not look at the clock itself, and is not synchronized.
class SwvkDriverCacheSchedule {

  public:
    using Duration                         = dakt::chrono::steady_clock::duration;
    using Time                             = dakt::chrono::steady_clock::time_point;

    /// So many new pipelines are written as soon as possible
    static constexpr uint32t kBatchSize    = 64U;

    /// Fewer are written after this time
    static constexpr Duration kMaxDelay    = dakt::chrono::seconds(60);

    /// Shortest time between two writes
    static constexpr Duration kMinInterval = dakt::chrono::seconds(5);

    /// The time between two writes is at least this many times what the last one took
    static constexpr uint32t kMinRatio     = 20U;

    /// @brief Notes that a pipeline was compiled
    /// @returns Whether @ref nextWrite has changed
    auto add(Time now) noexcept -> bool;

    /// @returns When to write, which may be in the past. Nothing if there is nothing new.
    [[nodiscard]] auto nextWrite() const noexcept -> dakt::optional<Time>;

    /// @brief Notes that everything so far is being written
    void begin(Time now) noexcept;

    /// @brief Notes that writing has ended
    /// @param now The current time
    /// @param isWritten Whether it worked. If not, it is tried again after @ref kMaxDelay.
    void end(Time now, bool isWritten) noexcept;

  private:
    /// Number of pipelines that are not written yet, and the time of the first one
    uint32t m_count = 0U;
    Time    m_first;

    Time    m_begin;
    /// Not before this. The first write can be at any time.
    Time m_earliest = Time::min();
};

/// @brief Vulkan pipeline cache with a file
///
/// Drivers have a cache on the disk of their own, but share it among all programs, limit its size
/// and let users turn it off. With this one, a pipeline that was compiled before is found in any
/// case. The content is only valid for one version of the driver; others start with an empty cache.
///
/// The file is replaced as a whole, so it is always complete. If two processes use the same one,
/// the one that saves last wins.
class SwvkDriverCache {

  public:
    /// The driver never removes anything, so what the application does not use anymore stays in the
    /// cache. If it gets larger than this, the next session starts with an empty one. The game
    /// fills 75 MB.
    static constexpr usize kDefaultMaxSize = usize{256U} << 20U;

    /// @brief Creates the cache with the content of the file, if that fits the driver
    /// @param device The device
    /// @param path Path of the file. If it is empty, there is no cache.
    /// @param maxSize Largest size of the file
    SwvkDriverCache(SwvkDevice* device, dakt::string path, usize maxSize = kDefaultMaxSize);

    ~SwvkDriverCache();

    SwvkDriverCache(const SwvkDriverCache&)                    = delete;
    SwvkDriverCache(SwvkDriverCache&&)                         = delete;
    auto operator=(const SwvkDriverCache&) -> SwvkDriverCache& = delete;
    auto operator=(SwvkDriverCache&&) -> SwvkDriverCache&      = delete;

    /// @returns The cache to create pipelines with, which may be null
    [[nodiscard]] auto handle() const noexcept -> VkPipelineCache { return m_cache; }

    /// @brief Writes the file if the driver has added something to the cache
    ///
    /// Takes long, since the driver has to copy everything. Not for threads that draw or create
    /// shaders. The only lock that they could wait for is one of the driver, while it copies.
    /// @returns @c false if there is something new, but writing failed
    auto save() -> bool;

  private:
    SwvkDevice*     m_device = nullptr;
    dakt::string    m_path;
    usize           m_max_size = 0U;

    VkPipelineCache m_cache    = VK_NULL_HANDLE;

    Mutex           m_mutex;
    /// Size of the content that is in the file
    usize m_stored_size = 0U;
    /// Whether the content has become larger than the file may be
    bool m_is_too_large = false;

    /// @returns The content of the file, empty if the driver cannot use it
    [[nodiscard]] auto readFile() const -> dakt::vector<dakt::byte>;

    [[nodiscard]] auto createCache(dakt::span<const dakt::byte> data) const -> VkPipelineCache;

    /// @returns Whether the driver can use the data
    [[nodiscard]] auto isCompatible(dakt::span<const dakt::byte> data) const -> bool;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_DRIVER_CACHE_HXX
