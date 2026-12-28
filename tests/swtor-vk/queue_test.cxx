/// @file queue_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the submission queue and the waits of the device on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_presenter.hxx>
#include <support/fake_vulkan_queue.hxx>
#include <support/fake_vulkan_sync.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/descriptor_pool.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/queue.hxx>
#include <swtor-vk/stats.hxx>
#include <sync/signal.hxx>
#include <util/error.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <wsi/window.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake     = test::fake::queue;
namespace commands = test::fake::cmd;
namespace windows  = test::fake::presenter;

using Log          = dakt::vector<dakt::string>;

static_assert(!dakt::is_copy_constructible_v<SwvkSubmissionQueue>);
static_assert(!dakt::is_move_constructible_v<SwvkSubmissionQueue>);

/// Long enough for a thread to reach a wait. Only makes a test stricter, never wrong.
constexpr DWORD   kSettleMs = 20U;
constexpr uint64t kUsPerMs  = 1'000U;
/// After this, a thread is considered stuck
constexpr dakt::chrono::seconds kStuck(20);

/// @brief A thread that has to end by itself
class Worker {

  public:
    explicit Worker(dakt::function<void()> fn)
        : m_thread([this, fn = dakt::move(fn)] -> void {
          setFlag(m_started);
          fn();
          setFlag(m_done);
        }) {}

    /// @brief Waits for the thread. Ends the program if it is stuck, since it cannot be stopped.
    ~Worker() {
      try {
        join();
      } catch (...) {
        dakt::terminate();
      }
    }

    Worker(const Worker&)                                  = delete;
    Worker(Worker&&)                                       = delete;
    auto               operator=(const Worker&) -> Worker& = delete;
    auto               operator=(Worker&&) -> Worker&      = delete;

    [[nodiscard]] auto isDone() -> bool {
      const dakt::scoped_lock Lock(m_mutex);
      return m_done;
    }

    /// @returns Whether the thread is still busy some time after it has started
    [[nodiscard]] auto isWaiting() -> bool {
      {
        ConditionVariable::Lock lock(m_mutex);
        m_cond.wait(lock, [this]() noexcept -> bool { return m_started; });
      }

      ::Sleep(kSettleMs);
      return !isDone();
    }

    void join() {
      if (!m_thread.joinable()) {
        return;
      }

      {
        ConditionVariable::Lock lock(m_mutex);

        if (!m_cond.waitFor(lock, kStuck, [this]() noexcept -> bool { return m_done; })) {
          dakt::cerr << "a thread is stuck\n";
          dakt::_Exit(EXIT_FAILURE);
        }
      }

      m_thread.join();
    }

  private:
    Mutex             m_mutex;
    ConditionVariable m_cond;
    bool              m_started = false;
    bool              m_done    = false;
    /// Last, since it uses the others
    Thread m_thread;

    void   setFlag(bool& flag) {
      const dakt::scoped_lock Lock(m_mutex);
      flag = true;
      m_cond.notifyAll();
    }
};

/// @brief A signal that remembers whether it ever went backwards
class OrderedSignal final : public sync::Signal {

  public:
    [[nodiscard]] auto value() const -> uint64t override { return m_fence.value(); }

    void               signal(uint64t value) override {
      m_ordered = m_ordered && value > m_fence.value();
      m_fence.signal(value);
    }

    void               wait(uint64t value) override { m_fence.wait(value); }

    [[nodiscard]] auto isOrdered() const noexcept -> bool { return m_ordered; }

    [[nodiscard]] auto fence() noexcept -> sync::Fence& { return m_fence; }

  private:
    sync::Fence        m_fence;
    dakt::atomic<bool> m_ordered = {true};
};

/// @brief A device, and a signal that every command list notifies
class Setup {

  public:
    explicit Setup(Rc<SwvkDevice> device)
        : m_device(dakt::move(device))
        , m_pool(makeRc<SwvkDescriptorPool>(m_device.ptr()))
        , m_signal(makeRc<OrderedSignal>()) {}

    explicit Setup(const windows::Features& features = {})
        : Setup((fake::reset(), fake::createDevice(features))) {}

    [[nodiscard]] auto device() const noexcept -> SwvkDevice& { return *m_device; }

    [[nodiscard]] auto rc() const noexcept -> const Rc<SwvkDevice>& { return m_device; }

    [[nodiscard]] auto signal() const noexcept -> OrderedSignal& { return *m_signal; }

    /// @returns The number of lists so far, which is the value the last one signals
    [[nodiscard]] auto count() const noexcept -> uint64t { return m_count; }

    /// @returns A command list that is ready to be submitted
    [[nodiscard]] auto record(const Rc<SwvkBuffer>& buffer = nullptr) -> Rc<SwvkCommandList> {
      Rc<SwvkCommandList> list  = m_device->createCommandList();
      m_count                  += 1U;

      list->init();
      list->setTrackingId(m_count);
      list->setDescriptorPool(m_pool);
      list->queueSignal(m_signal, m_count);

      if (buffer != nullptr) {
        list->track(buffer, SwvkAccess::kWrite);

        const SwvkResourceBufferInfo Slice = buffer->getSliceInfo();
        list->cmdFillBuffer(SwvkCmdBuffer::kExecBuffer, Slice.buffer, Slice.offset, Slice.size, 0U);
      }

      list->finalize();
      return list;
    }

    /// @brief Records and submits a command list. Its submission ID is its number.
    void submit(const Rc<SwvkBuffer>& buffer = nullptr) {
      const Rc<SwvkCommandList> List = record(buffer);
      m_device->submitCommandList(List, m_count);
    }

    [[nodiscard]] auto createBuffer() const -> Rc<SwvkBuffer> {
      constexpr VkDeviceSize kSize = 256U;

      return m_device->createBuffer(
        {
         .size   = kSize,
         .usage  = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
         .stages = VK_PIPELINE_STAGE_TRANSFER_BIT,
         .access = VK_ACCESS_TRANSFER_WRITE_BIT,
        },
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    }

  private:
    Rc<SwvkDevice>         m_device;
    Rc<SwvkDescriptorPool> m_pool;
    Rc<OrderedSignal>      m_signal;
    uint64t                m_count = 0U;
};

/// @brief A presenter that uses the queue
class Window {

  public:
    explicit Window(const Setup& setup)
        : m_device(setup.rc())
        , m_signal(makeRc<OrderedSignal>()) {
      const auto CreateSurface = [vki = m_device->vki()](VkSurfaceKHR* surface) -> VkResult {
        return wsi::createSurface(
          ::GetDesktopWindow(), vki->getLoaderProc(), vki->instance(), surface);
      };

      m_presenter =
        makeRc<Presenter>(m_device, Rc<sync::Signal>(m_signal), PresenterDesc(), CreateSurface);
      m_presenter->setSurfaceFormat(
        {.format = VK_FORMAT_B8G8R8A8_UNORM, .colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR});
      m_presenter->setSurfaceExtent(
        {.width = windows::kDefaultWidth, .height = windows::kDefaultHeight});
    }

    /// The queue must not release the last reference
    ~Window() { m_device->waitForIdle(); }

    Window(const Window&)                                  = delete;
    Window(Window&&)                                       = delete;
    auto               operator=(const Window&) -> Window& = delete;
    auto               operator=(Window&&) -> Window&      = delete;

    [[nodiscard]] auto presenter() const noexcept -> Presenter& { return *m_presenter; }

    [[nodiscard]] auto signal() const noexcept -> OrderedSignal& { return *m_signal; }

    [[nodiscard]] auto frameId() const noexcept -> uint64t { return m_frame_id; }

    [[nodiscard]] auto acquire() -> VkResult {
      PresenterSync sync;
      Rc<SwvkImage> image;
      return m_presenter->acquireNextImage(sync, image);
    }

    /// @brief Gets rid of the presenter the way the front end does it
    void release() {
      m_presenter->destroyResources();
      m_presenter = nullptr;
    }

    void present() {
      m_frame_id += 1U;
      m_device->presentImage(m_presenter, m_frame_id);
    }

  private:
    Rc<SwvkDevice>    m_device;
    Rc<OrderedSignal> m_signal;
    Rc<Presenter>     m_presenter;
    uint64t           m_frame_id = 0U;
};

/// @brief Sets the results of the next submissions
void failSubmissions(dakt::vector<VkResult> results) {
  fake::access(
    [&results](fake::State&) -> void { commands::state().submitResults = dakt::move(results); });
}

void failPresents(dakt::vector<VkResult> results) {
  const auto Lock                 = windows::lock();
  windows::state().presentResults = dakt::move(results);
}

/// @returns How often the driver was asked for something
auto countOf(const Log& log, dakt::string_view what) -> usize {
  return static_cast<usize>(dakt::ranges::count(log, what));
}

/// @brief Command lists and images reach the driver in the order they were queued
void checkOrder(test::Checker& checker) {
  constexpr int kFrames = 20;

  {
    Setup  setup;
    Window window(setup);
    // The presenter waits for the device before it creates the first swap chain
    Log expected = {"idle"};

    for (int i = 0; i < kFrames; i++) {
      checker.check(window.acquire() == VK_SUCCESS, "an image is acquired");
      setup.submit();
      setup.submit();
      window.present();
      expected.insert(expected.end(), {"submit", "submit", "present"});
    }

    setup.device().waitForIdle();
    window.signal().wait(window.frameId());
    expected.emplace_back("idle");

    checker.check(fake::takeLog() == expected, "everything happens in order");
    checker.check(setup.device().getDeviceStatus() == VK_SUCCESS, "no error");
    checker.check(setup.signal().value()
                    == setup.count()
                    && setup.signal().isOrdered()
                    && window.signal().isOrdered(),
                  "every list and every frame is signaled in order");
    checker.check(setup.device().getCurrentFrameId() == static_cast<uint32t>(kFrames),
                  "frames are counted");
  }

  checker.check(fake::isClean(), "order: nothing is left behind");
}

/// @brief Every list is recycled, and only once
void checkRecycling(test::Checker& checker, bool failing) {
  constexpr usize kLists = 6U;

  {
    Setup                             setup;
    dakt::vector<Rc<SwvkCommandList>> lists;
    lists.reserve(kLists);

    for (usize i = 0U; i < kLists; i++) {
      lists.push_back(setup.record());
    }

    const usize Pools = commands::state().pools.size();

    if (failing) {
      failSubmissions({VK_SUCCESS, VK_ERROR_OUT_OF_DEVICE_MEMORY});
    }

    for (const Rc<SwvkCommandList>& list : lists) {
      setup.device().submitCommandList(list, 0U);
    }

    // A list is recycled before the queue finishes the next one, so the last one may be late
    setup.device().waitForIdle();

    dakt::vector<Rc<SwvkCommandList>> again;
    again.reserve(kLists);

    for (usize i = 0U; i + 1U < kLists; i++) {
      again.push_back(setup.device().createCommandList());
    }

    checker.check(commands::state().pools.size() == Pools, "no list is created anew");

    for (usize i = 0U; i < again.size(); i++) {
      checker.check(
        dakt::ranges::contains(lists, again[i]) && dakt::ranges::count(again, again[i]) == 1,
        "a list is recycled once");
    }
  }

  checker.check(fake::isClean(), "recycling: nothing is left behind");
}

void checkCallback(test::Checker& checker) {
  {
    Setup setup;

    {
      SwvkSubmissionQueue queue(
        setup.rc().ptr(), [](bool locked) -> void { fake::note(locked ? "lock" : "unlock"); });

      queue.submit(setup.record(), 1U);
      queue.synchronizeSubmission(1U);
      queue.waitForIdle();
      checker.check(fake::takeLog() == Log{"lock", "submit", "unlock"},
                    "the callback is called around a submission");

      queue.lockDeviceQueue();
      queue.submit(setup.record(), 2U);
      Worker waiter([&queue]() -> void { queue.synchronizeSubmission(2U); });
      checker.check(waiter.isWaiting(), "nothing is submitted while the queue is locked");
      queue.unlockDeviceQueue();
      waiter.join();
      checker.check(fake::takeLog() == Log{"lock", "unlock", "lock", "submit", "unlock"},
                    "locking the queue calls the callback as well");

      // The error makes the queue wait for the device on its own thread
      failSubmissions({VK_ERROR_OUT_OF_HOST_MEMORY});
      queue.submit(setup.record(), 3U);
      queue.waitForIdle();
      checker.check(fake::takeLog() == Log{"lock", "submit", "unlock", "lock", "idle", "unlock"},
                    "waiting for the device after an error uses the queue, too");
      checker.check(queue.getLastError()
                      == VK_ERROR_OUT_OF_HOST_MEMORY
                      && setup.device().getDeviceStatus()
                      == VK_SUCCESS,
                    "each queue has its own status");
    }

    setup.device().waitForIdle();
  }

  checker.check(fake::isClean(), "callback: nothing is left behind");
}

/// @brief After a submission that fails, nothing is submitted and nobody waits forever
void checkFailedSubmission(test::Checker& checker, VkResult error) {
  constexpr usize kLater = 3U;

  {
    Setup                setup;
    Window               window(setup);
    const Rc<SwvkBuffer> Buffer = setup.createBuffer();
    checker.check(window.acquire() == VK_SUCCESS, "an image is acquired");

    // The first list is still on the GPU when the second one fails
    fake::hold(true);
    setup.submit();
    setup.device().waitForSubmission(setup.count());
    failSubmissions({error});
    checker.check(fake::takeLog() == Log{"idle", "submit"}, "the first list is submitted");

    setup.submit(Buffer);

    for (usize i = 0U; i < kLater; i++) {
      setup.submit(Buffer);
    }

    window.present();

    Worker resource([&]() -> void { setup.device().waitForResource(*Buffer, SwvkAccess::kRead); });
    Worker signal(
      [&]() -> void { setup.device().waitForFence(window.signal().fence(), window.frameId()); });
    Worker image([&]() -> void {
      checker.check(window.acquire() == error, "acquiring an image reports the error");
    });

    // Nobody waits for the first list anymore if the device is lost
    checker.check(resource.isWaiting() || error == VK_ERROR_DEVICE_LOST, "the GPU is still busy");
    fake::hold(false);
    resource.join();
    signal.join();
    image.join();

    setup.device().waitForSubmission(setup.count());
    setup.device().waitForIdle();

    const Log Calls = fake::takeLog();
    checker.check(countOf(Calls, "submit") == 1U && countOf(Calls, "present") == 0U,
                  "nothing is submitted or presented after an error");
    // One more comes from the test
    checker.check(countOf(Calls, "idle") == (error == VK_ERROR_DEVICE_LOST ? 1U : 2U),
                  "the queue waits for the device, unless it is lost");
    checker.check(fake::submissionCount() == 1U, "only the first list was accepted");
    checker.check(setup.device().getDeviceStatus() == error, "the error is the device status");
    checker.check(setup.signal().value() == setup.count() && setup.signal().isOrdered(),
                  "signals are notified in order");
    checker.check(!Buffer->isInUse(SwvkAccess::kRead), "resources are released");
  }

  checker.check(fake::isClean(), "failed submission: nothing is left behind");
}

/// @brief A thread waits for an image while the queue finds out that the device is lost
void checkLostPresent(test::Checker& checker, const windows::Features& features, bool destroy) {
  {
    Setup  setup(features);
    Window window(setup);

    // Frames that are done, so that there is a swap chain and a thread for them
    checker.check(window.acquire() == VK_SUCCESS, "an image is acquired");
    window.present();
    checker.check(window.acquire() == VK_SUCCESS, "another image is acquired");
    window.signal().wait(window.frameId());

    // Nothing reaches the driver until the other thread waits
    setup.device().lockSubmission();
    failSubmissions({VK_ERROR_DEVICE_LOST});
    setup.submit();
    window.present();
    setup.submit();

    Worker waiter([&]() -> void {
      if (destroy) {
        window.presenter().destroyResources();
      } else {
        checker.check(window.acquire() == VK_ERROR_DEVICE_LOST, "the device is lost");
      }
    });

    checker.check(waiter.isWaiting(), "the image is still to be presented");
    setup.device().unlockSubmission();
    waiter.join();

    // The frame latency of the front end
    window.signal().wait(window.frameId());
    checker.check(window.signal().isOrdered(), "frames are signaled in order");

    checker.check(windows::state().presents.size() == 1U, "the image is not presented");
    checker.check(window.acquire() == VK_ERROR_DEVICE_LOST, "it stays lost");
  }

  checker.check(fake::isClean(), "lost present: nothing is left behind");
}

/// @brief The presenter goes away while its last frame is still in the queue
void checkPresenterRelease(test::Checker& checker, const windows::Features& features, bool lost) {
  {
    Setup  setup(features);
    Window window(setup);
    checker.check(window.acquire() == VK_SUCCESS, "an image is acquired");

    setup.device().lockSubmission();
    failSubmissions({lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS});
    setup.submit();
    window.present();

    Worker releaser([&window]() -> void { window.release(); });
    checker.check(releaser.isWaiting(), "the image is still to be presented");
    setup.device().unlockSubmission();
    releaser.join();

    window.signal().wait(window.frameId());
    setup.device().waitForIdle();
    checker.check(setup.signal().value() == setup.count(), "the queue goes on");
  }

  checker.check(fake::isClean(), "releasing a presenter: nothing is left behind");
}

/// @brief Errors of presenting itself
void checkFailedPresent(test::Checker& checker) {
  for (const VkResult Error :
       {VK_ERROR_OUT_OF_DATE_KHR, VK_ERROR_SURFACE_LOST_KHR, VK_SUBOPTIMAL_KHR}) {
    {
      Setup  setup;
      Window window(setup);
      checker.check(window.acquire() == VK_SUCCESS, "an image is acquired");
      failPresents({Error});
      window.present();
      window.signal().wait(window.frameId());

      setup.submit();
      checker.check(window.acquire() == VK_SUCCESS, "there is a new swap chain");
      window.present();
      setup.device().waitForIdle();
      window.signal().wait(window.frameId());
      checker.check(
        setup.device().getDeviceStatus() == VK_SUCCESS && setup.signal().value() == setup.count(),
        "the queue goes on");
    }

    checker.check(fake::isClean(), "failed present: nothing is left behind");
  }

  {
    Setup  setup;
    Window window(setup);
    checker.check(window.acquire() == VK_SUCCESS, "an image is acquired");
    failPresents({VK_ERROR_DEVICE_LOST});
    window.present();
    setup.submit();
    window.signal().wait(window.frameId());
    setup.device().waitForIdle();
    checker.check(
      setup.device().getDeviceStatus() == VK_ERROR_DEVICE_LOST && fake::submissionCount() == 0U,
      "a present can lose the device");
    checker.check(setup.signal().value() == setup.count(), "signals are notified");
  }

  checker.check(fake::isClean(), "lost by a present: nothing is left behind");
}

/// @brief What each of the waits waits for
void checkWaits(test::Checker& checker) {
  {
    Setup                setup;
    SwvkDevice&          device = setup.device();
    const Rc<SwvkBuffer> Buffer = setup.createBuffer();

    const auto           Syncs  = [&device]() -> uint64t {
      return device.getStatCounters().getCtr(SwvkStatCounter::kGpuSyncCount);
    };

    // Nothing to wait for
    device.waitForResource(*Buffer, SwvkAccess::kRead);
    device.waitForFence(setup.signal().fence(), 0U);
    checker.check(Syncs() == 0U, "waits that do not wait are not counted");

    fake::hold(true);
    setup.submit(Buffer);
    device.waitForSubmission(setup.count());
    checker.check(fake::submissionCount() == 1U && setup.signal().value() == 0U,
                  "waiting for a submission does not wait for the GPU");

    {
      Worker fence([&]() -> void { device.waitForFence(setup.signal().fence(), setup.count()); });
      Worker resource([&]() -> void { device.waitForResource(*Buffer, SwvkAccess::kWrite); });
      Worker idle([&]() -> void { device.waitForIdle(); });

      checker.check(fence.isWaiting() && resource.isWaiting() && idle.isWaiting(),
                    "all others wait for the GPU");
      fake::hold(false);
    }

    checker.check(setup.signal().value() == setup.count() && !Buffer->isInUse(SwvkAccess::kRead),
                  "the GPU is done");
    checker.check(Syncs() == 2U, "waits for the GPU are counted");
    checker.check(device.getStatCounters().getCtr(SwvkStatCounter::kGpuSyncTicks)
                    >= uint64t{kSettleMs}
                    * kUsPerMs,
                  "and so is the time");
  }

  checker.check(fake::isClean(), "waits: nothing is left behind");
}

/// @returns The number of presents that reached the driver
auto presentCount() -> usize {
  const auto Lock = windows::lock();
  return windows::state().presents.size();
}

/// @brief A present waits for the GPU, but not if there is more to submit
void checkHeldPresent(test::Checker& checker) {
  {
    Setup              setup;
    Window             window(setup);
    dakt::atomic<bool> acquired = {false};
    // Waits for the present before it
    const auto Acquire          = [&]() -> void { acquired = window.acquire() == VK_SUCCESS; };

    Acquire();
    fake::hold(true);
    setup.submit();
    window.present();

    {
      Worker next(Acquire);
      checker.check(next.isWaiting() && presentCount() == 0U, "the GPU is busy");
      setup.submit();
    }

    checker.check(acquired && presentCount() == 1U && setup.signal().value() == 0U,
                  "something else is queued, so the present does not wait");

    window.present();

    {
      Worker next(Acquire);
      checker.check(next.isWaiting() && presentCount() == 1U, "nothing is queued again");
      fake::hold(false);
    }

    checker.check(acquired && presentCount() == 2U, "the GPU is done");

    window.present();
    Acquire();
    checker.check(acquired && presentCount() == 3U, "an idle GPU holds nothing back");
    window.present();
  }

  checker.check(fake::isClean(), "held present: nothing is left behind");
}

void checkLocking(test::Checker& checker) {
  {
    Setup setup;
    setup.submit();
    setup.submit();
    setup.device().lockSubmission();
    checker.check(fake::submissionCount() == 2U, "everything before is submitted");

    setup.submit();
    Worker waiter([&]() -> void { setup.device().waitForSubmission(setup.count()); });
    checker.check(waiter.isWaiting() && fake::submissionCount() == 2U, "the queue is locked");
    setup.device().unlockSubmission();
    waiter.join();
    checker.check(fake::submissionCount() == 3U, "the queue can be used again");
  }

  checker.check(fake::isClean(), "locking: nothing is left behind");
}

/// @brief Submitting stalls when too many lists are queued
void checkLimit(test::Checker& checker) {
  {
    Setup setup;
    fake::hold(true);

    // As upstream, one more than the limit
    for (usize i = 0U; i <= kMaxNumQueuedCommandBuffers; i++) {
      setup.submit();
    }

    Worker submitter([&]() -> void { setup.submit(); });
    checker.check(submitter.isWaiting(), "too many lists are queued");
    fake::hold(false);
    submitter.join();

    setup.device().waitForIdle();
    checker.check(setup.signal().value() == setup.count(), "all lists are executed");
  }

  checker.check(fake::isClean(), "limit: nothing is left behind");
}

/// @brief A GPU that does not finish in time counts as lost, and the hang is reported
void checkTimeout(test::Checker& checker) {
  constexpr uint64t kTimeout = 2'000'000U;

  {
    fake::reset();
    Setup                setup(fake::createHangDevice());
    const Rc<SwvkBuffer> Buffer = setup.createBuffer();

    // Without a timeout, it takes as long as it takes
    setup.device().setSubmissionTimeout(dakt::numeric_limits<uint64t>::max());
    fake::hold(true);
    setup.submit(Buffer);

    {
      Worker waiter([&]() -> void { setup.device().waitForResource(*Buffer, SwvkAccess::kRead); });
      checker.check(waiter.isWaiting(), "the timeout can be turned off");
      fake::hold(false);
    }

    checker.check(setup.device().getDeviceStatus() == VK_SUCCESS, "that is not an error");

    fake::hold(true);
    setup.device().setSubmissionTimeout(kTimeout);
    setup.submit(Buffer);
    setup.device().waitForResource(*Buffer, SwvkAccess::kRead);
    checker.check(setup.device().getDeviceStatus() == VK_ERROR_DEVICE_LOST,
                  "after the timeout, the device is lost");

    const auto Queries = []() -> int {
      return fake::access([](const fake::State& state) -> int { return state.checkpointQueries; });
    };

    const int iReported = Queries();
    checker.check(iReported != 0, "the hang is reported");

    const usize Submitted = fake::submissionCount();
    setup.submit(Buffer);
    setup.device().waitForResource(*Buffer, SwvkAccess::kRead);
    checker.check(fake::submissionCount() == Submitted, "nothing is submitted anymore");
    checker.check(Queries() == iReported, "the hang is reported once");
    checker.check(setup.signal().value() == setup.count(), "signals are notified");
    fake::hold(false);
  }

  checker.check(fake::isClean(), "timeout: nothing is left behind");
}

/// @brief A GPU that is late, but not later than the limit, is waited for
///
/// Nothing that it still works with may be released in the meantime.
void checkLateGpu(test::Checker& checker) {
  constexpr uint64t kTimeout = 200'000'000U;
  const auto        TimedOut = []() -> int {
    return fake::access([](const fake::State& state) -> int { return state.timeouts; });
  };

  {
    Setup                setup;
    const Rc<SwvkBuffer> Buffer  = setup.createBuffer();
    const int            iBefore = TimedOut();

    setup.device().setSubmissionTimeout(kTimeout);
    fake::hold(true);
    setup.submit(Buffer);

    while (TimedOut() == iBefore) {
      this_thread::yield();
    }

    checker.check(Buffer->isInUse(SwvkAccess::kRead) && setup.signal().value() == 0U,
                  "after the first timeout, the resources of the list are still kept");
    checker.check(setup.device().getDeviceStatus() == VK_SUCCESS, "and the device is not lost");

    fake::hold(false);
    setup.device().waitForIdle();
    checker.check(!Buffer->isInUse(SwvkAccess::kRead) && setup.signal().value() == setup.count(),
                  "the list is finished once the GPU is done");

    const usize Submitted = fake::submissionCount();
    setup.submit(Buffer);
    setup.device().waitForIdle();
    checker.check(
      setup.device().getDeviceStatus() == VK_SUCCESS && fake::submissionCount() == Submitted + 1U,
      "the queue goes on");
  }

  checker.check(fake::isClean(), "late: nothing is left behind");
}

/// @brief Waiting for the semaphores fails
void checkFailedWait(test::Checker& checker) {
  for (const VkResult Error : {VK_ERROR_DEVICE_LOST, VK_ERROR_OUT_OF_HOST_MEMORY}) {
    {
      Setup                setup;
      const Rc<SwvkBuffer> Buffer = setup.createBuffer();
      fake::access([Error](fake::State& state) -> void { state.waitResult = Error; });

      setup.submit(Buffer);
      setup.device().waitForResource(*Buffer, SwvkAccess::kRead);
      checker.check(setup.device().getDeviceStatus() == Error, "the error is the device status");
      checker.check(countOf(fake::takeLog(), "idle") == (Error == VK_ERROR_DEVICE_LOST ? 0U : 1U),
                    "the queue waits for the device, unless it is lost");

      setup.submit(Buffer);
      setup.device().waitForIdle();
      checker.check(fake::submissionCount() == 1U && setup.signal().value() == setup.count(),
                    "nothing is submitted anymore");
    }

    checker.check(fake::isClean(), "failed wait: nothing is left behind");
  }
}

/// @brief The device is destroyed while the GPU has work left
void checkShutdown(test::Checker& checker) {
  constexpr usize kLists = 10U;
  uint64t         count  = 0U;
  uint64t         value  = 0U;

  {
    Rc<OrderedSignal> signal = makeRc<OrderedSignal>();
    {
      Setup setup;
      fake::hold(true);

      for (usize i = 0U; i < kLists; i++) {
        const Rc<SwvkCommandList> List = setup.record();
        setup.device().submitCommandList(List, 0U);
      }

      count                          = kLists;

      // Another list signals what outlives the device
      const Rc<SwvkCommandList> Last = setup.device().createCommandList();
      Last->init();
      Last->queueSignal(signal, count);
      Last->finalize();
      setup.device().submitCommandList(Last, 0U);

      fake::hold(false);
    }

    value = signal->value();
  }

  checker.check(value == count, "all work is done before the device is destroyed");
  checker.check(fake::isClean(), "shutdown: nothing is left behind");
}

/// @brief The queue itself drops what is left. Only happens if the device was not waited for.
void checkQueueDestruction(test::Checker& checker) {
  {
    Setup setup;

    {
      SwvkSubmissionQueue queue(setup.rc().ptr(), SwvkQueueCallback());
      queue.lockDeviceQueue();
      queue.submit(setup.record(), 0U);
      queue.submit(setup.record(), 0U);
      queue.unlockDeviceQueue();
    }

    checker.check(setup.device().getDeviceStatus() == VK_SUCCESS, "the device can still be used");
    setup.device().waitForIdle();
  }

  checker.check(fake::isClean(), "destroying a queue: nothing is left behind");
}

void checkCreationFailure(test::Checker& checker) {
  Setup setup;

  for (const usize Created : {0U, 1U}) {
    fake::access([Created](fake::State& state) -> void {
      state.semaphoreResults.assign(Created, VK_SUCCESS);
      state.semaphoreResults.push_back(VK_ERROR_OUT_OF_HOST_MEMORY);
    });

    const usize  Before = test::fake::sync::liveSemaphores();
    dakt::string message;

    try {
      const SwvkSubmissionQueue Queue(setup.rc().ptr(), SwvkQueueCallback());
    } catch (const SwvkError& error) {
      message = error.msg();
    }

    checker.check(message == "Failed to create timeline semaphores: VK_ERROR_OUT_OF_HOST_MEMORY",
                  "a queue needs its semaphores");
    checker.check(test::fake::sync::liveSemaphores() == Before, "no semaphore is left");
  }
}

void checkIdleTime(test::Checker& checker) {
  Setup      setup;
  const auto Idle = [&setup]() -> uint64t {
    return setup.device().getStatCounters().getCtr(SwvkStatCounter::kGpuIdleTicks);
  };

  constexpr usize kAttempts = 100U;
  bool            measured  = false;

  // The time only counts from when the thread of the queue begins to wait. On a busy machine it may
  // not even have started by the time that the first Sleep is over.
  for (usize i = 0U; i < kAttempts && !measured; i++) {
    const uint64t Before = Idle();
    ::Sleep(kSettleMs);
    setup.submit();
    setup.device().waitForIdle();
    // Sleep may return a little early
    measured = Idle() - Before >= (kSettleMs - 2U) * kUsPerMs;
  }

  checker.check(measured, "idle time is measured");
}

/// @brief Threads submit, wait and present at the same time
void checkThreads(test::Checker& checker) {
  constexpr usize kThreads = 4U;
  constexpr int   kRounds  = 40;
  constexpr int   kPeriod  = 4;

  {
    Setup              setup;
    SwvkDevice&        device = setup.device();
    Window             window(setup);
    Mutex              mutex;
    dakt::atomic<bool> correct = {true};

    const auto         Submit  = [&](int index) -> void {
      Rc<SwvkBuffer> buffer;
      uint64t        value = 0U;

      {
        // Memory and IDs are what the fakes and the test share
        const dakt::scoped_lock Lock(mutex);
        buffer = setup.createBuffer();
        setup.submit(buffer);
        value = setup.count();
      }

      switch (index % kPeriod) {
        case 0 : device.waitForSubmission(value); break;
        case 1 : device.waitForResource(*buffer, SwvkAccess::kRead); break;
        case 2 : device.waitForFence(setup.signal().fence(), value); break;
        default: device.waitForIdle(); break;
      }

      if (index % kPeriod == 1 && buffer->isInUse(SwvkAccess::kRead)) {
        correct = false;
      }

      // The list has the other reference, or had it
      device.waitForResource(*buffer, SwvkAccess::kRead);
      const dakt::scoped_lock Lock(mutex);
      buffer = nullptr;
    };

    {
      dakt::vector<dakt::unique_ptr<Worker>> workers;
      workers.reserve(kThreads);

      for (usize i = 0U; i < kThreads; i++) {
        workers.push_back(dakt::make_unique<Worker>([&Submit, i]() -> void {
          for (int round = 0; round < kRounds; round++) {
            Submit(round + static_cast<int>(i));
          }
        }));
      }

      for (int i = 0; i < kRounds; i++) {
        correct = window.acquire() == VK_SUCCESS && correct;
        window.present();
      }
    }

    device.waitForIdle();
    window.signal().wait(window.frameId());

    checker.check(correct, "every wait waits long enough");
    checker.check(setup.signal().value()
                    == setup.count()
                    && setup.signal().isOrdered()
                    && window.signal().isOrdered(),
                  "signals are notified in order");
    checker.check(fake::submissionCount()
                    == kThreads
                    * static_cast<usize>(kRounds)
                    && windows::state().presents.size()
                    == static_cast<usize>(kRounds),
                  "everything is submitted once");
  }

  checker.check(fake::isClean(), "threads: nothing is left behind");
}

auto run() -> int {
  constexpr windows::Features kModern = {
   .surfaceCapabilities2  = true,
   .swapchainMaintenance1 = true,
   .mutableFormat         = true,
  };

  test::Checker checker;
  fake::install();

  checkOrder(checker);
  checkRecycling(checker, false);
  checkRecycling(checker, true);
  checkCallback(checker);
  checkFailedSubmission(checker, VK_ERROR_DEVICE_LOST);
  checkFailedSubmission(checker, VK_ERROR_OUT_OF_DEVICE_MEMORY);

  for (const windows::Features& features : {windows::Features(), kModern}) {
    checkLostPresent(checker, features, false);
    checkLostPresent(checker, features, true);
    checkPresenterRelease(checker, features, false);
    checkPresenterRelease(checker, features, true);
  }

  checkFailedPresent(checker);
  checkWaits(checker);
  checkHeldPresent(checker);
  checkLocking(checker);
  checkLimit(checker);
  checkTimeout(checker);
  checkLateGpu(checker);
  checkFailedWait(checker);
  checkShutdown(checker);
  checkQueueDestruction(checker);
  checkCreationFailure(checker);
  checkIdleTime(checker);
  checkThreads(checker);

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
