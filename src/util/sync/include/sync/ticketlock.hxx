/// @file ticketlock.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Fair spin lock
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SYNC_TICKETLOCK_HXX
#define SWVK_SYNC_TICKETLOCK_HXX

#include <core/config>

#include <atomic>

#include <sync/spinlock.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace sync {

/// @brief Ticket spinlock
///
/// A fair spinlock implementation that should be preferred over @ref Spinlock when one of the
/// threads accessing the lock is likely to starve another. Meets the standard @c Lockable
/// requirements.
class TicketLock {

  public:
    constexpr TicketLock() noexcept                  = default;
    ~TicketLock()                                    = default;

    TicketLock(const TicketLock&)                    = delete;
    TicketLock(TicketLock&&)                         = delete;
    auto operator=(const TicketLock&) -> TicketLock& = delete;
    auto operator=(TicketLock&&) -> TicketLock&      = delete;

    void lock() noexcept {
      const uint32t Ticket = m_counter.fetch_add(1U);

      spin(kSpinCount,
           [this, Ticket] -> bool { return m_serving.load(dakt::memory_order_acquire) == Ticket; });
    }

    void unlock() noexcept {
      const uint32t ServeNext = m_serving.load() + 1U;
      m_serving.store(ServeNext, dakt::memory_order_release);
    }

    // NOLINTNEXTLINE(readability-identifier-naming)
    [[nodiscard]] auto try_lock() noexcept -> bool {
      // Perhaps not the most useful thing ever, but if serving == counter and no other thread is
      // trying to lock, we can return immediately.
      uint32t serving = m_serving.load(dakt::memory_order_relaxed);

      return m_counter.compare_exchange_strong(
        serving, serving + 1U, dakt::memory_order_acquire, dakt::memory_order_relaxed);
    }

  private:
    static constexpr uint32t kSpinCount = 200U;

    dakt::atomic<uint32t>    m_counter  = {0U};
    dakt::atomic<uint32t>    m_serving  = {0U};
};

} // namespace sync

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SYNC_TICKETLOCK_HXX
