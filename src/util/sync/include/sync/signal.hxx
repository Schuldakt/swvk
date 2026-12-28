/// @file signal.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief CPU-side fences that threads signal and wait on
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SYNC_SIGNAL_HXX
#define SWVK_SYNC_SIGNAL_HXX

#include <core/config>

#include <atomic>
#include <mutex>
#include <utility>

#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace sync {

/// @brief Signal
///
/// Interface for a CPU-side fence. Can be signaled to a given value, and any thread waiting for a
/// lower value will be woken up.
class Signal : public RcObject {

  public:
    Signal()                                            = default;
    virtual ~Signal()                                   = default;

    Signal(const Signal&)                               = delete;
    Signal(Signal&&)                                    = delete;
    auto operator=(const Signal&) -> Signal&            = delete;
    auto operator=(Signal&&) -> Signal&                 = delete;

    /// @returns Last signaled value
    [[nodiscard]] virtual auto value() const -> uint64t = 0;

    /// @brief Notifies signal
    ///
    /// Wakes up all threads currently waiting for a value lower than @p value. Note that @p value
    /// must monotonically increase.
    /// @param value Value to signal to
    virtual void signal(uint64t value)                  = 0;

    /// @brief Waits for signal
    ///
    /// Blocks the calling thread until another thread signals it with a value equal to or greater
    /// than @p value.
    /// @param value The value to wait for
    virtual void wait(uint64t value)                    = 0;
};

/// @brief Sync point
///
/// Convenience class that stores a sync object and a value to wait on.
class SyncPoint {

  public:
    SyncPoint() noexcept = default;

    SyncPoint(Rc<Signal> signal, uint64t value) noexcept
        : m_signal(dakt::move(signal))
        , m_value(value) {}

    /// @brief Waits for the signal to reach the stored value, once
    void synchronize() {
      if (m_signal) {
        m_signal->wait(m_value);
        m_signal = nullptr;
      }
    }

  private:
    Rc<Signal> m_signal;
    uint64t    m_value = 0U;
};

/// @brief Fence
///
/// Simple CPU-side fence.
class Fence final : public Signal {

  public:
    Fence() noexcept = default;

    explicit Fence(uint64t value) noexcept
        : m_value(value) {}

    [[nodiscard]] auto value() const -> uint64t override {
      return m_value.load(dakt::memory_order_acquire);
    }

    void signal(uint64t value) override {
      const dakt::scoped_lock Lock(m_mutex);
      m_value.store(value, dakt::memory_order_release);
      m_cond.notifyAll();
    }

    void wait(uint64t value) override {
      if (value <= m_value.load(dakt::memory_order_acquire)) {
        return;
      }

      ConditionVariable::Lock lock(m_mutex);
      m_cond.wait(
        lock, [this, value] -> bool { return value <= m_value.load(dakt::memory_order_acquire); });
    }

  private:
    dakt::atomic<uint64t> m_value = {0U};
    Mutex                 m_mutex;
    ConditionVariable     m_cond;
};

} // namespace sync

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SYNC_SIGNAL_HXX
