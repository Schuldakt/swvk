/// @file singleton.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shared object that lives while it has users
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_UTIL_SINGLETON_HXX
#define SWVK_UTIL_SINGLETON_HXX

#include <core/config>

#include <mutex>

#include <rc/rc_ptr.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Singleton helper
///
/// Manages a dynamically created object that exists from the first @ref acquire to the matching
/// last @ref release.
/// @tparam T Reference-counted object type
template <typename T> class Singleton {

  public:
    /// @brief Adds a user and creates the object if there was none
    /// @param constantArgs Constructor arguments. Only used when the object is created, so every
    ///                     caller has to pass the same values.
    /// @returns The shared object
    template <typename... Args> [[nodiscard]] auto acquire(Args... constantArgs) -> Rc<T> {
      const dakt::scoped_lock Lock(m_mutex);

      if (m_use_count == 0U) {
        m_object = makeRc<T>(constantArgs...);
      }

      // Not a user if the constructor has thrown
      m_use_count++;
      return m_object;
    }

    /// @brief Removes a user and lets go of the object when it was the last one
    void release() {
      const dakt::scoped_lock Lock(m_mutex);

      if (--m_use_count == 0U) {
        m_object = nullptr;
      }
    }

  private:
    Mutex m_mutex;
    usize m_use_count = 0U;
    Rc<T> m_object;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_SINGLETON_HXX
