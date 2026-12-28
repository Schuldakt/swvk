/// @file signal.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Collects signals to notify when a command list has been processed
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/signal.hxx>
#include <sync/signal.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

void SwvkSignalTracker::add(const Rc<sync::Signal>& signal, uint64t value) {
  const auto Existing = dakt::ranges::find(m_signals, signal, &Entry::signal);

  if (Existing != m_signals.end()) {
    // A signal must not go backwards, so only the highest value is kept
    Existing->value = dakt::max(Existing->value, value);
    return;
  }

  m_signals.push_back({.signal = signal, .value = value});
}

void SwvkSignalTracker::notify() {
  for (const Entry& entry : m_signals) {
    entry.signal->signal(entry.value);
  }
}

void SwvkSignalTracker::reset() noexcept {
  m_signals.clear();
}

DAKTLIB_END_NAMESPACE_SWVK
