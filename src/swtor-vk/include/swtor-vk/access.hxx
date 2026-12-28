/// @file access.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Resource access kinds and the tracker that keeps objects alive while the GPU uses them
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_ACCESS_HXX
#define SWVK_SWTOR_VK_ACCESS_HXX

#include <core/config>
#include <core/flags>

#include <array>
#include <memory>
#include <span>
#include <utility>

#include <rc/rc_ptr.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief How a resource is accessed
///
/// The values are consecutive, so they can index per-access counters.
enum class SwvkAccess : uint8t {
  kNone  = 0,
  kRead  = 1,
  kWrite = 2,
  kMove  = 3,
};

/// @brief Number of @ref SwvkAccess values
inline constexpr usize kAccessCount = 4U;

/// @brief Access kinds as combinable flags: bit @c n stands for the @ref SwvkAccess of value @c n
enum class SwvkAccessFlag : uint8t {
  kNone  = 1U << 0U,
  kRead  = 1U << 1U,
  kWrite = 1U << 2U,
  kMove  = 1U << 3U,
};

using SwvkAccessFlags = dakt::Flags<SwvkAccessFlag>;

/// @returns The flag that stands for an access kind
[[nodiscard]] constexpr auto toFlag(SwvkAccess access) noexcept -> SwvkAccessFlag {
  return static_cast<SwvkAccessFlag>(1U << static_cast<uint32t>(access));
}

/// @brief Object tracker
///
/// Stores references which keep objects alive until the GPU is done using them. A reference is
/// an object pointer together with the function that lets go of it, so that any kind of
/// reference counting can be tracked. Uses a list of fixed-size chunks, so that tracking never
/// has to move or copy what is already stored.
class SwvkObjectTracker {

  public:
    /// @brief Function that gives up one reference to @p object
    using ReleaseFn = void (*)(void* object) noexcept;

    SwvkObjectTracker();
    ~SwvkObjectTracker();

    SwvkObjectTracker(const SwvkObjectTracker&)                    = delete;
    SwvkObjectTracker(SwvkObjectTracker&&)                         = delete;
    auto operator=(const SwvkObjectTracker&) -> SwvkObjectTracker& = delete;
    auto operator=(SwvkObjectTracker&&) -> SwvkObjectTracker&      = delete;

    /// @brief Tracks a reference that has already been taken
    /// @param object The object
    /// @param release Called with @p object when the tracker is cleared
    DAKTLIB_ALWAYS_INLINE void track(void* object, ReleaseFn release) {
      const usize Index                      = m_size & kChunkMask;

      dakt::span(m_current->entries)[Index]  = {.object = object, .release = release};
      m_size                                += 1U;

      if ((m_size & kChunkMask) == 0U) [[unlikely]] {
        advanceChunk();
      }
    }

    /// @brief Tracks a reference-counted object
    ///
    /// Takes over the reference that @p object holds.
    template <typename T> DAKTLIB_ALWAYS_INLINE void track(Rc<T>&& object) {
      T* pObject = dakt::move(object).unsafeExtract();

      track(pObject, [](void* tracked) noexcept -> void {
        // Adopting the reference again and dropping it releases it
        const Rc<T> Released = Rc<T>::unsafeCreate(static_cast<T*>(tracked));
      });
    }

    /// @brief Releases every tracked reference, in the order they were tracked
    void clear() noexcept;

    /// @returns Number of references that are currently tracked
    [[nodiscard]] auto size() const noexcept -> usize { return m_size; }

  private:
    static constexpr usize kChunkCapacity = 1'024U;
    static constexpr usize kChunkMask     = kChunkCapacity - 1U;

    struct Entry {
        void*     object  = nullptr;
        ReleaseFn release = nullptr;
    };

    struct Chunk {
        dakt::array<Entry, kChunkCapacity> entries = {};
        dakt::unique_ptr<Chunk>            next;
    };

    dakt::unique_ptr<Chunk> m_head;
    Chunk*                  m_current = nullptr;
    usize                   m_size    = 0U;

    void                    advanceChunk();
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_ACCESS_HXX
