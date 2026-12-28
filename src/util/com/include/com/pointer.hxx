/// @file pointer.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Smart pointer for COM objects
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_COM_POINTER_HXX
#define SWVK_COM_POINTER_HXX

#include <core/config>

#include <cstddef>
#include <memory>
#include <utility>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Increment public ref count
///
/// If the pointer is not @c nullptr, this calls @c AddRef for the given object.
/// @returns Pointer to the object
template <typename T> auto ref(T* object) -> T* {
  if (object != nullptr) {
    object->AddRef();
  }

  return object;
}

namespace detail {

/// @brief Drops one reference to a COM object when it goes out of scope
///
/// Every release of a @ref Com happens in this destructor, for the reason given at
/// @ref RefCountedPointerRelease in <rc/rc_ptr.hxx>: the class name tells the static analyzer
/// that the release is one of a reference-counting pointer.
/// @tparam T Object type
/// @tparam Public Whether the reference is a public or a private one
template <typename T, bool Public> class ComRefPointerRelease {

  public:
    /// @param object The object to release, not null
    explicit ComRefPointerRelease(T* object) noexcept
        : m_ptr(object) {}

    ~ComRefPointerRelease() {
      if constexpr (Public) {
        m_ptr->Release();
      } else {
        m_ptr->releasePrivate();
      }
    }

    ComRefPointerRelease(const ComRefPointerRelease&)                    = delete;
    ComRefPointerRelease(ComRefPointerRelease&&)                         = delete;
    auto operator=(const ComRefPointerRelease&) -> ComRefPointerRelease& = delete;
    auto operator=(ComRefPointerRelease&&) -> ComRefPointerRelease&      = delete;

  private:
    T* m_ptr;
};

} // namespace detail

/// @brief COM pointer
///
/// Implements automatic reference counting for COM objects. Like @ref Rc, taking ownership of a
/// raw pointer is explicit and null is implicit.
/// @tparam T Object type
/// @tparam Public Whether the pointer holds a public reference (@c AddRef / @c Release) or a
///                private one (@c addRefPrivate / @c releasePrivate of @ref ComObject)
template <typename T, bool Public = true> class Com {
    template <typename Tx, bool PublicX> friend class Com;

  public:
    constexpr Com() noexcept = default;

    // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor)
    constexpr Com(dakt::nullptr_t) noexcept {}

    /// @brief Takes a reference to @p object
    explicit Com(T* object)
        : m_ptr(object) {
      this->incRef();
    }

    Com(const Com& other)
        : m_ptr(other.m_ptr) {
      this->incRef();
    }

    Com(Com&& other) noexcept
        : m_ptr(dakt::exchange(other.m_ptr, nullptr)) {}

    auto operator=(T* object) -> Com& {
      // Prevents the destruction of private Com objects during self-assignment
      if (m_ptr != object) [[likely]] {
        this->decRef();
        m_ptr = object;
        this->incRef();
      }

      return *this;
    }

    auto operator=(const Com& other) -> Com& {
      // operator& is overloaded, so the address has to come from addressof
      if (this != dakt::addressof(other)) {
        other.incRef();
        this->decRef();
        m_ptr = other.m_ptr;
      }

      return *this;
    }

    auto operator=(Com&& other) noexcept -> Com& {
      // Detaching first leaves the reference intact on self-move
      T* pObject = dakt::exchange(other.m_ptr, nullptr);
      this->decRef();
      m_ptr = pObject;
      return *this;
    }

    auto operator=(dakt::nullptr_t) -> Com& {
      this->decRef();
      m_ptr = nullptr;
      return *this;
    }

    ~Com() {
      this->decRef();
      m_ptr = nullptr;
    }

    [[nodiscard]] auto operator->() const noexcept -> T* { return m_ptr; }

    /// @brief Address of the stored pointer, for COM functions that return an object through a
    ///        @c T** parameter. The pointer should be null: whatever is stored is overwritten
    ///        without being released.
    [[nodiscard]] auto operator&() noexcept -> T** { return &m_ptr; }
    [[nodiscard]] auto operator&() const noexcept -> T* const* { return &m_ptr; }

    /// @brief Compares object addresses. The reversed and @c != forms are synthesized.
    template <bool PublicX>
    [[nodiscard]] auto operator==(const Com<T, PublicX>& other) const noexcept -> bool {
      return m_ptr == other.m_ptr;
    }

    [[nodiscard]] auto operator==(const T* other) const noexcept -> bool { return m_ptr == other; }

    [[nodiscard]] auto operator==(dakt::nullptr_t) const noexcept -> bool {
      return m_ptr == nullptr;
    }

    /// @returns The pointer, with an added public reference that the caller owns
    [[nodiscard]] auto ref() const -> T* { return swvk::ref(m_ptr); }

    [[nodiscard]] auto ptr() const noexcept -> T* { return m_ptr; }

    /// @returns A pointer to the same object that holds a public reference
    [[nodiscard]] auto pubRef() const -> Com<T, true> { return Com<T, true>(m_ptr); }

    /// @returns A pointer to the same object that holds a private reference
    [[nodiscard]] auto prvRef() const -> Com<T, false> { return Com<T, false>(m_ptr); }

    explicit           operator bool() const noexcept { return m_ptr != nullptr; }

  private:
    T*   m_ptr = nullptr;

    void incRef() const {
      if (m_ptr != nullptr) {
        if constexpr (Public) {
          m_ptr->AddRef();
        } else {
          m_ptr->addRefPrivate();
        }
      }
    }

    void decRef() const {
      if (m_ptr != nullptr) {
        const detail::ComRefPointerRelease<T, Public> Release(m_ptr);
      }
    }
};

/// @brief Creates a COM object and takes the first public reference to it
/// @tparam T Object type
/// @param args Constructor arguments
template <typename T, typename... Args> [[nodiscard]] auto makeCom(Args&&... args) -> Com<T> {
  return Com<T>(new T(dakt::forward<Args>(args)...));
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_COM_POINTER_HXX
