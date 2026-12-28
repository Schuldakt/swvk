/// @file descriptor_pool.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Descriptor set allocator of the legacy binding model
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <mutex>
#include <span>

#include <swtor-vk/descriptor_pool.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/stats.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for the error messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Number of descriptor sets per pool
constexpr uint32t kMaxSets = 1'024U;

// Samplers and uniform buffers may be special on some implementations so we should allocate space
// for a reasonable number of both, but assume that all other descriptor types share pool memory.
constexpr auto kPoolSizes  = dakt::to_array<VkDescriptorPoolSize>({
 {       .type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  .descriptorCount = kMaxSets / 2U},
 {       .type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  .descriptorCount = kMaxSets / 4U},
 {.type = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,  .descriptorCount = kMaxSets / 2U},
 {.type = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,  .descriptorCount = kMaxSets / 4U},
 {      .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,  .descriptorCount = kMaxSets * 2U},
 {      .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,  .descriptorCount = kMaxSets / 2U},
 {    .type = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, .descriptorCount = kMaxSets / 64U},
});

} // namespace

SwvkDescriptorPool::SwvkDescriptorPool(SwvkDevice* device)
    : m_device(device) {
}

SwvkDescriptorPool::~SwvkDescriptorPool() {
  const auto& vkd = m_device->vkd();

  for (const DescriptorPool& pool : m_pools) {
    vkd->vkDestroyDescriptorPool(vkd->device(), pool.pool, nullptr);
  }

  // Counters wrap around, so this subtracts
  m_device->addStatCtr(SwvkStatCounter::kDescriptorPoolCount, uint64t{0U} - m_pools.size());
}

void SwvkDescriptorPool::alloc(uint64t                     trackingId,
                               const SwvkPipelineLayout*   layout,
                               uint32t                     setMask,
                               dakt::span<VkDescriptorSet> sets) {
  for (const uint32t SetIndex : bit::BitMask(setMask)) {
    sets[SetIndex] = alloc(trackingId, layout->getDescriptorSetLayout(SetIndex));
  }
}

auto SwvkDescriptorPool::alloc(uint64t trackingId, const SwvkDescriptorSetLayout* layout)
  -> VkDescriptorSet {
  return alloc(trackingId, layout->getSetLayout());
}

auto SwvkDescriptorPool::alloc(uint64t trackingId, VkDescriptorSetLayout layout)
  -> VkDescriptorSet {
  const auto&     vkd = m_device->vkd();

  VkResult        vr  = VK_ERROR_OUT_OF_POOL_MEMORY;
  VkDescriptorSet Set = VK_NULL_HANDLE;

  auto            info =
    vk::makeStruct<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
  info.descriptorPool     = m_pool.pool.pool;
  info.descriptorSetCount = 1U;
  info.pSetLayouts        = &layout;

  if (info.descriptorPool != VK_NULL_HANDLE) [[likely]] {
    vr = vkd->vkAllocateDescriptorSets(vkd->device(), &info, &Set);
  }

  if (vr != VK_SUCCESS) [[unlikely]] {
    m_pool              = getNextPool();

    info.descriptorPool = m_pool.pool.pool;
    vr                  = vkd->vkAllocateDescriptorSets(vkd->device(), &info, &Set);

    if (vr != VK_SUCCESS) {
      throw SwvkError(str::format("Failed to allocate descriptor set: ", vr));
    }
  }

  m_pool.pool.trackingId  = trackingId;

  m_sets_allocated       += 1U;
  return Set;
}

void SwvkDescriptorPool::notifyCompletion(uint64t trackingId) {
  constexpr usize kEmbeddedCompleted = 16U;

  struct CompletedPool {
      usize            index = 0U;
      VkDescriptorPool pool  = VK_NULL_HANDLE;
  };

  SmallVector<CompletedPool, kEmbeddedCompleted> pools;

  {
    const dakt::scoped_lock Lock(m_mutex);

    for (usize i = 0U; i < m_pools.size(); i++) {
      const DescriptorPool& pool = m_pools[i];

      if (trackingId >= pool.trackingId && pool.status == Status::kInFlight) {
        pools.push_back({.index = i, .pool = pool.pool});
      }
    }
  }

  if (pools.empty()) {
    return;
  }

  // Resetting can take a while, so allocations are not blocked by it
  const auto& vkd = m_device->vkd();

  for (const CompletedPool& pool : pools) {
    vkd->vkResetDescriptorPool(vkd->device(), pool.pool, 0U);
  }

  const dakt::scoped_lock Lock(m_mutex);

  for (const CompletedPool& pool : pools) {
    m_pools[pool.index].status = Status::kReset;
  }
}

void SwvkDescriptorPool::updateStats(SwvkStatCounters& counters) {
  counters.addCtr(SwvkStatCounter::kDescriptorSetCount, m_sets_allocated);
  m_sets_allocated = 0U;
}

auto SwvkDescriptorPool::getNextPool() -> CurrentPool {
  const dakt::scoped_lock Lock(m_mutex);

  // Commit current pool and mark as in flight
  if (m_pool.pool.pool != VK_NULL_HANDLE) {
    m_pools[m_pool.index]        = m_pool.pool;
    m_pools[m_pool.index].status = Status::kInFlight;
  }

  // Find available pool that's not in use
  for (usize i = 0U; i < m_pools.size(); i++) {
    if (m_pools[i].status == Status::kReset) {
      m_pools[i].status = Status::kInUse;
      return {.index = i, .pool = m_pools[i]};
    }
  }

  // Create new pool as necessary. The list only grows once that has succeeded, or a later call
  // would find an entry without a pool and use it.
  const DescriptorPool Pool = {.pool = createDescriptorPool(), .status = Status::kInUse};
  m_pools.push_back(Pool);

  return {.index = m_pools.size() - 1U, .pool = Pool};
}

auto SwvkDescriptorPool::createDescriptorPool() const -> VkDescriptorPool {
  const auto& vkd = m_device->vkd();

  auto        info =
    vk::makeStruct<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
  info.maxSets            = kMaxSets;
  info.poolSizeCount      = static_cast<uint32t>(kPoolSizes.size());
  info.pPoolSizes         = kPoolSizes.data();

  VkDescriptorPool Pool   = VK_NULL_HANDLE;

  const VkResult   Result = vkd->vkCreateDescriptorPool(vkd->device(), &info, nullptr, &Pool);

  if (Result != VK_SUCCESS) {
    throw SwvkError(str::format("Failed create descriptor pool: ", Result));
  }

  m_device->addStatCtr(SwvkStatCounter::kDescriptorPoolCount, 1U);
  return Pool;
}

DAKTLIB_END_NAMESPACE_SWVK
