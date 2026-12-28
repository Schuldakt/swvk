/// @file rc.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief
/// @version 0.1
/// @date 2026-12-21

#ifndef SWVK_UTIL_RC_HXX
#define SWVK_UTIL_RC_HXX

#include <core/config>

#include <atomic>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Reference-counted object
class RcObject {

  public:
    /// @brief Increments reference count
    /// @returns New reference count
    DAKTLIB_ALWAYS_INLINE auto incRef() -> uint32t { return ++m_ref_count; }

    /// @brief Decrements reference count
    /// @returns New reference count
    DAKTLIB_ALWAYS_INLINE auto decRef() -> uint32t { return --m_ref_count; }

  private:
    dakt::atomic<uint32t> m_ref_count = {0U};
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_RC_HXX