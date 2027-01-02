/// @file queue.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Threads that submit command lists, present images and wait for the GPU
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <chrono>
#include <exception>
#include <mutex>
#include <utility>

#include <intrin.h>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/queue.hxx>
#include <swtor-vk/stall_sampler.hxx>
#include <util/env.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for error messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

SwvkSubmissionQueue::SwvkSubmissionQueue(SwvkDevice* device, SwvkQueueCallback callback)
    : m_device(device)
    , m_callback(dakt::move(callback)) {
  createSemaphores();

  // Start threads only when everything else is initialized
  m_submit_thread = Thread([this] -> void { submitCmdLists(); });
  m_finish_thread = Thread([this] -> void { finishCmdLists(); });
}

SwvkSubmissionQueue::~SwvkSubmissionQueue() {
  try {
    {
      const dakt::scoped_lock Lock(m_mutex);
      m_stopped = true;
    }

    m_append_cond.notifyAll();
    m_submit_cond.notifyAll();

    m_submit_thread.join();
    m_finish_thread.join();
  } catch (...) {
    // The threads would go on using this object
    dakt::terminate();
  }

  destroySemaphores();
}

void SwvkSubmissionQueue::createSemaphores() {
  const auto& vkd = m_device->vkd();

  auto        typeInfo =
    vk::makeStruct<VkSemaphoreTypeCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO);
  typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;

  auto info       = vk::makeStruct<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
  info.pNext      = &typeInfo;

  VkResult status = vkd->vkCreateSemaphore(vkd->device(), &info, nullptr, &m_semaphores.graphics);

  if (status == VK_SUCCESS) {
    status = vkd->vkCreateSemaphore(vkd->device(), &info, nullptr, &m_semaphores.transfer);
  }

  if (status != VK_SUCCESS) {
    destroySemaphores();
    throw SwvkError(str::format("Failed to create timeline semaphores: ", status));
  }
}

void SwvkSubmissionQueue::destroySemaphores() noexcept {
  const auto& vkd = m_device->vkd();
  vkd->vkDestroySemaphore(vkd->device(), m_semaphores.graphics, nullptr);
  vkd->vkDestroySemaphore(vkd->device(), m_semaphores.transfer, nullptr);
}

void SwvkSubmissionQueue::submit(Rc<SwvkCommandList> cmdList, uint64t submissionId) {
  SwvkSubmitEntry entry;
  entry.submissionId = submissionId;
  entry.cmdList      = dakt::move(cmdList);

  ConditionVariable::Lock lock(m_mutex);

  m_finish_cond.wait(lock, [this] -> bool {
    return m_submit_queue.size() + m_finish_queue.size() <= kMaxNumQueuedCommandBuffers;
  });

  m_submit_queue.push(dakt::move(entry));
  m_append_cond.notifyAll();
}

void SwvkSubmissionQueue::present(Rc<Presenter>          presenter,
                                  uint64t                frameId,
                                  const SwvkFrameRecord& record) {
  SwvkSubmitEntry entry;
  entry.presenter = dakt::move(presenter);
  entry.frameId   = frameId;
  entry.record    = record;

  const dakt::scoped_lock Lock(m_mutex);
  m_submit_queue.push(dakt::move(entry));
  m_append_cond.notifyAll();
}

void SwvkSubmissionQueue::synchronize() {
  ConditionVariable::Lock lock(m_mutex);
  m_submit_cond.wait(lock, [this] -> bool { return m_submit_queue.empty(); });
}

void SwvkSubmissionQueue::waitForIdle() {
  ConditionVariable::Lock lock(m_mutex);
  m_submit_cond.wait(lock, [this] -> bool { return m_submit_queue.empty(); });
  m_finish_cond.wait(lock, [this] -> bool { return m_finish_queue.empty(); });
}

void SwvkSubmissionQueue::lockDeviceQueue() {
  m_mutex_queue.lock();

  if (m_callback) {
    m_callback(true);
  }
}

void SwvkSubmissionQueue::unlockDeviceQueue() {
  if (m_callback) {
    m_callback(false);
  }

  m_mutex_queue.unlock();
}

void SwvkSubmissionQueue::setSubmissionTimeout(uint64t timeout) {
  const dakt::scoped_lock Lock(m_mutex);
  m_submission_timeout = timeout;
}

void SwvkSubmissionQueue::setLastError(VkResult status) {
  const dakt::scoped_lock Lock(m_mutex);

  // Both threads can get here. Nothing is worse than a lost device.
  if (m_last_error.load() != VK_ERROR_DEVICE_LOST) {
    m_last_error.store(status);
  }
}

void SwvkSubmissionQueue::waitForDevice() {
  const auto& vkd = m_device->vkd();

  lockDeviceQueue();
  const VkResult Status = vkd->vkDeviceWaitIdle(vkd->device());
  unlockDeviceQueue();

  if (Status != VK_SUCCESS) {
    Logger::error(str::format("SwvkSubmissionQueue: Failed to wait for the device: ", Status));
  }
}

void SwvkSubmissionQueue::submitEntry(SwvkSubmitEntry& entry) {
  // Don't submit anything after device loss so that drivers get a chance to recover. After any
  // other error, the semaphores that later entries wait for may never be signaled.
  entry.status = m_last_error.load();

  if (entry.status != VK_SUCCESS) {
    entry.skipped = true;
    return;
  }

  lockDeviceQueue();

  if (entry.cmdList != nullptr) {
    entry.status    = entry.cmdList->submit(m_semaphores, m_timelines);
    entry.timelines = m_timelines;
  } else {
    SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics();

    if (pDiagnostics != nullptr) [[unlikely]] {
      pDiagnostics->stalls().begin(SwvkStallPlace::kPresent, entry.frameId, __rdtsc());
    }

    entry.status = entry.presenter->presentImage(entry.frameId);

    if (pDiagnostics != nullptr) [[unlikely]] {
      pDiagnostics->stalls().end(SwvkStallPlace::kPresent);
    }

    const PresenterCallTimes& times = entry.presenter->lastCallTimes();
    entry.record.presented          = SwvkFrameLog::now();
    entry.record.presentCall        = times.present;
    entry.record.presentFence       = times.fence;
    entry.record.presentAcquire     = times.acquire;
  }

  unlockDeviceQueue();

  // The presenter deals with every other error of its own
  const bool bFailed =
    entry.cmdList != nullptr ? entry.status != VK_SUCCESS : entry.status == VK_ERROR_DEVICE_LOST;

  if (!bFailed) {
    return;
  }

  Logger::error(str::format("SwvkSubmissionQueue: Command submission failed: ", entry.status));
  setLastError(entry.status);

  if (entry.status != VK_ERROR_DEVICE_LOST) {
    // A part of the command list may have been submitted. Its semaphore values cannot be used.
    waitForDevice();
  } else {
    m_device->logDeviceLoss();
  }
}

void SwvkSubmissionQueue::submitCmdLists() {
  env::setThreadName("swvk-submit");

  while (true) {
    SwvkSubmitEntry entry;

    {
      ConditionVariable::Lock lock(m_mutex);

      m_append_cond.wait(lock, [this] -> bool { return m_stopped || !m_submit_queue.empty(); });

      // Nvidia's driver waits for the GPU inside of a present, and then holds a lock that other
      // threads need to bind memory to an image, such as the one of the game when it creates a
      // texture. An image that is not finished cannot be shown any earlier, so wait here instead,
      // unless there is something else to do. Then the GPU must not run dry.
      if (!m_stopped && m_submit_queue.front().presenter != nullptr) {
        const int64t Start = SwvkFrameLog::now();
        m_is_present_held  = true;
        m_append_cond.wait(lock, [this] -> bool {
          return m_stopped || m_submit_queue.size() > 1U || m_finish_queue.empty();
        });
        m_is_present_held                         = false;
        m_submit_queue.front().record.presentHeld = SwvkFrameLog::now() - Start;
      }

      if (m_stopped) {
        return;
      }

      entry = dakt::move(m_submit_queue.front());
    }

    submitEntry(entry);

    if (entry.submissionId != 0U) {
      m_submit_timeline.signal(entry.submissionId);
    }

    // Pass it on to the other thread, also after an error: somebody may wait for its resources or
    // signals, and those of earlier entries come first.
    {
      const dakt::scoped_lock Lock(m_mutex);
      m_finish_queue.push(dakt::move(entry));
      m_submit_queue.pop();
      m_submit_cond.notifyAll();
    }

    // Good time to invoke allocator tasks now since we expect this to get called somewhat
    // periodically.
    m_device->objects().memoryManager().performTimedTasks();
  }
}

auto SwvkSubmissionQueue::waitForTimelines(const SwvkTimelineSemaphoreValues& timelines,
                                           uint64t timeout) const -> VkResult {
  const dakt::array Semaphores = {m_semaphores.graphics, m_semaphores.transfer};
  const dakt::array Values     = {timelines.graphics, timelines.transfer};

  auto info           = vk::makeStruct<VkSemaphoreWaitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
  info.semaphoreCount = static_cast<uint32t>(Semaphores.size());
  info.pSemaphores    = Semaphores.data();
  info.pValues        = Values.data();

  const auto& vkd     = m_device->vkd();
  return vkd->vkWaitSemaphores(vkd->device(), &info, timeout);
}

void SwvkSubmissionQueue::waitForEntry(const SwvkSubmitEntry& entry, uint64t timeout) {
  // The device is idle already if the submission failed, and there is no point in waiting for one
  // that is lost
  if (entry.status != VK_SUCCESS || m_last_error.load() == VK_ERROR_DEVICE_LOST) {
    return;
  }

  VkResult status = waitForTimelines(entry.timelines, timeout);

  // Upstream gives up here. But the GPU may only be late, because other programs keep it or the
  // processor busy, and then what it still works with would be destroyed. If it hangs, Windows
  // resets it after a few seconds, and the wait returns DEVICE_LOST.
  for (uint32t i = 1U; i < kTimeoutCount && status == VK_TIMEOUT; i++) {
    if (i == 1U) {
      Logger::warn("SwvkSubmissionQueue: The GPU takes unusually long, still waiting.");
    }

    status = waitForTimelines(entry.timelines, timeout);
  }

  // Treat a timeout here as DEVICE_LOST. Sometimes we just don't get DEVICE_LOST from the driver
  // for some reason.
  if (status == VK_TIMEOUT) {
    Logger::error("SwvkSubmissionQueue: Timeout occured, GPU likely hung.");
    status = VK_ERROR_DEVICE_LOST;
  }

  if (status == VK_SUCCESS) {
    return;
  }

  setLastError(status);

  if (status != VK_ERROR_DEVICE_LOST) {
    waitForDevice();
  } else {
    m_device->logDeviceLoss();
  }
}

void SwvkSubmissionQueue::finishFrame(SwvkSubmitEntry& entry) {
  // Whoever waits for the frame must not wait forever
  if (entry.skipped) {
    entry.presenter->skipFrame(entry.frameId);
  }

  // Signal the frame and then immediately destroy the reference. This is necessary since the
  // front-end may want to explicitly destroy the presenter object.
  entry.presenter->signalFrame(entry.frameId);
  entry.presenter        = nullptr;

  entry.record.completed = SwvkFrameLog::now();
  m_device->frameLog().finishFrame(entry.record);

  if (SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics(); pDiagnostics != nullptr)
    [[unlikely]] {
    pDiagnostics->finishFrame(entry.record);
  }
}

void SwvkSubmissionQueue::finishCmdLists() {
  env::setThreadName("swvk-queue");

  while (true) {
    SwvkSubmitEntry entry;
    uint64t         timeout = 0U;

    {
      ConditionVariable::Lock lock(m_mutex);

      if (m_finish_queue.empty()) {
        const auto Start = HighResolutionClock::now();

        m_submit_cond.wait(lock, [this] -> bool { return m_stopped || !m_finish_queue.empty(); });

        const auto Idle = dakt::chrono::duration_cast<dakt::chrono::microseconds>(
          HighResolutionClock::now() - Start);
        m_gpu_idle += static_cast<uint64t>(Idle.count());
      }

      if (m_stopped) {
        return;
      }

      entry   = dakt::move(m_finish_queue.front());
      timeout = m_submission_timeout;
    }

    // Release resources and signal events, then immediately wake up any thread that's currently
    // waiting on a resource in order to reduce delays as much as possible.
    if (entry.cmdList != nullptr) {
      waitForEntry(entry, timeout);
      entry.cmdList->notifyObjects();
    } else {
      finishFrame(entry);
    }

    {
      const dakt::scoped_lock Lock(m_mutex);
      m_finish_queue.pop();
      m_finish_cond.notifyAll();

      if (m_is_present_held && m_finish_queue.empty()) {
        m_append_cond.notifyAll();
      }
    }

    // Free the command list and associated objects now
    if (entry.cmdList != nullptr) {
      entry.cmdList->reset();
      m_device->recycleCommandList(entry.cmdList);
    }
  }
}

DAKTLIB_END_NAMESPACE_SWVK
