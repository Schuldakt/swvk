/// @file guid.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief GUID formatting and bookkeeping for unsupported interface queries
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <format>
#include <mutex>
#include <ostream>
#include <unordered_set>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <log/log.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief The object GUID and the requested GUID of one failed query
struct GuidPair {
    IID  object;
    IID  requested;

    auto operator==(const GuidPair& other) const -> bool {
      return object == other.object && requested == other.requested;
    }
};

struct GuidPairHash {
    auto operator()(const GuidPair& pair) const noexcept -> usize {
      return usize{pair.object.Data1} ^ usize { pair.requested.Data1 };
    }
};

} // namespace

auto logQueryInterfaceError(REFIID objectGuid, REFIID requestedGuid) -> bool {
  static Mutex                                       mutex;
  static dakt::unordered_set<GuidPair, GuidPairHash> logged;

  if (Logger::logLevel() > LogLevel::kWarn) {
    return false;
  }

  const dakt::scoped_lock Lock(mutex);
  return logged.insert({.object = objectGuid, .requested = requestedGuid}).second;
}

DAKTLIB_END_NAMESPACE_SWVK

auto operator<<(dakt::ostream& os, REFIID guid) -> dakt::ostream& {
  // Indices of the eight trailing bytes
  constexpr usize kByte4 = 4U;
  constexpr usize kByte5 = 5U;
  constexpr usize kByte6 = 6U;
  constexpr usize kByte7 = 7U;

  return os << dakt::format(
           "{:08x}-{:04x}-{:04x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}",
           guid.Data1,
           guid.Data2,
           guid.Data3,
           guid.Data4[0],
           guid.Data4[1],
           guid.Data4[2],
           guid.Data4[3],
           guid.Data4[kByte4],
           guid.Data4[kByte5],
           guid.Data4[kByte6],
           guid.Data4[kByte7]);
}
