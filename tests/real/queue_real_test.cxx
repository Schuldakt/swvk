/// @file queue_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Submits command lists from several threads on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/stats.hxx>
#include <sync/signal.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::RealDevice;

constexpr VkDeviceSize          kSize     = VkDeviceSize{64U} << 10U;

constexpr VkPipelineStageFlags2 kTransfer = VK_PIPELINE_STAGE_2_TRANSFER_BIT;

auto                            createBuffer(SwvkDevice& device, bool readback) -> Rc<SwvkBuffer> {
  constexpr VkMemoryPropertyFlags kCached = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                            | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                            | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

  SwvkBufferCreateInfo            info;
  info.size      = kSize;
  info.usage     = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  info.stages    = VK_PIPELINE_STAGE_TRANSFER_BIT;
  info.access    = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
  info.debugName = "Queue buffer";

  return device.createBuffer(info, readback ? kCached : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

/// @returns Whether every word of a buffer has the given value
auto isFilled(const SwvkBuffer& buffer, uint32t value) -> bool {
  const dakt::span Words(static_cast<const uint32t*>(buffer.mapPtr(0U)), kSize / sizeof(uint32t));
  return dakt::ranges::all_of(Words, [value](uint32t word) -> bool { return word == value; });
}

/// @brief Makes everything that was written visible to later commands and the host
void addBarrier(SwvkCommandList& list) {
  auto barrier          = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  barrier.srcStageMask  = kTransfer;
  barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  barrier.dstStageMask  = kTransfer | VK_PIPELINE_STAGE_2_HOST_BIT;
  barrier.dstAccessMask =
    VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT;

  auto info               = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  info.memoryBarrierCount = 1U;
  info.pMemoryBarriers    = &barrier;
  list.cmdPipelineBarrier(SwvkCmdBuffer::kExecBuffer, info);
}

void fill(SwvkCommandList& list, const Rc<SwvkBuffer>& buffer, uint32t value) {
  const SwvkResourceBufferInfo Slice = buffer->getSliceInfo();
  list.track(buffer, SwvkAccess::kWrite);
  list.cmdFillBuffer(SwvkCmdBuffer::kExecBuffer, Slice.buffer, Slice.offset, Slice.size, value);
}

void copy(SwvkCommandList& list, const Rc<SwvkBuffer>& dst, const Rc<SwvkBuffer>& src) {
  const SwvkResourceBufferInfo Dst = dst->getSliceInfo();
  const SwvkResourceBufferInfo Src = src->getSliceInfo();

  auto region                      = vk::makeStruct<VkBufferCopy2>(VK_STRUCTURE_TYPE_BUFFER_COPY_2);
  region.srcOffset                 = Src.offset;
  region.dstOffset                 = Dst.offset;
  region.size                      = kSize;

  auto info        = vk::makeStruct<VkCopyBufferInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2);
  info.srcBuffer   = Src.buffer;
  info.dstBuffer   = Dst.buffer;
  info.regionCount = 1U;
  info.pRegions    = &region;

  list.track(src, SwvkAccess::kRead);
  list.track(dst, SwvkAccess::kWrite);
  list.cmdCopyBuffer(SwvkCmdBuffer::kExecBuffer, info);
}

/// @brief Hands command lists of several threads to a device
class Submitter {

  public:
    explicit Submitter(Rc<SwvkDevice> device)
        : m_device(dakt::move(device)) {}

    [[nodiscard]] auto device() const noexcept -> SwvkDevice& { return *m_device; }

    /// @returns A list that is recording
    [[nodiscard]] auto begin() -> Rc<SwvkCommandList> {
      Rc<SwvkCommandList> list = m_device->createCommandList();
      list->init();
      list->setTrackingId(m_tracking_id.fetch_add(1U) + 1U);
      return list;
    }

    /// @returns The submission ID of the list
    auto submit(const Rc<SwvkCommandList>& list) -> uint64t {
      list->finalize();

      // The IDs have to reach the queue in order
      const dakt::scoped_lock Lock(m_mutex);
      m_submission_id += 1U;
      m_device->submitCommandList(list, m_submission_id);
      return m_submission_id;
    }

    /// @returns The number of lists so far
    [[nodiscard]] auto count() -> uint64t {
      const dakt::scoped_lock Lock(m_mutex);
      return m_submission_id;
    }

  private:
    Rc<SwvkDevice>        m_device;
    dakt::atomic<uint64t> m_tracking_id = {0U};
    Mutex                 m_mutex;
    uint64t               m_submission_id = 0U;
};

/// @brief One thread: fills a buffer on the GPU, reads it back with another list, waits, compares
/// @returns The number of rounds with the right result
auto runThread(Submitter& submitter, uint32t seed, uint32t rounds) -> uint32t {
  constexpr uint32t     kWaits     = 4U;
  constexpr uint32t     kSeedShift = 16U;

  SwvkDevice&           device     = submitter.device();
  const Rc<SwvkBuffer>  Video      = createBuffer(device, false);
  const Rc<SwvkBuffer>  Readback   = createBuffer(device, true);
  const Rc<SwvkFence>   Timeline   = device.createFence({});
  const Rc<sync::Fence> Done       = makeRc<sync::Fence>();
  uint32t               correct    = 0U;

  for (uint32t i = 1U; i <= rounds; i++) {
    const uint32t             Value = (seed << kSeedShift) + i;

    const Rc<SwvkCommandList> First = submitter.begin();
    fill(*First, Video, Value);
    addBarrier(*First);
    submitter.submit(First);

    const Rc<SwvkCommandList> Second = submitter.begin();
    copy(*Second, Readback, Video);
    addBarrier(*Second);
    Second->signalFence(Timeline, i);
    Second->queueSignal(Done, i);
    const uint64t Id = submitter.submit(Second);

    switch (i % kWaits) {
      case 0U: device.waitForIdle(); break;
      case 1U: device.waitForResource(*Readback, SwvkAccess::kRead); break;
      case 2U: device.waitForFence(*Done, i); break;
      default:
        // Only the submission, so the rest is up to the fence
        device.waitForSubmission(Id);
        device.waitForFence(*Done, i);
        break;
    }

    correct += isFilled(*Readback, Value) && Timeline->getValue() == i ? 1U : 0U;
  }

  return correct;
}

void checkThreads(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t     kThreads = 4U;
  constexpr uint32t     kRounds  = 60U;

  Submitter             submitter(real.device());
  dakt::atomic<uint32t> correct = {0U};

  {
    dakt::vector<Thread> threads;
    threads.reserve(kThreads);

    for (uint32t i = 0U; i < kThreads; i++) {
      threads.emplace_back(
        [&submitter, &correct, i]() -> void { correct += runThread(submitter, i + 1U, kRounds); });
    }

    for (Thread& thread : threads) {
      thread.join();
    }
  }

  const SwvkDevice& device = submitter.device();
  checker.check(correct == kThreads * kRounds, "every thread reads what it has written");
  checker.check(device.getDeviceStatus() == VK_SUCCESS, "no submission fails");
  checker.check(submitter.count() == uint64t{2U} * kThreads * kRounds, "every list is submitted");
  checker.check(submitter.device().getStatCounters().getCtr(SwvkStatCounter::kQueueSubmitCount)
                  == submitter.count(),
                "every list is counted");
}

/// @brief Everything is submitted at once, and the device is released without waiting for it
void checkPending(test::Checker& checker, const RealDevice& real, const Rc<sync::Fence>& done) {
  constexpr uint32t kLists = 100U;

  Submitter         submitter(real.device());

  {
    const Rc<SwvkBuffer> Buffer = createBuffer(submitter.device(), false);

    for (uint32t i = 1U; i <= kLists; i++) {
      const Rc<SwvkCommandList> List = submitter.begin();
      fill(*List, Buffer, i);
      addBarrier(*List);
      List->queueSignal(done, i);
      submitter.submit(List);
    }
  }

  checker.check(submitter.count() == kLists, "all lists are queued");
}

/// @brief Turns on synchronization validation for the devices that are created next
void setSyncValidation(bool enable) {
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", enable ? "1" : nullptr);
}

/// @brief Leaves out the barrier between two lists on purpose
/// @returns Whether the validation layer noticed, or nothing if there is no layer
auto detectsHazards(test::Checker& checker) -> dakt::optional<bool> {
  RealDevice real(checker);
  bool       found = false;

  {
    Submitter            submitter(real.device());
    const Rc<SwvkBuffer> Buffer = createBuffer(submitter.device(), false);

    for (uint32t i = 0U; i < 2U; i++) {
      const Rc<SwvkCommandList> List = submitter.begin();
      fill(*List, Buffer, i);
      submitter.submit(List);
    }

    submitter.device().waitForIdle();

    for (const dakt::string& message : real.takeMessages()) {
      found = found || message.contains("SYNC-HAZARD-WRITE-AFTER-WRITE");
    }
  }

  const bool bValidated = real.isValidated();
  real.finish();
  return bValidated ? dakt::optional<bool>(found) : dakt::nullopt;
}

void run(test::Checker& checker) {
  setSyncValidation(true);

  if (const auto Detected = detectsHazards(checker); Detected.has_value()) {
    checker.check(*Detected, "synchronization validation finds a missing barrier");
    dakt::cout << "synchronization validation is " << (*Detected ? "on\n" : "NOT on\n");
  }

  test::real::forEachModel(
    checker, [&checker](const RealDevice& real) -> void { checkThreads(checker, real); });

  for (const dakt::string_view Debug : {test::real::kValidation, dakt::string_view("hang")}) {
    constexpr uint64t     kLast = 100U;
    const Rc<sync::Fence> Done  = makeRc<sync::Fence>();
    RealDevice            real(checker, {.debug = Debug});
    checkPending(checker, real, Done);
    real.finish();
    checker.check(Done->value() == kLast, "the device finishes its work before it is destroyed");
  }

  setSyncValidation(false);
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
