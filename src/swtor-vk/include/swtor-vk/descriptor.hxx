/// @file descriptor.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Descriptor data of resources, views and samplers
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_DESCRIPTOR_HXX
#define SWVK_SWTOR_VK_DESCRIPTOR_HXX

#include <core/config>

#include <array>
#include <bit>
#include <type_traits>

#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Legacy Vulkan descriptor info
///
/// Holds a @c VkDescriptorBufferInfo, a @c VkDescriptorImageInfo or a @c VkBufferView in the
/// same storage, starting at its first byte. An array of these can be used directly with
/// descriptor update templates, with @c sizeof(SwvkLegacyDescriptor) as the stride, and
/// @ref data points at what @c VkWriteDescriptorSet expects.
///
/// Upstream declares this as a union of the three. The storage here is an array of words that
/// the typed values are converted to and from as a whole, which gives the same bytes without
/// reading a union member.
class SwvkLegacyDescriptor {

  public:
    constexpr SwvkLegacyDescriptor() noexcept = default;

    /// @brief Stores buffer info
    explicit SwvkLegacyDescriptor(const VkDescriptorBufferInfo& buffer) noexcept
        : m_words(dakt::bit_cast<Words>(buffer)) {}

    /// @brief Stores image info
    explicit SwvkLegacyDescriptor(const VkDescriptorImageInfo& image) noexcept
        : m_words(dakt::bit_cast<Words>(image)) {}

    /// @brief Stores a buffer view handle
    explicit SwvkLegacyDescriptor(VkBufferView bufferView) noexcept
        : m_words{dakt::bit_cast<uint64t>(bufferView)} {}

    /// @returns The contents as buffer info
    [[nodiscard]] auto buffer() const noexcept -> VkDescriptorBufferInfo {
      return dakt::bit_cast<VkDescriptorBufferInfo>(m_words);
    }

    /// @returns The contents as image info
    [[nodiscard]] auto image() const noexcept -> VkDescriptorImageInfo {
      return dakt::bit_cast<VkDescriptorImageInfo>(m_words);
    }

    /// @returns The contents as a buffer view handle
    [[nodiscard]] auto bufferView() const noexcept -> VkBufferView {
      return dakt::bit_cast<VkBufferView>(m_words.front());
    }

    /// @returns Address of the descriptor info, for Vulkan structures that point at one
    [[nodiscard]] auto data() const noexcept -> const void* { return m_words.data(); }

    [[nodiscard]] auto operator==(const SwvkLegacyDescriptor&) const noexcept -> bool = default;

  private:
    /// As large and as aligned as the largest of the three descriptor infos
    using Words   = dakt::array<uint64t, 3>;

    Words m_words = {};
};

static_assert(sizeof(SwvkLegacyDescriptor)
              == sizeof(VkDescriptorBufferInfo)
              && sizeof(SwvkLegacyDescriptor)
              == sizeof(VkDescriptorImageInfo)
              && sizeof(SwvkLegacyDescriptor)
              >= sizeof(VkBufferView)
              && alignof(SwvkLegacyDescriptor)
              >= alignof(VkDescriptorImageInfo)
              && dakt::is_trivially_copyable_v<SwvkLegacyDescriptor>);

/// @brief Descriptor info
///
/// Stores a resource or view descriptor.
struct SwvkDescriptor {
    /// Size of the descriptor data in bytes
    static constexpr usize kDataSize = 256U;

    /// Legacy view handle or buffer info, can be passed directly to WriteDescriptorSet and
    /// friends
    SwvkLegacyDescriptor legacy;
    /// Explicit padding, so that the layout does not depend on the compiler
    uint64t reserved                        = 0U;
    /// Actual descriptor data
    dakt::array<char, kDataSize> descriptor = {};

    /// @brief Computes host address range for descriptor data
    ///
    /// For use with descriptor heaps.
    /// @returns Host address range info
    [[nodiscard]] auto getHostAddressRange() noexcept -> VkHostAddressRangeEXT {
      return VkHostAddressRangeEXT{.address = descriptor.data(), .size = descriptor.size()};
    }
};

/// @brief Sampler descriptor info
///
/// Stores info on a sampler descriptor.
struct SwvkSamplerDescriptor {
    VkSampler samplerObject = VK_NULL_HANDLE;
    uint16t   samplerIndex  = 0U;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_DESCRIPTOR_HXX
