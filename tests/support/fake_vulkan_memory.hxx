/// @file fake_vulkan_memory.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Device memory, buffers, images and views of the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_MEMORY_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_MEMORY_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <memory>
#include <memory_resource>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <rc/rc_ptr.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <util/library.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Usage: call @ref install once before the first device is created, and create the instance with
/// this namespace's @ref getInstanceProcAddr instead of the one of the fake driver. @ref state
/// sets what is reported and what fails, and lists the objects that are alive.
///
/// Heaps come from the fake device. Memory types do as well (one per heap) unless
/// @ref State::memoryTypes is set, which allows for host-visible video memory and cached system
/// memory. The functions check how they are used; every violation adds to @ref State::errors.
namespace test::fake::memory {

inline constexpr VkDeviceSize kMib = VkDeviceSize{1U} << 20U;

/// @brief A memory object. Its address is the Vulkan handle, as with all objects here.
struct Memory {
    VkDeviceSize size            = 0U;
    uint32t      typeIndex       = 0U;
    /// Base address of buffers bound to it
    VkDeviceAddress address      = 0U;

    /// From @c VkMemoryPriorityAllocateInfoEXT, or negative if there was none
    float priority               = -1.0F;
    /// From @c vkSetDeviceMemoryPriorityEXT, or negative if it was not called
    float pageablePriority       = -1.0F;
    /// Whether device addresses are enabled
    bool deviceAddress           = false;
    /// From @c VkMemoryDedicatedAllocateInfo
    VkBuffer     dedicatedBuffer = VK_NULL_HANDLE;
    VkImage      dedicatedImage  = VK_NULL_HANDLE;

    dakt::string name;

    /// Host memory, only while it is mapped
    void* mapPtr = nullptr;
};

struct Buffer {
    VkBufferCreateFlags flags = 0U;
    VkBufferUsageFlags  usage = 0U;
    VkDeviceSize        size  = 0U;
    /// What it is bound to, null at first
    Memory*      memory       = nullptr;
    VkDeviceSize offset       = 0U;
    dakt::string name;
};

struct Image {
    VkMemoryRequirements requirements = {};
    Memory*              memory       = nullptr;
    VkDeviceSize         offset       = 0U;
};

struct BufferView {
    VkBuffer     buffer       = VK_NULL_HANDLE;
    VkFormat     format       = VK_FORMAT_UNDEFINED;
    VkDeviceSize offset       = 0U;
    VkDeviceSize range        = 0U;
    /// From @c VkBufferUsageFlags2CreateInfo
    VkBufferUsageFlags2 usage = 0U;
};

struct ImageView {
    VkImage         image               = VK_NULL_HANDLE;
    VkImageViewType type                = VK_IMAGE_VIEW_TYPE_2D;
    /// From @c VkImageViewUsageCreateInfo
    VkImageUsageFlags       usage       = 0U;
    VkImageSubresourceRange subresource = {};
};

template <typename T> using ObjectList = dakt::vector<dakt::unique_ptr<T>>;

/// @brief What the fake driver reports, and the objects that are alive
struct State {
    /// Overrides the memory types if not empty
    dakt::vector<VkMemoryType> memoryTypes;
    /// Overrides the budget of the first heaps if not empty
    dakt::vector<VkDeviceSize> heapBudgets;
    /// Largest total size of allocations per heap, for the first heaps. More fails.
    dakt::vector<VkDeviceSize> heapLimits;

    /// Number of upcoming calls that fail. They count down to zero.
    uint32t allocateFailures                 = 0U;
    uint32t mapFailures                      = 0U;
    uint32t createBufferFailures             = 0U;
    uint32t createImageFailures              = 0U;
    uint32t createViewFailures               = 0U;
    uint32t bindFailures                     = 0U;

    /// Buffers with any other usage flags are not supported by any memory type
    VkBufferUsageFlags bufferUsage           = ~0U;
    /// Memory types that descriptor heaps and descriptor buffers can be bound to
    uint32t                descriptorTypes   = ~0U;

    VkDeviceSize           bufferAlignment   = 16U;
    VkDeviceSize           imageAlignment    = 1'024U;
    bool                   prefersDedicated  = false;
    bool                   requiresDedicated = false;

    ObjectList<Memory>     memories;
    ObjectList<Buffer>     buffers;
    ObjectList<Image>      images;
    ObjectList<BufferView> bufferViews;
    ObjectList<ImageView>  imageViews;

    /// Calls to @c vkAllocateMemory, including failed ones
    uint32t allocateCalls       = 0U;
    /// Invalid uses: unknown handles, bad alignment, memory freed while it is in use, ...
    uint32t         errors      = 0U;
    VkDeviceAddress nextAddress = kGib;

    /// @returns Whether no object is alive
    [[nodiscard]] auto empty() const noexcept -> bool {
      return memories.empty()
             && buffers.empty()
             && images.empty()
             && bufferViews.empty()
             && imageViews.empty();
    }
};

/// @returns The one state of the test. Assign a new object to it to start over.
inline auto state() -> State& {
  static State instance;
  return instance;
}

/// @returns The object that a handle stands for. It has to be alive.
template <typename T, typename Handle> [[nodiscard]] auto fromHandle(Handle handle) noexcept -> T& {
  return *static_cast<T*>(static_cast<void*>(handle));
}

namespace detail {

/// @brief Counts a violation if @p valid is not set
inline void expect(bool valid) noexcept {
  state().errors += valid ? 0U : 1U;
}

/// @returns Whether this call has to fail
inline auto takeFailure(uint32t& failures) noexcept -> bool {
  if (failures == 0U) {
    return false;
  }

  failures -= 1U;
  return true;
}

/// @brief Adds an object and returns its handle
template <typename Handle, typename T> auto add(ObjectList<T>& objects, T object) -> Handle {
  T* pObject = objects.emplace_back(dakt::make_unique<T>(dakt::move(object))).get();
  return static_cast<Handle>(static_cast<void*>(pObject));
}

/// @brief Destroys the object with the given handle, which may be null
template <typename T, typename Handle> void remove(ObjectList<T>& objects, Handle handle) {
  if (handle != VK_NULL_HANDLE) {
    const void* pHandle = handle;

    expect(dakt::erase_if(objects,
                          [pHandle](const dakt::unique_ptr<T>& object) -> bool {
                            return object.get() == pHandle;
                          })
           == 1U);
  }
}

[[nodiscard]] inline auto chain(const void* pNext, VkStructureType sType) noexcept -> const void* {
  return vk::scanChain(pNext, sType);
}

VKAPI_ATTR inline void VKAPI_CALL getPhysicalDeviceMemoryProperties2(
  VkPhysicalDevice handle, VkPhysicalDeviceMemoryProperties2* out) {
  fake::detail::getPhysicalDeviceMemoryProperties2(handle, out);

  const State& fake = state();

  if (!fake.memoryTypes.empty()) {
    out->memoryProperties.memoryTypeCount = static_cast<uint32t>(fake.memoryTypes.size());
    dakt::ranges::copy(fake.memoryTypes, dakt::span(out->memoryProperties.memoryTypes).begin());
  }

  if (auto* pBudget = findStruct<VkPhysicalDeviceMemoryBudgetPropertiesEXT>(
        out->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT);
      pBudget != nullptr) {
    dakt::ranges::copy(fake.heapBudgets, dakt::span(pBudget->heapBudget).begin());
  }
}

/// @returns The memory properties of the physical device that @p device was created on
[[nodiscard]] inline auto memoryProperties(VkDevice device) -> VkPhysicalDeviceMemoryProperties {
  auto properties = vk::makeStruct<VkPhysicalDeviceMemoryProperties2>(
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2);
  getPhysicalDeviceMemoryProperties2(toHandle(*fake::detail::fromHandle(device).physicalDevice),
                                     &properties);
  return properties.memoryProperties;
}

/// @returns Mask of all memory types
[[nodiscard]] inline auto allTypes(VkDevice device) -> uint32t {
  return (1U << memoryProperties(device).memoryTypeCount) - 1U;
}

[[nodiscard]] inline auto bufferRequirements(VkDevice           device,
                                             VkBufferUsageFlags usage,
                                             VkDeviceSize       size) -> VkMemoryRequirements {
  constexpr VkBufferUsageFlags kDescriptorUsage =
    VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT
    | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT
    | VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT;

  const State& fake  = state();
  uint32t      types = (usage & ~fake.bufferUsage) == 0U ? allTypes(device) : 0U;

  if ((usage & kDescriptorUsage) != 0U) {
    types &= fake.descriptorTypes;
  }

  return {
   .size           = align(size, fake.bufferAlignment),
   .alignment      = fake.bufferAlignment,
   .memoryTypeBits = types,
  };
}

/// @returns Requirements of an image with four bytes per texel and no mip tail
[[nodiscard]] inline auto imageRequirements(VkDevice device, const VkImageCreateInfo& info)
  -> VkMemoryRequirements {
  constexpr VkDeviceSize kTexelSize = 4U;

  const VkDeviceSize     Size =
    kTexelSize * info.extent.width * info.extent.height * info.extent.depth * info.arrayLayers;
  return {
   .size           = align(Size, state().imageAlignment),
   .alignment      = state().imageAlignment,
   .memoryTypeBits = allTypes(device),
  };
}

VKAPI_ATTR inline auto VKAPI_CALL allocateMemory(VkDevice                    device,
                                                 const VkMemoryAllocateInfo* info,
                                                 const VkAllocationCallbacks* /*allocator*/,
                                                 VkDeviceMemory* out) -> VkResult {
  State& fake         = state();
  fake.allocateCalls += 1U;

  if (takeFailure(fake.allocateFailures)) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }

  const VkPhysicalDeviceMemoryProperties Properties = memoryProperties(device);
  const dakt::span                       Types(Properties.memoryTypes);

  expect(info->memoryTypeIndex < Properties.memoryTypeCount && info->allocationSize != 0U);

  if (const uint32t Heap = Types[info->memoryTypeIndex].heapIndex; Heap < fake.heapLimits.size()) {
    VkDeviceSize allocated = info->allocationSize;

    for (const auto& memory : fake.memories) {
      allocated += Types[memory->typeIndex].heapIndex == Heap ? memory->size : 0U;
    }

    if (allocated > fake.heapLimits[Heap]) {
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
  }

  Memory memory;
  memory.size       = info->allocationSize;
  memory.typeIndex  = info->memoryTypeIndex;
  memory.address    = fake.nextAddress;

  // Leaves a gap, so that running over the end of one object does not lead into the next
  fake.nextAddress += align(info->allocationSize, kMib) + kMib;

  if (const void* pPriority =
        chain(info->pNext, VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT);
      pPriority != nullptr) {
    memory.priority = static_cast<const VkMemoryPriorityAllocateInfoEXT*>(pPriority)->priority;
  }

  if (const void* pFlags = chain(info->pNext, VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO);
      pFlags != nullptr) {
    memory.deviceAddress = (static_cast<const VkMemoryAllocateFlagsInfo*>(pFlags)->flags
                            & VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT)
                           != 0U;
  }

  if (const void* pDedicated = chain(info->pNext, VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO);
      pDedicated != nullptr) {
    const auto* pInfo      = static_cast<const VkMemoryDedicatedAllocateInfo*>(pDedicated);
    memory.dedicatedBuffer = pInfo->buffer;
    memory.dedicatedImage  = pInfo->image;
  }

  *out = add<VkDeviceMemory>(fake.memories, dakt::move(memory));
  return VK_SUCCESS;
}

/// @brief Host memory is aligned as Vulkan guarantees at least
inline constexpr usize kMapAlignment = 64U;

inline void            unmap(Memory& memory) {
  if (memory.mapPtr != nullptr) {
    dakt::pmr::new_delete_resource()->deallocate(memory.mapPtr, memory.size, kMapAlignment);
    memory.mapPtr = nullptr;
  }
}

VKAPI_ATTR inline void VKAPI_CALL freeMemory(VkDevice /*device*/,
                                             VkDeviceMemory handle,
                                             const VkAllocationCallbacks* /*allocator*/) {
  if (handle == VK_NULL_HANDLE) {
    return;
  }

  State& fake   = state();
  auto&  memory = memory::fromHandle<Memory>(handle);

  // Vulkan allows this as long as the resources are not used anymore, but the allocator has no
  // reason to do it
  expect(dakt::ranges::none_of(
    fake.buffers, [&memory](const auto& buffer) -> bool { return buffer->memory == &memory; }));
  expect(dakt::ranges::none_of(
    fake.images, [&memory](const auto& image) -> bool { return image->memory == &memory; }));

  unmap(memory);
  remove(fake.memories, handle);
}

VKAPI_ATTR inline auto VKAPI_CALL mapMemory(VkDevice       device,
                                            VkDeviceMemory handle,
                                            VkDeviceSize   offset,
                                            VkDeviceSize   size,
                                            VkMemoryMapFlags /*flags*/,
                                            void** out) -> VkResult {
  if (takeFailure(state().mapFailures)) {
    return VK_ERROR_MEMORY_MAP_FAILED;
  }

  const VkPhysicalDeviceMemoryProperties Properties = memoryProperties(device);
  auto&                                  memory     = memory::fromHandle<Memory>(handle);

  expect(offset == 0U && size == memory.size && memory.mapPtr == nullptr);
  expect((dakt::span(Properties.memoryTypes)[memory.typeIndex].propertyFlags
          & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
         != 0U);

  memory.mapPtr = dakt::pmr::new_delete_resource()->allocate(memory.size, kMapAlignment);
  *out          = memory.mapPtr;
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL unmapMemory(VkDevice /*device*/, VkDeviceMemory handle) {
  auto& memory = memory::fromHandle<Memory>(handle);
  expect(memory.mapPtr != nullptr);
  unmap(memory);
}

VKAPI_ATTR inline void VKAPI_CALL setDeviceMemoryPriority(VkDevice /*device*/,
                                                          VkDeviceMemory handle,
                                                          float          priority) {
  memory::fromHandle<Memory>(handle).pageablePriority = priority;
}

VKAPI_ATTR inline auto VKAPI_CALL createBuffer(VkDevice /*device*/,
                                               const VkBufferCreateInfo* info,
                                               const VkAllocationCallbacks* /*allocator*/,
                                               VkBuffer* out) -> VkResult {
  if (takeFailure(state().createBufferFailures)) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  expect(info->size != 0U && info->usage != 0U);

  Buffer buffer;
  buffer.flags = info->flags;
  buffer.usage = info->usage;
  buffer.size  = info->size;

  *out         = add<VkBuffer>(state().buffers, dakt::move(buffer));
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyBuffer(VkDevice /*device*/,
                                                VkBuffer handle,
                                                const VkAllocationCallbacks* /*allocator*/) {
  expect(handle
         == VK_NULL_HANDLE
         || dakt::ranges::none_of(state().bufferViews, [handle](const auto& view) -> bool {
              return view->buffer == handle;
            }));
  remove(state().buffers, handle);
}

VKAPI_ATTR inline void VKAPI_CALL getBufferMemoryRequirements2(
  VkDevice device, const VkBufferMemoryRequirementsInfo2* info, VkMemoryRequirements2* out) {
  const auto& buffer      = memory::fromHandle<Buffer>(info->buffer);
  out->memoryRequirements = bufferRequirements(device, buffer.usage, buffer.size);
}

VKAPI_ATTR inline void VKAPI_CALL getDeviceBufferMemoryRequirements(
  VkDevice device, const VkDeviceBufferMemoryRequirements* info, VkMemoryRequirements2* out) {
  out->memoryRequirements =
    bufferRequirements(device, info->pCreateInfo->usage, info->pCreateInfo->size);
}

/// @brief Checks and records a binding of a buffer or an image
template <typename T>
auto bind(T& object, VkMemoryRequirements requirements, VkDeviceMemory handle, VkDeviceSize offset)
  -> VkResult {
  if (takeFailure(state().bindFailures)) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }

  auto& memory = memory::fromHandle<Memory>(handle);

  expect(object.memory == nullptr);
  expect(offset % requirements.alignment == 0U && offset + requirements.size <= memory.size);
  expect((requirements.memoryTypeBits & (1U << memory.typeIndex)) != 0U);

  object.memory = &memory;
  object.offset = offset;
  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL bindBufferMemory(VkDevice       device,
                                                   VkBuffer       handle,
                                                   VkDeviceMemory memoryHandle,
                                                   VkDeviceSize   offset) -> VkResult {
  auto&       buffer = memory::fromHandle<Buffer>(handle);
  const auto& memory = memory::fromHandle<Memory>(memoryHandle);

  expect(memory.dedicatedBuffer == VK_NULL_HANDLE || memory.dedicatedBuffer == handle);
  expect(memory.dedicatedImage == VK_NULL_HANDLE);

  return bind(buffer, bufferRequirements(device, buffer.usage, buffer.size), memoryHandle, offset);
}

VKAPI_ATTR inline auto VKAPI_CALL getBufferDeviceAddress(VkDevice /*device*/,
                                                         const VkBufferDeviceAddressInfo* info)
  -> VkDeviceAddress {
  const auto& buffer = memory::fromHandle<Buffer>(info->buffer);

  const bool  bValid = buffer.memory
                       != nullptr
                       && buffer.memory->deviceAddress
                       && (buffer.usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
                       != 0U;
  expect(bValid);
  return bValid ? buffer.memory->address + buffer.offset : 0U;
}

VKAPI_ATTR inline auto VKAPI_CALL createImage(VkDevice                 device,
                                              const VkImageCreateInfo* info,
                                              const VkAllocationCallbacks* /*allocator*/,
                                              VkImage* out) -> VkResult {
  if (takeFailure(state().createImageFailures)) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  Image image;
  image.requirements = imageRequirements(device, *info);

  *out               = add<VkImage>(state().images, image);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyImage(VkDevice /*device*/,
                                               VkImage handle,
                                               const VkAllocationCallbacks* /*allocator*/) {
  expect(handle
         == VK_NULL_HANDLE
         || dakt::ranges::none_of(state().imageViews, [handle](const auto& view) -> bool {
              return view->image == handle;
            }));
  remove(state().images, handle);
}

VKAPI_ATTR inline void VKAPI_CALL getImageMemoryRequirements2(
  VkDevice /*device*/, const VkImageMemoryRequirementsInfo2* info, VkMemoryRequirements2* out) {
  out->memoryRequirements = memory::fromHandle<Image>(info->image).requirements;

  if (auto* pDedicated = findStruct<VkMemoryDedicatedRequirements>(
        out->pNext, VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS);
      pDedicated != nullptr) {
    const State& fake                       = state();
    const bool   bPrefers                   = fake.prefersDedicated || fake.requiresDedicated;
    pDedicated->prefersDedicatedAllocation  = bPrefers ? VK_TRUE : VK_FALSE;
    pDedicated->requiresDedicatedAllocation = fake.requiresDedicated ? VK_TRUE : VK_FALSE;
  }
}

VKAPI_ATTR inline void VKAPI_CALL getDeviceImageMemoryRequirements(
  VkDevice device, const VkDeviceImageMemoryRequirements* info, VkMemoryRequirements2* out) {
  out->memoryRequirements = imageRequirements(device, *info->pCreateInfo);
}

VKAPI_ATTR inline auto VKAPI_CALL bindImageMemory(VkDevice /*device*/,
                                                  VkImage        handle,
                                                  VkDeviceMemory memoryHandle,
                                                  VkDeviceSize   offset) -> VkResult {
  auto&       image  = memory::fromHandle<Image>(handle);
  const auto& memory = memory::fromHandle<Memory>(memoryHandle);

  expect(memory.dedicatedImage == VK_NULL_HANDLE || memory.dedicatedImage == handle);
  expect(memory.dedicatedBuffer == VK_NULL_HANDLE);

  return bind(image, image.requirements, memoryHandle, offset);
}

VKAPI_ATTR inline auto VKAPI_CALL createBufferView(VkDevice /*device*/,
                                                   const VkBufferViewCreateInfo* info,
                                                   const VkAllocationCallbacks* /*allocator*/,
                                                   VkBufferView* out) -> VkResult {
  if (takeFailure(state().createViewFailures)) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  const auto& buffer = memory::fromHandle<Buffer>(info->buffer);
  expect(buffer.memory != nullptr && info->offset + info->range <= buffer.size);

  BufferView view;
  view.buffer = info->buffer;
  view.format = info->format;
  view.offset = info->offset;
  view.range  = info->range;

  if (const void* pUsage = chain(info->pNext, VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO);
      pUsage != nullptr) {
    view.usage = static_cast<const VkBufferUsageFlags2CreateInfo*>(pUsage)->usage;
  }

  *out = add<VkBufferView>(state().bufferViews, view);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyBufferView(VkDevice /*device*/,
                                                    VkBufferView handle,
                                                    const VkAllocationCallbacks* /*allocator*/) {
  remove(state().bufferViews, handle);
}

VKAPI_ATTR inline auto VKAPI_CALL createImageView(VkDevice /*device*/,
                                                  const VkImageViewCreateInfo* info,
                                                  const VkAllocationCallbacks* /*allocator*/,
                                                  VkImageView* out) -> VkResult {
  if (takeFailure(state().createViewFailures)) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  ImageView view;
  view.image       = info->image;
  view.type        = info->viewType;
  view.subresource = info->subresourceRange;

  if (const void* pUsage = chain(info->pNext, VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO);
      pUsage != nullptr) {
    view.usage = static_cast<const VkImageViewUsageCreateInfo*>(pUsage)->usage;
  }

  *out = add<VkImageView>(state().imageViews, view);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyImageView(VkDevice /*device*/,
                                                   VkImageView handle,
                                                   const VkAllocationCallbacks* /*allocator*/) {
  remove(state().imageViews, handle);
}

VKAPI_ATTR inline auto VKAPI_CALL setDebugUtilsObjectName(VkDevice /*device*/,
                                                          const VkDebugUtilsObjectNameInfoEXT* info)
  -> VkResult {
  const auto SetName = [info](const auto& objects) -> void {
    for (const auto& object : objects) {
      if (dakt::bit_cast<uint64t>(object.get()) == info->objectHandle) {
        object->name = info->pObjectName;
      }
    }
  };

  if (info->objectType == VK_OBJECT_TYPE_DEVICE_MEMORY) {
    SetName(state().memories);
  } else if (info->objectType == VK_OBJECT_TYPE_BUFFER) {
    SetName(state().buffers);
  }

  return VK_SUCCESS;
}

} // namespace detail

/// @brief Adds the device-level functions to the fake driver. Call once per test program.
///
/// Installs the functions of @c fake_vulkan_descriptor_info.hxx as well, so do not do that again.
inline void install() {
  using util::functionCast;

  descriptor_info::install();

  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    {"vkAllocateMemory", functionCast<PFN_vkVoidFunction>(&detail::allocateMemory)},
    {"vkFreeMemory", functionCast<PFN_vkVoidFunction>(&detail::freeMemory)},
    {"vkMapMemory", functionCast<PFN_vkVoidFunction>(&detail::mapMemory)},
    {"vkUnmapMemory", functionCast<PFN_vkVoidFunction>(&detail::unmapMemory)},
    {"vkSetDeviceMemoryPriorityEXT", functionCast<PFN_vkVoidFunction>(&detail::setDeviceMemoryPriority)},
    {"vkCreateBuffer", functionCast<PFN_vkVoidFunction>(&detail::createBuffer)},
    {"vkDestroyBuffer", functionCast<PFN_vkVoidFunction>(&detail::destroyBuffer)},
    {"vkGetBufferMemoryRequirements2", functionCast<PFN_vkVoidFunction>(&detail::getBufferMemoryRequirements2)},
    {"vkGetDeviceBufferMemoryRequirements", functionCast<PFN_vkVoidFunction>(&detail::getDeviceBufferMemoryRequirements)},
    {"vkBindBufferMemory", functionCast<PFN_vkVoidFunction>(&detail::bindBufferMemory)},
    {"vkGetBufferDeviceAddress", functionCast<PFN_vkVoidFunction>(&detail::getBufferDeviceAddress)},
    {"vkCreateImage", functionCast<PFN_vkVoidFunction>(&detail::createImage)},
    {"vkDestroyImage", functionCast<PFN_vkVoidFunction>(&detail::destroyImage)},
    {"vkGetImageMemoryRequirements2", functionCast<PFN_vkVoidFunction>(&detail::getImageMemoryRequirements2)},
    {"vkGetDeviceImageMemoryRequirements", functionCast<PFN_vkVoidFunction>(&detail::getDeviceImageMemoryRequirements)},
    {"vkBindImageMemory", functionCast<PFN_vkVoidFunction>(&detail::bindImageMemory)},
    {"vkCreateBufferView", functionCast<PFN_vkVoidFunction>(&detail::createBufferView)},
    {"vkDestroyBufferView", functionCast<PFN_vkVoidFunction>(&detail::destroyBufferView)},
    {"vkCreateImageView", functionCast<PFN_vkVoidFunction>(&detail::createImageView)},
    {"vkDestroyImageView", functionCast<PFN_vkVoidFunction>(&detail::destroyImageView)},
    {"vkSetDebugUtilsObjectNameEXT", functionCast<PFN_vkVoidFunction>(&detail::setDebugUtilsObjectName)},
  }));
  // clang-format on
}

/// @brief Entry point of the fake driver that reports the memory types and budgets of @ref state
VKAPI_ATTR inline auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  if (dakt::string_view(name) == "vkGetPhysicalDeviceMemoryProperties2") {
    return util::functionCast<PFN_vkVoidFunction>(&detail::getPhysicalDeviceMemoryProperties2);
  }

  return descriptor_info::getInstanceProcAddr(instance, name);
}

/// @brief Creates a backend device on the fake driver
/// @param device The only physical device that the driver has
/// @param config Configuration in the form of the @c SWVK_CONFIG environment variable
[[nodiscard]] inline auto createDevice(const Device& device, const char* config = "")
  -> Rc<SwvkDevice> {
  ::SetEnvironmentVariableA("SWVK_CONFIG", config);
  driver().devices = {device};

  // The device keeps the instance alive
  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &memory::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

} // namespace test::fake::memory

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_MEMORY_HXX
