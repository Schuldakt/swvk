/// @file common_buffer.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The part that vertex and index buffers have in common
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_COMMON_BUFFER_HXX
#define SWVK_D3D9_COMMON_BUFFER_HXX

#include <core/config>

#include <algorithm>

#include <com/include.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/memory.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class D3D9DeviceEx;

/// @brief Buffer map mode
enum class D3D9CommonBufferMapMode : uint8t {
  kBuffer, ///< The application writes to a staging buffer, which is copied to the real one
  kDirect, ///< The application writes to the buffer that the GPU reads
};

/// @brief Common buffer description
struct D3D9BufferDesc {
    D3DRESOURCETYPE type   = D3DRTYPE_VERTEXBUFFER;
    UINT            size   = 0U;
    DWORD           usage  = 0U;
    D3D9Format      format = D3D9Format::kUnknown;
    D3DPOOL         pool   = D3DPOOL_DEFAULT;
    DWORD           fvf    = 0U;
};

/// @brief The type of buffer you want to use
enum class D3D9CommonBufferType : uint8t {
  kMapping, ///< The one that the application writes to, whatever the map mode is
  kStaging, ///< Null for directly mapped buffers
  kReal,    ///< The one that the GPU uses
};

/// @brief Range of bytes in a buffer. Empty if both ends are the same.
struct D3D9Range {
    uint32t            min = 0U;
    uint32t            max = 0U;

    [[nodiscard]] auto isDegenerate() const noexcept -> bool { return min == max; }

    [[nodiscard]] auto length() const noexcept -> uint32t { return max - min; }

    /// @brief Extends the range so that it covers another one, too
    void conjoin(const D3D9Range& range) noexcept {
      if (isDegenerate()) {
        *this = range;
      } else {
        min = dakt::min(range.min, min);
        max = dakt::max(range.max, max);
      }
    }

    void clear() noexcept { *this = {}; }
};

/// @brief What a lock of a buffer comes down to
struct D3D9BufferLock {
    /// The flags of the application without those that have no effect
    DWORD flags = 0U;
    /// The bytes that have to be uploaded, which may be none
    D3D9Range dirtyRange;
};

/// @brief Common buffer
///
/// Holds the buffers of the backend and the state of the locks. Used by @ref D3D9VertexBuffer and
/// @ref D3D9IndexBuffer.
class D3D9CommonBuffer {

  public:
    /// @param device The device
    /// @param desc Buffer description, checked with @ref validateBufferProperties
    /// @throws SwvkError if there is no memory
    D3D9CommonBuffer(D3D9DeviceEx* device, const D3D9BufferDesc& desc);

    /// @brief Destroys the buffer
    ///
    /// Tells the device that a resource in @c D3DPOOL_DEFAULT is gone. Whoever creates one has to
    /// call @c D3D9DeviceEx::incrementLosableCounter.
    ~D3D9CommonBuffer();

    D3D9CommonBuffer(const D3D9CommonBuffer&)                    = delete;
    D3D9CommonBuffer(D3D9CommonBuffer&&)                         = delete;
    auto operator=(const D3D9CommonBuffer&) -> D3D9CommonBuffer& = delete;
    auto operator=(D3D9CommonBuffer&&) -> D3D9CommonBuffer&      = delete;

    /// @brief Passed on to @c D3D9DeviceEx::lockBuffer
    [[nodiscard]] auto lock(UINT offsetToLock, UINT sizeToLock, void** data, DWORD flags)
      -> HRESULT;

    /// @brief Passed on to @c D3D9DeviceEx::unlockBuffer
    [[nodiscard]] auto unlock() -> HRESULT;

    /// @brief Checks a buffer description
    /// @param desc Buffer description
    /// @param isExtended Whether the interface is a D3D9Ex one
    /// @returns @c D3D_OK, or the error for the application
    [[nodiscard]] static auto validateBufferProperties(const D3D9BufferDesc& desc,
                                                       bool isExtended) noexcept -> HRESULT;

    /// @brief Determines how the application accesses a buffer
    [[nodiscard]] static auto determineMapMode(const D3D9BufferDesc& desc,
                                               const D3D9Options&    options) noexcept
      -> D3D9CommonBufferMapMode;

    /// @returns Whether the copy that the application writes to can go away after each upload
    [[nodiscard]] static auto canReleaseCopy(const D3D9BufferDesc& desc,
                                             const D3D9Options&    options) noexcept -> bool;

    /// @brief Applies the rules for lock flags and ranges
    /// @param desc Buffer description
    /// @param offsetToLock Offset passed by the application
    /// @param sizeToLock Size passed by the application, 0 for the whole buffer
    /// @param flags Flags passed by the application
    /// @param options Frontend options
    /// @param isDeviceLost Whether the device is lost
    [[nodiscard]] static auto resolveLock(const D3D9BufferDesc& desc,
                                          UINT                  offsetToLock,
                                          UINT                  sizeToLock,
                                          DWORD                 flags,
                                          const D3D9Options&    options,
                                          bool isDeviceLost) noexcept -> D3D9BufferLock;

    [[nodiscard]] auto        desc() const noexcept -> const D3D9BufferDesc& { return m_desc; }

    [[nodiscard]] auto getMapMode() const noexcept -> D3D9CommonBufferMapMode { return m_map_mode; }

    /// @brief Gets one of the buffers, regardless of the map mode
    [[nodiscard]] auto getBuffer(D3D9CommonBufferType type) const noexcept
      -> const Rc<SwvkBuffer>& {
      switch (type) {
        case D3D9CommonBufferType::kMapping:
          return m_staging_buffer != nullptr ? m_staging_buffer : m_buffer;
        case D3D9CommonBufferType::kStaging: return m_staging_buffer;
        case D3D9CommonBufferType::kReal   : break;
      }

      return m_buffer;
    }

    /// @returns All of a buffer
    [[nodiscard]] auto getBufferSlice(D3D9CommonBufferType type) const noexcept -> SwvkBufferSlice {
      return getBufferSlice(type, 0U, m_desc.size);
    }

    /// @returns The part of a buffer that starts at @p offset
    [[nodiscard]] auto getBufferSlice(D3D9CommonBufferType type, VkDeviceSize offset) const noexcept
      -> SwvkBufferSlice {
      return getBufferSlice(type, offset, m_desc.size - offset);
    }

    /// @returns A part of a buffer, cut off at its end. Undefined if there is nothing left.
    [[nodiscard]] auto getBufferSlice(D3D9CommonBufferType type,
                                      VkDeviceSize         offset,
                                      VkDeviceSize length) const noexcept -> SwvkBufferSlice {
      if (length == 0U || offset >= m_desc.size) [[unlikely]] {
        return {};
      }

      return {getBuffer(type), offset, dakt::min(m_desc.size - offset, length)};
    }

    /// @brief Allocates new memory for the application to write to
    /// @returns The memory, which the context has to give to the mapping buffer. Null if there is
    ///          none left; the application then keeps the memory it has.
    [[nodiscard]] auto discardMapSlice() -> Rc<SwvkResourceAllocation>;

    /// @returns Whether there is memory that the application can write to
    [[nodiscard]] auto hasCopy() const noexcept -> bool { return m_allocation != nullptr; }

    /// @brief Allocates the memory that the application writes to, filled with zeroes
    /// @throws SwvkError if there is no memory
    void createCopy();

    /// @brief Frees that memory, unless it has to stay or the buffer is locked
    void releaseCopy() noexcept;

    /// @brief Keeps the copy for good. For applications that lock the buffer again and again.
    void keepCopy() noexcept { m_release_copy = false; }

    /// @returns Whether anything was uploaded yet. A new buffer is full of zeroes.
    [[nodiscard]] auto hasContents() const noexcept -> bool { return m_has_contents; }

    void               setHasContents() noexcept { m_has_contents = true; }

    /// @returns The memory that the application writes to. The mapping buffer may still have an
    ///          older one until the context gets to replace it. Null if @ref hasCopy is @c false.
    [[nodiscard]] auto getMappedSlice() const noexcept -> const Rc<SwvkResourceAllocation>& {
      return m_allocation;
    }

    [[nodiscard]] auto getMapFlags() const noexcept -> DWORD { return m_map_flags; }

    void               setMapFlags(DWORD flags) noexcept { m_map_flags = flags; }

    /// @returns The range of the buffer that was changed using @c Lock calls, and not uploaded yet
    [[nodiscard]] auto dirtyRange() noexcept -> D3D9Range& { return m_dirty_range; }

    [[nodiscard]] auto dirtyRange() const noexcept -> const D3D9Range& { return m_dirty_range; }

    /// @returns Whether the GPU wrote to the memory that the application reads
    [[nodiscard]] auto needsReadback() const noexcept -> bool { return m_needs_readback; }

    /// @brief Sets whether the GPU wrote to the memory that the application reads
    ///
    /// Upstream only does so in @c ProcessVertices, which is not ported.
    void setNeedsReadback(bool state) noexcept { m_needs_readback = state; }

    auto incrementLockCount() noexcept -> uint32t { return ++m_lock_count; }

    /// @returns The new lock count, 0 if the buffer was not locked
    auto decrementLockCount() noexcept -> uint32t {
      return m_lock_count != 0U ? --m_lock_count : 0U;
    }

    [[nodiscard]] auto getLockCount() const noexcept -> uint32t { return m_lock_count; }

    /// @returns Whether the staging buffer needs to be copied to the actual buffer before a draw
    [[nodiscard]] auto needsUpload() const noexcept -> bool {
      return (m_desc.pool != D3DPOOL_DEFAULT || m_upload_at_draw)
             && m_map_mode
             != D3D9CommonBufferMapMode::kDirect
             && !m_dirty_range.isDegenerate();
    }

    /// @brief Uploads a managed buffer
    void preLoad();

    /// @returns Whether @ref getMappingBufferSequenceNumber is a number that was tracked
    [[nodiscard]] auto hasSequenceNumber() const noexcept -> bool {
      return m_map_mode != D3D9CommonBufferMapMode::kDirect;
    }

    /// @brief Tracks sequence number
    ///
    /// Stores which CS chunk the resource was last used on.
    /// @param seq Sequence number
    void trackMappingBufferSequenceNumber(uint64t seq) noexcept { m_seq = seq; }

    /// @returns Which CS chunk the resource was last used on. Uses of a directly mapped buffer are
    ///          not tracked, so for those it is all chunks.
    [[nodiscard]] auto getMappingBufferSequenceNumber() const noexcept -> uint64t {
      return hasSequenceNumber() ? m_seq : SwvkCsThread::kSynchronizeAll;
    }

    /// @returns Whether every draw copies the data it needs, as with @c DrawPrimitiveUP
    [[nodiscard]] auto doPerDrawUpload() const noexcept -> bool {
      return m_desc.pool == D3DPOOL_SYSTEMMEM && (m_desc.usage & D3DUSAGE_DYNAMIC) != 0U;
    }

  private:
    D3D9DeviceEx*           m_parent;
    D3D9BufferDesc          m_desc;
    DWORD                   m_map_flags      = 0U;
    bool                    m_needs_readback = false;
    D3D9CommonBufferMapMode m_map_mode;
    bool                    m_upload_at_draw  = false;
    /// The copy only exists while the buffer is locked
    bool                       m_release_copy = false;
    bool                       m_has_contents = false;

    Rc<SwvkBuffer>             m_buffer;
    Rc<SwvkBuffer>             m_staging_buffer;

    Rc<SwvkResourceAllocation> m_allocation;

    D3D9Range                  m_dirty_range;

    uint32t                    m_lock_count = 0U;

    uint64t                    m_seq        = 0U;

    [[nodiscard]] auto         createBuffer() const -> Rc<SwvkBuffer>;

    [[nodiscard]] auto         createStagingBuffer() const -> Rc<SwvkBuffer>;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_COMMON_BUFFER_HXX
