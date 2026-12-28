/// @file small_vector.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Vector with embedded storage for a given number of elements
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_UTIL_SMALL_VECTOR_HXX
#define SWVK_UTIL_SMALL_VECTOR_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <cstddef>
#include <exception>
#include <initializer_list>
#include <iterator>
#include <memory_resource>
#include <utility>
#include <vector>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace detail {

/// @brief Memory resource with one embedded block
///
/// Serves the allocation that follows a call to @ref offer from a buffer inside the object, if
/// it fits, and everything else from the heap. The owner makes the offer right before the
/// allocation it wants in the block, since a container may allocate more than its elements:
/// debug builds of some standard libraries also allocate bookkeeping data.
/// @tparam Size Size of the embedded block in bytes
/// @tparam Align Alignment of the embedded block
template <usize Size, usize Align>
class EmbeddedResource final : public dakt::pmr::memory_resource {

  public:
    EmbeddedResource() noexcept                                  = default;
    ~EmbeddedResource() final                                    = default;

    // The addresses it hands out point into the object itself
    EmbeddedResource(const EmbeddedResource&)                    = delete;
    EmbeddedResource(EmbeddedResource&&)                         = delete;
    auto operator=(const EmbeddedResource&) -> EmbeddedResource& = delete;
    auto operator=(EmbeddedResource&&) -> EmbeddedResource&      = delete;

    /// @returns Whether @p ptr is the embedded block
    [[nodiscard]] auto owns(const void* ptr) const noexcept -> bool {
      return ptr == m_buffer.data();
    }

    /// @brief Lets the next allocation use the embedded block, if the block is free and large
    ///        enough
    void offer() noexcept { m_offered = true; }

  private:
    alignas(Align) dakt::array<dakt::byte, Size> m_buffer = {};
    bool m_used                                           = false;
    bool m_offered                                        = false;

    auto do_allocate(usize bytes, usize alignment) -> void* final {
      const bool bOffered = dakt::exchange(m_offered, false);

      if (bOffered && !m_used && bytes <= Size && alignment <= Align) {
        m_used = true;
        return m_buffer.data();
      }

      return dakt::pmr::new_delete_resource()->allocate(bytes, alignment);
    }

    void do_deallocate(void* ptr, usize bytes, usize alignment) final {
      if (owns(ptr)) {
        m_used = false;
      } else {
        dakt::pmr::new_delete_resource()->deallocate(ptr, bytes, alignment);
      }
    }

    [[nodiscard]] auto do_is_equal(const dakt::pmr::memory_resource& other) const noexcept
      -> bool final {
      return this == &other;
    }
};

} // namespace detail

/// @brief Small vector
///
/// Vector with embedded storage for @c N elements, which only allocates memory once it grows
/// past that. Largely functions as a drop-in replacement for @c dakt::vector, and has the same
/// iterator and reference invalidation rules. Moving a small vector moves its elements.
/// @tparam T Element type
/// @tparam N Number of elements stored in the object itself
// NOLINTBEGIN(readability-identifier-naming): the member names are the standard container ones
template <typename T, usize N> class SmallVector {
    template <typename U, usize M> friend class SmallVector;

    using Storage = detail::EmbeddedResource<N * sizeof(T), alignof(T)>;
    using Vector  = dakt::pmr::vector<T>;

  public:
    using value_type                         = T;
    using size_type                          = usize;
    using reference                          = T&;
    using const_reference                    = const T&;
    using iterator                           = Vector::iterator;
    using const_iterator                     = Vector::const_iterator;

    /// @brief Number of elements that fit without allocating memory
    static constexpr usize kEmbeddedCapacity = N;

    SmallVector() noexcept {
      // Served by the embedded block, so there is nothing to run out of
      try {
        m_storage.offer();
        m_vector.reserve(N);
      } catch (...) {
        dakt::terminate();
      }
    }

    /// @brief Creates a vector of @p size copies of @p value
    explicit SmallVector(usize size, const T& value = T())
        : SmallVector() {
      m_vector.resize(size, value);
    }

    SmallVector(dakt::initializer_list<T> list)
        : SmallVector() {
      m_vector.assign(list);
    }

    SmallVector(const SmallVector& other)
        : SmallVector() {
      m_vector.assign(other.begin(), other.end());
    }

    /// @brief Copies from a small vector with a different embedded capacity
    template <usize M>
    explicit SmallVector(const SmallVector<T, M>& other)
        : SmallVector() {
      m_vector.assign(other.begin(), other.end());
    }

    /// @brief Moves the elements of @p other, which is left empty. Running out of memory while
    ///        doing so terminates the program.
    SmallVector(SmallVector&& other) noexcept
        : SmallVector() {
      try {
        dakt::move(other).releaseInto(m_vector);
      } catch (...) {
        dakt::terminate();
      }
    }

    /// @brief Moves from a small vector with a different embedded capacity
    template <usize M>
    explicit SmallVector(SmallVector<T, M>&& other)
        : SmallVector() {
      dakt::move(other).releaseInto(m_vector);
    }

    auto operator=(const SmallVector& other) -> SmallVector& {
      if (this != &other) {
        m_vector.assign(other.begin(), other.end());
      }

      return *this;
    }

    template <usize M> auto operator=(const SmallVector<T, M>& other) -> SmallVector& {
      m_vector.assign(other.begin(), other.end());
      return *this;
    }

    auto operator=(SmallVector&& other) noexcept -> SmallVector& {
      if (this != &other) {
        try {
          dakt::move(other).releaseInto(m_vector);
        } catch (...) {
          dakt::terminate();
        }
      }

      return *this;
    }

    template <usize M> auto operator=(SmallVector<T, M>&& other) -> SmallVector& {
      dakt::move(other).releaseInto(m_vector);
      return *this;
    }

    ~SmallVector() = default;

    [[nodiscard]] auto data() noexcept -> T* { return m_vector.data(); }
    [[nodiscard]] auto data() const noexcept -> const T* { return m_vector.data(); }

    [[nodiscard]] auto size() const noexcept -> usize { return m_vector.size(); }
    [[nodiscard]] auto empty() const noexcept -> bool { return m_vector.empty(); }

    /// @returns Current capacity, never less than @c kEmbeddedCapacity
    [[nodiscard]] auto capacity() const noexcept -> usize { return m_vector.capacity(); }

    /// @returns Whether the elements are stored in the object itself
    [[nodiscard]] auto isEmbedded() const noexcept -> bool {
      return m_storage.owns(m_vector.data());
    }

    void reserve(usize n) { m_vector.reserve(n); }

    void resize(usize n, const T& value = T()) { m_vector.resize(n, value); }

    void push_back(const T& object) { m_vector.push_back(object); }
    void push_back(T&& object) { m_vector.push_back(dakt::move(object)); }

    template <typename... Args> auto emplace_back(Args&&... args) -> T& {
      return m_vector.emplace_back(dakt::forward<Args>(args)...);
    }

    /// @brief Removes the element at index @p idx
    /// @returns Iterator to the element that followed it
    auto erase(usize idx) -> iterator {
      return m_vector.erase(dakt::next(m_vector.begin(), static_cast<ptrdifft>(idx)));
    }

    auto erase(const const_iterator& iter) -> iterator { return m_vector.erase(iter); }

    auto insert(const const_iterator& iter, const T& element) -> iterator {
      return m_vector.insert(iter, element);
    }

    auto insert(const const_iterator& iter, T&& element) -> iterator {
      return m_vector.insert(iter, dakt::move(element));
    }

    void pop_back() { m_vector.pop_back(); }

    /// @brief Removes all elements. Does not deallocate any storage.
    void clear() noexcept { m_vector.clear(); }

    /// @brief Moves the elements to an allocation of exactly the required size, or back to the
    ///        embedded storage if they fit
    void shrink_to_fit() {
      if (isEmbedded() || size() == capacity()) {
        return;
      }

      // The embedded block is free while the elements are on the heap, so the new vector gets it
      // whenever the elements fit
      Vector compact(&m_storage);
      m_storage.offer();
      compact.reserve(dakt::max(size(), N));
      compact.assign(dakt::make_move_iterator(m_vector.begin()),
                     dakt::make_move_iterator(m_vector.end()));
      m_vector.swap(compact);
    }

    [[nodiscard]] auto operator[](usize idx) noexcept -> T& { return m_vector[idx]; }
    [[nodiscard]] auto operator[](usize idx) const noexcept -> const T& { return m_vector[idx]; }

    [[nodiscard]] auto begin() noexcept -> iterator { return m_vector.begin(); }
    [[nodiscard]] auto end() noexcept -> iterator { return m_vector.end(); }

    [[nodiscard]] auto begin() const noexcept -> const_iterator { return m_vector.begin(); }
    [[nodiscard]] auto end() const noexcept -> const_iterator { return m_vector.end(); }

    [[nodiscard]] auto cbegin() const noexcept -> const_iterator { return m_vector.cbegin(); }
    [[nodiscard]] auto cend() const noexcept -> const_iterator { return m_vector.cend(); }

    [[nodiscard]] auto front() noexcept -> T& { return m_vector.front(); }
    [[nodiscard]] auto front() const noexcept -> const T& { return m_vector.front(); }

    [[nodiscard]] auto back() noexcept -> T& { return m_vector.back(); }
    [[nodiscard]] auto back() const noexcept -> const T& { return m_vector.back(); }

  private:
    // The vector points at the storage, so the storage has to be declared first
    Storage m_storage;
    Vector  m_vector{&m_storage};

    /// @brief Moves the elements into @p destination, replacing its contents, and leaves this
    ///        vector empty
    void releaseInto(Vector& destination) && {
      destination.assign(dakt::make_move_iterator(m_vector.begin()),
                         dakt::make_move_iterator(m_vector.end()));
      m_vector.clear();
    }
};
// NOLINTEND(readability-identifier-naming)

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_SMALL_VECTOR_HXX
