/// @file memory.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Device memory allocator and the resource allocations it hands out
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <exception>
#include <format>
#include <iomanip>
#include <ios>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <config/config.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/allocator.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/memory_report.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/math.hxx>
#include <util/string.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// How often the periodic clean-up runs
constexpr dakt::chrono::milliseconds kTaskInterval(500);
/// How long a list of cached allocations stays unused before it is freed
constexpr dakt::chrono::seconds kCacheDrainTime(1);
/// How long an empty chunk is kept
constexpr dakt::chrono::seconds kUnusedChunkLifetime(20);

/// Stands for an allocation that no amount of unused memory satisfies, so that every empty chunk
/// is freed
constexpr VkDeviceSize          kFreeEverything = ~VkDeviceSize{0U};

constexpr VkMemoryPropertyFlags kDeviceLocal    = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kHostVisible    = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
constexpr VkMemoryPropertyFlags kHostCached     = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
constexpr VkMemoryPropertyFlags kHostCoherentMemory =
  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr VkMemoryPropertyFlags kHostCachedMemory = kHostCoherentMemory | kHostCached;
constexpr VkMemoryPropertyFlags kHostVisibleVram  = kHostCoherentMemory | kDeviceLocal;

/// Memory priorities, from 0 to 1
constexpr float kDedicatedPriority                = 1.0F;
constexpr float kDefaultPriority                  = 0.5F;
constexpr float kHostVisiblePriority              = 0.1F;

/// @returns Index of the chunk that an address belongs to
constexpr auto chunkIndexOf(VkDeviceSize address) noexcept -> uint32t {
  return static_cast<uint32t>(address >> SwvkPageAllocator::kChunkAddressBits);
}

/// @returns Offset of an address within its chunk
constexpr auto chunkOffsetOf(VkDeviceSize address) noexcept -> VkDeviceSize {
  return address & SwvkPageAllocator::kChunkAddressMask;
}

/// @returns The resource at an offset into a chunk, as text. Mapped chunks do not know theirs.
[[nodiscard]] auto describeResource(const SwvkMemoryChunk& chunk, VkDeviceSize offset)
  -> dakt::string {
  for (const SwvkResourceAllocation* pAllocation : chunk.allocations) {
    const auto Memory = pAllocation->getMemoryInfo();

    if (offset >= Memory.offset && offset - Memory.offset < Memory.size) {
      return dakt::format(
        ", in {} with 0x{:x} bytes at 0x{:x}",
        pAllocation->getImageInfo().image != VK_NULL_HANDLE ? "an image" : "a buffer",
        Memory.size,
        Memory.offset);
    }
  }

  return {};
}

/// @returns Whether an allocation may go to system memory if there is no video memory left
auto canFallBack(const SwvkAllocationInfo& info) noexcept -> bool {
  return (info.properties & kDeviceLocal) != 0U && !info.mode.test(SwvkAllocationMode::kNoFallback);
}

/// @returns The same allocation properties without the requirement for video memory
auto makeFallbackInfo(const SwvkAllocationInfo& info) noexcept -> SwvkAllocationInfo {
  SwvkAllocationInfo result  = info;
  result.properties         &= ~kDeviceLocal;
  return result;
}

/// @returns The same allocation properties with the kind of the resource, unless it has one
template <typename T>
auto withKind(const SwvkAllocationInfo& info, const T& usage) -> SwvkAllocationInfo {
  SwvkAllocationInfo result = info;

  if (result.kind == SwvkMemoryKind::kAuto) {
    result.kind = getMemoryKind(usage);
  }

  return result;
}

/// @returns Properties of a buffer for an error message
auto describe(const VkBufferCreateInfo& info) -> dakt::string {
  return str::format("\n  size:    ",
                     info.size,
                     "\n  usage:   ",
                     dakt::hex,
                     info.usage,
                     "\n  flags:   ",
                     info.flags);
}

/// @returns Properties of an image for an error message
auto describe(const VkImageCreateInfo& info) -> dakt::string {
  return str::format("\n  type:    ",
                     info.imageType,
                     "\n  format:  ",
                     info.format,
                     "\n  extent:  ",
                     info.extent.width,
                     "x",
                     info.extent.height,
                     "x",
                     info.extent.depth,
                     "\n  layers:  ",
                     info.arrayLayers,
                     "\n  mips:    ",
                     info.mipLevels,
                     "\n  samples: ",
                     info.samples);
}

/// @returns The address range of mapped memory for a log message
auto describeMapping(const SwvkDeviceMemory& memory) -> dakt::string {
  const auto Address = dakt::bit_cast<uintptrt>(memory.mapPtr);
  return str::format("0x", dakt::hex, Address, " - 0x", Address + memory.size - 1U);
}

/// @brief Writes a descriptor to be copied into a descriptor heap
/// @param device The device
/// @param type Descriptor type
/// @param data Resource info of that type
/// @param descriptor Receives the descriptor data
auto writeHeapDescriptor(const SwvkDevice*           device,
                         VkDescriptorType            type,
                         VkResourceDescriptorDataEXT data,
                         SwvkDescriptor&             descriptor) -> VkResult {
  const auto& vkd = device->vkd();

  auto        info =
    vk::makeStruct<VkResourceDescriptorInfoEXT>(VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT);
  info.type                               = type;
  info.data                               = data;

  const VkHostAddressRangeEXT HostAddress = descriptor.getHostAddressRange();
  return vkd->vkWriteResourceDescriptorsEXT(vkd->device(), 1U, &info, &HostAddress);
}

/// @brief Writes a descriptor to be copied into a descriptor buffer
/// @param device The device
/// @param type Descriptor type
/// @param data Resource info of that type
/// @param descriptor Receives the descriptor data
void writeBufferDescriptor(const SwvkDevice*   device,
                           VkDescriptorType    type,
                           VkDescriptorDataEXT data,
                           SwvkDescriptor&     descriptor) {
  const auto& vkd = device->vkd();

  auto info = vk::makeStruct<VkDescriptorGetInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT);
  info.type = type;
  info.data = data;

  vkd->vkGetDescriptorEXT(vkd->device(),
                          &info,
                          device->getDescriptorProperties().getDescriptorTypeInfo(type).size,
                          descriptor.descriptor.data());
}

/// @brief Creates the descriptor of a formatted buffer view
/// @param device The device
/// @param buffer The buffer
/// @param address Address of the view
/// @param key View properties
/// @param offset Offset of the view in @p buffer
auto createTexelBufferDescriptor(const SwvkDevice*        device,
                                 VkBuffer                 buffer,
                                 VkDeviceAddress          address,
                                 const SwvkBufferViewKey& key,
                                 VkDeviceSize             offset) -> SwvkDescriptor {
  const VkDescriptorType Type = key.usage == VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT
                                  ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
                                  : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;

  SwvkDescriptor         descriptor;

  if (device->canUseDescriptorHeap()) {
    auto bufferInfo = vk::makeStruct<VkTexelBufferDescriptorInfoEXT>(
      VK_STRUCTURE_TYPE_TEXEL_BUFFER_DESCRIPTOR_INFO_EXT);
    bufferInfo.format               = key.format;
    bufferInfo.addressRange.address = address;
    bufferInfo.addressRange.size    = key.size;

    const VkResult Status           = writeHeapDescriptor(
      device, Type, dakt::bit_cast<VkResourceDescriptorDataEXT>(&bufferInfo), descriptor);

    if (Status != VK_SUCCESS) {
      throw SwvkError(str::format("Failed to write Vulkan buffer view descriptor: ", Status));
    }
  } else if (device->canUseDescriptorBuffer()) {
    auto bufferInfo =
      vk::makeStruct<VkDescriptorAddressInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT);
    bufferInfo.address = address;
    bufferInfo.range   = key.size;
    bufferInfo.format  = key.format;

    writeBufferDescriptor(
      device, Type, dakt::bit_cast<VkDescriptorDataEXT>(&bufferInfo), descriptor);
  } else {
    auto flags = vk::makeStruct<VkBufferUsageFlags2CreateInfo>(
      VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO);
    flags.usage = key.usage;

    auto info   = vk::makeStruct<VkBufferViewCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO);
    info.pNext  = &flags;
    info.buffer = buffer;
    info.format = key.format;
    info.offset = offset;
    info.range  = key.size;

    const auto&    vkd    = device->vkd();
    VkBufferView   View   = VK_NULL_HANDLE;
    const VkResult Status = vkd->vkCreateBufferView(vkd->device(), &info, nullptr, &View);

    if (Status != VK_SUCCESS) {
      throw SwvkError(str::format("Failed to create Vulkan buffer view: ",
                                  Status,
                                  "\n   usage:  0x",
                                  dakt::hex,
                                  key.usage,
                                  "\n   format: ",
                                  key.format,
                                  "\n   offset: ",
                                  dakt::dec,
                                  key.offset,
                                  "\n   size:   ",
                                  key.size));
    }

    descriptor.legacy = SwvkLegacyDescriptor(View);
  }

  return descriptor;
}

/// @brief Creates the descriptor of a raw buffer view
/// @param device The device
/// @param buffer The buffer
/// @param address Address of the view
/// @param key View properties
/// @param offset Offset of the view in @p buffer
auto createRawBufferDescriptor(const SwvkDevice*        device,
                               VkBuffer                 buffer,
                               VkDeviceAddress          address,
                               const SwvkBufferViewKey& key,
                               VkDeviceSize             offset) -> SwvkDescriptor {
  SwvkDescriptor descriptor;
  descriptor.legacy = SwvkLegacyDescriptor(
    VkDescriptorBufferInfo{.buffer = buffer, .offset = offset, .range = key.size});

  if (device->canUseDescriptorHeap()) {
    const VkDeviceAddressRangeEXT BufferRange = {.address = address, .size = key.size};

    const VkResult                Status =
      writeHeapDescriptor(device,
                          VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                          dakt::bit_cast<VkResourceDescriptorDataEXT>(&BufferRange),
                          descriptor);

    if (Status != VK_SUCCESS) {
      throw SwvkError(str::format("Failed to write Vulkan buffer descriptor: ", Status));
    }
  } else if (device->canUseDescriptorBuffer()) {
    auto bufferInfo =
      vk::makeStruct<VkDescriptorAddressInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT);
    bufferInfo.address = address;
    bufferInfo.range   = key.size;

    writeBufferDescriptor(device,
                          VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                          dakt::bit_cast<VkDescriptorDataEXT>(&bufferInfo),
                          descriptor);
  }

  return descriptor;
}

/// @returns The descriptor type that a view with the given usage is bound as
constexpr auto getImageDescriptorType(VkImageUsageFlags usage) noexcept -> VkDescriptorType {
  if ((usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0U) {
    return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  }

  if ((usage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) != 0U) {
    return VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
  }

  return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
}

/// @brief Creates the legacy view that render passes and legacy descriptors use
/// @param device The device
/// @param viewInfo View create info
/// @param required Whether to throw if the view cannot be created, rather than to log a warning
/// @returns The view, or a null handle
auto createLegacyImageView(const SwvkDevice*            device,
                           const VkImageViewCreateInfo& viewInfo,
                           bool                         required) -> VkImageView {
  const auto&    vkd    = device->vkd();
  VkImageView    View   = VK_NULL_HANDLE;
  const VkResult Status = vkd->vkCreateImageView(vkd->device(), &viewInfo, nullptr, &View);

  if (Status == VK_SUCCESS) {
    return View;
  }

  if (required) {
    throw SwvkError(str::format("Failed to create image view: ", Status));
  }

  Logger::warn(str::format("Failed to create legacy image view: ", Status));
  return VK_NULL_HANDLE;
}

/// @brief Creates an image view and its descriptor
/// @param device The device
/// @param image The image
/// @param key View properties
auto createImageDescriptor(const SwvkDevice* device, VkImage image, const SwvkImageViewKey& key)
  -> SwvkDescriptor {
  constexpr VkImageUsageFlags kRenderTargetUsage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  constexpr VkImageAspectFlags kDepthStencilAspects =
    VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
  constexpr VkImageUsageFlags kShaderResourceUsage =
    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;

  const bool bRenderTarget = (key.usage & kRenderTargetUsage) != 0U;
  const bool bBothAspects  = (key.aspects & kDepthStencilAspects) == kDepthStencilAspects;
  // Shaders can only read one aspect. An attachment with both that is part of a feedback loop has
  // the usage as well, but never a descriptor.
  const bool bShaderResource =
    (key.usage & kShaderResourceUsage) != 0U && (!bRenderTarget || !bBothAspects);
  const VkDescriptorType Type = getImageDescriptorType(key.usage);

  auto                   usage =
    vk::makeStruct<VkImageViewUsageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO);
  usage.usage    = key.usage;

  auto viewInfo  = vk::makeStruct<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
  viewInfo.pNext = &usage;
  viewInfo.image = image;
  viewInfo.viewType         = key.viewType;
  viewInfo.format           = key.format;
  viewInfo.components       = key.unpackSwizzle();
  viewInfo.subresourceRange = {
   .aspectMask     = key.aspects,
   .baseMipLevel   = key.mipIndex,
   .levelCount     = key.mipCount,
   .baseArrayLayer = key.layerIndex,
   .layerCount     = key.layerCount,
  };

  SwvkDescriptor        descriptor;
  VkDescriptorImageInfo legacyInfo = {};

  if (bRenderTarget || !device->canUseDescriptorHeap() || device->hasCudaInterop()) {
    // Not fatal on descriptor heap path
    legacyInfo.imageLayout = key.layout;
    legacyInfo.imageView =
      createLegacyImageView(device, viewInfo, bRenderTarget || !device->canUseDescriptorHeap());
    descriptor.legacy = SwvkLegacyDescriptor(legacyInfo);
  }

  if (!bShaderResource) {
    return descriptor;
  }

  if (device->canUseDescriptorHeap()) {
    auto imageInfo =
      vk::makeStruct<VkImageDescriptorInfoEXT>(VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT);
    imageInfo.pView       = &viewInfo;
    imageInfo.layout      = key.layout;

    const VkResult Status = writeHeapDescriptor(
      device, Type, dakt::bit_cast<VkResourceDescriptorDataEXT>(&imageInfo), descriptor);

    if (Status != VK_SUCCESS) {
      throw SwvkError(str::format("Failed to write Vulkan image view descriptor: ", Status));
    }
  } else if (device->canUseDescriptorBuffer()) {
    writeBufferDescriptor(
      device, Type, dakt::bit_cast<VkDescriptorDataEXT>(&legacyInfo), descriptor);
  }

  return descriptor;
}

} // namespace

SwvkResourceBufferViewMap::SwvkResourceBufferViewMap(SwvkMemoryAllocator* allocator,
                                                     VkBuffer             buffer,
                                                     VkDeviceAddress      va)
    : m_device(allocator->device())
    , m_buffer(buffer)
    , m_va(va) {
}

SwvkResourceBufferViewMap::~SwvkResourceBufferViewMap() {
  const auto& vkd = m_device->vkd();

  for (const auto& [Key, Descriptor] : m_views) {
    if (Key.format != VK_FORMAT_UNDEFINED) {
      vkd->vkDestroyBufferView(vkd->device(), Descriptor.legacy.bufferView(), nullptr);
    }
  }
}

auto SwvkResourceBufferViewMap::createBufferView(const SwvkBufferViewKey& key,
                                                 VkDeviceSize baseOffset) -> const SwvkDescriptor* {
  const dakt::scoped_lock Lock(m_mutex);

  if (const auto Entry = m_views.find(key); Entry != m_views.end()) {
    return &Entry->second;
  }

  // Only add the view once it exists, so that a failure is not remembered as a null view
  const VkDeviceAddress Address = m_va + key.offset;
  const VkDeviceSize    Offset  = key.offset + baseOffset;

  const SwvkDescriptor  Descriptor =
    key.format != VK_FORMAT_UNDEFINED
      ? createTexelBufferDescriptor(m_device, m_buffer, Address, key, Offset)
      : createRawBufferDescriptor(m_device, m_buffer, Address, key, Offset);

  return &m_views.emplace(key, Descriptor).first->second;
}

SwvkResourceImageViewMap::SwvkResourceImageViewMap(SwvkMemoryAllocator* allocator, VkImage image)
    : m_device(allocator->device())
    , m_image(image) {
}

SwvkResourceImageViewMap::~SwvkResourceImageViewMap() {
  const auto& vkd = m_device->vkd();

  for (const auto& [Key, Descriptor] : m_views) {
    vkd->vkDestroyImageView(vkd->device(), Descriptor.legacy.image().imageView, nullptr);
  }
}

auto SwvkResourceImageViewMap::createImageView(const SwvkImageViewKey& key)
  -> const SwvkDescriptor* {
  const dakt::scoped_lock Lock(m_mutex);

  if (const auto Entry = m_views.find(key); Entry != m_views.end()) {
    return &Entry->second;
  }

  return &m_views.emplace(key, createImageDescriptor(m_device, m_image, key)).first->second;
}

/// @brief Describes a block of memory for the frame diagnostics
static auto describeMemory(const SwvkMemoryType& type, bool isDedicated) noexcept -> dakt::string {
  try {
    return dakt::format("{} memory, type {}{}",
                        (type.properties.propertyFlags & kDeviceLocal) != 0U ? "video" : "system",
                        type.index,
                        isDedicated ? ", for one resource" : "");
  } catch (...) {
    // Destructors free memory as well, and nothing may be thrown there
    dakt::terminate();
  }
}

SwvkMemoryType::SwvkMemoryType() noexcept = default;

SwvkMemoryType::~SwvkMemoryType()         = default;

SwvkResourceAllocation::~SwvkResourceAllocation() {
  destroyObjects();
}

void SwvkResourceAllocation::destroyObjects() noexcept {
  const auto& vkd = m_allocator->device()->vkd();

  // Views have to go before the resource they were created from
  m_buffer_views.reset();
  m_image_views.reset();

  if (m_buffer != VK_NULL_HANDLE && m_flags.test(SwvkAllocationFlag::kOwnsBuffer)) [[unlikely]] {
    vkd->vkDestroyBuffer(vkd->device(), m_buffer, nullptr);
  }

  if (m_image != VK_NULL_HANDLE && m_flags.test(SwvkAllocationFlag::kOwnsImage)) {
    vkd->vkDestroyImage(vkd->device(), m_image, nullptr);
  }

  if (m_memory != VK_NULL_HANDLE && m_flags.test(SwvkAllocationFlag::kOwnsMemory)) [[unlikely]] {
    vkd->vkFreeMemory(vkd->device(), m_memory, nullptr);
  }

  m_buffer = VK_NULL_HANDLE;
  m_image  = VK_NULL_HANDLE;
  m_memory = VK_NULL_HANDLE;
}

void SwvkResourceAllocation::bindPendingImage() noexcept {
  try {
    const dakt::scoped_lock Lock(m_allocator->m_bind_mutex);

    // Another thread may have been faster
    if (!m_is_bind_pending.load(dakt::memory_order_relaxed)) {
      return;
    }

    const VkResult Status = m_allocator->bindImageMemory(*this);
    m_is_bind_pending.store(false, dakt::memory_order_release);

    if (Status != VK_SUCCESS) {
      Logger::error(str::format("Failed to bind image memory: ", Status));
    }
  } catch (...) {
    // Only locking the mutex and writing to the log can throw
    dakt::terminate();
  }
}

auto SwvkResourceAllocation::createBufferView(const SwvkBufferViewKey& key)
  -> const SwvkDescriptor* {
  if (m_buffer_views == nullptr) [[unlikely]] {
    m_buffer_views =
      dakt::make_unique<SwvkResourceBufferViewMap>(m_allocator, m_buffer, m_buffer_address);
  }

  return m_buffer_views->createBufferView(key, m_buffer_offset);
}

auto SwvkResourceAllocation::createImageView(const SwvkImageViewKey& key) -> const SwvkDescriptor* {
  bindImage();

  if (m_image_views == nullptr) [[unlikely]] {
    m_image_views = dakt::make_unique<SwvkResourceImageViewMap>(m_allocator, m_image);
  }

  return m_image_views->createImageView(key);
}

auto SwvkLocalAllocationCache::allocateFromCache(VkDeviceSize size) noexcept
  -> SwvkResourceAllocation* {
  SwvkResourceAllocation*& head        = m_pools[computePoolIndex(size)];
  SwvkResourceAllocation*  pAllocation = head;

  if (pAllocation == nullptr) {
    return nullptr;
  }

  head = dakt::exchange(pAllocation->m_next_cached, nullptr);
  return pAllocation;
}

auto SwvkLocalAllocationCache::assignCache(VkDeviceSize            size,
                                           SwvkResourceAllocation* allocation) noexcept
  -> SwvkResourceAllocation* {
  return dakt::exchange(m_pools[computePoolIndex(size)], allocation);
}

void SwvkLocalAllocationCache::freeCache() noexcept {
  if (m_allocator == nullptr) {
    return;
  }

  try {
    m_allocator->freeLocalCache(this);
  } catch (...) {
    dakt::terminate();
  }
}

SwvkSharedAllocationCache::SwvkSharedAllocationCache(SwvkMemoryAllocator* allocator) noexcept {
  m_free.allocator = allocator;

  for (uint32t i = 0U; i < kPoolCount; i++) {
    const VkDeviceSize Size = SwvkLocalAllocationCache::computeAllocationSize(i);
    m_free.lists[i].capacity =
      static_cast<uint16t>(SwvkLocalAllocationCache::computePreferredAllocationCount(Size));
  }

  // Initialize unallocated list of lists
  for (uint32t i = 0U; i < kPoolSize - 1U; i++) {
    m_pool.lists[i].next = static_cast<int32t>(i + 1U);
  }

  m_pool.nextList = 0;
}

SwvkSharedAllocationCache::~SwvkSharedAllocationCache() {
  try {
    for (const FreeList& freeList : m_free.lists) {
      m_free.allocator->freeCachedAllocations(freeList.head);
    }

    for (const List& list : m_pool.lists) {
      m_free.allocator->freeCachedAllocations(list.head);
    }
  } catch (...) {
    dakt::terminate();
  }
}

auto SwvkSharedAllocationCache::getAllocationList(VkDeviceSize allocationSize)
  -> SwvkResourceAllocation* {
  const uint32t PoolIndex = SwvkLocalAllocationCache::computePoolIndex(allocationSize);

  // If there's a list ready for us, take the whole thing
  const dakt::scoped_lock Lock(m_pool.mutex);
  m_pool.numRequests     += 1U;

  Pool&        pool       = m_pool.pools[PoolIndex];
  const int32t ListIndex  = pool.listIndex;

  if (ListIndex < 0) {
    m_pool.numMisses += 1U;
    return nullptr;
  }

  pool.listCount -= 1U;

  if (pool.listCount == 0U) {
    pool.drainTime = HighResolutionClock::now();
  }

  // Extract allocations and mark list as free
  List&                   list         = m_pool.lists[static_cast<usize>(ListIndex)];
  SwvkResourceAllocation* pAllocation  = dakt::exchange(list.head, nullptr);

  pool.listIndex                       = dakt::exchange(list.next, m_pool.nextList);
  m_pool.nextList                      = ListIndex;

  m_pool.cacheSize                    -= kPoolCapacityInBytes;
  return pAllocation;
}

auto SwvkSharedAllocationCache::freeAllocation(SwvkResourceAllocation* allocation)
  -> SwvkResourceAllocation* {
  const uint32t PoolIndex = SwvkLocalAllocationCache::computePoolIndex(allocation->m_size);

  {
    const dakt::scoped_lock Lock(m_free.mutex);
    FreeList&               list  = m_free.lists[PoolIndex];

    allocation->m_next_cached     = list.head;
    list.head                     = allocation;
    list.size                    += 1U;

    if (list.size < list.capacity) {
      return nullptr;
    }

    // Free list is full, try to add it to the list array so that subsequent allocations can use
    // it.
    list.head = nullptr;
    list.size = 0U;
  }

  // Add free list to the pool if possible.
  const dakt::scoped_lock Lock(m_pool.mutex);
  Pool&                   pool = m_pool.pools[PoolIndex];

  if (m_pool.nextList < 0) [[unlikely]] {
    // Cache is currently full, see if we can steal a list from the largest pool. This
    // automatically balances pool sizes under cache pressure.
    Pool& largestPool = *dakt::ranges::max_element(m_pool.pools, {}, &Pool::listCount);

    // If the current pool is already (one of) the largest, give up and free the entire list to
    // avoid pools playing ping-pong.
    if (largestPool.listCount == pool.listCount) {
      return allocation;
    }

    // Move first list of largest pool to current pool and free any allocations associated with
    // it.
    const int32t            ListIndex  = largestPool.listIndex;
    List&                   list       = m_pool.lists[static_cast<usize>(ListIndex)];

    SwvkResourceAllocation* pResult    = dakt::exchange(list.head, allocation);
    largestPool.listIndex              = dakt::exchange(list.next, pool.listIndex);
    largestPool.listCount             -= 1U;

    pool.listIndex                     = ListIndex;
    pool.listCount                    += 1U;
    return pResult;
  }

  // Otherwise, allocate a fresh list and assign it to the pool
  const int32t ListIndex  = m_pool.nextList;
  List&        list       = m_pool.lists[static_cast<usize>(ListIndex)];

  list.head               = allocation;
  m_pool.nextList         = dakt::exchange(list.next, pool.listIndex);

  pool.listIndex          = ListIndex;
  pool.listCount         += 1U;

  m_pool.cacheSize       += kPoolCapacityInBytes;
  m_pool.maxCacheSize     = dakt::max(m_pool.maxCacheSize, m_pool.cacheSize);
  return nullptr;
}

auto SwvkSharedAllocationCache::getStats() -> SwvkSharedAllocationCacheStats {
  const dakt::scoped_lock Lock(m_pool.mutex);

  return {
   .requestCount = dakt::exchange(m_pool.numRequests, 0U),
   .missCount    = dakt::exchange(m_pool.numMisses, 0U),
   .size         = dakt::exchange(m_pool.maxCacheSize, 0U),
  };
}

void SwvkSharedAllocationCache::cleanupUnusedFromLockedAllocator(
  HighResolutionClock::time_point time) {
  const dakt::scoped_lock Lock(m_pool.mutex);

  for (Pool& pool : m_pool.pools) {
    const int32t ListIndex = pool.listIndex;

    if (ListIndex < 0 || time - pool.drainTime < kCacheDrainTime) {
      continue;
    }

    List& list = m_pool.lists[static_cast<usize>(ListIndex)];
    m_free.allocator->freeCachedAllocationsLocked(dakt::exchange(list.head, nullptr));

    pool.listIndex    = dakt::exchange(list.next, m_pool.nextList);
    pool.listCount   -= 1U;
    pool.drainTime    = time;

    m_pool.nextList   = ListIndex;
    m_pool.cacheSize -= kPoolCapacityInBytes;
  }
}

SwvkRelocationList::SwvkRelocationList()  = default;

SwvkRelocationList::~SwvkRelocationList() = default;

auto SwvkRelocationList::poll(uint32t count, VkDeviceSize size)
  -> dakt::vector<SwvkRelocationEntry> {
  // Evictions count for more than their size, see below
  constexpr VkDeviceSize            kEvictionWeight = 16U;

  const dakt::scoped_lock           Lock(m_mutex);

  dakt::vector<SwvkRelocationEntry> result;
  const usize                       Count = dakt::min(usize{count}, m_entries.size());
  result.reserve(Count);

  VkDeviceSize totalSize = 0U;

  for (usize i = 0U; i < Count; i++) {
    // Keep traversing keys in ascending order and only reset once we've reached the end. This
    // helps avoid starving higher-ordered requests.
    auto iter = m_entries.upper_bound(m_last_key);

    if (iter == m_entries.end()) {
      iter = m_entries.begin();
    }

    if (totalSize != 0U && totalSize + iter->first.size > size) {
      break;
    }

    // Remove resource look-up entry
    m_resources.erase(iter->second.resource);

    // Reduce number of resource evictions performed per request by overestimating the amount of
    // memory moved. May reduce stutter in high-ish frame rate scenarios.
    totalSize += iter->second.mode.test(SwvkAllocationMode::kNoDeviceMemory)
                   ? iter->first.size * kEvictionWeight
                   : iter->first.size;

    result.push_back(dakt::move(iter->second));
    m_last_key = iter->first;

    m_entries.erase(iter);
  }

  return result;
}

auto SwvkRelocationList::addResource(Rc<SwvkPagedResource>&&       resource,
                                     const SwvkResourceAllocation* allocation,
                                     SwvkAllocationModes           mode,
                                     bool                          changesResidency) -> bool {
  const SwvkResourceMemoryInfo Key = allocation != nullptr
                                       ? allocation->getMemoryInfo()
                                       : SwvkResourceMemoryInfo{.offset = resource->cookie()};

  const dakt::scoped_lock      Lock(m_mutex);

  // Check if we already have an entry for the given resource, and decide which one to honor based
  // on the allocation mode. We must avoid processing the same resource twice, both because
  // relocation doesn't synchronize and because it would waste memory.
  const auto [ResourceEntry, Inserted] = m_resources.emplace(resource, Key);

  if (!Inserted) {
    if (const auto OldEntry = m_entries.find(ResourceEntry->second); OldEntry != m_entries.end()) {
      // Prioritize eviction or residency over plain defragmentation to ensure that
      // defragmentation doesn't cause starvation. Otherwise, prioritize the more recent request.
      if (OldEntry->second.mode.raw()
          != mode.raw()
          && OldEntry->second.changesResidency
          && !changesResidency) {
        return false;
      }

      m_entries.erase(OldEntry);
    }

    ResourceEntry->second = Key;
  }

  m_entries.try_emplace(Key,
                        SwvkRelocationEntry{
                         .resource         = dakt::move(resource),
                         .mode             = mode,
                         .changesResidency = changesResidency,
                        });
  return true;
}

void SwvkRelocationList::clear() {
  const dakt::scoped_lock Lock(m_mutex);
  m_resources.clear();
  m_entries.clear();
}

SwvkMemoryAllocator::SwvkMemoryAllocator(SwvkDevice* device)
    : m_device(device)
    , m_sharing_mode_info(device->getSharingMode()) {
  const VkPhysicalDeviceMemoryProperties& memInfo = device->adapter()->memoryProperties();
  const dakt::span                        Heaps(memInfo.memoryHeaps);
  const dakt::span                        Types(memInfo.memoryTypes);

  m_mem_type_count = memInfo.memoryTypeCount;
  m_mem_heap_count = memInfo.memoryHeapCount;

  for (uint32t i = 0U; i < m_mem_heap_count; i++) {
    m_mem_heaps[i] = {
     .index         = i,
     .memoryTypes   = 0U,
     .memoryBudget  = Heaps[i].size,
     .properties    = Heaps[i],
     .enforceBudget = !device->isUnifiedMemoryArchitecture()
                      && device->properties().core.properties.deviceType
                      == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
    };
  }

  for (uint32t i = 0U; i < m_mem_type_count; i++) {
    SwvkMemoryType& type          = m_mem_types[i];

    type.index                    = i;
    type.properties               = Types[i];
    type.heap                     = &m_mem_heaps[type.properties.heapIndex];
    type.heap->memoryTypes       |= 1U << i;

    type.devicePool.maxChunkSize  = determineMaxChunkSize(type, false);
    type.mappedPool.maxChunkSize  = determineMaxChunkSize(type, true);

    // Uncached system memory is going to be used for large temporary allocations during resource
    // creation. Account for that by always using full-sized chunks.
    if ((type.properties.propertyFlags & (kHostVisible | kDeviceLocal | kHostCached))
        == kHostVisible) {
      type.mappedPool.nextChunkSize = type.mappedPool.maxChunkSize;
    }
  }

  determineMemoryTypesWithPropertyFlags();
  determineBufferUsageFlagsPerMemoryType();
  updateMemoryHeapBudgets();
}

SwvkMemoryAllocator::~SwvkMemoryAllocator() {
  try {
    freeParkedAllocations();

    // Free all resources that are still queued up for relocation before destroying any allocator
    // structures
    m_relocations.clear();

    // Destroy shared caches so that any allocations that are still alive get returned to the
    // device
    for (SwvkMemoryType& type : m_mem_types) {
      type.sharedCache.reset();
    }

    // Now that no allocations are alive, we can free chunks
    for (uint32t i = 0U; i < m_mem_heap_count; i++) {
      freeEmptyChunksInHeap(m_mem_heaps[i], kFreeEverything, HighResolutionClock::time_point());
    }
  } catch (...) {
    dakt::terminate();
  }

  // Ensure adapter allocation statistics are consistent when the device is being destroyed
  for (uint32t i = 0U; i < m_mem_heap_count; i++) {
    const SwvkMemoryStats& stats = m_timed.adapterHeapStats[i];

    m_device->notifyMemoryStats(
      i, -static_cast<int64t>(stats.memoryAllocated), -static_cast<int64t>(stats.memoryUsed));
  }
}

auto SwvkMemoryAllocator::allocateMemory(const VkMemoryRequirements& requirements,
                                         const SwvkAllocationInfo&   allocationInfo)
  -> Rc<SwvkResourceAllocation> {
  const dakt::scoped_lock Lock(m_mutex);

  // If we're allocating device-local memory, only consider memory types from the first reported
  // heap. This way, we avoid falling back to HVV on systems without resizeable BAR by accident.
  uint32t memoryTypeMask =
    requirements.memoryTypeBits & getMemoryTypeMask(allocationInfo.properties);

  if (memoryTypeMask != 0U && (allocationInfo.properties & kDeviceLocal) != 0U) {
    memoryTypeMask &= m_mem_types[bit::tzCnt(memoryTypeMask)].heap->memoryTypes;
  }

  bool isFallback = false;

  for (const uint32t TypeIndex : bit::BitMask(memoryTypeMask)) {
    SwvkResourceAllocation* pAllocation =
      allocateFromType(m_mem_types[TypeIndex], requirements, allocationInfo);

    if (pAllocation != nullptr) [[likely]] {
      if (isFallback) {
        pAllocation->m_flags.set(SwvkAllocationFlag::kFallback);
      }

      return Rc<SwvkResourceAllocation>(pAllocation);
    }

    // If we're not allowed to allocate additional device memory, just look for free space in all
    // of the types
    if (allocationInfo.mode.test(SwvkAllocationMode::kNoAllocation)) {
      continue;
    }

    // Only probe another memory type as a fallback. This is e.g. relevant on Intel where we have
    // two device-local memory types for different kinds of resources and one is compressed.
    if (allocationInfo.mode.test(SwvkAllocationMode::kNoFallback)) {
      break;
    }

    isFallback = true;
  }

  return nullptr;
}

auto SwvkMemoryAllocator::allocateFromType(SwvkMemoryType&             type,
                                           const VkMemoryRequirements& requirements,
                                           const SwvkAllocationInfo&   allocationInfo)
  -> SwvkResourceAllocation* {
  // Ensure the allocation size is also aligned
  const VkDeviceSize Size = align(requirements.size, requirements.alignment);

  // Use correct memory pool depending on property flags. This way we avoid wasting address space
  // on fallback allocations, or on UMA devices that only expose one memory type.
  SwvkMemoryPool& pool =
    (allocationInfo.properties & kHostVisible) != 0U ? type.mappedPool : type.devicePool;

  // Always try to suballocate first, even if the allocation is very large. We will decide what to
  // do if this fails.
  int64t address = pool.alloc(Size, requirements.alignment);

  if (address >= 0) [[likely]] {
    return createAllocation(type, pool, static_cast<VkDeviceSize>(address), Size, allocationInfo);
  }

  // If we're not allowed to allocate additional device memory, move on. Also do not try to revive
  // any chunks marked for defragmentation since that would defeat the purpose.
  if (allocationInfo.mode.test(SwvkAllocationMode::kNoAllocation)) {
    return nullptr;
  }

  // Otherwise, if there are any chunks marked for defragmentation, stop that process and use any
  // available memory for new allocations.
  if (pool.pageAllocator.reviveChunks() != 0U) {
    address = pool.alloc(Size, requirements.alignment);

    if (address >= 0) {
      return createAllocation(type, pool, static_cast<VkDeviceSize>(address), Size, allocationInfo);
    }
  }

  // If the allocation is very large, use a dedicated allocation instead of creating a new chunk.
  // This way we avoid excessive fragmentation, especially when a multiple such resources are
  // created at once.
  const ChunkLimits Limits = getChunkLimits(type, pool, Size, allocationInfo.properties);

  if (Size * Limits.minResources > Limits.maxSize) {
    SwvkDeviceMemory memory = allocateDeviceMemory(type, requirements.size, nullptr);

    if (memory.memory == VK_NULL_HANDLE) {
      return nullptr;
    }

    mapDeviceMemory(memory, allocationInfo.properties);
    return createAllocation(type, memory, allocationInfo);
  }

  // Try to allocate a new chunk that is large enough to hold multiple resources of the type we're
  // trying to allocate.
  VkDeviceSize desiredSize = pool.nextChunkSize;

  while (desiredSize < Size * Limits.minResources) {
    desiredSize *= 2U;
  }

  if (!allocateChunkInPool(type, pool, allocationInfo.properties, Size, desiredSize)) {
    return nullptr;
  }

  address = pool.alloc(Size, requirements.alignment);
  return createAllocation(type, pool, static_cast<VkDeviceSize>(address), Size, allocationInfo);
}

auto SwvkMemoryAllocator::getChunkLimits(const SwvkMemoryType& type,
                                         const SwvkMemoryPool& pool,
                                         VkDeviceSize          size,
                                         VkMemoryPropertyFlags properties) -> ChunkLimits {
  if ((properties & kHostVisible) == 0U) {
    return {.maxSize = pool.maxChunkSize, .minResources = 4U};
  }

  if ((properties & kDeviceLocal) == 0U) {
    // System memory allocations tend to be more volatile, just be lenient here and allow a single
    // resource to fill an entire chunk. We will generally keep multiple chunks of these types
    // around anyway.
    return {.maxSize = pool.maxChunkSize, .minResources = 1U};
  }

  // For HVV allocations, it may be beneficial to ignore the chunk size limit if the resource is
  // large. HVV is usually slow to allocate from and may be very limited in size, so we should
  // avoid dedicated allocations as well as fragmentation as much as possible.
  const VkDeviceSize MaxSize =
    dakt::max(dakt::min(SwvkPageAllocator::kMaxChunkSize,
                        type.heap->properties.size / kMinAllocationsPerHeap),
              pool.maxChunkSize);

  // Unlike on system memory heaps, we want to try and fit in multiple allocations into one chunk
  // because these tend to get discarded often.
  return {
   .maxSize      = MaxSize,
   .minResources = dakt::clamp(static_cast<uint32t>(MaxSize / size), 1U, 3U),
  };
}

auto SwvkMemoryAllocator::allocateDedicatedMemory(const VkMemoryRequirements& requirements,
                                                  const SwvkAllocationInfo&   allocationInfo,
                                                  const void* next) -> Rc<SwvkResourceAllocation> {
  const dakt::scoped_lock Lock(m_mutex);

  bool                    isFallback = false;

  for (const uint32t TypeIndex :
       bit::BitMask(requirements.memoryTypeBits & getMemoryTypeMask(allocationInfo.properties))) {
    SwvkMemoryType&  type   = m_mem_types[TypeIndex];
    SwvkDeviceMemory memory = allocateDeviceMemory(type, requirements.size, next);

    if (memory.memory != VK_NULL_HANDLE) [[likely]] {
      mapDeviceMemory(memory, allocationInfo.properties);

      SwvkResourceAllocation* pAllocation = createAllocation(type, memory, allocationInfo);

      if (isFallback) {
        pAllocation->m_flags.set(SwvkAllocationFlag::kFallback);
      }

      return Rc<SwvkResourceAllocation>(pAllocation);
    }

    if (allocationInfo.mode.test(SwvkAllocationMode::kNoFallback)) {
      break;
    }

    isFallback = true;
  }

  return nullptr;
}

auto SwvkMemoryAllocator::createBufferResource(const VkBufferCreateInfo& createInfo,
                                               const SwvkAllocationInfo& allocationInfo,
                                               SwvkLocalAllocationCache* allocationCache)
  -> Rc<SwvkResourceAllocation> {
  if ((createInfo.flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT) != 0U) {
    throw SwvkError(str::format("Failed to create buffer: Sparse binding is not supported",
                                describe(createInfo)));
  }

  const SwvkAllocationInfo   AllocationInfo = withKind(allocationInfo, createInfo.usage);
  Rc<SwvkResourceAllocation> allocation;

  if (createInfo.flags == 0U) [[likely]] {
    VkMemoryRequirements memoryRequirements = {
     .size           = createInfo.size,
     .alignment      = kGlobalBufferAlignment,
     .memoryTypeBits = m_global_buffer_memory_types,
    };

    if ((createInfo.usage & ~m_global_buffer_usage_flags) != 0U) [[unlikely]] {
      memoryRequirements.memoryTypeBits = findGlobalBufferMemoryTypeMask(createInfo.usage);
    }

    if (AllocationInfo.mode.test(SwvkAllocationMode::kNoDeviceMemory)) [[unlikely]] {
      memoryRequirements.memoryTypeBits &= ~getMemoryTypeMask(kDeviceLocal);
    }

    if (memoryRequirements.memoryTypeBits != 0U) [[likely]] {
      allocation =
        allocateFromCache(allocationCache, memoryRequirements, AllocationInfo.properties);

      if (allocation != nullptr) {
        return allocation;
      }

      // If there is at least one memory type that supports the required buffer usage flags and
      // requested memory properties, suballocate from a global buffer.
      allocation = allocateGlobalBuffer(memoryRequirements, createInfo, AllocationInfo);

      // If we can't get an allocation for a global buffer, there's no real point in retrying with
      // a dedicated buffer since the result will most likely be the same.
      if (allocation == nullptr || allocation->m_buffer != VK_NULL_HANDLE) {
        return allocation;
      }

      // If we end up here with an allocation but no buffer, something is weird, but we can keep
      // the allocation around for now.
      Logger::error(str::format(
        "Got allocation from memory type ", allocation->m_type->index, " without global buffer"));
    }
  }

  // If we can't suballocate from an existing global buffer for any reason, create a dedicated
  // buffer resource.
  return createDedicatedBuffer(createInfo, AllocationInfo, dakt::move(allocation));
}

auto SwvkMemoryAllocator::allocateFromCache(SwvkLocalAllocationCache*   cache,
                                            const VkMemoryRequirements& requirements,
                                            VkMemoryPropertyFlags       properties)
  -> Rc<SwvkResourceAllocation> {
  // If the given allocation cache supports the memory types and usage flags that we need, try to
  // use it to service this allocation. Only use the allocation cache for mappable allocations
  // since those are expected to happen frequently.
  if (cache
      == nullptr
      || requirements.size
      > SwvkLocalAllocationCache::kMaxSize
      || cache->m_memory_types
      == 0U
      || (cache->m_memory_types & ~requirements.memoryTypeBits)
      != 0U
      || (properties & kHostVisible)
      == 0U) {
    return nullptr;
  }

  SwvkResourceAllocation* pAllocation = cache->allocateFromCache(requirements.size);

  // If the cache is currently empty for the required allocation size, make sure it's not. This
  // will also initialize the shared caches for any relevant memory pools as necessary.
  if (pAllocation == nullptr && refillAllocationCache(cache, requirements)) {
    pAllocation = cache->allocateFromCache(requirements.size);
  }

  return Rc<SwvkResourceAllocation>(pAllocation);
}

auto SwvkMemoryAllocator::allocateGlobalBuffer(const VkMemoryRequirements& requirements,
                                               const VkBufferCreateInfo&   createInfo,
                                               const SwvkAllocationInfo&   allocationInfo)
  -> Rc<SwvkResourceAllocation> {
  Rc<SwvkResourceAllocation> allocation = allocateMemory(requirements, allocationInfo);

  if (allocation == nullptr && canFallBack(allocationInfo)) {
    allocation = allocateMemory(requirements, makeFallbackInfo(allocationInfo));

    if (allocation != nullptr) {
      allocation->m_flags.set(SwvkAllocationFlag::kFallback);
    }
  }

  if (allocation == nullptr && allocationInfo.mode.isClear()) {
    logMemoryError(requirements);
    logResourceInfo(createInfo);
    logMemoryStats();
  }

  return allocation;
}

auto SwvkMemoryAllocator::createDedicatedBuffer(const VkBufferCreateInfo&  createInfo,
                                                const SwvkAllocationInfo&  allocationInfo,
                                                Rc<SwvkResourceAllocation> allocation)
  -> Rc<SwvkResourceAllocation> {
  const auto& vkd    = m_device->vkd();

  VkBuffer    Buffer = VK_NULL_HANDLE;
  VkResult    status = vkd->vkCreateBuffer(vkd->device(), &createInfo, nullptr, &Buffer);

  if (status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to create buffer: ", status, describe(createInfo)));
  }

  auto requirementInfo = vk::makeStruct<VkBufferMemoryRequirementsInfo2>(
    VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2);
  requirementInfo.buffer = Buffer;

  auto requirements =
    vk::makeStruct<VkMemoryRequirements2>(VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2);
  vkd->vkGetBufferMemoryRequirements2(vkd->device(), &requirementInfo, &requirements);

  VkMemoryRequirements& memoryRequirements = requirements.memoryRequirements;

  if (allocationInfo.mode.test(SwvkAllocationMode::kNoDeviceMemory)) [[unlikely]] {
    memoryRequirements.memoryTypeBits &= ~getMemoryTypeMask(kDeviceLocal);
  }

  // When allocating memory for a descriptor heap, use a dedicated allocation. We can expect these
  // to be long-lived and mapped, and potentially use a dedicated memory type that may have
  // unexpected size restrictions. Also make sure not to ever relocate these buffers since they
  // require a stable GPU address.
  if ((createInfo.usage & (kDescriptorBufferUsage | kDescriptorHeapUsage)) != 0U) {
    auto dedicatedInfo = vk::makeStruct<VkMemoryDedicatedAllocateInfo>(
      VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO);
    dedicatedInfo.buffer = Buffer;

    allocation = allocateDedicatedMemory(memoryRequirements, allocationInfo, &dedicatedInfo);

    if (allocation != nullptr) {
      allocation->m_flags.clr(SwvkAllocationFlag::kCanMove);
    }
  }

  // If we have an existing global allocation from earlier, make sure it is suitable
  if (allocation == nullptr || !isSuitable(*allocation, memoryRequirements)) {
    allocation = allocateMemory(memoryRequirements, allocationInfo);
  }

  if (allocation == nullptr && canFallBack(allocationInfo)) {
    allocation = allocateMemory(memoryRequirements, makeFallbackInfo(allocationInfo));

    if (allocation != nullptr) {
      allocation->m_flags.set(SwvkAllocationFlag::kFallback);
    }
  }

  if (allocation == nullptr) {
    if (allocationInfo.mode.isClear()) {
      logMemoryError(memoryRequirements);
      logResourceInfo(createInfo);
      logMemoryStats();
    }

    vkd->vkDestroyBuffer(vkd->device(), Buffer, nullptr);
    return nullptr;
  }

  adoptBuffer(*allocation, Buffer);

  status = vkd->vkBindBufferMemory(
    vkd->device(), Buffer, allocation->m_memory, chunkOffsetOf(allocation->m_address));

  if (status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to bind buffer memory: ", status, describe(createInfo)));
  }

  // Query device address after binding memory, or the address would be invalid
  if ((createInfo.usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0U) {
    allocation->m_buffer_address = getBufferDeviceAddress(Buffer);
  }

  return allocation;
}

auto SwvkMemoryAllocator::isSuitable(const SwvkResourceAllocation& allocation,
                                     const VkMemoryRequirements&   requirements) noexcept -> bool {
  return (requirements.memoryTypeBits & (1U << allocation.m_type->index))
         != 0U
         && allocation.m_size
         >= requirements.size
         && (allocation.m_address & (requirements.alignment - 1U))
         == 0U;
}

void SwvkMemoryAllocator::adoptBuffer(SwvkResourceAllocation& allocation, VkBuffer buffer) const {
  // A dedicated allocation can come with a global buffer of its own, which this one replaces
  if (allocation.m_buffer
      != VK_NULL_HANDLE
      && allocation.m_flags.test(SwvkAllocationFlag::kOwnsBuffer)) {
    const auto& vkd = m_device->vkd();
    vkd->vkDestroyBuffer(vkd->device(), allocation.m_buffer, nullptr);
  }

  // Transfer ownership of the Vulkan buffer to the allocation and set up all remaining
  // properties.
  allocation.m_flags.set(SwvkAllocationFlag::kOwnsBuffer);
  allocation.m_buffer         = buffer;
  allocation.m_buffer_offset  = 0U;
  allocation.m_buffer_address = 0U;
}

auto SwvkMemoryAllocator::createImageResource(const VkImageCreateInfo&  createInfo,
                                              const SwvkAllocationInfo& allocationInfo,
                                              const void* next) -> Rc<SwvkResourceAllocation> {
  const SwvkAllocationInfo AllocationInfo = withKind(allocationInfo, createInfo);

  if ((createInfo.flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) != 0U) {
    throw SwvkError(
      str::format("Failed to create image: Sparse binding is not supported", describe(createInfo)));
  }

  const auto& vkd    = m_device->vkd();

  VkImage     Image  = VK_NULL_HANDLE;
  VkResult    status = vkd->vkCreateImage(vkd->device(), &createInfo, nullptr, &Image);

  if (status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to create image: ", status, describe(createInfo)));
  }

  // Check memory requirements, including whether or not we need a dedicated allocation
  auto dedicatedRequirements =
    vk::makeStruct<VkMemoryDedicatedRequirements>(VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS);

  auto requirementInfo = vk::makeStruct<VkImageMemoryRequirementsInfo2>(
    VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2);
  requirementInfo.image = Image;

  auto requirements =
    vk::makeStruct<VkMemoryRequirements2>(VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2);
  requirements.pNext = &dedicatedRequirements;
  vkd->vkGetImageMemoryRequirements2(vkd->device(), &requirementInfo, &requirements);

  VkMemoryRequirements& memoryRequirements = requirements.memoryRequirements;

  if (dedicatedRequirements.requiresDedicatedAllocation
      == VK_FALSE
      && AllocationInfo.mode.test(SwvkAllocationMode::kNoDedicated)) {
    dedicatedRequirements.prefersDedicatedAllocation = VK_FALSE;
  }

  // Force the resource to go into a system memory type if requested
  if (AllocationInfo.mode.test(SwvkAllocationMode::kNoDeviceMemory)) [[unlikely]] {
    memoryRequirements.memoryTypeBits &= ~getMemoryTypeMask(kDeviceLocal);
  }

  const bool bRequiresDedicated = dedicatedRequirements.requiresDedicatedAllocation != VK_FALSE;
  bool       isFallback         = false;

  Rc<SwvkResourceAllocation> allocation;

  // If a dedicated allocation is at least preferred for this resource, try this first
  if (dedicatedRequirements.prefersDedicatedAllocation
      != VK_FALSE
      && !AllocationInfo.mode.test(SwvkAllocationMode::kNoAllocation)) {
    allocation =
      allocateDedicatedImage(Image, memoryRequirements, AllocationInfo, bRequiresDedicated, next);
    isFallback = allocation == nullptr;
  }

  if (allocation
      == nullptr
      && !bRequiresDedicated
      && (!AllocationInfo.mode.test(SwvkAllocationMode::kNoSuballocation) || !isFallback)) {
    // Pad alignment as necessary to not overlap tiled and linear memory.
    if (createInfo.tiling == VK_IMAGE_TILING_OPTIMAL) {
      memoryRequirements.alignment =
        dakt::max(memoryRequirements.alignment,
                  m_device->properties().core.properties.limits.bufferImageGranularity);
    }

    // Try to suballocate memory and fall back to system memory on error.
    allocation = allocateMemory(memoryRequirements, AllocationInfo);

    if (allocation == nullptr && canFallBack(AllocationInfo)) {
      allocation = allocateMemory(memoryRequirements, makeFallbackInfo(AllocationInfo));
      isFallback = true;
    }
  }

  if (allocation == nullptr) {
    vkd->vkDestroyImage(vkd->device(), Image, nullptr);

    if (AllocationInfo.mode.isClear()) {
      logMemoryError(memoryRequirements);
      logResourceInfo(createInfo);
      logMemoryStats();
    }

    return nullptr;
  }

  // Set up allocation object and bind memory
  allocation->m_flags.set(SwvkAllocationFlag::kOwnsImage);
  allocation->m_image = Image;

  if (isFallback) {
    allocation->m_flags.set(SwvkAllocationFlag::kFallback);
  }

  // The driver would let this thread wait until the present is through. Whoever uses the image
  // first binds it then.
  if (AllocationInfo.canDeferBind && m_is_presenting.load()) {
    allocation->m_is_bind_pending.store(true, dakt::memory_order_release);
    return allocation;
  }

  status = bindImageMemory(*allocation);

  if (status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to bind image memory: ", status, describe(createInfo)));
  }

  return allocation;
}

auto SwvkMemoryAllocator::bindImageMemory(const SwvkResourceAllocation& allocation) const
  -> VkResult {
  const auto& vkd = m_device->vkd();
  return vkd->vkBindImageMemory(
    vkd->device(), allocation.m_image, allocation.m_memory, chunkOffsetOf(allocation.m_address));
}

auto SwvkMemoryAllocator::allocateDedicatedImage(VkImage                     image,
                                                 const VkMemoryRequirements& requirements,
                                                 const SwvkAllocationInfo&   allocationInfo,
                                                 bool                        required,
                                                 const void* next) -> Rc<SwvkResourceAllocation> {
  auto dedicatedInfo =
    vk::makeStruct<VkMemoryDedicatedAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO);
  dedicatedInfo.pNext = next;
  dedicatedInfo.image = image;

  Rc<SwvkResourceAllocation> allocation =
    allocateDedicatedMemory(requirements, allocationInfo, &dedicatedInfo);

  // Only retry with a dedicated sysmem allocation if a dedicated allocation is required.
  // Otherwise, we should try to suballocate in device memory.
  if (allocation == nullptr && required && canFallBack(allocationInfo)) {
    allocation =
      allocateDedicatedMemory(requirements, makeFallbackInfo(allocationInfo), &dedicatedInfo);
  }

  return allocation;
}

auto SwvkMemoryAllocator::createAllocationCache(VkBufferUsageFlags    bufferUsage,
                                                VkMemoryPropertyFlags properties)
  -> SwvkLocalAllocationCache {
  uint32t memoryTypeMask = m_global_buffer_memory_types;

  if ((bufferUsage & ~m_global_buffer_usage_flags) != 0U) {
    memoryTypeMask = findGlobalBufferMemoryTypeMask(bufferUsage);
  }

  memoryTypeMask &= getMemoryTypeMask(properties);
  return {this, memoryTypeMask};
}

auto SwvkMemoryAllocator::importImageResource(const VkImageCreateInfo& /*createInfo*/,
                                              const SwvkAllocationInfo& allocationInfo,
                                              VkImage imageHandle) -> Rc<SwvkResourceAllocation> {
  const dakt::scoped_lock    Lock(m_mutex);

  Rc<SwvkResourceAllocation> allocation(m_allocation_pool.create(this, nullptr));
  allocation->m_flags.set(SwvkAllocationFlag::kImported);
  allocation->assignResource(allocationInfo.resourceCookie);
  allocation->m_image = imageHandle;
  return allocation;
}

auto SwvkMemoryAllocator::allocateDeviceMemory(SwvkMemoryType& type,
                                               VkDeviceSize    size,
                                               const void*     next) -> SwvkDeviceMemory {
  const auto& vkd                  = m_device->vkd();

  // If global buffers are enabled for this allocation, pad the allocation size to a multiple of
  // the global buffer alignment. This can happen when we create a dedicated allocation for a large
  // resource.
  const bool         bGlobalBuffer = type.bufferUsage != 0U && next == nullptr;
  const VkDeviceSize Size          = bGlobalBuffer ? align(size, kGlobalBufferAlignment) : size;

  // Preemptively free some unused allocations to reduce memory waste.
  freeEmptyChunksForType(type, Size, HighResolutionClock::now());

  // If we're exceeding vram budget on a dedicated GPU, fall back to system memory.
  if (type.heap->enforceBudget
      && getMemoryStats(type.heap->index).memoryAllocated
      + Size
      > type.heap->memoryBudget) {
    return {};
  }

  auto memoryInfo  = vk::makeStruct<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
  memoryInfo.pNext = next;
  memoryInfo.allocationSize  = Size;
  memoryInfo.memoryTypeIndex = type.index;

  // Decide on a memory priority based on the memory type and allocation properties
  auto priorityInfo          = vk::makeStruct<VkMemoryPriorityAllocateInfoEXT>(
    VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT);

  if ((type.properties.propertyFlags & kDeviceLocal) != 0U) {
    if (next != nullptr) {
      // Dedicated allocation. Assign this the highest priority since this is expected to be a
      // high-bandwidth resource, such as a render target or a descriptor heap. The latter may be
      // host-visible.
      priorityInfo.priority = kDedicatedPriority;
    } else if ((type.properties.propertyFlags & kHostVisible) != 0U) {
      // Regular HVV allocation. Give this a low priority since these are typically useful even
      // when placed in system memory.
      priorityInfo.priority = kHostVisiblePriority;
    } else {
      // Standard priority for resource allocations
      priorityInfo.priority = kDefaultPriority;
    }

    if (m_device->features().extMemoryPriority.memoryPriority != VK_FALSE) {
      priorityInfo.pNext = dakt::exchange(memoryInfo.pNext, &priorityInfo);
    }
  }

  // If buffers can be created on this memory type, also enable the device address bit
  auto memoryFlags =
    vk::makeStruct<VkMemoryAllocateFlagsInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO);

  if ((type.bufferUsage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0U) {
    memoryFlags.pNext  = dakt::exchange(memoryInfo.pNext, &memoryFlags);
    memoryFlags.flags |= VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
  }

  // Try to allocate memory. If this fails, free any remaining unused memory from the heap and try
  // again.
  const int64t     Start = SwvkFrameLog::now();
  SwvkDeviceMemory result;
  result.size = Size;

  if (vkd->vkAllocateMemory(vkd->device(), &memoryInfo, nullptr, &result.memory) != VK_SUCCESS) {
    freeEmptyChunksInHeap(*type.heap, kFreeEverything, HighResolutionClock::time_point());

    if (vkd->vkAllocateMemory(vkd->device(), &memoryInfo, nullptr, &result.memory) != VK_SUCCESS) {
      return {};
    }
  }

  if (SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics(); pDiagnostics != nullptr)
    [[unlikely]] {
    pDiagnostics->addEvent(
      SwvkFrameEvent::kMemory, Start, Size, describeMemory(type, next != nullptr));
  }

  // Technically redundant if EXT_memory_priority is also supported, but this shouldn't hurt
  if (m_device->features().extPageableDeviceLocalMemory.pageableDeviceLocalMemory != VK_FALSE) {
    vkd->vkSetDeviceMemoryPriorityEXT(vkd->device(), result.memory, priorityInfo.priority);
  }

  // Create global buffer if the allocation supports it
  if (bGlobalBuffer) {
    createGlobalBuffer(type, result);
  }

  m_next_cookie += 1U;
  result.cookie  = m_next_cookie;

  if (m_device->debugFlags().test(SwvkDebugFlag::kCapture)) [[unlikely]] {
    assignMemoryDebugName(result, type);
  }

  type.stats.memoryAllocated += Size;
  return result;
}

void SwvkMemoryAllocator::createGlobalBuffer(const SwvkMemoryType& type,
                                             SwvkDeviceMemory&     memory) const {
  const auto& vkd        = m_device->vkd();

  auto        bufferInfo = vk::makeStruct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
  bufferInfo.size        = memory.size;
  bufferInfo.usage       = type.bufferUsage;
  m_sharing_mode_info.fill(bufferInfo);

  VkBuffer Buffer = VK_NULL_HANDLE;

  if (vkd->vkCreateBuffer(vkd->device(), &bufferInfo, nullptr, &Buffer) == VK_SUCCESS) {
    auto requirementInfo = vk::makeStruct<VkBufferMemoryRequirementsInfo2>(
      VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2);
    requirementInfo.buffer = Buffer;

    auto requirements =
      vk::makeStruct<VkMemoryRequirements2>(VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2);
    vkd->vkGetBufferMemoryRequirements2(vkd->device(), &requirementInfo, &requirements);

    if (requirements.memoryRequirements.size
        == memory.size
        && (requirements.memoryRequirements.memoryTypeBits & (1U << type.index))
        != 0U
        && vkd->vkBindBufferMemory(vkd->device(), Buffer, memory.memory, 0U)
        == VK_SUCCESS) {
      memory.buffer = Buffer;

      if ((type.bufferUsage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0U) {
        memory.gpuVa = getBufferDeviceAddress(Buffer);
      }

      return;
    }

    vkd->vkDestroyBuffer(vkd->device(), Buffer, nullptr);
  }

  Logger::warn(str::format("Failed to create global buffer:",
                           "\n  size:  ",
                           memory.size,
                           "\n  usage: ",
                           dakt::hex,
                           type.bufferUsage,
                           "\n  type:  ",
                           dakt::dec,
                           type.index));
}

void SwvkMemoryAllocator::assignMemoryDebugName(const SwvkDeviceMemory& memory,
                                                const SwvkMemoryType&   type) {
  const auto&                 vkd        = m_device->vkd();
  const VkMemoryPropertyFlags Flags      = type.properties.propertyFlags;

  dakt::string_view           memoryType = "Unspecified memory";

  if ((Flags & kHostVisible) != 0U) {
    if ((Flags & kHostCached) != 0U) {
      memoryType = "Cached system memory";
    } else if ((Flags & kDeviceLocal) != 0U) {
      memoryType = "Mapped video memory";
    } else {
      memoryType = "Write-combined system memory";
    }
  } else if ((Flags & kDeviceLocal) != 0U) {
    memoryType = "Video memory";
  }

  const dakt::string MemoryName = str::format(memoryType, " (", memory.cookie, ")");

  auto               nameInfo   = vk::makeStruct<VkDebugUtilsObjectNameInfoEXT>(
    VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT);
  nameInfo.objectType   = VK_OBJECT_TYPE_DEVICE_MEMORY;
  nameInfo.objectHandle = dakt::bit_cast<uint64t>(memory.memory);
  nameInfo.pObjectName  = MemoryName.c_str();

  vkd->vkSetDebugUtilsObjectNameEXT(vkd->device(), &nameInfo);

  if (memory.buffer != VK_NULL_HANDLE) {
    const dakt::string BufferName = str::format("Global buffer (", memory.cookie, ")");

    nameInfo.objectType           = VK_OBJECT_TYPE_BUFFER;
    nameInfo.objectHandle         = dakt::bit_cast<uint64t>(memory.buffer);
    nameInfo.pObjectName          = BufferName.c_str();

    vkd->vkSetDebugUtilsObjectNameEXT(vkd->device(), &nameInfo);
  }
}

auto SwvkMemoryAllocator::allocateChunkInPool(SwvkMemoryType&       type,
                                              SwvkMemoryPool&       pool,
                                              VkMemoryPropertyFlags properties,
                                              VkDeviceSize          requiredSize,
                                              VkDeviceSize          desiredSize) -> bool {
  // Try to allocate device memory. If the allocation fails, retry with a smaller size until we
  // reach a point where we cannot service the allocation.
  const VkDeviceSize MinSize = dakt::max(requiredSize, SwvkMemoryPool::kMinChunkSize);
  SwvkDeviceMemory   memory;

  while (memory.memory == VK_NULL_HANDLE && desiredSize >= MinSize) {
    memory       = allocateDeviceMemory(type, desiredSize, nullptr);
    desiredSize /= 2U;
  }

  if (memory.memory == VK_NULL_HANDLE) {
    return false;
  }

  mapDeviceMemory(memory, properties);

  // If we expect the application to require more memory in the future, increase the chunk size for
  // subsequent allocations.
  if (pool.nextChunkSize
      < pool.maxChunkSize
      && pool.nextChunkSize
      <= type.stats.memoryAllocated
      / 2U) {
    pool.nextChunkSize *= 2U;
  }

  // Add the newly created chunk to the pool
  const uint32t ChunkIndex = pool.pageAllocator.addChunk(memory.size);

  if (pool.chunks.size() <= ChunkIndex) {
    pool.chunks.resize(usize{ChunkIndex} + 1U);
  }

  SwvkMemoryChunk& chunk = pool.chunks[ChunkIndex];
  chunk.memory           = memory;
  chunk.unusedTime       = HighResolutionClock::time_point();
  chunk.canMove          = VK_TRUE;
  return true;
}

auto SwvkMemoryAllocator::createAllocation(SwvkMemoryType&           type,
                                           SwvkMemoryPool&           pool,
                                           VkDeviceSize              address,
                                           VkDeviceSize              size,
                                           const SwvkAllocationInfo& allocationInfo)
  -> SwvkResourceAllocation* {
  type.stats.memoryUsed               += size;

  const VkDeviceSize Offset            = chunkOffsetOf(address);
  SwvkMemoryChunk&   chunk             = pool.chunks[chunkIndexOf(address)];
  chunk.unusedTime                     = HighResolutionClock::time_point();

  SwvkResourceAllocation* pAllocation  = m_allocation_pool.create(this, &type);

  if ((allocationInfo.properties & kHostVisible) == 0U && allocationInfo.resourceCookie != 0U) {
    pAllocation->m_flags.set(SwvkAllocationFlag::kCanMove);
  }

  pAllocation->assignResource(allocationInfo.resourceCookie);
  pAllocation->m_memory  = chunk.memory.memory;
  pAllocation->m_address = address;
  pAllocation->m_size    = size;

  if (chunk.memory.mapPtr != nullptr) {
    const dakt::span<dakt::byte> Mapped(static_cast<dakt::byte*>(chunk.memory.mapPtr),
                                        chunk.memory.size);
    pAllocation->m_map_ptr = Mapped.subspan(Offset).data();

    if (m_device->config().zeroMappedMemory) [[unlikely]] {
      // Some games will not write mapped buffers and will break if there is any stale data stored
      // within. Clear when the allocation is freed, so that subsequent allocations will receive
      // cleared buffers.
      pAllocation->m_flags.set(SwvkAllocationFlag::kClearOnFree);
    }
  }

  if (chunk.memory.buffer != VK_NULL_HANDLE) {
    pAllocation->m_buffer         = chunk.memory.buffer;
    pAllocation->m_buffer_offset  = Offset;
    pAllocation->m_buffer_address = chunk.memory.gpuVa != 0U ? chunk.memory.gpuVa + Offset : 0U;
  }

  if (&pool == &type.devicePool) {
    chunk.allocations.add(pAllocation);
  }

  countAllocation(*pAllocation, allocationInfo.kind);
  return pAllocation;
}

auto SwvkMemoryAllocator::createAllocation(SwvkMemoryType&           type,
                                           const SwvkDeviceMemory&   memory,
                                           const SwvkAllocationInfo& allocationInfo)
  -> SwvkResourceAllocation* {
  type.stats.memoryUsed               += memory.size;

  SwvkResourceAllocation* pAllocation  = m_allocation_pool.create(this, &type);
  pAllocation->m_flags.set(SwvkAllocationFlag::kOwnsMemory);

  if (memory.buffer != VK_NULL_HANDLE) {
    pAllocation->m_flags.set(SwvkAllocationFlag::kOwnsBuffer);
  }

  if ((allocationInfo.properties & kHostVisible) == 0U && allocationInfo.resourceCookie != 0U) {
    pAllocation->m_flags.set(SwvkAllocationFlag::kCanMove);

    if ((allocationInfo.properties & kDeviceLocal) != 0U) {
      type.dedicatedAllocations.add(pAllocation);
    }
  }

  pAllocation->assignResource(allocationInfo.resourceCookie);
  pAllocation->m_memory         = memory.memory;
  pAllocation->m_address        = kDedicatedChunkAddress;
  pAllocation->m_size           = memory.size;
  pAllocation->m_map_ptr        = memory.mapPtr;

  pAllocation->m_buffer         = memory.buffer;
  pAllocation->m_buffer_address = memory.gpuVa;

  countAllocation(*pAllocation, allocationInfo.kind);
  return pAllocation;
}

void SwvkMemoryAllocator::countAllocation(SwvkResourceAllocation& allocation, SwvkMemoryKind kind) {
  allocation.m_kind          = kind;

  SwvkMemoryKindStats& stats = m_kinds[dakt::to_underlying(kind)];

  if ((allocation.m_type->properties.propertyFlags & kDeviceLocal) != 0U) {
    stats.video      += allocation.m_size;
    stats.videoCount += 1U;
  } else {
    stats.system      += allocation.m_size;
    stats.systemCount += 1U;
  }
}

void SwvkMemoryAllocator::discountAllocation(const SwvkResourceAllocation& allocation) {
  SwvkMemoryKindStats& stats = m_kinds[dakt::to_underlying(allocation.m_kind)];

  if ((allocation.m_type->properties.propertyFlags & kDeviceLocal) != 0U) {
    stats.video      -= allocation.m_size;
    stats.videoCount -= 1U;
  } else {
    stats.system      -= allocation.m_size;
    stats.systemCount -= 1U;
  }
}

void SwvkMemoryAllocator::freeDeviceMemory(SwvkMemoryType& type, SwvkDeviceMemory memory) {
  const auto&  vkd   = m_device->vkd();
  const int64t Start = SwvkFrameLog::now();
  vkd->vkDestroyBuffer(vkd->device(), memory.buffer, nullptr);
  vkd->vkFreeMemory(vkd->device(), memory.memory, nullptr);

  if (SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics(); pDiagnostics != nullptr)
    [[unlikely]] {
    pDiagnostics->addEvent(
      SwvkFrameEvent::kMemoryFree, Start, memory.size, describeMemory(type, false));
  }

  type.stats.memoryAllocated -= memory.size;
}

void SwvkMemoryAllocator::freeAllocation(SwvkResourceAllocation* allocation) {
  // The driver would let this thread wait until the present is through. The thread that presents
  // looks at the list after that.
  if (m_is_presenting.load()
      && allocation->m_flags.any(SwvkAllocationFlag::kOwnsImage, SwvkAllocationFlag::kOwnsMemory)) {
    const dakt::scoped_lock Lock(m_parked_mutex);
    allocation->m_next_cached = dakt::exchange(m_parked, allocation);
    return;
  }

  freeAllocationNow(allocation);
}

void SwvkMemoryAllocator::freeParkedAllocations() {
  SwvkResourceAllocation* pAllocation = nullptr;

  {
    const dakt::scoped_lock Lock(m_parked_mutex);
    pAllocation = dakt::exchange(m_parked, nullptr);
  }

  while (pAllocation != nullptr) {
    freeAllocationNow(
      dakt::exchange(pAllocation, dakt::exchange(pAllocation->m_next_cached, nullptr)));
  }
}

void SwvkMemoryAllocator::freeAllocationNow(SwvkResourceAllocation* allocation) {
  if (allocation->m_flags.test(SwvkAllocationFlag::kClearOnFree)
      && allocation->m_map_ptr
      != nullptr) {
    bit::bClear(allocation->m_map_ptr, allocation->m_size);
  }

  SwvkMemoryType* pType = allocation->m_type;

  if (allocation->m_flags.test(SwvkAllocationFlag::kCanCache)) {
    // Return cacheable allocations to the shared cache
    allocation->destroyBufferViews();

    // If we get a list of allocations back from the shared cache, free all of them in one go
    freeCachedAllocations(
      pType->sharedCache != nullptr ? pType->sharedCache->freeAllocation(allocation) : allocation);
    return;
  }

  // Without the lock, or every thread that allocates memory would wait for the driver as well. The
  // image has to be gone before its memory is. Upstream does it the other way around.
  allocation->destroyObjects();

  const dakt::scoped_lock Lock(m_mutex);
  SwvkMemoryPool*         pEmptied = nullptr;

  if (pType != nullptr) [[likely]] {
    discountAllocation(*allocation);
    pType->stats.memoryUsed -= allocation->m_size;

    if (allocation->m_flags.test(SwvkAllocationFlag::kOwnsMemory)) [[unlikely]] {
      // The memory itself is gone already, just update stats here.
      pType->stats.memoryAllocated -= allocation->m_size;
      pType->dedicatedAllocations.remove(allocation);
    } else {
      const uint32t   ChunkIndex = chunkIndexOf(allocation->m_address);
      const bool      bMapped    = allocation->m_map_ptr != nullptr;
      SwvkMemoryPool& pool       = bMapped ? pType->mappedPool : pType->devicePool;

      if (!bMapped) {
        pool.chunks[ChunkIndex].allocations.remove(allocation);
      }

      if (pool.free(allocation->m_address, allocation->m_size)) [[unlikely]] {
        pool.chunks[ChunkIndex].canMove = VK_TRUE;
        pEmptied                        = &pool;
      }
    }
  }

  m_allocation_pool.free(allocation);

  if (pEmptied
      != nullptr
      && freeEmptyChunksInPool(*pType, *pEmptied, 0U, HighResolutionClock::now())) {
    updateMemoryHeapStats(pType->properties.heapIndex);
  }
}

void SwvkMemoryAllocator::freeLocalCache(SwvkLocalAllocationCache* cache) {
  const dakt::scoped_lock Lock(m_mutex);

  for (SwvkResourceAllocation*& head : cache->m_pools) {
    freeCachedAllocationsLocked(dakt::exchange(head, nullptr));
  }
}

void SwvkMemoryAllocator::freeCachedAllocations(SwvkResourceAllocation* allocation) {
  if (allocation != nullptr) {
    const dakt::scoped_lock Lock(m_mutex);
    freeCachedAllocationsLocked(allocation);
  }
}

void SwvkMemoryAllocator::freeCachedAllocationsLocked(SwvkResourceAllocation* allocation) {
  while (allocation != nullptr) {
    SwvkMemoryType& type = *allocation->m_type;
    SwvkMemoryPool& pool = allocation->m_map_ptr != nullptr ? type.mappedPool : type.devicePool;

    // Cached allocations may have a reference count of 0, but they still own the memory, so make
    // sure to release it here.
    discountAllocation(*allocation);
    type.stats.memoryUsed -= allocation->m_size;

    if (pool.free(allocation->m_address, allocation->m_size)) [[unlikely]] {
      if (freeEmptyChunksInPool(type, pool, 0U, HighResolutionClock::now())) {
        updateMemoryHeapStats(type.properties.heapIndex);
      }
    }

    SwvkResourceAllocation* pNext = allocation->m_next_cached;
    m_allocation_pool.free(allocation);
    allocation = pNext;
  }
}

void SwvkMemoryAllocator::freeEmptyChunksForType(SwvkMemoryType&                 type,
                                                 VkDeviceSize                    allocationSize,
                                                 HighResolutionClock::time_point time) {
  // Always check the memory type that we actually want to allocate memory from first
  bool freed        = freeEmptyChunksInPool(type, type.devicePool, allocationSize, time);
  freed             = freeEmptyChunksInPool(type, type.mappedPool, allocationSize, time) || freed;

  // When allocating HVV, do not mess around with the main device-local memory type since that is
  // generally going to be far more important for performance. Instead, simply fall back to system
  // memory.
  const bool bIsHvv = (type.properties.propertyFlags & kHostVisibleVram)
                      == kHostVisibleVram
                      && type.heap->enforceBudget;

  if (!bIsHvv) {
    for (const uint32t TypeIndex : bit::BitMask(type.heap->memoryTypes & ~(1U << type.index))) {
      SwvkMemoryType& other = m_mem_types[TypeIndex];

      freed = freeEmptyChunksInPool(other, other.devicePool, allocationSize, time) || freed;
      freed = freeEmptyChunksInPool(other, other.mappedPool, allocationSize, time) || freed;
    }
  }

  if (freed) {
    updateMemoryHeapStats(type.heap->index);
  }
}

void SwvkMemoryAllocator::freeEmptyChunksInHeap(const SwvkMemoryHeap&           heap,
                                                VkDeviceSize                    allocationSize,
                                                HighResolutionClock::time_point time) {
  bool freed = false;

  for (const uint32t TypeIndex : bit::BitMask(heap.memoryTypes)) {
    SwvkMemoryType& type = m_mem_types[TypeIndex];

    freed = freeEmptyChunksInPool(type, type.devicePool, allocationSize, time) || freed;
    freed = freeEmptyChunksInPool(type, type.mappedPool, allocationSize, time) || freed;
  }

  if (freed) {
    updateMemoryHeapStats(heap.index);
  }
}

auto SwvkMemoryAllocator::freeEmptyChunksInPool(SwvkMemoryType&                 type,
                                                SwvkMemoryPool&                 pool,
                                                VkDeviceSize                    allocationSize,
                                                HighResolutionClock::time_point time) -> bool {
  // Allow for one unused max-size chunk on device-local memory types. For mapped memory
  // allocations, we need to be more lenient since applications will frequently allocate staging
  // buffers or dynamic resources.
  const VkDeviceSize MaxUnusedMemory =
    &pool == &type.mappedPool ? pool.maxChunkSize * 4U : pool.maxChunkSize;

  // Factor current memory allocation into the decision to free chunks
  const VkDeviceSize HeapBudget    = type.heap->memoryBudget;
  VkDeviceSize       heapAllocated = getMemoryStats(type.heap->index).memoryAllocated;

  VkDeviceSize       unusedMemory  = 0U;
  bool               chunkFreed    = false;

  for (uint32t i = 0U; i < pool.chunks.size(); i++) {
    SwvkMemoryChunk& chunk = pool.chunks[i];

    if (chunk.memory.memory == VK_NULL_HANDLE || pool.pageAllocator.pagesUsed(i) != 0U) {
      continue;
    }

    // Free the chunk if it is smaller than the current chunk size of the pool, since it is
    // unlikely to be useful for future allocations. Also free if the pending allocation would
    // exceed the heap budget.
    bool shouldFree = (chunk.memory.size < pool.nextChunkSize && allocationSize != 0U)
                      || allocationSize
                      + heapAllocated
                      > HeapBudget
                      || allocationSize
                      > HeapBudget;

    // If we still don't free the chunk under these conditions, count it towards unused memory in
    // the current memory pool. Once we exceed the limit, free any empty chunk we encounter.
    if (!shouldFree) {
      unusedMemory += chunk.memory.size;
      shouldFree    = unusedMemory > MaxUnusedMemory;
    }

    // Free chunks that have not been used in some time, but only free one chunk per iteration.
    // Reset the timer if we already freed one.
    if (!shouldFree && time != HighResolutionClock::time_point()) {
      if (chunk.unusedTime == HighResolutionClock::time_point() || chunkFreed) {
        chunk.unusedTime = time;
      } else {
        shouldFree = time - chunk.unusedTime >= kUnusedChunkLifetime;
      }
    }

    if (shouldFree) {
      freeDeviceMemory(type, chunk.memory);
      heapAllocated -= chunk.memory.size;

      chunk          = SwvkMemoryChunk();
      pool.pageAllocator.removeChunk(i);

      chunkFreed = true;
    }
  }

  return chunkFreed;
}

void SwvkMemoryAllocator::mapDeviceMemory(SwvkDeviceMemory&     memory,
                                          VkMemoryPropertyFlags properties) {
  const auto& vkd = m_device->vkd();

  if ((properties & kHostVisible) != 0U) {
    if (memory.mapPtr != nullptr) {
      return;
    }

    const VkResult Status =
      vkd->vkMapMemory(vkd->device(), memory.memory, 0U, memory.size, 0U, &memory.mapPtr);

    if (Status != VK_SUCCESS) {
      throw SwvkError(
        str::format("Failed to map Vulkan memory: ", Status, "\n  size: ", memory.size, " bytes"));
    }

    if (m_device->config().zeroMappedMemory) {
      bit::bClear(memory.mapPtr, memory.size);
    }

    Logger::debug(str::format("Mapped memory region ", describeMapping(memory)));
  } else if (memory.mapPtr != nullptr) {
    vkd->vkUnmapMemory(vkd->device(), memory.memory);

    Logger::debug(str::format("Unmapped memory region ", describeMapping(memory)));
    memory.mapPtr = nullptr;
  }
}

auto SwvkMemoryAllocator::refillAllocationCache(SwvkLocalAllocationCache*   cache,
                                                const VkMemoryRequirements& requirements) -> bool {
  // Ensure that all cached allocations report a power-of-two size. The shared cache
  // implementation currently relies on this.
  const VkDeviceSize AllocationSize =
    dakt::max(dakt::bit_ceil(requirements.size), SwvkLocalAllocationCache::kMinSize);

  for (const uint32t TypeIndex : bit::BitMask(cache->m_memory_types)) {
    SwvkMemoryType& type = m_mem_types[TypeIndex];

    // Initialize shared cache on demand only
    if (type.sharedCache == nullptr) [[unlikely]] {
      const dakt::scoped_lock Lock(m_mutex);

      if (type.sharedCache == nullptr) {
        type.sharedCache = dakt::make_unique<SwvkSharedAllocationCache>(this);
      }
    }

    // Try to grab a list of allocations from the shared cache first. If this succeeds, allocating
    // several pages of memory is near instant.
    SwvkResourceAllocation* pList = type.sharedCache->getAllocationList(AllocationSize);

    if (pList != nullptr) [[likely]] {
      freeCachedAllocations(cache->assignCache(AllocationSize, pList));
      return true;
    }

    if (fillAllocationCache(cache, type, AllocationSize, requirements.alignment)) {
      return true;
    }
  }

  return false;
}

auto SwvkMemoryAllocator::fillAllocationCache(SwvkLocalAllocationCache* cache,
                                              SwvkMemoryType&           type,
                                              VkDeviceSize              size,
                                              VkDeviceSize              alignment) -> bool {
  constexpr SwvkAllocationInfo kCachedInfo = {
   .resourceCookie = 0U,
   .properties     = 0U,
   .mode           = {},
   .kind           = SwvkMemoryKind::kCached,
  };

  // Fill cache with the preferred allocation count of this size category so that subsequent
  // allocations can be handled without locking the allocator.
  const uint32t           Count = SwvkLocalAllocationCache::computePreferredAllocationCount(size);

  SwvkResourceAllocation* pHead = nullptr;
  SwvkResourceAllocation* pTail = nullptr;

  const dakt::scoped_lock Lock(m_mutex);

  for (uint32t i = 0U; i < Count; i++) {
    // Try to suballocate from existing chunks, but do not create any new chunks. Let the regular
    // code path handle that case as necessary.
    const int64t Address = type.mappedPool.alloc(size, alignment);

    if (Address < 0) {
      break;
    }

    // Add allocation to the list and mark it as cacheable, so it will get recycled as-is after
    // use.
    SwvkResourceAllocation* pAllocation = createAllocation(
      type, type.mappedPool, static_cast<VkDeviceSize>(Address), size, kCachedInfo);
    pAllocation->m_flags.set(SwvkAllocationFlag::kCanCache);

    if (pTail != nullptr) {
      pTail->m_next_cached = pAllocation;
    } else {
      pHead = pAllocation;
    }

    pTail = pAllocation;
  }

  if (pTail == nullptr) {
    return false;
  }

  pTail->m_next_cached = cache->assignCache(size, pHead);
  return true;
}

void SwvkMemoryAllocator::getAllocationStatsForPool(const SwvkMemoryType&      type,
                                                    const SwvkMemoryPool&      pool,
                                                    SwvkMemoryAllocationStats& stats) {
  SwvkMemoryTypeStats& typeStats = stats.memoryTypes[type.index];
  const usize          First     = stats.chunks.size();

  for (uint32t i = 0U; i < pool.chunks.size(); i++) {
    const SwvkDeviceMemory& memory = pool.chunks[i].memory;

    if (memory.memory == VK_NULL_HANDLE) {
      continue;
    }

    const uint32t PageCount   = pool.pageAllocator.pageCount(i);
    const usize   MaskOffset  = stats.pageMasks.size();
    const usize   MaskCount   = (PageCount + bit::kBitsPerDword - 1U) / bit::kBitsPerDword;

    typeStats.chunkCount     += 1U;

    stats.chunks.push_back({
     .capacity       = memory.size,
     .used           = pool.pageAllocator.pagesUsed(i) * SwvkPageAllocator::kPageSize,
     .pageMaskOffset = static_cast<uint32t>(MaskOffset),
     .pageCount      = static_cast<uint16t>(PageCount),
     .mapped         = &pool == &type.mappedPool,
     .active         = pool.pageAllocator.chunkIsAvailable(i),
     .cookie         = static_cast<uint32t>(memory.cookie),
    });

    stats.pageMasks.resize(MaskOffset + MaskCount);
    pool.pageAllocator.getPageAllocationMask(i, dakt::span(stats.pageMasks).subspan(MaskOffset));
  }

  dakt::ranges::sort(dakt::span(stats.chunks).subspan(First), {}, &SwvkMemoryChunkStats::cookie);
}

auto SwvkMemoryAllocator::getEvictionSize(const SwvkMemoryType& type) -> VkDeviceSize {
  VkDeviceSize size = kMaxChunkSize;

  while (kMinAllocationsPerHeap * size > type.heap->properties.size) {
    size /= 2U;
  }

  return dakt::max(size, type.devicePool.maxChunkSize);
}

auto SwvkMemoryAllocator::determineMaxChunkSize(const SwvkMemoryType& type, bool mappable)
  -> VkDeviceSize {
  // Prefer smaller chunks for host-visible allocations in order to reduce the amount of address
  // space required. We compensate for the smaller size by allowing more unused memory on these
  // heaps.
  VkDeviceSize size = mappable ? SwvkMemoryPool::kMaxChunkSize / 4U : SwvkMemoryPool::kMaxChunkSize;

  // Ensure that we can at least do 7 allocations to fill the heap. Might be useful on systems
  // with small BAR.
  while (kMinAllocationsPerHeap * size > type.heap->properties.size) {
    size /= 2U;
  }

  // Always use at least the minimum chunk size
  return dakt::max(size, SwvkMemoryPool::kMinChunkSize);
}

auto SwvkMemoryAllocator::getBufferMemoryTypes(VkBufferUsageFlags usage) const -> uint32t {
  constexpr VkDeviceSize kBufferSize = 65'536U;

  auto bufferInfo  = vk::makeStruct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
  bufferInfo.size  = kBufferSize;
  bufferInfo.usage = usage;
  m_sharing_mode_info.fill(bufferInfo);

  auto requirements =
    vk::makeStruct<VkMemoryRequirements2>(VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2);

  if (!getBufferMemoryRequirements(bufferInfo, requirements)) {
    return 0U;
  }

  return requirements.memoryRequirements.memoryTypeBits;
}

void SwvkMemoryAllocator::determineBufferUsageFlagsPerMemoryType() {
  constexpr VkBufferUsageFlags kTransferUsage =
    VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

  VkBufferUsageFlags flags = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT
                             | VK_BUFFER_USAGE_INDEX_BUFFER_BIT
                             | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
                             | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                             | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
                             | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT
                             | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT
                             | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

  if (m_device->features().extTransformFeedback.transformFeedback != VK_FALSE) {
    flags |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT
             | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT;
  }

  const auto AddUsage = [this](uint32t typeMask, VkBufferUsageFlags usage) noexcept -> void {
    for (uint32t i = 0U; i < m_mem_type_count; i++) {
      if ((typeMask & (1U << i)) != 0U) {
        m_mem_types[i].bufferUsage |= usage;
      }
    }
  };

  // Check which individual flags are supported on each memory type. This is a bit dodgy since the
  // spec technically does not require a combination of flags to be supported, but we need to be
  // robust around buffer creation anyway.
  for (const uint32t Bit : bit::BitMask(flags)) {
    const VkBufferUsageFlags Usage = (1U << Bit) | kTransferUsage;
    AddUsage(getBufferMemoryTypes(Usage), Usage);
  }

  // Figure out which memory types support descriptor heaps and set the device address flag so
  // that memory allocations correctly enable it too. Do not set the descriptor heap usage flags
  // themselves since we do not want any non-descriptor allocation to enable those bits.
  VkBufferUsageFlags descriptorUsage = 0U;

  if (m_device->canUseDescriptorHeap()) {
    descriptorUsage |= kDescriptorHeapUsage;
  }

  if (m_device->canUseDescriptorBuffer()) {
    descriptorUsage |= kDescriptorBufferUsage;
  }

  for (const uint32t Bit : bit::BitMask(descriptorUsage)) {
    const VkBufferUsageFlags Usage =
      (1U << Bit) | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    AddUsage(getBufferMemoryTypes(Usage), VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
  }

  // Only use a minimal set of usage flags for the global buffer if the full combination of flags
  // is not supported for whatever reason.
  m_global_buffer_usage_flags  = ~0U;
  m_global_buffer_memory_types = 0U;

  for (uint32t i = 0U; i < m_mem_type_count; i++) {
    SwvkMemoryType& type = m_mem_types[i];

    if ((kMinGlobalBufferUsage & ~type.bufferUsage) != 0U) {
      continue;
    }

    if ((getBufferMemoryTypes(type.bufferUsage) & (1U << i)) == 0U) {
      type.bufferUsage &= kMinGlobalBufferUsage;
    }

    // Never empty: the minimal set is part of it
    m_global_buffer_usage_flags  &= type.bufferUsage;
    m_global_buffer_memory_types |= 1U << i;
  }

  Logger::info(str::format("Memory type mask for buffer resources: 0x",
                           dakt::hex,
                           m_global_buffer_memory_types,
                           ", usage: 0x",
                           m_global_buffer_usage_flags));
}

auto SwvkMemoryAllocator::findMemoryTypes(VkMemoryPropertyFlags properties) const noexcept
  -> uint32t {
  uint32t vidmemMask = 0U;
  uint32t sysmemMask = 0U;

  for (uint32t i = 0U; i < m_mem_type_count; i++) {
    const VkMemoryPropertyFlags TypeFlags = m_mem_types[i].properties.propertyFlags;

    if ((TypeFlags & properties) != properties) {
      continue;
    }

    if ((TypeFlags & kDeviceLocal) != 0U) {
      vidmemMask |= 1U << i;
    } else {
      sysmemMask |= 1U << i;
    }
  }

  // If a system memory type exists with the given properties, do not include any device-local
  // memory types. This way we won't ever pick host-visible vram when explicitly trying to allocate
  // system memory.
  return sysmemMask != 0U ? sysmemMask : vidmemMask;
}

void SwvkMemoryAllocator::determineMemoryTypesWithPropertyFlags() {
  // Initialize look-up table for memory type masks based on required property flags. This lets us
  // avoid iterating over unsupported memory types
  for (uint32t i = 0U; i < kPropertyFlagCombinations; i++) {
    m_mem_types_by_property_flags[i] = findMemoryTypes(i);
  }

  uint32t& hostCached      = m_mem_types_by_property_flags[kHostCachedMemory];
  uint32t& hostCoherent    = m_mem_types_by_property_flags[kHostCoherentMemory];
  uint32t& hostVisibleVram = m_mem_types_by_property_flags[kHostVisibleVram];

  // If there is no cached coherent memory type, reuse the uncached one. This is likely slow, but
  // API front-ends are relying on it.
  if (hostCached == 0U) {
    hostCached = hostCoherent;
  }

  // If we zero mapped memory, we need good CPU memory bandwidth. Prefer uncached system memory
  // over HVV in that case.
  if (m_device->config().zeroMappedMemory) {
    hostVisibleVram = hostCoherent;
  }

  // On tilers, we are likely running on an ARM system where uncached stores are expected to be
  // very slow. Always use cached memory for mapped allocations.
  if (m_device->perfHints().preferCachedMemory) {
    hostCoherent    = hostCached;
    hostVisibleVram = hostCached;
  }
}

auto SwvkMemoryAllocator::describeAddress(VkDeviceAddress address) -> dakt::string {
  const dakt::scoped_lock Lock(m_mutex);

  for (uint32t i = 0U; i < m_mem_type_count; i++) {
    for (const SwvkMemoryPool* pPool : {&m_mem_types[i].devicePool, &m_mem_types[i].mappedPool}) {
      for (const SwvkMemoryChunk& chunk : pPool->chunks) {
        const VkDeviceAddress Base = chunk.memory.gpuVa;

        if (Base == 0U || address < Base || address - Base >= chunk.memory.size) {
          continue;
        }

        return dakt::format("In a chunk of memory type {}, 0x{:x} of 0x{:x} bytes{}",
                            i,
                            address - Base,
                            chunk.memory.size,
                            describeResource(chunk, address - Base));
      }
    }
  }

  return "Not in a chunk of memory";
}

auto SwvkMemoryAllocator::getMemoryStats(uint32t heap) const -> SwvkMemoryStats {
  SwvkMemoryStats result;

  for (const uint32t TypeIndex : bit::BitMask(m_mem_heaps[heap].memoryTypes)) {
    const SwvkMemoryStats& stats  = m_mem_types[TypeIndex].stats;

    result.memoryAllocated       += stats.memoryAllocated;
    result.memoryUsed            += stats.memoryUsed;
  }

  result.memoryBudget = m_mem_heaps[heap].memoryBudget;
  return result;
}

void SwvkMemoryAllocator::getAllocationStats(SwvkMemoryAllocationStats& stats) {
  const dakt::scoped_lock Lock(m_mutex);

  stats.chunks.clear();
  stats.pageMasks.clear();
  stats.kinds = m_kinds;

  for (uint32t i = 0U; i < m_mem_type_count; i++) {
    const SwvkMemoryType& type = m_mem_types[i];

    stats.memoryTypes[i]       = {
     .properties = type.properties,
     .allocated  = type.stats.memoryAllocated,
     .used       = type.stats.memoryUsed,
     .chunkIndex = stats.chunks.size(),
     .chunkCount = 0U,
    };

    getAllocationStatsForPool(type, type.devicePool, stats);
    getAllocationStatsForPool(type, type.mappedPool, stats);
  }
}

void SwvkMemoryAllocator::logMemoryReport() {
  SwvkMemoryAllocationStats stats;
  getAllocationStats(stats);

  auto memBudget = vk::makeStruct<VkPhysicalDeviceMemoryBudgetPropertiesEXT>(
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT);
  auto memInfo = vk::makeStruct<VkPhysicalDeviceMemoryProperties2>(
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2);

  if (m_device->features().extMemoryBudget != VK_FALSE) {
    memInfo.pNext = &memBudget;
  }

  m_device->vki()->vkGetPhysicalDeviceMemoryProperties2(m_device->adapter()->handle(), &memInfo);

  const dakt::span                                      Budgets(memBudget.heapBudget);
  const dakt::span                                      Usages(memBudget.heapUsage);
  dakt::array<SwvkMemoryHeapUsage, VK_MAX_MEMORY_HEAPS> heaps = {};

  for (uint32t i = 0U; i < m_mem_heap_count; i++) {
    heaps[i] = {
     .usage  = Usages[i],
     .budget = Budgets[i],
     .video  = (m_mem_heaps[i].properties.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U,
    };
  }

  Logger::info(formatMemoryReport(stats, dakt::span(heaps).first(m_mem_heap_count)));
}

auto SwvkMemoryAllocator::getAllocationCacheStats() const -> SwvkSharedAllocationCacheStats {
  SwvkSharedAllocationCacheStats result;

  for (const SwvkMemoryType& type : m_mem_types) {
    if (type.sharedCache != nullptr) {
      const SwvkSharedAllocationCacheStats Stats  = type.sharedCache->getStats();

      result.requestCount                        += Stats.requestCount;
      result.missCount                           += Stats.missCount;
      result.size                                += Stats.size;
    }
  }

  return result;
}

auto SwvkMemoryAllocator::getBufferMemoryRequirements(
  const VkBufferCreateInfo& createInfo, VkMemoryRequirements2& memoryRequirements) const -> bool {
  const auto& vkd  = m_device->vkd();

  auto        info = vk::makeStruct<VkDeviceBufferMemoryRequirements>(
    VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS);
  info.pCreateInfo = &createInfo;

  vkd->vkGetDeviceBufferMemoryRequirements(vkd->device(), &info, &memoryRequirements);
  return true;
}

auto SwvkMemoryAllocator::getImageMemoryRequirements(
  const VkImageCreateInfo& createInfo, VkMemoryRequirements2& memoryRequirements) const -> bool {
  const auto& vkd  = m_device->vkd();

  auto        info = vk::makeStruct<VkDeviceImageMemoryRequirements>(
    VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS);
  info.pCreateInfo = &createInfo;

  vkd->vkGetDeviceImageMemoryRequirements(vkd->device(), &info, &memoryRequirements);
  return true;
}

void SwvkMemoryAllocator::registerResource(SwvkPagedResource* resource) {
  const dakt::scoped_lock Lock(m_resources.mutex);
  m_resources.map.emplace(resource->cookie(), resource);
}

void SwvkMemoryAllocator::unregisterResource(SwvkPagedResource* resource) {
  const dakt::scoped_lock Lock(m_resources.mutex);
  m_resources.map.erase(resource->cookie());
}

void SwvkMemoryAllocator::requestMakeResident(SwvkPagedResource*  resource,
                                              SwvkAllocationModes mode) {
  const dakt::scoped_lock Lock(m_resources.mutex);
  m_relocations.addResource(Rc<SwvkPagedResource>(resource), nullptr, mode, true);
}

void SwvkMemoryAllocator::lockResourceGpuAddress(const Rc<SwvkResourceAllocation>& allocation) {
  if (!allocation->m_flags.test(SwvkAllocationFlag::kCanMove)) {
    return;
  }

  const dakt::scoped_lock Lock(m_resources.mutex);
  allocation->m_flags.clr(SwvkAllocationFlag::kCanMove);

  if (!allocation->m_flags.test(SwvkAllocationFlag::kOwnsMemory)
      && allocation->m_map_ptr
      == nullptr) {
    allocation->m_type->devicePool.chunks[chunkIndexOf(allocation->m_address)].canMove = VK_FALSE;
  }
}

void SwvkMemoryAllocator::performTimedTasks() {
  freeParkedAllocations();

  // This function shouldn't be called concurrently, so checking and updating the deadline is fine
  // without taking the global lock
  const HighResolutionClock::time_point CurrentTime = HighResolutionClock::now();
  HighResolutionClock::time_point&      deadline    = m_timed.taskDeadline;

  if (deadline > CurrentTime) {
    return;
  }

  // Start over if a whole interval was missed. This includes the first call, where the deadline is
  // the epoch of the clock.
  deadline = (deadline + kTaskInterval <= CurrentTime ? CurrentTime : deadline) + kTaskInterval;

  // The last reference to a resource may be dropped here. Destroying the resource locks the
  // allocator, so that has to wait until the locks are released.
  ResourceList acquired;

  {
    const dakt::scoped_lock Lock(m_mutex);
    performTimedTasksLocked(CurrentTime, acquired);
  }

  if (m_timed.reportInterval != dakt::chrono::seconds(0) && CurrentTime >= m_timed.reportDeadline)
    [[unlikely]] {
    m_timed.reportDeadline = CurrentTime + m_timed.reportInterval;
    logMemoryReport();
  }
}

auto SwvkMemoryAllocator::pollRelocationList(uint32t count, VkDeviceSize size)
  -> dakt::vector<SwvkRelocationEntry> {
  return m_relocations.poll(count, size);
}

auto SwvkMemoryAllocator::getBufferDeviceAddress(VkBuffer buffer) const -> VkDeviceAddress {
  const auto& vkd = m_device->vkd();

  auto        info =
    vk::makeStruct<VkBufferDeviceAddressInfo>(VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO);
  info.buffer = buffer;

  return vkd->vkGetBufferDeviceAddress(vkd->device(), &info);
}

void SwvkMemoryAllocator::logMemoryError(const VkMemoryRequirements& req) {
  dakt::ostringstream stream;
  stream
    << "SwvkMemoryAllocator: Memory allocation failed\n  Size:      "
    << req.size
    << "\n  Alignment: "
    << req.alignment
    << "\n  Mem types: ";

  dakt::string_view separator;

  for (const uint32t TypeIndex : bit::BitMask(req.memoryTypeBits)) {
    stream << separator << TypeIndex;
    separator = ",";
  }

  Logger::error(stream.str());
}

void SwvkMemoryAllocator::logResourceInfo(const VkBufferCreateInfo& info) {
  VkBufferUsageFlags2 usage = info.usage;

  if (const void* pUsage =
        vk::scanChain(info.pNext, VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO);
      pUsage != nullptr) {
    usage = static_cast<const VkBufferUsageFlags2CreateInfo*>(pUsage)->usage;
  }

  Logger::error(str::format("SwvkMemoryAllocator: Buffer properties:\n  Size:      ",
                            info.size,
                            "\n  Flags:     ",
                            dakt::hex,
                            info.flags,
                            "\n  Usage:     ",
                            usage));
}

void SwvkMemoryAllocator::logResourceInfo(const VkImageCreateInfo& info) {
  VkExternalMemoryHandleTypeFlags handleTypes = 0U;

  if (const void* pExternal =
        vk::scanChain(info.pNext, VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
      pExternal != nullptr) {
    handleTypes = static_cast<const VkExternalMemoryImageCreateInfo*>(pExternal)->handleTypes;
  }

  Logger::error(str::format("SwvkMemoryAllocator: Image properties:\n  Size:      ",
                            info.extent.width,
                            "x",
                            info.extent.height,
                            "x",
                            info.extent.depth,
                            "\n  Flags:     ",
                            dakt::hex,
                            info.flags,
                            dakt::dec,
                            "\n  Format:    ",
                            info.format,
                            "\n  Usage:     ",
                            info.usage,
                            "\n  Handles:   ",
                            dakt::hex,
                            handleTypes));
}

void SwvkMemoryAllocator::logMemoryStats() const {
  constexpr uint32t           kMibShift    = 20U;
  constexpr int               kIndexWidth  = 2;
  constexpr int               kSizeWidth   = 6;
  constexpr dakt::string_view kColumnSpace = "      ";

  const SwvkAdapterMemoryInfo MemHeapInfo  = m_device->adapter()->getMemoryHeapInfo();

  dakt::ostringstream         stream;
  stream << "Heap  Size (MiB)  Allocated   Used        Reserved    Budget\n";

  const auto WriteSize = [&stream, kColumnSpace](VkDeviceSize size) -> void {
    stream << dakt::setw(kSizeWidth) << (size >> kMibShift) << kColumnSpace;
  };

  for (uint32t i = 0U; i < m_mem_heap_count; i++) {
    const SwvkMemoryStats Stats = getMemoryStats(i);

    stream << dakt::setw(kIndexWidth) << i << ":   ";
    WriteSize(m_mem_heaps[i].properties.size);
    WriteSize(Stats.memoryAllocated);
    WriteSize(Stats.memoryUsed);

    if (m_device->features().extMemoryBudget != VK_FALSE) {
      WriteSize(MemHeapInfo.heaps[i].memoryAllocated);
      WriteSize(MemHeapInfo.heaps[i].memoryBudget);
      stream << '\n';
    } else {
      stream << " n/a         n/a\n";
    }
  }

  Logger::error(stream.str());
}

auto SwvkMemoryAllocator::getMemoryTypeMask(VkMemoryPropertyFlags properties) const -> uint32t {
  if (properties < kPropertyFlagCombinations) [[likely]] {
    return m_mem_types_by_property_flags[properties];
  }

  // If we get asked for uncommon memory properties, scan memory types for the requested flags
  uint32t mask = 0U;

  for (uint32t i = 0U; i < m_mem_type_count; i++) {
    if ((m_mem_types[i].properties.propertyFlags & properties) == properties) {
      mask |= 1U << i;
    }
  }

  return mask != 0U ? mask : m_mem_types_by_property_flags[properties % kPropertyFlagCombinations];
}

auto SwvkMemoryAllocator::findGlobalBufferMemoryTypeMask(VkBufferUsageFlags usage) const
  -> uint32t {
  // Iterate over all candidate memory types as a fallback in case the device has memory types with
  // limited buffer support.
  uint32t mask = m_global_buffer_memory_types;

  for (const uint32t TypeIndex : bit::BitMask(m_global_buffer_memory_types)) {
    if ((usage & ~m_mem_types[TypeIndex].bufferUsage) != 0U) {
      mask ^= 1U << TypeIndex;
    }
  }

  return mask;
}

void SwvkMemoryAllocator::updateMemoryHeapBudgets() {
  // Part of a video memory heap that is kept free, as a divisor of its size
  constexpr VkDeviceSize kReservedDivisor = 100U;

  if (m_device->features().extMemoryBudget == VK_FALSE) {
    return;
  }

  const VkDeviceSize MaxBudget = m_device->config().maxMemoryBudget;

  auto               memBudget = vk::makeStruct<VkPhysicalDeviceMemoryBudgetPropertiesEXT>(
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT);
  auto memInfo = vk::makeStruct<VkPhysicalDeviceMemoryProperties2>(
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2);
  memInfo.pNext = &memBudget;

  m_device->vki()->vkGetPhysicalDeviceMemoryProperties2(m_device->adapter()->handle(), &memInfo);

  const dakt::span Budgets(memBudget.heapBudget);
  const dakt::span Usages(memBudget.heapUsage);

  for (uint32t i = 0U; i < m_mem_heap_count; i++) {
    if (Budgets[i] == 0U) {
      continue;
    }

    // Deduct driver-internal allocations from the resource budget
    SwvkMemoryHeap&    heap      = m_mem_heaps[i];
    const VkDeviceSize Allocated = getMemoryStats(i).memoryAllocated;
    const VkDeviceSize Internal =
      dakt::min(Budgets[i], dakt::max(Usages[i], Allocated) - Allocated);

    heap.memoryBudget = dakt::min(Budgets[i] - Internal, heap.properties.size);

    if ((heap.properties.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U) {
      // Keep a small amount of the budget unused. This avoids problematic behaviour in some
      // drivers when maxing out the budget, and allows small driver-internal allocations to
      // succeed while giving us time to evict more resources.
      const VkDeviceSize Reserved =
        dakt::clamp(heap.properties.size / kReservedDivisor, kMinChunkSize, kMaxChunkSize);
      heap.memoryBudget -= dakt::min(Reserved, heap.memoryBudget);

      if (MaxBudget != 0U) {
        heap.memoryBudget = dakt::min(heap.memoryBudget, MaxBudget);
      }
    }
  }
}

void SwvkMemoryAllocator::updateMemoryHeapStats(uint32t heapIndex) {
  const SwvkMemoryStats Stats    = getMemoryStats(heapIndex);
  SwvkMemoryStats&      reported = m_timed.adapterHeapStats[heapIndex];

  // The differences wrap around if memory was freed, which makes them negative
  m_device->notifyMemoryStats(heapIndex,
                              static_cast<int64t>(Stats.memoryAllocated - reported.memoryAllocated),
                              static_cast<int64t>(Stats.memoryUsed - reported.memoryUsed));

  reported = Stats;
}

void SwvkMemoryAllocator::moveDefragChunk(SwvkMemoryType& type, ResourceList& acquired) {
  SwvkMemoryPool& pool     = type.devicePool;

  // Ensure that we only process each chunk once
  const uint32t ChunkIndex = dakt::exchange(pool.nextDefragChunk, SwvkMemoryPool::kNoChunk);

  // If the chunk has been revived in the meantime, we need the memory and should not relocate any
  // resources
  if (ChunkIndex >= pool.chunks.size() || pool.pageAllocator.chunkIsAvailable(ChunkIndex)) {
    return;
  }

  // Set allocation modes depending on whether the memory type is a device-local type or a fallback
  // system memory type.
  SwvkAllocationModes mode(SwvkAllocationMode::kNoAllocation);
  mode.set((type.properties.propertyFlags & kDeviceLocal) != 0U
             ? SwvkAllocationMode::kNoFallback
             : SwvkAllocationMode::kNoDeviceMemory);

  // Iterate over the chunk's allocation list and look up resources
  const dakt::scoped_lock Lock(m_resources.mutex);

  for (const SwvkResourceAllocation* pAllocation : pool.chunks[ChunkIndex].allocations) {
    // Skip the allocation if its resource is gone. This is fine since the allocation will likely
    // get freed soon anyway. There is a small chance that we pick up a newly created resource
    // here that has no public references yet, but skipping that will not affect correctness.
    Rc<SwvkPagedResource> resource = acquireResourceLocked(*pAllocation);

    if (resource != nullptr) {
      m_relocations.addResource(Rc<SwvkPagedResource>(resource), pAllocation, mode, false);
      acquired.push_back(dakt::move(resource));
    }
  }
}

auto SwvkMemoryAllocator::acquireResourceLocked(const SwvkResourceAllocation& allocation) const
  -> Rc<SwvkPagedResource> {
  const auto Entry =
    m_resources.map.find(allocation.m_resource_cookie.load(dakt::memory_order_relaxed));

  return Entry != m_resources.map.end() ? Entry->second->tryAcquire() : nullptr;
}

auto SwvkMemoryAllocator::needsDefrag(const SwvkMemoryType& type) const -> bool {
  // Wasted memory that is tolerated, as divisors of the used memory. Allow for more "wasted"
  // system memory since it's usually less of an issue.
  constexpr uint32t     kVidmemTolerance = 8U;
  constexpr uint32t     kSysmemTolerance = 3U;

  const SwvkMemoryPool& pool             = type.devicePool;
  const SwvkMemoryStats Stats            = getMemoryStats(type.heap->index);

  if (Stats.memoryAllocated > Stats.memoryBudget) {
    return true;
  }

  uint32t pagesTotal = 0U;
  uint32t pagesUsed  = 0U;

  for (uint32t i = 0U; i < pool.chunks.size(); i++) {
    const uint32t Used = pool.pageAllocator.pagesUsed(i);

    if (Used != 0U) {
      pagesUsed  += Used;
      pagesTotal += pool.pageAllocator.pageCount(i);
    }
  }

  const auto PagesPerChunk =
    static_cast<uint32t>(pool.nextChunkSize / SwvkPageAllocator::kPageSize);
  const bool    bVidmem   = (type.heap->properties.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U;
  const uint32t Tolerance = pagesUsed / (bVidmem ? kVidmemTolerance : kSysmemTolerance);

  return pagesUsed + Tolerance + PagesPerChunk < pagesTotal;
}

auto SwvkMemoryAllocator::findDefragChunk(SwvkMemoryPool& pool) const -> dakt::optional<uint32t> {
  dakt::optional<uint32t> chunkIndex;
  uint32t                 chunkPages = 0U;

  for (uint32t i = 0U; i < pool.chunks.size(); i++) {
    // Mark any empty chunk as dead for now as well so that we don't keep moving resources between
    // multiple otherwise unused chunks
    const uint32t PagesUsed = pool.pageAllocator.pagesUsed(i);

    if (PagesUsed == 0U) {
      pool.pageAllocator.killChunk(i);
      continue;
    }

    // Move on if the chunk cannot be relocated anyway
    if (pool.chunks[i].canMove == VK_FALSE) {
      continue;
    }

    // If there's a non-empty chunk already marked as dead and we haven't finished moving resources
    // around yet, killing another chunk would do more harm than good so wait for that to finish
    // first.
    if (!pool.pageAllocator.chunkIsAvailable(i)) {
      if (!m_relocations.empty()) {
        return dakt::nullopt;
      }

      continue;
    }

    if (!chunkIndex || PagesUsed < chunkPages) {
      chunkIndex = i;
      chunkPages = PagesUsed;
    }
  }

  if (!chunkIndex) {
    return dakt::nullopt;
  }

  // Check if the remaining chunks in the pool have sufficient free space. This is not a strong
  // guarantee that relocation will succeed, but the chance is reasonably high.
  uint32t freePages = 0U;

  for (uint32t i = 0U; i < pool.chunks.size(); i++) {
    const uint32t PagesUsed = pool.pageAllocator.pagesUsed(i);

    if (PagesUsed != 0U && pool.pageAllocator.chunkIsAvailable(i) && i != *chunkIndex) {
      freePages += pool.pageAllocator.pageCount(i) - PagesUsed;
    }
  }

  return 2U * freePages >= 3U * chunkPages ? chunkIndex : dakt::nullopt;
}

void SwvkMemoryAllocator::pickDefragChunk(SwvkMemoryType& type) {
  SwvkMemoryPool& pool = type.devicePool;

  // Only engage defragmentation at all if we have a significant amount of memory wasted, or if
  // we're under memory pressure.
  if (pool.chunks.empty() || !needsDefrag(type)) {
    return;
  }

  // Find live chunk with the lowest number of pages used. Skip empty chunks since the goal here is
  // to turn a used chunk into an empty one.
  const dakt::optional<uint32t> ChunkIndex = findDefragChunk(pool);

  if (!ChunkIndex) {
    return;
  }

  // We only want one non-empty dead chunk at a time in order to prevent situations where
  // defragmentation locks itself up in a suboptimal state. If we already have a dead chunk with a
  // resource that cannot be moved, revive it and mark the newly selected one instead so that it can
  // be moved into the previously dead chunk.
  for (uint32t i = 0U; i < pool.chunks.size(); i++) {
    if (!pool.pageAllocator.chunkIsAvailable(i) && pool.pageAllocator.pagesUsed(i) != 0U) {
      pool.pageAllocator.reviveChunk(i);
    }
  }

  // Mark the chunk as dead. If it does not subsequently get reactivated because the game is loading
  // more resources, the next worker iteration will queue all live resources for relocation.
  pool.pageAllocator.killChunk(*ChunkIndex);
  pool.nextDefragChunk = *ChunkIndex;
}

auto SwvkMemoryAllocator::evictAllocations(const SwvkResourceAllocationList& allocations,
                                           VkDeviceSize                      maxAllocationSize,
                                           VkDeviceSize                      maxEvictedSize,
                                           ResourceList& acquired) -> VkDeviceSize {
  const dakt::scoped_lock Lock(m_resources.mutex);

  // Scan resources and mark everything for eviction. If a demoted resource hasn't been
  // reactivated, evict it to system memory.
  VkDeviceSize memoryEvicted = 0U;

  for (const SwvkResourceAllocation* pAllocation : allocations) {
    if (!pAllocation->flags().test(SwvkAllocationFlag::kCanMove)
        || pAllocation->m_size
        > maxAllocationSize) {
      continue;
    }

    // Try to acquire resource and request its eviction
    Rc<SwvkPagedResource> resource = acquireResourceLocked(*pAllocation);

    if (resource == nullptr) {
      continue;
    }

    if (resource->requestEviction()
        && m_relocations.addResource(Rc<SwvkPagedResource>(resource),
                                     pAllocation,
                                     SwvkAllocationMode::kNoDeviceMemory,
                                     true)) {
      memoryEvicted += pAllocation->m_size;
    }

    acquired.push_back(dakt::move(resource));

    if (memoryEvicted >= maxEvictedSize) {
      break;
    }
  }

  return memoryEvicted;
}

void SwvkMemoryAllocator::evictResources(SwvkMemoryType& type, ResourceList& acquired) {
  SwvkMemoryPool& pool = type.devicePool;

  // Doing this on integrated graphics would be harmful, so don't
  if (pool.chunks.empty() || !type.heap->enforceBudget) {
    return;
  }

  // If we're within budget with some headroom already, don't evict anything as we're likely able to
  // service subsequent allocations. Empty chunks are as good as memory that is not allocated.
  const VkDeviceSize    EvictionSize = getEvictionSize(type);
  const SwvkMemoryStats Stats        = getMemoryStats(type.heap->index);
  const auto            ChunkCount   = static_cast<uint32t>(pool.chunks.size());
  VkDeviceSize          available    = Stats.memoryBudget;

  for (uint32t i = 0U; i < ChunkCount; i++) {
    if (pool.pageAllocator.pagesUsed(i) == 0U) {
      available += pool.chunks[i].memory.size;
    }
  }

  if (Stats.memoryAllocated + EvictionSize < available) {
    return;
  }

  // Look at as much memory in each pass as upstream does with its larger chunks. The index past the
  // last chunk stands for dedicated allocations. The two groups of a pass must not overlap: a
  // resource needs the time until the next pass to be used again.
  const uint32t SlotCount = ChunkCount + 1U;
  const auto    GroupSize = dakt::clamp(
    static_cast<uint32t>(EvictionSize / pool.maxChunkSize), 1U, dakt::max(SlotCount / 2U, 1U));

  // Check the previous chunks to evict unused resources right away, and then advance to the next
  // ones
  const uint32t FirstSlot =
    pool.nextEvictChunk < SlotCount ? pool.nextEvictChunk : SlotCount - GroupSize;
  pool.nextEvictChunk = (FirstSlot + GroupSize) % SlotCount;

  dakt::optional<uint32t> evictedChunk;

  for (uint32t i = 0U; i < 2U * GroupSize; i++) {
    const uint32t ChunkIndex = (FirstSlot + i) % SlotCount;

    if (ChunkIndex == ChunkCount) {
      evictAllocations(type.dedicatedAllocations, EvictionSize, EvictionSize, acquired);
      continue;
    }

    const VkDeviceSize Evicted = evictAllocations(
      pool.chunks[ChunkIndex].allocations, EvictionSize, kFreeEverything, acquired);

    if (Evicted != 0U && !evictedChunk) {
      evictedChunk = ChunkIndex;
    }
  }

  if (!evictedChunk) {
    return;
  }

  // Relocate resource in the chunk we evicted from, and override any chunk that defragmentation may
  // have picked. This greatly reduces fragmentation caused evicting a subset of resources from the
  // chunk.
  pool.pageAllocator.killChunk(*evictedChunk);
  pool.nextDefragChunk = *evictedChunk;

  for (uint32t i = 0U; i < ChunkCount; i++) {
    if (i != *evictedChunk && pool.pageAllocator.pagesUsed(i) != 0U) {
      pool.pageAllocator.reviveChunk(i);
    }
  }

  moveDefragChunk(type, acquired);
}

void SwvkMemoryAllocator::performTimedTasksLocked(HighResolutionClock::time_point currentTime,
                                                  ResourceList&                   acquired) {
  // Re-query current memory budgets
  updateMemoryHeapBudgets();

  // Periodically free unused memory chunks and update memory allocation statistics for the adapter.
  for (uint32t i = 0U; i < m_mem_heap_count; i++) {
    freeEmptyChunksInHeap(m_mem_heaps[i], 0U, currentTime);
  }

  // Periodically clean up unused cached allocations
  for (const SwvkMemoryType& type : m_mem_types) {
    if (type.sharedCache != nullptr) {
      type.sharedCache->cleanupUnusedFromLockedAllocator(currentTime);
    }
  }

  if (!enableDefrag()) {
    return;
  }

  // Periodically defragment device-local memory types. We cannot do anything about mapped
  // allocations since we rely on pointer stability there.
  for (uint32t i = 0U; i < m_mem_type_count; i++) {
    SwvkMemoryType& type = m_mem_types[i];

    moveDefragChunk(type, acquired);
    pickDefragChunk(type);

    if ((type.properties.propertyFlags & kDeviceLocal) != 0U) {
      evictResources(type, acquired);
    }
  }
}

auto SwvkMemoryAllocator::enableDefrag() const -> bool {
  constexpr uint32t kBattlemageSubgroupSize = 16U;

  const Tristate    Option                  = m_device->config().enableMemoryDefrag;

  if (Option != Tristate::kAuto) {
    return Option == Tristate::kTrue;
  }

  // For unknown reasons, defragmentation seems to break Genshin Impact and possibly other games on
  // ANV while working fine on other drivers even in a stress-test scenario, see
  // https://github.com/doitsujin/dxvk/issues/4395. This issue does not seem to affect Battlemage
  // GPUs, which have a minimum reported subgroup size of 16 as opposed to 8.
  return !m_device->adapter()->matchesDriver(VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA)
         || m_device->properties().vk13.minSubgroupSize
         >= kBattlemageSubgroupSize;
}

DAKTLIB_END_NAMESPACE_SWVK
