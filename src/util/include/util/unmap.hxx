/// @file unmap.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Memory for texture and shader data that is kept on the CPU side
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_UTIL_UNMAP_HXX
#define SWVK_UTIL_UNMAP_HXX

#include <core/config>

#include <cstddef>
#include <memory>
#include <utility>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Memory statistics of a @ref MemoryFilePool
struct MemoryFileStats {
    uint64t memoryAllocated = 0U;
    uint64t memoryUsed      = 0U;
    uint64t memoryMapped    = 0U;
};

/// @brief Memory file pool
///
/// A 32-bit process has to unmap this kind of memory to save address space, which is what the
/// pool is for upstream. SWTOR is a 64-bit process, where memory simply stays allocated, so the
/// pool has no state and reports no usage.
class MemoryFilePool {

  public:
    [[nodiscard]] static constexpr auto getStats() noexcept -> MemoryFileStats { return {}; }
};

/// @brief Block of memory from a @ref MemoryFilePool
///
/// Owns the memory and frees it on destruction. The contents start out uninitialized, so that
/// creating a large texture does not have to touch all of its memory.
class MemoryFileRegion {

  public:
    MemoryFileRegion() noexcept = default;

    /// @brief Allocates @p size bytes
    /// @param pool Pool the memory is accounted to
    /// @param size Size of the block in bytes
    MemoryFileRegion(MemoryFilePool& /*pool*/, usize size)
        : m_data(Allocator().allocate(size))
        , m_size(size) {}

    MemoryFileRegion(MemoryFileRegion&& other) noexcept
        : m_data(dakt::exchange(other.m_data, nullptr))
        , m_size(dakt::exchange(other.m_size, 0U)) {}

    auto operator=(MemoryFileRegion&& other) noexcept -> MemoryFileRegion& {
      if (this != &other) {
        release();
        m_data = dakt::exchange(other.m_data, nullptr);
        m_size = dakt::exchange(other.m_size, 0U);
      }

      return *this;
    }

    MemoryFileRegion(const MemoryFileRegion&)                    = delete;
    auto operator=(const MemoryFileRegion&) -> MemoryFileRegion& = delete;

    ~MemoryFileRegion() { release(); }

    /// @returns The memory, or @c nullptr for a default-constructed region
    [[nodiscard]] auto map() noexcept -> void* { return m_data; }

    /// @brief Does nothing: the memory stays mapped
    constexpr void unmap() noexcept {}

    /// @returns @c true: the memory is always accessible
    [[nodiscard]] static constexpr auto isMapped() noexcept -> bool { return true; }

    /// @returns Whether the region holds memory
    explicit operator bool() const noexcept { return m_data != nullptr; }

  private:
    // Allocates without initializing the bytes
    using Allocator    = dakt::allocator<dakt::byte>;

    dakt::byte* m_data = nullptr;
    usize       m_size = 0U;

    void        release() noexcept {
      if (m_data != nullptr) {
        Allocator().deallocate(m_data, m_size);
      }
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_UNMAP_HXX
