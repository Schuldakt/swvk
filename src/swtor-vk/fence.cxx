/// @file fence.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Timeline semaphores that command lists wait on and signal
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <log/log.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/fence.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for the error messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

SwvkFence::SwvkFence(SwvkDevice* device, const SwvkFenceCreateInfo& info)
    : m_vkd(device->vkd()) {
  auto typeInfo =
    vk::makeStruct<VkSemaphoreTypeCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO);
  typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  typeInfo.initialValue  = info.initialValue;

  auto semaphoreInfo =
    vk::makeStruct<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
  semaphoreInfo.pNext = &typeInfo;

  const VkResult Result =
    m_vkd->vkCreateSemaphore(m_vkd->device(), &semaphoreInfo, nullptr, &m_semaphore);

  if (Result != VK_SUCCESS) {
    throw SwvkError("Failed to create timeline semaphore");
  }
}

SwvkFence::~SwvkFence() {
  m_vkd->vkDestroySemaphore(m_vkd->device(), m_semaphore, nullptr);
}

auto SwvkFence::getValue() const -> uint64t {
  uint64t        value  = 0U;

  const VkResult Result = m_vkd->vkGetSemaphoreCounterValue(m_vkd->device(), m_semaphore, &value);

  if (Result != VK_SUCCESS) {
    Logger::error(str::format("Failed to query semaphore value: ", Result));
  }

  return value;
}

DAKTLIB_END_NAMESPACE_SWVK
