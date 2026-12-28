/// @file signal.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Collects signals to notify when a command list has been processed
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_SIGNAL_HXX
#define SWVK_SWTOR_VK_SIGNAL_HXX

#include <core/config>

#include <vector>

#include <rc/rc_ptr.hxx>
#include <sync/signal.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Signal tracker
///
/// Each signal is tracked once, with the highest value it was added with.
class SwvkSignalTracker {

  public:
    /// @brief Adds a signal to track
    /// @param signal The signal
    /// @param value Value to signal it to
    void add(const Rc<sync::Signal>& signal, uint64t value);

    /// @brief Signals every tracked signal to its value
    void notify();

    /// @brief Forgets the tracked signals
    void reset() noexcept;

  private:
    struct Entry {
        Rc<sync::Signal> signal;
        uint64t          value = 0U;
    };

    dakt::vector<Entry> m_signals;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_SIGNAL_HXX
