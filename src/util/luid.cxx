/// @file luid.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Adapter LUID lookup
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <format>
#include <mutex>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <util/luid.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Creates an identifier that is unique until the system restarts
/// @returns Whether an identifier was created
auto allocateLuid(LUID& luid) noexcept -> bool {
  return ::AllocateLocallyUniqueId(&luid) != 0;
}

} // namespace

auto getAdapterLUID(UINT adapter) -> LUID {
  static Mutex              mutex;
  static dakt::vector<LUID> luids;

  const dakt::scoped_lock   Lock(mutex);

  // Adapters get their identifiers in index order, the first time each one is asked for
  while (luids.size() <= adapter) {
    LUID luid = {};

    if (!allocateLuid(luid)) {
      Logger::error("Failed to allocate LUID");
    }

    Logger::info(
      dakt::format("Adapter LUID {}: {:x}:{:x}", luids.size(), luid.HighPart, luid.LowPart));

    luids.push_back(luid);
  }

  return luids[adapter];
}

DAKTLIB_END_NAMESPACE_SWVK
