/// @file initializer.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Gives new buffers and textures defined contents
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <cstring>
#include <mutex>
#include <utility>

#include <d3d9/common_buffer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/include.hxx>
#include <d3d9/initializer.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/image.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Clears a buffer that nobody uses yet on the CPU
void initHostVisibleBuffer(const SwvkBuffer& buffer, VkDeviceSize size) noexcept {
  dakt::memset(buffer.mapPtr(0U), 0, size);
}

} // namespace

D3D9Initializer::D3D9Initializer(D3D9DeviceEx& device)
    : m_parent(&device)
    , m_cs_chunk(device.allocCsChunk()) {
}

void D3D9Initializer::flushCsChunk() {
  const dakt::scoped_lock Lock(m_cs_mutex);

  if (!m_cs_chunk->empty()) {
    flushCsChunkLocked();
  }
}

void D3D9Initializer::notifyContextFlush() {
  const dakt::scoped_lock Lock(m_mutex);
  m_transfer_commands = 0U;
}

void D3D9Initializer::initBuffer(const D3D9CommonBuffer& buffer) {
  const Rc<SwvkBuffer>& real = buffer.getBuffer(D3D9CommonBufferType::kReal);

  if ((real->memFlags() & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0U) {
    initHostVisibleBuffer(*real, buffer.desc().size);
  } else {
    initDeviceLocalBuffer(real);
  }

  if (buffer.getMapMode() == D3D9CommonBufferMapMode::kBuffer && buffer.hasCopy()) {
    initHostVisibleBuffer(*buffer.getBuffer(D3D9CommonBufferType::kStaging), buffer.desc().size);
  }
}

void D3D9Initializer::initTexture(D3D9CommonTexture& texture) {
  if (texture.getMapMode() == D3D9CommonTextureMapMode::kNone) {
    return;
  }

  void* pData = nullptr;

  if (texture.getPool() != D3DPOOL_DEFAULT) {
    pData = texture.getData(0U);

    if (pData == nullptr) {
      throw SwvkError("D3D9: InitTexture: map failed");
    }
  }

  if (texture.getImage() != nullptr) {
    initDeviceLocalTexture(texture.getImage());
  }

  // All subresources are allocated in one chunk of memory. So we can just get the pointer for
  // subresource 0 and clear all of them at once.
  if (pData != nullptr && texture.getImportedPointer() == nullptr) {
    dakt::memset(pData, 0, texture.getTotalSize());
  }
}

void D3D9Initializer::initDeviceLocalBuffer(const Rc<SwvkBuffer>& buffer) {
  const dakt::scoped_lock Lock(m_mutex);

  m_transfer_commands += 1U;

  emitCs([cBuffer = buffer](SwvkContext* context) -> void { context->initBuffer(cBuffer); });

  throttleAllocationLocked();
}

void D3D9Initializer::initDeviceLocalTexture(const Rc<SwvkImage>& image) {
  const dakt::scoped_lock Lock(m_mutex);

  emitCs([cImage = image](SwvkContext* context) -> void {
    context->initImage(cImage, VK_IMAGE_LAYOUT_UNDEFINED);
  });

  throttleAllocationLocked();
}

void D3D9Initializer::throttleAllocationLocked() {
  if (m_transfer_commands <= kMaxTransferCommands) {
    return;
  }

  emitCs([](SwvkContext* context) -> void { context->flushCommandList(nullptr, 0U); });

  flushCsChunk();

  m_transfer_commands = 0U;
}

void D3D9Initializer::flushCsChunkLocked() {
  m_parent->injectCsChunk(dakt::move(m_cs_chunk));
  m_cs_chunk = m_parent->allocCsChunk();
}

DAKTLIB_END_NAMESPACE_SWVK
