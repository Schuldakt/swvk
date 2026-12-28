/// @file scoped.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Recursive device lock that can be switched off and its guard
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SYNC_SCOPED_HXX
#define SWVK_SYNC_SCOPED_HXX

#include <core/config>

#include <atomic>
#include <utility>

#include <util/math.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace sync {

class ScopedDeviceLock;

/// @brief Scoped recursive spinlock guard
///
/// Releases the lock it was created for when it goes out of scope. An empty guard does nothing.
class ScopedDeviceGuard {

  public:
    constexpr ScopedDeviceGuard() noexcept = default;

    explicit constexpr ScopedDeviceGuard(ScopedDeviceLock* lock) noexcept
        : m_lock(lock) {}

    constexpr ScopedDeviceGuard(ScopedDeviceGuard&& other) noexcept
        : m_lock(dakt::exchange(other.m_lock, nullptr)) {}

    auto operator=(ScopedDeviceGuard&& other) noexcept -> ScopedDeviceGuard& {
      ScopedDeviceLock* pLock = dakt::exchange(other.m_lock, nullptr);
      unlock();
      m_lock = pLock;
      return *this;
    }

    ScopedDeviceGuard(const ScopedDeviceGuard&)                    = delete;
    auto operator=(const ScopedDeviceGuard&) -> ScopedDeviceGuard& = delete;

    ~ScopedDeviceGuard() { unlock(); }

  private:
    ScopedDeviceLock* m_lock = nullptr;

    void              unlock() noexcept;
};

/// @brief Scoped recursive spinlock
///
/// Implements a low-overhead recursive spinlock that can be conditionally enabled, and supports
/// use cases where locks are guaranteed to be released in the same order they are taken. This
/// allows us to avoid atomics on unlock, unlike regular recursive locks.
class ScopedDeviceLock {
    friend ScopedDeviceGuard;

  public:
    /// @param enableProtection Whether the lock does anything. If @c false, @ref acquire always
    ///                         returns an empty guard.
    explicit ScopedDeviceLock(bool enableProtection) noexcept
        : m_enable(enableProtection) {}

    /// @brief Takes the lock for the calling thread
    /// @returns Guard that releases the lock, or an empty guard if the thread already holds it
    [[nodiscard]] auto acquire() noexcept -> ScopedDeviceGuard {
      if (!m_enable) [[likely]] {
        return {};
      }

      // Try to take ownership of the lock
      uint32t       expected = 0U;
      const uint32t ThreadId = this_thread::getId();

      if (m_owner.compare_exchange_weak(expected, ThreadId, dakt::memory_order_acquire))
        [[likely]] {
        return ScopedDeviceGuard(this);
      }

      // Current thread already holds lock. We know the lock guard that set the owner will be
      // unlocked *after* this one.
      if (expected == ThreadId) {
        return {};
      }

      // Slow path
      return lockContested(ThreadId);
    }

  private:
    alignas(kCacheLineSize) dakt::atomic<uint32t> m_owner = {0U};
    bool               m_enable                           = false;

    [[nodiscard]] auto lockContested(uint32t threadId) noexcept -> ScopedDeviceGuard;

    void               unlock() noexcept { m_owner.store(0U); }
};

inline void ScopedDeviceGuard::unlock() noexcept {
  if (m_lock != nullptr) {
    m_lock->unlock();
  }
}

} // namespace sync

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SYNC_SCOPED_HXX
