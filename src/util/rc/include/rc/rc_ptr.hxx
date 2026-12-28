/// @file rc_ptr.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Intrusive smart pointer for reference-counted objects
/// @version 0.1
/// @date 2026-12-21

#ifndef SWVK_UTIL_RC_PTR_HXX
#define SWVK_UTIL_RC_PTR_HXX

#include <core/config>

#include <concepts>
#include <cstddef>
#include <functional>
#include <ostream>
#include <type_traits>
#include <utility>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace detail {

/// @brief Drops one reference to an object when it goes out of scope
///
/// Every release of an @ref Rc happens in this destructor. The Clang static analyzer cannot
/// follow a reference count and takes each release for the last one. It tells counted ownership
/// by an atomic operation in the releasing function or, where it cannot see one (the atomics of
/// Microsoft's standard library), by a destructor of a class named as a reference-counting
/// pointer. The name of this class is therefore part of how it works.
/// @tparam T Object type
template <typename T> class RefCountedPointerRelease {

  public:
    /// @param object The object to release, not null
    explicit RefCountedPointerRelease(T* object) noexcept
        : m_obj(object) {}

    ~RefCountedPointerRelease() {
      if constexpr (dakt::is_void_v<decltype(m_obj->decRef())>) {
        m_obj->decRef();
      } else {
        // Deprecated, objects should manage themselves now.
        if (!m_obj->decRef()) {
          delete m_obj;
        }
      }
    }

    RefCountedPointerRelease(const RefCountedPointerRelease&)                    = delete;
    RefCountedPointerRelease(RefCountedPointerRelease&&)                         = delete;
    auto operator=(const RefCountedPointerRelease&) -> RefCountedPointerRelease& = delete;
    auto operator=(RefCountedPointerRelease&&) -> RefCountedPointerRelease&      = delete;

  private:
    T* m_obj;
};

} // namespace detail

/// @brief Pointer for reference-counted objects
///
/// This only requires the given type to implement @c incRef and @c decRef methods that adjust the
/// reference count. Like @c std::shared_ptr, null and derived-to-base conversions are implicit and
/// taking ownership of a raw pointer is explicit: use @c Rc<T>(ptr) or @c makeRc<T>(args...).
/// @tparam T Object type
template <typename T> class Rc {
    template <typename Tx> friend class Rc;

  public:
    constexpr Rc() noexcept = default;

    // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor)
    constexpr Rc(dakt::nullptr_t) noexcept {}

    /// @brief Takes a reference to @p obj
    explicit Rc(T* obj) noexcept
        : m_obj(obj) {
      this->incRef();
    }

    Rc(const Rc& other) noexcept
        : m_obj(other.m_obj) {
      this->incRef();
    }

    template <typename Tx>
      requires dakt::convertible_to<Tx*, T*>
    // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor)
    Rc(const Rc<Tx>& other) noexcept
        : m_obj(other.m_obj) {
      this->incRef();
    }

    Rc(Rc&& other) noexcept
        : m_obj(dakt::exchange(other.m_obj, nullptr)) {}

    template <typename Tx>
      requires dakt::convertible_to<Tx*, T*>
    // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor)
    Rc(Rc<Tx>&& other) noexcept
        : m_obj(dakt::move(other).unsafeExtract()) {}

    auto operator=(dakt::nullptr_t) noexcept -> Rc& {
      this->decRef();
      m_obj = nullptr;
      return *this;
    }

    auto operator=(const Rc& other) noexcept -> Rc& {
      if (this != &other) {
        other.incRef();
        this->decRef();
        m_obj = other.m_obj;
      }
      return *this;
    }

    template <typename Tx>
      requires dakt::convertible_to<Tx*, T*>
    auto operator=(const Rc<Tx>& other) noexcept -> Rc& {
      other.incRef();
      this->decRef();
      m_obj = other.m_obj;
      return *this;
    }

    auto operator=(Rc&& other) noexcept -> Rc& {
      // Detaching first leaves the reference intact on self-move
      T* pObj = dakt::exchange(other.m_obj, nullptr);
      this->decRef();
      m_obj = pObj;
      return *this;
    }

    template <typename Tx>
      requires dakt::convertible_to<Tx*, T*>
    auto operator=(Rc<Tx>&& other) noexcept -> Rc& {
      T* pObj = dakt::move(other).unsafeExtract();
      this->decRef();
      m_obj = pObj;
      return *this;
    }

    ~Rc() { this->decRef(); }

    [[nodiscard]] auto operator*() const noexcept -> T& { return *m_obj; }
    [[nodiscard]] auto operator->() const noexcept -> T* { return m_obj; }
    [[nodiscard]] auto ptr() const noexcept -> T* { return m_obj; }

    /// @brief Compares object addresses. The reversed and @c != forms are synthesized.
    template <typename Tx>
    [[nodiscard]] auto operator==(const Rc<Tx>& other) const noexcept -> bool {
      return m_obj == other.m_obj;
    }

    template <typename Tx> [[nodiscard]] auto operator==(Tx* other) const noexcept -> bool {
      return m_obj == other;
    }

    [[nodiscard]] auto operator==(dakt::nullptr_t) const noexcept -> bool {
      return m_obj == nullptr;
    }

    explicit operator bool() const noexcept { return m_obj != nullptr; }

    /// @brief Sets pointer without acquiring a reference
    ///
    /// Must only be used when a reference has been taken via other means.
    /// @param object Object pointer
    void unsafeInsert(T* object) noexcept {
      this->decRef();
      m_obj = object;
    }

    /// @brief Extracts raw pointer
    ///
    /// Sets the smart pointer to null without decrementing the reference count. Must only be used
    /// when the reference count is decremented in some other way.
    /// @returns Pointer to owned object
    [[nodiscard]] auto unsafeExtract() noexcept -> T* { return dakt::exchange(m_obj, nullptr); }

    /// @brief Creates smart pointer without taking reference
    ///
    /// Must only be used when a reference has been obtained via other means.
    /// @param object Pointer to object to take ownership of
    [[nodiscard]] static auto unsafeCreate(T* object) noexcept -> Rc {
      Rc result;
      result.m_obj = object;
      return result;
    }

  private:
    T*                         m_obj = nullptr;

    DAKTLIB_ALWAYS_INLINE void incRef() const noexcept {
      if (m_obj != nullptr) {
        m_obj->incRef();
      }
    }

    DAKTLIB_ALWAYS_INLINE void decRef() const noexcept {
      if (m_obj != nullptr) {
        const detail::RefCountedPointerRelease<T> Release(m_obj);
      }
    }
};

/// @brief Creates an object and takes the first reference to it
/// @tparam T Object type
/// @param args Constructor arguments
template <typename T, typename... Args> [[nodiscard]] auto makeRc(Args&&... args) -> Rc<T> {
  return Rc<T>(new T(dakt::forward<Args>(args)...));
}

/// @brief Hashes the object address
struct RcHash {
    template <typename T> auto operator()(const Rc<T>& rc) const noexcept -> usize {
      return dakt::hash<T*>{}(rc.ptr());
    }
};

template <typename T> auto operator<<(dakt::ostream& os, const Rc<T>& rc) -> dakt::ostream& {
  return os << rc.ptr();
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_RC_PTR_HXX
