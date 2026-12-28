/// @file barrier.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Tracking of resource accesses, and batching of the barriers between them
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_BARRIER_HXX
#define SWVK_SWTOR_VK_BARRIER_HXX

#include <core/config>

#include <algorithm>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkBuffer;
class SwvkBufferView;
class SwvkDevice;
class SwvkImage;
class SwvkImageView;

/// @brief Resource access info
///
/// Describes how a command uses a range of either a buffer or an image. Does not own the resource.
struct SwvkResourceAccess {
    SwvkResourceAccess() noexcept = default;

    /// @brief Access to a range of a buffer, in bytes
    SwvkResourceAccess(SwvkBuffer&           resource,
                       VkDeviceSize          offset,
                       VkDeviceSize          size,
                       VkPipelineStageFlags2 dstStages,
                       VkAccessFlags2        dstAccess) noexcept;

    /// @brief Access to everything that a buffer view covers
    SwvkResourceAccess(SwvkBufferView&       view,
                       VkPipelineStageFlags2 dstStages,
                       VkAccessFlags2        dstAccess) noexcept;

    /// @brief Access to a range of a buffer view
    /// @param view The view
    /// @param offset First element, or byte if the view has no format
    /// @param size Number of elements, or bytes if the view has no format
    /// @param dstStages Stages that access the buffer
    /// @param dstAccess Kinds of access
    SwvkResourceAccess(SwvkBufferView&       view,
                       VkDeviceSize          offset,
                       VkDeviceSize          size,
                       VkPipelineStageFlags2 dstStages,
                       VkAccessFlags2        dstAccess) noexcept;

    /// @brief Access to subresources of an image
    /// @param resource The image
    /// @param subresources Subresources
    /// @param dstLayout Layout that the access needs
    /// @param dstStages Stages that access the image
    /// @param dstAccess Kinds of access
    /// @param discardImage Whether the previous contents are not needed
    SwvkResourceAccess(SwvkImage&                     resource,
                       const VkImageSubresourceRange& subresources,
                       VkImageLayout                  dstLayout,
                       VkPipelineStageFlags2          dstStages,
                       VkAccessFlags2                 dstAccess,
                       bool                           discardImage) noexcept;

    /// @brief Access to everything that an image view covers, in the layout of the view
    SwvkResourceAccess(SwvkImageView&        view,
                       VkPipelineStageFlags2 dstStages,
                       VkAccessFlags2        dstAccess,
                       bool                  discardView) noexcept;

    VkPipelineStageFlags2   stages            = 0U;
    VkAccessFlags2          access            = 0U;

    SwvkBuffer*             buffer            = nullptr;
    VkDeviceSize            bufferOffset      = 0U;
    VkDeviceSize            bufferSize        = 0U;

    SwvkImage*              image             = nullptr;
    VkImageSubresourceRange imageSubresources = {};
    VkOffset3D              imageOffset       = {};
    VkExtent3D              imageExtent       = {};
    VkImageLayout           imageLayout       = VK_IMAGE_LAYOUT_UNDEFINED;
    bool                    discard           = false;
};

/// @brief Address range
struct SwvkAddressRange {
    /// Unique resource handle
    bit::Uint48T resource = bit::Uint48T(0U);
    /// Access modes used for the given address range
    SwvkAccessOp accessOp;
    /// Range start. For buffers, this shall be a byte offset, images can encode the first
    /// subresource index here.
    uint64t rangeStart          = 0U;
    /// Range end. For buffers, this is the offset of the last byte included in the range, i.e.
    /// offset + size - 1. For images, this is the last subresource included in the range.
    uint64t            rangeEnd = 0U;

    [[nodiscard]] auto contains(const SwvkAddressRange& other) const noexcept -> bool {
      return resourceId()
             == other.resourceId()
             && rangeStart
             <= other.rangeStart
             && rangeEnd
             >= other.rangeEnd;
    }

    [[nodiscard]] auto overlaps(const SwvkAddressRange& other) const noexcept -> bool {
      return resourceId()
             == other.resourceId()
             && rangeEnd
             >= other.rangeStart
             && rangeStart
             <= other.rangeEnd;
    }

    /// @returns Whether the range is ordered before another, by resource and then by start
    [[nodiscard]] auto lt(const SwvkAddressRange& other) const noexcept -> bool {
      return resourceId()
             < other.resourceId()
             || (resourceId() == other.resourceId() && rangeStart < other.rangeStart);
    }

    /// @returns The resource handle as a regular integer
    [[nodiscard]] auto resourceId() const noexcept -> uint64t {
      return static_cast<uint64t>(resource);
    }
};

/// @brief Barrier tree node
///
/// Node of a red-black tree, consisting of a packed node header as well as a resource address
/// range. Node index 0 stands for no node. Children are numbered 0 (left) and 1 (right).
class SwvkBarrierTreeNode {

  public:
    /// @returns Address range of the node
    [[nodiscard]] auto range() noexcept -> SwvkAddressRange& { return m_range; }
    [[nodiscard]] auto range() const noexcept -> const SwvkAddressRange& { return m_range; }

    /// @brief Forgets the links and makes the node black
    void clearHeader() noexcept { m_header = 0U; }

    void setRed(bool red) noexcept {
      m_header &= ~uint64t{1U};
      m_header |= red ? 1U : 0U;
    }

    [[nodiscard]] auto isRed() const noexcept -> bool { return (m_header & 1U) != 0U; }

    void               setParent(uint32t node) noexcept { setIndex(kParentShift, node); }

    void setChild(uint32t index, uint32t node) noexcept { setIndex(childShift(index), node); }

    [[nodiscard]] auto parent() const noexcept -> uint32t { return getIndex(kParentShift); }

    [[nodiscard]] auto child(uint32t index) const noexcept -> uint32t {
      return getIndex(childShift(index));
    }

  private:
    static constexpr uint32t kIndexBits          = 21U;
    static constexpr uint64t kIndexMask          = (uint64t{1U} << kIndexBits) - 1U;

    static constexpr uint32t kChildShift         = 1U;
    static constexpr uint32t kParentShift        = kChildShift + (2U * kIndexBits);

    /// Packed node indices and node color:
    /// [0:0]: Set if the node is red, clear otherwise.
    /// [21:1]: Index of the left child node, may be 0.
    /// [42:22]: Index of the right child node, may be 0.
    /// [63:43]: Index of the parent node, 0 for the root.
    uint64t                             m_header = 0U;

    SwvkAddressRange                    m_range;

    [[nodiscard]] static constexpr auto childShift(uint32t index) noexcept -> uint32t {
      return kChildShift + (index * kIndexBits);
    }

    void setIndex(uint32t shift, uint32t node) noexcept {
      m_header &= ~(kIndexMask << shift);
      m_header |= uint64t{node} << shift;
    }

    [[nodiscard]] auto getIndex(uint32t shift) const noexcept -> uint32t {
      return static_cast<uint32t>((m_header >> shift) & kIndexMask);
    }
};

/// @brief Barrier tracker
///
/// Provides a two-part hash table for read and written resource ranges, which is backed by binary
/// trees to handle individual address ranges as well as collisions.
class SwvkBarrierTracker {

  public:
    SwvkBarrierTracker();

    /// @brief Checks whether there is a pending access of a given type
    ///
    /// Accesses with the same order-invariant operation do not conflict.
    /// @param range Resource range
    /// @param accessType Access type, read or write
    /// @returns @c true if the range has a pending access
    [[nodiscard]] auto findRange(const SwvkAddressRange& range, SwvkAccess accessType) const
      -> bool;

    /// @brief Inserts address range for a given access type
    /// @param range Resource range
    /// @param accessType Access type, read or write
    void insertRange(const SwvkAddressRange& range, SwvkAccess accessType);

    /// @brief Clears the entire structure
    ///
    /// Invalidates all hash table entries and trees.
    void clear();

    /// @brief Checks whether any resources are dirty
    /// @returns @c true if the tracker is empty.
    [[nodiscard]] auto empty() const noexcept -> bool { return m_root_mask_valid == 0U; }

  private:
    /// Number of hash table entries for each access type. All of them fit in a 64-bit mask.
    static constexpr uint32t kHashTableSize               = 32U;

    /// Trees that have a root, one bit per root node starting with node 1
    uint64t m_root_mask_valid                             = 0U;
    /// Trees that may have more nodes than the root
    uint64t                           m_root_mask_subtree = 0U;

    dakt::vector<SwvkBarrierTreeNode> m_nodes;
    /// Free nodes. These may still have children, which are then free as well.
    dakt::vector<uint32t> m_free;

    auto                  allocateNode() -> uint32t;

    void                  freeNode(uint32t node);

    /// @returns Any node of the tree that overlaps the range, or 0
    [[nodiscard]] auto findNode(const SwvkAddressRange& range, uint32t rootIndex) const -> uint32t;

    /// @returns A node that overlaps the range, in which case nothing was inserted, or 0
    auto insertNode(const SwvkAddressRange& range, uint32t rootIndex) -> uint32t;

    void removeNode(uint32t nodeIndex, uint32t rootIndex);

    /// @brief Extends a node to include the range, along with all other nodes it overlaps
    void mergeRange(const SwvkAddressRange& range, uint32t nodeIndex, uint32t rootIndex);

    void rebalancePostInsert(uint32t nodeIndex, uint32t rootIndex);

    /// @brief Rotates a subtree
    /// @param nodeIndex Root of the subtree. It stays the root, with another address range.
    /// @param rootIndex Root of the tree
    /// @param side Child that gets one level deeper: 0 for a left rotation, 1 for a right one
    void rotate(uint32t nodeIndex, uint32t rootIndex, uint32t side);

    /// @returns Index of the root node of the tree for a resource and access type
    [[nodiscard]] static auto computeRootIndex(const SwvkAddressRange& range,
                                               SwvkAccess              access) noexcept -> uint32t;
};

/// @brief Barrier batch
///
/// Simple helper class to accumulate barriers that can then be recorded into a command buffer in a
/// single step.
class SwvkBarrierBatch {

  public:
    /// @param device The device, only used during construction
    /// @param cmdBuffer Command buffer that the barriers are recorded into
    SwvkBarrierBatch(const SwvkDevice& device, SwvkCmdBuffer cmdBuffer);

    /// @brief Adds a memory barrier
    ///
    /// Host read access will only be flushed at the end of a command list.
    /// @param barrier Memory barrier
    void addMemoryBarrier(const VkMemoryBarrier2& barrier);

    /// @brief Adds an image barrier
    ///
    /// This will automatically turn into a normal memory barrier if no queue family ownership
    /// transfer or layout transition happens, unless the device prefers image barriers.
    /// @param barrier Image barrier
    void addImageBarrier(const VkImageMemoryBarrier2& barrier);

    /// @brief Flushes batched memory barriers
    /// @param list Command list
    void flush(const Rc<SwvkCommandList>& list);

    /// @brief Flushes batched memory and host barriers
    /// @param list Command list
    void finalize(const Rc<SwvkCommandList>& list);

    /// @returns Whether @ref flush would do nothing
    [[nodiscard]] auto isEmpty() const noexcept -> bool {
      return (m_memory_barrier.srcStageMask | m_memory_barrier.dstStageMask)
             == 0U
             && m_image_barriers.empty();
    }

    /// @brief Check whether there are pending layout transitions
    /// @returns @c true if there are any image layout transitions
    [[nodiscard]] auto hasLayoutTransitions() const noexcept -> bool {
      return !m_image_barriers.empty();
    }

    /// @brief Checks whether there are barriers using the given source stages
    /// @returns @c true if any barriers use the given source stages
    [[nodiscard]] auto hasPendingStages(VkPipelineStageFlags2 stages) const noexcept -> bool {
      return anyBarrier(
        [stages](const auto& barrier) -> bool { return (barrier.srcStageMask & stages) != 0U; });
    }

    /// @brief Checks whether there are barriers using any of the given access flags
    /// @returns @c true if any barriers use the given source access flags
    [[nodiscard]] auto hasPendingAccess(VkAccessFlags2 access) const noexcept -> bool {
      access |= VK_ACCESS_2_MEMORY_WRITE_BIT;

      return anyBarrier(
        [access](const auto& barrier) -> bool { return (barrier.srcAccessMask & access) != 0U; });
    }

    /// @brief Checks whether there are barriers targeting any of the given access flags
    /// @param access Access flags to check. Will implicitly also include checks for memory
    ///               read/write as necessary.
    /// @returns @c true if any barriers use the given destination access flags
    [[nodiscard]] auto hasTargetAccess(VkAccessFlags2 access) const noexcept -> bool {
      if ((access & vk::kAccessReadMask) != 0U) {
        access |= VK_ACCESS_2_MEMORY_READ_BIT;
      }

      if ((access & vk::kAccessWriteMask) != 0U) {
        access |= VK_ACCESS_2_MEMORY_WRITE_BIT;
      }

      return anyBarrier(
        [access](const auto& barrier) -> bool { return (barrier.dstAccessMask & access) != 0U; });
    }

  private:
    SwvkCmdBuffer m_cmd_buffer                                = SwvkCmdBuffer::kExecBuffer;

    /// Whether image barriers without a layout transition stay image barriers
    bool                                m_keep_image_barriers = false;

    VkMemoryBarrier2                    m_memory_barrier;

    VkPipelineStageFlags2               m_host_src_stages = 0U;
    VkAccessFlags2                      m_host_dst_access = 0U;

    dakt::vector<VkImageMemoryBarrier2> m_image_barriers;

    /// @returns Whether the predicate holds for the memory barrier or any of the image barriers
    template <typename Pred>
    [[nodiscard]] auto anyBarrier(const Pred& pred) const noexcept -> bool {
      return pred(m_memory_barrier) || dakt::ranges::any_of(m_image_barriers, pred);
    }

    /// @brief Takes note of accesses by the host, which are made visible by @ref finalize
    void addHostAccess(VkPipelineStageFlags2 srcStages, VkAccessFlags2 dstAccess) noexcept;

    /// @brief Adds the device stages and accesses of a barrier to the memory barrier
    template <typename Barrier> void mergeBarrier(const Barrier& barrier) noexcept;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_BARRIER_HXX
