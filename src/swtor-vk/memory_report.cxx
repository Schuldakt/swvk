/// @file memory_report.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What device memory is used for, and the report about it in the log
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include <com/include.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/memory_report.hxx>
#include <util/env.hxx>
#include <vulkan/loader.hxx>

// This needs the types of windows.h
#include <psapi.h>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Names of @ref SwvkMemoryKind, in its order
constexpr dakt::array<dakt::string_view, kMemoryKindCount> kKindNames = {
 "unknown",
 "compressed textures",
 "other textures",
 "render targets",
 "depth buffers",
 "vertex buffers",
 "index buffers",
 "uniform buffers",
 "descriptors",
 "uploads",
 "copies of textures",
 "copies of buffers",
 "small mapped memory",
 "other buffers",
};

/// @brief Chunks of the same size and kind
struct ChunkGroup {
    uint32t      count = 0U;
    uint32t      empty = 0U;
    VkDeviceSize used  = 0U;
};

/// @returns An amount of memory in MiB
constexpr auto toMib(VkDeviceSize size) noexcept -> double {
  constexpr double kMebibyte = 1'048'576.0;
  return static_cast<double>(size) / kMebibyte;
}

void appendProcess(dakt::string& text) {
  PROCESS_MEMORY_COUNTERS_EX counters = {};
  counters.cb                         = sizeof(counters);

  if (GetProcessMemoryInfo(GetCurrentProcess(),
                           static_cast<PROCESS_MEMORY_COUNTERS*>(static_cast<void*>(&counters)),
                           sizeof(counters))
      != FALSE) {
    dakt::format_to(dakt::back_inserter(text),
                    "\n  process: private {:.1f}, working set {:.1f}",
                    toMib(counters.PrivateUsage),
                    toMib(counters.WorkingSetSize));
  }
}

void appendChunks(dakt::string& text, dakt::span<const SwvkMemoryChunkStats> chunks, bool mapped) {
  dakt::map<VkDeviceSize, ChunkGroup> groups;

  for (const SwvkMemoryChunkStats& chunk : chunks) {
    if (chunk.mapped == mapped) {
      ChunkGroup& group  = groups[chunk.capacity];
      group.count       += 1U;
      group.empty       += chunk.used == 0U ? 1U : 0U;
      group.used        += chunk.used;
    }
  }

  for (const auto& [size, group] : groups) {
    dakt::format_to(dakt::back_inserter(text),
                    "\n    {} x {:.0f}{}: used {:.1f}, unused {:.1f}, {} empty",
                    group.count,
                    toMib(size),
                    mapped ? " mapped" : "",
                    toMib(group.used),
                    toMib((size * group.count) - group.used),
                    group.empty);
  }
}

} // namespace

auto getMemoryKind(VkBufferUsageFlags usage) noexcept -> SwvkMemoryKind {
  constexpr VkBufferUsageFlags kDescriptorUsage =
    VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT
    | VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT
    | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT;
  constexpr VkBufferUsageFlags kUniformUsage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
                                               | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                                               | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;

  if ((usage & kDescriptorUsage) != 0U) {
    return SwvkMemoryKind::kDescriptors;
  }

  if ((usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) != 0U) {
    return SwvkMemoryKind::kVertexBuffer;
  }

  if ((usage & VK_BUFFER_USAGE_INDEX_BUFFER_BIT) != 0U) {
    return SwvkMemoryKind::kIndexBuffer;
  }

  if ((usage & kUniformUsage) != 0U) {
    return SwvkMemoryKind::kUniformBuffer;
  }

  return (usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) != 0U ? SwvkMemoryKind::kUpload
                                                          : SwvkMemoryKind::kOther;
}

auto getMemoryKind(const VkImageCreateInfo& info) -> SwvkMemoryKind {
  if ((info.usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U) {
    return SwvkMemoryKind::kDepthStencil;
  }

  if ((info.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0U) {
    return SwvkMemoryKind::kRenderTarget;
  }

  return lookupFormatInfo(info.format)->flags.test(SwvkFormatFlag::kBlockCompressed)
           ? SwvkMemoryKind::kTextureCompressed
           : SwvkMemoryKind::kTexture;
}

auto formatMemoryReport(const SwvkMemoryAllocationStats&      stats,
                        dakt::span<const SwvkMemoryHeapUsage> heaps) -> dakt::string {
  dakt::string text = "Memory in MiB:";
  auto         out  = dakt::back_inserter(text);

  appendProcess(text);

  for (usize i = 0U; i < heaps.size(); i++) {
    VkDeviceSize allocated = 0U;
    VkDeviceSize used      = 0U;

    for (const SwvkMemoryTypeStats& type : stats.memoryTypes) {
      if (type.properties.heapIndex == i) {
        allocated += type.allocated;
        used      += type.used;
      }
    }

    // What the driver reports lags behind, so it can be less than what was allocated
    const VkDeviceSize Outside = heaps[i].usage - dakt::min(heaps[i].usage, allocated);
    dakt::format_to(out,
                    "\n  heap {} ({}): process {:.1f} of {:.1f}, allocated {:.1f}, used {:.1f}, "
                    "unused {:.1f}, outside of the allocator {:.1f}",
                    i,
                    heaps[i].video ? "video" : "system",
                    toMib(heaps[i].usage),
                    toMib(heaps[i].budget),
                    toMib(allocated),
                    toMib(used),
                    toMib(allocated - used),
                    toMib(Outside));
  }

  for (usize i = 0U; i < stats.memoryTypes.size(); i++) {
    const SwvkMemoryTypeStats& type = stats.memoryTypes[i];

    if (type.allocated == 0U) {
      continue;
    }

    const auto   Chunks   = dakt::span(stats.chunks).subspan(type.chunkIndex, type.chunkCount);
    VkDeviceSize inChunks = 0U;

    for (const SwvkMemoryChunkStats& chunk : Chunks) {
      inChunks += chunk.capacity;
    }

    dakt::format_to(out,
                    "\n  type {} (heap {}, flags {:#x}): allocated {:.1f}, used {:.1f}, "
                    "of its own {:.1f}",
                    i,
                    type.properties.heapIndex,
                    type.properties.propertyFlags,
                    toMib(type.allocated),
                    toMib(type.used),
                    toMib(type.allocated - inChunks));
    appendChunks(text, Chunks, false);
    appendChunks(text, Chunks, true);
  }

  for (usize i = 0U; i < stats.kinds.size(); i++) {
    const SwvkMemoryKindStats& kind = stats.kinds[i];

    if (kind.videoCount + kind.systemCount != 0U) {
      dakt::format_to(out,
                      "\n  {}: video {:.1f} in {}, system {:.1f} in {}",
                      kKindNames[i],
                      toMib(kind.video),
                      kind.videoCount,
                      toMib(kind.system),
                      kind.systemCount);
    }
  }

  return text;
}

auto getMemoryReportInterval() -> dakt::chrono::seconds {
  const dakt::string Text    = env::getEnvVar("SWVK_MEMORY_REPORT");
  uint32t            seconds = 0U;

  // The result stays 0 if this is not a number
  dakt::from_chars(dakt::to_address(Text.begin()), dakt::to_address(Text.end()), seconds);
  return dakt::chrono::seconds(seconds);
}

DAKTLIB_END_NAMESPACE_SWVK
