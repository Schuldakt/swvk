/// @file memory_report_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks what memory is counted as, and the report about it
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/memory_report.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake                         = test::fake::memory;

using Kind                             = SwvkMemoryKind;

constexpr VkDeviceSize          kMib   = VkDeviceSize{1U} << 20U;
constexpr VkMemoryPropertyFlags kVideo = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kSystem =
  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

auto makeImageInfo(VkFormat format, VkImageUsageFlags usage) -> VkImageCreateInfo {
  constexpr uint32t kSize = 256U;

  auto              info  = vk::makeStruct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
  info.imageType          = VK_IMAGE_TYPE_2D;
  info.format             = format;
  info.extent             = {.width = kSize, .height = kSize, .depth = 1U};
  info.mipLevels          = 1U;
  info.arrayLayers        = 1U;
  info.samples            = VK_SAMPLE_COUNT_1_BIT;
  info.usage              = VK_IMAGE_USAGE_SAMPLED_BIT | usage;
  return info;
}

auto makeBufferInfo(VkDeviceSize size, VkBufferUsageFlags usage) -> VkBufferCreateInfo {
  auto info  = vk::makeStruct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
  info.size  = size;
  info.usage = usage;
  return info;
}

void checkKinds(test::Checker& checker) {
  struct BufferCase {
      VkBufferUsageFlags usage = 0U;
      Kind               kind  = Kind::kOther;
  };

  for (const BufferCase& item : {
        BufferCase{.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                   .kind  = Kind::kVertexBuffer                                                                               },
        BufferCase{                                    .usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT,   .kind = Kind::kIndexBuffer},
        BufferCase{                                  .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, .kind = Kind::kUniformBuffer},
        BufferCase{                                  .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, .kind = Kind::kUniformBuffer},
        BufferCase{                             .usage = VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT,   .kind = Kind::kDescriptors},
        BufferCase{                                    .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,        .kind = Kind::kUpload},
        BufferCase{                                    .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,         .kind = Kind::kOther},
  }) {
    checker.check(getMemoryKind(item.usage) == item.kind, "kind of a buffer");
  }

  checker.check(getMemoryKind(makeImageInfo(VK_FORMAT_BC3_UNORM_BLOCK, 0U))
                  == Kind::kTextureCompressed
                  && getMemoryKind(makeImageInfo(VK_FORMAT_R8G8B8A8_UNORM, 0U))
                  == Kind::kTexture,
                "kinds of textures");
  checker.check(
    getMemoryKind(makeImageInfo(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
      == Kind::kRenderTarget
      && getMemoryKind(
        makeImageInfo(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
      == Kind::kDepthStencil,
    "kinds of targets");
}

/// @returns Whether every kind has no memory
auto isEmpty(const SwvkMemoryKindTable& table) -> bool {
  return dakt::ranges::all_of(table, [](const SwvkMemoryKindStats& kind) -> bool {
    return kind.video + kind.system + kind.videoCount + kind.systemCount == 0U;
  });
}

/// @brief Allocates and frees, and compares the counters and the report
void checkCounters(test::Checker& checker) {
  constexpr VkDeviceSize    kLarge = 40U * kMib;

  const Rc<SwvkDevice>      Device = fake::createDevice({});
  SwvkMemoryAllocator       allocator(Device.ptr());
  SwvkMemoryAllocationStats stats;

  const auto                Count = [&](Kind kind) -> const SwvkMemoryKindStats& {
    allocator.getAllocationStats(stats);
    return stats.kinds[dakt::to_underlying(kind)];
  };

  allocator.getAllocationStats(stats);
  checker.check(isEmpty(stats.kinds), "nothing at first");

  {
    const auto Vertices =
      allocator.createBufferResource(makeBufferInfo(kMib, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT),
                                     {.properties = kVideo, .mode = {}},
                                     nullptr);
    checker.check(Count(Kind::kVertexBuffer).video
                    == kMib
                    && Count(Kind::kVertexBuffer).videoCount
                    == 1U
                    && Count(Kind::kVertexBuffer).system
                    == 0U,
                  "a buffer in a chunk");

    // Too large for a chunk
    const auto Large =
      allocator.createBufferResource(makeBufferInfo(kLarge, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT),
                                     {.properties = kVideo, .mode = {}},
                                     nullptr);
    checker.check(Count(Kind::kVertexBuffer).video
                    == kMib
                    + kLarge
                    && Count(Kind::kVertexBuffer).videoCount
                    == 2U,
                  "one with memory of its own");

    const auto Copy =
      allocator.createBufferResource(makeBufferInfo(kMib, VK_BUFFER_USAGE_TRANSFER_SRC_BIT),
                                     {
                                      .properties = kSystem,
                                      .mode       = {},
                                      .kind       = Kind::kTextureCopy,
                                     },
                                     nullptr);
    checker.check(
      Count(Kind::kTextureCopy).system == kMib && Count(Kind::kUpload).systemCount == 0U,
      "whoever knows better than the usage can say so");

    const auto Image = allocator.createImageResource(
      makeImageInfo(VK_FORMAT_R8G8B8A8_UNORM, 0U), {.properties = kVideo, .mode = {}}, nullptr);
    checker.check(Count(Kind::kTexture).videoCount == 1U && Count(Kind::kTexture).video != 0U,
                  "an image");

    // The small allocations that contexts take from a cache
    SwvkLocalAllocationCache cache =
      allocator.createAllocationCache(VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, kSystem);
    const auto Cached =
      allocator.createBufferResource(makeBufferInfo(256U, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT),
                                     {.properties = kSystem, .mode = {}},
                                     &cache);
    checker.check(
      Cached->flags().test(SwvkAllocationFlag::kCanCache) && Count(Kind::kCached).systemCount != 0U,
      "all memory of a cache is counted, whether it is in use or not");

    allocator.getAllocationStats(stats);
    VkDeviceSize video = 0U;

    for (const SwvkMemoryKindStats& kind : stats.kinds) {
      video += kind.video;
    }

    checker.check(video == allocator.getMemoryStats(0U).memoryUsed, "the kinds add up");

    constexpr dakt::array<SwvkMemoryHeapUsage, 2> kHeaps = {
     SwvkMemoryHeapUsage{.usage = 100U * kMib, .budget = 200U * kMib,  .video = true},
     SwvkMemoryHeapUsage{         .usage = 0U,          .budget = 0U, .video = false},
    };
    const dakt::string Report = formatMemoryReport(stats, kHeaps);

    for (const dakt::string_view Part : {"process: private ",
                                         "heap 0 (video): process 100.0 of 200.0, allocated ",
                                         "heap 1 (system): process 0.0 of 0.0, allocated ",
                                         "outside of the allocator 0.0",
                                         "of its own 40.0",
                                         "1 x 4: used ",
                                         "1 x 16 mapped: used ",
                                         "vertex buffers: video 41.0 in 2, system 0.0 in 0",
                                         "copies of textures: video 0.0 in 0, system 1.0 in 1"}) {
      checker.check(Report.contains(Part), Part);
    }

    checker.check(!Report.contains("index buffers"), "kinds without memory are left out");

    allocator.logMemoryReport();
  }
}

/// @brief Checks that everything is taken back, whatever way memory is freed
void checkFree(test::Checker& checker) {
  const Rc<SwvkDevice>      Device = fake::createDevice({});
  SwvkMemoryAllocator       allocator(Device.ptr());
  SwvkMemoryAllocationStats stats;

  for (const VkDeviceSize Size : {VkDeviceSize{256U}, kMib, 100U * kMib}) {
    for (const VkMemoryPropertyFlags Properties : {kVideo, kSystem}) {
      static_cast<void>(
        allocator.createBufferResource(makeBufferInfo(Size, VK_BUFFER_USAGE_INDEX_BUFFER_BIT),
                                       {.properties = Properties, .mode = {}},
                                       nullptr));
    }
  }

  allocator.getAllocationStats(stats);
  checker.check(isEmpty(stats.kinds), "nothing at the end");
}

void checkInterval(test::Checker& checker) {
  struct Case {
      const char* text    = nullptr;
      int         seconds = 0;
  };

  for (const Case& item : {
        Case{    .text = "5", .seconds = 5},
        Case{    .text = "0", .seconds = 0},
        Case{.text = "often", .seconds = 0},
        Case{   .text = "-1", .seconds = 0},
        Case{     .text = "", .seconds = 0},
  }) {
    ::SetEnvironmentVariableA("SWVK_MEMORY_REPORT", item.text);
    checker.check(getMemoryReportInterval() == dakt::chrono::seconds(item.seconds), item.text);
  }

  ::SetEnvironmentVariableA("SWVK_MEMORY_REPORT", nullptr);
  checker.check(getMemoryReportInterval() == dakt::chrono::seconds(0), "off by default");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  checkKinds(checker);
  checkCounters(checker);
  checkFree(checker);
  checkInterval(checker);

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
