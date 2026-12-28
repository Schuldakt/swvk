/// @file recycler.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Keeps a few objects around for reuse instead of destroying them
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_RECYCLER_HXX
#define SWVK_SWTOR_VK_RECYCLER_HXX

#include <core/config>

#include <array>
#include <mutex>
#include <span>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Object recycler
///
/// Implements a thread-safe buffer that can store up to a given number of objects of a certain
/// type. This way, objects can be reused and reset instead of being destroyed and created anew.
/// @tparam T Type of the objects to store
/// @tparam N Maximum number of objects to store
template <typename T, usize N> class SwvkRecycler {

  public:
    /// @brief Retrieves an object
    ///
    /// Returns an object that was returned to the recycler earlier, or creates a new one if none
    /// is available.
    /// @param args Constructor arguments, only used when a new object is created
    template <typename... Args> [[nodiscard]] auto retrieveObject(Args&&... args) -> Rc<T> {
      const dakt::scoped_lock Lock(m_mutex);

      if (m_index == 0U) {
        return makeRc<T>(dakt::forward<Args>(args)...);
      }

      m_index -= 1U;
      return dakt::exchange(dakt::span(m_objects)[m_index], Rc<T>());
    }

    /// @brief Returns an object to the recycler
    ///
    /// If the buffer is full, the object will be destroyed once the last reference runs out of
    /// scope. No further action needs to be taken in this case.
    /// @param object The object to return
    void returnObject(const Rc<T>& object) {
      const dakt::scoped_lock Lock(m_mutex);

      if (m_index < N) {
        // Through a span: indexing the array directly is reserved for constant indices
        const dakt::span Objects(m_objects);
        Objects[m_index]  = object;
        m_index          += 1U;
      }
    }

  private:
    Mutex                 m_mutex;
    dakt::array<Rc<T>, N> m_objects;
    usize                 m_index = 0U;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_RECYCLER_HXX
