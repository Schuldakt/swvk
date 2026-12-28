/// @file unbound.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Dummy resources to use in place of missing ones
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <atomic>
#include <cstring>
#include <mutex>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/unbound.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

auto SwvkUnboundResources::bufferInfo() -> SwvkResourceBufferInfo {
  if (!m_buffer_created.load(dakt::memory_order_acquire)) [[unlikely]] {
    const dakt::scoped_lock Lock(m_mutex);

    if (m_buffer == nullptr) {
      m_buffer = createBuffer();
      m_buffer_created.store(true, dakt::memory_order_release);
    }
  }

  return m_buffer->getSliceInfo();
}

auto SwvkUnboundResources::samplerInfo() -> SwvkSamplerDescriptor {
  if (!m_sampler_created.load(dakt::memory_order_acquire)) [[unlikely]] {
    const dakt::scoped_lock Lock(m_mutex);

    if (m_sampler == nullptr) {
      m_sampler = createSampler();
      m_sampler_created.store(true, dakt::memory_order_release);
    }
  }

  return m_sampler->getDescriptor();
}

auto SwvkUnboundResources::createSampler() const -> Rc<SwvkSampler> {
  constexpr float kMaxLod = 256.0F;

  SwvkSamplerKey  key;
  key.setFilter(VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_LINEAR);
  key.setLodRange(-kMaxLod, kMaxLod, 0.0F);
  key.setAddressModes(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
  key.setReduction(VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE);

  return m_device->createSampler(key);
}

auto SwvkUnboundResources::createBuffer() const -> Rc<SwvkBuffer> {
  const SwvkBufferCreateInfo Info = {
   .size      = kMaxUniformBufferSize,
   .usage     = VK_BUFFER_USAGE_TRANSFER_DST_BIT
                | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
                | VK_BUFFER_USAGE_INDEX_BUFFER_BIT
                | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
                | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT
                | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT,
   .stages    = VK_PIPELINE_STAGE_TRANSFER_BIT | m_device->getShaderPipelineStages(),
   .access    = VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
   .debugName = "Null buffer",
  };

  Rc<SwvkBuffer> buffer = m_device->createBuffer(Info,
                                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                   | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                   | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

  dakt::memset(buffer->mapPtr(0U), 0, kMaxUniformBufferSize);
  return buffer;
}

DAKTLIB_END_NAMESPACE_SWVK
