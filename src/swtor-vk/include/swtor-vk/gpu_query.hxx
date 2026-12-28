/// @file gpu_query.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Occlusion and timestamp queries, and the pools that recycle them
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_GPU_QUERY_HXX
#define SWVK_SWTOR_VK_GPU_QUERY_HXX

#include <core/config>

#include <atomic>
#include <utility>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <sync/spinlock.hxx>
#include <util/small_vector.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;
class SwvkCommandList;

class SwvkGpuQueryAllocator;

/// @brief Query status
///
/// Reports whether a query is in signaled or unsignaled state.
enum class SwvkGpuQueryStatus : uint8t {
  kInvalid   = 0,
  kPending   = 1,
  kAvailable = 2,
  kFailed    = 3,
};

/// @brief Query data
///
/// The one 64-bit value that Vulkan writes for an occlusion or timestamp query.
struct SwvkQueryData {
    /// Occlusion query: number of samples that passed the fragment tests.
    /// Timestamp query: GPU time stamp.
    uint64t value = 0U;
};

/// @brief Query handle
///
/// Stores the query allocator, as well as the actual pool and query index. The query has to be
/// reset on the GPU before it is used.
class SwvkGpuQuery {
    friend SwvkGpuQueryAllocator;

  public:
    SwvkGpuQuery() noexcept                              = default;
    ~SwvkGpuQuery()                                      = default;

    SwvkGpuQuery(const SwvkGpuQuery&)                    = delete;
    SwvkGpuQuery(SwvkGpuQuery&&)                         = delete;
    auto operator=(const SwvkGpuQuery&) -> SwvkGpuQuery& = delete;
    auto operator=(SwvkGpuQuery&&) -> SwvkGpuQuery&      = delete;

    /// @brief Increments query reference count
    DAKTLIB_ALWAYS_INLINE void incRef() noexcept { m_ref_count.fetch_add(1U); }

    /// @brief Decrements query reference count
    ///
    /// Returns the query to its allocator if necessary.
    DAKTLIB_ALWAYS_INLINE void decRef() {
      if (m_ref_count.fetch_sub(1U) == 1U) {
        free();
      }
    }

    /// @brief Retrieves query pool and index
    /// @returns Query pool handle and query index
    [[nodiscard]] auto getQuery() const noexcept -> dakt::pair<VkQueryPool, uint32t> {
      return {m_pool, m_index};
    }

  private:
    SwvkGpuQueryAllocator* m_allocator = nullptr;
    SwvkGpuQuery*          m_next      = nullptr;

    VkQueryPool            m_pool      = VK_NULL_HANDLE;
    uint32t                m_index     = 0U;

    dakt::atomic<uint32t>  m_ref_count = {0U};

    /// @brief Returns the query to its allocator
    void free();
};

/// @brief Virtual query object
///
/// References an arbitrary number of Vulkan queries to get feedback from the GPU. Vulkan queries
/// can be used by multiple virtual queries in case of overlap.
class SwvkQuery {
    friend class SwvkGpuQueryManager;

  public:
    SwvkQuery(Rc<SwvkDevice> device, VkQueryType type, VkQueryControlFlags flags);

    ~SwvkQuery();

    SwvkQuery(const SwvkQuery&)                    = delete;
    SwvkQuery(SwvkQuery&&)                         = delete;
    auto operator=(const SwvkQuery&) -> SwvkQuery& = delete;
    auto operator=(SwvkQuery&&) -> SwvkQuery&      = delete;

    /// @brief Increments reference count
    DAKTLIB_ALWAYS_INLINE void incRef() noexcept { m_ref_count.fetch_add(1U); }

    /// @brief Decrements reference count
    ///
    /// Frees the query as necessary.
    DAKTLIB_ALWAYS_INLINE void decRef() {
      if (m_ref_count.fetch_sub(1U) == 1U) {
        delete this;
      }
    }

    /// @returns Query type
    [[nodiscard]] auto type() const noexcept -> VkQueryType { return m_type; }

    /// @returns Query control flags
    [[nodiscard]] auto flags() const noexcept -> VkQueryControlFlags { return m_flags; }

    /// @brief Retrieves query data
    ///
    /// If all query data is available, this will return @c SwvkGpuQueryStatus::kAvailable, and
    /// the destination structure will be filled with the data retrieved from all associated query
    /// handles. It is zero otherwise.
    /// @param queryData Receives the query data
    /// @returns Current query status
    [[nodiscard]] auto getData(SwvkQueryData& queryData) -> SwvkGpuQueryStatus;

    /// @brief Begins query
    ///
    /// Invalidates previously retrieved data.
    void begin();

    /// @brief Ends query
    ///
    /// Sets query into pending state. Calling @ref getData is legal after calling this.
    void end();

  private:
    /// Number of Vulkan queries stored without allocating memory. Once there are this many,
    /// adding another one first collects the results that are available.
    static constexpr usize                          kEmbeddedQueries = 8U;

    dakt::atomic<uint32t>                           m_ref_count      = {0U};

    Rc<SwvkDevice>                                  m_device;

    VkQueryType                                     m_type  = VK_QUERY_TYPE_MAX_ENUM;
    VkQueryControlFlags                             m_flags = 0U;
    bool                                            m_ended = false;

    sync::Spinlock                                  m_mutex;
    SwvkQueryData                                   m_query_data;

    SmallVector<Rc<SwvkGpuQuery>, kEmbeddedQueries> m_queries;

    /// @brief Adds the result of one Vulkan query to the query data. The lock must be held.
    [[nodiscard]] auto accumulateGpuQueryLocked(const Rc<SwvkGpuQuery>& query)
      -> SwvkGpuQueryStatus;

    /// @brief Adds the results of all available Vulkan queries to the query data and releases
    ///        them. The lock must be held.
    auto accumulateQueryDataLocked() -> SwvkGpuQueryStatus;

    /// @brief Adds a Vulkan query that contributes to the result
    void addGpuQuery(Rc<SwvkGpuQuery> query);
};

/// @brief Query allocator
///
/// Creates query pools and allocates queries for a single query type.
class SwvkGpuQueryAllocator {

  public:
    SwvkGpuQueryAllocator(SwvkDevice* device, VkQueryType queryType, uint32t queryPoolSize);

    ~SwvkGpuQueryAllocator();

    SwvkGpuQueryAllocator(const SwvkGpuQueryAllocator&)                    = delete;
    SwvkGpuQueryAllocator(SwvkGpuQueryAllocator&&)                         = delete;
    auto operator=(const SwvkGpuQueryAllocator&) -> SwvkGpuQueryAllocator& = delete;
    auto operator=(SwvkGpuQueryAllocator&&) -> SwvkGpuQueryAllocator&      = delete;

    /// @brief Allocates a query
    ///
    /// If possible, this returns a free query from an existing query pool. Otherwise, a new query
    /// pool will be created.
    /// @returns Query handle
    [[nodiscard]] auto allocQuery() -> Rc<SwvkGpuQuery>;

    /// @brief Recycles a query
    ///
    /// Returns a query back to the allocator so that it can be reused. The query must not be in
    /// pending state.
    /// @param query Query object to recycle. It stays owned by the allocator.
    void freeQuery(SwvkGpuQuery* query);

  private:
    struct Pool {
        VkQueryPool pool = VK_NULL_HANDLE;
        /// Sized once. The free list and the query handles point at the elements.
        dakt::vector<SwvkGpuQuery> queries;
    };

    SwvkDevice*        m_device          = nullptr;
    VkQueryType        m_query_type      = VK_QUERY_TYPE_MAX_ENUM;
    uint32t            m_query_pool_size = 0U;

    Mutex              m_mutex;
    dakt::vector<Pool> m_pools;

    /// Head of the list of free queries, linked through @c SwvkGpuQuery::m_next
    SwvkGpuQuery* m_free = nullptr;

    /// @brief Creates a query pool and makes its queries the free list. The lock must be held.
    void createQueryPool();
};

/// @brief Query pool
///
/// Small wrapper class that manages query allocators for all supported query types.
class SwvkGpuQueryPool {

  public:
    explicit SwvkGpuQueryPool(SwvkDevice* device);

    ~SwvkGpuQueryPool();

    SwvkGpuQueryPool(const SwvkGpuQueryPool&)                    = delete;
    SwvkGpuQueryPool(SwvkGpuQueryPool&&)                         = delete;
    auto operator=(const SwvkGpuQueryPool&) -> SwvkGpuQueryPool& = delete;
    auto operator=(SwvkGpuQueryPool&&) -> SwvkGpuQueryPool&      = delete;

    /// @brief Allocates a single query
    /// @param type Query type
    /// @returns Handle to the allocated query, or null if the type is not supported
    [[nodiscard]] auto allocQuery(VkQueryType type) -> Rc<SwvkGpuQuery>;

  private:
    SwvkGpuQueryAllocator m_occlusion;
    SwvkGpuQueryAllocator m_timestamp;
};

/// @brief Query manager
///
/// Keeps track of enabled and disabled occlusion queries and assigns Vulkan queries to them as
/// needed. A Vulkan query that begins inside a render pass has to end in the same one, so a
/// virtual query that spans several render passes consists of several Vulkan queries.
class SwvkGpuQueryManager {

  public:
    explicit SwvkGpuQueryManager(SwvkGpuQueryPool& pool);

    ~SwvkGpuQueryManager();

    SwvkGpuQueryManager(const SwvkGpuQueryManager&)                    = delete;
    SwvkGpuQueryManager(SwvkGpuQueryManager&&)                         = delete;
    auto operator=(const SwvkGpuQueryManager&) -> SwvkGpuQueryManager& = delete;
    auto operator=(SwvkGpuQueryManager&&) -> SwvkGpuQueryManager&      = delete;

    /// @brief Enables an occlusion query
    ///
    /// This will also immediately begin the query if queries are active.
    /// @param cmd Command list
    /// @param query Query to enable
    void enableQuery(const Rc<SwvkCommandList>& cmd, const Rc<SwvkQuery>& query);

    /// @brief Disables an occlusion query
    ///
    /// This will also immediately end the query if queries are active.
    /// @param cmd Command list
    /// @param query Query to disable
    void disableQuery(const Rc<SwvkCommandList>& cmd, const Rc<SwvkQuery>& query);

    /// @brief Signals a time stamp query
    ///
    /// Timestamp queries are not scoped.
    /// @param cmd Command list
    /// @param query Query to write the time stamp to
    void writeTimestamp(const Rc<SwvkCommandList>& cmd, const Rc<SwvkQuery>& query);

    /// @brief Makes occlusion queries @e active and begins all enabled ones
    /// @param cmd Command list
    void beginQueries(const Rc<SwvkCommandList>& cmd);

    /// @brief Makes occlusion queries @e inactive and ends all enabled ones
    /// @param cmd Command list
    void endQueries(const Rc<SwvkCommandList>& cmd);

  private:
    SwvkGpuQueryPool* m_pool   = nullptr;
    bool              m_active = false;

    /// Vulkan query that is currently running, shared by all enabled queries
    Rc<SwvkGpuQuery> m_gpu_query;
    /// Enabled queries, in no particular order
    dakt::vector<Rc<SwvkQuery>> m_queries;

    /// @brief Ends the running Vulkan query and begins a new one if any query needs it
    void restartQueries(const Rc<SwvkCommandList>& cmd);
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_GPU_QUERY_HXX
