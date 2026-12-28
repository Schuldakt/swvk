/// @file queue.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Threads that submit command lists, present images and wait for the GPU
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_QUEUE_HXX
#define SWVK_SWTOR_VK_QUEUE_HXX

#include <core/config>

#include <atomic>
#include <functional>
#include <queue>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/presenter.hxx>
#include <sync/signal.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkCheckpointBuffer;
class SwvkDevice;

/// @brief Called with @c true before and with @c false after the Vulkan queue is used
///
/// The device queue is locked during both calls.
using SwvkQueueCallback = dakt::function<void(bool)>;

/// @brief Submission queue entry
///
/// Either a command list to submit, or an image to present.
struct SwvkSubmitEntry {
    /// Signaled on the submission timeline once the entry was submitted, unless it is 0
    uint64t             submissionId = 0U;

    Rc<SwvkCommandList> cmdList;

    Rc<Presenter>       presenter;
    uint64t             frameId = 0U;
    /// What is known about the frame so far
    SwvkFrameRecord record;

    /// Values to wait for, filled in by the submission
    SwvkTimelineSemaphoreValues timelines;
    /// Result of the submission. An earlier error if the entry was skipped because of that.
    VkResult status = VK_SUCCESS;
    /// Whether the entry was skipped, so that Vulkan never got to see it
    bool skipped    = false;
};

/// @brief Submission queue
///
/// One thread submits command lists and presents images in the order they were queued. Another one
/// waits for the GPU, notifies everybody who waits for a command list and recycles the list.
///
/// After the first submission that fails, or once the GPU hangs, nothing is handed to Vulkan
/// anymore. Entries still go through both threads, so that their resources are released, their
/// signals are notified in order and nobody waits forever. @ref getLastError returns the error.
class SwvkSubmissionQueue {

  public:
    /// @param device The device. Has to outlive this object.
    /// @param callback Called around accesses to the Vulkan queue. May be empty.
    /// @throws SwvkError if the timeline semaphores cannot be created
    SwvkSubmissionQueue(SwvkDevice* device, SwvkQueueCallback callback);

    /// @brief Stops the threads
    ///
    /// The Vulkan device has to be idle. Entries that are still queued are dropped.
    ~SwvkSubmissionQueue();

    SwvkSubmissionQueue(const SwvkSubmissionQueue&)                    = delete;
    SwvkSubmissionQueue(SwvkSubmissionQueue&&)                         = delete;
    auto operator=(const SwvkSubmissionQueue&) -> SwvkSubmissionQueue& = delete;
    auto operator=(SwvkSubmissionQueue&&) -> SwvkSubmissionQueue&      = delete;

    /// @brief Retrieves estimated GPU idle time
    ///
    /// This is a monotonically increasing counter which can be evaluated periodically in order to
    /// calculate the GPU load.
    /// @returns Accumulated GPU idle time, in microseconds
    [[nodiscard]] auto gpuIdleTicks() const noexcept -> uint64t { return m_gpu_idle.load(); }

    /// @brief Retrieves last submission error
    /// @returns The error that stopped the queue, or @c VK_SUCCESS. Presenting an image may fail
    ///          without that, unless the device is lost.
    [[nodiscard]] auto getLastError() const noexcept -> VkResult { return m_last_error.load(); }

    /// @brief Submits a command list asynchronously
    ///
    /// Queues a command list for submission on the dedicated submission thread. Stalls the calling
    /// thread while too many entries are queued.
    /// @param cmdList The command list. The caller must not use it anymore.
    /// @param submissionId Value for @ref synchronizeSubmission, larger than all before it, or 0
    void submit(Rc<SwvkCommandList> cmdList, uint64t submissionId);

    /// @brief Presents an image asynchronously
    ///
    /// Presents the image that the presenter acquired last, after everything queued before.
    /// @param presenter The presenter
    /// @param frameId Frame ID
    /// @param record What is known about the frame so far
    void present(Rc<Presenter> presenter, uint64t frameId, const SwvkFrameRecord& record);

    /// @brief Synchronizes with one queue submission
    ///
    /// Waits for the given submission to be performed. If it failed, @ref getLastError returns the
    /// error afterwards.
    /// @param submissionId The ID that the command list was submitted with
    void synchronizeSubmission(uint64t submissionId) { m_submit_timeline.wait(submissionId); }

    /// @brief Synchronizes with queue submissions
    ///
    /// Waits for all pending command lists to be submitted to the GPU before returning.
    void synchronize();

    /// @brief Synchronizes until a given condition becomes true
    ///
    /// Useful to wait for the GPU without busy-waiting. The condition is checked again whenever the
    /// GPU is done with an entry, after its resources are released.
    /// @param pred Predicate to check
    template <typename Predicate> void synchronizeUntil(Predicate pred) {
      ConditionVariable::Lock lock(m_mutex);
      m_finish_cond.wait(lock, dakt::move(pred));
    }

    /// @brief Waits for all submissions to complete
    void waitForIdle();

    /// @brief Locks device queue
    ///
    /// Locks the mutex that protects the Vulkan queues that are used for command buffer submission.
    void lockDeviceQueue();

    /// @brief Unlocks device queue
    void unlockDeviceQueue();

    /// @brief Sets submission timeout used to detect GPU hangs
    ///
    /// After this time there is a warning in the log. The device only counts as lost once
    /// @ref kTimeoutCount times as much has passed.
    /// @param timeout Desired timeout, in nanoseconds. Pass ~0 to disable timeout-based hang
    ///        detection.
    void setSubmissionTimeout(uint64t timeout);

    /// How often the timeout has to pass until the GPU counts as hung: a minute by default
    static constexpr uint32t kTimeoutCount = 12U;

  private:
    static constexpr uint64t kDefaultTimeout = 5'000'000'000U;

    SwvkDevice*              m_device        = nullptr;
    /// Null unless hang debugging is enabled
    SwvkCheckpointBuffer*  m_checkpoints     = nullptr;
    SwvkQueueCallback      m_callback;

    SwvkTimelineSemaphores m_semaphores;
    /// Only used by the submission thread
    SwvkTimelineSemaphoreValues m_timelines;

    dakt::atomic<VkResult>      m_last_error = {VK_SUCCESS};
    dakt::atomic<uint64t>       m_gpu_idle   = {0U};

    /// Protects the two lists of entries and the members after them. An entry is only removed once
    /// the thread that works on it is done with it.
    Mutex m_mutex;
    /// Protects the Vulkan queues. Never locked while @ref m_mutex is held.
    Mutex                        m_mutex_queue;

    ConditionVariable            m_append_cond;
    ConditionVariable            m_submit_cond;
    ConditionVariable            m_finish_cond;

    dakt::queue<SwvkSubmitEntry> m_submit_queue;
    dakt::queue<SwvkSubmitEntry> m_finish_queue;

    uint64t                      m_submission_timeout = kDefaultTimeout;
    bool                         m_stopped            = false;
    /// Whether the submission thread waits for the GPU before a present
    bool        m_is_present_held                     = false;

    sync::Fence m_submit_timeline;

    Thread      m_submit_thread;
    Thread      m_finish_thread;

    void        createSemaphores();
    void        destroySemaphores() noexcept;

    /// @brief Remembers an error, which stops all further submissions
    void setLastError(VkResult status);

    /// @brief Waits for the Vulkan device only
    ///
    /// The threads of the queue cannot use @ref SwvkDevice::waitForIdle, which waits for them.
    void waitForDevice();

    /// @brief Hands an entry to Vulkan, unless there was an error before
    void submitEntry(SwvkSubmitEntry& entry);

    /// @brief Waits until the GPU is done with a command list
    void               waitForEntry(const SwvkSubmitEntry& entry, uint64t timeout);

    [[nodiscard]] auto waitForTimelines(const SwvkTimelineSemaphoreValues& timelines,
                                        uint64t timeout) const -> VkResult;

    /// @brief Signals the frame of an entry that presents an image
    void finishFrame(SwvkSubmitEntry& entry);

    void submitCmdLists();
    void finishCmdLists();
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_QUEUE_HXX
