/// @file common_buffer.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The part that vertex and index buffers have in common
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cstring>

#include <com/include.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <d3d9/util.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/memory_report.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

D3D9CommonBuffer::D3D9CommonBuffer(D3D9DeviceEx* device, const D3D9BufferDesc& desc)
    : m_parent(device)
    , m_desc(desc)
    , m_map_mode(determineMapMode(desc, device->getOptions()))
    , m_upload_at_draw(device->getOptions().forceDrawTimeBufferUpload)
    , m_release_copy(canReleaseCopy(desc, device->getOptions()))
    , m_buffer(createBuffer()) {
  // Otherwise the first lock creates it
  if (!m_release_copy) {
    if (m_map_mode == D3D9CommonBufferMapMode::kBuffer) {
      m_staging_buffer = createStagingBuffer();
    }

    m_allocation = getBuffer(D3D9CommonBufferType::kMapping)->storage();
  }

  if (m_desc.pool != D3DPOOL_DEFAULT) {
    m_dirty_range = {.min = 0U, .max = m_desc.size};
  }
}

D3D9CommonBuffer::~D3D9CommonBuffer() {
  if (m_desc.pool == D3DPOOL_DEFAULT) {
    m_parent->decrementLosableCounter();
  }
}

auto D3D9CommonBuffer::lock(UINT offsetToLock, UINT sizeToLock, void** data, DWORD flags)
  -> HRESULT {
  return m_parent->lockBuffer(*this, offsetToLock, sizeToLock, data, flags);
}

auto D3D9CommonBuffer::unlock() -> HRESULT {
  return m_parent->unlockBuffer(*this);
}

auto D3D9CommonBuffer::validateBufferProperties(const D3D9BufferDesc& desc,
                                                bool isExtended) noexcept -> HRESULT {
  if (desc.size == 0U) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // Neither vertex nor index buffers can be created in D3DPOOL_SCRATCH or in D3DPOOL_MANAGED with
  // D3DUSAGE_DYNAMIC. On extended devices, D3DPOOL_MANAGED can not be used at all, regardless of
  // usage flags.
  if (desc.pool == D3DPOOL_SCRATCH) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (desc.pool == D3DPOOL_MANAGED && (isExtended || (desc.usage & D3DUSAGE_DYNAMIC) != 0U))
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // These are not permitted on index or vertex buffers.
  constexpr DWORD kTextureUsages =
    D3DUSAGE_AUTOGENMIPMAP | D3DUSAGE_DEPTHSTENCIL | D3DUSAGE_RENDERTARGET;

  return (desc.usage & kTextureUsages) != 0U ? D3DERR_INVALIDCALL : D3D_OK;
}

auto D3D9CommonBuffer::determineMapMode(const D3D9BufferDesc& desc,
                                        const D3D9Options&    options) noexcept
  -> D3D9CommonBufferMapMode {
  const bool bDirect = desc.pool
                       == D3DPOOL_DEFAULT
                       && (desc.usage & D3DUSAGE_DYNAMIC)
                       != 0U
                       && options.allowDirectBufferMapping;

  return bDirect ? D3D9CommonBufferMapMode::kDirect : D3D9CommonBufferMapMode::kBuffer;
}

auto D3D9CommonBuffer::canReleaseCopy(const D3D9BufferDesc& desc,
                                      const D3D9Options&    options) noexcept -> bool {
  // Hardly any memory is in smaller ones, and the game locks hundreds of 16 bytes twice in a frame
  constexpr UINT kMinReleasedSize = 4'096U;

  // The other pools are uploaded at draws, which can come at any time after the lock
  return options.releaseBufferCopies
         && desc.size
         >= kMinReleasedSize
         && desc.pool
         == D3DPOOL_DEFAULT
         && !options.forceDrawTimeBufferUpload
         && determineMapMode(desc, options)
         == D3D9CommonBufferMapMode::kBuffer;
}

auto D3D9CommonBuffer::resolveLock(const D3D9BufferDesc& desc,
                                   UINT                  offsetToLock,
                                   UINT                  sizeToLock,
                                   DWORD                 flags,
                                   const D3D9Options&    options,
                                   bool                  isDeviceLost) noexcept -> D3D9BufferLock {
  constexpr DWORD kExclusive = D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE | D3DLOCK_READONLY;

  // Ignore DISCARD if NOOVERWRITE or READONLY is set.
  // Tests show that D3D9 drivers ignore DISCARD when the device is lost.
  if (!options.allowDiscard || isDeviceLost || (flags & kExclusive) != D3DLOCK_DISCARD) {
    flags &= ~D3DLOCK_DISCARD;
  }

  // Ignore DISCARD and NOOVERWRITE if the buffer is not DEFAULT pool (tests + Halo 2). The docs say
  // DISCARD and NOOVERWRITE are ignored if the buffer is not DYNAMIC but tests say otherwise!
  if (desc.pool != D3DPOOL_DEFAULT) {
    flags &= ~(D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE);
  }

  // Ignore DONOTWAIT if we are DYNAMIC. Yes... D3D9 is a good API.
  if ((desc.usage & D3DUSAGE_DYNAMIC) != 0U) {
    flags &= ~D3DLOCK_DONOTWAIT;
  }

  // READONLY is ignored for non-managed pools
  if (!isPoolManaged(desc.pool)) {
    flags &= ~D3DLOCK_READONLY;
  }

  const bool bDirty = (desc.pool == D3DPOOL_DEFAULT || (flags & D3DLOCK_NO_DIRTY_UPDATE) == 0U)
                      && (flags & D3DLOCK_READONLY)
                      == 0U;

  if (!bDirty) {
    return {.flags = flags, .dirtyRange = {}};
  }

  const bool bRespectUserBounds =
    (flags & D3DLOCK_DISCARD) == 0U && sizeToLock != 0U && !options.ignoreDefaultBufferLockRange;

  if (!bRespectUserBounds) {
    return {
     .flags = flags, .dirtyRange = {.min = 0U, .max = desc.size}
    };
  }

  // An application may lock more than there is, but only what there is can be uploaded
  const uint32t Offset = dakt::min(offsetToLock, desc.size);
  const uint32t Size   = dakt::min(sizeToLock, desc.size - Offset);

  return {
   .flags = flags, .dirtyRange = {.min = Offset, .max = Offset + Size}
  };
}

auto D3D9CommonBuffer::discardMapSlice() -> Rc<SwvkResourceAllocation> {
  Rc<SwvkResourceAllocation> allocation =
    getBuffer(D3D9CommonBufferType::kMapping)->allocateStorage();

  if (allocation != nullptr) [[likely]] {
    m_allocation = allocation;
  }

  return allocation;
}

void D3D9CommonBuffer::createCopy() {
  m_staging_buffer = createStagingBuffer();
  m_allocation     = m_staging_buffer->storage();

  dakt::memset(m_allocation->mapPtr(), 0, m_desc.size);
}

void D3D9CommonBuffer::releaseCopy() noexcept {
  if (m_release_copy && m_lock_count == 0U) {
    m_staging_buffer = nullptr;
    m_allocation     = nullptr;
  }
}

void D3D9CommonBuffer::preLoad() {
  if (isPoolManaged(m_desc.pool)) {
    const auto Lock = m_parent->lockDevice();

    if (needsUpload()) {
      m_parent->flushBuffer(*this);
    }
  }
}

auto D3D9CommonBuffer::createBuffer() const -> Rc<SwvkBuffer> {
  SwvkBufferCreateInfo  info;
  VkMemoryPropertyFlags memoryFlags = 0U;

  info.size                         = m_desc.size;
  info.stages                       = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;

  if (m_desc.type == D3DRTYPE_VERTEXBUFFER) {
    info.usage  = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    info.access = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
  } else {
    info.usage  = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    info.access = VK_ACCESS_INDEX_READ_BIT;
  }

  if (m_map_mode == D3D9CommonBufferMapMode::kDirect) {
    info.stages |= VK_PIPELINE_STAGE_HOST_BIT;
    info.access |= VK_ACCESS_HOST_WRITE_BIT;

    memoryFlags |= VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

    // Never use uncached memory if the application may read from it
    if ((m_desc.usage & D3DUSAGE_WRITEONLY)
        == 0U
        || m_parent->getOptions().cachedWriteOnlyBuffers) {
      info.access |= VK_ACCESS_HOST_READ_BIT;
      memoryFlags |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    } else {
      memoryFlags |= VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    }
  } else {
    info.stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
    info.usage  |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    info.access |= VK_ACCESS_TRANSFER_WRITE_BIT;

    if (m_release_copy) {
      info.usage  |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      info.access |= VK_ACCESS_TRANSFER_READ_BIT;
    }

    memoryFlags |= VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
  }

  return m_parent->getSwvkDevice()->createBuffer(info, memoryFlags);
}

auto D3D9CommonBuffer::createStagingBuffer() const -> Rc<SwvkBuffer> {
  constexpr VkMemoryPropertyFlags kMemoryFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                 | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                 | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

  SwvkBufferCreateInfo            info;
  info.size       = m_desc.size;
  info.usage      = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  info.stages     = VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
  info.access     = VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
  info.memoryKind = SwvkMemoryKind::kBufferCopy;

  if ((m_desc.usage & D3DUSAGE_WRITEONLY) == 0U) {
    info.access |= VK_ACCESS_HOST_READ_BIT;
  }

  // The contents may have to come back from the GPU
  if (m_release_copy) {
    info.usage  |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    info.access |= VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
  }

  return m_parent->getSwvkDevice()->createBuffer(info, kMemoryFlags);
}

DAKTLIB_END_NAMESPACE_SWVK
