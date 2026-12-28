/// @file lazy.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Object that is created the first time it is asked for
/// @version 0.1
/// @date 2026-12-24

#ifndef SWVK_UTIL_LAZY_HXX
#define SWVK_UTIL_LAZY_HXX

#include <core/config>

#include <atomic>
#include <memory>
#include <mutex>
#include <utility>

#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Lazy-initialized object
///
/// Creates an object on demand with the given constructor arguments. Safe to use from several
/// threads: the object is created exactly once.
/// @tparam T Object type
template <typename T> class Lazy {

  public:
    /// @brief Returns the object, creating it first if it does not exist yet
    /// @param args Constructor arguments. Only used by the call that creates the object.
    template <typename... Args> [[nodiscard]] auto get(Args&&... args) -> T& {
      // Published only after construction, so a reader never sees a half-built object
      if (T* pObject = m_published.load(dakt::memory_order_acquire); pObject != nullptr)
        [[likely]] {
        return *pObject;
      }

      const dakt::scoped_lock Lock(m_mutex);

      if (m_object == nullptr) {
        m_object = dakt::make_unique<T>(dakt::forward<Args>(args)...);
        m_published.store(m_object.get(), dakt::memory_order_release);
      }

      return *m_object;
    }

  private:
    Mutex               m_mutex;
    dakt::unique_ptr<T> m_object;
    dakt::atomic<T*>    m_published = {nullptr};
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_LAZY_HXX
