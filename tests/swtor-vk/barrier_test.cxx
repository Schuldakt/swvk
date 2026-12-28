/// @file barrier_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the access tracker and the barrier batch against simple models
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/stats.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;

/// @brief Steps through values without any visible pattern
class Sequence {

  public:
    explicit Sequence(uint64t start) noexcept
        : m_value(start) {}

    /// @returns A number below @p count
    [[nodiscard]] auto next(uint32t count) noexcept -> uint32t {
      return static_cast<uint32t>(bits() >> bit::kBitsPerDword) % count;
    }

    /// @returns 64 bits
    [[nodiscard]] auto bits() noexcept -> uint64t {
      constexpr uint64t kStep    = 0x9E3779B97F4A7C15ULL;
      constexpr uint64t kFactor  = 0xBF58476D1CE4E5B9ULL;

      m_value                   += kStep;

      const uint64t Mixed        = (m_value ^ (m_value >> bit::kBitsPerDword)) * kFactor;
      return Mixed ^ (Mixed >> bit::kBitsPerDword);
    }

  private:
    uint64t m_value = 0U;
};

void checkNode(test::Checker& checker) {
  constexpr uint32t   kMaxIndex = (1U << 21U) - 1U;

  SwvkBarrierTreeNode node;
  checker.check(
    !node.isRed() && node.parent() == 0U && node.child(0U) == 0U && node.child(1U) == 0U,
    "a new node has no links");

  for (const uint32t Index : {1U, kMaxIndex, kMaxIndex / 3U}) {
    node.setParent(Index);
    node.setChild(0U, kMaxIndex - Index);
    node.setChild(1U, Index / 2U);
    node.setRed(true);
    checker.check(node.parent()
                    == Index
                    && node.child(0U)
                    == kMaxIndex
                    - Index
                    && node.child(1U)
                    == Index
                    / 2U
                    && node.isRed(),
                  "links do not disturb each other");
    node.setRed(false);
    checker.check(!node.isRed() && node.parent() == Index, "the color is separate");
  }

  node.clearHeader();
  checker.check(node.parent() == 0U && node.child(0U) == 0U && node.child(1U) == 0U, "no links");
}

auto makeRange(uint64t resource, uint64t start, uint64t end, SwvkAccessOp op = SwvkAccessOp())
  -> SwvkAddressRange {
  SwvkAddressRange range;
  range.resource   = bit::Uint48T(resource);
  range.accessOp   = op;
  range.rangeStart = start;
  range.rangeEnd   = end;
  return range;
}

/// @brief What the tracker does, without any tree: a list of ranges that do not overlap
class TrackerModel {

  public:
    void insert(const SwvkAddressRange& range, SwvkAccess access) {
      Entry merged = {.range = range, .access = access};

      dakt::erase_if(m_entries, [&merged, &range, access](const Entry& entry) -> bool {
        if (!entry.matches(range, access)) {
          return false;
        }

        merged.range.rangeStart = dakt::min(merged.range.rangeStart, entry.range.rangeStart);
        merged.range.rangeEnd   = dakt::max(merged.range.rangeEnd, entry.range.rangeEnd);

        if (entry.range.accessOp != range.accessOp) {
          merged.range.accessOp = SwvkAccessOp();
        }

        return true;
      });

      m_entries.push_back(merged);
    }

    [[nodiscard]] auto find(const SwvkAddressRange& range, SwvkAccess access) const -> bool {
      return dakt::ranges::any_of(m_entries, [&range, access](const Entry& entry) -> bool {
        const bool bSameOp = range.accessOp
                             != SwvkAccessOp()
                             && entry.range.accessOp
                             == range.accessOp
                             && entry.range.rangeStart
                             <= range.rangeStart
                             && entry.range.rangeEnd
                             >= range.rangeEnd;
        return entry.matches(range, access) && !bSameOp;
      });
    }

    void               clear() noexcept { m_entries.clear(); }

    [[nodiscard]] auto empty() const noexcept -> bool { return m_entries.empty(); }

  private:
    struct Entry {
        SwvkAddressRange   range;
        SwvkAccess         access = SwvkAccess::kNone;

        [[nodiscard]] auto matches(const SwvkAddressRange& other, SwvkAccess kind) const noexcept
          -> bool {
          return access
                 == kind
                 && range.resourceId()
                 == other.resourceId()
                 && range.rangeStart
                 <= other.rangeEnd
                 && range.rangeEnd
                 >= other.rangeStart;
        }
    };

    dakt::vector<Entry> m_entries;
};

void checkTracker(test::Checker& checker) {
  constexpr uint64t  kBuffer = 7U;

  SwvkBarrierTracker tracker;
  checker.check(tracker.empty()
                  && !tracker.findRange(makeRange(kBuffer, 0U, 4U), SwvkAccess::kRead),
                "a new tracker is empty");

  tracker.insertRange(makeRange(kBuffer, 2U, 3U), SwvkAccess::kWrite);
  checker.check(!tracker.empty()
                  && tracker.findRange(makeRange(kBuffer, 3U, 4U), SwvkAccess::kWrite)
                  && !tracker.findRange(makeRange(kBuffer, 4U, 4U), SwvkAccess::kWrite)
                  && !tracker.findRange(makeRange(kBuffer, 0U, 1U), SwvkAccess::kWrite),
                "ranges include their ends");
  checker.check(!tracker.findRange(makeRange(kBuffer, 2U, 3U), SwvkAccess::kRead)
                  && !tracker.findRange(makeRange(kBuffer + 1U, 2U, 3U), SwvkAccess::kWrite),
                "reads, writes and resources are separate");

  // Stores that can happen in any order
  const SwvkAccessOp Add(SwvkAccessOpType::kAdd);
  const SwvkAccessOp Zero(SwvkAccessOpType::kStoreUi, 0U);
  const SwvkAccessOp One(SwvkAccessOpType::kStoreUi, 1U);

  tracker.clear();
  checker.check(tracker.empty(), "clear");
  tracker.insertRange(makeRange(kBuffer, 1U, 3U, Zero), SwvkAccess::kWrite);
  checker.check(!tracker.findRange(makeRange(kBuffer, 1U, 3U, Zero), SwvkAccess::kWrite)
                  && tracker.findRange(makeRange(kBuffer, 1U, 4U, Zero), SwvkAccess::kWrite)
                  && tracker.findRange(makeRange(kBuffer, 1U, 3U, One), SwvkAccess::kWrite)
                  && tracker.findRange(makeRange(kBuffer, 1U, 3U, Add), SwvkAccess::kWrite)
                  && tracker.findRange(makeRange(kBuffer, 1U, 3U), SwvkAccess::kWrite),
                "only the same store of the same range does not conflict");
  tracker.insertRange(makeRange(kBuffer, 2U, 2U, Add), SwvkAccess::kWrite);
  checker.check(tracker.findRange(makeRange(kBuffer, 1U, 3U, Zero), SwvkAccess::kWrite),
                "different operations conflict with everything");
}

/// @brief Random operations on the tracker and the model
/// @param checker Counts the checks
/// @param sequence Random numbers
/// @param resources Number of resources. More than 32 share hash table entries.
/// @param positions Number of positions that ranges start at
/// @param length Largest length of a range
void checkTrackerModel(test::Checker& checker,
                       Sequence&      sequence,
                       uint32t        resources,
                       uint32t        positions,
                       uint32t        length) {
  constexpr uint32t kSteps       = 4'000U;
  constexpr uint32t kClearChance = 700U;

  const dakt::array Ops          = {
   SwvkAccessOp(),
   SwvkAccessOp(SwvkAccessOpType::kAdd),
   SwvkAccessOp(SwvkAccessOpType::kStoreUi, 1U),
  };

  SwvkBarrierTracker tracker;
  TrackerModel       model;

  for (uint32t i = 0U; i < kSteps; i++) {
    const uint64t          Start = sequence.next(positions);
    const SwvkAddressRange Range = makeRange(1U + sequence.next(resources),
                                             Start,
                                             Start + sequence.next(length),
                                             Ops[sequence.next(static_cast<uint32t>(Ops.size()))]);
    const SwvkAccess       Kind  = sequence.next(2U) == 0U ? SwvkAccess::kRead : SwvkAccess::kWrite;

    if (sequence.next(2U) == 0U) {
      tracker.insertRange(Range, Kind);
      model.insert(Range, Kind);
    } else {
      checker.check(tracker.findRange(Range, Kind) == model.find(Range, Kind),
                    "the tracker agrees with the model");
    }

    if (sequence.next(kClearChance) == 0U) {
      tracker.clear();
      model.clear();
    }

    checker.check(tracker.empty() == model.empty(), "whether anything is tracked");
  }
}

void checkTrackerModels(test::Checker& checker) {
  struct Setup {
      uint32t resources = 0U;
      uint32t positions = 0U;
      uint32t length    = 0U;
  };

  constexpr auto    kSetups = dakt::to_array<Setup>({
   // Few overlaps in deep trees, many merges, and many resources in one tree
   {  .resources = 1U, .positions = 20'000U,   .length = 4U},
   {  .resources = 2U,    .positions = 500U,  .length = 30U},
   {  .resources = 3U,     .positions = 40U,  .length = 10U},
   {.resources = 400U,     .positions = 20U,   .length = 5U},
   {.resources = 100U,  .positions = 5'000U, .length = 600U},
  });
  constexpr uint32t kRounds = 6U;

  Sequence          sequence(1U);

  for (uint32t round = 0U; round < kRounds; round++) {
    for (const Setup& setup : kSetups) {
      checkTrackerModel(checker, sequence, setup.resources, setup.positions, setup.length);
    }
  }
}

/// @brief What a batch does, with the barriers as they were added
class BatchModel {

  public:
    explicit BatchModel(bool keepImages) noexcept
        : m_keep_images(keepImages) {}

    void add(const VkMemoryBarrier2& barrier) {
      noteHostAccess(barrier);
      merge(barrier);
    }

    void add(const VkImageMemoryBarrier2& barrier) {
      noteHostAccess(barrier);

      if (!m_keep_images
          && barrier.oldLayout
          == barrier.newLayout
          && barrier.srcQueueFamilyIndex
          == barrier.dstQueueFamilyIndex) {
        merge(barrier);
      } else {
        VkImageMemoryBarrier2& image  = m_images.emplace_back(barrier);
        image.srcStageMask           &= vk::kStageDeviceMask;
        image.srcAccessMask          &= vk::kAccessWriteMask;
        image.dstStageMask           &= vk::kStageDeviceMask;
        image.dstAccessMask          &= vk::kAccessDeviceMask;
      }
    }

    /// @returns The command that is recorded, empty if there is none
    [[nodiscard]] auto flush() -> dakt::string {
      using Format       = fake::detail::Format;

      const bool bMemory = m_memory.srcStageMask != 0U || m_memory.dstStageMask != 0U;
      const auto Images  = dakt::exchange(m_images, {});

      if (!bMemory && Images.empty()) {
        return {};
      }

      const VkMemoryBarrier2 Memory = dakt::exchange(m_memory, {});
      return dakt::format("PipelineBarrier2({{{}, {}}})",
                          bMemory ? Format::list(&Memory, 1U) : "null",
                          Images.empty() ? "null" : Format::list(Images.data(), Images.size()));
    }

    [[nodiscard]] auto finalize() -> dakt::string {
      if (m_host_access != 0U) {
        m_memory.srcStageMask  |= dakt::exchange(m_host_stages, 0U);
        m_memory.dstStageMask  |= VK_PIPELINE_STAGE_2_HOST_BIT;
        m_memory.dstAccessMask |= dakt::exchange(m_host_access, 0U);
      }

      return flush();
    }

    /// @returns Whether any barrier has one of the bits in a mask
    template <typename Mask> [[nodiscard]] auto any(const Mask& mask, uint64t bits) const -> bool {
      return (mask(m_memory) & bits)
             != 0U
             || dakt::ranges::any_of(m_images, [&mask, bits](const auto& image) -> bool {
                  return (mask(image) & bits) != 0U;
                });
    }

    [[nodiscard]] auto hasImages() const noexcept -> bool { return !m_images.empty(); }

  private:
    bool                                m_keep_images = false;
    VkMemoryBarrier2                    m_memory      = {};
    dakt::vector<VkImageMemoryBarrier2> m_images;
    VkPipelineStageFlags2               m_host_stages = 0U;
    VkAccessFlags2                      m_host_access = 0U;

    template <typename Barrier> void    noteHostAccess(const Barrier& barrier) noexcept {
      if ((barrier.dstAccessMask & vk::kAccessHostMask) != 0U) {
        m_host_stages |= barrier.srcStageMask & vk::kStageDeviceMask;
        m_host_access |= barrier.dstAccessMask & vk::kAccessHostMask;
      }
    }

    template <typename Barrier> void merge(const Barrier& barrier) noexcept {
      m_memory.srcStageMask  |= barrier.srcStageMask & vk::kStageDeviceMask;
      m_memory.srcAccessMask |= barrier.srcAccessMask & vk::kAccessWriteMask;
      m_memory.dstStageMask  |= barrier.dstStageMask & vk::kStageDeviceMask;
      m_memory.dstAccessMask |= barrier.dstAccessMask & vk::kAccessDeviceMask;
    }
};

/// @returns A mask with no, one or a few bits, some of which stand for host access
auto makeMask(Sequence& sequence) -> uint64t {
  constexpr uint32t kBits  = 34U;

  uint64t           result = 0U;

  for (uint32t count = sequence.next(4U); count != 0U; count--) {
    result |= uint64t{1U} << sequence.next(kBits);
  }

  return result;
}

template <typename Barrier> void fillMasks(Sequence& sequence, Barrier& barrier) {
  barrier.srcStageMask  = makeMask(sequence);
  barrier.srcAccessMask = makeMask(sequence);
  barrier.dstStageMask  = makeMask(sequence);
  barrier.dstAccessMask = makeMask(sequence);
}

auto makeImageBarrier(Sequence& sequence) -> VkImageMemoryBarrier2 {
  constexpr uint32t kImages   = 5U;
  constexpr uint32t kFamilies = 8U;

  auto barrier = vk::makeStruct<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
  fillMasks(sequence, barrier);

  const auto Layout = [&sequence]() -> VkImageLayout {
    return sequence.next(2U) == 0U ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  };

  barrier.oldLayout                   = Layout();
  barrier.newLayout                   = Layout();
  barrier.srcQueueFamilyIndex         = sequence.next(kFamilies) == 0U ? 1U : 0U;
  barrier.image                       = fake::makeHandle<VkImage>(1U + sequence.next(kImages));
  barrier.subresourceRange.levelCount = 1U + sequence.next(4U);
  return barrier;
}

void checkQueries(test::Checker&          checker,
                  const SwvkBarrierBatch& batch,
                  const BatchModel&       model,
                  uint64t                 bits) {
  const auto SrcStages   = [](const auto& barrier) -> uint64t { return barrier.srcStageMask; };
  const auto SrcAccess   = [](const auto& barrier) -> uint64t { return barrier.srcAccessMask; };
  const auto DstAccess   = [](const auto& barrier) -> uint64t { return barrier.dstAccessMask; };

  uint64t    targetBits  = bits;
  targetBits            |= (bits & vk::kAccessReadMask) != 0U ? VK_ACCESS_2_MEMORY_READ_BIT : 0U;
  targetBits            |= (bits & vk::kAccessWriteMask) != 0U ? VK_ACCESS_2_MEMORY_WRITE_BIT : 0U;

  checker.check(batch.hasLayoutTransitions() == model.hasImages(), "image barriers are pending");
  checker.check(batch.hasPendingStages(bits) == model.any(SrcStages, bits), "pending stages");
  checker.check(batch.hasPendingAccess(bits)
                  == model.any(SrcAccess, bits | VK_ACCESS_2_MEMORY_WRITE_BIT),
                "pending accesses");
  checker.check(batch.hasTargetAccess(bits) == model.any(DstAccess, targetBits),
                "accesses that are waited for");
}

/// @param checker Counts the checks
/// @param driver Driver to report. Tile-based ones prefer image barriers.
/// @param keepsImages Whether image barriers stay image barriers
void checkBatch(test::Checker& checker, VkDriverId driver, bool keepsImages) {
  constexpr uint32t kSteps   = 20'000U;
  constexpr uint32t kActions = 8U;

  fake::reset();

  {
    const Rc<SwvkDevice> Device = fake::createDevice({.driver = driver});
    checker.check(Device->perfHints().preferRenderPassOps == keepsImages, "kind of driver");

    const Rc<SwvkCommandList> List = makeRc<SwvkCommandList>(Device.ptr());
    List->init();

    SwvkBarrierBatch           batch(*Device, SwvkCmdBuffer::kInitBuffer);
    BatchModel                 model(keepsImages);
    Sequence                   sequence(2U);
    dakt::vector<dakt::string> expected;

    batch.flush(List);
    batch.finalize(List);
    checker.check(fake::state().pools[0U]->buffers.size() == 1U,
                  "without barriers, the command buffer is not even created");

    const auto Expect = [&expected](dakt::string line) -> void {
      if (!line.empty()) {
        expected.push_back(dakt::move(line));
      }
    };

    for (uint32t i = 0U; i < kSteps; i++) {
      const uint32t Action = sequence.next(kActions);

      if (Action == 0U) {
        batch.flush(List);
        Expect(model.flush());
      } else if (Action == 1U) {
        batch.finalize(List);
        Expect(model.finalize());
      } else if (Action <= 4U) {
        auto barrier = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
        fillMasks(sequence, barrier);
        batch.addMemoryBarrier(barrier);
        model.add(barrier);
      } else {
        const VkImageMemoryBarrier2 Barrier = makeImageBarrier(sequence);
        batch.addImageBarrier(Barrier);
        model.add(Barrier);
      }

      checkQueries(checker, batch, model, makeMask(sequence));
    }

    batch.finalize(List);
    Expect(model.finalize());

    checker.check(fake::state().pools[0U]->buffers[1U]->commands == expected,
                  "every batch is recorded as in the model");
    checker.check(List->statCounters().getCtr(SwvkStatCounter::kCmdBarrierCount) == expected.size(),
                  "batches are counted");
    List->finalize();
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// A read back by the host is only made visible at the end of a command list
void checkHostAccess(test::Checker& checker) {
  fake::reset();

  const Rc<SwvkDevice>      Device = fake::createDevice({});
  const Rc<SwvkCommandList> List   = makeRc<SwvkCommandList>(Device.ptr());
  List->init();

  const auto& commands  = fake::state().pools[0U]->buffers[0U]->commands;

  auto        barrier   = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  barrier.srcStageMask  = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT;
  barrier.dstStageMask  = VK_PIPELINE_STAGE_2_HOST_BIT;
  barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;

  SwvkBarrierBatch batch(*Device, SwvkCmdBuffer::kExecBuffer);
  batch.addMemoryBarrier(barrier);
  batch.flush(List);
  checker.check(commands
                  == dakt::vector<dakt::string>{"PipelineBarrier2({[{4096, 4096, 0, 0}], null})"},
                "the writes are made available, reads are left out");

  batch.finalize(List);
  checker.check(commands.back() == "PipelineBarrier2({[{4096, 0, 16384, 8192}], null})",
                "the host waits for the stages");
  batch.finalize(List);
  checker.check(commands.size() == 2U, "but only once");
  List->finalize();
}

void checkResourceAccess(test::Checker& checker) {
  constexpr VkDeviceSize          kSize   = 4'096U;
  constexpr VkDeviceSize          kOffset = 256U;
  constexpr VkDeviceSize          kTexel  = 4U;
  constexpr VkPipelineStageFlags2 kStages = VK_PIPELINE_STAGE_2_COPY_BIT;
  constexpr VkAccessFlags2        kAccess = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
  constexpr VkExtent3D            kExtent = {.width = 16U, .height = 16U, .depth = 4U};

  fake::reset();

  const Rc<SwvkDevice> Device = fake::createDevice({});
  const Rc<SwvkBuffer> Buffer = Device->createBuffer(
    {
     .size   = kSize,
     .usage  = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
     .stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
     .access = VK_ACCESS_SHADER_READ_BIT,
    },
    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  const Rc<SwvkBufferView> Typed =
    Buffer->createView({.format = VK_FORMAT_R8G8B8A8_UNORM,
                        .usage  = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
                        .offset = kOffset,
                        .size   = 2U * kOffset});
  const Rc<SwvkBufferView> Raw = Buffer->createView({.format = VK_FORMAT_UNDEFINED,
                                                     .usage  = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                     .offset = kOffset,
                                                     .size   = 2U * kOffset});

  const auto               IsBuffer =
    [&Buffer](const SwvkResourceAccess& access, VkDeviceSize offset, VkDeviceSize size) -> bool {
    return access.buffer
           == Buffer.ptr()
           && access.image
           == nullptr
           && access.bufferOffset
           == offset
           && access.bufferSize
           == size
           && access.stages
           == kStages
           && access.access
           == kAccess;
  };

  checker.check(IsBuffer(SwvkResourceAccess(*Buffer, 1U, 2U, kStages, kAccess), 1U, 2U),
                "access to a buffer");
  checker.check(IsBuffer(SwvkResourceAccess(*Typed, kStages, kAccess), kOffset, 2U * kOffset),
                "access to a view");
  checker.check(IsBuffer(SwvkResourceAccess(*Typed, 2U, 3U, kStages, kAccess),
                         kOffset + (2U * kTexel),
                         3U * kTexel),
                "access to elements of a view");
  checker.check(IsBuffer(SwvkResourceAccess(*Raw, 2U, 3U, kStages, kAccess), kOffset + 2U, 3U),
                "access to bytes of a view");

  SwvkImageCreateInfo info;
  info.type                 = VK_IMAGE_TYPE_3D;
  info.format               = VK_FORMAT_R8G8B8A8_UNORM;
  info.sampleCount          = VK_SAMPLE_COUNT_1_BIT;
  info.extent               = kExtent;
  info.numLayers            = 1U;
  info.mipLevels            = 2U;
  info.usage                = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  info.stages               = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  info.access               = VK_ACCESS_SHADER_READ_BIT;
  info.layout               = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

  const Rc<SwvkImage> Image = Device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

  SwvkImageViewKey    key;
  key.viewType                  = VK_IMAGE_VIEW_TYPE_2D;
  key.usage                     = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  key.format                    = info.format;
  key.aspects                   = VK_IMAGE_ASPECT_COLOR_BIT;
  key.mipIndex                  = 1U;
  key.mipCount                  = 1U;
  key.layerIndex                = 1U;
  key.layerCount                = 1U;
  key.layout                    = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

  const Rc<SwvkImageView>  View = Image->createView(key);

  const SwvkResourceAccess Whole(
    *Image, Image->getAvailableSubresources(), VK_IMAGE_LAYOUT_GENERAL, kStages, kAccess, true);
  checker.check(Whole.image
                  == Image.ptr()
                  && Whole.buffer
                  == nullptr
                  && Whole.imageSubresources
                  == Image->getAvailableSubresources()
                  && Whole.imageLayout
                  == VK_IMAGE_LAYOUT_GENERAL
                  && Whole.discard
                  && Whole.stages
                  == kStages
                  && Whole.access
                  == kAccess,
                "access to an image");

  const SwvkResourceAccess Slice(*View, kStages, kAccess, false);
  checker.check(Slice.image
                  == Image.ptr()
                  && Slice.imageSubresources
                  == View->imageSubresources()
                  && Slice.imageSubresources.baseArrayLayer
                  == 0U
                  && Slice.imageLayout
                  == View->getLayout()
                  && !Slice.discard,
                "access to a slice of a volume is access to its only layer");
}

void run(test::Checker& checker) {
  fake::install();

  checkNode(checker);
  checkTracker(checker);
  checkTrackerModels(checker);
  checkBatch(checker, VK_DRIVER_ID_MESA_RADV, false);
  checkBatch(checker, VK_DRIVER_ID_MESA_TURNIP, true);
  checkHostAccess(checker);
  checkResourceAccess(checker);
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;
    dakt::swvk::run(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
