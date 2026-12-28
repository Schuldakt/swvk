/// @file fake_vulkan_cmd.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Command buffers, queue submissions and query pools for the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_CMD_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_CMD_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <com/include.hxx>
#include <rc/rc_ptr.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_sampler.hxx>
#include <support/fake_vulkan_sync.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// Usage: call install() once, and nothing else's install(): it brings in the sampler, descriptor,
// memory and semaphore fakes. For each device call reset() and create the device with
// createDevice(). When everything is gone, isClean() tells whether the backend left something
// behind or used Vulkan wrongly.
//
// Every command becomes one line of text in its command buffer: the name without "vkCmd", and the
// arguments in the order of the Vulkan function. Numbers, enumerators and flags are decimal,
// handles are what name() returns, structures are in braces, arrays in brackets and bytes are
// hexadecimal. Executing a submission signals its timeline semaphores right away.
namespace test::fake::cmd {

using descriptor::Model;

/// @brief Life cycle of a command buffer
enum class BufferState : uint8t {
  kInitial    = 0U,
  kRecording  = 1U,
  kExecutable = 2U,
  kSubmitted  = 3U, ///< Submitted once, which is all that the backend asks for
};

struct CommandPool;

/// @brief A command buffer. Its address is the Vulkan handle, as for all objects here.
struct CommandBuffer {
    CommandPool*              pool  = nullptr;
    VkCommandBufferLevel      level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    BufferState               state = BufferState::kInitial;
    VkCommandBufferUsageFlags usage = 0U;
    /// Types of the structures in the @c pNext chain of the inheritance info
    dakt::vector<VkStructureType> inheritanceChain;
    /// The commands since the command buffer was begun
    dakt::vector<dakt::string> commands;
};

struct CommandPool {
    VkDevice                                      device      = VK_NULL_HANDLE;
    uint32t                                       queueFamily = 0U;
    dakt::vector<dakt::unique_ptr<CommandBuffer>> buffers;
    int                                           resetCalls   = 0;
    int                                           destroyCalls = 0;
};

/// @brief A semaphore in a submission
struct SemaphoreOp {
    VkSemaphore           semaphore                                             = VK_NULL_HANDLE;
    uint64t               value                                                 = 0U;
    VkPipelineStageFlags2 stages                                                = 0U;

    auto                  operator==(const SemaphoreOp&) const noexcept -> bool = default;
};

/// @brief One submission to a queue
struct Submission {
    VkQueue                       queue = VK_NULL_HANDLE;
    dakt::vector<SemaphoreOp>     waits;
    dakt::vector<VkCommandBuffer> buffers;
    dakt::vector<SemaphoreOp>     signals;

    auto                          operator==(const Submission&) const noexcept -> bool = default;
};

/// @brief What the driver returns for a query
struct QueryResult {
    VkResult status = VK_NOT_READY;
    uint64t  value  = 0U;
};

struct QueryPool {
    VkQueryType type = VK_QUERY_TYPE_OCCLUSION;
    /// One per query. Resetting a query makes it unavailable again.
    dakt::vector<QueryResult> queries;
    int                       destroyCalls = 0;
};

/// @brief A descriptor set that was written with an update template
struct TemplateUpdate {
    VkDescriptorSet                    set            = VK_NULL_HANDLE;
    VkDescriptorUpdateTemplate         updateTemplate = VK_NULL_HANDLE;
    dakt::vector<SwvkLegacyDescriptor> data;
};

/// @brief Numbers of upcoming calls that fail, for each function that can. They count down.
struct Failures {
    int createPool      = 0;
    int allocateBuffers = 0;
    int beginBuffer     = 0;
    int endBuffer       = 0;
    int resetPool       = 0;
    int createQueryPool = 0;
};

/// @brief What the functions were asked to do, and how they behave
///
/// Objects are listed in the order of their creation, including destroyed ones.
struct State {
    dakt::vector<dakt::unique_ptr<CommandPool>> pools;
    dakt::vector<dakt::unique_ptr<QueryPool>>   queryPools;
    dakt::vector<Submission>                    submissions;
    dakt::vector<TemplateUpdate>                templateUpdates;
    /// Queries that were reset by the host, in order
    dakt::vector<uint32t> hostResets;

    Failures              failures;
    /// Results of the next submissions, all others succeed
    dakt::vector<VkResult> submitResults;

    /// Invalid uses: commands outside of recording, submitting a command buffer twice, ...
    int errors = 0;
};

/// @returns The one state of the test
inline auto state() -> State& {
  static State instance;
  return instance;
}

/// @returns The fake object behind a Vulkan handle
template <typename T, typename Handle> [[nodiscard]] auto fromHandle(Handle handle) noexcept -> T& {
  return *static_cast<T*>(static_cast<void*>(handle));
}

/// @returns The commands in a command buffer
[[nodiscard]] inline auto commandsOf(VkCommandBuffer handle) -> const dakt::vector<dakt::string>& {
  return fromHandle<CommandBuffer>(handle).commands;
}

/// @returns A handle for tests that never look behind it
template <typename Handle> [[nodiscard]] auto makeHandle(uint64t value) noexcept -> Handle {
  return dakt::bit_cast<Handle>(value);
}

/// @returns How a handle appears in the text of a command
template <typename Handle> [[nodiscard]] auto name(Handle handle) -> dakt::string {
  return dakt::format("#{:x}", dakt::bit_cast<uint64t>(handle));
}

namespace detail {

using sync::detail::takeFailure;

inline void expect(bool valid) noexcept {
  state().errors += valid ? 0 : 1;
}

/// @returns The Vulkan handle of a fake object
template <typename Handle, typename T> [[nodiscard]] auto toHandle(T& object) noexcept -> Handle {
  return static_cast<Handle>(static_cast<void*>(&object));
}

template <typename T> concept Number = dakt::is_arithmetic_v<T> || dakt::is_enum_v<T>;

/// @brief Turns the arguments of commands into text
///
/// The functions are members of a class so that all of them can use each other.
struct Format {
    template <Number T> [[nodiscard]] static auto text(T value) -> dakt::string {
      if constexpr (dakt::is_enum_v<T>) {
        return dakt::format("{}", dakt::to_underlying(value));
      } else {
        return dakt::format("{}", value);
      }
    }

    /// @returns A handle, which is a pointer to a type that is never defined
    template <typename T>
      requires(!requires { sizeof(T); })
    [[nodiscard]] static auto text(T* handle) -> dakt::string {
      return name(handle);
    }

    [[nodiscard]] static auto text(const char* value) -> dakt::string { return value; }

    [[nodiscard]] static auto text(dakt::string value) -> dakt::string { return value; }

    /// @returns The arguments with commas in between
    template <typename... Args>
    [[nodiscard]] static auto join(const Args&... args) -> dakt::string {
      dakt::string result;
      const auto   Append = [&result](const dakt::string& item) -> void {
        result += result.empty() ? "" : ", ";
        result += item;
      };

      (Append(text(args)), ...);
      return result;
    }

    template <typename... Args>
    [[nodiscard]] static auto braces(const Args&... args) -> dakt::string {
      return dakt::format("{{{}}}", join(args...));
    }

    [[nodiscard]] static auto text(const VkOffset2D& value) -> dakt::string {
      return braces(value.x, value.y);
    }

    [[nodiscard]] static auto text(const VkOffset3D& value) -> dakt::string {
      return braces(value.x, value.y, value.z);
    }

    [[nodiscard]] static auto text(const VkExtent2D& value) -> dakt::string {
      return braces(value.width, value.height);
    }

    [[nodiscard]] static auto text(const VkExtent3D& value) -> dakt::string {
      return braces(value.width, value.height, value.depth);
    }

    [[nodiscard]] static auto text(const VkRect2D& value) -> dakt::string {
      return braces(value.offset, value.extent);
    }

    [[nodiscard]] static auto text(const VkViewport& value) -> dakt::string {
      return braces(value.x, value.y, value.width, value.height, value.minDepth, value.maxDepth);
    }

    [[nodiscard]] static auto text(const VkImageSubresourceRange& value) -> dakt::string {
      return braces(value.aspectMask,
                    value.baseMipLevel,
                    value.levelCount,
                    value.baseArrayLayer,
                    value.layerCount);
    }

    /// @returns The four words of a color
    [[nodiscard]] static auto text(const VkClearColorValue& value) -> dakt::string {
      const auto Words = dakt::bit_cast<dakt::array<uint32t, 4U>>(value);
      return braces(Words[0U], Words[1U], Words[2U], Words[3U]);
    }

    [[nodiscard]] static auto text(const VkClearDepthStencilValue& value) -> dakt::string {
      return braces(value.depth, value.stencil);
    }

    [[nodiscard]] static auto text(const VkClearAttachment& value) -> dakt::string {
      return braces(value.aspectMask, value.colorAttachment);
    }

    [[nodiscard]] static auto text(const VkClearRect& value) -> dakt::string {
      return braces(value.rect, value.baseArrayLayer, value.layerCount);
    }

    [[nodiscard]] static auto text(const VkMultiDrawInfoEXT& value) -> dakt::string {
      return braces(value.firstVertex, value.vertexCount);
    }

    [[nodiscard]] static auto text(const VkMultiDrawIndexedInfoEXT& value) -> dakt::string {
      return braces(value.firstIndex, value.indexCount, value.vertexOffset);
    }

    [[nodiscard]] static auto text(const VkBufferCopy2& value) -> dakt::string {
      return braces(value.srcOffset, value.dstOffset, value.size);
    }

    [[nodiscard]] static auto text(const VkMemoryBarrier2& value) -> dakt::string {
      return braces(
        value.srcStageMask, value.srcAccessMask, value.dstStageMask, value.dstAccessMask);
    }

    [[nodiscard]] static auto text(const VkImageMemoryBarrier2& value) -> dakt::string {
      return braces(value.srcStageMask,
                    value.srcAccessMask,
                    value.dstStageMask,
                    value.dstAccessMask,
                    value.oldLayout,
                    value.newLayout,
                    value.image,
                    value.subresourceRange);
    }

    [[nodiscard]] static auto text(const VkDescriptorBufferBindingInfoEXT& value) -> dakt::string {
      return braces(value.address, value.usage);
    }

    /// @returns An array in brackets, or "null"
    template <typename T>
    [[nodiscard]] static auto list(const T* data, usize count) -> dakt::string {
      if (data == nullptr) {
        return "null";
      }

      dakt::string result;

      for (const T& item : dakt::span(data, count)) {
        result += result.empty() ? "" : ", ";
        result += text(item);
      }

      return dakt::format("[{}]", result);
    }

    [[nodiscard]] static auto bytes(const void* data, usize size) -> dakt::string {
      dakt::string result;

      for (const uint8t Value : dakt::span(static_cast<const uint8t*>(data), size)) {
        result += dakt::format("{:02x}", Value);
      }

      return result;
    }

    // Structures that are passed as a pointer of their own. Their type has to be right.

    [[nodiscard]] static auto text(const VkRenderingInfo* info) -> dakt::string {
      expect(info->sType == VK_STRUCTURE_TYPE_RENDERING_INFO);
      return braces(info->flags, info->renderArea, info->layerCount, info->colorAttachmentCount);
    }

    [[nodiscard]] static auto text(const VkBindDescriptorSetsInfo* info) -> dakt::string {
      expect(info->sType
             == VK_STRUCTURE_TYPE_BIND_DESCRIPTOR_SETS_INFO
             && info->dynamicOffsetCount
             == 0U);
      return braces(info->stageFlags,
                    info->layout,
                    info->firstSet,
                    list(info->pDescriptorSets, info->descriptorSetCount));
    }

    [[nodiscard]] static auto text(const VkSetDescriptorBufferOffsetsInfoEXT* info)
      -> dakt::string {
      expect(info->sType == VK_STRUCTURE_TYPE_SET_DESCRIPTOR_BUFFER_OFFSETS_INFO_EXT);
      return braces(info->stageFlags,
                    info->layout,
                    info->firstSet,
                    list(info->pBufferIndices, info->setCount),
                    list(info->pOffsets, info->setCount));
    }

    [[nodiscard]] static auto text(const VkBlitImageInfo2* info) -> dakt::string {
      expect(info->sType == VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2);
      return braces(info->srcImage, info->dstImage, info->regionCount, info->filter);
    }

    [[nodiscard]] static auto text(const VkCopyBufferInfo2* info) -> dakt::string {
      expect(info->sType == VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2);
      return braces(info->srcBuffer, info->dstBuffer, list(info->pRegions, info->regionCount));
    }

    [[nodiscard]] static auto text(const VkCopyBufferToImageInfo2* info) -> dakt::string {
      expect(info->sType == VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2);
      return braces(info->srcBuffer, info->dstImage, info->dstImageLayout, info->regionCount);
    }

    [[nodiscard]] static auto text(const VkCopyImageToBufferInfo2* info) -> dakt::string {
      expect(info->sType == VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2);
      return braces(info->srcImage, info->srcImageLayout, info->dstBuffer, info->regionCount);
    }

    [[nodiscard]] static auto text(const VkCopyImageInfo2* info) -> dakt::string {
      expect(info->sType == VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2);
      return braces(info->srcImage, info->dstImage, info->regionCount);
    }

    [[nodiscard]] static auto text(const VkResolveImageInfo2* info) -> dakt::string {
      expect(info->sType == VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2);
      return braces(info->srcImage, info->dstImage, info->regionCount);
    }

    [[nodiscard]] static auto text(const VkDependencyInfo* info) -> dakt::string {
      expect(
        info->sType == VK_STRUCTURE_TYPE_DEPENDENCY_INFO && info->bufferMemoryBarrierCount == 0U);
      return braces(list(info->pMemoryBarriers, info->memoryBarrierCount),
                    list(info->pImageMemoryBarriers, info->imageMemoryBarrierCount));
    }

    [[nodiscard]] static auto text(const VkPushConstantsInfo* info) -> dakt::string {
      expect(info->sType == VK_STRUCTURE_TYPE_PUSH_CONSTANTS_INFO);
      return braces(info->layout, info->stageFlags, info->offset, bytes(info->pValues, info->size));
    }

    [[nodiscard]] static auto text(const VkPushDataInfoEXT* info) -> dakt::string {
      expect(info->sType == VK_STRUCTURE_TYPE_PUSH_DATA_INFO_EXT);
      return braces(info->offset, bytes(info->data.address, info->data.size));
    }

    [[nodiscard]] static auto text(const VkDepthBiasInfoEXT* info) -> dakt::string {
      return braces(
        info->depthBiasConstantFactor, info->depthBiasClamp, info->depthBiasSlopeFactor);
    }

    [[nodiscard]] static auto text(const VkSampleLocationsInfoEXT* info) -> dakt::string {
      return braces(info->sampleLocationsPerPixel, info->sampleLocationsCount);
    }

    [[nodiscard]] static auto text(const VkBindHeapInfoEXT* info) -> dakt::string {
      expect(info->sType == VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT);
      return braces(info->heapRange.address,
                    info->heapRange.size,
                    info->reservedRangeOffset,
                    info->reservedRangeSize);
    }

    [[nodiscard]] static auto text(const VkDebugUtilsLabelEXT* info) -> dakt::string {
      expect(info->sType == VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT);
      return info->pLabelName;
    }
};

/// @brief Adds a command to a command buffer
template <typename... Args>
void record(VkCommandBuffer handle, dakt::string_view command, const Args&... args) {
  auto& buffer = fromHandle<CommandBuffer>(handle);
  expect(buffer.state == BufferState::kRecording);
  buffer.commands.push_back(dakt::format("{}({})", command, Format::join(args...)));
}

/// @brief The name of a function as a template argument
struct FunctionName {
    static constexpr usize       kCapacity = 48U;

    dakt::array<char, kCapacity> value     = {};

    consteval explicit FunctionName(dakt::string_view text) {
      dakt::ranges::copy(text, value.begin());
    }

    [[nodiscard]] constexpr auto view() const noexcept -> dakt::string_view {
      return vk::fixedString(value);
    }
};

/// @brief A command function that only records its arguments
template <FunctionName Name, typename Fn> struct Recorder;

template <FunctionName Name, typename... Args>
struct Recorder<Name, void(VKAPI_PTR*)(VkCommandBuffer, Args...)> {
    static VKAPI_ATTR void VKAPI_CALL call(VkCommandBuffer cmd, Args... args) {
      constexpr dakt::string_view kPrefix = "vkCmd";
      record(cmd, Name.view().substr(kPrefix.size()), args...);
    }
};

/// @returns Table entry for a command that only records its arguments
template <FunctionName Name, typename Fn> [[nodiscard]] auto recorded() -> FunctionEntry {
  return {Name.view(), util::functionCast<PFN_vkVoidFunction>(&Recorder<Name, Fn>::call)};
}

// Commands with arrays

VKAPI_ATTR inline void VKAPI_CALL bindVertexBuffers(VkCommandBuffer     cmd,
                                                    uint32t             firstBinding,
                                                    uint32t             count,
                                                    const VkBuffer*     buffers,
                                                    const VkDeviceSize* offsets,
                                                    const VkDeviceSize* sizes,
                                                    const VkDeviceSize* strides) {
  record(cmd,
         "BindVertexBuffers2",
         firstBinding,
         Format::list(buffers, count),
         Format::list(offsets, count),
         Format::list(sizes, count),
         Format::list(strides, count));
}

VKAPI_ATTR inline void VKAPI_CALL bindDescriptorBuffers(
  VkCommandBuffer cmd, uint32t count, const VkDescriptorBufferBindingInfoEXT* infos) {
  record(cmd, "BindDescriptorBuffersEXT", Format::list(infos, count));
}

VKAPI_ATTR inline void VKAPI_CALL clearAttachments(VkCommandBuffer          cmd,
                                                   uint32t                  attachmentCount,
                                                   const VkClearAttachment* attachments,
                                                   uint32t                  rectCount,
                                                   const VkClearRect*       rects) {
  record(cmd,
         "ClearAttachments",
         Format::list(attachments, attachmentCount),
         Format::list(rects, rectCount));
}

VKAPI_ATTR inline void VKAPI_CALL clearColorImage(VkCommandBuffer                cmd,
                                                  VkImage                        image,
                                                  VkImageLayout                  layout,
                                                  const VkClearColorValue*       color,
                                                  uint32t                        count,
                                                  const VkImageSubresourceRange* ranges) {
  record(cmd, "ClearColorImage", image, layout, Format::text(*color), Format::list(ranges, count));
}

VKAPI_ATTR inline void VKAPI_CALL
clearDepthStencilImage(VkCommandBuffer                 cmd,
                       VkImage                         image,
                       VkImageLayout                   layout,
                       const VkClearDepthStencilValue* depthStencil,
                       uint32t                         count,
                       const VkImageSubresourceRange*  ranges) {
  record(cmd,
         "ClearDepthStencilImage",
         image,
         layout,
         Format::text(*depthStencil),
         Format::list(ranges, count));
}

VKAPI_ATTR inline void VKAPI_CALL drawMulti(VkCommandBuffer           cmd,
                                            uint32t                   count,
                                            const VkMultiDrawInfoEXT* draws,
                                            uint32t                   instanceCount,
                                            uint32t                   firstInstance,
                                            uint32t                   stride) {
  record(cmd, "DrawMultiEXT", Format::list(draws, count), instanceCount, firstInstance, stride);
}

VKAPI_ATTR inline void VKAPI_CALL drawMultiIndexed(VkCommandBuffer                  cmd,
                                                   uint32t                          count,
                                                   const VkMultiDrawIndexedInfoEXT* draws,
                                                   uint32t                          instanceCount,
                                                   uint32t                          firstInstance,
                                                   uint32t                          stride,
                                                   const int32t*                    vertexOffset) {
  expect(vertexOffset == nullptr);
  record(
    cmd, "DrawMultiIndexedEXT", Format::list(draws, count), instanceCount, firstInstance, stride);
}

VKAPI_ATTR inline void VKAPI_CALL executeCommands(VkCommandBuffer        cmd,
                                                  uint32t                count,
                                                  const VkCommandBuffer* buffers) {
  record(cmd, "ExecuteCommands", Format::list(buffers, count));

  for (const VkCommandBuffer Handle : dakt::span(buffers, count)) {
    auto& buffer = fromHandle<CommandBuffer>(Handle);
    expect(buffer.level
           == VK_COMMAND_BUFFER_LEVEL_SECONDARY
           && buffer.state
           == BufferState::kExecutable);
    buffer.state = BufferState::kSubmitted;
  }
}

VKAPI_ATTR inline void VKAPI_CALL setBlendConstants(VkCommandBuffer cmd, const float* constants) {
  record(cmd, "SetBlendConstants", Format::list(constants, 4U));
}

VKAPI_ATTR inline void VKAPI_CALL setSampleMask(VkCommandBuffer       cmd,
                                                VkSampleCountFlagBits samples,
                                                const VkSampleMask*   mask) {
  record(cmd, "SetSampleMaskEXT", samples, *mask);
}

VKAPI_ATTR inline void VKAPI_CALL setScissorWithCount(VkCommandBuffer cmd,
                                                      uint32t         count,
                                                      const VkRect2D* scissors) {
  record(cmd, "SetScissorWithCount", Format::list(scissors, count));
}

VKAPI_ATTR inline void VKAPI_CALL setViewportWithCount(VkCommandBuffer   cmd,
                                                       uint32t           count,
                                                       const VkViewport* viewports) {
  record(cmd, "SetViewportWithCount", Format::list(viewports, count));
}

VKAPI_ATTR inline void VKAPI_CALL updateBuffer(
  VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size, const void* data) {
  record(cmd, "UpdateBuffer", buffer, offset, Format::bytes(data, size));
}

// Command pools and command buffers

VKAPI_ATTR inline auto VKAPI_CALL createCommandPool(VkDevice                       device,
                                                    const VkCommandPoolCreateInfo* info,
                                                    const VkAllocationCallbacks* /*allocator*/,
                                                    VkCommandPool* out) -> VkResult {
  if (takeFailure(state().failures.createPool)) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  CommandPool& pool = *state().pools.emplace_back(dakt::make_unique<CommandPool>());
  pool.device       = device;
  pool.queueFamily  = info->queueFamilyIndex;
  *out              = toHandle<VkCommandPool>(pool);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyCommandPool(VkDevice /*device*/,
                                                     VkCommandPool pool,
                                                     const VkAllocationCallbacks* /*allocator*/) {
  if (pool != VK_NULL_HANDLE) {
    fromHandle<CommandPool>(pool).destroyCalls += 1;
  }
}

VKAPI_ATTR inline auto VKAPI_CALL resetCommandPool(VkDevice /*device*/,
                                                   VkCommandPool pool,
                                                   VkCommandPoolResetFlags /*flags*/) -> VkResult {
  if (takeFailure(state().failures.resetPool)) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }

  auto& object       = fromHandle<CommandPool>(pool);
  object.resetCalls += 1;

  for (const auto& buffer : object.buffers) {
    buffer->state = BufferState::kInitial;
  }

  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL allocateCommandBuffers(VkDevice /*device*/,
                                                         const VkCommandBufferAllocateInfo* info,
                                                         VkCommandBuffer* out) -> VkResult {
  expect(info->commandBufferCount == 1U);

  if (takeFailure(state().failures.allocateBuffers)) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }

  auto&          pool   = fromHandle<CommandPool>(info->commandPool);
  CommandBuffer& buffer = *pool.buffers.emplace_back(dakt::make_unique<CommandBuffer>());
  buffer.pool           = &pool;
  buffer.level          = info->level;
  *out                  = toHandle<VkCommandBuffer>(buffer);
  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL beginCommandBuffer(VkCommandBuffer                 cmd,
                                                     const VkCommandBufferBeginInfo* info)
  -> VkResult {
  if (takeFailure(state().failures.beginBuffer)) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }

  auto& buffer = fromHandle<CommandBuffer>(cmd);
  expect(buffer.state == BufferState::kInitial);

  buffer.state = BufferState::kRecording;
  buffer.usage = info->flags;
  buffer.commands.clear();
  buffer.inheritanceChain.clear();

  if (info->pInheritanceInfo != nullptr) {
    vk::iterChain(info->pInheritanceInfo->pNext, [&buffer](const VkBaseInStructure* item) -> void {
      buffer.inheritanceChain.push_back(item->sType);
    });
  }

  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL endCommandBuffer(VkCommandBuffer cmd) -> VkResult {
  if (takeFailure(state().failures.endBuffer)) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }

  auto& buffer = fromHandle<CommandBuffer>(cmd);
  expect(buffer.state == BufferState::kRecording);
  buffer.state = BufferState::kExecutable;
  return VK_SUCCESS;
}

// Queues

[[nodiscard]] inline auto copySemaphores(const VkSemaphoreSubmitInfo* infos, uint32t count)
  -> dakt::vector<SemaphoreOp> {
  dakt::vector<SemaphoreOp> result;

  for (const VkSemaphoreSubmitInfo& info : dakt::span(infos, count)) {
    expect(info.sType == VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO && info.deviceIndex == 0U);
    result.push_back({.semaphore = info.semaphore, .value = info.value, .stages = info.stageMask});
  }

  return result;
}

VKAPI_ATTR inline auto VKAPI_CALL queueSubmit(VkQueue              queue,
                                              uint32t              count,
                                              const VkSubmitInfo2* info,
                                              VkFence              fence) -> VkResult {
  expect(count == 1U && fence == VK_NULL_HANDLE && info->sType == VK_STRUCTURE_TYPE_SUBMIT_INFO_2);

  if (auto& results = state().submitResults; !results.empty()) {
    const VkResult Result = results.front();
    results.erase(results.begin());

    if (Result != VK_SUCCESS) {
      return Result;
    }
  }

  Submission& submission = state().submissions.emplace_back();
  submission.queue       = queue;
  submission.waits       = copySemaphores(info->pWaitSemaphoreInfos, info->waitSemaphoreInfoCount);
  submission.signals = copySemaphores(info->pSignalSemaphoreInfos, info->signalSemaphoreInfoCount);

  for (const VkCommandBufferSubmitInfo& item :
       dakt::span(info->pCommandBufferInfos, info->commandBufferInfoCount)) {
    expect(item.sType == VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);

    auto& buffer = fromHandle<CommandBuffer>(item.commandBuffer);
    expect(buffer.state
           == BufferState::kExecutable
           && buffer.pool->queueFamily
           == fromHandle<Queue>(queue).family);
    buffer.state = BufferState::kSubmitted;

    submission.buffers.push_back(item.commandBuffer);
  }

  for (const SemaphoreOp& signal : submission.signals) {
    if (auto& semaphore = sync::fromHandle(signal.semaphore);
        semaphore.type == VK_SEMAPHORE_TYPE_TIMELINE) {
      expect(signal.value > semaphore.value);
      semaphore.value = signal.value;
    }
  }

  return VK_SUCCESS;
}

/// @brief Times out right away if a semaphore does not have the value
VKAPI_ATTR inline auto VKAPI_CALL waitSemaphores(VkDevice /*device*/,
                                                 const VkSemaphoreWaitInfo* info,
                                                 uint64t /*timeout*/) -> VkResult {
  const dakt::span Semaphores(info->pSemaphores, info->semaphoreCount);
  const dakt::span Values(info->pValues, info->semaphoreCount);

  for (usize i = 0U; i < Semaphores.size(); i++) {
    if (sync::fromHandle(Semaphores[i]).value < Values[i]) {
      return VK_TIMEOUT;
    }
  }

  return VK_SUCCESS;
}

// Queries

VKAPI_ATTR inline auto VKAPI_CALL createQueryPool(VkDevice /*device*/,
                                                  const VkQueryPoolCreateInfo* info,
                                                  const VkAllocationCallbacks* /*allocator*/,
                                                  VkQueryPool* out) -> VkResult {
  if (takeFailure(state().failures.createQueryPool)) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }

  QueryPool& pool = *state().queryPools.emplace_back(dakt::make_unique<QueryPool>());
  pool.type       = info->queryType;
  pool.queries.resize(info->queryCount);
  *out = toHandle<VkQueryPool>(pool);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyQueryPool(VkDevice /*device*/,
                                                   VkQueryPool pool,
                                                   const VkAllocationCallbacks* /*allocator*/) {
  if (pool != VK_NULL_HANDLE) {
    fromHandle<QueryPool>(pool).destroyCalls += 1;
  }
}

VKAPI_ATTR inline void VKAPI_CALL resetQueryPool(VkDevice /*device*/,
                                                 VkQueryPool pool,
                                                 uint32t     first,
                                                 uint32t     count) {
  for (QueryResult& query : dakt::span(fromHandle<QueryPool>(pool).queries).subspan(first, count)) {
    query = QueryResult();
  }

  state().hostResets.push_back(first);
}

VKAPI_ATTR inline auto VKAPI_CALL getQueryPoolResults(VkDevice /*device*/,
                                                      VkQueryPool        pool,
                                                      uint32t            first,
                                                      uint32t            count,
                                                      usize              size,
                                                      void*              data,
                                                      VkDeviceSize       stride,
                                                      VkQueryResultFlags flags) -> VkResult {
  expect(
    count == 1U && size == sizeof(uint64t) && stride == size && flags == VK_QUERY_RESULT_64_BIT);

  const QueryResult Result = fromHandle<QueryPool>(pool).queries[first];

  if (Result.status == VK_SUCCESS) {
    *static_cast<uint64t*>(data) = Result.value;
  }

  return Result.status;
}

VKAPI_ATTR inline void VKAPI_CALL
updateDescriptorSetWithTemplate(VkDevice /*device*/,
                                VkDescriptorSet            set,
                                VkDescriptorUpdateTemplate updateTemplate,
                                const void*                data) {
  usize count = 0U;

  for (const VkDescriptorUpdateTemplateEntry& entry :
       fromHandle<descriptor::UpdateTemplate>(updateTemplate).entries) {
    expect(entry.stride == sizeof(SwvkLegacyDescriptor));
    count += entry.descriptorCount;
  }

  const dakt::span Descriptors(static_cast<const SwvkLegacyDescriptor*>(data), count);

  state().templateUpdates.push_back({
   .set            = set,
   .updateTemplate = updateTemplate,
   .data           = {Descriptors.begin(), Descriptors.end()},
  });
}

} // namespace detail

/// @brief Adds the functions to the fake driver, including those of @ref sampler, @ref descriptor,
///        @ref memory and @ref sync. Call it once, before a device is created.
inline void install() {
  using detail::FunctionName;
  using detail::recorded;
  using util::functionCast;

  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    recorded<FunctionName("vkCmdBeginQuery"), PFN_vkCmdBeginQuery>(),
    recorded<FunctionName("vkCmdEndQuery"), PFN_vkCmdEndQuery>(),
    recorded<FunctionName("vkCmdBeginRendering"), PFN_vkCmdBeginRendering>(),
    recorded<FunctionName("vkCmdEndRendering"), PFN_vkCmdEndRendering>(),
    recorded<FunctionName("vkCmdBindDescriptorSets2KHR"), PFN_vkCmdBindDescriptorSets2KHR>(),
    recorded<FunctionName("vkCmdSetDescriptorBufferOffsets2EXT"), PFN_vkCmdSetDescriptorBufferOffsets2EXT>(),
    recorded<FunctionName("vkCmdBindIndexBuffer2KHR"), PFN_vkCmdBindIndexBuffer2KHR>(),
    recorded<FunctionName("vkCmdBindPipeline"), PFN_vkCmdBindPipeline>(),
    recorded<FunctionName("vkCmdBlitImage2"), PFN_vkCmdBlitImage2>(),
    recorded<FunctionName("vkCmdCopyBuffer2"), PFN_vkCmdCopyBuffer2>(),
    recorded<FunctionName("vkCmdCopyBufferToImage2"), PFN_vkCmdCopyBufferToImage2>(),
    recorded<FunctionName("vkCmdCopyImage2"), PFN_vkCmdCopyImage2>(),
    recorded<FunctionName("vkCmdCopyImageToBuffer2"), PFN_vkCmdCopyImageToBuffer2>(),
    recorded<FunctionName("vkCmdCopyQueryPoolResults"), PFN_vkCmdCopyQueryPoolResults>(),
    recorded<FunctionName("vkCmdDispatch"), PFN_vkCmdDispatch>(),
    recorded<FunctionName("vkCmdDispatchIndirect"), PFN_vkCmdDispatchIndirect>(),
    recorded<FunctionName("vkCmdDraw"), PFN_vkCmdDraw>(),
    recorded<FunctionName("vkCmdDrawIndirect"), PFN_vkCmdDrawIndirect>(),
    recorded<FunctionName("vkCmdDrawIndirectCount"), PFN_vkCmdDrawIndirectCount>(),
    recorded<FunctionName("vkCmdDrawIndexed"), PFN_vkCmdDrawIndexed>(),
    recorded<FunctionName("vkCmdDrawIndexedIndirect"), PFN_vkCmdDrawIndexedIndirect>(),
    recorded<FunctionName("vkCmdDrawIndexedIndirectCount"), PFN_vkCmdDrawIndexedIndirectCount>(),
    recorded<FunctionName("vkCmdFillBuffer"), PFN_vkCmdFillBuffer>(),
    recorded<FunctionName("vkCmdPipelineBarrier2"), PFN_vkCmdPipelineBarrier2>(),
    recorded<FunctionName("vkCmdPushConstants2KHR"), PFN_vkCmdPushConstants2KHR>(),
    recorded<FunctionName("vkCmdPushDataEXT"), PFN_vkCmdPushDataEXT>(),
    recorded<FunctionName("vkCmdResetQueryPool"), PFN_vkCmdResetQueryPool>(),
    recorded<FunctionName("vkCmdResolveImage2"), PFN_vkCmdResolveImage2>(),
    recorded<FunctionName("vkCmdSetAlphaToCoverageEnableEXT"), PFN_vkCmdSetAlphaToCoverageEnableEXT>(),
    recorded<FunctionName("vkCmdSetDepthClipEnableEXT"), PFN_vkCmdSetDepthClipEnableEXT>(),
    recorded<FunctionName("vkCmdSetDepthBiasEnable"), PFN_vkCmdSetDepthBiasEnable>(),
    recorded<FunctionName("vkCmdSetDepthBias"), PFN_vkCmdSetDepthBias>(),
    recorded<FunctionName("vkCmdSetDepthBias2EXT"), PFN_vkCmdSetDepthBias2EXT>(),
    recorded<FunctionName("vkCmdSetDepthBoundsTestEnable"), PFN_vkCmdSetDepthBoundsTestEnable>(),
    recorded<FunctionName("vkCmdSetDepthBounds"), PFN_vkCmdSetDepthBounds>(),
    recorded<FunctionName("vkCmdSetDepthTestEnable"), PFN_vkCmdSetDepthTestEnable>(),
    recorded<FunctionName("vkCmdSetDepthWriteEnable"), PFN_vkCmdSetDepthWriteEnable>(),
    recorded<FunctionName("vkCmdSetDepthCompareOp"), PFN_vkCmdSetDepthCompareOp>(),
    recorded<FunctionName("vkCmdSetEvent2"), PFN_vkCmdSetEvent2>(),
    recorded<FunctionName("vkCmdSetRasterizationSamplesEXT"), PFN_vkCmdSetRasterizationSamplesEXT>(),
    recorded<FunctionName("vkCmdSetCullMode"), PFN_vkCmdSetCullMode>(),
    recorded<FunctionName("vkCmdSetFrontFace"), PFN_vkCmdSetFrontFace>(),
    recorded<FunctionName("vkCmdSetSampleLocationsEnableEXT"), PFN_vkCmdSetSampleLocationsEnableEXT>(),
    recorded<FunctionName("vkCmdSetSampleLocationsEXT"), PFN_vkCmdSetSampleLocationsEXT>(),
    recorded<FunctionName("vkCmdSetStencilTestEnable"), PFN_vkCmdSetStencilTestEnable>(),
    recorded<FunctionName("vkCmdSetStencilOp"), PFN_vkCmdSetStencilOp>(),
    recorded<FunctionName("vkCmdSetStencilCompareMask"), PFN_vkCmdSetStencilCompareMask>(),
    recorded<FunctionName("vkCmdSetStencilReference"), PFN_vkCmdSetStencilReference>(),
    recorded<FunctionName("vkCmdSetStencilWriteMask"), PFN_vkCmdSetStencilWriteMask>(),
    recorded<FunctionName("vkCmdWriteTimestamp2"), PFN_vkCmdWriteTimestamp2>(),
    recorded<FunctionName("vkCmdBindSamplerHeapEXT"), PFN_vkCmdBindSamplerHeapEXT>(),
    recorded<FunctionName("vkCmdBindResourceHeapEXT"), PFN_vkCmdBindResourceHeapEXT>(),
    {"vkCmdBindVertexBuffers2", functionCast<PFN_vkVoidFunction>(&detail::bindVertexBuffers)},
    {"vkCmdBindDescriptorBuffersEXT", functionCast<PFN_vkVoidFunction>(&detail::bindDescriptorBuffers)},
    {"vkCmdClearAttachments", functionCast<PFN_vkVoidFunction>(&detail::clearAttachments)},
    {"vkCmdClearColorImage", functionCast<PFN_vkVoidFunction>(&detail::clearColorImage)},
    {"vkCmdClearDepthStencilImage", functionCast<PFN_vkVoidFunction>(&detail::clearDepthStencilImage)},
    {"vkCmdDrawMultiEXT", functionCast<PFN_vkVoidFunction>(&detail::drawMulti)},
    {"vkCmdDrawMultiIndexedEXT", functionCast<PFN_vkVoidFunction>(&detail::drawMultiIndexed)},
    {"vkCmdExecuteCommands", functionCast<PFN_vkVoidFunction>(&detail::executeCommands)},
    {"vkCmdSetBlendConstants", functionCast<PFN_vkVoidFunction>(&detail::setBlendConstants)},
    {"vkCmdSetSampleMaskEXT", functionCast<PFN_vkVoidFunction>(&detail::setSampleMask)},
    {"vkCmdSetScissorWithCount", functionCast<PFN_vkVoidFunction>(&detail::setScissorWithCount)},
    {"vkCmdSetViewportWithCount", functionCast<PFN_vkVoidFunction>(&detail::setViewportWithCount)},
    {"vkCmdUpdateBuffer", functionCast<PFN_vkVoidFunction>(&detail::updateBuffer)},
    {"vkCreateCommandPool", functionCast<PFN_vkVoidFunction>(&detail::createCommandPool)},
    {"vkDestroyCommandPool", functionCast<PFN_vkVoidFunction>(&detail::destroyCommandPool)},
    {"vkResetCommandPool", functionCast<PFN_vkVoidFunction>(&detail::resetCommandPool)},
    {"vkAllocateCommandBuffers", functionCast<PFN_vkVoidFunction>(&detail::allocateCommandBuffers)},
    {"vkBeginCommandBuffer", functionCast<PFN_vkVoidFunction>(&detail::beginCommandBuffer)},
    {"vkEndCommandBuffer", functionCast<PFN_vkVoidFunction>(&detail::endCommandBuffer)},
    {"vkQueueSubmit2", functionCast<PFN_vkVoidFunction>(&detail::queueSubmit)},
    {"vkWaitSemaphores", functionCast<PFN_vkVoidFunction>(&detail::waitSemaphores)},
    {"vkCreateQueryPool", functionCast<PFN_vkVoidFunction>(&detail::createQueryPool)},
    {"vkDestroyQueryPool", functionCast<PFN_vkVoidFunction>(&detail::destroyQueryPool)},
    {"vkResetQueryPool", functionCast<PFN_vkVoidFunction>(&detail::resetQueryPool)},
    {"vkGetQueryPoolResults", functionCast<PFN_vkVoidFunction>(&detail::getQueryPoolResults)},
    {"vkUpdateDescriptorSetWithTemplate", functionCast<PFN_vkVoidFunction>(&detail::updateDescriptorSetWithTemplate)},
  }));
  // clang-format on

  sampler::install();
  sync::install();
}

/// @brief Entry point of the fake driver with debug labels
VKAPI_ATTR inline auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  using detail::FunctionName;
  using detail::recorded;

  // clang-format off
  static const auto kFunctions = dakt::to_array<FunctionEntry>({
    recorded<FunctionName("vkCmdBeginDebugUtilsLabelEXT"), PFN_vkCmdBeginDebugUtilsLabelEXT>(),
    recorded<FunctionName("vkCmdInsertDebugUtilsLabelEXT"), PFN_vkCmdInsertDebugUtilsLabelEXT>(),
    recorded<FunctionName("vkCmdEndDebugUtilsLabelEXT"), PFN_vkCmdEndDebugUtilsLabelEXT>(),
  });
  // clang-format on

  auto* pfnFunction = fake::detail::findFunction(kFunctions, name);
  return pfnFunction != nullptr ? pfnFunction : memory::getInstanceProcAddr(instance, name);
}

/// @brief Forgets everything and prepares the state for the next device
inline void reset() {
  state()       = State();
  sync::state() = sync::State();
  sampler::reset();
}

/// @brief What to create a device with
struct DeviceOptions {
    Model model           = Model::kLegacy;
    /// Whether there is a second queue family for transfers
    bool transferQueue    = true;
    /// Value of @c SWVK_DEBUG
    const char* debug     = "";
    /// An extension on top of those that are needed anyway
    const char* extension = nullptr;
    VkDriverId  driver    = VK_DRIVER_ID_MESA_RADV;
};

/// @brief Creates a backend device
[[nodiscard]] inline auto createDevice(const DeviceOptions& options) -> Rc<SwvkDevice> {
  constexpr VkDeviceSize kLocalHeap = 256U * memory::kMib;
  constexpr VkDeviceSize kHostHeap  = 128U * memory::kMib;

  Device                 device;
  descriptor::useModel(device, options.model, false);

  device.driverId         = options.driver;
  device.adjustFeatures   = &sampler::detail::adjustFeatures;
  device.adjustProperties = &sampler::detail::adjustProperties;
  device.heaps            = {
   {.size = kLocalHeap, .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT},
   { .size = kHostHeap,                              .flags = 0U},
  };

  if (options.extension != nullptr) {
    device.extensions.emplace_back(options.extension);
  }

  if (options.transferQueue) {
    VkQueueFamilyProperties family = device.queues.front();
    family.queueFlags              = VK_QUEUE_TRANSFER_BIT;
    device.queues.push_back(family);
  }

  ::SetEnvironmentVariableA("SWVK_CONFIG", "");
  ::SetEnvironmentVariableA("SWVK_DEBUG", options.debug);
  driver().devices = {device};

  // The device keeps the instance alive
  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &cmd::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @returns Whether every object was destroyed exactly once and Vulkan was used correctly
[[nodiscard]] inline auto isClean() -> bool {
  const auto Destroyed = [](const auto& object) -> bool { return object->destroyCalls == 1; };

  return state().errors
         == 0
         && dakt::ranges::all_of(state().pools, Destroyed)
         && dakt::ranges::all_of(state().queryPools, Destroyed)
         && sync::liveSemaphores()
         == 0U
         && sync::state().invalidCalls
         == 0
         && sampler::isClean();
}

} // namespace test::fake::cmd

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_CMD_HXX
