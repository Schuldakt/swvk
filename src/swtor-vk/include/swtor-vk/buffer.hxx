/// @file buffer.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Buffers, buffer views and buffer slices
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_BUFFER_HXX
#define SWVK_SWTOR_VK_BUFFER_HXX

#include <core/config>

#include <bit>
#include <iterator>
#include <string>
#include <unordered_map>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <util/bit.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkBuffer;
class SwvkDevice;

/// @brief Buffer create info
///
/// The properties of a buffer that are passed to @c SwvkDevice::createBuffer
struct SwvkBufferCreateInfo {
    /// Size of the buffer, in bytes
    VkDeviceSize size           = 0U;
    /// Buffer usage flags
    VkBufferUsageFlags usage    = 0U;
    /// Pipeline stages that can access the contents of the buffer
    VkPipelineStageFlags stages = 0U;
    /// Allowed access patterns
    VkAccessFlags access        = 0U;
    /// Buffer create flags
    VkBufferCreateFlags flags   = 0U;
    /// Debug name
    const char* debugName       = nullptr;
    /// What the buffer is for, if that does not follow from its usage. Only for statistics.
    SwvkMemoryKind memoryKind   = SwvkMemoryKind::kAuto;
};

/// @brief Virtual buffer view
///
/// Owned by its buffer. A reference to the view is a reference to the buffer.
class SwvkBufferView {

  public:
    /// @param buffer The buffer that owns the view
    /// @param key View properties
    SwvkBufferView(SwvkBuffer* buffer, const SwvkBufferViewKey& key) noexcept
        : m_buffer(buffer)
        , m_key(key) {}

    ~SwvkBufferView()                                        = default;

    SwvkBufferView(const SwvkBufferView&)                    = delete;
    SwvkBufferView(SwvkBufferView&&)                         = delete;
    auto operator=(const SwvkBufferView&) -> SwvkBufferView& = delete;
    auto operator=(SwvkBufferView&&) -> SwvkBufferView&      = delete;

    /// @brief Increments the reference count of the buffer
    void incRef() noexcept;

    /// @brief Decrements the reference count of the buffer
    void decRef();

    /// @brief Retrieves buffer view descriptor
    ///
    /// Creates a new view if the buffer has been invalidated.
    /// @param raw Whether to return a raw or formatted descriptor.
    /// @returns The descriptor, or null if the view has none of that kind: a formatted one needs a
    ///          format, a raw one needs a buffer with storage buffer usage
    [[nodiscard]] auto getDescriptor(bool raw) -> const SwvkDescriptor*;

    /// @brief Retrieves buffer slice handle
    /// @returns Buffer slice handle
    [[nodiscard]] auto getSliceInfo() const noexcept -> SwvkResourceBufferInfo;

    /// @brief Element count
    ///
    /// Number of typed elements contained in the buffer view. Depends on the buffer view format,
    /// so the view must have one.
    /// @returns Element count
    [[nodiscard]] auto elementCount() const noexcept -> VkDeviceSize {
      return m_key.size / formatInfo()->elementSize;
    }

    /// @brief Buffer view properties
    /// @returns Buffer view properties
    [[nodiscard]] auto info() const noexcept -> SwvkBufferViewKey { return m_key; }

    /// @brief Underlying buffer object
    /// @returns Underlying buffer object
    [[nodiscard]] auto buffer() const noexcept -> SwvkBuffer* { return m_buffer; }

    /// @brief View format info
    /// @returns View format info
    [[nodiscard]] auto formatInfo() const noexcept -> const SwvkFormatInfo* {
      return lookupFormatInfo(m_key.format);
    }

  private:
    SwvkBuffer*       m_buffer = nullptr;
    SwvkBufferViewKey m_key;

    /// Version of the buffer that the descriptors belong to
    uint32t               m_version   = 0U;

    const SwvkDescriptor* m_raw       = nullptr;
    const SwvkDescriptor* m_formatted = nullptr;

    void                  updateViews();
};

/// @brief Virtual buffer resource
///
/// A simple buffer resource that stores linear, unformatted data. Can be accessed by the host if
/// allocated on an appropriate memory type.
class SwvkBuffer : public SwvkPagedResource {
    friend SwvkBufferView;

  public:
    /// @brief Creates a buffer and its backing storage
    /// @param device The device
    /// @param createInfo Buffer properties. The debug name is copied.
    /// @param memAlloc Allocator to create the storage with. Has to outlive the buffer.
    /// @param memFlags Desired memory property flags
    SwvkBuffer(SwvkDevice*                 device,
               const SwvkBufferCreateInfo& createInfo,
               SwvkMemoryAllocator&        memAlloc,
               VkMemoryPropertyFlags       memFlags);

    ~SwvkBuffer() override;

    SwvkBuffer(const SwvkBuffer&)                    = delete;
    SwvkBuffer(SwvkBuffer&&)                         = delete;
    auto operator=(const SwvkBuffer&) -> SwvkBuffer& = delete;
    auto operator=(SwvkBuffer&&) -> SwvkBuffer&      = delete;

    /// @brief Buffer properties
    /// @returns Buffer properties
    [[nodiscard]] auto info() const noexcept -> const SwvkBufferCreateInfo& { return m_info; }

    /// @brief Memory type flags
    ///
    /// Use this to determine whether a buffer is mapped to host memory.
    /// @returns Vulkan memory flags
    [[nodiscard]] auto memFlags() const noexcept -> VkMemoryPropertyFlags { return m_properties; }

    /// @brief Map pointer
    ///
    /// If the buffer has been created on a host-visible memory type, the buffer memory is mapped
    /// and can be accessed by the host.
    /// @param offset Byte offset into mapped region
    /// @returns Pointer to mapped memory region, or null if the buffer is not mapped
    [[nodiscard]] auto mapPtr(VkDeviceSize offset) const noexcept -> void* {
      return m_buffer_info.mapPtr != nullptr
               ? dakt::next(static_cast<char*>(m_buffer_info.mapPtr), static_cast<ptrdifft>(offset))
               : nullptr;
    }

    /// @brief Queries shader stages that can access this buffer
    ///
    /// Derived from the pipeline stage mask passed in during creation.
    /// @returns Shader stages that may access this buffer
    [[nodiscard]] auto getShaderStages() const noexcept -> VkShaderStageFlags {
      return m_shader_stages;
    }

    /// @brief Retrieves slice handle
    /// @returns Buffer slice handle
    [[nodiscard]] auto getSliceInfo() const noexcept -> SwvkResourceBufferInfo {
      return getSliceInfo(0U, m_info.size);
    }

    /// @brief Retrieves sub slice handle
    /// @param offset Offset into buffer
    /// @param length Sub slice length
    /// @returns Buffer slice handle
    [[nodiscard]] auto getSliceInfo(VkDeviceSize offset, VkDeviceSize length) const noexcept
      -> SwvkResourceBufferInfo {
      return SwvkResourceBufferInfo{
       .buffer     = m_buffer_info.buffer,
       .offset     = m_buffer_info.offset + offset,
       .size       = length,
       .mapPtr     = mapPtr(offset),
       .gpuAddress = m_buffer_info.gpuAddress + offset,
      };
    }

    /// @brief Retrieves descriptor info
    /// @param offset Buffer slice offset
    /// @param length Buffer slice length
    /// @returns Buffer slice descriptor
    [[nodiscard]] auto getDescriptor(VkDeviceSize offset, VkDeviceSize length) const noexcept
      -> SwvkLegacyDescriptor {
      return SwvkLegacyDescriptor(VkDescriptorBufferInfo{
       .buffer = m_buffer_info.buffer,
       .offset = m_buffer_info.offset + offset,
       .range  = length,
      });
    }

    /// @brief Transform feedback vertex stride
    ///
    /// Used when drawing after transform feedback.
    /// @returns The current xfb vertex stride
    [[nodiscard]] auto getXfbVertexStride() const noexcept -> uint32t { return m_xfb_stride; }

    /// @brief Set transform feedback vertex stride
    ///
    /// When the buffer is used as a transform feedback buffer, this will be set to the vertex
    /// stride defined by the geometry shader.
    /// @param stride Vertex stride
    void setXfbVertexStride(uint32t stride) noexcept { m_xfb_stride = stride; }

    /// @brief Allocates new buffer slice
    /// @returns The new backing resource
    [[nodiscard]] auto allocateStorage() -> Rc<SwvkResourceAllocation> {
      return allocateStorage(nullptr);
    }

    /// @brief Allocates new buffer slice with cache
    ///
    /// Uses the given cache to service small allocations without having to block the actual
    /// allocator if possible.
    /// @param cache Optional allocation cache
    /// @returns The new buffer slice
    [[nodiscard]] auto allocateStorage(SwvkLocalAllocationCache* cache)
      -> Rc<SwvkResourceAllocation>;

    /// @brief Replaces backing resource
    ///
    /// Replaces the underlying buffer and implicitly marks any buffer views using this resource as
    /// dirty. Do not call this directly as this is called implicitly by the context's
    /// @c invalidateBuffer method.
    /// @param slice The new backing resource, not null
    /// @returns Previous buffer allocation. Has to stay alive until the GPU is done with it.
    auto assignStorage(Rc<SwvkResourceAllocation>&& slice) -> Rc<SwvkResourceAllocation>;

    /// @brief Retrieves current backing storage
    /// @returns Current buffer allocation
    [[nodiscard]] auto storage() const noexcept -> Rc<SwvkResourceAllocation> { return m_storage; }

    /// @brief Retrieves resource ID for barrier tracking
    /// @returns Unique resource ID
    [[nodiscard]] auto getResourceId() const noexcept -> bit::Uint48T {
      // The low bits of the address are always zero
      return bit::Uint48T(dakt::bit_cast<uintptrt>(m_storage.ptr())
                          / alignof(SwvkResourceAllocation));
    }

    /// @brief Checks whether the buffer can be relocated
    ///
    /// Buffers that require a stable GPU or CPU address cannot be moved, unless it's explicitly
    /// done by the client API.
    /// @returns @c true if the backend can safely relocate the buffer
    [[nodiscard]] auto canRelocate() const noexcept -> bool;

    /// @brief Enables stable GPU address
    ///
    /// Subsequent calls to @ref canRelocate will be @c false, preventing the buffer from being
    /// relocated or invalidated by the backend.
    void enableStableAddress() noexcept { m_stable_address = true; }

    /// @brief Creates or retrieves a buffer view
    /// @param info Buffer view create info
    /// @returns The one view of this buffer with these properties
    [[nodiscard]] auto createView(const SwvkBufferViewKey& info) -> Rc<SwvkBufferView>;

    /// @brief Allocates new backing storage with constraints
    /// @param mode Allocation mode flags
    /// @returns The allocation, or null if the buffer cannot be relocated or there is no memory
    [[nodiscard]] auto relocateStorage(SwvkAllocationModes mode)
      -> Rc<SwvkResourceAllocation> override;

    /// @brief Sets debug name for the backing resource
    ///
    /// Has no effect unless the device was created with @c SwvkDebugFlag::kCapture.
    /// @param name New debug name
    void setDebugName(const char* name) override;

    /// @brief Retrieves debug name
    /// @returns Debug name
    [[nodiscard]] auto getDebugName() const -> const char* override { return m_debug_name.c_str(); }

  private:
    Rc<vk::DeviceFn>      m_vkd;
    VkMemoryPropertyFlags m_properties    = 0U;
    VkShaderStageFlags    m_shader_stages = 0U;
    SwvkSharingModeInfo   m_sharing_mode;

    SwvkBufferCreateInfo  m_info;

    uint32t               m_xfb_stride          = 0U;
    /// Incremented with every new storage, so that views notice
    uint32t                    m_version        = 0U;

    bool                       m_stable_address = false;

    SwvkResourceBufferInfo     m_buffer_info;

    Rc<SwvkResourceAllocation> m_storage;

    Mutex                      m_view_mutex;
    dakt::unordered_map<SwvkBufferViewKey, SwvkBufferView, SwvkHash, SwvkEq> m_views;

    dakt::string                                                             m_debug_name;

    /// @returns Create info for the backing storage. Points into this object.
    [[nodiscard]] auto getStorageCreateInfo() const noexcept -> VkBufferCreateInfo;

    void               updateDebugName();

    [[nodiscard]] auto createDebugName(const char* name) const -> dakt::string;
};

/// @brief Buffer relocation info
struct SwvkRelocateBufferInfo {
    /// Buffer object. Stores metadata.
    Rc<SwvkBuffer> buffer;
    /// Backing storage to copy to
    Rc<SwvkResourceAllocation> storage;
};

/// @brief Buffer slice
///
/// Stores the buffer and a sub-range of the buffer. Slices are considered equal if the buffer and
/// the buffer range are the same.
class SwvkBufferSlice {

  public:
    SwvkBufferSlice() noexcept = default;

    SwvkBufferSlice(Rc<SwvkBuffer> buffer,
                    VkDeviceSize   rangeOffset,
                    VkDeviceSize   rangeLength) noexcept
        : m_buffer(dakt::move(buffer))
        , m_offset(rangeOffset)
        , m_length(rangeLength) {}

    /// @brief Creates a slice of a whole buffer
    /// @param buffer The buffer, not null
    explicit SwvkBufferSlice(Rc<SwvkBuffer> buffer) noexcept
        : m_buffer(dakt::move(buffer))
        , m_length(m_buffer->info().size) {}

    /// @brief Creates a slice of the range that a view covers
    /// @param view The view, not null
    explicit SwvkBufferSlice(const Rc<SwvkBufferView>& view) noexcept
        : SwvkBufferSlice(Rc<SwvkBuffer>(view->buffer()), view->info().offset, view->info().size) {}

    ~SwvkBufferSlice()                               = default;

    SwvkBufferSlice(const SwvkBufferSlice&) noexcept = default;
    SwvkBufferSlice(SwvkBufferSlice&&) noexcept      = default;

    auto operator=(const SwvkBufferSlice& other) noexcept -> SwvkBufferSlice& {
      // Spares the two atomic operations in the common case of a new range of the same buffer
      if (m_buffer != other.m_buffer) {
        m_buffer = other.m_buffer;
      }

      m_offset = other.m_offset;
      m_length = other.m_length;
      return *this;
    }

    auto operator=(SwvkBufferSlice&&) noexcept -> SwvkBufferSlice& = default;

    /// @returns Offset of the slice in the buffer, in bytes
    [[nodiscard]] auto offset() const noexcept -> usize { return m_offset; }

    /// @returns Length of the slice, in bytes
    [[nodiscard]] auto length() const noexcept -> usize { return m_length; }

    /// @brief Underlying buffer
    /// @returns The virtual buffer
    [[nodiscard]] auto buffer() const noexcept -> const Rc<SwvkBuffer>& { return m_buffer; }

    /// @brief Buffer info
    ///
    /// Retrieves the properties of the underlying virtual buffer. Should not be used directly by
    /// client APIs. The slice must be defined.
    /// @returns Buffer properties
    [[nodiscard]] auto bufferInfo() const noexcept -> const SwvkBufferCreateInfo& {
      return m_buffer->info();
    }

    /// @brief Buffer sub slice
    ///
    /// Takes a sub slice from this slice.
    /// @param offset Sub slice offset
    /// @param length Sub slice length
    /// @returns The sub slice object
    [[nodiscard]] auto subSlice(VkDeviceSize offset, VkDeviceSize length) const noexcept
      -> SwvkBufferSlice {
      return {m_buffer, m_offset + offset, length};
    }

    /// @brief Checks whether the slice is valid
    ///
    /// A buffer slice that does not point to any virtual buffer object is considered undefined and
    /// cannot be used for any operations.
    /// @returns @c true if the slice is defined
    [[nodiscard]] auto defined() const noexcept -> bool { return m_buffer != nullptr; }

    /// @brief Retrieves buffer slice handle
    ///
    /// Returns the buffer handle and offset
    /// @returns Buffer slice handle, empty if the slice is undefined
    [[nodiscard]] auto getSliceInfo() const noexcept -> SwvkResourceBufferInfo {
      return m_buffer != nullptr ? m_buffer->getSliceInfo(m_offset, m_length)
                                 : SwvkResourceBufferInfo{};
    }

    /// @brief Retrieves sub slice handle
    /// @param offset Offset into the slice
    /// @param length Sub slice length
    /// @returns Buffer slice handle, empty if the slice is undefined
    [[nodiscard]] auto getSliceInfo(VkDeviceSize offset, VkDeviceSize length) const noexcept
      -> SwvkResourceBufferInfo {
      return m_buffer != nullptr ? m_buffer->getSliceInfo(m_offset + offset, length)
                                 : SwvkResourceBufferInfo{};
    }

    /// @brief Retrieves descriptor info. The slice must be defined.
    /// @returns Buffer slice descriptor
    [[nodiscard]] auto getDescriptor() const noexcept -> SwvkLegacyDescriptor {
      return m_buffer->getDescriptor(m_offset, m_length);
    }

    /// @brief Pointer to mapped memory region
    /// @param offset Offset into the slice
    /// @returns Pointer into mapped buffer memory, or null if there is none
    [[nodiscard]] auto mapPtr(VkDeviceSize offset) const noexcept -> void* {
      return m_buffer != nullptr ? m_buffer->mapPtr(m_offset + offset) : nullptr;
    }

    /// @brief Checks whether two slices are equal
    ///
    /// Two slices are considered equal if they point to the same memory region within the same
    /// buffer.
    /// @param other The slice to compare to
    /// @returns @c true if the two slices are the same
    [[nodiscard]] auto matches(const SwvkBufferSlice& other) const noexcept -> bool {
      return matchesBuffer(other) && matchesRange(other);
    }

    /// @brief Checks whether two slices are from the same buffer
    ///
    /// This returns @c true if the two slices are taken from the same buffer, but may have
    /// different ranges.
    /// @param other The slice to compare to
    /// @returns @c true if the buffer objects are the same
    [[nodiscard]] auto matchesBuffer(const SwvkBufferSlice& other) const noexcept -> bool {
      return m_buffer == other.m_buffer;
    }

    /// @brief Checks whether two slices have the same range
    ///
    /// This returns @c true if the two slices have the same offset and size, even if the buffers
    /// are different. May be useful if the buffers are known to be the same.
    /// @param other The slice to compare to
    /// @returns @c true if the ranges are the same
    [[nodiscard]] auto matchesRange(const SwvkBufferSlice& other) const noexcept -> bool {
      return m_offset == other.m_offset && m_length == other.m_length;
    }

    /// @brief Sets buffer range
    /// @param offset New offset
    /// @param length New length
    void setRange(VkDeviceSize offset, VkDeviceSize length) noexcept {
      m_offset = offset;
      m_length = length;
    }

  private:
    Rc<SwvkBuffer> m_buffer;
    VkDeviceSize   m_offset = 0U;
    VkDeviceSize   m_length = 0U;
};

inline auto SwvkBufferView::getDescriptor(bool raw) -> const SwvkDescriptor* {
  if (m_version < m_buffer->m_version) [[unlikely]] {
    updateViews();
  }

  return raw ? m_raw : m_formatted;
}

inline auto SwvkBufferView::getSliceInfo() const noexcept -> SwvkResourceBufferInfo {
  return m_buffer->getSliceInfo(m_key.offset, m_key.size);
}

DAKTLIB_ALWAYS_INLINE inline void SwvkBufferView::incRef() noexcept {
  m_buffer->incRef();
}

DAKTLIB_ALWAYS_INLINE inline void SwvkBufferView::decRef() {
  m_buffer->decRef();
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_BUFFER_HXX
