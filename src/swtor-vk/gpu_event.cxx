/// @file gpu_event.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Events that the GPU signals, and the pool that recycles them
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <exception>
#include <memory>
#include <mutex>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/gpu_event.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for the error messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

SwvkGpuEvent::SwvkGpuEvent(SwvkGpuEventPool* parent)
    : m_pool(parent) {
  const auto&    vkd    = m_pool->m_vkd;

  const auto     Info   = vk::makeStruct<VkEventCreateInfo>(VK_STRUCTURE_TYPE_EVENT_CREATE_INFO);
  const VkResult Result = vkd->vkCreateEvent(vkd->device(), &Info, nullptr, &m_event);

  if (Result != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to create event: ", Result));
  }
}

SwvkGpuEvent::~SwvkGpuEvent() {
  const auto& vkd = m_pool->m_vkd;
  vkd->vkDestroyEvent(vkd->device(), m_event, nullptr);
}

void SwvkGpuEvent::free() {
  // Runs in the destructor of the last reference, which cannot pass on a failed allocation
  try {
    m_pool->freeEvent(dakt::unique_ptr<SwvkGpuEvent>(this));
  } catch (...) {
    dakt::terminate();
  }
}

SwvkEvent::SwvkEvent(Rc<SwvkDevice> device)
    : m_device(dakt::move(device)) {
}

SwvkEvent::~SwvkEvent() = default;

auto SwvkEvent::test() -> SwvkGpuEventStatus {
  const dakt::scoped_lock Lock(m_mutex);

  if (m_status == VK_EVENT_SET) {
    return SwvkGpuEventStatus::kSignaled;
  }

  if (m_gpu_event == nullptr) {
    return SwvkGpuEventStatus::kInvalid;
  }

  // Query current event status and recycle it as soon as a signal is observed
  const auto& vkd = m_device->vkd();

  m_status        = vkd->vkGetEventStatus(vkd->device(), m_gpu_event->handle());

  switch (m_status) {
    case VK_EVENT_SET  : m_gpu_event = nullptr; return SwvkGpuEventStatus::kSignaled;
    case VK_EVENT_RESET: return SwvkGpuEventStatus::kPending;
    default            : return SwvkGpuEventStatus::kInvalid;
  }
}

void SwvkEvent::assignGpuEvent(Rc<SwvkGpuEvent> event) {
  const dakt::scoped_lock Lock(m_mutex);

  m_gpu_event = dakt::move(event);
  m_status    = VK_NOT_READY;
}

SwvkGpuEventPool::SwvkGpuEventPool(const SwvkDevice* device)
    : m_vkd(device->vkd()) {
}

SwvkGpuEventPool::~SwvkGpuEventPool() = default;

auto SwvkGpuEventPool::allocEvent() -> Rc<SwvkGpuEvent> {
  const dakt::scoped_lock Lock(m_mutex);

  Rc<SwvkGpuEvent>        event;

  if (m_free_events.empty()) {
    event = makeRc<SwvkGpuEvent>(this);
  } else {
    event = Rc<SwvkGpuEvent>(m_free_events.back().release());
    m_free_events.pop_back();
  }

  m_vkd->vkResetEvent(m_vkd->device(), event->handle());
  return event;
}

void SwvkGpuEventPool::freeEvent(dakt::unique_ptr<SwvkGpuEvent> event) {
  const dakt::scoped_lock Lock(m_mutex);
  m_free_events.push_back(dakt::move(event));
}

DAKTLIB_END_NAMESPACE_SWVK
