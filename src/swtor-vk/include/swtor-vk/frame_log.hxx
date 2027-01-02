/// @file frame_log.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the thread of the game waited for in each frame, and when each frame was done
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_SWTOR_VK_FRAME_LOG_HXX
#define SWVK_SWTOR_VK_FRAME_LOG_HXX

#include <core/config>

#include <array>
#include <atomic>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief What the thread that presents may wait for inside of the DLL
enum class SwvkFrameWait : uint8t {
  kBacklog,    ///< Too many chunks are queued for the CS thread
  kCommands,   ///< The CS thread has to execute certain commands
  kResource,   ///< The GPU still uses a resource that is locked
  kUpload,     ///< Too much memory for uploads is in flight
  kImage,      ///< The swap chain has no image yet, or the last present is not through
  kLatency,    ///< Too many frames are queued
  kSubmission, ///< Commands have to arrive at the queue of the device
  kCreation,   ///< The driver creates images or buffers. Other threads may keep its locks.
  kCount,
};

/// @brief Why the commands so far were submitted
enum class SwvkFrameFlush : uint8t {
  kRenderTarget, ///< Another first render target
  kEndScene,     ///< End of the scene
  kCapacity,     ///< A long list of commands without any better place
  kPresent,      ///< The rest of the frame
  kWait,         ///< Somebody has to wait for the GPU, or upload memory is short
  kOther,        ///< Uploads, queries, another depth buffer or a flush by the application
  kCount,
};

inline constexpr usize kFrameWaitCount  = static_cast<usize>(SwvkFrameWait::kCount);
inline constexpr usize kFrameFlushCount = static_cast<usize>(SwvkFrameFlush::kCount);

/// Names of @ref SwvkFrameWait, in its order
inline constexpr dakt::array<dakt::string_view, kFrameWaitCount> kFrameWaitNames = {
 "backlog", "commands", "resource", "upload", "image", "latency", "submission", "creation"};

/// @brief One frame
///
/// Goes with the image from the thread that presents to the CS thread and through both threads of
/// the submission queue. Each writes its part, so nothing is shared. Times are in nanoseconds.
struct SwvkFrameRecord {
    uint64t frameId                                  = 0U;

    // Thread that presents
    int64t                                begin      = 0;  ///< The last call of Present
    int64t                                end        = 0;  ///< This call of Present
    uint64t                               cycles     = 0U; ///< Processor time, in clock cycles
    uint64t                               wallCycles = 0U; ///< The same clock, for all of the frame
    dakt::array<int64t, kFrameWaitCount>  waitTime   = {};
    dakt::array<uint32t, kFrameWaitCount> waitCount  = {};
    dakt::array<uint32t, kFrameFlushCount> flushes   = {};
    int64t                                 longestWait   = 0;  ///< Time of the longest wait
    int64t                                 longestWaitAt = 0;  ///< When it began
    uint32t                                processor     = 0U; ///< Logical processor it ran on
    uint32t                                backlog = 0U; ///< Chunks the CS thread has not executed

    // Only measured if there is a file to write to, and 0 in most frames
    int64t  drawTime                               = 0; ///< In indexed draws
    int64t  clockProbe                             = 0; ///< For a fixed amount of arithmetic
    int64t  cacheProbe                             = 0; ///< For a fixed number of cache misses
    int64t  kernelTime    = 0;  ///< Of the thread so far, inside of the system
    uint32t pageFaults    = 0U; ///< Of the process so far

    // The other threads
    int64t  executed      = 0;  ///< The CS thread is done with the frame
    uint64t csCycles      = 0U; ///< Its processor time so far
    int64t  shaderWait    = 0;  ///< Time it waited for shaders of draws
    int64t  presented     = 0;  ///< The image was handed to the display, and there is a next one
    // Parts of the time between the CS thread and @ref presented
    int64t presentHeld    = 0; ///< Our own wait until the GPU is done with the frame
    int64t presentCall    = 0; ///< The call itself
    int64t presentFence   = 0; ///< Until the driver is done with an earlier present
    int64t presentAcquire = 0; ///< Until there is a next image
    int64t completed      = 0; ///< The GPU is done with the frame
};

/// @brief Sums of the frames so far
struct SwvkFrameTotals {
    uint64t                                frames     = 0U;
    int64t                                 time       = 0;
    int64t                                 longest    = 0;
    uint64t                                longestId  = 0U;
    uint64t                                cycles     = 0U;
    uint64t                                wallCycles = 0U;
    dakt::array<int64t, kFrameWaitCount>   waitTime   = {};
    dakt::array<uint64t, kFrameWaitCount>  waitCount  = {};
    dakt::array<int64t, kFrameWaitCount>   waitMax    = {}; ///< In one frame
    dakt::array<uint64t, kFrameFlushCount> flushes    = {};
    int64t                                 shaderWait = 0;

    /// @brief Adds a frame
    void add(const SwvkFrameRecord& record) noexcept;
};

/// @brief Describes one frame in a line for the log
[[nodiscard]] auto describeFrame(const SwvkFrameRecord& record) -> dakt::string;

/// @brief Describes the frames so far in a line for the log
[[nodiscard]] auto describeFrames(const SwvkFrameTotals& totals) -> dakt::string;

/// @brief Collects the frames
///
/// Always on: it costs two system calls per frame. The log gets a line for each very slow frame
/// and one with the sums when the device is destroyed. With the path of a file in the environment
/// variable @c SWVK_FRAME_LOG, all frames are written there, with some more numbers.
class SwvkFrameLog {

  public:
    /// @brief Opens the file if there is a path in the environment
    SwvkFrameLog();
    /// @brief Logs the sums
    ~SwvkFrameLog();

    SwvkFrameLog(const SwvkFrameLog&)                    = delete;
    SwvkFrameLog(SwvkFrameLog&&)                         = delete;
    auto operator=(const SwvkFrameLog&) -> SwvkFrameLog& = delete;
    auto operator=(SwvkFrameLog&&) -> SwvkFrameLog&      = delete;

    /// @returns The time in nanoseconds, from any point in the past
    [[nodiscard]] static auto now() noexcept -> int64t;

    /// @brief Adds the time since @p start to the current frame
    ///
    /// Does nothing on other threads than the one that presents.
    void addWait(SwvkFrameWait wait, int64t start) noexcept;

    /// @brief Counts a submission. Only for the thread that presents.
    void addFlush(SwvkFrameFlush cause) noexcept;

    /// @returns Whether the time of draws is wanted in this frame
    [[nodiscard]] auto timesDraws() const noexcept -> bool { return m_time_draws; }

    /// @brief Adds the time since @p start to the draws. Only for the thread that presents.
    void addDraw(int64t start) noexcept { m_current.drawTime += now() - start; }

    /// @brief Ends the current frame, on the thread that presents
    /// @param frameId Number of the frame
    /// @param backlog Chunks that the CS thread has not executed
    /// @returns The record, to pass on to @ref SwvkDevice::presentImage
    [[nodiscard]] auto endFrame(uint64t frameId, uint64t backlog) -> SwvkFrameRecord;

    /// @brief Adds what the CS thread knows. For that thread.
    static void setExecuted(SwvkFrameRecord& record) noexcept;

    /// @brief Takes the finished record. Only for the thread that waits for the GPU.
    void finishFrame(const SwvkFrameRecord& record);

  private:
    // Thread that presents
    SwvkFrameRecord       m_current;
    uint64t               m_last_cycles = 0U;
    uint64t               m_last_wall   = 0U;
    uint64t               m_frame_count = 0U;
    bool                  m_time_draws  = false;
    dakt::vector<uint32t> m_probe;

    /// The thread that presents
    dakt::atomic<uint32t> m_thread = {0U};

    // Thread that waits for the GPU
    SwvkFrameTotals m_totals;
    uint32t         m_slow_line_count = 0U;
    dakt::ofstream  m_file;
    bool            m_has_file = false;

    void            createProbe();
    void            runProbes(SwvkFrameRecord& record) const noexcept;
    void            writeLine(const SwvkFrameRecord& record);
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_FRAME_LOG_HXX
