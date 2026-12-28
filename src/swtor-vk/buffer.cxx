/// @file buffer.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Buffers, buffer views and buffer slices
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <exception>
#include <mutex>
#include <string>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <swtor-vk/util.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

SwvkBuffer::SwvkBuffer(SwvkDevice*                 device,
                       const SwvkBufferCreateInfo& createInfo,
                       SwvkMemoryAllocator&        memAlloc,
                       VkMemoryPropertyFlags       memFlags)
    : SwvkPagedResource(memAlloc)
    , m_vkd(device->vkd())
    , m_properties(memFlags)
    , m_shader_stages(util::shaderStages(createInfo.stages))
    , m_sharing_mode(device->getSharingMode())
    , m_info(createInfo) {
  // Assign debug name to buffer
  if (device->debugFlags().test(SwvkDebugFlag::kCapture)) {
    m_debug_name     = createDebugName(createInfo.debugName);
    m_info.debugName = m_debug_name.c_str();
  } else {
    m_info.debugName = nullptr;
  }

  // Unconditionally enable BDA usage
  m_info.usage                       |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

  // Create and assign actual buffer resource. Upstream dereferences a null allocation here.
  Rc<SwvkResourceAllocation> storage  = allocateStorage();

  if (storage == nullptr) {
    throw SwvkError("SwvkBuffer: Failed to allocate memory for buffer");
  }

  assignStorage(dakt::move(storage));

  // Last, so that a constructor that throws leaves no pointer to this object in the allocator.
  // Upstream registers first.
  allocator()->registerResource(this);
}

SwvkBuffer::~SwvkBuffer() {
  try {
    allocator()->unregisterResource(this);
  } catch (...) {
    // The allocator would be left with a dangling pointer
    dakt::terminate();
  }
}

auto SwvkBuffer::allocateStorage(SwvkLocalAllocationCache* cache) -> Rc<SwvkResourceAllocation> {
  const SwvkAllocationInfo AllocationInfo = {
   .resourceCookie = cookie(),
   .properties     = m_properties,
   .mode           = {},
   .kind           = m_info.memoryKind,
  };

  return allocator()->createBufferResource(getStorageCreateInfo(), AllocationInfo, cache);
}

auto SwvkBuffer::assignStorage(Rc<SwvkResourceAllocation>&& slice) -> Rc<SwvkResourceAllocation> {
  Rc<SwvkResourceAllocation> old = dakt::move(m_storage);

  m_storage                      = dakt::move(slice);

  if (m_storage != old) [[likely]] {
    m_storage->assignResource(cookie());

    if (old != nullptr) [[likely]] {
      old->assignResource(0U);
    }
  }

  m_buffer_info = m_storage->getBufferInfo();

  if (m_info.debugName != nullptr) [[unlikely]] {
    updateDebugName();
  }

  // If this is a device-local buffer, update residency
  if ((m_properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0U) {
    const bool bFallback = m_storage->flags().test(SwvkAllocationFlag::kFallback);

    updateResidencyStatus(bFallback ? SwvkResourceResidency::kEvicted
                                    : SwvkResourceResidency::kResident);
  }

  // Implicitly invalidate views
  m_version += 1U;
  return old;
}

auto SwvkBuffer::canRelocate() const noexcept -> bool {
  return m_buffer_info.mapPtr
         == nullptr
         && !m_stable_address
         && (m_info.flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT)
         == 0U;
}

auto SwvkBuffer::createView(const SwvkBufferViewKey& info) -> Rc<SwvkBufferView> {
  const dakt::scoped_lock Lock(m_view_mutex);

  const auto [Entry, bInserted] = m_views.try_emplace(info, this, info);
  return Rc<SwvkBufferView>(&Entry->second);
}

auto SwvkBuffer::relocateStorage(SwvkAllocationModes mode) -> Rc<SwvkResourceAllocation> {
  // The resource may become non-relocatable even after we allocate new backing storage, but if it
  // already is then don't waste memory.
  if (!canRelocate()) {
    return nullptr;
  }

  const SwvkAllocationInfo AllocationInfo = {
   .resourceCookie = cookie(),
   .properties     = m_properties,
   .mode           = mode,
   .kind           = m_info.memoryKind,
  };

  return allocator()->createBufferResource(getStorageCreateInfo(), AllocationInfo, nullptr);
}

void SwvkBuffer::setDebugName(const char* name) {
  if (m_info.debugName == nullptr) [[likely]] {
    return;
  }

  m_debug_name     = createDebugName(name);
  m_info.debugName = m_debug_name.c_str();

  updateDebugName();
}

auto SwvkBuffer::getStorageCreateInfo() const noexcept -> VkBufferCreateInfo {
  auto info  = vk::makeStruct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
  info.flags = m_info.flags;
  info.usage = m_info.usage;
  info.size  = m_info.size;
  m_sharing_mode.fill(info);
  return info;
}

void SwvkBuffer::updateDebugName() {
  // The global buffer of a chunk is shared, it has a name of its own
  if (!m_storage->flags().test(SwvkAllocationFlag::kOwnsBuffer)) {
    return;
  }

  auto nameInfo = vk::makeStruct<VkDebugUtilsObjectNameInfoEXT>(
    VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT);
  nameInfo.objectType   = VK_OBJECT_TYPE_BUFFER;
  nameInfo.objectHandle = vk::getObjectHandle(m_buffer_info.buffer);
  nameInfo.pObjectName  = m_info.debugName;

  m_vkd->vkSetDebugUtilsObjectNameEXT(m_vkd->device(), &nameInfo);
}

auto SwvkBuffer::createDebugName(const char* name) const -> dakt::string {
  return str::format(vk::isValidDebugName(name) ? name : "Buffer", " (", cookie(), ")");
}

void SwvkBufferView::updateViews() {
  if (m_key.format != VK_FORMAT_UNDEFINED) [[likely]] {
    m_formatted = m_buffer->m_storage->createBufferView(m_key);
  }

  if ((m_buffer->info().usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) != 0U) [[likely]] {
    SwvkBufferViewKey rawKey = m_key;
    rawKey.format            = VK_FORMAT_UNDEFINED;
    rawKey.usage             = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;

    m_raw                    = m_buffer->m_storage->createBufferView(rawKey);
  }

  m_version = m_buffer->m_version;
}

DAKTLIB_END_NAMESPACE_SWVK
