/// @file frame_diagnostics.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Whose time a frame took: every call of the application, the gaps between them, and what
///        was created
/// @version 0.1
/// @date 2026-12-29

#ifndef SWVK_SWTOR_VK_FRAME_DIAGNOSTICS_HXX
#define SWVK_SWTOR_VK_FRAME_DIAGNOSTICS_HXX

#include <core/config>

#include <array>
#include <atomic>
#include <deque>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <intrin.h>
#include <swtor-vk/frame_calls.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/stall_sampler.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief What may happen in a frame, on any thread
enum class SwvkFrameEvent : uint8t {
  kTexture,      ///< A texture was created
  kTarget,       ///< A render target or depth buffer was created
  kSurface,      ///< Another surface was created
  kBuffer,       ///< A vertex or index buffer was created
  kShader,       ///< A shader was created
  kPipelineLink, ///< A pipeline was linked from finished libraries, by the thread that draws
  kPipelineWait, ///< The thread that draws had to compile, or to wait for a worker that does
  kMemory,       ///< The driver was asked for a block of memory
  kMemoryFree,   ///< A block of memory went back to the driver
  kReset,        ///< The device was reset
  kSwapChain,    ///< The Vulkan swap chain was created again
  kDlaaModel,    ///< The model of DLAA was changed, created or released
  kDlaaHistory,  ///< DLAA forgot the frames before
  kCount,
};

inline constexpr usize kFrameEventCount = static_cast<usize>(SwvkFrameEvent::kCount);

/// @brief Kinds of data that are copied for the GPU
enum class SwvkFrameUpload : uint8t {
  kBuffer,
  kTexture,
  kCount,
};

inline constexpr usize kFrameUploadCount = static_cast<usize>(SwvkFrameUpload::kCount);

/// @brief One event
struct SwvkFrameEventInfo {
    SwvkFrameEvent event        = SwvkFrameEvent::kCount;
    bool           isGameThread = false; ///< Whether the thread that presents did it
    int64t         start        = 0;     ///< In the time of @ref SwvkFrameLog::now
    int64t         duration     = 0;     ///< In nanoseconds
    uint64t        bytes        = 0U;
    dakt::string   text;                 ///< Size, format or names of shaders
};

/// @brief Sums of the events of one kind
struct SwvkFrameEventSum {
    uint32t count    = 0U;
    uint64t bytes    = 0U;
    int64t  duration = 0;
};

/// @brief Time in one of the calls
///
/// A present that began in the frame before has time, but does not count.
struct SwvkFrameCallSum {
    uint64t ticks = 0U;
    uint32t count = 0U;
};

/// @brief Time between two calls, or in one. In clock cycles.
struct SwvkFrameSpan {
    uint64t       ticks  = 0U;
    uint64t       start  = 0U;
    SwvkFrameCall before = SwvkFrameCall::kNone; ///< The call before a gap, or the call itself
    SwvkFrameCall after  = SwvkFrameCall::kNone; ///< The call after a gap
};

/// @brief Calls of one kind by a thread that does not present. In clock cycles.
struct SwvkFrameOtherCall {
    uint32t       thread = 0U;
    SwvkFrameCall call   = SwvkFrameCall::kNone;
    uint32t       count  = 0U;
    uint64t       ticks  = 0U; ///< Time in all of them
    uint64t       first  = 0U; ///< Begin of the first one
    uint64t       last   = 0U; ///< End of the last one
};

/// @brief What was recorded about one frame
///
/// A frame goes from the present in one call of Present to that in the next one, like the times of
/// @ref SwvkFrameRecord. So a call of Present belongs to two frames.
struct SwvkFrameDetails {
    SwvkFrameRecord                                record;
    uint64t                                        beginTick = 0U;
    uint64t                                        endTick   = 0U;

    dakt::array<SwvkFrameCallSum, kFrameCallCount> calls;
    /// The two longest gaps, the longest first
    dakt::array<SwvkFrameSpan, 2U> gaps;
    SwvkFrameSpan                  longestCall;

    /// Calls that other threads began
    uint32t otherThreadCalls = 0U;
    /// Calls that other threads have ended
    dakt::vector<SwvkFrameOtherCall> otherCalls;
    uint32t                          pageFaults                 = 0U;
    bool                             isMarked                   = false;
    /// Whether the GPU is done with it, so that the record is complete
    bool                                             isFinished = false;

    dakt::array<uint64t, kFrameUploadCount>          uploads    = {};
    dakt::array<SwvkFrameEventSum, kFrameEventCount> eventSums;
    /// The first ones. The sums count all of them.
    dakt::vector<SwvkFrameEventInfo> events;
};

/// @brief What to record, and where to
struct SwvkFrameDiagnosticsOptions {
    static constexpr double kDefaultMinimum = 20.0;
    static constexpr double kDefaultFactor  = 2.5;
    /// The pause key
    static constexpr int kDefaultKey        = 0x13;

    dakt::string         path;
    /// Shortest time of a hitch in milliseconds
    double minimum = kDefaultMinimum;
    /// Shortest time of a hitch, relative to the median of the frames before
    double factor  = kDefaultFactor;
    /// Virtual key code of the marker, 0 for none
    int key        = kDefaultKey;

    /// @brief Reads the environment variables
    /// @returns Nothing if @c SWVK_HITCH_LOG is not set
    [[nodiscard]] static auto fromEnvironment() -> dakt::optional<SwvkFrameDiagnosticsOptions>;
};

/// @brief Finds the code of a key
/// @param name @c pause, @c scroll, @c insert, @c f1 to @c f24, @c none, or a number
/// @returns The virtual key code, 0 for none, or nothing if there is no such key
[[nodiscard]] auto parseMarkerKey(dakt::string_view name) -> dakt::optional<int>;

/// @brief Finds the frames that took too long, and writes them and their neighbors to the file
///
/// Not thread-safe. The file has one JSON object per line, see docs/D3D9_HANDOFF.md, "Frame-time
/// diagnostics".
class SwvkHitchWriter {

  public:
    /// Frames that are kept in memory
    static constexpr usize kKeptFrames        = 600U;
    /// Frames whose median is the measure
    static constexpr usize kMedianFrames      = 120U;
    /// Frames that are written before and after a hitch
    static constexpr usize kFramesAround      = 10U;
    /// Frames that are written after a marker. Before it, all that are kept are.
    static constexpr usize kFramesAfterMarker = 60U;

    explicit SwvkHitchWriter(const SwvkFrameDiagnosticsOptions& options);

    [[nodiscard]] auto isOpen() const noexcept -> bool { return m_is_open; }

    /// @brief Writes the line that begins a session
    /// @param device Name of the graphics card
    /// @param driver Version of the driver
    void begin(dakt::string_view device, dakt::string_view driver);

    /// @brief Finds out how precise timed waits of this process are, for the next summary
    ///
    /// Windows only tells the resolution of the whole system, which it does not grant to every
    /// process. So this sleeps, for up to 0.1 s.
    void measureTimer();

    /// @returns Whether @ref measureTimer has to be called: at first, and shortly before a summary
    [[nodiscard]] auto isTimerDue() const noexcept -> bool;

    /// @brief Takes a frame. They have to come in order.
    /// @param nsPerTick Duration of a clock cycle
    void add(dakt::unique_ptr<SwvkFrameDetails> frame, double nsPerTick);

    /// @brief Writes the names and sizes of the modules of this process that were not written yet
    void writeModules();

    /// @brief Writes what was found out about a stall. Before the first one come the modules.
    /// @param nsPerTick Duration of a clock cycle
    void addStall(const SwvkStallReport& stall, double nsPerTick);

    /// @brief Hands what was written to the system
    void flush();

    /// @brief Writes the summary of the frames since the last one
    void writeSummary();

  private:
    struct KeptFrame {
        dakt::unique_ptr<SwvkFrameDetails> details;
        double                             time      = 0.0; ///< In milliseconds
        double                             median    = 0.0;
        double                             nsPerTick = 0.0;
        bool                               isHitch   = false;
    };

    double                 m_minimum;
    double                 m_factor;
    dakt::ofstream         m_file;
    bool                   m_is_open = false;
    uint64t                m_written = 0U;

    dakt::deque<KeptFrame> m_frames;
    /// Frames at the end of @ref m_frames that were not written
    usize m_unwritten = 0U;
    /// Frames still to be written because of an earlier one
    usize m_wanted    = 0U;

    /// Times of the last frames, and the same in ascending order
    dakt::deque<double>  m_recent;
    dakt::vector<double> m_sorted;

    int64t               m_first_time   = 0;
    int64t               m_last_time    = 0;
    int64t               m_summary_time = 0;
    dakt::vector<double> m_summary;
    uint32t              m_summary_hitches = 0U;
    /// What Windows says, and how long the shortest wait really takes. In milliseconds.
    double m_timer_period                  = 0.0;
    double m_shortest_wait                 = 0.0;
    /// Modules that the file has
    dakt::unordered_set<dakt::string> m_modules;

    [[nodiscard]] auto                getMedian() const noexcept -> double;
    void                              addTime(double time);
    void                              writeKept(usize count);
    void                              writeFrame(const KeptFrame& frame);
    void                              writeMarker(const KeptFrame& frame);
    void                              writeLine(const dakt::string& line);
};

/// @brief Records whose time it was
///
/// Only there with the environment variable @c SWVK_HITCH_LOG. The thread that presents adds up its
/// calls without a lock. A thread of its own looks at the frames and writes the file, so that
/// neither a write nor the search for hitches happens on a thread that a frame waits for.
class SwvkFrameDiagnostics {

  public:
    /// Events of a frame that are kept one by one
    static constexpr usize kMaxEvents = 128U;

    /// @param device Name of the graphics card
    /// @param driver Version of the driver
    /// @returns The diagnostics, or null if nobody has asked for them or the file cannot be written
    [[nodiscard]] static auto create(dakt::string_view device, dakt::string_view driver)
      -> dakt::unique_ptr<SwvkFrameDiagnostics>;

    SwvkFrameDiagnostics(const SwvkFrameDiagnosticsOptions& options,
                         dakt::string_view                  device,
                         dakt::string_view                  driver);
    /// @brief Writes what is left
    ~SwvkFrameDiagnostics();

    SwvkFrameDiagnostics(const SwvkFrameDiagnostics&)                                  = delete;
    SwvkFrameDiagnostics(SwvkFrameDiagnostics&&)                                       = delete;
    auto               operator=(const SwvkFrameDiagnostics&) -> SwvkFrameDiagnostics& = delete;
    auto               operator=(SwvkFrameDiagnostics&&) -> SwvkFrameDiagnostics&      = delete;

    [[nodiscard]] auto isOpen() const noexcept -> bool { return m_writer.isOpen(); }

    /// @brief Notes the begin of a call. Calls within a call belong to it.
    void enter(SwvkFrameCall call) noexcept {
      if (!isGameThread()) [[unlikely]] {
        enterOther(call);
        return;
      }

      m_depth += 1U;

      if (m_depth != 1U) {
        return;
      }

      m_call_start = __rdtsc();
      m_stalls->end(SwvkStallPlace::kGame);
      const uint64t Gap = m_call_start - m_last_end;

      if (Gap > m_current->gaps[1U].ticks) [[unlikely]] {
        addGap(Gap, call);
      }

      m_call                                            = call;
      m_current->calls[static_cast<usize>(call)].count += 1U;
    }

    /// @brief Notes the end of the last call that began
    void leave() noexcept {
      if (!isGameThread()) [[unlikely]] {
        leaveOther();
        return;
      }

      if (m_depth == 0U) [[unlikely]] {
        return;
      }

      m_depth -= 1U;

      if (m_depth == 0U) {
        endCall(__rdtsc());
        m_stalls->begin(SwvkStallPlace::kGame, m_frame_id, m_last_end);
      }
    }

    /// @brief Notes an event that ends now. For any thread.
    /// @param start When it began, from @ref SwvkFrameLog::now
    void addEvent(SwvkFrameEvent event, int64t start, uint64t bytes, dakt::string text);

    /// @brief Counts data that is copied for the GPU. For any thread.
    void addUpload(SwvkFrameUpload upload, uint64t bytes) noexcept {
      m_uploads.at(static_cast<usize>(upload)).fetch_add(bytes, dakt::memory_order_relaxed);
    }

    /// @brief Ends the frame, on the thread that presents, and looks at the key of the marker
    /// @param record What the log of the frames knows about it so far
    void endFrame(const SwvkFrameRecord& record);

    /// @brief Takes the complete record of a frame. For the thread that waits for the GPU.
    void finishFrame(const SwvkFrameRecord& record);

    /// @brief Does what the key does: marks the current frame
    void mark() noexcept { m_current->isMarked = true; }

    /// @returns What watches the threads
    [[nodiscard]] auto stalls() noexcept -> SwvkStallSampler& { return *m_stalls; }

    /// @brief Hands the finished frames to the writer. Its thread does this all the time.
    /// @param all Whether to take those as well that the GPU is not done with
    void drain(bool all);

  private:
    /// @brief A call of another thread that is not over
    struct OtherThread {
        uint32t       thread = 0U;
        uint32t       depth  = 0U;
        SwvkFrameCall call   = SwvkFrameCall::kNone;
        uint64t       start  = 0U;
    };

    // Thread that presents
    dakt::atomic<uint32t>              m_thread     = {0U};
    uint32t                            m_depth      = 0U;
    SwvkFrameCall                      m_call       = SwvkFrameCall::kNone;
    SwvkFrameCall                      m_last_call  = SwvkFrameCall::kNone;
    uint64t                            m_call_start = 0U;
    uint64t                            m_last_end   = 0U;
    dakt::unique_ptr<SwvkFrameDetails> m_current;
    int                                m_key                            = 0;
    bool                               m_is_key_down                    = false;
    uint32t                            m_page_faults                    = 0U;
    /// The frame that is not over yet
    uint64t m_frame_id                                                  = 0U;

    // All threads
    dakt::atomic<uint32t>                                 m_other_calls = {0U};
    dakt::array<dakt::atomic<uint64t>, kFrameUploadCount> m_uploads     = {};

    /// Nearly all calls come from the thread that presents, so the others can share a lock
    Mutex                                            m_other_mutex;
    dakt::vector<OtherThread>                        m_other_threads;
    dakt::vector<SwvkFrameOtherCall>                 m_other_sums;

    Mutex                                            m_event_mutex;
    dakt::array<SwvkFrameEventSum, kFrameEventCount> m_event_sums;
    dakt::vector<SwvkFrameEventInfo>                 m_events;

    // Frames on their way to the writer
    Mutex                                           m_frame_mutex;
    dakt::deque<dakt::unique_ptr<SwvkFrameDetails>> m_frames;

    // Writer
    uint64t           m_first_tick = 0U;
    int64t            m_first_time = 0;
    Mutex             m_writer_mutex;
    SwvkHitchWriter   m_writer;
    Mutex             m_stop_mutex;
    ConditionVariable m_stop_condition;
    bool              m_is_stopped = false;
    Thread            m_writer_thread;

    /// Has cache lines of its own
    dakt::unique_ptr<SwvkStallSampler> m_stalls;

    [[nodiscard]] auto                 isGameThread() const noexcept -> bool {
      return m_thread.load(dakt::memory_order_relaxed) == this_thread::getId();
    }

    void endCall(uint64t now) noexcept {
      const uint64t Ticks                                 = now - m_call_start;
      m_current->calls[static_cast<usize>(m_call)].ticks += Ticks;

      if (Ticks > m_current->longestCall.ticks) [[unlikely]] {
        m_current->longestCall = {.ticks = Ticks, .start = m_call_start, .before = m_call};
      }

      m_last_call = m_call;
      m_last_end  = now;
    }

    void addGap(uint64t ticks, SwvkFrameCall call) noexcept;
    void enterOther(SwvkFrameCall call) noexcept;
    void leaveOther() noexcept;
    /// @returns What @ref leaveOther has added up, which begins anew
    [[nodiscard]] auto takeOtherCalls(uint32t gameThread) -> dakt::vector<SwvkFrameOtherCall>;
    [[nodiscard]] auto isMarkerPressed() noexcept -> bool;
    void               runWriter();
};

/// @brief Measures the call that it lives in
class SwvkFrameCallTimer {

  public:
    /// @param diagnostics Null to do nothing
    SwvkFrameCallTimer(SwvkFrameDiagnostics* diagnostics, SwvkFrameCall call) noexcept
        : m_diagnostics(diagnostics) {
      if (m_diagnostics != nullptr) [[unlikely]] {
        m_diagnostics->enter(call);
      }
    }

    ~SwvkFrameCallTimer() {
      if (m_diagnostics != nullptr) [[unlikely]] {
        m_diagnostics->leave();
      }
    }

    SwvkFrameCallTimer(const SwvkFrameCallTimer&)                    = delete;
    SwvkFrameCallTimer(SwvkFrameCallTimer&&)                         = delete;
    auto operator=(const SwvkFrameCallTimer&) -> SwvkFrameCallTimer& = delete;
    auto operator=(SwvkFrameCallTimer&&) -> SwvkFrameCallTimer&      = delete;

  private:
    SwvkFrameDiagnostics* m_diagnostics;
};

/// @brief Reports an event that takes as long as this object lives
class SwvkFrameEventTimer {

  public:
    /// @param diagnostics Null to do nothing
    /// @param text Description, which has to outlive this object
    SwvkFrameEventTimer(SwvkFrameDiagnostics* diagnostics,
                        SwvkFrameEvent        event,
                        dakt::string_view     text) noexcept
        : m_diagnostics(diagnostics)
        , m_event(event)
        , m_start(diagnostics != nullptr ? SwvkFrameLog::now() : 0)
        , m_text(text) {}

    ~SwvkFrameEventTimer();

    SwvkFrameEventTimer(const SwvkFrameEventTimer&)                    = delete;
    SwvkFrameEventTimer(SwvkFrameEventTimer&&)                         = delete;
    auto operator=(const SwvkFrameEventTimer&) -> SwvkFrameEventTimer& = delete;
    auto operator=(SwvkFrameEventTimer&&) -> SwvkFrameEventTimer&      = delete;

  private:
    SwvkFrameDiagnostics* m_diagnostics;
    SwvkFrameEvent        m_event;
    int64t                m_start;
    dakt::string_view     m_text;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_FRAME_DIAGNOSTICS_HXX
