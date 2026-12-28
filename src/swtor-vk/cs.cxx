/// @file cs.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Command stream that hands work of the client API to the thread that owns the context
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <chrono>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/stats.hxx>
#include <util/env.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns Number of microseconds since @p start
auto elapsedTicks(HighResolutionClock::time_point start) noexcept -> uint64t {
  const auto Elapsed =
    dakt::chrono::duration_cast<dakt::chrono::microseconds>(HighResolutionClock::now() - start);
  return static_cast<uint64t>(Elapsed.count());
}

} // namespace

void SwvkCsChunk::executeAll(SwvkContext* context) {
  m_command_offset = 0U;

  while (m_head != nullptr) {
    // If this throws, the command is still in the list, and reset() destroys it
    SwvkCsCmd* pCommand = m_head;
    pCommand->exec(context);

    m_head = pCommand->next();
    dakt::destroy_at(pCommand);
  }

  m_next = &m_head;
}

void SwvkCsChunk::reset() noexcept {
  while (m_head != nullptr) {
    SwvkCsCmd* pCommand = m_head;

    m_head              = pCommand->next();
    dakt::destroy_at(pCommand);
  }

  m_next           = &m_head;
  m_command_offset = 0U;
}

auto SwvkCsChunkPool::allocChunk() -> SwvkCsChunkRef {
  dakt::unique_ptr<SwvkCsChunk> chunk;

  {
    const dakt::scoped_lock Lock(m_mutex);

    if (!m_chunks.empty()) {
      chunk = dakt::move(m_chunks.back());
      m_chunks.pop_back();
    }
  }

  if (chunk == nullptr) {
    chunk = dakt::make_unique<SwvkCsChunk>();
  }

  return {dakt::move(chunk), this};
}

void SwvkCsChunkPool::freeChunk(dakt::unique_ptr<SwvkCsChunk> chunk) noexcept {
  // Commands may release resources, which can take a while
  chunk->reset();

  try {
    const dakt::scoped_lock Lock(m_mutex);
    m_chunks.push_back(dakt::move(chunk));
  } catch (...) {
    dakt::terminate();
  }
}

SwvkCsThread::SwvkCsThread(Rc<SwvkDevice> device, Rc<SwvkContext> context)
    : m_device(dakt::move(device))
    , m_context(dakt::move(context))
    , m_thread([this] -> void { runWorker(); }) {
}

SwvkCsThread::~SwvkCsThread() {
  try {
    {
      const dakt::scoped_lock Lock(m_pending.mutex);
      m_progress.stopped.store(true);
    }

    m_pending.condOnAdd.notifyOne();
    m_thread.join();

    // The commands may use the context and the device until they are destroyed
    m_pending.dispatched.clear();
    m_pending.injected.clear();
  } catch (...) {
    // The thread would go on using this object
    dakt::terminate();
  }
}

auto SwvkCsThread::dispatchChunk(SwvkCsChunkRef&& chunk) -> uint64t {
  uint64t sequence = 0U;

  {
    const dakt::scoped_lock Lock(m_pending.mutex);
    sequence = m_pending.dispatchedSequence.load() + 1U;

    m_pending.dispatched.push_back({.chunk = dakt::move(chunk), .sequence = sequence});
    m_pending.dispatchedSequence.store(sequence);

    m_pending.condOnAdd.notifyOne();
  }

  if (sequence >= kMaxQueuedChunks) {
    synchronize(sequence - kMaxQueuedChunks, SwvkFrameWait::kBacklog);
  }

  return sequence;
}

void SwvkCsThread::injectChunk(SwvkCsChunkRef&& chunk) {
  const dakt::scoped_lock Lock(m_pending.mutex);

  m_pending.injected.push_back({.chunk = dakt::move(chunk), .sequence = 0U});
  m_pending.condOnAdd.notifyOne();

  // The worker checks this flag after executing any chunk, without additional lock contention
  m_progress.hasInjected.store(true);
}

void SwvkCsThread::synchronize(uint64t sequence, SwvkFrameWait reason) {
  // Avoid locking if we know the sync is a no-op, may reduce overhead if this is being called
  // frequently
  if (sequence <= m_progress.executedSequence.load()) {
    return;
  }

  // We don't need to lock the queue here: if synchronization happens while another thread is
  // submitting then there is an inherent race anyway
  if (sequence == kSynchronizeAll) {
    sequence = m_pending.dispatchedSequence.load();
  }

  const auto Start = HighResolutionClock::now();

  {
    dakt::unique_lock lock(m_progress.mutex);
    m_pending.condOnSync.wait(
      lock, [this, sequence] -> bool { return m_progress.executedSequence.load() >= sequence; });
  }

  m_device->addStatCtr(SwvkStatCounter::kCsSyncCount, 1U);
  m_device->addStatCtr(SwvkStatCounter::kCsSyncTicks, elapsedTicks(Start));
  m_device->frameLog().addWait(reason, Start.time_since_epoch().count());
}

void SwvkCsThread::takeQueues(Queue& dispatched, Queue& injected) {
  dakt::unique_lock lock(m_pending.mutex);

  if (!hasWork()) [[unlikely]] {
    const auto Start = HighResolutionClock::now();
    m_pending.condOnAdd.wait(lock, [this] -> bool { return hasWork(); });
    m_device->addStatCtr(SwvkStatCounter::kCsIdleTicks, elapsedTicks(Start));
  }

  dispatched.swap(m_pending.dispatched);
  injected.swap(m_pending.injected);
  m_progress.hasInjected.store(false);
}

void SwvkCsThread::execute(QueuedChunk& entry) {
  m_context->addStatCtr(SwvkStatCounter::kCsChunkCount, 1U);
  entry.chunk->executeAll(m_context.ptr());

  if (entry.sequence != 0U) {
    const dakt::scoped_lock Lock(m_progress.mutex);
    m_progress.executedSequence.store(entry.sequence);
    m_pending.condOnSync.notifyAll();
  }

  // Give the chunk back right away, so that it can be reused
  entry.chunk = SwvkCsChunkRef();
}

void SwvkCsThread::runWorker() {
  env::setThreadName("swvk-cs");

  // Local queues: swapping them with the shared ones reduces lock contention
  Queue dispatched;
  Queue injected;

  try {
    while (!m_progress.stopped.load()) {
      takeQueues(dispatched, injected);

      usize dispatchedIndex = 0U;
      usize injectedIndex   = 0U;

      while (injectedIndex < injected.size() || dispatchedIndex < dispatched.size()) {
        // Pick up chunks that were injected in the meantime, to keep their latency low
        if (injectedIndex >= injected.size() && m_progress.hasInjected.load()) {
          injected.clear();
          injectedIndex = 0U;

          const dakt::scoped_lock Lock(m_pending.mutex);
          injected.swap(m_pending.injected);
          m_progress.hasInjected.store(false);
        }

        // Injected chunks go first
        if (injectedIndex < injected.size()) {
          execute(injected[injectedIndex++]);
        } else {
          execute(dispatched[dispatchedIndex++]);
        }
      }

      dispatched.clear();
      injected.clear();
    }
  } catch (const dakt::exception& e) {
    Logger::error("Exception on CS thread!");
    Logger::error(e.what());
  }
}

DAKTLIB_END_NAMESPACE_SWVK
