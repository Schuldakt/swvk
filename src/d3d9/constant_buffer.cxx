/// @file constant_buffer.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Buffers that the device writes the constants of each draw to
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <span>
#include <utility>

#include <config/config.hxx>
#include <d3d9/constant_buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/util.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr VkDeviceSize kShaderConstantSize = VkDeviceSize{1'024U} << 10U;
constexpr VkDeviceSize kMiscSize           = VkDeviceSize{64U} << 10U;

constexpr auto         determineSize(D3D9ConstantBufferIndex index) noexcept -> VkDeviceSize {
  switch (index) {
    case D3D9ConstantBufferIndex::kVsStaticConstants:
    case D3D9ConstantBufferIndex::kVsDynamicConstants:
    case D3D9ConstantBufferIndex::kPsStaticConstants : return kShaderConstantSize;
    default                                          : return kMiscSize;
  }
}

constexpr auto determineUsage(D3D9ConstantBufferIndex index) noexcept -> VkBufferUsageFlags {
  // Vertex blend is a bit special w.r.t. nonuniform indexing, so enable storage buffer usage there
  // as well
  return index == D3D9ConstantBufferIndex::kVsVertexBlendData
           ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
           : VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
}

constexpr auto determineStages(D3D9ConstantBufferIndex index) noexcept -> VkShaderStageFlags {
  switch (index) {
    case D3D9ConstantBufferIndex::kPsShared:
    case D3D9ConstantBufferIndex::kPsStaticConstants: return VK_SHADER_STAGE_FRAGMENT_BIT;
    default                                         : return VK_SHADER_STAGE_VERTEX_BIT;
  }
}

auto determineAlignment(const SwvkDevice& device, VkBufferUsageFlags usage) noexcept
  -> VkDeviceSize {
  const VkPhysicalDeviceLimits& limits = device.properties().core.properties.limits;
  const VkPhysicalDeviceRobustness2PropertiesEXT& robustness = device.properties().extRobustness2;

  // At least a full cache line for CPU write perf. Check required offset alignment and robustness
  // properties by usage. Some buffers do not require robustness, but don't bother with that. We
  // will likely get no more than 64 bytes out of this anyway.
  VkDeviceSize result = dakt::max({VkDeviceSize{kCacheLineSize},
                                   limits.minUniformBufferOffsetAlignment,
                                   robustness.robustUniformBufferAccessSizeAlignment});

  if ((usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) != 0U) {
    result = dakt::max({result,
                        limits.minStorageBufferOffsetAlignment,
                        robustness.robustStorageBufferAccessSizeAlignment});
  }

  return result;
}

constexpr auto determineMemoryType(D3D9ConstantBufferIndex index) noexcept
  -> VkMemoryPropertyFlags {
  constexpr VkMemoryPropertyFlags kMapped =
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

  switch (index) {
    // Enable cached memory type for the miscellaneous buffers since we don't really optimize write
    // patterns there
    case D3D9ConstantBufferIndex::kVsClipPlanes:
    case D3D9ConstantBufferIndex::kVsFixedFunction:
    case D3D9ConstantBufferIndex::kVsVertexBlendData:
    case D3D9ConstantBufferIndex::kPsShared         : return kMapped | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    default                                         : return kMapped;
  }
}

auto determineDmaUsage(const SwvkDevice& device, Tristate option) noexcept -> bool {
  if (option != Tristate::kAuto) {
    return option == Tristate::kTrue;
  }

  return device.properties().core.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
}

} // namespace

D3D9ConstantBuffer::D3D9ConstantBuffer(D3D9DeviceEx& device, D3D9ConstantBufferIndex index)
    : m_device(&device)
    , m_index(index)
    , m_size(determineSize(index))
    , m_usage(determineUsage(index))
    , m_stages(determineStages(index))
    , m_align(determineAlignment(*device.getSwvkDevice(), m_usage))
    , m_memory_type(determineMemoryType(index))
    , m_use_dma(determineDmaUsage(*device.getSwvkDevice(),
                                  device.getOptions().deviceLocalConstantBuffers)) {
}

auto D3D9ConstantBuffer::alloc(VkDeviceSize size) -> dakt::span<dakt::byte> {
  if (m_cpu_buffer == nullptr) [[unlikely]] {
    createBuffer();
  }

  const VkDeviceSize Size = align(size, m_align);

  if (m_offset + Size > m_size) {
    discard(Size);
  } else {
    m_device->emitCs([cBinding = dakt::to_underlying(m_index),
                      cStages  = m_stages,
                      cOffset  = m_offset,
                      cSize    = Size](SwvkContext* context) -> void {
      context->bindUniformBufferRange(cStages, cBinding, cOffset, cSize);
    });

    setupStreamCommand(m_offset, Size, false);
  }

  const dakt::span Memory(static_cast<dakt::byte*>(m_cpu_slice->mapPtr()), m_size);
  const auto       Result  = Memory.subspan(m_offset, Size);

  m_offset                += Size;
  return Result;
}

void D3D9ConstantBuffer::discard(VkDeviceSize size) {
  Rc<SwvkResourceAllocation> slice = m_cpu_buffer->allocateStorage();

  if (slice != nullptr) [[likely]] {
    m_cpu_slice = slice;

    m_device->emitCs([cBinding   = dakt::to_underlying(m_index),
                      cStages    = m_stages,
                      cCpuBuffer = m_cpu_buffer,
                      cCpuSlice  = dakt::move(slice),
                      cSize      = size](SwvkContext* context) mutable -> void {
      context->invalidateBuffer(cCpuBuffer, dakt::move(cCpuSlice));
      context->bindUniformBufferRange(cStages, cBinding, 0U, cSize);
    });
  } else {
    // Without memory, use the old one again as soon as the GPU is done with it
    (void)m_device->waitForResource(*m_cpu_buffer, SwvkCsThread::kSynchronizeAll, 0U);

    m_device->emitCs([cBinding = dakt::to_underlying(m_index), cStages = m_stages, cSize = size](
                       SwvkContext* context) -> void {
      context->bindUniformBufferRange(cStages, cBinding, 0U, cSize);
    });
  }

  setupStreamCommand(0U, size, true);

  m_offset = 0U;
}

void D3D9ConstantBuffer::createBuffer() {
  const Rc<SwvkDevice>& device = m_device->getSwvkDevice();

  SwvkBufferCreateInfo  info   = {
   .size      = align(m_size, m_align),
   .usage     = m_usage,
   .stages    = util::pipelineStages(m_stages),
   .access    = VK_ACCESS_UNIFORM_READ_BIT,
   .debugName = "Constant buffer",
  };

  if ((m_usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) != 0U) {
    info.access |= VK_ACCESS_SHADER_READ_BIT;
  }

  if (m_use_dma) {
    // Create the CPU buffer as a pure staging buffer
    SwvkBufferCreateInfo cpuInfo  = info;
    cpuInfo.usage                 = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    cpuInfo.stages                = VK_PIPELINE_STAGE_TRANSFER_BIT;
    cpuInfo.access                = VK_ACCESS_TRANSFER_READ_BIT;

    m_cpu_buffer                  = device->createBuffer(cpuInfo, m_memory_type);

    // Create the GPU buffer as the actual uniform buffer
    info.usage                   |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    info.stages                  |= VK_PIPELINE_STAGE_TRANSFER_BIT;
    info.access                  |= VK_ACCESS_TRANSFER_WRITE_BIT;

    m_gpu_buffer                  = device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  } else {
    // Create a single buffer for both CPU writes and GPU reads
    m_cpu_buffer = device->createBuffer(info, m_memory_type);
    m_gpu_buffer = m_cpu_buffer;
  }

  m_device->emitCs([cBinding = dakt::to_underlying(m_index),
                    cStages  = m_stages,
                    cSlice = SwvkBufferSlice(m_gpu_buffer)](SwvkContext* context) mutable -> void {
    context->bindUniformBuffer(cStages, cBinding, dakt::move(cSlice));
  });

  m_cpu_slice = m_cpu_buffer->storage();
}

void D3D9ConstantBuffer::setupStreamCommand(VkDeviceSize offset, VkDeviceSize size, bool discard) {
  if (!m_use_dma) {
    return;
  }

  if (m_stream_command != nullptr && !discard) {
    // Simply adjust the data size for the existing command
    m_stream_command->size = offset + size - m_stream_command->offset;
    return;
  }

  // Need to discard GPU buffer as well so that we can safely use the asynchronous transfer queue
  // for uploads
  auto command = [cCpuBuffer = m_cpu_buffer, cGpuBuffer = m_gpu_buffer, cDiscard = discard](
                   SwvkContext* context, dakt::span<StreamCommand> ranges) -> void {
    const StreamCommand& range = ranges.front();

    if (cDiscard) {
      Rc<SwvkResourceAllocation> slice = cGpuBuffer->allocateStorage();

      if (slice == nullptr) [[unlikely]] {
        // The GPU may still read the old memory, so this copy has to be in order
        Logger::warn("D3D9ConstantBuffer: No memory, updating the constants in place");
        context->copyBuffer(cGpuBuffer, range.offset, cCpuBuffer, range.offset, range.size);
        return;
      }

      context->invalidateBuffer(cGpuBuffer, dakt::move(slice));
    }

    context->uploadBuffer(cGpuBuffer, range.offset, cCpuBuffer, range.offset, range.size);
  };

  SwvkCsDataBlock* pBlock =
    m_device->emitCsCmd<StreamCommand>(D3D9CmdType::kNone, 1U, dakt::move(command));

  m_stream_command = dakt::construct_at(static_cast<StreamCommand*>(pBlock->first()),
                                        StreamCommand{.offset = offset, .size = size});
}

DAKTLIB_END_NAMESPACE_SWVK
