/// @file scoped.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Recursive device lock that can be switched off and its guard
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <atomic>

#include <sync/scoped.hxx>
#include <sync/spinlock.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace sync {

auto ScopedDeviceLock::lockContested(uint32t threadId) noexcept -> ScopedDeviceGuard {
  constexpr uint32t kSpinCount = 2'000U;

  // Spin until we can take ownership of the lock.
  spin(kSpinCount, [this, threadId] -> bool {
    uint32t expected = 0U;
    return m_owner.compare_exchange_weak(expected, threadId, dakt::memory_order_acquire);
  });

  return ScopedDeviceGuard(this);
}

} // namespace sync

DAKTLIB_END_NAMESPACE_SWVK
