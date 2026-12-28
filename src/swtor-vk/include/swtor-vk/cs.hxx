/// @file cs.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Command stream that hands work of the client API to the thread that owns the context
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_CS_HXX
#define SWVK_SWTOR_VK_CS_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <concepts>
#include <cstddef>
#include <limits>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/frame_log.hxx>
#include <util/math.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkContext;
class SwvkDevice;

/// Number of bytes for commands in a chunk
///
/// The worker is faster than the application, so it sleeps when a chunk arrives, and waking it up
/// is most of what a chunk costs both threads. Upstream has chunks of half the size, which made
/// that a tenth of what the game's thread spends here. This is the data of about 100 draws.
inline constexpr usize kCsChunkSize = 32'768U;

/// @brief Command stream operation
///
/// An abstract representation of an operation that can be recorded into a command list.
class SwvkCsCmd {

  public:
    SwvkCsCmd() noexcept                           = default;
    virtual ~SwvkCsCmd()                           = default;

    // Commands stay where they were recorded, and point at each other
    SwvkCsCmd(const SwvkCsCmd&)                    = delete;
    SwvkCsCmd(SwvkCsCmd&&)                         = delete;
    auto operator=(const SwvkCsCmd&) -> SwvkCsCmd& = delete;
    auto operator=(SwvkCsCmd&&) -> SwvkCsCmd&      = delete;

    /// @returns The next command in the chunk, or @c nullptr
    [[nodiscard]] auto next() const noexcept -> SwvkCsCmd* { return m_next; }

    /// @returns Where to store the pointer to the next command
    [[nodiscard]] auto chain() noexcept -> SwvkCsCmd** { return &m_next; }

    /// @brief Executes the command
    /// @param context The target context
    virtual void exec(SwvkContext* context) = 0;

  private:
    SwvkCsCmd* m_next = nullptr;
};

/// @brief Typed command
///
/// Stores a function object which is used to execute an embedded command.
/// @tparam Cmd Function object type
template <typename Cmd> class SwvkCsTypedCmd final : public SwvkCsCmd {

  public:
    explicit SwvkCsTypedCmd(Cmd&& command)
        : m_command(dakt::move(command)) {}

    void exec(SwvkContext* context) override { m_command(context); }

  private:
    Cmd m_command;
};

/// @brief Command data block
///
/// Provides functionality to allocate a potentially growing array of structures for a command to
/// traverse. Lives in a chunk, in front of its structures: it finds them by its own address, which
/// takes less memory in the chunk than a pointer.
class SwvkCsDataBlock {
    friend class SwvkCsChunk;

  public:
    SwvkCsDataBlock() noexcept                                 = default;
    ~SwvkCsDataBlock()                                         = default;

    SwvkCsDataBlock(const SwvkCsDataBlock&)                    = delete;
    SwvkCsDataBlock(SwvkCsDataBlock&&)                         = delete;
    auto operator=(const SwvkCsDataBlock&) -> SwvkCsDataBlock& = delete;
    auto operator=(SwvkCsDataBlock&&) -> SwvkCsDataBlock&      = delete;

    /// @returns Number of structures allocated
    [[nodiscard]] auto count() const noexcept -> usize { return m_struct_count; }

    /// @returns Untyped pointer to the first structure
    [[nodiscard]] auto first() noexcept -> void* { return at(0U); }

    /// @brief Retrieves pointer to given structure
    /// @param index Structure index
    /// @returns Untyped pointer to the structure
    [[nodiscard]] auto at(usize index) noexcept -> void* {
      const usize Offset = m_data_offset + (index * m_struct_size);
      auto*       pBlock = static_cast<dakt::byte*>(static_cast<void*>(this));
      return dakt::span(pBlock, Offset).subspan(Offset).data();
    }

  private:
    /// Distance from this object to the first structure, in bytes
    uint32t m_data_offset  = 0U;
    uint16t m_struct_size  = 0U;
    uint16t m_struct_count = 0U;
};

/// @brief Typed command with metadata
///
/// Stores a function object and an arbitrary data structure which can be modified after submitting
/// the command to a chunk.
/// @tparam Cmd Function object type
/// @tparam Data Data structure type
template <typename Cmd, typename Data> class SwvkCsDataCmd final : public SwvkCsCmd {

  public:
    explicit SwvkCsDataCmd(Cmd&& command)
        : m_command(dakt::move(command)) {}

    ~SwvkCsDataCmd() override { dakt::ranges::destroy(structures()); }

    SwvkCsDataCmd(const SwvkCsDataCmd&)                    = delete;
    SwvkCsDataCmd(SwvkCsDataCmd&&)                         = delete;
    auto operator=(const SwvkCsDataCmd&) -> SwvkCsDataCmd& = delete;
    auto operator=(SwvkCsDataCmd&&) -> SwvkCsDataCmd&      = delete;

    // Not const, so that the function can move out of the structures
    void               exec(SwvkContext* context) override { m_command(context, structures()); }

    [[nodiscard]] auto data() noexcept -> SwvkCsDataBlock* { return &m_data; }

  private:
    // The structures directly follow this object, so it needs their alignment as well
    alignas(dakt::max(alignof(Cmd), alignof(Data))) Cmd m_command;
    SwvkCsDataBlock    m_data;

    [[nodiscard]] auto structures() noexcept -> dakt::span<Data> {
      return {static_cast<Data*>(m_data.first()), m_data.count()};
    }
};

/// @brief Command chunk
///
/// Stores a list of commands. A command is any function object that takes a @c SwvkContext*. It is
/// moved into the chunk, and destroyed right after it was executed, or with the chunk.
class SwvkCsChunk {

  public:
    SwvkCsChunk() noexcept = default;
    ~SwvkCsChunk() { reset(); }

    SwvkCsChunk(const SwvkCsChunk&)                    = delete;
    SwvkCsChunk(SwvkCsChunk&&)                         = delete;
    auto operator=(const SwvkCsChunk&) -> SwvkCsChunk& = delete;
    auto operator=(SwvkCsChunk&&) -> SwvkCsChunk&      = delete;

    /// @returns Whether the chunk has no commands
    [[nodiscard]] auto empty() const noexcept -> bool { return m_command_offset == 0U; }

    /// @brief Tries to add a command to the chunk
    ///
    /// If the command fits, it is moved from. Otherwise it is left alone, and has to be added to
    /// another chunk. An empty chunk has room for any command that compiles.
    /// @param command The command to add
    /// @returns @c true on success, @c false if a new chunk is needed
    template <typename Cmd>
      requires dakt::invocable<Cmd&, SwvkContext*>
    [[nodiscard]] auto push(Cmd& command) -> bool {
      using Command  = SwvkCsTypedCmd<Cmd>;

      void* pStorage = alloc<Command>(0U);

      if (pStorage == nullptr) [[unlikely]] {
        return false;
      }

      append(dakt::construct_at(static_cast<Command*>(pStorage), dakt::move(command)));
      return true;
    }

    /// @brief Adds a command with data to the chunk
    ///
    /// The command takes a @c SwvkContext* and a span of the structures.
    /// @tparam Data Data structure type
    /// @param command The command to add. Moved from on success.
    /// @param count Number of structures to allocate. Should be at least 1 in order to avoid the
    ///              possibility of an empty command. All of them must be constructed before the
    ///              chunk is dispatched, reset or destroyed.
    /// @returns Pointer to the data block, or @c nullptr if a new chunk is needed
    template <typename Data, typename Cmd>
      requires dakt::invocable<Cmd&, SwvkContext*, dakt::span<Data>>
    [[nodiscard]] auto pushCmd(Cmd& command, usize count) -> SwvkCsDataBlock* {
      using Command = SwvkCsDataCmd<Cmd, Data>;
      static_assert(sizeof(Data) <= dakt::numeric_limits<uint16t>::max());

      // Also keeps the size below from overflowing
      if (count > kCsChunkSize / sizeof(Data)) [[unlikely]] {
        return nullptr;
      }

      const usize DataSize = count * sizeof(Data);
      void*       pStorage = alloc<Command>(DataSize);

      if (pStorage == nullptr) [[unlikely]] {
        return nullptr;
      }

      auto* pCommand = dakt::construct_at(static_cast<Command*>(pStorage), dakt::move(command));
      append(pCommand);

      // The structures are always packed tightly after the function object
      SwvkCsDataBlock* pBlock = pCommand->data();
      pBlock->m_data_offset =
        static_cast<uint32t>(dakt::bit_cast<uintptrt>(storage(m_command_offset - DataSize))
                             - dakt::bit_cast<uintptrt>(pBlock));
      pBlock->m_struct_size  = static_cast<uint16t>(sizeof(Data));
      pBlock->m_struct_count = static_cast<uint16t>(count);
      return pBlock;
    }

    /// @brief Allocates more storage for a data block
    ///
    /// The data block @e must be owned by the last command added to the chunk, or this may override
    /// subsequent command data. The new structures must be constructed like the first ones.
    /// @param block Data block
    /// @param count Number of structures to allocate
    /// @returns Pointer to first allocated structure, or @c nullptr if there is no room
    [[nodiscard]] auto pushData(SwvkCsDataBlock& block, uint32t count) noexcept -> void* {
      const usize DataSize = usize{block.m_struct_size} * count;

      if (DataSize > kCsChunkSize - m_command_offset) [[unlikely]] {
        return nullptr;
      }

      void* pStorage        = storage(m_command_offset);
      m_command_offset     += DataSize;
      block.m_struct_count  = static_cast<uint16t>(block.m_struct_count + count);
      return pStorage;
    }

    /// @brief Executes and destroys all commands
    ///
    /// The chunk is empty afterwards. If a command throws, it and those after it remain, and have
    /// to be removed with @ref reset.
    /// @param context The context
    void executeAll(SwvkContext* context);

    /// @brief Destroys all recorded commands, so that the chunk can be reused
    void reset() noexcept;

  private:
    /// Zeroed once, when the chunk is created. A chunk that is reused keeps its old bytes.
    alignas(kCacheLineSize) dakt::array<dakt::byte, kCsChunkSize> m_data = {};

    usize      m_command_offset                                          = 0U;

    SwvkCsCmd* m_head                                                    = nullptr;
    /// Where to store the pointer to the next command that is added
    SwvkCsCmd** m_next                                                   = &m_head;

    /// @param offset Offset into the data, may be the end of it
    [[nodiscard]] auto storage(usize offset) noexcept -> void* {
      return dakt::span(m_data).subspan(offset).data();
    }

    /// @brief Allocates memory for a command
    /// @tparam Command Type of the command
    /// @param extra Number of bytes to allocate after the command
    /// @returns The memory, or @c nullptr if there is not enough
    template <typename Command> [[nodiscard]] auto alloc(usize extra) noexcept -> void* {
      static_assert(sizeof(Command) <= kCsChunkSize, "The command does not fit into any chunk");
      static_assert(alignof(Command) <= kCacheLineSize);

      // The structures of the previous command may end anywhere
      const usize Offset = align(m_command_offset, alignof(Command));

      if (sizeof(Command) + extra > kCsChunkSize - Offset) [[unlikely]] {
        return nullptr;
      }

      m_command_offset = Offset + sizeof(Command) + extra;
      return storage(Offset);
    }

    void append(SwvkCsCmd* command) noexcept {
      *m_next = command;
      m_next  = command->chain();
    }
};

class SwvkCsChunkRef;

/// @brief Chunk pool
///
/// Implements a pool of chunks which can be recycled. The goal is to reduce the number of dynamic
/// memory allocations. Must outlive every chunk that it allocates. Thread-safe.
class SwvkCsChunkPool {
    friend SwvkCsChunkRef;

  public:
    SwvkCsChunkPool() noexcept                                 = default;
    ~SwvkCsChunkPool()                                         = default;

    SwvkCsChunkPool(const SwvkCsChunkPool&)                    = delete;
    SwvkCsChunkPool(SwvkCsChunkPool&&)                         = delete;
    auto operator=(const SwvkCsChunkPool&) -> SwvkCsChunkPool& = delete;
    auto operator=(SwvkCsChunkPool&&) -> SwvkCsChunkPool&      = delete;

    /// @brief Allocates a chunk
    ///
    /// Takes an existing chunk from the pool, or creates a new one if necessary.
    /// @returns An empty chunk, which returns to the pool with the reference
    [[nodiscard]] auto allocChunk() -> SwvkCsChunkRef;

  private:
    Mutex                                       m_mutex;
    dakt::vector<dakt::unique_ptr<SwvkCsChunk>> m_chunks;

    /// @brief Resets a chunk and adds it to the pool
    void freeChunk(dakt::unique_ptr<SwvkCsChunk> chunk) noexcept;
};

/// @brief Chunk reference
///
/// Owns a chunk, and returns it to the pool as soon as it is no longer needed. There is only one
/// reference to a chunk, since a chunk can only be executed once.
class SwvkCsChunkRef {

  public:
    SwvkCsChunkRef() noexcept = default;

    SwvkCsChunkRef(dakt::unique_ptr<SwvkCsChunk> chunk, SwvkCsChunkPool* pool) noexcept
        : m_chunk(chunk.release())
        , m_pool(pool) {}

    SwvkCsChunkRef(SwvkCsChunkRef&& other) noexcept
        : m_chunk(dakt::exchange(other.m_chunk, nullptr))
        , m_pool(dakt::exchange(other.m_pool, nullptr)) {}

    auto operator=(SwvkCsChunkRef&& other) noexcept -> SwvkCsChunkRef& {
      if (this != &other) {
        release();
        m_chunk = dakt::exchange(other.m_chunk, nullptr);
        m_pool  = dakt::exchange(other.m_pool, nullptr);
      }

      return *this;
    }

    SwvkCsChunkRef(const SwvkCsChunkRef&)                    = delete;
    auto operator=(const SwvkCsChunkRef&) -> SwvkCsChunkRef& = delete;

    ~SwvkCsChunkRef() { release(); }

    [[nodiscard]] auto     operator->() const noexcept -> SwvkCsChunk* { return m_chunk; }

    [[nodiscard]] explicit operator bool() const noexcept { return m_chunk != nullptr; }

  private:
    SwvkCsChunk*     m_chunk = nullptr;
    SwvkCsChunkPool* m_pool  = nullptr;

    void             release() noexcept {
      if (m_chunk != nullptr) {
        m_pool->freeChunk(dakt::unique_ptr<SwvkCsChunk>(m_chunk));
      }
    }
};

/// @brief Command stream thread
///
/// Spawns a thread that will execute commands on a context. Chunks run in the order in which they
/// are dispatched. Injected chunks run before all dispatched ones that have not started yet.
///
/// If a command throws, the thread logs the error and ends. Nothing is executed anymore after that,
/// and waiting for a chunk that was not executed never returns.
class SwvkCsThread {

  public:
    /// Sequence number that stands for everything that was dispatched
    static constexpr uint64t kSynchronizeAll  = ~uint64t{0U};

    /// Number of chunks that can be pending before @ref dispatchChunk waits
    static constexpr uint64t kMaxQueuedChunks = 256U;

    /// @param device The device, for statistics
    /// @param context The context. Only the commands may use it from now on.
    SwvkCsThread(Rc<SwvkDevice> device, Rc<SwvkContext> context);

    /// @brief Stops the thread
    ///
    /// Chunks that the thread did not pick up yet are not executed. Their commands are destroyed.
    /// Synchronize first if they matter.
    ~SwvkCsThread();

    SwvkCsThread(const SwvkCsThread&)                    = delete;
    SwvkCsThread(SwvkCsThread&&)                         = delete;
    auto operator=(const SwvkCsThread&) -> SwvkCsThread& = delete;
    auto operator=(SwvkCsThread&&) -> SwvkCsThread&      = delete;

    /// @brief Dispatches an entire chunk
    ///
    /// Waits if too many chunks are pending.
    /// @param chunk The chunk to dispatch
    /// @returns Sequence number of the submission. The first one is 1.
    auto dispatchChunk(SwvkCsChunkRef&& chunk) -> uint64t;

    /// @brief Injects chunk into the command stream
    ///
    /// This is meant to be used when serialized execution is required from a thread other than the
    /// main thread recording rendering commands. The context can still be safely accessed. The
    /// chunk runs as soon as the thread is done with its current one, and after those that were
    /// injected before. It does not contribute to the timeline, so nothing can wait for it alone.
    /// @param chunk The chunk to inject
    void injectChunk(SwvkCsChunkRef&& chunk);

    /// @brief Synchronizes with the thread
    ///
    /// Waits for all dispatched chunks up to the given sequence number to be executed.
    /// @param sequence Sequence number to wait for, or @ref kSynchronizeAll for all chunks that are
    ///                 dispatched at this point. Returns immediately if it is 0.
    /// @param reason What to count the wait as
    void synchronize(uint64t sequence, SwvkFrameWait reason = SwvkFrameWait::kCommands);

    /// @brief Retrieves last executed sequence number
    ///
    /// Can be used to avoid synchronization in some cases.
    /// @returns Sequence number of last executed chunk
    [[nodiscard]] auto lastSequenceNumber() const noexcept -> uint64t {
      return m_progress.executedSequence.load();
    }

    /// @returns Number of chunks that were dispatched, but not executed yet
    [[nodiscard]] auto backlog() const noexcept -> uint64t {
      // In this order, so that the difference is never negative
      const uint64t Executed = lastSequenceNumber();
      return m_pending.dispatchedSequence.load() - Executed;
    }

  private:
    struct QueuedChunk {
        SwvkCsChunkRef chunk;
        /// 0 for injected chunks
        uint64t sequence = 0U;
    };

    using Queue = dakt::vector<QueuedChunk>;

    /// @brief What the worker changes while it executes chunks
    struct alignas(kCacheLineSize) Progress {
        /// Guards changes of the sequence number, so that no wake-up gets lost. Only contested if
        /// synchronization is actually necessary.
        Mutex                 mutex;
        dakt::atomic<uint64t> executedSequence = {0U};
        dakt::atomic<bool>    stopped          = {false};
        /// Whether something was injected since the worker took over the queues
        dakt::atomic<bool> hasInjected         = {false};
    };

    /// @brief Chunks that the worker did not take over yet
    struct alignas(kCacheLineSize) Pending {
        Mutex             mutex;
        ConditionVariable condOnAdd;
        ConditionVariable condOnSync;

        Queue             dispatched;
        Queue             injected;
        /// Only written with the mutex locked, but also read without it
        dakt::atomic<uint64t> dispatchedSequence = {0U};
    };

    Progress        m_progress;
    Pending         m_pending;

    Rc<SwvkDevice>  m_device;
    Rc<SwvkContext> m_context;

    // Uses everything above, so it has to start last
    Thread             m_thread;

    [[nodiscard]] auto hasWork() const noexcept -> bool {
      return !m_pending.dispatched.empty()
             || !m_pending.injected.empty()
             || m_progress.stopped.load();
    }

    /// @brief Waits for work and takes over all chunks
    /// @param dispatched Empty queue to exchange with the dispatched chunks
    /// @param injected Empty queue to exchange with the injected chunks
    void takeQueues(Queue& dispatched, Queue& injected);

    /// @brief Executes a chunk, publishes its sequence number and frees it
    void execute(QueuedChunk& entry);

    void runWorker();
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_CS_HXX
