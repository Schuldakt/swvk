/// @file stall_sampler.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Looks at a thread from outside while it does not come back: where it is, and who else
/// works
/// @version 0.1
/// @date 2026-12-29

#ifndef SWVK_SWTOR_VK_STALL_SAMPLER_HXX
#define SWVK_SWTOR_VK_STALL_SAMPLER_HXX

#include <core/config>

#include <array>
#include <atomic>
#include <string>
#include <vector>

#include <com/include.hxx>
#include <intrin.h>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief What is watched. Each belongs to one thread at a time.
enum class SwvkStallPlace : uint8t {
  kGame,    ///< The thread that presents, between two calls to us
  kPresent, ///< The submission queue, in a present
  kCount,
};

inline constexpr usize kStallPlaceCount = static_cast<usize>(SwvkStallPlace::kCount);

/// @brief One look at the thread
struct SwvkStallSample {
    uint64t ticks  = 0U; ///< Since the begin of the stall, in clock cycles
    /// @c KTHREAD_STATE, 5 is waiting
    uint32t state  = 0U;
    /// @c KWAIT_REASON, only means something while the thread waits
    uint32t reason = 0U;
    /// Return addresses as module and offset, the innermost first
    dakt::vector<dakt::string> stack;
};

/// @brief One look at another thread that worked during the stall
struct SwvkStallWorker {
    /// The stack has the begins of the functions, not the places in them
    SwvkStallSample look;
    uint32t         thread = 0U;
    uint64t         ran    = 0U; ///< Its processor time since the look before, in clock cycles
    uint64t         span   = 0U; ///< Time since the look before, in clock cycles
};

/// @brief A thread of this process that ran meanwhile
struct SwvkStallThread {
    uint32t      id     = 0U;
    uint64t      cycles = 0U; ///< Processor time from the first look to the end
    dakt::string name;        ///< Empty if it has none
    dakt::string start;       ///< The function it began with, as module and offset
};

/// @brief A module that a stack goes through
struct SwvkStallModule {
    dakt::string name;
    /// Size in memory, to find out whether a file is still the same
    uint32t size = 0U;
};

/// @brief What was found out about one stall
struct SwvkStallReport {
    SwvkStallPlace place                     = SwvkStallPlace::kGame;
    uint64t        frameId                   = 0U; ///< The frame it belongs to
    int64t         end                       = 0;  ///< In the time of @ref SwvkFrameLog::now
    uint64t        ticks                     = 0U; ///< Duration in clock cycles
    uint64t        seenTicks                 = 0U; ///< From the first look to the end
    uint64t        processCycles             = 0U; ///< Of all threads of this process
    uint64t        otherCycles               = 0U; ///< Of all other programs, and of Windows
    uint64t        reads                     = 0U; ///< Read operations of this process
    uint64t        readBytes                 = 0U;
    uint32t        pageFaults                = 0U;
    /// Page faults that went to the disk, at most. Zero means that there were none.
    uint32t                       hardFaults = 0U;

    dakt::vector<SwvkStallSample> samples;
    dakt::vector<SwvkStallWorker> workers; ///< Only for @ref SwvkStallPlace::kGame
    dakt::vector<SwvkStallThread> threads; ///< The busiest ones first
    dakt::vector<SwvkStallModule> modules;
};

/// @brief Watches threads, and looks at one that has been away for too long
///
/// The watched thread only stores a time. Everything else is done by a thread of this object: it
/// stops the other one for some microseconds, copies its registers and its stack, and lets it go
/// on. While the other thread is stopped, nothing is allocated and no lock is taken that it could
/// have. The stack is only read after that, from the copy.
///
/// The thread of the game often waits for another one. So during its stalls, the threads that run
/// most are looked at every 2 ms in the same way, except for our own.
class SwvkStallSampler {

  public:
    /// Shortest stall that is looked at, in milliseconds. A frame at 180 Hz takes 5.6.
    static constexpr double kThreshold = 8.0;

    SwvkStallSampler();
    ~SwvkStallSampler();

    SwvkStallSampler(const SwvkStallSampler&)                    = delete;
    SwvkStallSampler(SwvkStallSampler&&)                         = delete;
    auto operator=(const SwvkStallSampler&) -> SwvkStallSampler& = delete;
    auto operator=(SwvkStallSampler&&) -> SwvkStallSampler&      = delete;

    /// @brief Begins to watch the calling thread
    /// @param tick The time, from @c __rdtsc
    void begin(SwvkStallPlace place, uint64t frameId, uint64t tick) noexcept {
      Watch& watch = m_watches[static_cast<usize>(place)];

      if (watch.thread.load(dakt::memory_order_relaxed) != this_thread::getId()) [[unlikely]] {
        setThread(watch);
      }

      watch.frameId.store(frameId, dakt::memory_order_relaxed);
      watch.since.store(tick, dakt::memory_order_release);
    }

    /// @brief The thread is back
    void end(SwvkStallPlace place) noexcept {
      m_watches[static_cast<usize>(place)].since.store(0U, dakt::memory_order_release);
    }

    /// @brief Makes sure that the calling thread is never stopped while another one is watched
    void exclude() noexcept { m_excluded.store(this_thread::getId(), dakt::memory_order_relaxed); }

    /// @returns The stalls that are over, and forgets them
    [[nodiscard]] auto take() -> dakt::vector<SwvkStallReport>;

  private:
    static constexpr usize kCacheLine = 64U;

    /// @brief What the watched thread writes. A cache line of its own.
    struct alignas(kCacheLine) Watch {
        dakt::atomic<uint64t> since   = {0U}; ///< 0 while there is nothing to watch
        dakt::atomic<uint64t> frameId = {0U};
        dakt::atomic<uint32t> thread  = {0U};

        /// Protects the rest. The watched thread is only stopped by whoever has it.
        Mutex   mutex;
        HANDLE  handle    = nullptr;
        uint64t stackHigh = 0U;
    };

    class Observer;

    dakt::array<Watch, kStallPlaceCount> m_watches;
    dakt::atomic<bool>                   m_is_stopped = {false};
    dakt::atomic<uint32t>                m_excluded   = {0U};

    Mutex                                m_report_mutex;
    dakt::vector<SwvkStallReport>        m_reports;

    Thread                               m_thread;

    static void                          setThread(Watch& watch) noexcept;
    void                                 run();
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_STALL_SAMPLER_HXX
