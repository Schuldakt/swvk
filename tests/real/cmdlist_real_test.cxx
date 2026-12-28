/// @file cmdlist_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Records and submits command lists on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <d3d9/shaders/convert_l6v5u5_comp.hxx>
#include <hud/shaders/time_eval_comp.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/descriptor_pool.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shaders/present_frag.hxx>
#include <swtor-vk/shaders/present_vert.hxx>
#include <swtor-vk/stats.hxx>
#include <sync/signal.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::RealDevice;
using Cmd                                    = SwvkCmdBuffer;
using Bytes                                  = dakt::vector<uint8t>;

constexpr VkMemoryPropertyFlags kVidmem      = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kCached      = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                               | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                               | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

constexpr VkPipelineStageFlags2 kCopy        = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
constexpr VkAccessFlags2        kCopyRead    = VK_ACCESS_2_TRANSFER_READ_BIT;
constexpr VkAccessFlags2        kCopyWrite   = VK_ACCESS_2_TRANSFER_WRITE_BIT;
constexpr VkPipelineStageFlags2 kCompute     = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
constexpr VkPipelineStageFlags2 kOutput      = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
constexpr VkAccessFlags2        kOutputWrite = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;

constexpr VkShaderStageFlags kGraphics = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

constexpr VkFormat           kColor    = VK_FORMAT_R8G8B8A8_UNORM;
constexpr uint32t            kWidth    = 64U;
constexpr uint32t            kHeight   = 32U;
constexpr uint32t            kTexel    = 4U;

template <typename T> auto   structOf(VkStructureType type) -> T {
  return vk::makeStruct<T>(type);
}

void require(VkResult status) {
  if (status != VK_SUCCESS) {
    throw SwvkError("A Vulkan call of the test failed");
  }
}

/// @brief Steps through values without any visible pattern
class Sequence {

  public:
    /// @returns A number below @p count
    [[nodiscard]] auto next(uint32t count) noexcept -> uint32t {
      constexpr uint64t kStep    = 0x9E3779B97F4A7C15ULL;
      constexpr uint64t kFactor  = 0xBF58476D1CE4E5B9ULL;

      m_value                   += kStep;
      return static_cast<uint32t>(((m_value ^ (m_value >> bit::kBitsPerDword)) * kFactor)
                                  >> bit::kBitsPerDword)
             % count;
    }

  private:
    uint64t m_value = 0U;
};

/// @brief A signal that stops the thread that signals it until it is opened
///
/// Queued with a command list, it keeps the submission queue from releasing the lists after it.
class Gate final : public sync::Signal {

  public:
    [[nodiscard]] auto value() const -> uint64t override { return m_reached.value(); }

    void               signal(uint64t value) override {
      m_opened.wait(value);
      m_reached.signal(value);
    }

    void wait(uint64t value) override { m_reached.wait(value); }

    void open(uint64t value) { m_opened.signal(value); }

  private:
    sync::Fence m_opened;
    sync::Fence m_reached;
};

/// @brief The part of the context that this test needs: a command list, and the barriers between
///        its commands
///
/// @ref use does what @c acquireResources and @c releaseResources do upstream, except that layout
/// transitions stay where they are. Every barrier comes from the tracker and the batches, so that
/// synchronization validation checks these.
class Recorder {

  public:
    explicit Recorder(const Rc<SwvkDevice>& device)
        : m_device(device)
        , m_done(makeRc<sync::Fence>())
        , m_list(device->createCommandList())
        , m_batches{SwvkBarrierBatch(*device, Cmd::kExecBuffer),
                    SwvkBarrierBatch(*device, Cmd::kInitBuffer),
                    SwvkBarrierBatch(*device, Cmd::kInitBarriers),
                    SwvkBarrierBatch(*device, Cmd::kSdmaBuffer),
                    SwvkBarrierBatch(*device, Cmd::kSdmaBarriers)} {
      if (device->canUseDescriptorHeap() || device->canUseDescriptorBuffer()) {
        m_heap = makeRc<SwvkResourceDescriptorHeap>(device.ptr());
      } else {
        m_pool = makeRc<SwvkDescriptorPool>(device.ptr());
      }

      begin();
    }

    /// The device has to be done with the lists before the descriptors go away
    ~Recorder() { m_device->waitForIdle(); }

    Recorder(const Recorder&)                                  = delete;
    Recorder(Recorder&&)                                       = delete;
    auto               operator=(const Recorder&) -> Recorder& = delete;
    auto               operator=(Recorder&&) -> Recorder&      = delete;

    [[nodiscard]] auto list() const noexcept -> const Rc<SwvkCommandList>& { return m_list; }

    [[nodiscard]] auto device() const noexcept -> SwvkDevice& { return *m_device; }

    /// @brief Synchronizes the next command in the execution command buffer with everything before
    /// @param accesses What the command does. All resources are tracked.
    void use(dakt::span<const SwvkResourceAccess> accesses) {
      SwvkBarrierBatch& batch      = batchOf(Cmd::kExecBuffer);
      bool              needsFlush = false;

      for (const SwvkResourceAccess& access : accesses) {
        const bool             bWrite = (access.access & vk::kAccessWriteMask) != 0U;
        const SwvkAddressRange Range  = rangeOf(access);

        needsFlush = addTransition(batch, access)
                     || needsFlush
                     || m_tracker.findRange(Range, SwvkAccess::kWrite)
                     || (bWrite && m_tracker.findRange(Range, SwvkAccess::kRead));
      }

      if (needsFlush) {
        batch.flush(m_list);
        m_tracker.clear();
      }

      for (const SwvkResourceAccess& access : accesses) {
        const bool bWrite = (access.access & vk::kAccessWriteMask) != 0U;
        const auto Kind   = bWrite ? SwvkAccess::kWrite : SwvkAccess::kRead;

        addRelease(batch, access);

        if (bWrite) {
          m_tracker.insertRange(rangeOf(access), SwvkAccess::kWrite);
        }

        if ((access.access & vk::kAccessReadMask) != 0U) {
          m_tracker.insertRange(rangeOf(access), SwvkAccess::kRead);
        }

        track(access, Kind);
      }
    }

    void use(const SwvkResourceAccess& access) { use(dakt::span(&access, 1U)); }

    /// @brief Announces an access in a command buffer that is executed before all others
    ///
    /// The resource must not have been used in this list.
    void useEarly(Cmd cmdBuffer, const SwvkResourceAccess& access) {
      const bool bSdma = cmdBuffer == Cmd::kSdmaBuffer;

      if (addTransition(batchOf(bSdma ? Cmd::kSdmaBarriers : Cmd::kInitBarriers), access)) {
        batchOf(bSdma ? Cmd::kSdmaBarriers : Cmd::kInitBarriers).flush(m_list);
      }

      if (bSdma && access.image != nullptr && m_device->hasDedicatedTransferQueue()) {
        // The image changes its owner, which takes a barrier on both queues
        auto barrier                = imageBarrier(access);
        barrier.srcStageMask        = access.stages;
        barrier.srcAccessMask       = access.access;
        barrier.dstStageMask        = access.stages;
        barrier.oldLayout           = access.imageLayout;
        barrier.newLayout           = access.imageLayout;
        barrier.srcQueueFamilyIndex = m_device->queues().transfer.queueFamily;
        barrier.dstQueueFamilyIndex = m_device->queues().graphics.queueFamily;
        batchOf(Cmd::kSdmaBuffer).addImageBarrier(barrier);

        barrier.srcAccessMask = 0U;
        barrier.dstStageMask  = access.image->info().stages;
        barrier.dstAccessMask = access.image->info().access;
        batchOf(Cmd::kInitBarriers).addImageBarrier(barrier);
      } else if (bSdma && access.buffer != nullptr && m_device->hasDedicatedTransferQueue()) {
        // Buffers have no owner, but it still takes a barrier on each side of the semaphore
        auto barrier          = structOf<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
        barrier.srcStageMask  = access.stages;
        barrier.srcAccessMask = access.access;
        barrier.dstStageMask  = access.stages;
        batchOf(Cmd::kSdmaBuffer).addMemoryBarrier(barrier);

        barrier.srcAccessMask = 0U;
        barrier.dstStageMask  = access.buffer->info().stages;
        barrier.dstAccessMask = access.buffer->info().access;
        batchOf(Cmd::kInitBarriers).addMemoryBarrier(barrier);
      } else {
        addRelease(batchOf(cmdBuffer), access);
      }

      track(access, SwvkAccess::kWrite);
    }

    /// @brief Ends the current set of command buffers. The list goes on.
    void split() {
      flushBatches();
      m_list->next();
    }

    /// @brief Hands the list to the submission queue, which submits it before this returns
    /// @returns The device status
    [[nodiscard]] auto submit() -> VkResult {
      flushBatches();
      m_list->queueSignal(m_done, m_tracking_id);
      m_list->finalize();
      m_device->submitCommandList(m_list, m_tracking_id);
      m_device->waitForSubmission(m_tracking_id);
      return m_device->getDeviceStatus();
    }

    /// @brief Waits for the list, and begins the next one
    void finish() {
      m_device->waitForFence(*m_done, m_tracking_id);
      require(m_device->getDeviceStatus());

      m_list = m_device->createCommandList();
      begin();
    }

    /// @brief Submits the list, waits for it and begins the next one
    void run() {
      require(submit());
      finish();
    }

  private:
    Rc<SwvkDevice> m_device;
    /// Signaled with the tracking ID of every list that the GPU is done with
    Rc<sync::Fence>                                m_done;
    Rc<SwvkCommandList>                            m_list;
    Rc<SwvkResourceDescriptorHeap>                 m_heap;
    Rc<SwvkDescriptorPool>                         m_pool;

    SwvkBarrierTracker                             m_tracker;
    dakt::array<SwvkBarrierBatch, kCmdBufferCount> m_batches;

    uint64t                                        m_tracking_id = 0U;

    void                                           begin() {
      m_tracking_id += 1U;
      m_list->init();
      m_list->setTrackingId(m_tracking_id);

      if (m_heap != nullptr) {
        m_list->setDescriptorHeap(m_heap);
      } else {
        m_list->setDescriptorPool(m_pool);
      }
    }

    [[nodiscard]] auto batchOf(Cmd cmdBuffer) noexcept -> SwvkBarrierBatch& {
      return m_batches[static_cast<usize>(cmdBuffer)];
    }

    /// The host reads results after any list, so all barriers include it
    void flushBatches() {
      for (const Cmd CmdBuffer : {Cmd::kSdmaBarriers,
                                  Cmd::kSdmaBuffer,
                                  Cmd::kInitBarriers,
                                  Cmd::kInitBuffer,
                                  Cmd::kExecBuffer}) {
        batchOf(CmdBuffer).finalize(m_list);
      }

      m_tracker.clear();
    }

    void track(const SwvkResourceAccess& access, SwvkAccess kind) {
      if (access.buffer != nullptr) {
        m_list->track(access.buffer, kind);
      } else {
        m_list->track(access.image, kind);
      }
    }

    static auto rangeOf(const SwvkResourceAccess& access) -> SwvkAddressRange {
      SwvkAddressRange range;

      if (access.buffer != nullptr) {
        range.resource   = access.buffer->getResourceId();
        range.rangeStart = access.bufferOffset;
        range.rangeEnd   = access.bufferOffset + access.bufferSize - 1U;
      } else {
        // Only whole mip levels, or one of them, are used here
        const VkImageSubresourceRange& subresources = access.imageSubresources;
        range.resource                              = access.image->getResourceId();
        range.rangeStart = access.image->getSubresourceStartAddress(subresources.baseMipLevel,
                                                                    subresources.baseArrayLayer);
        range.rangeEnd   = access.image->getSubresourceEndAddress(
          subresources.baseMipLevel + subresources.levelCount - 1U,
          subresources.baseArrayLayer + subresources.layerCount - 1U);
      }

      return range;
    }

    static auto imageBarrier(const SwvkResourceAccess& access) -> VkImageMemoryBarrier2 {
      auto barrier = structOf<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
      barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.image               = access.image->handle();
      barrier.subresourceRange    = access.imageSubresources;
      return barrier;
    }

    /// @brief Brings an image into the layout that an access needs
    /// @returns Whether that takes a barrier
    static auto addTransition(SwvkBarrierBatch& batch, const SwvkResourceAccess& access) -> bool {
      if (access.image == nullptr) {
        return false;
      }

      const VkImageLayout Current = access.image->queryLayout(access.imageSubresources);

      if (Current == access.imageLayout) {
        return false;
      }

      const bool bUndefined = Current == VK_IMAGE_LAYOUT_UNDEFINED;
      auto       barrier    = imageBarrier(access);
      barrier.srcStageMask =
        bUndefined ? access.stages : VkPipelineStageFlags2{access.image->info().stages};
      barrier.srcAccessMask = bUndefined ? 0U : VkAccessFlags2{access.image->info().access};
      barrier.dstStageMask  = access.stages;
      barrier.dstAccessMask = access.access;
      barrier.oldLayout     = Current;
      barrier.newLayout     = access.imageLayout;
      batch.addImageBarrier(barrier);

      access.image->trackLayout(access.imageSubresources, access.imageLayout);
      return true;
    }

    /// @brief Makes an access visible to everything else that the resource may be used for
    static void addRelease(SwvkBarrierBatch& batch, const SwvkResourceAccess& access) {
      if (access.buffer != nullptr) {
        auto barrier          = structOf<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
        barrier.srcStageMask  = access.stages;
        barrier.srcAccessMask = access.access;
        barrier.dstStageMask  = access.buffer->info().stages;
        barrier.dstAccessMask = access.buffer->info().access;
        batch.addMemoryBarrier(barrier);
      } else {
        auto barrier          = imageBarrier(access);
        barrier.srcStageMask  = access.stages;
        barrier.srcAccessMask = access.access;
        barrier.dstStageMask  = access.image->info().stages;
        barrier.dstAccessMask = access.image->info().access;
        barrier.oldLayout     = access.imageLayout;
        barrier.newLayout     = access.imageLayout;
        batch.addImageBarrier(barrier);
      }
    }
};

auto createBuffer(SwvkDevice&           device,
                  VkDeviceSize          size,
                  VkMemoryPropertyFlags memory,
                  VkBufferUsageFlags    usage = 0U) -> Rc<SwvkBuffer> {
  SwvkBufferCreateInfo info;
  info.size      = size;
  info.usage     = usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  info.stages    = VK_PIPELINE_STAGE_TRANSFER_BIT;
  info.access    = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
  info.debugName = "Command list buffer";

  if (usage != 0U) {
    info.stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                   | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT
                   | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
    info.access |= VK_ACCESS_SHADER_READ_BIT
                   | VK_ACCESS_SHADER_WRITE_BIT
                   | VK_ACCESS_INDIRECT_COMMAND_READ_BIT
                   | VK_ACCESS_INDEX_READ_BIT;
  }

  if (memory != kVidmem) {
    info.stages |= VK_PIPELINE_STAGE_HOST_BIT;
    info.access |= VK_ACCESS_HOST_READ_BIT;
  }

  return device.createBuffer(info, memory);
}

template <typename T = uint8t> auto contents(const SwvkBuffer& buffer) -> dakt::span<T> {
  return {static_cast<T*>(buffer.mapPtr(0U)), static_cast<usize>(buffer.info().size / sizeof(T))};
}

/// @brief Fills a buffer with bytes that depend on the position
void fill(const SwvkBuffer& buffer, uint32t seed) {
  constexpr uint32t kFactor = 0x9E3779B1U;
  uint32t           value   = seed;

  for (uint8t& byte : contents(buffer)) {
    value = (value * kFactor) + 1U;
    byte  = static_cast<uint8t>(value >> bit::kBitsPerWord);
  }
}

auto wholeBuffer(SwvkBuffer& buffer, VkPipelineStageFlags2 stages, VkAccessFlags2 access)
  -> SwvkResourceAccess {
  return {buffer, 0U, buffer.info().size, stages, access};
}

/// @brief A range of a buffer
struct Slice {
    SwvkBuffer*  buffer = nullptr;
    VkDeviceSize offset = 0U;
};

auto slice(const Rc<SwvkBuffer>& buffer, VkDeviceSize offset = 0U) -> Slice {
  return {.buffer = buffer.ptr(), .offset = offset};
}

void copyBuffer(Recorder& recorder, Cmd cmdBuffer, Slice dst, Slice src, VkDeviceSize size) {
  auto region      = structOf<VkBufferCopy2>(VK_STRUCTURE_TYPE_BUFFER_COPY_2);
  region.srcOffset = src.buffer->getSliceInfo().offset + src.offset;
  region.dstOffset = dst.buffer->getSliceInfo().offset + dst.offset;
  region.size      = size;

  auto info        = structOf<VkCopyBufferInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2);
  info.srcBuffer   = src.buffer->getSliceInfo().buffer;
  info.dstBuffer   = dst.buffer->getSliceInfo().buffer;
  info.regionCount = 1U;
  info.pRegions    = &region;

  const SwvkResourceAccess Read(*src.buffer, src.offset, size, kCopy, kCopyRead);
  const SwvkResourceAccess Write(*dst.buffer, dst.offset, size, kCopy, kCopyWrite);

  if (cmdBuffer == Cmd::kExecBuffer) {
    recorder.use(dakt::array{Read, Write});
  } else {
    recorder.useEarly(cmdBuffer, Read);
    recorder.useEarly(cmdBuffer, Write);
  }

  recorder.list()->cmdCopyBuffer(cmdBuffer, info);
}

/// @brief Every command buffer of a list, whose order is visible in the result
void checkBuffers(test::Checker& checker, Recorder& recorder) {
  constexpr VkDeviceSize kSize    = 65'536U;
  constexpr VkDeviceSize kHalf    = kSize / 2U;
  constexpr VkDeviceSize kQuarter = kSize / 4U;
  constexpr uint32t      kPattern = 0x04030201U;

  SwvkDevice&            device   = recorder.device();
  const Rc<SwvkBuffer>   Upload   = createBuffer(device, kSize, kCached);
  const Rc<SwvkBuffer>   Sdma     = createBuffer(device, kSize, kVidmem);
  const Rc<SwvkBuffer>   Filled   = createBuffer(device, kSize, kVidmem);
  const Rc<SwvkBuffer>   Mixed    = createBuffer(device, kSize, kVidmem);
  const Rc<SwvkBuffer>   Readback = createBuffer(device, kSize, kCached);
  const auto&            list     = recorder.list();

  fill(*Upload, 1U);

  // Recorded back to front: the command buffers decide about the order, not the calls
  copyBuffer(recorder, Cmd::kExecBuffer, slice(Mixed), slice(Sdma), kSize);
  copyBuffer(recorder, Cmd::kExecBuffer, slice(Mixed, kHalf), slice(Filled), kQuarter);

  const dakt::array<uint32t, 4U> Data = {1U, 2U, 3U, 4U};
  recorder.use(SwvkResourceAccess(*Mixed, kQuarter, sizeof(Data), kCopy, kCopyWrite));
  list->cmdUpdateBuffer(Cmd::kExecBuffer,
                        Mixed->getSliceInfo().buffer,
                        Mixed->getSliceInfo().offset + kQuarter,
                        dakt::as_bytes(dakt::span(Data)));
  copyBuffer(recorder, Cmd::kExecBuffer, slice(Readback), slice(Mixed), kSize);

  recorder.useEarly(Cmd::kInitBuffer, wholeBuffer(*Filled, kCopy, kCopyWrite));
  list->cmdFillBuffer(Cmd::kInitBuffer,
                      Filled->getSliceInfo().buffer,
                      Filled->getSliceInfo().offset,
                      kSize,
                      kPattern);

  copyBuffer(recorder, Cmd::kSdmaBuffer, slice(Sdma), slice(Upload), kSize);
  recorder.run();

  Bytes expected(contents(*Upload).begin(), contents(*Upload).end());

  for (usize i = 0U; i < kQuarter; i++) {
    expected[kHalf + i] = static_cast<uint8t>(1U + (i % sizeof(uint32t)));
  }

  dakt::memcpy(&expected[kQuarter], Data.data(), sizeof(Data));
  checker.check(dakt::ranges::equal(contents(*Readback), expected),
                "uploads, initialization and commands are executed in this order");
}

/// @brief Random copies, fills and updates of overlapping ranges, repeated on the host
void checkRandomBuffers(test::Checker& checker, Recorder& recorder) {
  constexpr usize                       kBuffers = 4U;
  constexpr uint32t                     kSize    = 4'096U;
  constexpr uint32t                     kUnit    = 64U;
  constexpr uint32t                     kMaxSize = 12U;
  constexpr uint32t                     kSteps   = 1'500U;
  constexpr uint32t                     kSplit   = 400U;

  SwvkDevice&                           device   = recorder.device();
  const auto&                           list     = recorder.list();
  Sequence                              sequence;

  dakt::array<Rc<SwvkBuffer>, kBuffers> buffers;
  dakt::array<Bytes, kBuffers>          expected;
  dakt::vector<Rc<SwvkBuffer>>          readbacks;

  for (usize i = 0U; i < kBuffers; i++) {
    const Rc<SwvkBuffer> Upload = createBuffer(device, kSize, kCached);
    fill(*Upload, static_cast<uint32t>(i) + 2U);
    buffers[i] = createBuffer(device, kSize, kVidmem);
    expected[i].assign(contents(*Upload).begin(), contents(*Upload).end());
    copyBuffer(recorder, Cmd::kExecBuffer, slice(buffers[i]), slice(Upload), kSize);
  }

  uint64t barriers = 0U;

  for (uint32t step = 0U; step < kSteps; step++) {
    const uint32t Size   = kUnit * (1U + sequence.next(kMaxSize));
    const uint32t Slots  = ((kSize - Size) / kUnit) + 1U;
    const uint32t Offset = kUnit * sequence.next(Slots);
    const usize   Dst    = sequence.next(kBuffers);
    SwvkBuffer&   dst    = *buffers[Dst];
    const auto    Target = dakt::span(expected[Dst]).subspan(Offset, Size);

    if (sequence.next(3U) != 0U) {
      const uint32t SrcOffset = kUnit * sequence.next(Slots);
      const usize   Src       = (Dst + 1U + sequence.next(kBuffers - 1U)) % kBuffers;
      copyBuffer(recorder,
                 Cmd::kExecBuffer,
                 slice(buffers[Dst], Offset),
                 slice(buffers[Src], SrcOffset),
                 Size);
      dakt::ranges::copy(dakt::span(expected[Src]).subspan(SrcOffset, Size), Target.begin());
    } else {
      constexpr uint32t kBytes = 256U;
      const auto        Value  = static_cast<uint8t>(sequence.next(kBytes));
      constexpr uint32t kAll   = 0x01010101U;

      recorder.use(SwvkResourceAccess(dst, Offset, Size, kCopy, kCopyWrite));
      list->cmdFillBuffer(Cmd::kExecBuffer,
                          dst.getSliceInfo().buffer,
                          dst.getSliceInfo().offset + Offset,
                          Size,
                          Value * kAll);
      dakt::ranges::fill(Target, Value);
    }

    if (step % kSplit == kSplit - 1U) {
      recorder.split();
    }
  }

  barriers = list->statCounters().getCtr(SwvkStatCounter::kCmdBarrierCount);

  for (const Rc<SwvkBuffer>& buffer : buffers) {
    readbacks.push_back(createBuffer(device, kSize, kCached));
    copyBuffer(recorder, Cmd::kExecBuffer, slice(readbacks.back()), slice(buffer), kSize);
  }

  recorder.run();

  for (usize i = 0U; i < kBuffers; i++) {
    checker.check(dakt::ranges::equal(contents(*readbacks[i]), expected[i]),
                  "random transfers give the same bytes as on the host");
  }

  checker.check(barriers != 0U && barriers < kSteps, "not every command needs a barrier");
}

auto colorInfo(VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT, uint32t mips = 1U)
  -> SwvkImageCreateInfo {
  SwvkImageCreateInfo info;
  info.format      = kColor;
  info.sampleCount = samples;
  info.extent      = {.width = kWidth, .height = kHeight, .depth = 1U};
  info.numLayers   = 1U;
  info.mipLevels   = mips;
  info.usage       = VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                     | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                     | VK_IMAGE_USAGE_SAMPLED_BIT
                     | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  info.stages      = VK_PIPELINE_STAGE_TRANSFER_BIT
                     | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                     | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  info.access      = VK_ACCESS_TRANSFER_READ_BIT
                     | VK_ACCESS_TRANSFER_WRITE_BIT
                     | VK_ACCESS_SHADER_READ_BIT
                     | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
                     | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  info.layout      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  info.debugName   = "Command list image";
  return info;
}

auto createImage(SwvkDevice& device, const SwvkImageCreateInfo& info) -> Rc<SwvkImage> {
  return device.createImage(info, kVidmem);
}

/// @returns Access to one mip level of an image for a copy, a clear, a blit or a resolve
auto transferAccess(SwvkImage& image, VkAccessFlags2 access, uint32t mip = 0U)
  -> SwvkResourceAccess {
  VkImageSubresourceRange range = image.getAvailableSubresources();
  range.baseMipLevel            = mip;
  range.levelCount              = 1U;

  return {image,
          range,
          image.pickLayout(access == kCopyRead ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                                               : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL),
          kCopy,
          access,
          false};
}

auto layersOf(const SwvkResourceAccess& access) -> VkImageSubresourceLayers {
  return vk::pickSubresourceLayers(access.imageSubresources, 0U);
}

/// @returns Copy region between a tightly packed buffer and one mip level
auto bufferImageCopy(const SwvkBuffer& buffer, const SwvkResourceAccess& image)
  -> VkBufferImageCopy2 {
  auto region             = structOf<VkBufferImageCopy2>(VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2);
  region.bufferOffset     = buffer.getSliceInfo().offset;
  region.imageSubresource = layersOf(image);
  region.imageExtent      = image.image->mipLevelExtent(image.imageSubresources.baseMipLevel);
  return region;
}

void copyToImage(Recorder& recorder, Cmd cmdBuffer, SwvkImage& image, SwvkBuffer& buffer) {
  const SwvkResourceAccess Read  = wholeBuffer(buffer, kCopy, kCopyRead);
  const SwvkResourceAccess Write = transferAccess(image, kCopyWrite);

  if (cmdBuffer == Cmd::kExecBuffer) {
    recorder.use(dakt::array{Read, Write});
  } else {
    recorder.useEarly(cmdBuffer, Read);
    recorder.useEarly(cmdBuffer, Write);
  }

  const VkBufferImageCopy2 Region = bufferImageCopy(buffer, Write);

  auto info = structOf<VkCopyBufferToImageInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2);
  info.srcBuffer      = buffer.getSliceInfo().buffer;
  info.dstImage       = image.handle();
  info.dstImageLayout = Write.imageLayout;
  info.regionCount    = 1U;
  info.pRegions       = &Region;
  recorder.list()->cmdCopyBufferToImage(cmdBuffer, info);
}

/// @returns A buffer that has the contents of a mip level once the list is done
auto readImage(Recorder& recorder, SwvkImage& image, uint32t mip = 0U) -> Rc<SwvkBuffer> {
  const VkExtent3D     Extent = image.mipLevelExtent(mip);
  const Rc<SwvkBuffer> Readback =
    createBuffer(recorder.device(),
                 VkDeviceSize{image.formatInfo()->elementSize} * Extent.width * Extent.height,
                 kCached);

  const SwvkResourceAccess Read = transferAccess(image, kCopyRead, mip);
  recorder.use(dakt::array{Read, wholeBuffer(*Readback, kCopy, kCopyWrite)});

  const VkBufferImageCopy2 Region = bufferImageCopy(*Readback, Read);

  auto info     = structOf<VkCopyImageToBufferInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2);
  info.srcImage = image.handle();
  info.srcImageLayout = Read.imageLayout;
  info.dstBuffer      = Readback->getSliceInfo().buffer;
  info.regionCount    = 1U;
  info.pRegions       = &Region;
  recorder.list()->cmdCopyImageToBuffer(Cmd::kExecBuffer, info);
  return Readback;
}

void clearColor(Recorder& recorder, SwvkImage& image, const dakt::array<float, 4U>& color) {
  const SwvkResourceAccess Access = transferAccess(image, kCopyWrite);
  recorder.use(Access);
  recorder.list()->cmdClearColorImage(Cmd::kExecBuffer,
                                      image.handle(),
                                      Access.imageLayout,
                                      dakt::bit_cast<VkClearColorValue>(color),
                                      dakt::array{Access.imageSubresources});
}

/// @returns Whether every texel of a buffer has the same bytes
auto isColor(const SwvkBuffer& buffer, dakt::array<uint8t, kTexel> color) -> bool {
  return dakt::ranges::all_of(contents<dakt::array<uint8t, kTexel>>(buffer),
                              [color](const auto& texel) -> bool { return texel == color; });
}

constexpr dakt::array<float, 4U>      kRedFloat  = {1.0F, 0.0F, 0.0F, 1.0F};
constexpr dakt::array<uint8t, kTexel> kRed       = {255U, 0U, 0U, 255U};
constexpr VkDeviceSize                kImageSize = VkDeviceSize{kWidth} * kHeight * kTexel;

void                                  checkImages(test::Checker& checker, Recorder& recorder) {
  SwvkDevice&          device = recorder.device();
  const auto&          list   = recorder.list();

  const Rc<SwvkBuffer> Upload = createBuffer(device, kImageSize, kCached);
  fill(*Upload, 3U);

  // Through the transfer queue, to another image, and one mip level down
  const Rc<SwvkImage> First  = createImage(device, colorInfo());
  const Rc<SwvkImage> Second = createImage(device, colorInfo(VK_SAMPLE_COUNT_1_BIT, 2U));
  copyToImage(recorder, Cmd::kSdmaBuffer, *First, *Upload);

  const SwvkResourceAccess CopySrc = transferAccess(*First, kCopyRead);
  const SwvkResourceAccess CopyDst = transferAccess(*Second, kCopyWrite);
  recorder.use(dakt::array{CopySrc, CopyDst});

  auto copy               = structOf<VkImageCopy2>(VK_STRUCTURE_TYPE_IMAGE_COPY_2);
  copy.srcSubresource     = layersOf(CopySrc);
  copy.dstSubresource     = layersOf(CopyDst);
  copy.extent             = First->info().extent;

  auto copyInfo           = structOf<VkCopyImageInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2);
  copyInfo.srcImage       = First->handle();
  copyInfo.srcImageLayout = CopySrc.imageLayout;
  copyInfo.dstImage       = Second->handle();
  copyInfo.dstImageLayout = CopyDst.imageLayout;
  copyInfo.regionCount    = 1U;
  copyInfo.pRegions       = &copy;
  list->cmdCopyImage(Cmd::kExecBuffer, copyInfo);

  const SwvkResourceAccess BlitSrc = transferAccess(*Second, kCopyRead);
  const SwvkResourceAccess BlitDst = transferAccess(*Second, kCopyWrite, 1U);
  recorder.use(dakt::array{BlitSrc, BlitDst});

  auto       blit   = structOf<VkImageBlit2>(VK_STRUCTURE_TYPE_IMAGE_BLIT_2);
  const auto Corner = [&Second](uint32t mip) -> VkOffset3D {
    const VkExtent3D Extent = Second->mipLevelExtent(mip);
    return {
     .x = static_cast<int32t>(Extent.width), .y = static_cast<int32t>(Extent.height), .z = 1};
  };
  blit.srcSubresource             = layersOf(BlitSrc);
  blit.dstSubresource             = layersOf(BlitDst);
  dakt::span(blit.srcOffsets)[1U] = Corner(0U);
  dakt::span(blit.dstOffsets)[1U] = Corner(1U);

  auto blitInfo                   = structOf<VkBlitImageInfo2>(VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2);
  blitInfo.srcImage               = Second->handle();
  blitInfo.srcImageLayout         = BlitSrc.imageLayout;
  blitInfo.dstImage               = Second->handle();
  blitInfo.dstImageLayout         = BlitDst.imageLayout;
  blitInfo.regionCount            = 1U;
  blitInfo.pRegions               = &blit;
  blitInfo.filter                 = VK_FILTER_NEAREST;
  list->cmdBlitImage(blitInfo);

  const Rc<SwvkBuffer> Copied = readImage(recorder, *Second);
  const Rc<SwvkBuffer> Halved = readImage(recorder, *Second, 1U);

  // The image is used again after it was read
  clearColor(recorder, *First, kRedFloat);
  const Rc<SwvkBuffer> Cleared = readImage(recorder, *First);
  recorder.run();

  checker.check(dakt::ranges::equal(contents(*Copied), contents(*Upload)), "copies of an image");
  checker.check(isColor(*Cleared, kRed), "a cleared image");

  // A nearest filter takes one of the four texels, and the same one everywhere
  const auto Source   = contents<uint32t>(*Upload);
  const auto Result   = contents<uint32t>(*Halved);
  bool       isHalved = true;

  for (uint32t y = 0U; y < kHeight / 2U; y++) {
    for (uint32t x = 0U; x < kWidth / 2U; x++) {
      isHalved = isHalved
                 && Result[(y * (kWidth / 2U)) + x]
                 == Source[(((2U * y) + 1U) * kWidth) + (2U * x) + 1U];
    }
  }

  checker.check(isHalved, "a blit to a smaller image");
}

void checkResolveAndDepth(test::Checker& checker, Recorder& recorder) {
  constexpr float     kDepth = 0.25F;

  SwvkDevice&         device = recorder.device();
  const auto&         list   = recorder.list();

  const Rc<SwvkImage> Multi  = createImage(device, colorInfo(VK_SAMPLE_COUNT_4_BIT));
  const Rc<SwvkImage> Single = createImage(device, colorInfo());
  clearColor(recorder, *Multi, kRedFloat);

  const SwvkResourceAccess Src = transferAccess(*Multi, kCopyRead);
  const SwvkResourceAccess Dst = transferAccess(*Single, kCopyWrite);
  recorder.use(dakt::array{Src, Dst});

  auto region           = structOf<VkImageResolve2>(VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2);
  region.srcSubresource = layersOf(Src);
  region.dstSubresource = layersOf(Dst);
  region.extent         = Multi->info().extent;

  auto info             = structOf<VkResolveImageInfo2>(VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2);
  info.srcImage         = Multi->handle();
  info.srcImageLayout   = Src.imageLayout;
  info.dstImage         = Single->handle();
  info.dstImageLayout   = Dst.imageLayout;
  info.regionCount      = 1U;
  info.pRegions         = &region;
  list->cmdResolveImage(info);

  SwvkImageCreateInfo depthInfo        = colorInfo();
  depthInfo.format                     = VK_FORMAT_D32_SFLOAT;
  depthInfo.usage                      = VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                                         | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                                         | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  const Rc<SwvkImage>      Depth       = createImage(device, depthInfo);
  const SwvkResourceAccess DepthAccess = transferAccess(*Depth, kCopyWrite);
  recorder.use(DepthAccess);
  list->cmdClearDepthStencilImage(Cmd::kExecBuffer,
                                  Depth->handle(),
                                  DepthAccess.imageLayout,
                                  {.depth = kDepth, .stencil = 0U},
                                  dakt::array{DepthAccess.imageSubresources});

  const Rc<SwvkBuffer> Color = readImage(recorder, *Single);
  const Rc<SwvkBuffer> Value = readImage(recorder, *Depth);
  recorder.run();

  checker.check(isColor(*Color, kRed), "a resolved image");
  checker.check(dakt::ranges::all_of(contents<float>(*Value),
                                     [](float depth) -> bool { return depth == kDepth; }),
                "a cleared depth buffer");
}

/// @brief The layout of a built-in pipeline, the way the device creates it
class Layout {

  public:
    Layout(SwvkDevice&                                      device,
           dakt::span<const SwvkDescriptorSetLayoutBinding> bindings,
           VkShaderStageFlags                               stages,
           uint32t                                          pushSize,
           bool                                             hasSampler)
        : m_set(&device, makeSetKey(bindings))
        , m_layout(&device,
                   makeKey(stages, pushSize, hasSampler),
                   {.samplerSetLayout        = device.getSamplerDescriptorSet().layout,
                    .specDataSetLayout       = VK_NULL_HANDLE,
                    .samplerHeapReservedSize = device.getSamplerDescriptorHeap().reservedSize}) {}

    [[nodiscard]] auto ptr() const noexcept -> const SwvkPipelineLayout* { return &m_layout; }

  private:
    SwvkDescriptorSetLayout m_set;
    SwvkPipelineLayout      m_layout;

    static auto             makeSetKey(dakt::span<const SwvkDescriptorSetLayoutBinding> bindings)
      -> SwvkDescriptorSetLayoutKey {
      SwvkDescriptorSetLayoutKey key;

      for (const SwvkDescriptorSetLayoutBinding& binding : bindings) {
        key.add(binding);
      }

      return key;
    }

    [[nodiscard]] auto makeKey(VkShaderStageFlags stages, uint32t pushSize, bool hasSampler) const
      -> SwvkPipelineLayoutKey {
      SwvkPipelineLayoutKey key(SwvkPipelineLayoutType::kBuiltIn,
                                hasSampler ? SwvkPipelineLayoutFlag::kUsesSamplerHeap
                                           : SwvkPipelineLayoutFlags());
      key.addStages(stages);
      key.addPushData(SwvkPushDataBlock(stages, 0U, pushSize, sizeof(uint32t), 0U));
      key.setDescriptorSetLayouts(dakt::array<const SwvkDescriptorSetLayout*, 1U>{&m_set});
      return key;
    }
};

/// @brief A pipeline that is destroyed with the object
class Pipeline {

  public:
    Pipeline(const SwvkDevice& device, VkPipeline handle) noexcept
        : m_vkd(device.vkd())
        , m_handle(handle) {}

    ~Pipeline() { m_vkd->vkDestroyPipeline(m_vkd->device(), m_handle, nullptr); }

    Pipeline(const Pipeline&)                                  = delete;
    Pipeline(Pipeline&&)                                       = delete;
    auto               operator=(const Pipeline&) -> Pipeline& = delete;
    auto               operator=(Pipeline&&) -> Pipeline&      = delete;

    [[nodiscard]] auto handle() const noexcept -> VkPipeline { return m_handle; }

  private:
    Rc<vk::DeviceFn> m_vkd;
    VkPipeline       m_handle = VK_NULL_HANDLE;
};

/// @returns Creation flags for the descriptor model of the device
auto pipelineFlags(const SwvkDevice& device) -> VkPipelineCreateFlags2CreateInfo {
  auto info = structOf<VkPipelineCreateFlags2CreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);

  if (device.canUseDescriptorHeap()) {
    info.flags = VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT;
  } else if (device.canUseDescriptorBuffer()) {
    info.flags = VK_PIPELINE_CREATE_2_DESCRIPTOR_BUFFER_BIT_EXT;
  }

  return info;
}

auto createCompute(const SwvkDevice&         device,
                   const SwvkPipelineLayout* layout,
                   dakt::span<const uint32t> code) -> VkPipeline {
  SwvkShaderStageInfo stages(&device, layout);
  stages.addStage(VK_SHADER_STAGE_COMPUTE_BIT, SpirvCodeBuffer(code), nullptr);

  const auto Flags = pipelineFlags(device);
  auto info = structOf<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
  info.pNext             = &Flags;
  info.stage             = stages.getStageInfos().front();
  info.layout            = layout->getPipelineLayout();
  info.basePipelineIndex = -1;

  VkPipeline  Handle     = VK_NULL_HANDLE;
  const auto& vkd        = device.vkd();
  require(
    vkd->vkCreateComputePipelines(vkd->device(), VK_NULL_HANDLE, 1U, &info, nullptr, &Handle));
  return Handle;
}

template <typename T> auto bytesOf(const T& value) -> dakt::span<const dakt::byte> {
  return dakt::as_bytes(dakt::span(&value, 1U));
}

auto expectedSnorm(uint32t bits) -> int32t {
  constexpr uint32t kSignBit = 16U;
  constexpr int32t  kRange   = 32;
  constexpr int32t  kMax     = 15;
  constexpr int32t  kResult  = 127;

  const int32t      Signed   = static_cast<int32t>(bits) - ((bits & kSignBit) != 0U ? kRange : 0);
  // Rounded to the nearest value
  return ((2 * dakt::max(Signed, -kMax) * kResult) + (Signed < 0 ? -kMax : kMax)) / (2 * kMax);
}

/// @brief Converts D3D9 bump maps as the frontend does: a storage image, a texel buffer and push
///        constants, in new descriptor memory each time
void checkConversion(test::Checker& checker, Recorder& recorder) {
  constexpr uint32t kRounds    = 40U;
  constexpr uint32t kGroupSize = 8U;
  constexpr uint32t kFieldBits = 5U;
  constexpr uint32t kFieldMask = 31U;
  constexpr uint32t kMaxL      = 63U;
  constexpr uint32t kMaxUnorm  = 127U;

  SwvkDevice&       device     = recorder.device();
  const auto&       list       = recorder.list();

  const Layout      Used(
    device,
    dakt::array{SwvkDescriptorSetLayoutBinding(
                  VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT),
                SwvkDescriptorSetLayoutBinding(
                  VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1U, VK_SHADER_STAGE_COMPUTE_BIT)},
    VK_SHADER_STAGE_COMPUTE_BIT,
    sizeof(VkExtent2D),
    false);
  const Pipeline      Convert(device,
                              createCompute(device, Used.ptr(), shaders::kD3d9ConvertL6v5u5Comp));

  SwvkImageCreateInfo info = colorInfo();
  info.format              = VK_FORMAT_R8G8B8A8_SNORM;
  info.usage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
  info.stages                              |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  info.access                              |= VK_ACCESS_SHADER_WRITE_BIT;
  info.layout                               = VK_IMAGE_LAYOUT_GENERAL;

  constexpr VkDeviceSize       kSourceSize  = VkDeviceSize{kWidth} * kHeight * sizeof(uint16t);

  dakt::vector<Rc<SwvkBuffer>> sources;
  dakt::vector<Rc<SwvkBuffer>> results;

  for (uint32t round = 0U; round < kRounds; round++) {
    const Rc<SwvkBuffer> Source =
      createBuffer(device, kSourceSize, kCached, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
    const Rc<SwvkImage> Image = createImage(device, info);
    fill(*Source, round + 1U);

    SwvkImageViewKey viewKey;
    viewKey.viewType                = VK_IMAGE_VIEW_TYPE_2D;
    viewKey.usage                   = VK_IMAGE_USAGE_STORAGE_BIT;
    viewKey.format                  = info.format;
    viewKey.aspects                 = VK_IMAGE_ASPECT_COLOR_BIT;
    viewKey.mipCount                = 1U;
    viewKey.layerCount              = 1U;
    viewKey.layout                  = VK_IMAGE_LAYOUT_GENERAL;

    const Rc<SwvkImageView>  Target = Image->createView(viewKey);
    const Rc<SwvkBufferView> Texels =
      Source->createView({.format = VK_FORMAT_R16_UINT,
                          .usage  = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
                          .offset = 0U,
                          .size   = kSourceSize});

    dakt::array<SwvkDescriptorWrite, 2U> descriptors;
    descriptors[0U].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    descriptors[0U].descriptor     = Target->getDescriptor();
    descriptors[1U].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    descriptors[1U].descriptor     = Texels->getDescriptor(false);

    recorder.use(dakt::array{
     SwvkResourceAccess(*Target, kCompute, VK_ACCESS_2_SHADER_WRITE_BIT, true),
     SwvkResourceAccess(*Texels, kCompute, VK_ACCESS_2_SHADER_READ_BIT),
    });

    // Other descriptor memory, which gets to another buffer after a while. In between, external
    // rendering may have bound something else.
    if (test::real::modelOf(device) != test::real::Model::kLegacy) {
      checker.check(list->createDescriptorRange(), "new descriptor memory");
    }

    if (device.canUseDescriptorHeap() && round % 2U == 0U) {
      list->invalidateDescriptorHeapBinding();
    }

    constexpr VkExtent2D kExtent = {.width = kWidth, .height = kHeight};
    list->cmdBindPipeline(Cmd::kExecBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, Convert.handle());
    list->bindResources(Cmd::kExecBuffer, Used.ptr(), descriptors, bytesOf(kExtent));
    list->cmdDispatch(Cmd::kExecBuffer, kWidth / kGroupSize, kHeight / kGroupSize, 1U);

    sources.push_back(Source);
    results.push_back(readImage(recorder, *Image));
  }

  recorder.run();

  bool isRight = true;

  for (uint32t round = 0U; round < kRounds; round++) {
    const auto Source = contents<uint16t>(*sources[round]);
    const auto Result = contents<dakt::array<int8t, 4U>>(*results[round]);

    for (usize i = 0U; i < Source.size(); i++) {
      const uint32t                 Bits     = Source[i];
      const dakt::array<int32t, 4U> Expected = {
       expectedSnorm(Bits & kFieldMask),
       expectedSnorm((Bits >> kFieldBits) & kFieldMask),
       static_cast<int32t>((((Bits >> (2U * kFieldBits)) * kMaxUnorm * 2U) + kMaxL) / (2U * kMaxL)),
       static_cast<int32t>(kMaxUnorm),
      };

      for (usize c = 0U; c < Expected.size(); c++) {
        // Drivers may round either way
        isRight = isRight && dakt::abs(Result[i][c] - Expected[c]) <= 1;
      }
    }
  }

  checker.check(isRight, "converted textures");
}

/// @brief Runs the shader behind the frame time graph: storage buffers and a storage texel buffer
void checkStorageBuffers(test::Checker& checker, Recorder& recorder) {
  constexpr usize   kFrames     = 420U;
  constexpr usize   kTextLength = 16U;
  constexpr uint64t kTicks      = 1'000U;
  constexpr float   kTolerance  = 0.01F;

  struct Times {
      dakt::array<uint64t, 2U>    timestamps = {};
      dakt::array<float, kFrames> intervals  = {};
      float                       average    = 0.0F;
      float                       minimum    = 0.0F;
      float                       maximum    = 0.0F;
      float                       reserved   = 0.0F;
  };

  struct PushData {
      float   msPerTick = 0.0F;
      uint32t dataPoint = 0U;
      uint32t minPos    = 0U;
      uint32t maxPos    = 0U;
  };

  SwvkDevice&                  device = recorder.device();
  const auto&                  list   = recorder.list();
  constexpr VkShaderStageFlags kStage = VK_SHADER_STAGE_COMPUTE_BIT;

  const Layout                 Used(
    device,
    dakt::array{
     SwvkDescriptorSetLayoutBinding(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U, kStage),
     SwvkDescriptorSetLayoutBinding(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U, kStage),
     SwvkDescriptorSetLayoutBinding(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U, kStage),
     SwvkDescriptorSetLayoutBinding(VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1U, kStage)},
    kStage,
    sizeof(PushData),
    false);
  const Pipeline Evaluate(device, createCompute(device, Used.ptr(), shaders::kHudTimeEvalComp));

  Times          times;

  for (usize i = 0U; i < kFrames; i++) {
    times.intervals[i] = static_cast<float>(i + 2U);
  }

  times.timestamps = {kTicks, 3U * kTicks};

  constexpr VkBufferUsageFlags kUsage =
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;

  const Rc<SwvkBuffer> Data = createBuffer(device, sizeof(Times), kVidmem, kUsage);
  const Rc<SwvkBuffer> Draws =
    createBuffer(device, 2U * sizeof(VkDrawIndirectCommand), kVidmem, kUsage);
  const Rc<SwvkBuffer> Infos =
    createBuffer(device, 2U * sizeof(dakt::array<uint32t, 4U>), kVidmem, kUsage);
  const Rc<SwvkBuffer> Text     = createBuffer(device, 2U * kTextLength, kVidmem, kUsage);
  const Rc<SwvkBuffer> DataBack = createBuffer(device, sizeof(Times), kCached);
  const Rc<SwvkBuffer> TextBack = createBuffer(device, 2U * kTextLength, kCached);
  const Rc<SwvkBuffer> DrawBack = createBuffer(device, 2U * sizeof(VkDrawIndirectCommand), kCached);

  recorder.use(wholeBuffer(*Data, kCopy, kCopyWrite));
  list->cmdUpdateBuffer(
    Cmd::kExecBuffer, Data->getSliceInfo().buffer, Data->getSliceInfo().offset, bytesOf(times));

  const Rc<SwvkBufferView> TextView =
    Text->createView({.format = VK_FORMAT_R8_UINT,
                      .usage  = VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT,
                      .offset = 0U,
                      .size   = Text->info().size});

  dakt::array<SwvkDescriptorWrite, 4U> descriptors;
  descriptors[0U].buffer     = Data->getSliceInfo();
  descriptors[1U].buffer     = Draws->getSliceInfo();
  descriptors[2U].buffer     = Infos->getSliceInfo();
  descriptors[3U].descriptor = TextView->getDescriptor(false);

  for (SwvkDescriptorWrite& write : descriptors) {
    write.descriptorType = write.descriptor != nullptr ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
                                                       : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  }

  constexpr VkAccessFlags2 kWrite = VK_ACCESS_2_SHADER_WRITE_BIT;
  recorder.use(dakt::array{
   wholeBuffer(*Data, kCompute, kWrite | VK_ACCESS_2_SHADER_READ_BIT),
   wholeBuffer(*Draws, kCompute, kWrite),
   wholeBuffer(*Infos, kCompute, kWrite),
   SwvkResourceAccess(*TextView, kCompute, kWrite),
  });

  // The interval between the timestamps replaces the second one: 2000 ticks are one millisecond
  constexpr float kScale = 1.0F / (2.0F * static_cast<float>(kTicks));
  const PushData  Push   = {.msPerTick = kScale, .dataPoint = 1U, .minPos = 0U, .maxPos = 0U};

  list->cmdBindPipeline(Cmd::kExecBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, Evaluate.handle());
  list->bindResources(Cmd::kExecBuffer, Used.ptr(), descriptors, bytesOf(Push));
  list->cmdDispatch(Cmd::kExecBuffer, 1U, 1U, 1U);

  copyBuffer(recorder, Cmd::kExecBuffer, slice(DataBack), slice(Data), DataBack->info().size);
  copyBuffer(recorder, Cmd::kExecBuffer, slice(TextBack), slice(Text), TextBack->info().size);
  copyBuffer(recorder, Cmd::kExecBuffer, slice(DrawBack), slice(Draws), DrawBack->info().size);
  recorder.run();

  float sum = 1.0F - times.intervals[1U];

  for (const float fInterval : times.intervals) {
    sum += fInterval;
  }

  const Times& result = contents<Times>(*DataBack)[0U];
  checker.check(result.minimum
                  == 1.0F
                  && result.maximum
                  == times.intervals.back()
                  && dakt::abs(result.average - (sum / static_cast<float>(kFrames)))
                  <= kTolerance,
                "minimum, maximum and average of many values");

  const dakt::string_view Lines(static_cast<const char*>(TextBack->mapPtr(0U)), 2U * kTextLength);
  checker.check(Lines == "1.0 ms          421.0 ms        ", "text in a storage texel buffer");

  constexpr uint32t kVertices = 6U;
  const auto        Commands  = contents<VkDrawIndirectCommand>(*DrawBack);
  checker.check(Commands[0U].vertexCount
                  == kVertices
                  * dakt::string_view("1.0 ms").size()
                  && Commands[1U].vertexCount
                  == kVertices
                  * dakt::string_view("421.0 ms").size()
                  && Commands[1U].instanceCount
                  == 1U,
                "draw parameters in a storage buffer");
}

/// @brief Push constants of the shader that draws the image of a swap chain
struct PresentArgs {
    VkOffset2D srcOffset     = {};
    VkExtent2D srcExtent     = {};
    VkOffset2D dstOffset     = {};
    VkOffset2D cursorOffset  = {};
    VkExtent2D cursorExtent  = {};
    uint32t    samplerGamma  = 0U;
    uint32t    samplerCursor = 0U;
};

/// @brief The pipeline that draws an image with a cursor, as the swap chain blitter does
auto createPresent(const SwvkDevice& device, const SwvkPipelineLayout* layout) -> VkPipeline {
  struct SpecData {
      VkColorSpaceKHR srcSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
      VkColorSpaceKHR dstSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
      VkBool32        cursor   = VK_TRUE;
  };

  constexpr uint32t          kSrcSpaceId = 2U;
  constexpr uint32t          kDstSpaceId = 4U;
  constexpr uint32t          kCursorId   = 7U;

  const SpecData             Data;
  const auto                 Entries  = dakt::to_array<VkSpecializationMapEntry>({
   {.constantID = kSrcSpaceId, .offset = offsetof(SpecData, srcSpace), .size = sizeof(uint32t)},
   {.constantID = kDstSpaceId, .offset = offsetof(SpecData, dstSpace), .size = sizeof(uint32t)},
   {  .constantID = kCursorId, .offset = offsetof(SpecData,   cursor), .size = sizeof(uint32t)},
  });

  const VkSpecializationInfo SpecInfo = {
   .mapEntryCount = static_cast<uint32t>(Entries.size()),
   .pMapEntries   = Entries.data(),
   .dataSize      = sizeof(Data),
   .pData         = &Data,
  };

  SwvkShaderStageInfo stages(&device, layout);
  stages.addStage(VK_SHADER_STAGE_VERTEX_BIT, SpirvCodeBuffer(shaders::kPresentVert), nullptr);
  stages.addStage(VK_SHADER_STAGE_FRAGMENT_BIT, SpirvCodeBuffer(shaders::kPresentFrag), &SpecInfo);

  const auto VertexInput = structOf<VkPipelineVertexInputStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);

  auto iaState = structOf<VkPipelineInputAssemblyStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
  iaState.topology     = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

  const auto Viewports = structOf<VkPipelineViewportStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);

  auto rsState = structOf<VkPipelineRasterizationStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
  rsState.lineWidth = 1.0F;

  auto msState      = structOf<VkPipelineMultisampleStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
  msState.rasterizationSamples                   = VK_SAMPLE_COUNT_1_BIT;

  VkPipelineColorBlendAttachmentState attachment = {};
  attachment.colorWriteMask                      = VK_COLOR_COMPONENT_R_BIT
                                                   | VK_COLOR_COMPONENT_G_BIT
                                                   | VK_COLOR_COMPONENT_B_BIT
                                                   | VK_COLOR_COMPONENT_A_BIT;

  auto cbState                                   = structOf<VkPipelineColorBlendStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
  cbState.attachmentCount       = 1U;
  cbState.pAttachments          = &attachment;

  constexpr auto kDynamicStates = dakt::to_array<VkDynamicState>(
    {VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT});

  auto dyState = structOf<VkPipelineDynamicStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
  dyState.dynamicStateCount = static_cast<uint32t>(kDynamicStates.size());
  dyState.pDynamicStates    = kDynamicStates.data();

  auto rtInfo =
    structOf<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
  rtInfo.colorAttachmentCount    = 1U;
  rtInfo.pColorAttachmentFormats = &kColor;

  auto flags                     = pipelineFlags(device);
  flags.pNext                    = &rtInfo;

  auto info =
    structOf<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
  info.pNext               = &flags;
  info.stageCount          = static_cast<uint32t>(stages.getStageInfos().size());
  info.pStages             = stages.getStageInfos().data();
  info.pVertexInputState   = &VertexInput;
  info.pInputAssemblyState = &iaState;
  info.pViewportState      = &Viewports;
  info.pRasterizationState = &rsState;
  info.pMultisampleState   = &msState;
  info.pColorBlendState    = &cbState;
  info.pDynamicState       = &dyState;
  info.layout              = layout->getPipelineLayout();
  info.basePipelineIndex   = -1;

  VkPipeline  Handle       = VK_NULL_HANDLE;
  const auto& vkd          = device.vkd();
  require(
    vkd->vkCreateGraphicsPipelines(vkd->device(), VK_NULL_HANDLE, 1U, &info, nullptr, &Handle));
  return Handle;
}

/// @brief Everything that the draws need
class DrawSetup {

  public:
    static constexpr VkOffset2D kCursorOffset = {.x = 8, .y = 4};
    static constexpr VkExtent2D kCursorExtent = {.width = 16U, .height = 8U};

    /// Uploads the image that is drawn, and an opaque black cursor
    explicit DrawSetup(Recorder& recorder)
        : m_layout(recorder.device(), makeBindings(), kGraphics, sizeof(PresentArgs), true)
        , m_pipeline(recorder.device(), createPresent(recorder.device(), m_layout.ptr()))
        , m_upload(createBuffer(recorder.device(), kImageSize, kCached))
        , m_source(makeRcView(recorder.device()))
        , m_cursor(makeRcView(recorder.device()))
        , m_target(makeRcView(recorder.device(), VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
        , m_sampler(recorder.device().createSampler(makeSamplerKey())) {
      fill(*m_upload, 4U);
      copyToImage(recorder, Cmd::kExecBuffer, *m_source->image(), *m_upload);
      clearColor(recorder, *m_cursor->image(), {0.0F, 0.0F, 0.0F, 1.0F});
    }

    [[nodiscard]] auto target() const noexcept -> SwvkImage& { return *m_target->image(); }

    /// @brief Announces what a render pass with draws uses
    void use(Recorder& recorder) const {
      recorder.use(dakt::array{
       SwvkResourceAccess(
         *m_source, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT, false),
       SwvkResourceAccess(
         *m_cursor, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT, false),
       SwvkResourceAccess(
         *m_target, kOutput, kOutputWrite | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT, false),
      });
      recorder.list()->track(m_sampler);
    }

    /// @brief Begins a render pass that clears the render target to red
    void beginRendering(SwvkCommandList& list, VkRenderingFlags flags) const {
      auto attachment =
        structOf<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
      attachment.imageView      = m_target->handle();
      attachment.imageLayout    = m_target->getLayout();
      attachment.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
      attachment.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
      attachment.clearValue     = dakt::bit_cast<VkClearValue>(kRedFloat);

      auto info                 = structOf<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
      info.flags                = flags;
      info.renderArea           = kArea;
      info.layerCount           = 1U;
      info.colorAttachmentCount = 1U;
      info.pColorAttachments    = &attachment;
      list.cmdBeginRendering(Cmd::kExecBuffer, info);
    }

    /// @brief Binds everything for a draw that covers the whole image
    void bind(SwvkCommandList& list) const {
      constexpr VkViewport kViewport = {.x        = 0.0F,
                                        .y        = 0.0F,
                                        .width    = kWidth,
                                        .height   = kHeight,
                                        .minDepth = 0.0F,
                                        .maxDepth = 1.0F};

      // Neither the gamma curve nor the HUD is used
      dakt::array<SwvkDescriptorWrite, 4U> descriptors;

      for (SwvkDescriptorWrite& write : descriptors) {
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
      }

      descriptors[0U].descriptor = m_source->getDescriptor();
      descriptors[3U].descriptor = m_cursor->getDescriptor();

      PresentArgs args;
      args.srcExtent     = kArea.extent;
      args.cursorOffset  = kCursorOffset;
      args.cursorExtent  = kCursorExtent;
      args.samplerCursor = m_sampler->getDescriptor().samplerIndex;

      list.cmdBindPipeline(Cmd::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline.handle());
      list.cmdSetViewport(dakt::array{kViewport});
      list.cmdSetScissor(dakt::array{kArea});
      list.bindResources(Cmd::kExecBuffer, m_layout.ptr(), descriptors, bytesOf(args));
    }

    /// @returns Whether the render target has the source image with the cursor in the given rows,
    ///          and red everywhere else
    [[nodiscard]] auto isDrawn(const SwvkBuffer& result, uint32t firstRow, uint32t rowCount) const
      -> bool {
      using Texel            = dakt::array<uint8t, kTexel>;
      constexpr Texel kBlack = {0U, 0U, 0U, 255U};

      const auto      Source = contents<Texel>(*m_upload);
      const auto      Drawn  = contents<Texel>(result);
      bool            equal  = true;

      for (uint32t y = 0U; y < kHeight; y++) {
        for (uint32t x = 0U; x < kWidth; x++) {
          const uint32t Index   = (y * kWidth) + x;
          const bool    bInside = y >= firstRow && y < firstRow + rowCount;
          const bool    bCursor = x
                                  - static_cast<uint32t>(kCursorOffset.x)
                                  < kCursorExtent.width
                                  && y
                                  - static_cast<uint32t>(kCursorOffset.y)
                                  < kCursorExtent.height;
          const Texel   Inside  = bCursor ? kBlack : Source[Index];
          equal                 = equal && Drawn[Index] == (bInside ? Inside : kRed);
        }
      }

      return equal;
    }

    static constexpr VkRect2D kArea = {
     .offset = {},
       .extent = {.width = kWidth, .height = kHeight}
    };

  private:
    Layout            m_layout;
    Pipeline          m_pipeline;
    Rc<SwvkBuffer>    m_upload;
    Rc<SwvkImageView> m_source;
    Rc<SwvkImageView> m_cursor;
    Rc<SwvkImageView> m_target;
    Rc<SwvkSampler>   m_sampler;

    static auto       makeBindings() -> dakt::array<SwvkDescriptorSetLayoutBinding, 4U> {
      const SwvkDescriptorSetLayoutBinding Binding(
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT);
      return {Binding, Binding, Binding, Binding};
    }

    static auto makeRcView(SwvkDevice& device, VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT)
      -> Rc<SwvkImageView> {
      SwvkImageViewKey key;
      key.viewType   = VK_IMAGE_VIEW_TYPE_2D;
      key.usage      = usage;
      key.format     = kColor;
      key.aspects    = VK_IMAGE_ASPECT_COLOR_BIT;
      key.mipCount   = 1U;
      key.layerCount = 1U;
      key.layout = usage == VK_IMAGE_USAGE_SAMPLED_BIT ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                                       : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

      // The view keeps the image alive
      return createImage(device, colorInfo())->createView(key);
    }

    static auto makeSamplerKey() -> SwvkSamplerKey {
      SwvkSamplerKey key;
      key.setFilter(VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST);
      // Nothing around the cursor, where the shader samples as well
      key.setAddressModes(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
                          VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
                          VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
      return key;
    }
};

/// @brief Draws in every way, with occlusion queries around them and timestamps before and after
void checkDraws(test::Checker& checker, Recorder& recorder) {
  constexpr uint32t      kRows     = 4U;
  constexpr uint32t      kStrip    = kWidth * kRows;
  constexpr VkDeviceSize kDrawSize = sizeof(VkDrawIndirectCommand);

  SwvkDevice&            device    = recorder.device();
  const auto&            list      = recorder.list();
  const DrawSetup        Draws(recorder);

  SwvkGpuQueryManager    manager(device.objects().queryPool());

  const auto All    = device.createGpuQuery(VK_QUERY_TYPE_OCCLUSION,
                                            VkQueryControlFlags{VK_QUERY_CONTROL_PRECISE_BIT});
  const auto Some   = device.createGpuQuery(VK_QUERY_TYPE_OCCLUSION, 0U);
  const auto Before = device.createGpuQuery(VK_QUERY_TYPE_TIMESTAMP, 0U);
  const auto After  = device.createGpuQuery(VK_QUERY_TYPE_TIMESTAMP, 0U);

  // One buffer with indices, the parameters of both kinds of indirect draws, and a draw count
  struct Arguments {
      dakt::array<uint32t, 4U>     indices = {0U, 1U, 2U, 3U};
      VkDrawIndirectCommand        draw    = {};
      VkDrawIndexedIndirectCommand indexed = {};
      uint32t                      count   = 1U;
  };

  Arguments arguments;
  arguments.draw.vertexCount        = 3U;
  arguments.draw.instanceCount      = 1U;
  arguments.indexed.indexCount      = 3U;
  arguments.indexed.instanceCount   = 1U;

  const Rc<SwvkBuffer>         Args = createBuffer(device,
                                                   sizeof(Arguments),
                                                   kVidmem,
                                                   VK_BUFFER_USAGE_INDEX_BUFFER_BIT
                                                     | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT
                                                     | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
  const SwvkResourceBufferInfo Info = Args->getSliceInfo();

  recorder.use(wholeBuffer(*Args, kCopy, kCopyWrite));
  list->cmdUpdateBuffer(Cmd::kExecBuffer, Info.buffer, Info.offset, bytesOf(arguments));

  recorder.use(
    wholeBuffer(*Args,
                VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT,
                VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT));
  Draws.use(recorder);

  const VkDeviceSize Draw    = Info.offset + offsetof(Arguments, draw);
  const VkDeviceSize Indexed = Info.offset + offsetof(Arguments, indexed);
  const VkDeviceSize Count   = Info.offset + offsetof(Arguments, count);

  // The next rows with every draw
  uint32t    strips          = 0U;
  const auto Next            = [&list, &strips]() -> void {
    list->cmdSetScissor(dakt::array{
     VkRect2D{
              .offset = {.x = 0, .y = static_cast<int32t>(strips * kRows)},
              .extent = {.width = kWidth, .height = kRows},
              }
    });
    strips += 1U;
  };

  manager.writeTimestamp(list, Before);
  manager.enableQuery(list, All);
  Draws.beginRendering(*list, 0U);
  Draws.bind(*list);
  manager.beginQueries(list);

  list->cmdBindVertexBuffers(0U,
                             dakt::array{Info.buffer},
                             dakt::array{Info.offset},
                             dakt::array{VkDeviceSize{sizeof(Arguments)}},
                             {});
  list->cmdBindIndexBuffer2(
    Info.buffer, Info.offset, sizeof(arguments.indices), VK_INDEX_TYPE_UINT32);

  Next();
  list->cmdDraw(3U, 1U, 0U, 0U);

  manager.enableQuery(list, Some);
  Next();
  list->cmdDrawIndexed(3U, 1U, 1U, -1, 0U);
  Next();
  list->cmdDrawIndirect(Info.buffer, Draw, 1U, kDrawSize);
  manager.disableQuery(list, Some);

  Next();
  list->cmdDrawIndexedIndirect(Info.buffer, Indexed, 1U, sizeof(VkDrawIndexedIndirectCommand));

  if (device.features().vk12.drawIndirectCount != VK_FALSE) {
    Next();
    list->cmdDrawIndirectCount(Info.buffer, Draw, Info.buffer, Count, 1U, kDrawSize);
    Next();
    list->cmdDrawIndexedIndirectCount(
      Info.buffer, Indexed, Info.buffer, Count, 1U, sizeof(VkDrawIndexedIndirectCommand));
  }

  // Both draws of a multi-draw cover the same pixels, which are counted twice
  uint64t repeated = 0U;

  if (device.features().extMultiDraw.multiDraw != VK_FALSE) {
    constexpr VkMultiDrawInfoEXT        kDraw        = {.firstVertex = 0U, .vertexCount = 3U};
    constexpr VkMultiDrawIndexedInfoEXT kIndexedDraw = {
     .firstIndex = 1U, .indexCount = 3U, .vertexOffset = -1};
    Next();
    list->cmdDrawMulti(dakt::array{kDraw, kDraw}, 1U, 0U);
    Next();
    list->cmdDrawMultiIndexed(dakt::array{kIndexedDraw, kIndexedDraw}, 1U, 0U);
    repeated = 2U;
  }

  manager.endQueries(list);
  list->cmdEndRendering(Cmd::kExecBuffer);
  manager.disableQuery(list, All);
  manager.writeTimestamp(list, After);

  const Rc<SwvkBuffer> Result = readImage(recorder, Draws.target());

  SwvkQueryData        data;
  checker.check(All->getData(data) == SwvkGpuQueryStatus::kPending, "nothing was submitted yet");
  recorder.run();

  checker.check(Draws.isDrawn(*Result, 0U, strips * kRows), "an image drawn in strips");
  checker.check(All->getData(data)
                  == SwvkGpuQueryStatus::kAvailable
                  && data.value
                  == kStrip
                  * (strips + repeated),
                "samples of all draws");
  checker.check(Some->getData(data) == SwvkGpuQueryStatus::kAvailable && data.value != 0U,
                "samples of two draws");

  SwvkQueryData end;
  checker.check(Before->getData(data)
                  == SwvkGpuQueryStatus::kAvailable
                  && After->getData(end)
                  == SwvkGpuQueryStatus::kAvailable
                  && data.value
                  != 0U
                  && end.value
                  > data.value,
                "time passes between two timestamps");
}

void checkSecondary(test::Checker& checker, Recorder& recorder) {
  SwvkDevice&     device = recorder.device();
  const auto&     list   = recorder.list();
  const DrawSetup Draws(recorder);

  Draws.use(recorder);

  auto rendering = structOf<VkCommandBufferInheritanceRenderingInfo>(
    VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO);
  rendering.flags                   = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT;
  rendering.colorAttachmentCount    = 1U;
  rendering.pColorAttachmentFormats = &kColor;
  rendering.rasterizationSamples    = VK_SAMPLE_COUNT_1_BIT;

  auto inheritance =
    structOf<VkCommandBufferInheritanceInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO);
  inheritance.pNext                         = &rendering;

  // Two command buffers, each with half of the image
  dakt::array<VkCommandBuffer, 2U> commands = {};

  Draws.beginRendering(*list, VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT);

  for (uint32t i = 0U; i < commands.size(); i++) {
    list->beginSecondaryCommandBuffer(inheritance);
    Draws.bind(*list);
    list->cmdSetScissor(dakt::array{
     VkRect2D{
              .offset = {.x = 0, .y = static_cast<int32t>(i * kHeight / 2U)},
              .extent = {.width = kWidth, .height = kHeight / 2U},
              }
    });
    list->cmdDraw(3U, 1U, 0U, 0U);
    commands[i] = list->endSecondaryCommandBuffer();
  }

  list->cmdExecuteCommands(commands);
  list->cmdEndRendering(Cmd::kExecBuffer);

  const Rc<SwvkBuffer> Halves = readImage(recorder, Draws.target());

  // Bindings are gone after secondary command buffers
  Draws.use(recorder);

  if (device.canUseDescriptorHeap()) {
    list->invalidateDescriptorHeapBinding();
    checker.check(list->ensureDescriptorHeapBinding(), "heaps are bound again");
  }

  Draws.beginRendering(*list, 0U);
  Draws.bind(*list);
  list->cmdDraw(3U, 1U, 0U, 0U);
  list->cmdEndRendering(Cmd::kExecBuffer);

  const Rc<SwvkBuffer> Whole = readImage(recorder, Draws.target());
  recorder.run();

  checker.check(Draws.isDrawn(*Halves, 0U, kHeight), "an image drawn by two command buffers");
  checker.check(Draws.isDrawn(*Whole, 0U, kHeight), "an image drawn after them");
}

/// @brief Records every dynamic state that the driver supports
void checkDynamicState(Recorder& recorder) {
  constexpr VkStencilFaceFlags kFaces   = VK_STENCIL_FACE_FRONT_AND_BACK;

  const SwvkDeviceFeatures&    features = recorder.device().features();
  const auto&                  dynamic  = features.extExtendedDynamicState3;
  SwvkCommandList&             list     = *recorder.list();

  VkStencilOpState             stencil  = {};
  stencil.compareOp                     = VK_COMPARE_OP_ALWAYS;

  list.cmdSetBlendConstants(kRedFloat);
  list.cmdSetDepthBias(1.0F, 0.0F, 1.0F);
  list.cmdSetDepthTest(VK_TRUE);
  list.cmdSetDepthWrite(VK_TRUE);
  list.cmdSetDepthCompareOp(VK_COMPARE_OP_LESS);
  list.cmdSetRasterizerState(VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_CLOCKWISE);
  list.cmdSetStencilTest(VK_TRUE);
  list.cmdSetStencilOp(kFaces, stencil);
  list.cmdSetStencilCompareMask(kFaces, 1U);
  list.cmdSetStencilReference(kFaces, 1U);
  list.cmdSetStencilWriteMask(kFaces, 1U);

  if (features.core.features.depthBounds != VK_FALSE) {
    constexpr float kHalf = 0.5F;
    list.cmdSetDepthBounds(kHalf, 1.0F);
  }

  if (features.extDepthBiasControl.depthBiasControl != VK_FALSE) {
    auto info = structOf<VkDepthBiasInfoEXT>(VK_STRUCTURE_TYPE_DEPTH_BIAS_INFO_EXT);
    info.depthBiasConstantFactor = 1.0F;
    list.cmdSetDepthBias2(info);
  }

  if (dynamic.extendedDynamicState3AlphaToCoverageEnable != VK_FALSE) {
    list.cmdSetAlphaToCoverageState(VK_FALSE);
  }

  if (dynamic.extendedDynamicState3DepthClipEnable != VK_FALSE) {
    list.cmdSetDepthClipState(VK_TRUE);
  }

  if (dynamic.extendedDynamicState3RasterizationSamples
      != VK_FALSE
      && dynamic.extendedDynamicState3SampleMask
      != VK_FALSE) {
    list.cmdSetMultisampleState(VK_SAMPLE_COUNT_4_BIT, 1U);
  }

  if (recorder.device().canUseSampleLocations(VK_SAMPLE_COUNT_4_BIT)) {
    dakt::array<VkSampleLocationEXT, 4U> locations = {};
    auto info = structOf<VkSampleLocationsInfoEXT>(VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT);
    info.sampleLocationsPerPixel = VK_SAMPLE_COUNT_4_BIT;
    info.sampleLocationGridSize  = {.width = 1U, .height = 1U};
    info.sampleLocationsCount    = static_cast<uint32t>(locations.size());
    info.pSampleLocations        = locations.data();
    list.cmdSetSampleLocations(VK_TRUE, info);
  }

  recorder.run();
}

/// @returns Video memory that resources use
auto usedVidmem(SwvkDevice& device) -> VkDeviceSize {
  VkDeviceSize                            result     = 0U;
  const VkPhysicalDeviceMemoryProperties& properties = device.adapter()->memoryProperties();

  for (uint32t i = 0U; i < properties.memoryHeapCount; i++) {
    result += device.getMemoryStats(i).memoryUsed;
  }

  return result;
}

/// @brief Waits until the GPU has signaled a fence
void waitForValue(const SwvkDevice& device, const SwvkFence& fence, uint64t value) {
  const VkSemaphore Semaphore = fence.handle();
  auto              info = structOf<VkSemaphoreWaitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
  info.semaphoreCount    = 1U;
  info.pSemaphores       = &Semaphore;
  info.pValues           = &value;
  require(
    device.vkd()->vkWaitSemaphores(device.handle(), &info, dakt::numeric_limits<uint64t>::max()));
}

/// @brief Resources stay alive until the GPU is done with them, and fences and signals are reached
void checkLifetime(test::Checker& checker, Recorder& recorder) {
  constexpr VkDeviceSize kSize    = VkDeviceSize{8U} << 20U;
  constexpr uint32t      kPattern = 0x5A5A5A5AU;

  SwvkDevice&            device   = recorder.device();
  const auto&            list     = recorder.list();
  const Rc<SwvkBuffer>   Readback = createBuffer(device, kSize, kCached);
  const Rc<SwvkFence>    Fence    = device.createFence({});
  const auto             Signal   = makeRc<sync::Fence>();
  const VkDeviceSize     Before   = usedVidmem(device);

  {
    const Rc<SwvkBuffer> Buffer = createBuffer(device, kSize, kVidmem);
    recorder.use(wholeBuffer(*Buffer, kCopy, kCopyWrite));
    list->cmdFillBuffer(Cmd::kExecBuffer,
                        Buffer->getSliceInfo().buffer,
                        Buffer->getSliceInfo().offset,
                        kSize,
                        kPattern);
    copyBuffer(recorder, Cmd::kExecBuffer, slice(Readback), slice(Buffer), kSize);
    checker.check(Buffer->isInUse(SwvkAccess::kWrite), "a buffer in use");
  }

  list->signalFence(Fence, 1U);
  list->queueSignal(Signal, 3U);
  checker.check(usedVidmem(device) >= Before + kSize, "the list keeps the buffer");

  // The queue releases what the list uses as soon as the GPU is done with it. A list before it
  // holds that up.
  const auto Entry = makeRc<Gate>();
  {
    const Rc<SwvkCommandList> First = device.createCommandList();
    First->init();
    First->queueSignal(Entry, 1U);
    First->finalize();
    device.submitCommandList(First, 0U);
  }

  require(recorder.submit());
  waitForValue(device, *Fence, 1U);
  checker.check(
    usedVidmem(device) >= Before + kSize && Signal->value() == 0U && Fence->getValue() == 1U,
    "also when the GPU is done");
  checker.check(dakt::ranges::all_of(contents<uint32t>(*Readback),
                                     [](uint32t word) -> bool { return word == kPattern; }),
                "the buffer was there when the GPU used it");
  Entry->open(1U);
  recorder.finish();
  checker.check(usedVidmem(device) == Before && Signal->value() == 3U,
                "the buffer is destroyed with the reset");

  // A list that waits on the GPU for what the host signals later
  const Rc<SwvkFence> Host = device.createFence({});
  list->waitFence(Host, 2U);
  list->waitFence(Fence, 1U);
  list->signalFence(Fence, 2U);
  recorder.use(wholeBuffer(*Readback, kCopy, kCopyWrite));
  list->cmdFillBuffer(
    Cmd::kExecBuffer, Readback->getSliceInfo().buffer, Readback->getSliceInfo().offset, kSize, 1U);
  recorder.split();
  list->setSubmissionBarrier();
  copyBuffer(
    recorder, Cmd::kExecBuffer, slice(Readback), slice(Readback, kSize / 2U), sizeof(uint32t));
  require(recorder.submit());
  checker.check(Fence->getValue() == 1U && contents<uint32t>(*Readback)[0U] == kPattern,
                "the GPU waits for the fence");

  auto signal      = structOf<VkSemaphoreSignalInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO);
  signal.semaphore = Host->handle();
  signal.value     = 2U;
  require(device.vkd()->vkSignalSemaphore(device.handle(), &signal));
  recorder.finish();
  checker.check(Fence->getValue() == 2U && contents<uint32t>(*Readback)[0U] == 1U,
                "the GPU goes on");
}

/// @brief Submits empty lists of the device, and gets each of them back from its recycler once
void checkRecycling(test::Checker& checker, SwvkDevice& device) {
  constexpr usize                   kLists  = 4U;
  constexpr usize                   kRounds = 3U;

  dakt::vector<Rc<SwvkCommandList>> lists;
  const auto                        Take = [&lists, &device](usize count) -> void {
    while (lists.size() < count) {
      lists.push_back(device.createCommandList());
    }
  };

  const auto AreDistinct = [&lists]() -> bool {
    return dakt::ranges::all_of(lists, [&lists](const Rc<SwvkCommandList>& list) -> bool {
      return dakt::ranges::count(lists, list) == 1;
    });
  };

  Take(kLists);

  for (usize round = 0U; round < kRounds; round++) {
    checker.check(AreDistinct(), "a list is only handed out once");

    for (const Rc<SwvkCommandList>& list : lists) {
      list->init();
      list->finalize();
      device.submitCommandList(list, 0U);
    }

    device.waitForIdle();
    checker.check(device.getDeviceStatus() == VK_SUCCESS, "an empty list can be submitted");

    // The queue recycles a list before it finishes the next one. So all are back for certain,
    // except for the last one, which may still be on its way.
    const dakt::vector<Rc<SwvkCommandList>> Submitted = dakt::exchange(lists, {});
    Take(kLists - 1U);
    checker.check(dakt::ranges::all_of(lists,
                                       [&Submitted](const Rc<SwvkCommandList>& list) -> bool {
                                         return dakt::ranges::contains(Submitted, list);
                                       }),
                  "a recycled list is handed out again");

    // More than there can be, so that one that was recycled twice would show up twice
    Take(2U * kLists);
    checker.check(AreDistinct(), "a list is recycled once");
    lists.resize(kLists);
  }
}

void checkAll(test::Checker& checker, const RealDevice& real) {
  // Leaves a list in the recycler, which the recorder then gets
  test::Checker::phase("recycling");
  checkRecycling(checker, *real.device());

  Recorder recorder(real.device());

  test::Checker::phase("buffers");
  checkBuffers(checker, recorder);
  test::Checker::phase("random buffers");
  checkRandomBuffers(checker, recorder);
  test::Checker::phase("images");
  checkImages(checker, recorder);
  test::Checker::phase("resolve and depth");
  checkResolveAndDepth(checker, recorder);
  test::Checker::phase("conversion");
  checkConversion(checker, recorder);
  test::Checker::phase("storage buffers");
  checkStorageBuffers(checker, recorder);
  test::Checker::phase("draws");
  checkDraws(checker, recorder);
  test::Checker::phase("secondary command buffers");
  checkSecondary(checker, recorder);
  test::Checker::phase("dynamic state");
  checkDynamicState(recorder);
  test::Checker::phase("lifetime");
  checkLifetime(checker, recorder);
}

/// @brief Names of command buffers and commands for debugging tools, and checkpoints
void checkDebugging(test::Checker& checker, dakt::string_view debug) {
  RealDevice real(checker, {.debug = debug});

  {
    Recorder recorder(real.device());
    recorder.list()->cmdBeginDebugUtilsLabel(Cmd::kExecBuffer, vk::makeLabel(1U, "Test"));
    recorder.list()->cmdInsertDebugUtilsLabel(Cmd::kExecBuffer, vk::makeLabel(1U, "Inside"));
    checkBuffers(checker, recorder);
  }

  real.finish();
}

/// @brief Turns on synchronization validation for the devices that are created next
void setSyncValidation(bool enable) {
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", enable ? "1" : nullptr);
}

/// @brief Leaves out a barrier on purpose
/// @returns Whether the validation layer noticed, or nothing if there is no layer
auto detectsHazards(test::Checker& checker) -> dakt::optional<bool> {
  constexpr VkDeviceSize kSize = 1'024U;

  RealDevice             real(checker);
  bool                   found = false;

  {
    Recorder             recorder(real.device());
    const Rc<SwvkBuffer> Buffer = createBuffer(*real.device(), kSize, kVidmem);

    for (uint32t i = 0U; i < 2U; i++) {
      recorder.list()->cmdFillBuffer(
        Cmd::kExecBuffer, Buffer->getSliceInfo().buffer, Buffer->getSliceInfo().offset, kSize, i);
    }

    recorder.run();

    for (const dakt::string& message : real.takeMessages()) {
      found = found || message.contains("SYNC-HAZARD-WRITE-AFTER-WRITE");
    }
  }

  const bool bValidated = real.isValidated();
  real.finish();
  return bValidated ? dakt::optional<bool>(found) : dakt::nullopt;
}

void run(test::Checker& checker) {
  test::real::forEachModel(checker,
                           [&checker](const RealDevice& real) -> void { checkAll(checker, real); });

  checkDebugging(checker, "capture");
  checkDebugging(checker, "hang");

  // Everything again, with every access checked against the barriers
  checker.check(!detectsHazards(checker).value_or(false),
                "synchronization validation is off by default");
  setSyncValidation(true);

  if (const auto Detected = detectsHazards(checker); Detected.has_value()) {
    checker.check(*Detected, "synchronization validation finds a missing barrier");
    dakt::cout << "synchronization validation is " << (*Detected ? "on\n" : "NOT on\n");
  }

  test::real::forEachModel(checker,
                           [&checker](const RealDevice& real) -> void { checkAll(checker, real); });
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
