/// @file spinlock.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Spin-wait loop and a low-overhead spin lock
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SYNC_SPINLOCK_HXX
#define SWVK_SYNC_SPINLOCK_HXX

#include <core/config>

#include <atomic>
#include <concepts>

#include <util/thread.hxx>

#include <immintrin.h>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace sync {

/// @brief Tells the CPU that the caller is in a spin-wait loop
DAKTLIB_ALWAYS_INLINE inline void pause() noexcept {
  _mm_pause();
}

/// @brief Generic spin function
///
/// Blocks the calling thread until a condition becomes @c true, yielding the thread every few
/// iterations.
/// @param spinCount Number of probes between each yield
/// @param fn Condition to test
template <typename Fn>
  requires dakt::predicate<const Fn&>
void spin(uint32t spinCount, const Fn& fn) {
  while (!fn()) [[unlikely]] {
    for (uint32t i = 1U; i < spinCount; i++) {
      pause();

      if (fn()) {
        return;
      }
    }

    this_thread::yield();
  }
}

/// @brief Spin lock
///
/// A low-overhead spin lock which can be used to protect data structures for a short duration in
/// case the structure is not likely contested. Meets the standard @c Lockable requirements.
class Spinlock {

  public:
    constexpr Spinlock() noexcept                = default;
    ~Spinlock()                                  = default;

    Spinlock(const Spinlock&)                    = delete;
    Spinlock(Spinlock&&)                         = delete;
    auto operator=(const Spinlock&) -> Spinlock& = delete;
    auto operator=(Spinlock&&) -> Spinlock&      = delete;

    void lock() noexcept {
      spin(kSpinCount, [this] -> bool { return try_lock(); });
    }

    void unlock() noexcept { m_lock.store(0U, dakt::memory_order_release); }

    // NOLINTNEXTLINE(readability-identifier-naming)
    [[nodiscard]] auto try_lock() noexcept -> bool {
      // Reading first avoids taking the cache line exclusively while the lock is held
      return m_lock.load() == 0U && m_lock.exchange(1U, dakt::memory_order_acquire) == 0U;
    }

  private:
    static constexpr uint32t kSpinCount = 200U;

    dakt::atomic<uint32t>    m_lock     = {0U};
};

} // namespace sync

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SYNC_SPINLOCK_HXX
