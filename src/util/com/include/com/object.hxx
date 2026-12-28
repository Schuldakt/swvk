/// @file object.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Reference-counted base classes for COM objects
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_COM_OBJECT_HXX
#define SWVK_COM_OBJECT_HXX

#include <core/config>

#include <atomic>

#include <com/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Reference-counted COM object
///
/// This can serve as a templated base class for most COM objects. It implements @c AddRef and
/// @c Release from @c IUnknown, and provides methods to increment and decrement private
/// references which are not visible to the application.
///
/// Having two reference counters is sadly necessary in order to not break games which steal
/// internal references if the reference count of an object is greater than they expect. The
/// implementation sometimes requires holding on to objects which the application wants to delete.
///
/// The object deletes itself when the last private reference goes away. The public references
/// together hold one private reference.
/// @tparam Base COM interface the object implements
template <typename Base> class ComObject : public Base {

  public:
    ComObject()                                                      = default;
    virtual ~ComObject()                                             = default;

    ComObject(const ComObject&)                                      = delete;
    ComObject(ComObject&&)                                           = delete;
    auto                   operator=(const ComObject&) -> ComObject& = delete;
    auto                   operator=(ComObject&&) -> ComObject&      = delete;

    auto STDMETHODCALLTYPE AddRef() -> ULONG override {
      const uint32t RefCount = m_ref_count++;

      if (RefCount == 0U) [[unlikely]] {
        addRefPrivate();
      }

      return RefCount + 1U;
    }

    auto STDMETHODCALLTYPE Release() -> ULONG override {
      const uint32t RefCount = --m_ref_count;

      if (RefCount == 0U) [[unlikely]] {
        releasePrivate();
      }

      return RefCount;
    }

    /// @brief Takes a private reference
    ///
    /// Virtual, so that an object which is a part of another one can forward its references to it.
    virtual void addRefPrivate() noexcept { ++m_ref_private; }

    /// @brief Releases a private reference, and destroys the object if it was the last one
    virtual void releasePrivate() {
      const uint32t RefPrivate = --m_ref_private;

      if (RefPrivate == 0U) [[unlikely]] {
        // Keeps the count away from zero, so that a reference taken and released while the
        // object is being destroyed cannot destroy it a second time
        m_ref_private += kDestroyingBit;
        delete this;
      }
    }

    [[nodiscard]] auto privateRefCount() const noexcept -> ULONG { return m_ref_private.load(); }

    /// @returns Whether anything, public or private, still refers to the object
    [[nodiscard]] auto hasLiveReferences() const noexcept -> bool {
      return (m_ref_count.load() | (m_ref_private.load() & ~kDestroyingBit)) != 0U;
    }

  protected:
    /// @brief The public reference count, for subclasses that implement their own @c AddRef and
    ///        @c Release
    [[nodiscard]] auto refCount() noexcept -> dakt::atomic<uint32t>& { return m_ref_count; }

    /// @copydoc refCount()
    [[nodiscard]] auto refCount() const noexcept -> const dakt::atomic<uint32t>& {
      return m_ref_count;
    }

  private:
    /// Set in the private count while the destructor runs
    static constexpr uint32t kDestroyingBit = 0x80000000U;

    dakt::atomic<uint32t>    m_ref_count    = {0U};
    dakt::atomic<uint32t>    m_ref_private  = {0U};
};

/// @brief Clamped, reference-counted COM object
///
/// This version of ComObject ensures that the reference count does not wrap around if a release
/// happens at zero: a @c Release at a count of 0 leaves it at 0. This is a notable quirk of
/// D3D9's COM implementation and is relied upon by some games.
/// @tparam Base COM interface the object implements
template <typename Base> class ComObjectClamp : public ComObject<Base> {

  public:
    auto STDMETHODCALLTYPE Release() -> ULONG override {
      ULONG refCount = this->refCount();

      if (refCount != 0U) [[likely]] {
        this->refCount()--;
        refCount--;

        if (refCount == 0U) {
          this->releasePrivate();
        }
      }

      return refCount;
    }
};

/// @brief Clears a COM out-parameter, if there is one
/// @param ptr Address of the pointer the caller wants filled in, may be @c nullptr
template <typename T> constexpr void initReturnPtr(T** ptr) noexcept {
  if (ptr != nullptr) {
    *ptr = nullptr;
  }
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_COM_OBJECT_HXX
