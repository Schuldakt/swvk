/// @file barrier.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Tracking of resource accesses, and batching of the barriers between them
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns The bit that stands for a root node in the masks of the tracker
[[nodiscard]] constexpr auto rootBit(uint32t rootIndex) noexcept -> uint64t {
  return uint64t{1U} << (rootIndex - 1U);
}

/// @returns Size of the unit that ranges of a buffer view are given in
///
/// Views without a format use bytes. Upstream means to do the same, but tests for a missing format
/// info. There is one for @c VK_FORMAT_UNDEFINED, with an element size of 0, so that the access had
/// no size and was never waited for.
[[nodiscard]] auto getElementSize(const SwvkBufferView& view) noexcept -> VkDeviceSize {
  const SwvkFormatInfo* pFormatInfo = view.formatInfo();
  return pFormatInfo != nullptr && pFormatInfo->elementSize != 0U ? pFormatInfo->elementSize : 1U;
}

} // namespace

SwvkResourceAccess::SwvkResourceAccess(SwvkBuffer&           resource,
                                       VkDeviceSize          offset,
                                       VkDeviceSize          size,
                                       VkPipelineStageFlags2 dstStages,
                                       VkAccessFlags2        dstAccess) noexcept
    : stages(dstStages)
    , access(dstAccess)
    , buffer(&resource)
    , bufferOffset(offset)
    , bufferSize(size) {
}

SwvkResourceAccess::SwvkResourceAccess(SwvkBufferView&       view,
                                       VkPipelineStageFlags2 dstStages,
                                       VkAccessFlags2        dstAccess) noexcept
    : stages(dstStages)
    , access(dstAccess)
    , buffer(view.buffer())
    , bufferOffset(view.info().offset)
    , bufferSize(view.info().size) {
}

SwvkResourceAccess::SwvkResourceAccess(SwvkBufferView&       view,
                                       VkDeviceSize          offset,
                                       VkDeviceSize          size,
                                       VkPipelineStageFlags2 dstStages,
                                       VkAccessFlags2        dstAccess) noexcept
    : stages(dstStages)
    , access(dstAccess)
    , buffer(view.buffer())
    , bufferOffset((getElementSize(view) * offset) + view.info().offset)
    , bufferSize(getElementSize(view) * size) {
}

SwvkResourceAccess::SwvkResourceAccess(SwvkImage&                     resource,
                                       const VkImageSubresourceRange& subresources,
                                       VkImageLayout                  dstLayout,
                                       VkPipelineStageFlags2          dstStages,
                                       VkAccessFlags2                 dstAccess,
                                       bool                           discardImage) noexcept
    : stages(dstStages)
    , access(dstAccess)
    , image(&resource)
    , imageSubresources(subresources)
    , imageLayout(dstLayout)
    , discard(discardImage) {
}

SwvkResourceAccess::SwvkResourceAccess(SwvkImageView&        view,
                                       VkPipelineStageFlags2 dstStages,
                                       VkAccessFlags2        dstAccess,
                                       bool                  discardView) noexcept
    : stages(dstStages)
    , access(dstAccess)
    , image(view.image())
    , imageSubresources(view.imageSubresources())
    , imageLayout(view.getLayout())
    , discard(discardView) {
}

SwvkBarrierTracker::SwvkBarrierTracker() {
  // Having an accessible 0 node makes certain things easier to implement and allows us to use 0 as
  // an invalid node index. After it come the root nodes for the implicit hash table.
  m_nodes.resize((2U * kHashTableSize) + 1U);
}

auto SwvkBarrierTracker::findRange(const SwvkAddressRange& range, SwvkAccess accessType) const
  -> bool {
  const uint32t NodeIndex = findNode(range, computeRootIndex(range, accessType));

  if (NodeIndex == 0U || range.accessOp == SwvkAccessOp()) [[likely]] {
    return NodeIndex != 0U;
  }

  // If we are checking for a specific order-invariant store op, the op must have been the only op
  // used to access the resource, and the tracked range must cover the requested range in its
  // entirety so we can rule out that other parts of the resource have been accessed in a different
  // way.
  const SwvkAddressRange& tracked = m_nodes[NodeIndex].range();
  return tracked.accessOp != range.accessOp || !tracked.contains(range);
}

void SwvkBarrierTracker::insertRange(const SwvkAddressRange& range, SwvkAccess accessType) {
  // If we can just insert the node with no conflicts, we don't have to do anything.
  const uint32t RootIndex = computeRootIndex(range, accessType);
  const uint32t NodeIndex = insertNode(range, RootIndex);

  if (NodeIndex == 0U) [[likely]] {
    return;
  }

  // If there's an existing node and it contains the entire range we want to add already, also don't
  // do anything. If there are conflicting access ops, reset it.
  SwvkAddressRange& tracked = m_nodes[NodeIndex].range();

  if (tracked.accessOp != range.accessOp) {
    tracked.accessOp = SwvkAccessOp();
  }

  if (!tracked.contains(range)) {
    mergeRange(range, NodeIndex, RootIndex);
  }
}

void SwvkBarrierTracker::mergeRange(const SwvkAddressRange& range,
                                    uint32t                 nodeIndex,
                                    uint32t                 rootIndex) {
  // Check if there are any other overlapping ranges. If that is not the case, simply update the
  // range we found.
  SwvkAddressRange& tracked    = m_nodes[nodeIndex].range();
  bool              hasOverlap = false;

  if (range.rangeStart < tracked.rangeStart) {
    SwvkAddressRange before;
    before.resource   = range.resource;
    before.rangeStart = range.rangeStart;
    before.rangeEnd   = tracked.rangeStart - 1U;

    hasOverlap        = findNode(before, rootIndex) != 0U;
  }

  if (range.rangeEnd > tracked.rangeEnd && !hasOverlap) {
    SwvkAddressRange after;
    after.resource   = range.resource;
    after.rangeStart = tracked.rangeEnd + 1U;
    after.rangeEnd   = range.rangeEnd;

    hasOverlap       = findNode(after, rootIndex) != 0U;
  }

  if (!hasOverlap) {
    tracked.rangeStart = dakt::min(tracked.rangeStart, range.rangeStart);
    tracked.rangeEnd   = dakt::max(tracked.rangeEnd, range.rangeEnd);
    return;
  }

  // If there are multiple ranges overlapping the one being inserted, remove them all and insert the
  // merged range.
  SwvkAddressRange mergedRange = range;

  while (nodeIndex != 0U) {
    const SwvkAddressRange Removed = m_nodes[nodeIndex].range();

    mergedRange.rangeStart         = dakt::min(mergedRange.rangeStart, Removed.rangeStart);
    mergedRange.rangeEnd           = dakt::max(mergedRange.rangeEnd, Removed.rangeEnd);

    if (mergedRange.accessOp != Removed.accessOp) {
      mergedRange.accessOp = SwvkAccessOp();
    }

    removeNode(nodeIndex, rootIndex);

    nodeIndex = findNode(range, rootIndex);
  }

  insertNode(mergedRange, rootIndex);
}

void SwvkBarrierTracker::clear() {
  m_root_mask_valid = 0U;

  // Free subtrees if any, but keep the root nodes intact. The nodes further down are freed when
  // their parents are allocated again.
  for (; m_root_mask_subtree != 0U; m_root_mask_subtree &= m_root_mask_subtree - 1U) {
    SwvkBarrierTreeNode& root = m_nodes[bit::tzCnt(m_root_mask_subtree) + 1U];

    freeNode(root.child(0U));
    freeNode(root.child(1U));

    root.clearHeader();
  }
}

auto SwvkBarrierTracker::allocateNode() -> uint32t {
  if (m_free.empty()) {
    // Allocate entirely new node in the array
    m_nodes.emplace_back();
    return static_cast<uint32t>(m_nodes.size() - 1U);
  }

  const uint32t NodeIndex = m_free.back();
  m_free.pop_back();

  // Free any subtree that the node might still have
  SwvkBarrierTreeNode& node = m_nodes[NodeIndex];
  freeNode(node.child(0U));
  freeNode(node.child(1U));

  node.clearHeader();
  return NodeIndex;
}

void SwvkBarrierTracker::freeNode(uint32t node) {
  if (node != 0U) {
    m_free.push_back(node);
  }
}

auto SwvkBarrierTracker::findNode(const SwvkAddressRange& range, uint32t rootIndex) const
  -> uint32t {
  // Check if the given root is valid at all
  if ((m_root_mask_valid & rootBit(rootIndex)) == 0U) {
    return 0U;
  }

  // Traverse search tree normally
  uint32t nodeIndex = rootIndex;

  while (nodeIndex != 0U) {
    const SwvkBarrierTreeNode& node = m_nodes[nodeIndex];

    if (node.range().overlaps(range)) {
      return nodeIndex;
    }

    nodeIndex = node.child(node.range().lt(range) ? 1U : 0U);
  }

  return 0U;
}

auto SwvkBarrierTracker::insertNode(const SwvkAddressRange& range, uint32t rootIndex) -> uint32t {
  // Check if the given root is valid at all
  if ((m_root_mask_valid & rootBit(rootIndex)) == 0U) {
    m_root_mask_valid         |= rootBit(rootIndex);

    // Update root node as necessary. Also reset its red-ness if we set it during deletion.
    SwvkBarrierTreeNode& root  = m_nodes[rootIndex];
    root.clearHeader();
    root.range() = range;
    return 0U;
  }

  // Traverse tree and abort if we find any range overlapping the one we're trying to insert.
  uint32t parentIndex = 0U;
  uint32t childIndex  = 0U;

  for (uint32t next = rootIndex; next != 0U; next = m_nodes[parentIndex].child(childIndex)) {
    const SwvkAddressRange& tracked = m_nodes[next].range();

    if (tracked.overlaps(range)) {
      return next;
    }

    parentIndex = next;
    childIndex  = tracked.lt(range) ? 1U : 0U;
  }

  // Create and insert new node into the tree
  const uint32t NodeIndex = allocateNode();

  m_nodes[parentIndex].setChild(childIndex, NodeIndex);

  SwvkBarrierTreeNode& node = m_nodes[NodeIndex];
  node.setRed(true);
  node.setParent(parentIndex);
  node.range() = range;

  // Only do the fixup to maintain red-black properties if we haven't marked the root node as red in
  // a deletion.
  if (parentIndex != rootIndex && !m_nodes[rootIndex].isRed()) {
    rebalancePostInsert(NodeIndex, rootIndex);
  }

  m_root_mask_subtree |= rootBit(rootIndex);
  return 0U;
}

void SwvkBarrierTracker::removeNode(uint32t nodeIndex, uint32t rootIndex) {
  if (const uint32t Right = m_nodes[nodeIndex].child(1U);
      Right != 0U && m_nodes[nodeIndex].child(0U) != 0U) {
    // Both children are valid. Take the payload from the smallest node in the right subtree and
    // delete that node instead.
    uint32t smallest = Right;

    while (m_nodes[smallest].child(0U) != 0U) {
      smallest = m_nodes[smallest].child(0U);
    }

    m_nodes[nodeIndex].range() = m_nodes[smallest].range();
    nodeIndex                  = smallest;
  }

  SwvkBarrierTreeNode& node = m_nodes[nodeIndex];

  // Deletion is expected to be exceptionally rare, to the point of being irrelevant in practice
  // since it can only ever happen if an app reads multiple disjoint blocks of a resource and then
  // reads another range covering multiple of those blocks again. Instead of implementing a complex
  // post-delete fixup, mark the root as red and allow the tree to go unbalanced until the next
  // reset.
  if (!node.isRed() && nodeIndex != rootIndex) {
    m_nodes[rootIndex].setRed(true);
  }

  // We're deleting a node with one or no children. To avoid special-casing the root node, copy the
  // child node to it and update links as necessary.
  if (const uint32t ChildIndex = dakt::max(node.child(0U), node.child(1U)); ChildIndex != 0U) {
    SwvkBarrierTreeNode& child = m_nodes[ChildIndex];

    for (const uint32t Side : {0U, 1U}) {
      const uint32t Grandchild = child.child(Side);
      node.setChild(Side, Grandchild);

      if (Grandchild != 0U) {
        m_nodes[Grandchild].setParent(nodeIndex);
      }
    }

    if (nodeIndex != rootIndex) {
      node.setRed(child.isRed());
    }

    node.range() = child.range();

    child.clearHeader();
    freeNode(ChildIndex);
  } else if (nodeIndex != rootIndex) {
    // Removing leaf node, update parent link and move on.
    SwvkBarrierTreeNode& parent = m_nodes[node.parent()];
    parent.setChild(parent.child(1U) == nodeIndex ? 1U : 0U, 0U);

    node.clearHeader();
    freeNode(nodeIndex);
  } else {
    // Removing root with no children, mark tree as invalid
    m_root_mask_subtree &= ~rootBit(rootIndex);
    m_root_mask_valid   &= ~rootBit(rootIndex);
  }
}

void SwvkBarrierTracker::rebalancePostInsert(uint32t nodeIndex, uint32t rootIndex) {
  while (nodeIndex != rootIndex) {
    const uint32t        ParentIndex = m_nodes[nodeIndex].parent();
    SwvkBarrierTreeNode& parent      = m_nodes[ParentIndex];

    if (!parent.isRed()) {
      break;
    }

    const uint32t        GrandparentIndex = parent.parent();
    SwvkBarrierTreeNode& grandparent      = m_nodes[GrandparentIndex];

    // Which child of the grandparent the parent is, and the other one
    const uint32t Side                    = grandparent.child(1U) == ParentIndex ? 1U : 0U;
    const uint32t Other                   = 1U - Side;
    const uint32t UncleIndex              = grandparent.child(Other);

    if (UncleIndex != 0U && m_nodes[UncleIndex].isRed()) {
      grandparent.setRed(true);
      m_nodes[UncleIndex].setRed(false);
      parent.setRed(false);

      nodeIndex = GrandparentIndex;
    } else {
      if (parent.child(Other) == nodeIndex) {
        rotate(ParentIndex, rootIndex, Side);
      }

      parent.setRed(false);
      grandparent.setRed(true);

      rotate(GrandparentIndex, rootIndex, Other);
    }
  }

  m_nodes[rootIndex].setRed(false);
}

void SwvkBarrierTracker::rotate(uint32t nodeIndex, uint32t rootIndex, uint32t side) {
  // This implements rotations in such a way that the node to rotate around does not move. This is
  // important to avoid having a special case for the root node, and avoids having to access the
  // parent.
  const uint32t        Other = 1U - side;

  SwvkBarrierTreeNode& node  = m_nodes[nodeIndex];

  const uint32t        Near  = node.child(side);
  const uint32t        Pivot = node.child(Other);

  SwvkBarrierTreeNode& pivot = m_nodes[Pivot];

  const uint32t        Inner = pivot.child(side);
  const uint32t        Outer = pivot.child(Other);

  // Either may be node 0, whose links have no meaning
  m_nodes[Near].setParent(Pivot);
  m_nodes[Outer].setParent(nodeIndex);

  const bool bRed = pivot.isRed();
  pivot.setRed(node.isRed());
  pivot.setChild(side, Near);
  pivot.setChild(Other, Inner);

  node.setRed(bRed && nodeIndex != rootIndex);
  node.setChild(side, Pivot);
  node.setChild(Other, Outer);

  dakt::swap(node.range(), pivot.range());
}

auto SwvkBarrierTracker::computeRootIndex(const SwvkAddressRange& range, SwvkAccess access) noexcept
  -> uint32t {
  constexpr uint64t kFactor     = 93'887U;
  constexpr uint32t kHashShift  = 16U;

  uint64t           hash        = range.resourceId() * kFactor;
  hash                         ^= hash >> kHashShift;

  // Reserve the upper half of the implicit hash table for written ranges, and add 1 because 0
  // refers to the actual null node.
  return 1U
         + static_cast<uint32t>(hash % kHashTableSize)
         + (access == SwvkAccess::kWrite ? kHashTableSize : 0U);
}

SwvkBarrierBatch::SwvkBarrierBatch(const SwvkDevice& device, SwvkCmdBuffer cmdBuffer)
    : m_cmd_buffer(cmdBuffer)
    , m_keep_image_barriers(device.perfHints().preferRenderPassOps)
    , m_memory_barrier(vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2)) {
}

void SwvkBarrierBatch::addHostAccess(VkPipelineStageFlags2 srcStages,
                                     VkAccessFlags2        dstAccess) noexcept {
  if ((dstAccess & vk::kAccessHostMask) != 0U) [[unlikely]] {
    m_host_src_stages |= srcStages & vk::kStageDeviceMask;
    m_host_dst_access |= dstAccess & vk::kAccessHostMask;
  }
}

template <typename Barrier> void SwvkBarrierBatch::mergeBarrier(const Barrier& barrier) noexcept {
  m_memory_barrier.srcStageMask  |= barrier.srcStageMask & vk::kStageDeviceMask;
  m_memory_barrier.srcAccessMask |= barrier.srcAccessMask & vk::kAccessWriteMask;
  m_memory_barrier.dstStageMask  |= barrier.dstStageMask & vk::kStageDeviceMask;
  m_memory_barrier.dstAccessMask |= barrier.dstAccessMask & vk::kAccessDeviceMask;
}

void SwvkBarrierBatch::addMemoryBarrier(const VkMemoryBarrier2& barrier) {
  addHostAccess(barrier.srcStageMask, barrier.dstAccessMask);
  mergeBarrier(barrier);
}

void SwvkBarrierBatch::addImageBarrier(const VkImageMemoryBarrier2& barrier) {
  addHostAccess(barrier.srcStageMask, barrier.dstAccessMask);

  if (barrier.oldLayout
      == barrier.newLayout
      && barrier.srcQueueFamilyIndex
      == barrier.dstQueueFamilyIndex
      && !m_keep_image_barriers) {
    mergeBarrier(barrier);
    return;
  }

  VkImageMemoryBarrier2& entry  = m_image_barriers.emplace_back(barrier);

  entry.srcStageMask           &= vk::kStageDeviceMask;
  entry.srcAccessMask          &= vk::kAccessWriteMask;
  entry.dstStageMask           &= vk::kStageDeviceMask;
  entry.dstAccessMask          &= vk::kAccessDeviceMask;
}

void SwvkBarrierBatch::flush(const Rc<SwvkCommandList>& list) {
  if (isEmpty()) {
    return;
  }

  auto depInfo = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);

  if ((m_memory_barrier.srcStageMask | m_memory_barrier.dstStageMask) != 0U) {
    depInfo.memoryBarrierCount = 1U;
    depInfo.pMemoryBarriers    = &m_memory_barrier;
  }

  if (!m_image_barriers.empty()) {
    depInfo.imageMemoryBarrierCount = static_cast<uint32t>(m_image_barriers.size());
    depInfo.pImageMemoryBarriers    = m_image_barriers.data();
  }

  list->cmdPipelineBarrier(m_cmd_buffer, depInfo);

  m_memory_barrier.srcStageMask  = 0U;
  m_memory_barrier.srcAccessMask = 0U;
  m_memory_barrier.dstStageMask  = 0U;
  m_memory_barrier.dstAccessMask = 0U;

  m_image_barriers.clear();
}

void SwvkBarrierBatch::finalize(const Rc<SwvkCommandList>& list) {
  if (m_host_dst_access != 0U) {
    m_memory_barrier.srcStageMask  |= m_host_src_stages;
    m_memory_barrier.dstStageMask  |= VK_PIPELINE_STAGE_2_HOST_BIT;
    m_memory_barrier.dstAccessMask |= m_host_dst_access;

    m_host_src_stages               = 0U;
    m_host_dst_access               = 0U;
  }

  flush(list);
}

DAKTLIB_END_NAMESPACE_SWVK
