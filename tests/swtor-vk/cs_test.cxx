/// @file cs_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the command stream: chunks, their pool, and the thread that executes them
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <memory>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/stats.hxx>
#include <sync/signal.hxx>
#include <util/error.hxx>
#include <util/math.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake                        = test::fake::cmd;

using Values                          = dakt::vector<uint32t>;

// Upstream's sizes. The frontend's timing of flushes depends on them.
constexpr usize   kUpstreamChunkSize  = 16'384U;
constexpr uint64t kUpstreamMaxQueued  = 256U;
constexpr usize   kUpstreamHeaderSize = 16U;
constexpr uint32t kRounds             = 200U;

/// Type of the smallest function objects
constexpr auto kNothing               = [](SwvkContext* /*context*/) -> void {};
using Nothing                         = dakt::remove_const_t<decltype(kNothing)>;

static_assert(kCsChunkSize == 2U * kUpstreamChunkSize, "fewer chunks than upstream, on purpose");
static_assert(SwvkCsThread::kMaxQueuedChunks == kUpstreamMaxQueued);
static_assert(SwvkCsThread::kSynchronizeAll == ~0ULL);
static_assert(sizeof(SwvkCsCmd) == kUpstreamHeaderSize);
static_assert(sizeof(SwvkCsDataBlock) == sizeof(uint64t));
static_assert(!dakt::is_copy_constructible_v<SwvkCsChunkRef>);
static_assert(dakt::is_nothrow_move_constructible_v<SwvkCsChunkRef>);
static_assert(dakt::is_nothrow_move_assignable_v<SwvkCsChunkRef>);
static_assert(!dakt::is_move_constructible_v<SwvkCsChunk>);
static_assert(!dakt::is_move_constructible_v<SwvkCsThread>);

/// @brief Counts how many objects exist, and how many were destroyed
struct Counter {
    dakt::atomic<int64t>  alive     = {0};
    dakt::atomic<uint64t> destroyed = {0U};
};

/// @brief Move-only object that counts its life. Moved-from objects do not count.
class Tracked {

  public:
    explicit Tracked(Counter& counter)
        : m_counter(&counter) {
      ++m_counter->alive;
    }

    Tracked(Tracked&& other) noexcept
        : m_counter(dakt::exchange(other.m_counter, nullptr)) {}

    Tracked(const Tracked&)                    = delete;
    auto operator=(const Tracked&) -> Tracked& = delete;
    auto operator=(Tracked&&) -> Tracked&      = delete;

    ~Tracked() {
      if (m_counter != nullptr) {
        --m_counter->alive;
        ++m_counter->destroyed;
      }
    }

    /// @returns Whether this object was neither moved from nor destroyed
    [[nodiscard]] auto isValid() const noexcept -> bool { return m_counter != nullptr; }

  private:
    Counter* m_counter;
};

/// @brief Structure whose size is not a multiple of the alignment of a command
struct Draw {
    static constexpr usize       kWords = 5U;
    dakt::array<uint32t, kWords> words  = {};
};

/// @brief Function object of a given size, that appends a value to a list
template <usize Size> struct Sized {
    Values*                                                        target = nullptr;
    dakt::array<uint32t, (Size - sizeof(void*)) / sizeof(uint32t)> values = {};

    void operator()(SwvkContext* /*context*/) const { target->push_back(values.back()); }
};

/// @brief Adds a command to the last chunk, or to a new one
template <typename Cmd>
void record(dakt::vector<SwvkCsChunkRef>& chunks, SwvkCsChunkPool& pool, Cmd command) {
  while (chunks.empty() || !chunks.back()->push(command)) {
    chunks.push_back(pool.allocChunk());
  }
}

/// @brief Adds a copy of a command to a chunk
template <typename Cmd> auto pushCopy(SwvkCsChunk& chunk, Cmd command) -> bool {
  return chunk.push(command);
}

/// @brief Constructs a structure in the storage of a data block
template <typename T> void construct(void* storage, T value) {
  dakt::construct_at(static_cast<T*>(storage), dakt::move(value));
}

/// @returns The numbers from 0 to @p count - 1
auto ascending(usize count) -> Values {
  Values result(count);
  dakt::ranges::iota(result, 0U);
  return result;
}

/// @returns Whether @p address is a multiple of @p alignment
auto isAligned(const void* address, usize alignment) -> bool {
  return dakt::bit_cast<uintptrt>(address) % alignment == 0U;
}

// Chunks

void checkOrder(test::Checker& checker) {
  constexpr uint32t            kCommands = 5'000U;

  SwvkCsChunkPool              pool;
  dakt::vector<SwvkCsChunkRef> chunks;
  Values                       executed;

  for (uint32t i = 0U; i < kCommands; i++) {
    // Of different sizes
    if (i % 3U == 0U) {
      record(chunks, pool, [&executed, i, pad = dakt::array<uint64t, 4U>{}](SwvkContext*) -> void {
        executed.push_back(i + static_cast<uint32t>(pad.front()));
      });
    } else {
      record(chunks, pool, [&executed, i](SwvkContext*) -> void { executed.push_back(i); });
    }
  }

  checker.check(chunks.size() > 4U, "the commands need several chunks");

  for (const SwvkCsChunkRef& chunk : chunks) {
    chunk->executeAll(nullptr);
    checker.check(chunk->empty(), "a chunk is empty after it was executed");
    chunk->executeAll(nullptr);
  }

  checker.check(executed == ascending(kCommands), "commands run once, in the order of recording");
}

void checkCapacity(test::Checker& checker) {
  constexpr usize kLargest = kCsChunkSize - kUpstreamHeaderSize;
  constexpr usize kHalf    = (kCsChunkSize / 2U) - kUpstreamHeaderSize;

  Values          executed;

  {
    // The largest command there can be. A larger one does not compile.
    auto chunk             = dakt::make_unique<SwvkCsChunk>();
    auto largest           = dakt::make_unique<Sized<kLargest>>();
    largest->target        = &executed;
    largest->values.back() = 1U;
    static_assert(sizeof(SwvkCsTypedCmd<Sized<kLargest>>) == kCsChunkSize);

    checker.check(chunk->empty(), "a new chunk is empty");
    checker.check(pushCopy(*chunk, *largest), "the largest command fits into an empty chunk");
    checker.check(!chunk->empty() && !pushCopy(*chunk, kNothing), "and leaves no room");
    chunk->executeAll(nullptr);
    checker.check(executed == Values{1U}, "the largest command runs");

    checker.check(pushCopy(*chunk, kNothing) && !pushCopy(*chunk, *largest),
                  "the largest command does not fit after another one");
    chunk->reset();
    checker.check(chunk->empty() && pushCopy(*chunk, *largest), "it fits again after a reset");
  }

  {
    // Two commands that exactly fill a chunk
    auto               chunk = dakt::make_unique<SwvkCsChunk>();
    const Sized<kHalf> Half{.target = &executed};
    checker.check(pushCopy(*chunk, Half) && pushCopy(*chunk, Half) && !pushCopy(*chunk, Half),
                  "two halves fill a chunk");
  }

  {
    // Many small commands
    auto            chunk = dakt::make_unique<SwvkCsChunk>();
    constexpr usize kSize = sizeof(SwvkCsTypedCmd<Nothing>);
    usize           count = 0U;

    while (pushCopy(*chunk, kNothing)) {
      count += 1U;
    }

    checker.check(count == kCsChunkSize / kSize, "small commands fill a chunk without gaps");
  }

  {
    // A command that is rejected is not moved from
    Counter counter;
    auto    chunk  = dakt::make_unique<SwvkCsChunk>();
    auto    filler = dakt::make_unique<Sized<kLargest>>();
    filler->target = &executed;
    auto command   = [object = Tracked(counter), &executed](SwvkContext*) -> void {
      executed.push_back(object.isValid() ? 2U : 0U);
    };

    checker.check(chunk->push(*filler), "there is room for the filler");

    if (chunk->push(command)) {
      checker.check(false, "a full chunk rejects a command");
      return;
    }

    chunk->reset();
    checker.check(counter.alive == 1 && counter.destroyed == 0U, "a rejected command stays valid");

    executed.clear();
    checker.check(chunk->push(command), "a rejected command can be added later");
    chunk->executeAll(nullptr);
    checker.check(executed == Values{2U}, "a rejected command was not moved from");
    checker.check(counter.alive == 0 && counter.destroyed == 1U, "it is destroyed once");
  }
}

void checkAlignment(test::Checker& checker) {
  struct alignas(kCacheLineSize) Aligned {
      uint64t value = 0U;
  };

  SwvkCsChunk chunk;
  uint32t     aligned = 0U;

  const auto  Draws   = [](SwvkContext*, dakt::span<Draw>) -> void {};

  for (uint32t i = 0U; i < 4U; i++) {
    auto draws   = Draws;
    auto command = [&aligned, object = Aligned()](SwvkContext*) -> void {
      aligned += isAligned(&object, kCacheLineSize) ? 1U : 0U;
    };
    auto number = [&aligned, object = uint64t{0U}](SwvkContext*) -> void {
      aligned += isAligned(&object, alignof(uint64t)) ? 1U : 0U;
    };

    // Ends at an address that is not a multiple of 8
    SwvkCsDataBlock* pBlock = chunk.pushCmd<Draw>(draws, 1U);
    checker.check(pBlock != nullptr, "there is room for a draw");
    construct(pBlock->first(), Draw());

    checker.check(chunk.push(number) && pushCopy(chunk, kNothing) && chunk.push(command),
                  "there is room for the commands");
  }

  {
    // Structures with more alignment than the command
    auto command = [&aligned](SwvkContext*, dakt::span<const Aligned> data) -> void {
      aligned += isAligned(data.data(), kCacheLineSize) ? 1U : 0U;
    };
    SwvkCsDataBlock* pBlock = chunk.pushCmd<Aligned>(command, 2U);
    checker.check(pBlock != nullptr, "there is room for the structures");
    construct(pBlock->at(0U), Aligned());
    construct(pBlock->at(1U), Aligned());
  }

  chunk.executeAll(nullptr);
  checker.check(aligned == 4U + 4U + 1U, "commands and structures are aligned");
}

void checkDestruction(test::Checker& checker) {
  constexpr uint32t kCommands = 10U;
  Counter           counter;

  const auto        Fill = [&counter](SwvkCsChunk& chunk) -> bool {
    bool pushed = true;

    for (uint32t i = 0U; i < kCommands; i++) {
      auto command = [object = Tracked(counter)](SwvkContext*) -> void {};
      pushed       = chunk.push(command) && pushed;
    }

    return pushed;
  };

  {
    SwvkCsChunk chunk;
    checker.check(Fill(chunk) && counter.alive == int64t{kCommands}, "commands live in the chunk");
    chunk.executeAll(nullptr);
    checker.check(counter.alive == 0 && counter.destroyed == kCommands,
                  "executed commands are destroyed once");

    checker.check(Fill(chunk), "an executed chunk can be reused");
    chunk.reset();
    checker.check(counter.alive == 0 && counter.destroyed == uint64t{kCommands} * 2U,
                  "a reset destroys commands that never ran");

    checker.check(Fill(chunk), "a reset chunk can be reused");
  }

  checker.check(counter.alive == 0 && counter.destroyed == uint64t{kCommands} * 3U,
                "so does the destructor");

  {
    // Commands are destroyed right after they ran, not at the end of the chunk
    SwvkCsChunk chunk;
    int64t      aliveAtEnd = -1;
    auto last = [&aliveAtEnd, &counter](SwvkContext*) -> void { aliveAtEnd = counter.alive; };
    checker.check(Fill(chunk) && chunk.push(last), "there is room for the commands");
    chunk.executeAll(nullptr);
    checker.check(aliveAtEnd == 0, "a command is destroyed before the next one runs");
  }

  {
    // If a command throws, it and the ones after it are destroyed once
    Counter     thrown;
    SwvkCsChunk chunk;
    uint32t     ran = 0U;

    for (uint32t i = 0U; i < kCommands; i++) {
      auto command = [object = Tracked(thrown), i, &ran](SwvkContext*) -> void {
        ran += 1U;

        if (i == 4U) {
          throw SwvkError("expected");
        }
      };
      checker.check(chunk.push(command), "there is room for the command");
    }

    bool caught = false;

    try {
      chunk.executeAll(nullptr);
    } catch (const SwvkError&) {
      caught = true;
    }

    checker.check(caught && ran == 4U + 1U, "nothing runs after a command that throws");
    checker.check(thrown.destroyed == 4U, "the commands before it are destroyed");
    chunk.reset();
    checker.check(thrown.alive == 0 && thrown.destroyed == kCommands,
                  "a reset destroys the others, and none twice");
  }
}

void checkMoveOnly(test::Checker& checker) {
  constexpr uint32t kValue = 42U;

  SwvkCsChunk       chunk;
  uint32t           result = 0U;
  auto command = [value = dakt::make_unique<uint32t>(kValue),
                  &result](SwvkContext*) mutable -> void { result = *dakt::exchange(value, {}); };

  checker.check(chunk.push(command), "there is room for the command");
  chunk.executeAll(nullptr);
  checker.check(result == kValue, "a command can hold and give away a move-only object");
}

/// @brief Structure of a data command that counts its life
struct TrackedValue {
    Tracked object;
    uint32t value = 0U;
};

void checkData(test::Checker& checker) {
  constexpr usize kStart = 3U;

  Counter         counter;
  SwvkCsChunk     chunk;
  Values          received;
  usize           calls = 0U;

  const auto Command    = [&received, &calls](SwvkContext*, dakt::span<TrackedValue> data) -> void {
    calls += 1U;

    for (const TrackedValue& entry : data) {
      received.push_back(entry.object.isValid() ? entry.value : ~0U);
    }
  };

  // Grows until the chunk is full
  auto             command = Command;
  SwvkCsDataBlock* pBlock  = chunk.pushCmd<TrackedValue>(command, kStart);
  checker.check(pBlock != nullptr && pBlock->count() == kStart, "a block has the initial count");

  for (uint32t i = 0U; i < kStart; i++) {
    construct(pBlock->at(i), TrackedValue{.object = Tracked(counter), .value = i});
  }

  checker.check(pBlock->at(0U) == pBlock->first(), "the first structure has index 0");

  uint32t count      = kStart;
  bool    contiguous = true;

  while (void* pStorage = chunk.pushData(*pBlock, 1U)) {
    contiguous = contiguous && pStorage == pBlock->at(count) && pBlock->count() == count + 1U;
    construct(pStorage, TrackedValue{.object = Tracked(counter), .value = count});
    count += 1U;
  }

  const usize Capacity =
    (kCsChunkSize - sizeof(SwvkCsDataCmd<decltype(command), TrackedValue>)) / sizeof(TrackedValue);
  checker.check(contiguous, "structures are added at the end of the block");
  checker.check(count == Capacity && pBlock->count() == Capacity, "a block can fill the chunk");
  checker.check(counter.alive == int64t{count}, "all structures exist");

  chunk.executeAll(nullptr);
  checker.check(calls == 1U && received == ascending(count), "one call gets all structures");
  checker.check(counter.alive == 0 && counter.destroyed == count, "each is destroyed once");

  // Limits of the initial allocation
  auto tooLarge = Command;
  auto overflow = Command;
  auto exact    = Command;
  checker.check(chunk.pushCmd<TrackedValue>(tooLarge, Capacity + 1U) == nullptr && chunk.empty(),
                "a block that is too large is rejected");
  checker.check(chunk.pushCmd<TrackedValue>(overflow, ~usize{0U}) == nullptr,
                "a size that overflows is rejected");

  pBlock = chunk.pushCmd<TrackedValue>(exact, Capacity);
  checker.check(pBlock != nullptr && chunk.pushData(*pBlock, 1U) == nullptr,
                "a block that exactly fits is accepted");

  for (uint32t i = 0U; i < Capacity; i++) {
    construct(pBlock->at(i), TrackedValue{.object = Tracked(counter), .value = i});
  }

  chunk.reset();
  checker.check(counter.alive == 0 && counter.destroyed == uint64t{count} * 2U && calls == 1U,
                "structures of a command that never ran are destroyed");

  // What the frontend does with draws: merge until there is another command
  uint32t draws   = 0U;
  auto    drawAll = [&draws](SwvkContext*, dakt::span<const Draw> data) -> void {
    for (const Draw& draw : data) {
      draws += draw.words.back();
    }
  };
  auto second = drawAll;
  pBlock      = chunk.pushCmd<Draw>(drawAll, 1U);
  construct(pBlock->first(),
            Draw{
             .words = {0U, 0U, 0U, 0U, 1U}
  });
  construct(chunk.pushData(*pBlock, 1U),
            Draw{
             .words = {0U, 0U, 0U, 0U, 2U}
  });
  pBlock = chunk.pushCmd<Draw>(second, 1U);
  construct(pBlock->first(),
            Draw{
             .words = {0U, 0U, 0U, 0U, 4U}
  });
  chunk.executeAll(nullptr);
  checker.check(draws == 1U + 2U + 4U, "blocks do not overlap");
}

void checkPool(test::Checker& checker) {
  Counter         counter;
  SwvkCsChunkPool pool;

  SwvkCsChunkRef  first   = pool.allocChunk();
  SwvkCsChunkRef  second  = pool.allocChunk();
  SwvkCsChunk*    pFirst  = first.operator->();
  SwvkCsChunk*    pSecond = second.operator->();
  checker.check(pFirst != pSecond && pFirst->empty(), "the pool gives out different chunks");

  auto command = [object = Tracked(counter)](SwvkContext*) -> void {};
  checker.check(first->push(command), "there is room for the command");

  // Moves
  SwvkCsChunkRef moved = dakt::move(first);
  checker.check(moved.operator->() == pFirst && counter.alive == 1, "a reference can be moved");
  second = dakt::move(moved);
  checker.check(second.operator->() == pFirst, "a reference can be replaced");

  SwvkCsChunkRef third = pool.allocChunk();
  checker.check(third.operator->() == pSecond, "the chunk that was replaced is reused");

  // Release
  second = SwvkCsChunkRef();
  checker.check(!second && counter.destroyed == 1U, "releasing a chunk destroys its commands");
  SwvkCsChunkRef fourth = pool.allocChunk();
  checker.check(static_cast<bool>(fourth) && fourth.operator->() == pFirst && fourth->empty(),
                "a released chunk is reused, and empty");
}

// The thread

/// @brief A device and a thread with a context
class Stream {

  public:
    explicit Stream(const Rc<SwvkDevice>& device)
        : m_context(makeRc<SwvkContext>(device))
        , m_thread(dakt::make_unique<SwvkCsThread>(device, m_context)) {}

    [[nodiscard]] auto thread() const noexcept -> SwvkCsThread& { return *m_thread; }
    [[nodiscard]] auto pool() noexcept -> SwvkCsChunkPool& { return m_pool; }
    [[nodiscard]] auto context() const noexcept -> SwvkContext* { return m_context.ptr(); }

    /// @returns A chunk with one command
    template <typename Cmd> [[nodiscard]] auto chunk(Cmd command) -> SwvkCsChunkRef {
      SwvkCsChunkRef result = m_pool.allocChunk();

      if (!result->push(command)) {
        throw SwvkError("A command does not fit into an empty chunk");
      }

      return result;
    }

    template <typename Cmd> auto dispatch(Cmd command) -> uint64t {
      return m_thread->dispatchChunk(chunk(dakt::move(command)));
    }

    template <typename Cmd> void inject(Cmd command) {
      m_thread->injectChunk(chunk(dakt::move(command)));
    }

    /// @brief Destroys the thread, which waits for it to end
    void stop() { m_thread.reset(); }

  private:
    SwvkCsChunkPool                m_pool;
    Rc<SwvkContext>                m_context;
    dakt::unique_ptr<SwvkCsThread> m_thread;
};

/// @brief Lets the worker wait until the test allows it to go on
class Gate {

  public:
    /// @brief Dispatches a chunk that waits, and returns once the worker executes it
    void close(Stream& stream) {
      stream.dispatch([this](SwvkContext*) -> void {
        m_entered->signal(1U);
        m_opened->wait(1U);
      });
      m_entered->wait(1U);
    }

    void open() { m_opened->signal(1U); }

    /// @returns The fence that is signaled when the gate opens
    [[nodiscard]] auto opened() const noexcept -> const Rc<sync::Fence>& { return m_opened; }

  private:
    Rc<sync::Fence> m_entered = makeRc<sync::Fence>();
    Rc<sync::Fence> m_opened  = makeRc<sync::Fence>();
};

void checkDispatch(test::Checker& checker, const Rc<SwvkDevice>& device) {
  constexpr uint32t kChunks   = 600U;
  constexpr uint32t kCommands = 3U;

  Stream            stream(device);
  Values            executed;
  bool              sequential  = true;
  bool              sameContext = true;

  checker.check(stream.thread().lastSequenceNumber() == 0U, "nothing was executed at first");
  stream.thread().synchronize(0U);
  stream.thread().synchronize(SwvkCsThread::kSynchronizeAll);

  for (uint32t i = 0U; i < kChunks; i++) {
    SwvkCsChunkRef chunk = stream.pool().allocChunk();

    for (uint32t j = 0U; j < kCommands; j++) {
      auto command = [&, value = (i * kCommands) + j](SwvkContext* context) -> void {
        executed.push_back(value);
        sameContext = sameContext && context == stream.context();
      };
      sequential = chunk->push(command) && sequential;
    }

    sequential = stream.thread().dispatchChunk(dakt::move(chunk)) == i + 1U && sequential;

    // At most this many are pending
    sequential =
      stream.thread().lastSequenceNumber() + SwvkCsThread::kMaxQueuedChunks >= i + 1U && sequential;
  }

  stream.thread().synchronize(SwvkCsThread::kSynchronizeAll);
  checker.check(sequential, "sequence numbers count the chunks, and few are pending");
  checker.check(stream.thread().lastSequenceNumber() == kChunks, "all chunks were executed");
  checker.check(sameContext && executed == ascending(usize{kChunks} * kCommands),
                "chunks run in the order they were dispatched");
}

constexpr uint32t kProducers      = 4U;
constexpr uint32t kProducerChunks = 8U;

/// @brief What one thread dispatches
struct Producer {
    /// Written by the worker. The producer may read it after it synchronized.
    Values                values;
    dakt::atomic<uint32t> failures = {0U};
};

/// @brief Dispatches chunks, and waits for every second one
void produce(Stream& stream, Producer& producer, Counter& counter) {
  for (uint32t i = 0U; i < kProducerChunks; i++) {
    const uint64t Sequence =
      stream.dispatch([&producer, i, object = Tracked(counter)](SwvkContext*) -> void {
        producer.values.push_back(i);
      });

    if (i % 2U == 0U) {
      stream.thread().synchronize(Sequence);
      producer.failures += stream.thread().lastSequenceNumber() >= Sequence ? 0U : 1U;
      producer.failures += producer.values.size() == i + 1U ? 0U : 1U;
    }
  }
}

void checkSynchronize(test::Checker& checker, const Rc<SwvkDevice>& device) {
  constexpr uint64t kTotal  = uint64t{kProducers} * kProducerChunks;

  bool              correct = true;
  bool              counted = true;

  for (uint32t round = 0U; round < kRounds; round++) {
    Counter                           counter;
    dakt::array<Producer, kProducers> producers;

    {
      Stream                          stream(device);
      dakt::array<Thread, kProducers> threads;

      for (usize i = 0U; i < threads.size(); i++) {
        threads[i] = Thread([&stream, &counter, &producer = producers[i]] -> void {
          produce(stream, producer, counter);
        });
      }

      dakt::ranges::for_each(threads, &Thread::join);

      stream.thread().synchronize(SwvkCsThread::kSynchronizeAll);
      counted = counted && stream.thread().lastSequenceNumber() == kTotal;
    }

    correct = correct && dakt::ranges::all_of(producers, [](const Producer& producer) -> bool {
                return producer.failures == 0U && producer.values == ascending(kProducerChunks);
              });
    counted = counted && counter.alive == 0 && counter.destroyed == kTotal;
  }

  checker.check(correct, "the chunks of each producer run in order, before synchronize returns");
  checker.check(counted, "every chunk of every producer is executed and destroyed once");
}

void checkInject(test::Checker& checker, const Rc<SwvkDevice>& device) {
  constexpr uint32t kDispatched = 100U;
  constexpr uint32t kInjected   = 200U;
  const Values      Expected    = {
   kInjected,
   kInjected + 1U,
   kDispatched,
   kInjected + 2U,
   kInjected + 3U,
   kDispatched + 1U,
  };

  bool ordered   = true;
  bool uncounted = true;

  for (uint32t round = 0U; round < kRounds; round++) {
    Stream     stream(device);
    Gate       gate;
    Values     executed;

    const auto Append = [&executed](uint32t value) -> auto {
      return [&executed, value](SwvkContext*) -> void { executed.push_back(value); };
    };

    gate.close(stream);

    // Injects two more while it runs, which overtake the next one that was dispatched
    stream.dispatch([&](SwvkContext*) -> void {
      executed.push_back(kDispatched);
      stream.inject(Append(kInjected + 2U));
      stream.inject(Append(kInjected + 3U));
    });
    stream.dispatch(Append(kDispatched + 1U));
    stream.inject(Append(kInjected));
    stream.inject(Append(kInjected + 1U));
    gate.open();

    stream.thread().synchronize(SwvkCsThread::kSynchronizeAll);
    ordered                    = ordered && executed == Expected;
    uncounted                  = uncounted && stream.thread().lastSequenceNumber() == 3U;

    // Wakes up a thread that is idle, with nothing dispatched
    const Rc<sync::Fence> Done = makeRc<sync::Fence>();
    stream.inject([Done](SwvkContext*) -> void { Done->signal(1U); });
    Done->wait(1U);
  }

  checker.check(ordered, "injected chunks run before dispatched ones, in order");
  checker.check(uncounted, "injected chunks have no sequence number");
}

void checkStop(test::Checker& checker, const Rc<SwvkDevice>& device) {
  constexpr uint32t kPending  = 20U;

  bool              destroyed = true;
  bool              dropped   = true;

  for (uint32t round = 0U; round < kRounds; round++) {
    Counter               counter;
    dakt::atomic<uint32t> ran = {0U};
    Stream                stream(device);

    {
      // The gate only opens once the destructor of the thread is running or about to
      Gate gate;
      gate.close(stream);

      for (uint32t i = 0U; i < kPending; i++) {
        const auto Make = [&counter, &ran] -> auto {
          return [object = Tracked(counter), &ran](SwvkContext*) -> void { ran += 1U; };
        };
        stream.dispatch(Make());
        stream.inject(Make());
      }

      Thread opener([&gate] -> void { gate.open(); });
      stream.stop();
      opener.join();
    }

    // Either the thread took all of them before it saw that it has to stop, or none
    dropped   = dropped && (ran == 0U || ran == kPending * 2U);
    destroyed = destroyed && counter.alive == 0 && counter.destroyed == uint64t{kPending} * 2U;
  }

  checker.check(dropped, "pending chunks run together or not at all");
  checker.check(destroyed, "pending commands are destroyed once when the thread stops");
}

template <typename Error>
void checkThrow(test::Checker& checker, const Rc<SwvkDevice>& device, const Error& error) {
  constexpr uint32t kPending = 10U;
  bool              correct  = true;

  for (uint32t round = 0U; round < kRounds; round++) {
    Counter               counter;
    dakt::atomic<uint32t> ran = {0U};

    {
      Stream     stream(device);
      Gate       gate;
      Gate       failure;

      const auto Make = [&counter, &ran] -> auto {
        return [object = Tracked(counter), &ran](SwvkContext*) -> void { ran += 1U; };
      };

      gate.close(stream);
      const uint64t Last    = stream.dispatch(Make());

      // Fails in the middle of a chunk
      SwvkCsChunkRef chunk  = stream.pool().allocChunk();
      auto           before = Make();
      auto           fail   = [object = Tracked(counter), &failure, &error](SwvkContext*) -> void {
        failure.open();
        throw Error(error);
      };
      auto after = Make();
      correct    = chunk->push(before) && chunk->push(fail) && chunk->push(after) && correct;
      stream.thread().dispatchChunk(dakt::move(chunk));

      for (uint32t i = 0U; i < kPending; i++) {
        stream.dispatch(Make());
      }

      gate.open();
      stream.thread().synchronize(Last);
      failure.opened()->wait(1U);

      // Chunks are still accepted, and never run
      correct = stream.dispatch(Make()) == Last + 1U + kPending + 1U && correct;
      stream.inject(Make());
      stream.stop();
    }

    correct =
      correct && ran == 2U && counter.alive == 0 && counter.destroyed == 1U + 3U + kPending + 2U;
  }

  checker.check(correct, "nothing runs after an exception, and every command is destroyed once");
}

void checkStats(test::Checker& checker, const Rc<SwvkDevice>& device) {
  constexpr uint32t kAttempts = 1'000U;

  uint64t           count     = 0U;
  bool              correct   = true;

  // The worker may be done before the wait starts, which then does not count
  for (uint32t i = 0U; i < kAttempts && count == 0U; i++) {
    const SwvkStatCounters Before = device->getStatCounters();
    Stream                 stream(device);
    Gate                   gate;

    gate.close(stream);
    const uint64t Last = stream.dispatch([](SwvkContext*) -> void {});
    Thread        opener([&gate] -> void { gate.open(); });
    stream.thread().synchronize(Last);
    stream.thread().synchronize(Last);
    stream.thread().synchronize(0U);
    opener.join();

    count   = device->getStatCounters().diff(Before).getCtr(SwvkStatCounter::kCsSyncCount);
    correct = correct && count <= 1U;
  }

  checker.check(correct && count == 1U, "only waits that were needed are counted");
}

/// @brief Records, dispatches, injects and synchronizes from several threads at once
void checkStress(test::Checker& checker, const Rc<SwvkDevice>& device) {
  constexpr uint32t     kChunks    = 2'000U;
  constexpr uint32t     kInjectors = 3U;

  Counter               counter;
  Values                executed;
  dakt::atomic<uint32t> injected = {0U};

  {
    Stream                          stream(device);
    dakt::array<Thread, kInjectors> threads;

    for (Thread& thread : threads) {
      thread = Thread([&stream, &injected, &counter] -> void {
        for (uint32t i = 0U; i < kChunks; i++) {
          stream.inject(
            [&injected, object = Tracked(counter)](SwvkContext*) -> void { injected += 1U; });

          if (i % 4U == 0U) {
            stream.thread().synchronize(stream.thread().lastSequenceNumber());
          }
        }
      });
    }

    for (uint32t i = 0U; i < kChunks; i++) {
      stream.dispatch(
        [&executed, i, object = Tracked(counter)](SwvkContext*) -> void { executed.push_back(i); });
    }

    for (Thread& thread : threads) {
      thread.join();
    }

    // Everything that was injected before this chunk runs before it or with it
    stream.dispatch([](SwvkContext*) -> void {});
    stream.thread().synchronize(SwvkCsThread::kSynchronizeAll);
    checker.check(executed == ascending(kChunks), "dispatched chunks keep their order");
    checker.check(injected == kChunks * kInjectors, "every injected chunk is executed");
  }

  checker.check(counter.alive == 0 && counter.destroyed == uint64t{kChunks} * (kInjectors + 1U),
                "every command is destroyed once");
}

auto run() -> int {
  test::Checker checker;

  checkOrder(checker);
  checkCapacity(checker);
  checkAlignment(checker);
  checkDestruction(checker);
  checkMoveOnly(checker);
  checkData(checker);
  checkPool(checker);

  fake::install();
  fake::reset();

  {
    const Rc<SwvkDevice> Device = fake::createDevice({});

    checkDispatch(checker, Device);
    checkSynchronize(checker, Device);
    checkInject(checker, Device);
    checkStop(checker, Device);
    checkThrow(checker, Device, SwvkError("expected by the test"));
    checkThrow(checker, Device, dakt::bad_alloc());
    checkStats(checker, Device);
    checkStress(checker, Device);
  }

  checker.check(fake::isClean(), "nothing is left behind");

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
