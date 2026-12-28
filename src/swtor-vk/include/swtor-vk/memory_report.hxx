/// @file memory_report.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What device memory is used for, and the report about it in the log
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_SWTOR_VK_MEMORY_REPORT_HXX
#define SWVK_SWTOR_VK_MEMORY_REPORT_HXX

#include <core/config>

#include <array>
#include <chrono>
#include <span>
#include <string>
#include <utility>

#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

struct SwvkMemoryAllocationStats;

/// @brief What an allocation is for. Only for statistics.
enum class SwvkMemoryKind : uint8t {
  /// To be derived from the usage of the resource
  kAuto,
  /// Block-compressed textures
  kTextureCompressed,
  /// All other textures
  kTexture,
  kRenderTarget,
  kDepthStencil,
  kVertexBuffer,
  kIndexBuffer,
  /// Constant and storage buffers
  kUniformBuffer,
  kDescriptors,
  /// Buffers that data goes through on its way to the GPU
  kUpload,
  /// What the application locks instead of a texture, which includes textures in system memory
  kTextureCopy,
  /// What the application locks instead of a vertex or index buffer
  kBufferCopy,
  /// Small allocations that go from one use to the next without being freed: new contents of
  /// constant buffers and of dynamic buffers
  kCached,
  kOther,
};

inline constexpr usize kMemoryKindCount = dakt::to_underlying(SwvkMemoryKind::kOther) + 1U;

/// @brief Memory of one kind
struct SwvkMemoryKindStats {
    VkDeviceSize video       = 0U;
    VkDeviceSize system      = 0U;
    uint32t      videoCount  = 0U;
    uint32t      systemCount = 0U;
};

using SwvkMemoryKindTable = dakt::array<SwvkMemoryKindStats, kMemoryKindCount>;

/// @brief Memory of a heap as the driver sees it
struct SwvkMemoryHeapUsage {
    /// Allocated by the whole process, with what the driver needs for itself. 0 if unknown.
    VkDeviceSize usage  = 0U;
    VkDeviceSize budget = 0U;
    bool         video  = false;
};

/// @returns What a buffer with the given usage is for
[[nodiscard]] auto getMemoryKind(VkBufferUsageFlags usage) noexcept -> SwvkMemoryKind;

/// @returns What an image is for
[[nodiscard]] auto getMemoryKind(const VkImageCreateInfo& info) -> SwvkMemoryKind;

/// @brief Writes the report
///
/// One line for the process, one for each heap, memory type and chunk size, and one for each kind.
/// @param stats Statistics of the allocator
/// @param heaps The heaps of the device, by index
/// @returns The text, with several lines
[[nodiscard]] auto formatMemoryReport(const SwvkMemoryAllocationStats&      stats,
                                      dakt::span<const SwvkMemoryHeapUsage> heaps) -> dakt::string;

/// @returns The time between two reports from @c SWVK_MEMORY_REPORT, which is a number of seconds,
///          or 0 if there are to be none
[[nodiscard]] auto getMemoryReportInterval() -> dakt::chrono::seconds;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_MEMORY_REPORT_HXX
