/// @file descriptor_info.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Descriptor sizes, null descriptors and optimized descriptor set updates
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_DESCRIPTOR_INFO_HXX
#define SWVK_SWTOR_VK_DESCRIPTOR_INFO_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>

#include <swtor-vk/descriptor.hxx>
#include <util/small_vector.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Size and required alignment of a specific descriptor type
///
/// The reported size is always going to be a multiple of the alignment. Relevant for computing
/// descriptor layouts and retrieving descriptors.
struct SwvkDescriptorTypeInfo {
    uint16t size      = 0U;
    uint16t alignment = 0U;
};

/// @brief Descriptor range properties
struct SwvkDescriptorUpdateRange {
    /// Descriptor offset, in bytes
    uint16t dstOffset       = 0U;
    /// First source descriptor to read
    uint16t srcIndex        = 0U;
    /// Number of descriptors to copy
    uint16t descriptorCount = 0U;
    /// Descriptor size, in bytes. Relevant if no optimized function for the given descriptor
    /// size exists.
    uint16t descriptorSize  = 0U;
};

/// @brief Descriptor update function
///
/// Copies or pads descriptor memory. May be optimized for a specific descriptor size.
/// @param dst Descriptor memory of the whole set to write
/// @param descriptors Descriptor list to read
/// @param range Copy metadata, used to determine offsets and how many descriptors to write
using SwvkDescriptorUpdateFn = void(dakt::span<dakt::byte>                  dst,
                                    dakt::span<const SwvkDescriptor* const> descriptors,
                                    const SwvkDescriptorUpdateRange&        range);

/// @brief Descriptor update entry
///
/// Convenience struct that bundles update info with an update function.
struct SwvkDescriptorUpdateEntry {
    SwvkDescriptorUpdateRange range;
    SwvkDescriptorUpdateFn*   fn = nullptr;
};

/// @brief Descriptor properties
///
/// Stores the descriptor type and its offset in the descriptor set.
struct SwvkDescriptorUpdateInfo {
    VkDescriptorType descriptorType = VK_DESCRIPTOR_TYPE_MAX_ENUM;
    uint32t          offset         = 0U;
};

/// @brief Descriptor update list
///
/// List of copy and padding operations that writes all descriptors of one set layout to
/// descriptor memory.
class SwvkDescriptorUpdateList {

  public:
    SwvkDescriptorUpdateList() noexcept = default;

    /// @brief Builds descriptor update list
    ///
    /// Generates an optimized descriptor update list specifically for the given set layout.
    /// @param device The device
    /// @param setSize Total descriptor set size, in bytes
    /// @param descriptorInfos Descriptor infos, one per descriptor
    SwvkDescriptorUpdateList(SwvkDevice*                                device,
                             uint32t                                    setSize,
                             dakt::span<const SwvkDescriptorUpdateInfo> descriptorInfos);

    /// @brief Updates descriptor memory
    ///
    /// Note that the descriptor list must list descriptors in the exact same order as they were
    /// passed into the constructor.
    /// @param dst Descriptor memory of the set, at least as large as the set size
    /// @param descriptors Source descriptor list
    void update(dakt::span<dakt::byte>                  dst,
                dakt::span<const SwvkDescriptor* const> descriptors) const {
      for (const SwvkDescriptorUpdateEntry& entry : m_entries) {
        entry.fn(dst, descriptors, entry.range);
      }
    }

  private:
    /// Number of entries stored without a heap allocation
    static constexpr usize                                   kEmbeddedEntries = 16U;

    SwvkDevice*                                              m_device         = nullptr;

    SmallVector<SwvkDescriptorUpdateEntry, kEmbeddedEntries> m_entries;

    void               addCopy(const SwvkDescriptorUpdateRange& range);

    void               addPadding(uint32t loOffset, uint32t hiOffset);

    [[nodiscard]] auto getDescriptorSize(VkDescriptorType type) const -> uint32t;
};

/// @brief Descriptor properties
///
/// Caches descriptor properties and null descriptors. Not meaningful if the legacy descriptor
/// model is used.
class SwvkDescriptorProperties {
    /// The descriptor types of core Vulkan are numbered consecutively up to this one
    static constexpr usize kTypeCount =
      static_cast<usize>(VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) + 1U;

  public:
    explicit SwvkDescriptorProperties(SwvkDevice* device);

    /// @brief Queries descriptor type properties
    /// @param type Descriptor type to query, one of core Vulkan
    /// @returns Descriptor size and alignment
    [[nodiscard]] auto getDescriptorTypeInfo(VkDescriptorType type) const noexcept
      -> SwvkDescriptorTypeInfo {
      return m_descriptor_types[static_cast<usize>(type)];
    }

    /// @brief Queries null descriptor
    ///
    /// Not valid for sampler descriptors.
    /// @param type Descriptor type, one of core Vulkan
    /// @returns Pointer to null descriptor
    [[nodiscard]] auto getNullDescriptor(VkDescriptorType type) const noexcept
      -> const SwvkDescriptor* {
      return &m_null_descriptors[static_cast<usize>(type)];
    }

    /// @brief Queries descriptor set alignment
    ///
    /// All sets must be padded to this size.
    /// @returns Descriptor set alignment
    [[nodiscard]] auto getDescriptorSetAlignment() const noexcept -> VkDeviceSize {
      return m_set_alignment;
    }

    /// @brief Queries maximum descriptor size
    /// @returns Size of the largest descriptor type
    [[nodiscard]] auto getMaxDescriptorSize() const noexcept -> VkDeviceSize {
      return dakt::ranges::max(m_descriptor_types, {}, &SwvkDescriptorTypeInfo::size).size;
    }

  private:
    VkDeviceSize                                    m_set_alignment    = 0U;

    dakt::array<SwvkDescriptorTypeInfo, kTypeCount> m_descriptor_types = {};
    dakt::array<SwvkDescriptor, kTypeCount>         m_null_descriptors = {};

    void initDescriptorHeapProperties(const SwvkDevice* device);

    void initDescriptorBufferProperties(const SwvkDevice* device);

    void logDescriptorProperties();
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_DESCRIPTOR_INFO_HXX
