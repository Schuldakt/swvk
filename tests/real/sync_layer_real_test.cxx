/// @file sync_layer_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shows a false report of synchronization validation, with plain Vulkan commands
/// @version 0.1
/// @date 2026-12-26
///
/// The Khronos validation layer (seen with 1.4.350) sometimes reports a WRITE_AFTER_WRITE hazard
/// when command lists of the backend are in flight after an upload on the transfer queue. This test
/// has the smallest sequence that does it:
///
/// 1. Transfer queue: write a buffer, release barrier, signal T = 1.
/// 2. Graphics queue: wait for T = 1, acquire barrier, overwrite the buffer, barrier, signal G = 1.
/// 3. Host: call vkWaitSemaphores or vkGetSemaphoreCounterValue for G.
/// 4. Transfer queue: write some other buffer, release barrier, signal T = 2.
/// 5. Graphics queue: wait for T = 2, overwrite the first buffer again.
///
/// The semaphore waits have the stage TOP_OF_PIPE, as in upstream. The write in step 5 is ordered.
/// The release barrier in step 1 makes the first write available. The semaphore is an execution
/// dependency from all commands to all commands: that is what BOTTOM_OF_PIPE means for the signal
/// and TOP_OF_PIPE for the wait, only without any access. The
/// acquire barrier in step 2 continues the chain and makes the write visible to the copies of all
/// later submissions to the graphics queue, and the barrier behind it does the same for the second
/// write. Without step 3, the layer agrees. A host command cannot take that away, least of all a
/// query that returns 0.
///
/// The reason is in SyncValidator::WaitForSemaphore() of the layer. It forgets the accesses of the
/// queue that has signaled the semaphore, but not those that this queue had waited for itself
/// (there is a TODO about it). The second write is gone then, and the first one is not, since the
/// state of the transfer queue still has it, without the barriers of the graphics queue. The wait
/// in step 5 brings it back from there. A query that returns 0 is taken for a wait for the oldest
/// signal.
///
/// The backend queries the graphics queue in SwvkCommandList::waitFence(), as upstream does. Its
/// semaphore waits have the stage ALL_COMMANDS instead, which makes each one a full memory
/// dependency: the layer then has nothing left to forget. This test checks that, with the same steps.
/// It fails if the layer ever reports something there. If it stops to report the first form, only a
/// line of the output changes.
///
/// Layer 1.4.370 (2026-12-31) no longer reports the first form. It does not report the sequence
/// without the acquire barrier either, which 1.4.350 did, so that is printed and not checked.

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_recording.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/memory.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::context::createBuffer;
using test::context::createStaging;
using test::context::kSysmem;
using test::context::kVidmem;
using test::context::readBytes;
using test::real::RealDevice;

constexpr VkDeviceSize kSize = 256U;

/// @brief What the host does while the second upload has not been submitted yet
enum class HostCommand : uint8t {
  kNone,
  /// Wait for the graphics queue
  kWait,
  /// Wait for the graphics queue and for the upload that it had waited for
  kWaitForBoth,
  /// Query the counter of the graphics queue until the commands are done
  kQuery,
  /// Query the counter once while the commands are running
  kEarlyQuery,
};

constexpr VkPipelineStageFlags2 kTop = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;

/// What SwvkCommandList::submit() waits with
constexpr VkPipelineStageFlags2 kAll = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

/// @brief One value of a timeline semaphore
struct SyncPoint {
    VkSemaphore semaphore = VK_NULL_HANDLE;
    uint64t     value     = 0U;
};

/// @brief A queue with a command pool and a timeline semaphore
class Queue {

  public:
    /// @param waitStages Stages that wait for semaphores
    Queue(const Rc<vk::DeviceFn>& vkd,
          const SwvkDeviceQueue&  queue,
          VkPipelineStageFlags2   waitStages)
        : m_vkd(vkd)
        , m_queue(queue.queueHandle)
        , m_wait_stages(waitStages) {
      auto poolInfo =
        vk::makeStruct<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
      poolInfo.queueFamilyIndex = queue.queueFamily;
      m_vkd->vkCreateCommandPool(m_vkd->device(), &poolInfo, nullptr, &m_pool);

      auto typeInfo =
        vk::makeStruct<VkSemaphoreTypeCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO);
      typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;

      auto semaphoreInfo =
        vk::makeStruct<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
      semaphoreInfo.pNext = &typeInfo;
      m_vkd->vkCreateSemaphore(m_vkd->device(), &semaphoreInfo, nullptr, &m_timeline.semaphore);
    }

    /// The device has to be idle
    ~Queue() {
      m_vkd->vkDestroySemaphore(m_vkd->device(), m_timeline.semaphore, nullptr);
      m_vkd->vkDestroyCommandPool(m_vkd->device(), m_pool, nullptr);
    }

    Queue(const Queue&)                    = delete;
    Queue(Queue&&)                         = delete;
    auto operator=(const Queue&) -> Queue& = delete;
    auto operator=(Queue&&) -> Queue&      = delete;

    /// @returns What the last submission signals
    [[nodiscard]] auto last() const noexcept -> const SyncPoint& { return m_timeline; }

    /// @brief Submits commands that signal the next value of the timeline
    /// @param wait What to wait for. Nothing if the value is 0.
    /// @param record Called with the command buffer
    template <typename Fn> void submit(const SyncPoint& wait, const Fn& record) {
      auto allocateInfo =
        vk::makeStruct<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
      allocateInfo.commandPool        = m_pool;
      allocateInfo.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      allocateInfo.commandBufferCount = 1U;

      auto commandInfo =
        vk::makeStruct<VkCommandBufferSubmitInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
      m_vkd->vkAllocateCommandBuffers(m_vkd->device(), &allocateInfo, &commandInfo.commandBuffer);

      auto beginInfo =
        vk::makeStruct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      m_vkd->vkBeginCommandBuffer(commandInfo.commandBuffer, &beginInfo);
      record(commandInfo.commandBuffer);
      m_vkd->vkEndCommandBuffer(commandInfo.commandBuffer);

      m_timeline.value                 += 1U;

      const VkSemaphoreSubmitInfo Wait  = makeInfo(wait, m_wait_stages);
      const VkSemaphoreSubmitInfo Signal =
        makeInfo(m_timeline, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);

      auto submitInfo = vk::makeStruct<VkSubmitInfo2>(VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
      submitInfo.waitSemaphoreInfoCount   = wait.value != 0U ? 1U : 0U;
      submitInfo.pWaitSemaphoreInfos      = &Wait;
      submitInfo.commandBufferInfoCount   = 1U;
      submitInfo.pCommandBufferInfos      = &commandInfo;
      submitInfo.signalSemaphoreInfoCount = 1U;
      submitInfo.pSignalSemaphoreInfos    = &Signal;
      m_vkd->vkQueueSubmit2(m_queue, 1U, &submitInfo, VK_NULL_HANDLE);
    }

  private:
    Rc<vk::DeviceFn>          m_vkd;
    VkQueue                   m_queue       = VK_NULL_HANDLE;
    VkPipelineStageFlags2     m_wait_stages = kAll;
    VkCommandPool             m_pool        = VK_NULL_HANDLE;
    SyncPoint                 m_timeline;

    [[nodiscard]] static auto makeInfo(const SyncPoint& point, VkPipelineStageFlags2 stages)
      -> VkSemaphoreSubmitInfo {
      auto info = vk::makeStruct<VkSemaphoreSubmitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
      info.semaphore = point.semaphore;
      info.value     = point.value;
      info.stageMask = stages;
      return info;
    }
};

/// @brief The five steps
class Sequence {

  public:
    Sequence(const RealDevice& real, VkPipelineStageFlags2 waitStages)
        : m_device(real.device())
        , m_vkd(real.device()->vkd())
        , m_transfer(m_vkd, real.device()->queues().transfer, waitStages)
        , m_graphics(m_vkd, real.device()->queues().graphics, waitStages)
        , m_first(createStaging(*m_device, dakt::vector<uint8t>(kSize, 1U)))
        , m_second(createStaging(*m_device, dakt::vector<uint8t>(kSize, 2U)))
        , m_third(createStaging(*m_device, dakt::vector<uint8t>(kSize, 3U)))
        , m_target(createBuffer(*m_device, kSize, kVidmem))
        , m_other(createBuffer(*m_device, kSize, kVidmem))
        , m_result(createBuffer(*m_device, kSize, kSysmem)) {}

    /// @param acquire Whether the graphics queue has a barrier after the first upload
    /// @param command What the host does in the third step
    /// @returns What the graphics queue has written last
    auto run(bool acquire, HostCommand command) -> uint8t {
      constexpr VkAccessFlags2 kWrite = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      constexpr VkAccessFlags2 kAny   = kWrite | VK_ACCESS_2_TRANSFER_READ_BIT;

      m_transfer.submit({}, [&](VkCommandBuffer commands) -> void {
        copy(commands, *m_target, *m_first);
        barrier(commands, kWrite, VK_ACCESS_2_NONE);
      });

      m_graphics.submit(m_transfer.last(), [&](VkCommandBuffer commands) -> void {
        if (acquire) {
          barrier(commands, VK_ACCESS_2_NONE, kAny);
        }

        if (command == HostCommand::kEarlyQuery) {
          keepBusy(commands);
        }

        copy(commands, *m_target, *m_second);
        barrier(commands, kWrite, kAny);
      });

      runOnHost(command);

      m_transfer.submit({}, [&](VkCommandBuffer commands) -> void {
        copy(commands, *m_other, *m_first);
        barrier(commands, kWrite, VK_ACCESS_2_NONE);
      });

      m_graphics.submit(m_transfer.last(), [&](VkCommandBuffer commands) -> void {
        copy(commands, *m_target, *m_third);
        barrier(commands, kWrite, kAny);
        copy(commands, *m_result, *m_target);
        test::real::fullBarrier(*m_vkd, commands);
      });

      m_device->waitForIdle();
      return readBytes(*m_result).front();
    }

  private:
    Rc<SwvkDevice>   m_device;
    Rc<vk::DeviceFn> m_vkd;
    Queue            m_transfer;
    Queue            m_graphics;
    Rc<SwvkBuffer>   m_first;
    Rc<SwvkBuffer>   m_second;
    Rc<SwvkBuffer>   m_third;
    Rc<SwvkBuffer>   m_target;
    Rc<SwvkBuffer>   m_other;
    Rc<SwvkBuffer>   m_result;

    void copy(VkCommandBuffer commands, const SwvkBuffer& dst, const SwvkBuffer& src) const {
      const SwvkResourceBufferInfo Dst = dst.getSliceInfo();
      const SwvkResourceBufferInfo Src = src.getSliceInfo();

      auto region      = vk::makeStruct<VkBufferCopy2>(VK_STRUCTURE_TYPE_BUFFER_COPY_2);
      region.srcOffset = Src.offset;
      region.dstOffset = Dst.offset;
      region.size      = kSize;

      auto info        = vk::makeStruct<VkCopyBufferInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2);
      info.srcBuffer   = Src.buffer;
      info.dstBuffer   = Dst.buffer;
      info.regionCount = 1U;
      info.pRegions    = &region;
      m_vkd->vkCmdCopyBuffer2(commands, &info);
    }

    void barrier(VkCommandBuffer commands, VkAccessFlags2 src, VkAccessFlags2 dst) const {
      auto memory          = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
      memory.srcStageMask  = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
      memory.srcAccessMask = src;
      memory.dstStageMask  = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
      memory.dstAccessMask = dst;

      auto info            = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
      info.memoryBarrierCount = 1U;
      info.pMemoryBarriers    = &memory;
      m_vkd->vkCmdPipelineBarrier2(commands, &info);
    }

    /// @brief Records enough work for the host to come first
    void keepBusy(VkCommandBuffer commands) const {
      constexpr uint32t kRepeats = 30'000U;

      for (uint32t i = 0U; i < kRepeats; i++) {
        copy(commands, *m_result, *m_first);
        barrier(commands,
                VK_ACCESS_2_TRANSFER_WRITE_BIT,
                VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
      }
    }

    /// @returns The counter of the graphics queue
    [[nodiscard]] auto queryGraphics() const -> uint64t {
      uint64t value = 0U;
      m_vkd->vkGetSemaphoreCounterValue(m_vkd->device(), m_graphics.last().semaphore, &value);
      return value;
    }

    void wait(dakt::span<const SyncPoint> points) const {
      dakt::vector<VkSemaphore> semaphores;
      dakt::vector<uint64t>     values;

      for (const SyncPoint& point : points) {
        semaphores.push_back(point.semaphore);
        values.push_back(point.value);
      }

      auto info = vk::makeStruct<VkSemaphoreWaitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
      info.semaphoreCount = static_cast<uint32t>(points.size());
      info.pSemaphores    = semaphores.data();
      info.pValues        = values.data();
      m_vkd->vkWaitSemaphores(m_vkd->device(), &info, dakt::numeric_limits<uint64t>::max());
    }

    void runOnHost(HostCommand command) const {
      switch (command) {
        case HostCommand::kNone: break;
        case HostCommand::kWait: wait(dakt::array{m_graphics.last()}); break;
        case HostCommand::kWaitForBoth:
          wait(dakt::array{m_graphics.last(), m_transfer.last()});
          break;

        case HostCommand::kQuery:
          while (queryGraphics() < m_graphics.last().value) {
          }
          break;

        case HostCommand::kEarlyQuery:
          if (queryGraphics() != 0U) {
            dakt::cout << "  the commands were done before the early query\n";
          }
          break;
      }
    }
};

/// @brief Runs the sequence on a device of its own
/// @returns The messages of the layer
auto collectMessages(test::Checker&        checker,
                     VkPipelineStageFlags2 waitStages,
                     bool                  acquire,
                     HostCommand           command) -> dakt::vector<dakt::string> {
  RealDevice real(checker);

  if (!real.isValidated()) {
    throw test::real::SkipError("the validation layer is not installed");
  }

  if (!real.device()->hasDedicatedTransferQueue()) {
    throw test::real::SkipError("there is no transfer queue");
  }

  const uint8t Last                         = Sequence(real, waitStages).run(acquire, command);

  // Taken out before the device goes, so that they do not fail the test
  const dakt::vector<dakt::string> Messages = real.takeMessages();
  real.finish();

  checker.check(Last == 3U, "the last write wins");
  checker.check(dakt::ranges::all_of(Messages,
                                     [](const dakt::string& message) -> bool {
                                       return message.starts_with("SYNC-HAZARD-WRITE-AFTER-WRITE");
                                     }),
                "no other message");
  return Messages;
}

void run(test::Checker& checker) {
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  // What the reports below look like when they are right. Layer 1.4.350 reports this one, layer
  // 1.4.370 takes the semaphore for a full dependency and reports nothing, so it only prints.
  // That the layer finds a missing barrier at all is checked in queue_real_test.cxx.
  const bool bControl = !collectMessages(checker, kTop, false, HostCommand::kNone).empty();
  dakt::cout
    << "  without the acquire barrier: "
    << (bControl ? "reported" : "no report, as with layer 1.4.370")
    << '\n';

  checker.check(collectMessages(checker, kTop, true, HostCommand::kNone).empty(),
                "the layer accepts the commands");
  checker.check(collectMessages(checker, kTop, true, HostCommand::kWaitForBoth).empty(),
                "also after a wait for both queues");

  // The same commands. Whether the layer still has the problem does not decide about the test.
  struct Case {
      HostCommand       command = HostCommand::kNone;
      dakt::string_view name;
  };

  for (const Case& entry : {
        Case{      .command = HostCommand::kWait, .name = "a wait for the graphics queue"},
        Case{     .command = HostCommand::kQuery, .name = "a query of the graphics queue"},
        Case{.command = HostCommand::kEarlyQuery,        .name = "a query that returns 0"},
  }) {
    const bool bReported = !collectMessages(checker, kTop, true, entry.command).empty();
    dakt::cout
      << "  after "
      << entry.name
      << ": "
      << (bReported ? "false report" : "no report, so the layer may have been fixed")
      << '\n';
  }

  // The way the backend waits. The barrier of the first upload is not even needed then.
  for (const HostCommand Command : {HostCommand::kNone,
                                    HostCommand::kWait,
                                    HostCommand::kWaitForBoth,
                                    HostCommand::kQuery,
                                    HostCommand::kEarlyQuery}) {
    for (const bool bAcquire : {true, false}) {
      checker.check(collectMessages(checker, kAll, bAcquire, Command).empty(),
                    "no report if all commands wait");
    }
  }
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
