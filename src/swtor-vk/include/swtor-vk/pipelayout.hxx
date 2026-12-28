/// @file pipelayout.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Descriptor set layouts, push data blocks and pipeline layouts
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_PIPELAYOUT_HXX
#define SWVK_SWTOR_VK_PIPELAYOUT_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <span>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include <core/flags>

#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_info.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/limits.hxx>
#include <util/bit.hxx>
#include <util/math.hxx>
#include <util/small_vector.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Kind of an order-invariant access, see @ref SwvkAccessOp
enum class SwvkAccessOpType : uint8t {
  kNone    = 0x0U,
  kOr      = 0x1U,
  kAnd     = 0x2U,
  kXor     = 0x3U,
  kAdd     = 0x4U,
  kIMin    = 0x5U,
  kIMax    = 0x6U,
  kUMin    = 0x7U,
  kUMax    = 0x8U,
  kLoad    = 0x9U,

  kStoreF  = 0xDU,
  kStoreUi = 0xEU,
  kStoreSi = 0xFU,
};

/// @brief Order-invariant atomic access operation
///
/// Information used to optimize barriers when a resource is accessed exclusively via
/// order-invariant stores. The type is in the low four bits, the stored constant above it.
struct SwvkAccessOp {
    /// Number of bits available for the constant of a store
    static constexpr uint32t kStoreValueBits = 12U;

    constexpr SwvkAccessOp() noexcept        = default;

    constexpr explicit SwvkAccessOp(SwvkAccessOpType type) noexcept
        : op(static_cast<uint16t>(type)) {}

    /// @param type One of the store types
    /// @param constant Stored value, of which the low @ref kStoreValueBits bits are kept
    constexpr SwvkAccessOp(SwvkAccessOpType type, uint16t constant) noexcept
        : op(static_cast<uint16t>(static_cast<uint32t>(type)
                                  | (uint32t{constant} << bit::kBitsPerNibble))) {}

    uint16t                      op                                                     = 0U;

    [[nodiscard]] constexpr auto operator==(const SwvkAccessOp&) const noexcept -> bool = default;

    template <dakt::integral T> [[nodiscard]] constexpr explicit operator T() const noexcept {
      return static_cast<T>(op);
    }
};

static_assert(sizeof(SwvkAccessOp) == sizeof(uint16t));

/// @brief Descriptor set indices
struct SwvkDescriptorSets {
    // For fast-linked pipelines, use the bare minimum of one set for the fragment shader and
    // one for vertex shader resources.
    static constexpr uint32t kGpIndependentSetCount    = 2U;
    static constexpr uint32t kGpIndependentFsResources = 0U;
    static constexpr uint32t kGpIndependentVsResources = 1U;

    // For merged pipelines, use one set per unique descriptor class. We can reasonably expect
    // uniform buffers to be rebound more often than views and samplers.
    static constexpr uint32t kGpSetCount               = 2U;
    static constexpr uint32t kGpViews                  = 0U;
    static constexpr uint32t kGpBuffers                = 1U;

    // For compute shaders, put everything into one set since it is very likely that all types
    // of resources get changed at once.
    static constexpr uint32t kCpResources              = 0U;
    static constexpr uint32t kCpSetCount               = 1U;

    /// Maximum number of descriptor sets per layout
    static constexpr uint32t kSetCount                 = 2U;

    /// Virtual descriptor set index, only used for mapping purposes on the descriptor heap
    /// path. Not backed by actual descriptors.
    static constexpr uint32t kVirtual                  = 15U;
};

/// @brief Descriptor class
///
/// Each class has eight bits, one per shader stage, in a dirty mask. The constants are the
/// lowest bit of a class, so that multiplying a stage mask with them gives the mask of these
/// stages in each class.
struct SwvkDescriptorClass {
    static constexpr uint32t kBuffer  = 1U << 0U;
    static constexpr uint32t kView    = 1U << 8U;
    static constexpr uint32t kSampler = 1U << 16U;
    static constexpr uint32t kVa      = 1U << 24U;

    static constexpr uint32t kAll     = kBuffer | kView | kSampler | kVa;
};

/// @brief Dirty descriptor set tracker
class SwvkDescriptorState {
    static constexpr VkShaderStageFlags kAllStageMask =
      VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT;

  public:
    constexpr void dirtyBuffers(VkShaderStageFlags stages) noexcept {
      m_dirty_mask |= computeMask(stages, SwvkDescriptorClass::kBuffer | SwvkDescriptorClass::kVa);
    }

    constexpr void dirtyViews(VkShaderStageFlags stages) noexcept {
      m_dirty_mask |= computeMask(stages, SwvkDescriptorClass::kView | SwvkDescriptorClass::kVa);
    }

    constexpr void dirtySamplers(VkShaderStageFlags stages) noexcept {
      m_dirty_mask |= computeMask(stages, SwvkDescriptorClass::kSampler);
    }

    constexpr void dirtyStages(VkShaderStageFlags stages) noexcept {
      m_dirty_mask |= computeMask(stages, SwvkDescriptorClass::kAll);
    }

    constexpr void clearStages(VkShaderStageFlags stages) noexcept {
      m_dirty_mask &= ~computeMask(stages, SwvkDescriptorClass::kAll);
    }

    [[nodiscard]] constexpr auto hasDirtyResources(VkShaderStageFlags stages) const noexcept
      -> bool {
      return testDirtyMask(computeMask(stages, SwvkDescriptorClass::kAll));
    }

    [[nodiscard]] constexpr auto hasDirtySamplers(VkShaderStageFlags stages) const noexcept
      -> bool {
      return testDirtyMask(computeMask(stages, SwvkDescriptorClass::kSampler));
    }

    [[nodiscard]] constexpr auto hasDirtyVas(VkShaderStageFlags stages) const noexcept -> bool {
      return testDirtyMask(computeMask(stages, SwvkDescriptorClass::kVa));
    }

    /// @param mask Mask computed with @ref computeMask
    /// @returns Whether any bit of the mask is dirty
    [[nodiscard]] constexpr auto testDirtyMask(uint32t mask) const noexcept -> bool {
      return (m_dirty_mask & mask) != 0U;
    }

    /// @brief Queries stages with dirty descriptors
    /// @param classes Descriptor classes to look at, from @ref SwvkDescriptorClass
    /// @returns Stages for which any of the classes is dirty
    [[nodiscard]] constexpr auto getDirtyStageMask(uint32t classes) const noexcept
      -> VkShaderStageFlags {
      VkShaderStageFlags result = 0U;

      for (const uint32t ClassShift : bit::BitMask(classes)) {
        result |= m_dirty_mask >> ClassShift;
      }

      return result & kAllStageMask;
    }

    /// @brief Computes dirty mask
    /// @param stages Shader stages
    /// @param classes Descriptor classes, from @ref SwvkDescriptorClass
    /// @returns Mask with the bits of all given stages in all given classes
    [[nodiscard]] static constexpr auto computeMask(VkShaderStageFlags stages,
                                                    uint32t classes) noexcept -> uint32t {
      return stages * classes;
    }

  private:
    uint32t m_dirty_mask = 0U;
};

/// @brief Pipeline layout type
///
/// Determines whether to use a pipeline layout with stage-separated descriptor sets, or one
/// with merged sets.
enum class SwvkPipelineLayoutType : uint8t {
  kIndependent = 0U, ///< Fragment and pre-raster shaders use separate sets
  kMerged      = 1U, ///< Fragment and pre-raster shaders use the same sets
  kBuiltIn     = 2U, ///< Built-in pipeline with special push data layout
};

/// @brief Pipeline layout flag
///
/// Defines properties of the layout.
enum class SwvkPipelineLayoutFlag : uint8t {
  kUsesSamplerHeap = 1U << 0U, ///< Requires global sampler heap
};

using SwvkPipelineLayoutFlags = dakt::Flags<SwvkPipelineLayoutFlag>;

/// @brief Descriptor flags
enum class SwvkDescriptorFlag : uint8t {
  kUniformBuffer = 1U << 0U, ///< Resource is a plain (uniform) buffer, not a view
  kMultisampled  = 1U << 1U, ///< Image resource may be multisampled
  kPushData      = 1U << 2U, ///< Resource is accessed via push data
};

using SwvkDescriptorFlags = dakt::Flags<SwvkDescriptorFlag>;

/// @brief Binding info
///
/// Stores metadata for a single binding in a given shader, or for the whole pipeline.
struct SwvkBindingInfo {
    /// Shader-defined descriptor set index
    uint32t set                     = 0U;
    /// Shader-defined binding index
    uint32t binding                 = 0U;
    /// Binding slot for the resource
    uint32t resourceIndex           = 0U;
    /// Descriptor type
    VkDescriptorType descriptorType = VK_DESCRIPTOR_TYPE_MAX_ENUM;
    /// Size of descriptor array
    uint32t descriptorCount         = 1U;
    /// Image view type
    VkImageViewType viewType        = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
    /// Access flags for the resource in the shader
    VkAccessFlags access            = 0U;
    /// Additional binding properties
    SwvkDescriptorFlags flags;
    /// Order-invariant access type, if any
    SwvkAccessOp accessOp;
    /// Byte offset of raw address or descriptor index within the shader's push data block. This
    /// will get remapped when chaining push constant blocks.
    uint32t blockOffset = 0U;
};

/// @brief Descriptor metadata
///
/// Stores all the information required to map a bound resource to an actual shader descriptor.
/// Note that this refers to one single descriptor rather than a descriptor array.
///
/// The shader cache stores objects of this class as raw bytes.
class SwvkShaderDescriptor {

  public:
    constexpr SwvkShaderDescriptor() noexcept = default;

    /// @brief Packs binding info. Every member is cut to the size it is stored with.
    constexpr SwvkShaderDescriptor(const SwvkBindingInfo& binding,
                                   VkShaderStageFlags     stages) noexcept
        : m_type(static_cast<uint8t>(binding.descriptorType))
        , m_stages(static_cast<uint8t>(stages))
        , m_index(static_cast<uint16t>(binding.resourceIndex))
        , m_view_type(static_cast<int8t>(binding.viewType))
        , m_access(static_cast<uint8t>(binding.access))
        , m_access_op(binding.accessOp)
        , m_flags(binding.flags)
        , m_set(static_cast<uint8t>(binding.set))
        , m_binding(static_cast<uint16t>(binding.binding))
        , m_array_size(static_cast<uint8t>(binding.descriptorCount))
        , m_block_offset(static_cast<uint16t>(binding.blockOffset)) {}

    /// @brief Queries descriptor type
    /// @returns Descriptor type
    [[nodiscard]] constexpr auto getDescriptorType() const noexcept -> VkDescriptorType {
      return static_cast<VkDescriptorType>(m_type);
    }

    /// @brief Queries descriptor count in array
    /// @returns Number of descriptors in descriptor array
    [[nodiscard]] constexpr auto getDescriptorCount() const noexcept -> uint32t {
      return m_array_size;
    }

    /// @brief Queries shader stage mask
    /// @returns Shader stage mask
    [[nodiscard]] constexpr auto getStageMask() const noexcept -> VkShaderStageFlags {
      return m_stages;
    }

    /// @brief Queries resource index
    /// @returns Resource index
    [[nodiscard]] constexpr auto getResourceIndex() const noexcept -> uint32t { return m_index; }

    /// @brief Queries view type
    /// @returns View type, or @c VK_IMAGE_VIEW_TYPE_MAX_ENUM if the resource is not an image
    [[nodiscard]] constexpr auto getViewType() const noexcept -> VkImageViewType {
      return m_view_type < 0 ? VK_IMAGE_VIEW_TYPE_MAX_ENUM
                             : static_cast<VkImageViewType>(m_view_type);
    }

    /// @brief Checks whether a multisampled view is required
    /// @returns @c true if a multisampled view is needed
    [[nodiscard]] constexpr auto isMultisampled() const noexcept -> bool {
      return m_flags.test(SwvkDescriptorFlag::kMultisampled);
    }

    /// @brief Checks whether the resource is a raw buffer
    ///
    /// Changes whether the resource is sourced as a raw buffer or from a buffer view object.
    /// Relevant for storage buffer descriptors that are used as a uniform buffer.
    /// @returns @c true for raw buffer descriptors
    [[nodiscard]] constexpr auto isUniformBuffer() const noexcept -> bool {
      return m_flags.test(SwvkDescriptorFlag::kUniformBuffer);
    }

    /// @brief Checks whether the resource uses a descriptor
    ///
    /// Resources may either be accessed through a descriptor stored in the descriptor set, or
    /// through the raw GPU address or a descriptor index that is passed in as a push constant.
    /// @returns @c true for any descriptor-backed resource
    [[nodiscard]] constexpr auto usesDescriptor() const noexcept -> bool {
      return !m_flags.test(SwvkDescriptorFlag::kPushData);
    }

    /// @brief Queries shader access types
    /// @returns Access types
    [[nodiscard]] constexpr auto getAccess() const noexcept -> VkAccessFlags { return m_access; }

    /// @brief Queries access op
    /// @returns Access op
    [[nodiscard]] constexpr auto getAccessOp() const noexcept -> SwvkAccessOp {
      return m_access_op;
    }

    /// @brief Queries descriptor set index
    /// @returns Descriptor set index
    [[nodiscard]] constexpr auto getSet() const noexcept -> uint32t { return m_set; }

    /// @brief Queries descriptor binding index
    /// @returns Descriptor binding index
    [[nodiscard]] constexpr auto getBinding() const noexcept -> uint32t { return m_binding; }

    /// @brief Queries offset in push data block
    ///
    /// For GPU addresses, the size of each element will be 8 bytes. For descriptor-backed
    /// resources, this carries no meaning.
    /// @returns Byte offset into push data block
    [[nodiscard]] constexpr auto getBlockOffset() const noexcept -> uint32t {
      return m_block_offset;
    }

    /// @brief Queries descriptor index in array
    /// @returns Index into descriptor array
    [[nodiscard]] constexpr auto getArrayIndex() const noexcept -> uint32t { return m_array_index; }

    /// @brief Retrieves info for a specific array element
    /// @param index Array index to extract
    /// @returns Descriptor info with adjusted index
    [[nodiscard]] constexpr auto getArrayElement(uint32t index) const noexcept
      -> SwvkShaderDescriptor {
      const uint32t        Relative = index - m_array_index;

      SwvkShaderDescriptor result   = *this;
      result.m_index                = static_cast<uint16t>(m_index + Relative);
      result.m_array_index          = static_cast<uint8t>(Relative);
      result.m_array_size           = 1U;
      result.m_block_offset =
        static_cast<uint16t>(m_block_offset + (getBlockEntrySize() * Relative));
      return result;
    }

    /// @brief Changes set and binding indices
    /// @param set New set index
    /// @param binding New binding index
    /// @returns Adjusted descriptor info
    [[nodiscard]] constexpr auto remapBinding(uint32t set, uint32t binding) const noexcept
      -> SwvkShaderDescriptor {
      SwvkShaderDescriptor result = *this;
      result.m_set                = static_cast<uint8t>(set);
      result.m_binding            = static_cast<uint16t>(binding);
      return result;
    }

    /// @brief Changes block offset
    ///
    /// Used when remapping push data to its final memory layout.
    /// @param offset New absolute block offset
    constexpr void setBlockOffset(uint32t offset) noexcept {
      m_block_offset = static_cast<uint16t>(offset);
    }

    /// @brief Queries resource info size within the push data block
    ///
    /// Only returns info for a single element. To get the full data size, multiply with the
    /// descriptor count of the binding. The returned size depends on the descriptor type.
    /// @returns Element size in push data block
    [[nodiscard]] constexpr auto getBlockEntrySize() const noexcept -> uint32t {
      switch (getDescriptorType()) {
        case VK_DESCRIPTOR_TYPE_SAMPLER       : return sizeof(uint16t);

        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: return sizeof(VkDeviceAddress);

        default                               : return 0U;
      }
    }

    /// @brief Checks whether a binding is ordered before another
    ///
    /// Bindings are ordered by stage, descriptor type and array properties in various places in
    /// order to keep the number of unique descriptor set and pipeline layouts low.
    /// @param descriptor Binding to compare against
    /// @returns @c true if this binding is ordered before the other
    [[nodiscard]] constexpr auto lt(const SwvkShaderDescriptor& descriptor) const noexcept -> bool {
      return encodeNumeric() < descriptor.encodeNumeric();
    }

  private:
    uint8t              m_type      = 0U;
    uint8t              m_stages    = 0U;
    uint16t             m_index     = 0U;
    int8t               m_view_type = 0;
    uint8t              m_access    = 0U;
    SwvkAccessOp        m_access_op;
    SwvkDescriptorFlags m_flags;
    uint8t              m_set          = 0U;
    uint16t             m_binding      = 0U;
    uint8t              m_array_index  = 0U;
    uint8t              m_array_size   = 0U;
    uint16t             m_block_offset = 0U;

    /// @returns Sort key
    [[nodiscard]] constexpr auto encodeNumeric() const noexcept -> uint64t {
      constexpr uint32t kBindingShift = 16U;
      constexpr uint32t kSetShift     = 32U;
      constexpr uint32t kTypeShift    = 40U;
      constexpr uint32t kStagesShift  = 48U;

      // The first sum can carry into the bits of the binding
      return (uint64t{m_array_index} + uint64t{m_block_offset})
             | (uint64t{m_binding} << kBindingShift)
             | (uint64t{m_set} << kSetShift)
             | (uint64t{m_type} << kTypeShift)
             | (uint64t{m_stages} << kStagesShift);
    }
};

static_assert(sizeof(SwvkShaderDescriptor)
                == 2U
                * sizeof(uint64t)
                && dakt::is_trivially_copyable_v<SwvkShaderDescriptor>,
              "the shader cache stores descriptors as bytes");

/// @brief Push data block
///
/// Maps to a shader-defined push constant range, which may contain user-provided data or raw
/// shader bindings.
///
/// For graphics pipelines, there are two types of push data blocks: Global data, which is
/// available to all stages in the pipeline, and per-stage data.
///
/// The shader cache stores objects of this class as raw bytes.
class SwvkPushDataBlock {

  public:
    /// One shared block and one per shader stage
    static constexpr uint32t kMaxBlockCount = 6U;

    constexpr SwvkPushDataBlock() noexcept  = default;

    constexpr SwvkPushDataBlock(VkShaderStageFlags stages,
                                uint32t            offset,
                                uint32t            size,
                                uint32t            alignment,
                                uint64t            resourceMask) noexcept
        : m_stage_mask(static_cast<uint16t>(stages))
        , m_alignment(static_cast<uint16t>(alignment))
        , m_offset(static_cast<uint16t>(offset))
        , m_size(static_cast<uint16t>(size))
        , m_resource_mask(resourceMask) {}

    constexpr SwvkPushDataBlock(uint32t offset,
                                uint32t size,
                                uint32t alignment,
                                uint64t resourceMask) noexcept
        : SwvkPushDataBlock(0U, offset, size, alignment, resourceMask) {}

    /// @brief Queries stage mask
    /// @returns Stage mask
    [[nodiscard]] constexpr auto getStageMask() const noexcept -> VkShaderStageFlags {
      return m_stage_mask;
    }

    /// @brief Checks whether the block is shared
    ///
    /// Any push constant block with more than one stage flag is considered shared.
    /// @returns @c true if the block is shared
    [[nodiscard]] constexpr auto isShared() const noexcept -> bool {
      return hasMultipleStages(m_stage_mask);
    }

    /// @brief Checks whether the block is empty
    /// @returns @c true for an empty block
    [[nodiscard]] constexpr auto isEmpty() const noexcept -> bool { return m_size == 0U; }

    /// @brief Queries block size
    /// @returns Data block size
    [[nodiscard]] constexpr auto getSize() const noexcept -> uint32t { return m_size; }

    /// @brief Queries required block alignment
    ///
    /// Will be at least 4 bytes, but may be higher if the block stores 64-bit data types.
    /// @returns Required data alignment
    [[nodiscard]] constexpr auto getAlignment() const noexcept -> uint32t { return m_alignment; }

    /// @brief Push data offset
    ///
    /// Depending on the context, this either contains the shader-defined push constant offset,
    /// or the real offset as defined in the final push constant layout.
    ///
    /// When remapping, the offsets of all push constant block members within this range will be
    /// changed. The shared push constant block will always be mapped to offset 0.
    /// @returns Push data offset
    [[nodiscard]] constexpr auto getOffset() const noexcept -> uint32t { return m_offset; }

    /// @brief Queries mask of dwords used for resource data
    ///
    /// The dword corresponding to each set bit in the mask will not be taken from user data, but
    /// will instead contain a resource index or address. Bit 0 corresponds to the first dword in
    /// the block.
    /// @returns Resource mask
    [[nodiscard]] constexpr auto getResourceDwordMask() const noexcept -> uint64t {
      return m_resource_mask;
    }

    /// @brief Merges block with another
    ///
    /// Useful when dealing with shared push constant block definitions coming in from multiple
    /// shaders. If neither block is empty, then the offsets of both blocks must be identical;
    /// different shaders using this block must agree on its layout.
    /// @param other The block to merge with
    constexpr void merge(const SwvkPushDataBlock& other) noexcept {
      const uint32t OldOffset   = m_offset;
      const uint32t NewOffset   = other.m_offset;

      const uint32t Offset      = m_size != 0U ? dakt::min(NewOffset, OldOffset) : NewOffset;
      const uint32t End         = dakt::max(OldOffset + m_size, NewOffset + other.m_size);

      m_stage_mask              = static_cast<uint16t>(m_stage_mask | other.m_stage_mask);
      m_alignment               = dakt::max(m_alignment, other.m_alignment);
      m_offset                  = static_cast<uint16t>(Offset);
      m_size                    = static_cast<uint16t>(align(End - Offset, uint32t{m_alignment}));

      // Preserve correct bit location of resource masks
      m_resource_mask         <<= OldOffset / kDwordSize;
      m_resource_mask          |= other.m_resource_mask << (NewOffset / kDwordSize);
      m_resource_mask         >>= Offset / kDwordSize;
    }

    /// @brief Shifts block to a certain offset
    ///
    /// Useful when remapping push constant ranges.
    /// @param newOffset New block offset
    /// @param newSize New block size
    constexpr void rebase(uint32t newOffset, uint32t newSize) noexcept {
      m_offset = static_cast<uint16t>(newOffset);
      m_size   = static_cast<uint16t>(newSize);
    }

    /// @brief Makes block absolute
    ///
    /// Changes the block to have an offset of 0 while keeping all data in its place. The
    /// resulting block may thus be larger than the original.
    ///
    /// As upstream, this shifts the resource mask by the offset in bytes although the mask has
    /// one bit per dword, so the offset must be less than 64. Nothing calls it.
    constexpr void makeAbsolute() noexcept {
      m_resource_mask <<= m_offset;
      m_size            = static_cast<uint16t>(m_size + m_offset);
      m_offset          = 0U;
    }

    /// @brief Checks for equality
    /// @param other Block to compare to
    /// @returns @c true if the two blocks are identical
    [[nodiscard]] constexpr auto eq(const SwvkPushDataBlock& other) const noexcept -> bool {
      return m_stage_mask
             == other.m_stage_mask
             && m_alignment
             == other.m_alignment
             && m_offset
             == other.m_offset
             && m_size
             == other.m_size
             && m_resource_mask
             == other.m_resource_mask;
    }

    /// @brief Computes hash
    /// @returns Hash value
    [[nodiscard]] constexpr auto hash() const noexcept -> usize {
      SwvkHashState state;
      state.add(m_stage_mask);
      state.add(m_alignment);
      state.add(m_offset);
      state.add(m_size);
      state.add(m_resource_mask);
      return state.value();
    }

    /// @brief Computes push data index for given stage mask
    ///
    /// If this is a shared or compute block, the index will always be 0, otherwise it depends on
    /// the exact stage.
    /// @param stageMask Stage mask
    /// @returns Push data block index
    [[nodiscard]] static constexpr auto computeIndex(VkShaderStageFlags stageMask) noexcept
      -> uint32t {
      if ((stageMask & VK_SHADER_STAGE_ALL_GRAPHICS) == 0U || hasMultipleStages(stageMask)) {
        return 0U;
      }

      // One above the index of the only bit
      return static_cast<uint32t>(dakt::bit_width(stageMask));
    }

    /// @brief Computes push data block offset for a given block index
    /// @param index Block index, see @ref computeIndex
    /// @returns Absolute offset of push data block in global push data
    [[nodiscard]] static constexpr auto computeBlockOffsetForIndex(uint32t index) noexcept
      -> uint32t {
      return index != 0U ? static_cast<uint32t>(kMaxSharedPushDataSize
                                                + (kMaxPerStagePushDataSize * (index - 1U)))
                         : 0U;
    }

    /// @brief Computes push data block offset for a given stage
    /// @param stageMask Shader stage mask
    /// @returns Push data offset for given stage
    [[nodiscard]] static constexpr auto
    computeBlockOffsetForStage(VkShaderStageFlags stageMask) noexcept -> uint32t {
      return computeBlockOffsetForIndex(computeIndex(stageMask));
    }

    /// @brief Computes maximum push data size for given shader stage
    ///
    /// For graphics pipelines, fragment shaders will be able to use all data from the block
    /// offset to the reserved block. This is useful because fragment shaders will often have a
    /// lot of sampler indices.
    /// @param stageMask Shader stage mask
    /// @returns Push data size that the given stage can use
    [[nodiscard]] static constexpr auto
    computeBlockSizeForStage(VkShaderStageFlags stageMask) noexcept -> uint32t {
      constexpr auto kAvailable =
        static_cast<uint32t>(kMaxTotalPushDataSize - kMaxReservedPushDataSize);

      if ((stageMask & VK_SHADER_STAGE_COMPUTE_BIT) != 0U) {
        return kAvailable;
      }

      if (hasMultipleStages(stageMask)) {
        return kMaxSharedPushDataSize;
      }

      if (stageMask == VK_SHADER_STAGE_FRAGMENT_BIT) {
        return kAvailable - computeBlockOffsetForStage(VK_SHADER_STAGE_FRAGMENT_BIT);
      }

      return kMaxPerStagePushDataSize;
    }

  private:
    /// Push data is laid out and copied in units of this size
    static constexpr uint32t            kDwordSize      = sizeof(uint32t);

    uint16t                             m_stage_mask    = 0U;
    uint16t                             m_alignment     = 0U;
    uint16t                             m_offset        = 0U;
    uint16t                             m_size          = 0U;
    uint64t                             m_resource_mask = 0U;

    [[nodiscard]] static constexpr auto hasMultipleStages(VkShaderStageFlags stageMask) noexcept
      -> bool {
      return (stageMask & (stageMask - 1U)) != 0U;
    }
};

static_assert(sizeof(SwvkPushDataBlock)
                == 2U
                * sizeof(uint64t)
                && dakt::has_unique_object_representations_v<SwvkPushDataBlock>
                && dakt::is_trivially_copyable_v<SwvkPushDataBlock>,
              "the shader cache stores push data blocks as bytes");

/// @brief Descriptor set binding info
///
/// Stores unique info for a single binding. The binding index is implied by its position in the
/// binding list.
class SwvkDescriptorSetLayoutBinding {

  public:
    constexpr SwvkDescriptorSetLayoutBinding() noexcept = default;

    constexpr SwvkDescriptorSetLayoutBinding(VkDescriptorType   type,
                                             uint32t            count,
                                             VkShaderStageFlags stages) noexcept
        : m_type(static_cast<uint8t>(type))
        , m_stages(static_cast<uint8t>(stages))
        , m_count(static_cast<uint16t>(count)) {}

    constexpr explicit SwvkDescriptorSetLayoutBinding(
      const SwvkShaderDescriptor& descriptor) noexcept
        : SwvkDescriptorSetLayoutBinding(descriptor.getDescriptorType(),
                                         descriptor.getDescriptorCount(),
                                         descriptor.getStageMask()) {}

    /// @brief Queries descriptor type
    /// @returns Vulkan descriptor type
    [[nodiscard]] constexpr auto getDescriptorType() const noexcept -> VkDescriptorType {
      return static_cast<VkDescriptorType>(m_type);
    }

    /// @brief Queries descriptor count
    /// @returns Size of descriptor array
    [[nodiscard]] constexpr auto getDescriptorCount() const noexcept -> uint32t { return m_count; }

    /// @brief Queries stage mask
    /// @returns Pipeline stages that can access the descriptor
    [[nodiscard]] constexpr auto getStageMask() const noexcept -> VkShaderStageFlags {
      return m_stages;
    }

    /// @brief Checks equality
    /// @param other Other binding to check
    /// @returns @c true if the two bindings match
    [[nodiscard]] constexpr auto eq(const SwvkDescriptorSetLayoutBinding& other) const noexcept
      -> bool {
      return m_type == other.m_type && m_stages == other.m_stages && m_count == other.m_count;
    }

    /// @brief Computes hash
    /// @returns Binding hash
    [[nodiscard]] constexpr auto hash() const noexcept -> usize {
      return usize{m_type}
             | (usize{m_stages} << bit::kBitsPerByte)
             | (usize{m_count} << bit::kBitsPerWord);
    }

  private:
    uint8t  m_type   = 0U;
    uint8t  m_stages = 0U;
    uint16t m_count  = 0U;
};

/// @brief Descriptor set layout key
///
/// Stores relevant information to look up unique descriptor set layouts.
class SwvkDescriptorSetLayoutKey {

  public:
    /// @brief Retrieves binding count
    /// @returns Binding count
    [[nodiscard]] auto getBindingCount() const noexcept -> uint32t {
      return static_cast<uint32t>(m_bindings.size());
    }

    /// @brief Retrieves binding info
    /// @param index Binding index
    /// @returns Binding info
    [[nodiscard]] auto getBinding(uint32t index) const noexcept -> SwvkDescriptorSetLayoutBinding {
      return m_bindings[index];
    }

    /// @brief Adds a binding to the key
    ///
    /// Useful to construct set layouts on the fly.
    /// @param binding Binding info
    /// @returns Binding index
    auto add(SwvkDescriptorSetLayoutBinding binding) -> uint32t;

    /// @brief Checks for equality
    /// @param other Binding layout to compare to
    /// @returns @c true if both binding layouts are equal
    [[nodiscard]] auto eq(const SwvkDescriptorSetLayoutKey& other) const noexcept -> bool;

    /// @brief Hashes binding layout
    /// @returns Binding layout hash
    [[nodiscard]] auto hash() const noexcept -> usize;

  private:
    /// Number of bindings stored without a heap allocation
    static constexpr usize                                         kEmbeddedBindings = 32U;

    SmallVector<SwvkDescriptorSetLayoutBinding, kEmbeddedBindings> m_bindings;
};

/// @brief Descriptor set layout
///
/// Manages a Vulkan descriptor set layout object for a given binding list.
class SwvkDescriptorSetLayout {

  public:
    /// @throws SwvkError if a Vulkan object cannot be created
    SwvkDescriptorSetLayout(SwvkDevice* device, const SwvkDescriptorSetLayoutKey& key);

    ~SwvkDescriptorSetLayout();

    SwvkDescriptorSetLayout(const SwvkDescriptorSetLayout&)                    = delete;
    SwvkDescriptorSetLayout(SwvkDescriptorSetLayout&&)                         = delete;
    auto operator=(const SwvkDescriptorSetLayout&) -> SwvkDescriptorSetLayout& = delete;
    auto operator=(SwvkDescriptorSetLayout&&) -> SwvkDescriptorSetLayout&      = delete;

    /// @brief Checks whether the set layout is empty
    ///
    /// Empty set layouts are sometimes needed to create valid pipeline layouts for pipeline
    /// libraries.
    /// @returns @c true if the set layout contains no descriptors
    [[nodiscard]] auto isEmpty() const noexcept -> bool { return m_binding_count == 0U; }

    /// @brief Queries number of bindings in set
    /// @returns Number of bindings
    [[nodiscard]] auto getBindingCount() const noexcept -> uint32t { return m_binding_count; }

    /// @brief Queries descriptor set layout
    /// @returns Descriptor set layout
    [[nodiscard]] auto getSetLayout() const noexcept -> VkDescriptorSetLayout {
      return m_legacy.layout;
    }

    /// @brief Queries descriptor template
    /// @returns Descriptor update template
    [[nodiscard]] auto getSetUpdateTemplate() const noexcept -> VkDescriptorUpdateTemplate {
      return m_legacy.updateTemplate;
    }

    /// @brief Queries allocation size for the set
    /// @returns Space required in descriptor heap
    [[nodiscard]] auto getMemorySize() const noexcept -> VkDeviceSize { return m_heap.memorySize; }

    /// @brief Queries binding type and offset in the set
    ///
    /// Can only be used when not using the legacy binding model.
    /// @param binding Binding index
    /// @returns Binding layout info, or default info if there is no such binding
    [[nodiscard]] auto getBindingInfo(uint32t binding) const noexcept -> SwvkDescriptorUpdateInfo {
      return binding < m_heap.bindingLayouts.size() ? m_heap.bindingLayouts[binding]
                                                    : SwvkDescriptorUpdateInfo();
    }

    /// @brief Updates descriptor memory
    ///
    /// Uses the pre-computed update list to write descriptors.
    /// @param dst Descriptor memory, at least @ref getMemorySize bytes
    /// @param descriptors Source descriptor list, one entry per descriptor in the set
    void update(dakt::span<dakt::byte>                  dst,
                dakt::span<const SwvkDescriptor* const> descriptors) const {
      m_heap.update.update(dst, descriptors);
    }

  private:
    /// Number of binding layouts stored without a heap allocation
    static constexpr usize kEmbeddedBindings = 32U;

    /// Objects used with the legacy binding model and, for the layout, descriptor buffers
    struct LegacyObjects {
        VkDescriptorSetLayout      layout         = VK_NULL_HANDLE;
        VkDescriptorUpdateTemplate updateTemplate = VK_NULL_HANDLE;
    };

    /// Memory layout, used with descriptor heaps and descriptor buffers
    struct HeapLayout {
        VkDeviceSize                                             memorySize = 0U;
        SwvkDescriptorUpdateList                                 update;

        SmallVector<SwvkDescriptorUpdateInfo, kEmbeddedBindings> bindingLayouts;
    };

    SwvkDevice*   m_device        = nullptr;
    uint32t       m_binding_count = 0U;

    LegacyObjects m_legacy;
    HeapLayout    m_heap;

    void          initSetLayout(const SwvkDescriptorSetLayoutKey& key);

    void          initDescriptorBufferUpdate(const SwvkDescriptorSetLayoutKey& key);

    void          initDescriptorHeapLayout(const SwvkDescriptorSetLayoutKey& key);
};

/// @brief Binding to push address mapping
///
/// Can be used as a descriptor heap fast path for certain resources.
struct SwvkPipelineLayoutVaBinding {
    uint16t                      binding  = 0U;
    uint16t                      vaOffset = 0U;

    [[nodiscard]] constexpr auto eq(const SwvkPipelineLayoutVaBinding& other) const noexcept
      -> bool {
      return binding == other.binding && vaOffset == other.vaOffset;
    }

    [[nodiscard]] constexpr auto hash() const noexcept -> usize {
      return usize{binding} | (usize{vaOffset} << bit::kBitsPerWord);
    }
};

/// @brief Pipeline layout key
///
/// Used to look up pipeline layout objects. Stores a reference to the descriptor sets used in
/// this layout, as well as push constant info. Uses the fact that descriptor set layout objects
/// are persistent and unique, and thus pipeline layouts using different set layouts are unique
/// as well.
class SwvkPipelineLayoutKey {
    static constexpr usize kMaxVaBindings = kMaxTotalPushDataSize / sizeof(VkDeviceAddress);

  public:
    static constexpr uint32t kMaxSets          = SwvkDescriptorSets::kSetCount;

    constexpr SwvkPipelineLayoutKey() noexcept = default;

    constexpr SwvkPipelineLayoutKey(SwvkPipelineLayoutType  type,
                                    SwvkPipelineLayoutFlags flags) noexcept
        : m_type(type)
        , m_flags(flags) {}

    /// @param type Layout type
    /// @param flags Layout flags
    /// @param stageMask Shader stages covered by the layout
    /// @param pushDataBlocks Push data blocks, see @ref addPushData
    /// @param setLayouts Descriptor set layouts, see @ref setDescriptorSetLayouts
    /// @param vaBindings Bindings passed as an address, see @ref addVaBinding
    constexpr SwvkPipelineLayoutKey(SwvkPipelineLayoutType                           type,
                                    SwvkPipelineLayoutFlags                          flags,
                                    VkShaderStageFlags                               stageMask,
                                    dakt::span<const SwvkPushDataBlock>              pushDataBlocks,
                                    dakt::span<const SwvkDescriptorSetLayout* const> setLayouts,
                                    dakt::span<const SwvkShaderDescriptor>           vaBindings)
        : m_type(type)
        , m_flags(flags)
        , m_stages(static_cast<uint8t>(stageMask)) {
      for (const SwvkPushDataBlock& block : pushDataBlocks) {
        addPushData(block);
      }

      for (const SwvkShaderDescriptor& binding : vaBindings) {
        addVaBinding(binding);
      }

      setDescriptorSetLayouts(setLayouts);
    }

    /// @brief Queries layout type
    /// @returns Layout type
    [[nodiscard]] constexpr auto getType() const noexcept -> SwvkPipelineLayoutType {
      return m_type;
    }

    /// @brief Queries layout flags
    /// @returns Layout flags
    [[nodiscard]] constexpr auto getFlags() const noexcept -> SwvkPipelineLayoutFlags {
      return m_flags;
    }

    /// @brief Adds a set of shader stages
    /// @param stageMask Shader stages to add
    constexpr void addStages(VkShaderStageFlags stageMask) noexcept {
      m_stages = static_cast<uint8t>(m_stages | stageMask);
    }

    /// @brief Adds a push data block
    ///
    /// If a shared block is added and another shared push constant block already exists, they
    /// will be merged.
    /// @param block Push data block to add
    constexpr void addPushData(const SwvkPushDataBlock& block) noexcept {
      const uint32t Index = SwvkPushDataBlock::computeIndex(block.getStageMask());

      if (!block.isEmpty()) {
        m_push_mask = static_cast<uint8t>(m_push_mask | (1U << Index));
        m_push_data[Index].merge(block);
      }
    }

    /// @brief Adds a VA binding
    ///
    /// The binding must use the virtual set index.
    /// @param binding Binding to add
    /// @throws std::out_of_range if there are more bindings than push data has room for
    constexpr void addVaBinding(const SwvkShaderDescriptor& binding) {
      m_va_bindings.at(m_va_count) = {
       .binding  = static_cast<uint16t>(binding.getBinding()),
       .vaOffset = static_cast<uint16t>(binding.getBlockOffset()),
      };
      m_va_count += 1U;
    }

    /// @brief Sets flags
    /// @param flags Flags to set
    constexpr void setFlags(SwvkPipelineLayoutFlags flags) noexcept { m_flags.set(flags); }

    /// @brief Queries push data block mask
    /// @returns Mask of active push data blocks
    [[nodiscard]] constexpr auto getPushDataMask() const noexcept -> uint32t { return m_push_mask; }

    /// @brief Queries push data block info
    /// @param index Block index
    /// @returns Push data block info
    [[nodiscard]] constexpr auto getPushDataBlock(uint32t index) const noexcept
      -> SwvkPushDataBlock {
      return m_push_data[index];
    }

    /// @brief Sets descriptor set layouts
    ///
    /// This always assigns all sets in one go. Sets may be null when creating pipeline layouts
    /// for pipeline libraries. It is valid to create pipeline layouts with no descriptor sets.
    /// @param setLayouts Descriptor set layout objects, at most @ref kMaxSets
    constexpr void
    setDescriptorSetLayouts(dakt::span<const SwvkDescriptorSetLayout* const> setLayouts) noexcept {
      m_set_count = static_cast<uint8t>(setLayouts.size());

      for (usize i = 0U; i < m_sets.size(); i++) {
        m_sets[i] = i < setLayouts.size() ? setLayouts[i] : nullptr;
      }
    }

    /// @brief Queries shader stage mask
    /// @returns All stages covered by this layout
    [[nodiscard]] constexpr auto getStageMask() const noexcept -> VkShaderStageFlags {
      return m_stages;
    }

    /// @brief Queries descriptor set count
    /// @returns Number of descriptor sets
    [[nodiscard]] constexpr auto getDescriptorSetCount() const noexcept -> uint32t {
      return m_set_count;
    }

    /// @brief Computes set mask
    ///
    /// Sets a bit for each included set that is not null.
    /// @returns Descriptor set mask
    [[nodiscard]] constexpr auto computeDescriptorSetMask() const noexcept -> uint32t {
      uint32t mask = 0U;

      for (uint32t i = 0U; i < kMaxSets; i++) {
        mask |= (m_sets[i] != nullptr ? 1U : 0U) << i;
      }

      return mask;
    }

    /// @brief Queries descriptor set layout
    /// @param setIndex Descriptor set index
    /// @returns Descriptor set layout object, may be null
    [[nodiscard]] constexpr auto getDescriptorSetLayout(uint32t setIndex) const noexcept
      -> const SwvkDescriptorSetLayout* {
      return m_sets[setIndex];
    }

    /// @brief Queries VA binding mapping count
    /// @returns Number of VA binding mappings
    [[nodiscard]] constexpr auto getVaBindingCount() const noexcept -> uint32t {
      return m_va_count;
    }

    /// @brief Queries VA binding info
    /// @param index VA binding index
    /// @returns Mapping info for the given binding
    [[nodiscard]] constexpr auto getVaBinding(uint32t index) const noexcept
      -> SwvkPipelineLayoutVaBinding {
      return m_va_bindings[index];
    }

    /// @brief Checks for equality
    /// @param other Pipeline layout key to compare to
    /// @returns @c true if both layout keys are equal
    [[nodiscard]] constexpr auto eq(const SwvkPipelineLayoutKey& other) const noexcept -> bool {
      bool equal = m_type
                   == other.m_type
                   && m_flags
                   == other.m_flags
                   && m_stages
                   == other.m_stages
                   && m_push_mask
                   == other.m_push_mask
                   && m_set_count
                   == other.m_set_count
                   && m_va_count
                   == other.m_va_count;

      for (const uint32t Index : bit::BitMask(uint32t{m_push_mask})) {
        equal = equal && m_push_data[Index].eq(other.m_push_data[Index]);
      }

      for (uint32t i = 0U; i < m_set_count && equal; i++) {
        equal = m_sets[i] == other.m_sets[i];
      }

      for (uint32t i = 0U; i < m_va_count && equal; i++) {
        equal = m_va_bindings[i].eq(other.m_va_bindings[i]);
      }

      return equal;
    }

    /// @brief Computes hash
    ///
    /// Depends on the addresses of the set layouts, so it is only valid within one process.
    /// @returns Hash
    [[nodiscard]] auto hash() const noexcept -> usize {
      SwvkHashState state;
      state.add(static_cast<usize>(m_type));
      state.add(m_flags.raw());
      state.add(m_stages);
      state.add(m_push_mask);
      state.add(m_set_count);
      state.add(m_va_count);

      for (const uint32t Index : bit::BitMask(uint32t{m_push_mask})) {
        state.add(m_push_data[Index].hash());
      }

      for (uint32t i = 0U; i < m_set_count; i++) {
        state.add(dakt::bit_cast<uintptrt>(m_sets[i]));
      }

      for (uint32t i = 0U; i < m_va_count; i++) {
        state.add(m_va_bindings[i].hash());
      }

      return state.value();
    }

  private:
    SwvkPipelineLayoutType  m_type = SwvkPipelineLayoutType::kIndependent;
    SwvkPipelineLayoutFlags m_flags;
    uint8t                  m_stages                                                = 0U;
    uint8t                  m_push_mask                                             = 0U;
    uint8t                  m_set_count                                             = 0U;
    uint8t                  m_va_count                                              = 0U;

    dakt::array<SwvkPushDataBlock, SwvkPushDataBlock::kMaxBlockCount> m_push_data   = {};
    dakt::array<SwvkPipelineLayoutVaBinding, kMaxVaBindings>          m_va_bindings = {};

    dakt::array<const SwvkDescriptorSetLayout*, kMaxSets>             m_sets        = {};
};

/// @brief Objects of the device that pipeline layouts refer to
///
/// Members that the binding model in use does not need can be left at their defaults.
struct SwvkPipelineLayoutGlobals {
    /// Set layout of the global sampler set. Not used with descriptor heaps.
    VkDescriptorSetLayout samplerSetLayout  = VK_NULL_HANDLE;
    /// Set layout of the specialization data buffer. Not used with descriptor heaps.
    VkDescriptorSetLayout specDataSetLayout = VK_NULL_HANDLE;
    /// Offset of the first sampler in the sampler heap. Only used with descriptor heaps.
    VkDeviceSize samplerHeapReservedSize    = 0U;
};

/// @brief Pipeline layout
///
/// Manages Vulkan pipeline layout objects for use with pipeline libraries as well as full
/// pipelines where appropriate.
class SwvkPipelineLayout {

  public:
    /// @param device The device
    /// @param key Properties of the layout
    /// @param globals Device-wide objects, only used during construction
    /// @throws SwvkError if the Vulkan object cannot be created
    SwvkPipelineLayout(SwvkDevice*                      device,
                       const SwvkPipelineLayoutKey&     key,
                       const SwvkPipelineLayoutGlobals& globals);

    ~SwvkPipelineLayout();

    SwvkPipelineLayout(const SwvkPipelineLayout&)                    = delete;
    SwvkPipelineLayout(SwvkPipelineLayout&&)                         = delete;
    auto operator=(const SwvkPipelineLayout&) -> SwvkPipelineLayout& = delete;
    auto operator=(SwvkPipelineLayout&&) -> SwvkPipelineLayout&      = delete;

    /// @brief Queries pipeline bind point
    /// @returns Pipeline bind point
    [[nodiscard]] auto getBindPoint() const noexcept -> VkPipelineBindPoint { return m_bind_point; }

    /// @brief Queries shader stage mask that use resources
    /// @returns Shader stage mask
    [[nodiscard]] auto getShaderStageMask() const noexcept -> VkShaderStageFlags {
      return m_stage_mask;
    }

    /// @brief Queries Vulkan pipeline layout
    /// @returns Pipeline layout handle, or @c VK_NULL_HANDLE when descriptor heaps are used
    [[nodiscard]] auto getPipelineLayout() const noexcept -> VkPipelineLayout { return m_layout; }

    /// @brief Checks whether the pipeline layout uses the sampler heap
    ///
    /// Affects the pipeline layout as well as resource binding.
    /// @returns @c true if the sampler heap is used
    [[nodiscard]] auto usesSamplerHeap() const noexcept -> bool {
      return m_flags.test(SwvkPipelineLayoutFlag::kUsesSamplerHeap);
    }

    /// @brief Queries specific descriptor set layout
    /// @param set Set index
    /// @returns Set layout, may be null
    [[nodiscard]] auto getDescriptorSetLayout(uint32t set) const noexcept
      -> const SwvkDescriptorSetLayout* {
      return m_set_layouts[set];
    }

    /// @brief Queries descriptor offset scale
    /// @returns The number of bits by which offsets must be shifted prior to passing them in as
    ///          push data for heaps. With descriptor buffers, this will always be 0.
    [[nodiscard]] auto getDescriptorOffsetShift() const noexcept -> uint32t {
      return m_heap.offsetShift;
    }

    /// @brief Queries total descriptor memory size
    ///
    /// Use this to determine whether to allocate a new descriptor range from the resource heap.
    /// @returns The memory required for all descriptor sets
    [[nodiscard]] auto getDescriptorMemorySize() const noexcept -> VkDeviceSize {
      return m_heap.setMemorySize;
    }

    /// @brief Queries size of specialization constant fallback data
    ///
    /// Only relevant for layouts used with fast-linked pipelines.
    /// @returns Size of specialization constant data block, in bytes
    [[nodiscard]] auto getSpecDataMemorySize() const noexcept -> VkDeviceSize {
      return m_heap.specData.size;
    }

    /// @brief Queries non-empty push data block mask
    [[nodiscard]] auto getPushDataMask() const noexcept -> uint32t { return m_push_data.blockMask; }

    /// @brief Queries merged push data block
    /// @returns Block that includes all stages and all bytes
    [[nodiscard]] auto getPushData() const noexcept -> SwvkPushDataBlock {
      return m_push_data.mergedBlock;
    }

    /// @brief Queries push data block
    /// @param index Block index
    /// @returns Push data block
    [[nodiscard]] auto getPushDataBlock(uint32t index) const noexcept -> SwvkPushDataBlock {
      return m_push_data.blocks[index];
    }

    /// @brief Queries binding mappings
    ///
    /// Used when creating pipelines with descriptor heaps.
    /// @returns Binding mapping info, which points into this object
    [[nodiscard]] auto getMappingInfo() const noexcept
      -> VkShaderDescriptorSetAndBindingMappingInfoEXT {
      auto result = vk::makeStruct<VkShaderDescriptorSetAndBindingMappingInfoEXT>(
        VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT);
      result.mappingCount = static_cast<uint32t>(m_mappings.size());
      result.pMappings    = m_mappings.data();
      return result;
    }

    /// @brief Helper to write spec constant data to the heap
    /// @param dst Allocated heap memory, at least @ref getSpecDataMemorySize bytes
    /// @param data Specialization constant data
    void writeSpecData(dakt::span<dakt::byte>                          dst,
                       dakt::span<const uint32t, kMaxNumSpecConstants> data) const;

    /// @brief Checks whether complex push data copies are required
    ///
    /// If all push data is sourced from resource data, the complex gather step can be skipped,
    /// otherwise it is required.
    /// @returns @c true if the push data layout requires gather
    [[nodiscard]] auto needsPushDataGather() const noexcept -> bool {
      return m_push_data.needsGather;
    }

    /// @brief Helper to gather and compact push data
    ///
    /// Takes per-stage data and resource data and writes them to a packed byte array as defined
    /// by the layout's merged push data block. Push data is copied at dword granularity.
    /// @param dst Destination
    /// @param srcData Per-stage data
    /// @param srcResources Resource data
    void gatherPushData(dakt::span<dakt::byte, kMaxTotalPushDataSize>       dst,
                        dakt::span<const dakt::byte, kMaxTotalPushDataSize> srcData,
                        dakt::span<const dakt::byte, kMaxTotalPushDataSize> srcResources) const;

  private:
    /// Number of push data copies stored without a heap allocation
    static constexpr usize kEmbeddedCopies = 8U;

    struct PushDataCopy {
        bool   isResource     = false;
        uint8t srcDwordOffset = 0U;
        uint8t dstDwordOffset = 0U;
        uint8t dwordCount     = 0U;
    };

    struct PushDataLayout {
        SwvkPushDataBlock                                                 mergedBlock;
        dakt::array<SwvkPushDataBlock, SwvkPushDataBlock::kMaxBlockCount> blocks = {};

        SmallVector<PushDataCopy, kEmbeddedCopies>                        copies;
        uint32t                                                           blockMask   = 0U;
        bool                                                              needsGather = false;
    };

    /// Size of the spec data block and offset of the constants in it
    struct SpecDataLayout {
        VkDeviceSize size   = 0U;
        VkDeviceSize offset = 0U;
    };

    struct HeapLayout {
        VkDeviceSize   setMemorySize = 0U;
        SpecDataLayout specData;
        uint32t        offsetShift = 0U;
    };

    SwvkDevice*             m_device     = nullptr;

    VkPipelineLayout        m_layout     = VK_NULL_HANDLE;
    VkPipelineBindPoint     m_bind_point = VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkShaderStageFlags      m_stage_mask = 0U;
    SwvkPipelineLayoutFlags m_flags;

    dakt::array<const SwvkDescriptorSetLayout*, SwvkPipelineLayoutKey::kMaxSets> m_set_layouts = {};

    PushDataLayout                                                               m_push_data;
    HeapLayout                                                                   m_heap;
    dakt::vector<VkDescriptorSetAndBindingMappingEXT>                            m_mappings;

    [[nodiscard]] auto computeSpecDataSetLayout(VkDescriptorSetLayout setLayout) const
      -> SpecDataLayout;

    void initMetadata(const SwvkPipelineLayoutKey& key, const SwvkPipelineLayoutGlobals& globals);

    void initPipelineLayout(const SwvkPipelineLayoutKey&     key,
                            const SwvkPipelineLayoutGlobals& globals);

    void initMappings(const SwvkPipelineLayoutKey& key, const SwvkPipelineLayoutGlobals& globals);

    void initPushDataCopy();

    void addPushDataCopyEntry(const PushDataCopy& entry);
};

/// @brief Shader resource binding info
///
/// Stores the set and binding index for a given binding that is used in a shader. Used to patch
/// binding numbers as necessary.
///
/// The shader cache stores objects of this class as raw bytes.
class SwvkShaderBinding {

  public:
    constexpr SwvkShaderBinding() noexcept = default;

    constexpr SwvkShaderBinding(VkShaderStageFlags stages, uint32t set, uint32t binding) noexcept
        : m_stages(static_cast<uint8t>(stages))
        , m_set(static_cast<uint8t>(set))
        , m_binding(static_cast<uint16t>(binding)) {}

    /// @brief Queries stage mask
    /// @returns Stage mask
    [[nodiscard]] constexpr auto getStageMask() const noexcept -> VkShaderStageFlags {
      return m_stages;
    }

    /// @brief Queries set index
    /// @returns Set index
    [[nodiscard]] constexpr auto getSet() const noexcept -> uint32t { return m_set; }

    /// @brief Queries binding index
    /// @returns Binding index
    [[nodiscard]] constexpr auto getBinding() const noexcept -> uint32t { return m_binding; }

    /// @brief Checks for equality
    /// @param other Other binding entry
    /// @returns @c true if all properties match
    [[nodiscard]] constexpr auto eq(const SwvkShaderBinding& other) const noexcept -> bool {
      return m_stages == other.m_stages && m_set == other.m_set && m_binding == other.m_binding;
    }

    /// @brief Computes hash
    /// @returns Hash
    [[nodiscard]] constexpr auto hash() const noexcept -> usize {
      return usize{m_stages}
             | (usize{m_set} << bit::kBitsPerByte)
             | (usize{m_binding} << bit::kBitsPerWord);
    }

  private:
    uint8t  m_stages  = 0U;
    uint8t  m_set     = 0U;
    uint16t m_binding = 0U;
};

static_assert(sizeof(SwvkShaderBinding)
                == 4U
                && dakt::has_unique_object_representations_v<SwvkShaderBinding>
                && dakt::is_trivially_copyable_v<SwvkShaderBinding>,
              "the shader cache stores bindings as bytes");

/// @brief Binding map
///
/// Used to assign correct descriptor bindings to shaders.
class SwvkShaderBindingMap {

  public:
    SwvkShaderBindingMap()                                               = default;
    ~SwvkShaderBindingMap()                                              = default;

    // Code patching holds pointers into the map
    SwvkShaderBindingMap(const SwvkShaderBindingMap&)                    = delete;
    SwvkShaderBindingMap(SwvkShaderBindingMap&&)                         = delete;
    auto operator=(const SwvkShaderBindingMap&) -> SwvkShaderBindingMap& = delete;
    auto operator=(SwvkShaderBindingMap&&) -> SwvkShaderBindingMap&      = delete;

    /// @brief Adds entry, or replaces the one for the same shader binding
    /// @param srcBinding Shader binding
    /// @param dstBinding Actual descriptor set binding
    void addBinding(SwvkShaderBinding srcBinding, SwvkShaderBinding dstBinding);

    /// @brief Adds push data block
    /// @param block Push constant block
    /// @param offset New offset
    void addPushData(const SwvkPushDataBlock& block, uint32t offset);

    /// @brief Looks up shader binding
    /// @param srcBinding Shader-defined binding
    /// @returns Pointer to remapped binding, or null
    [[nodiscard]] auto mapBinding(SwvkShaderBinding srcBinding) const -> const SwvkShaderBinding*;

    /// @brief Looks up push constant data
    ///
    /// Finds a push data block containing the given offset and computes the remapped offset.
    /// @param stage Shader stage
    /// @param offset Push data offset to look up
    /// @returns Remapped offset, or @c ~0U if no block contains the offset
    [[nodiscard]] auto mapPushData(VkShaderStageFlags stage, uint32t offset) const -> uint32t;

  private:
    /// Push data block as the shader declares it, and the offset it is moved to
    struct PushDataMapping {
        SwvkPushDataBlock block;
        uint32t           offset = 0U;
    };

    dakt::unordered_map<SwvkShaderBinding, SwvkShaderBinding, SwvkHash, SwvkEq> m_bindings;

    SmallVector<PushDataMapping, SwvkPushDataBlock::kMaxBlockCount>             m_push_data;
};

/// @brief Binding range
///
/// A list of bindings. Set and descriptor numbers are discarded here and must be inferred as
/// necessary.
using SwvkPipelineBindingRange = dakt::span<const SwvkShaderDescriptor>;

/// @brief Pipeline layout builder
///
/// Accumulates bindings and push constant ranges and provides functionality to process them into
/// a structure that can be used to create compatible pipeline layouts and metadata.
class SwvkPipelineLayoutBuilder {

  public:
    SwvkPipelineLayoutBuilder() noexcept = default;

    /// @brief Initializes builder
    /// @param stageMask Known shader stages. When building a pipeline layout for full graphics
    ///        pipelines and not just libraries, this @e must include the fragment shader stage
    ///        even if no fragment shader is used.
    explicit SwvkPipelineLayoutBuilder(VkShaderStageFlags stageMask) noexcept;

    /// @brief Queries shader stage mask
    /// @returns Shader stage mask
    [[nodiscard]] auto getStageMask() const noexcept -> VkShaderStageFlags { return m_stage_mask; }

    /// @brief Queries push data block mask
    /// @returns Mask of active push data blocks
    [[nodiscard]] auto getPushDataMask() const noexcept -> uint32t { return m_push_mask; }

    /// @brief Queries push data block info
    /// @param index Block index
    /// @returns Push data block info
    [[nodiscard]] auto getPushDataBlock(uint32t index) const noexcept -> SwvkPushDataBlock {
      return m_push_data[index];
    }

    /// @brief Queries descriptor bindings
    /// @returns Descriptor bindings, valid until bindings are added
    [[nodiscard]] auto getBindings() const noexcept -> SwvkPipelineBindingRange {
      return {m_bindings.data(), m_bindings.size()};
    }

    /// @brief Queries number of sampler heap bindings
    /// @returns Sampler heap binding count
    [[nodiscard]] auto getSamplerHeapBindingCount() const noexcept -> uint32t {
      return static_cast<uint32t>(m_sampler_heaps.size());
    }

    /// @brief Queries sampler heap binding info
    /// @param index Sampler heap binding index
    /// @returns Set and binding for a given shader stage
    [[nodiscard]] auto getSamplerHeapBinding(uint32t index) const noexcept -> SwvkShaderBinding {
      return m_sampler_heaps[index];
    }

    /// @brief Queries number of spec data buffer bindings
    /// @returns Spec data buffer binding count
    [[nodiscard]] auto getSpecDataBindingCount() const noexcept -> uint32t {
      return static_cast<uint32t>(m_spec_data_buffers.size());
    }

    /// @brief Queries spec data buffer binding info
    /// @param index Spec data buffer binding index
    /// @returns Set and binding for a given shader stage
    [[nodiscard]] auto getSpecDataBinding(uint32t index) const noexcept -> SwvkShaderBinding {
      return m_spec_data_buffers[index];
    }

    /// @brief Adds push data block
    /// @param block Push data block
    void addPushData(const SwvkPushDataBlock& block);

    /// @brief Adds bindings
    ///
    /// Ensures that bindings are properly ordered.
    /// @param bindings Binding infos with regular shader-defined set and binding indices. Must
    ///        not be a range of this builder.
    void addBindings(dakt::span<const SwvkShaderDescriptor> bindings);

    /// @brief Adds sampler heap declaration
    ///
    /// Used so that the sampler binding can be remapped.
    /// @param binding Sampler heap binding info
    void addSamplerHeap(const SwvkShaderBinding& binding);

    /// @brief Adds specialization data buffer declaration
    ///
    /// For linked pipelines, this buffer will be mapped to an inline uniform buffer managed by
    /// the backend. This buffer must not appear in optimized pipelines.
    /// @param binding Spec data buffer binding info
    void addSpecDataBuffer(const SwvkShaderBinding& binding);

    /// @brief Merges another layout
    ///
    /// Adds push constants and bindings from the given layout into the calling object.
    /// @param layout The layout to add to this one
    void addLayout(const SwvkPipelineLayoutBuilder& layout);

  private:
    /// Numbers of elements stored without a heap allocation
    static constexpr usize                                            kEmbeddedBindings = 32U;
    static constexpr usize                                            kEmbeddedBuffers  = 4U;

    VkShaderStageFlags                                                m_stage_mask      = 0U;

    uint32t                                                           m_push_mask       = 0U;
    dakt::array<SwvkPushDataBlock, SwvkPushDataBlock::kMaxBlockCount> m_push_data       = {};

    SmallVector<SwvkShaderDescriptor, kEmbeddedBindings>              m_bindings;
    SmallVector<SwvkShaderBinding, kEmbeddedBuffers>                  m_sampler_heaps;
    SmallVector<SwvkShaderBinding, kEmbeddedBuffers>                  m_spec_data_buffers;
};

/// @brief Global resource barrier
///
/// Stores the way any resources will be accessed by this pipeline.
struct SwvkGlobalPipelineBarrier {
    VkPipelineStageFlags stages = 0U;
    VkAccessFlags        access = 0U;
};

/// @brief Creates and owns layout objects
///
/// The part of the pipeline manager that @ref SwvkPipelineBindings needs. Layouts are unique:
/// the same key always gives the same object, which lives as long as the factory.
class SwvkPipelineLayoutFactory {

  public:
    SwvkPipelineLayoutFactory(const SwvkPipelineLayoutFactory&)                    = delete;
    SwvkPipelineLayoutFactory(SwvkPipelineLayoutFactory&&)                         = delete;
    auto operator=(const SwvkPipelineLayoutFactory&) -> SwvkPipelineLayoutFactory& = delete;
    auto operator=(SwvkPipelineLayoutFactory&&) -> SwvkPipelineLayoutFactory&      = delete;

    /// @brief Retrieves a descriptor set layout, and creates it if necessary
    /// @throws SwvkError if the layout cannot be created
    [[nodiscard]] virtual auto createDescriptorSetLayout(const SwvkDescriptorSetLayoutKey& key)
      -> const SwvkDescriptorSetLayout* = 0;

    /// @brief Retrieves a pipeline layout, and creates it if necessary
    /// @throws SwvkError if the layout cannot be created
    [[nodiscard]] virtual auto createPipelineLayout(const SwvkPipelineLayoutKey& key)
      -> const SwvkPipelineLayout* = 0;

    /// @returns The Vulkan cache to create pipelines with, which may be null
    [[nodiscard]] virtual auto getDriverCache() const noexcept -> VkPipelineCache {
      return VK_NULL_HANDLE;
    }

  protected:
    SwvkPipelineLayoutFactory()  = default;
    ~SwvkPipelineLayoutFactory() = default;
};

/// @brief Pipeline layout metadata
///
/// Stores all sorts of information on shader bindings used in a pipeline, including binding
/// lists to iterate over for various different purposes.
class SwvkPipelineBindings {
    static constexpr uint32t kMaxSets        = SwvkPipelineLayoutKey::kMaxSets;
    static constexpr uint32t kMaxStages      = 6U;

    /// Number of bindings stored without a heap allocation
    static constexpr usize kEmbeddedBindings = 32U;

    using BindingList                        = SmallVector<SwvkShaderDescriptor, kEmbeddedBindings>;

  public:
    /// @param device The device, only used during construction
    /// @param factory Creates and owns the layout objects
    /// @param builder Bindings and push data of all stages
    /// @throws SwvkError if the bindings are not supported or a layout cannot be created
    SwvkPipelineBindings(SwvkDevice*                      device,
                         SwvkPipelineLayoutFactory*       factory,
                         const SwvkPipelineLayoutBuilder& builder);

    ~SwvkPipelineBindings()                                              = default;

    // The binding maps cannot be moved, and pipelines hand out pointers to this object
    SwvkPipelineBindings(const SwvkPipelineBindings&)                    = delete;
    SwvkPipelineBindings(SwvkPipelineBindings&&)                         = delete;
    auto operator=(const SwvkPipelineBindings&) -> SwvkPipelineBindings& = delete;
    auto operator=(SwvkPipelineBindings&&) -> SwvkPipelineBindings&      = delete;

    /// @brief Queries available pipeline stages
    /// @returns All stages with descriptors
    [[nodiscard]] auto getNonemptyStageMask() const noexcept -> VkShaderStageFlags {
      return m_nonempty_stage_mask;
    }

    /// @brief Queries pipeline layout
    /// @param type Pipeline layout type, independent or merged
    /// @returns Pipeline layout, or null if there is none of this type
    [[nodiscard]] auto getLayout(SwvkPipelineLayoutType type) const noexcept
      -> const SwvkPipelineLayout* {
      return layoutInfo(type).layout;
    }

    /// @brief Compute dirty sets for the given descriptor state
    /// @param type Pipeline layout type
    /// @param state Descriptor state
    /// @returns Mask of sets that need updating
    [[nodiscard]] auto getDirtySetMask(SwvkPipelineLayoutType     type,
                                       const SwvkDescriptorState& state) const noexcept -> uint32t {
      const PerLayoutInfo& layout = layoutInfo(type);

      uint32t              result = 0U;

      for (usize set = 0U; set < layout.setStateMasks.size(); set++) {
        if (state.testDirtyMask(layout.setStateMasks[set])) {
          result |= 1U << set;
        }
      }

      return result;
    }

    /// @brief Gets total number of descriptors in all sets
    ///
    /// Can be used to determine an upper bound of descriptor infos to allocate when exact
    /// information is not yet available.
    /// @returns Total descriptor count in all sets
    [[nodiscard]] auto getDescriptorCount() const noexcept -> uint32t { return m_descriptor_count; }

    /// @brief Queries all available bindings in a given set
    ///
    /// Primarily useful to update dirty descriptor sets.
    /// @param type Pipeline layout type
    /// @param set Set index
    /// @returns List of all bindings in the set
    [[nodiscard]] auto getAllDescriptorsInSet(SwvkPipelineLayoutType type,
                                              uint32t                set) const noexcept
      -> SwvkPipelineBindingRange {
      return makeBindingRange(layoutInfo(type).setDescriptors[set]);
    }

    /// @brief Queries all shader resources in a given set
    ///
    /// Includes all resources that are bound via an image or buffer view, even unformatted
    /// buffer views (i.e. storage buffers). Does not include pure samplers or buffers that are
    /// only bound via a buffer range or address, i.e. uniform buffers.
    /// @param type Pipeline layout type
    /// @param set Set index
    /// @returns List of all resource bindings in the set
    [[nodiscard]] auto getResourcesInSet(SwvkPipelineLayoutType type, uint32t set) const noexcept
      -> SwvkPipelineBindingRange {
      return makeBindingRange(layoutInfo(type).setResources[set]);
    }

    /// @brief Queries all uniform buffers in a given set
    ///
    /// Includes all uniform buffer resources, i.e. resources that are only bound via a buffer
    /// range and do not use views, and use the uniform or storage buffer descriptor type.
    /// @param type Pipeline layout type
    /// @param set Set index
    /// @returns List of all uniform buffer bindings in the set
    [[nodiscard]] auto getUniformBuffersInSet(SwvkPipelineLayoutType type,
                                              uint32t                set) const noexcept
      -> SwvkPipelineBindingRange {
      return makeBindingRange(layoutInfo(type).setUniformBuffers[set]);
    }

    /// @brief Queries all sampler bindings
    ///
    /// This includes only pure samplers, not combined image and sampler descriptors.
    /// @param type Pipeline layout type
    /// @returns List of all sampler bindings in the layout
    [[nodiscard]] auto getSamplers(SwvkPipelineLayoutType type) const noexcept
      -> SwvkPipelineBindingRange {
      return makeBindingRange(layoutInfo(type).samplers);
    }

    /// @brief Queries all virtual address bindings
    /// @param type Pipeline layout type
    /// @returns List of all non-descriptor bindings
    [[nodiscard]] auto getVaBindings(SwvkPipelineLayoutType type) const noexcept
      -> SwvkPipelineBindingRange {
      return makeBindingRange(layoutInfo(type).vaBindings);
    }

    /// @brief Queries all read-only resources for a given stage
    ///
    /// Only includes bindings that are read and not written by the shader. Useful for hazard
    /// tracking.
    /// @param stage Shader stage
    /// @returns List of all read-only resources of the stage
    [[nodiscard]] auto getReadOnlyResourcesForStage(VkShaderStageFlagBits stage) const noexcept
      -> SwvkPipelineBindingRange {
      return makeBindingRange(m_read_only_resources[bit::bsf(static_cast<uint32t>(stage))]);
    }

    /// @brief Queries all writable resources in the layout
    ///
    /// Not tied to any particular set, this includes resources that are written by the shader.
    /// Useful for hazard tracking.
    /// @returns List of all written resources in the layout
    [[nodiscard]] auto getReadWriteResources() const noexcept -> SwvkPipelineBindingRange {
      return makeBindingRange(m_read_write_resources);
    }

    /// @brief Queries shader stages with hazardous descriptors
    ///
    /// If non-zero, back-to-back draws or dispatches using the same set of resources must be
    /// synchronized, otherwise it is safe to only check for hazards when bound resources have
    /// changed.
    /// @returns Stages that have hazardous descriptors
    [[nodiscard]] auto getHazardousStageMask() const noexcept -> VkShaderStageFlags {
      return m_hazardous_stage_mask;
    }

    /// @brief Queries global resource barrier
    ///
    /// Can be used to determine whether the pipeline reads or writes any resources, and which
    /// shader stages it uses.
    /// @returns Global barrier
    [[nodiscard]] auto getGlobalBarrier() const noexcept -> SwvkGlobalPipelineBarrier {
      return m_barrier;
    }

    /// @brief Queries binding map
    ///
    /// The binding map is primarily useful for shader patching.
    /// @param type Pipeline layout type
    /// @returns Pointer to binding map
    [[nodiscard]] auto getBindingMap(SwvkPipelineLayoutType type) const noexcept
      -> const SwvkShaderBindingMap* {
      return &layoutInfo(type).bindingMap;
    }

  private:
    /// Independent and merged; built-in layouts have no binding metadata
    static constexpr usize kLayoutCount = 2U;

    using PushDataBlockList = SmallVector<SwvkPushDataBlock, SwvkPushDataBlock::kMaxBlockCount>;
    using SetLayoutList     = SmallVector<const SwvkDescriptorSetLayout*, kMaxSets>;

    struct PerLayoutInfo {
        dakt::array<BindingList, kMaxSets> setDescriptors    = {};
        dakt::array<BindingList, kMaxSets> setResources      = {};
        dakt::array<BindingList, kMaxSets> setUniformBuffers = {};

        dakt::array<uint32t, kMaxSets>     setStateMasks     = {};

        BindingList                        samplers;
        BindingList                        vaBindings;
        SwvkShaderBindingMap               bindingMap;

        /// Owned by the layout factory
        const SwvkPipelineLayout* layout = nullptr;
    };

    /// Which sets a layout uses, and the index of each logical set among them
    struct SetInfos {
        uint32t                       mask  = 0U;
        uint32t                       count = 0U;
        dakt::array<uint8t, kMaxSets> map   = {};
    };

    VkShaderStageFlags                       m_nonempty_stage_mask  = 0U;
    VkShaderStageFlags                       m_hazardous_stage_mask = 0U;

    SwvkGlobalPipelineBarrier                m_barrier;
    uint32t                                  m_descriptor_count    = 0U;

    dakt::array<PerLayoutInfo, kLayoutCount> m_layouts             = {};

    dakt::array<BindingList, kMaxStages>     m_read_only_resources = {};
    BindingList                              m_read_write_resources;

    void               buildPipelineLayout(SwvkPipelineLayoutType           type,
                                           SwvkDevice*                      device,
                                           const SwvkPipelineLayoutBuilder& builder,
                                           SwvkPipelineLayoutFactory*       factory);

    [[nodiscard]] auto buildPushDataBlocks(SwvkPipelineLayoutType           type,
                                           SwvkDevice*                      device,
                                           const SetInfos&                  setInfos,
                                           const SwvkPipelineLayoutBuilder& builder)
      -> PushDataBlockList;

    [[nodiscard]] auto buildDescriptorSetLayouts(SwvkPipelineLayoutType           type,
                                                 SwvkPipelineLayoutFlags          flags,
                                                 const SetInfos&                  setInfos,
                                                 const SwvkPipelineLayoutBuilder& builder,
                                                 SwvkPipelineLayoutFactory*       factory)
      -> SetLayoutList;

    void                      buildMetadata(const SwvkPipelineLayoutBuilder& builder);

    [[nodiscard]] static auto getPipelineLayoutFlags(SwvkPipelineLayoutType           type,
                                                     const SwvkPipelineLayoutBuilder& builder)
      -> SwvkPipelineLayoutFlags;

    [[nodiscard]] static auto computeStateMask(const SwvkShaderDescriptor& binding) -> uint32t;

    [[nodiscard]] static auto computeSetForBinding(SwvkPipelineLayoutType      type,
                                                   const SwvkShaderDescriptor& binding) -> uint32t;

    [[nodiscard]] static auto computeSetMaskAndCount(SwvkPipelineLayoutType   type,
                                                     VkShaderStageFlags       stageMask,
                                                     SwvkPipelineBindingRange bindings) -> SetInfos;

    [[nodiscard]] auto        layoutInfo(SwvkPipelineLayoutType type) const noexcept
      -> const PerLayoutInfo& {
      return m_layouts[static_cast<usize>(type)];
    }

    [[nodiscard]] static auto makeBindingRange(const BindingList& list) noexcept
      -> SwvkPipelineBindingRange {
      return {list.data(), list.size()};
    }

    /// @brief Adds one entry per array element of a binding to a list
    /// @param list List to append to
    /// @param binding Binding to add
    /// @param mapping Set and binding index that the entries get
    static void appendDescriptors(BindingList&                list,
                                  const SwvkShaderDescriptor& binding,
                                  const SwvkShaderBinding&    mapping) {
      const SwvkShaderDescriptor Remapped =
        binding.remapBinding(mapping.getSet(), mapping.getBinding());

      for (uint32t i = 0U; i < binding.getDescriptorCount(); i++) {
        list.push_back(Remapped.getArrayElement(i));
      }
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_PIPELAYOUT_HXX
