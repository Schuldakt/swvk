/// @file fake_vulkan_descriptor_info.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Descriptor heaps and descriptor buffers for the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_DESCRIPTOR_INFO_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_DESCRIPTOR_INFO_HXX

#include <core/config>

#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

#include <support/fake_vulkan.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Usage: call @ref install once before the first device is created, create the instance with
/// this namespace's @ref getInstanceProcAddr instead of the one of the fake driver, and pass the
/// fake device to @ref enableHeap or @ref enableBuffer. @ref state sets what is reported.
namespace test::fake::descriptor_info {

/// The descriptor types of core Vulkan are numbered consecutively up to this one
inline constexpr usize kTypeCount = static_cast<usize>(VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) + 1U;

/// @brief A null descriptor that the backend asked for
struct NullDescriptor {
    VkStructureType  sType                                             = {};
    VkDescriptorType type                                              = {};
    /// Whether the info structure pointed at a resource
    bool hasResource                                                   = false;
    /// Bytes the caller offered
    usize              size                                            = 0U;

    [[nodiscard]] auto operator==(const NullDescriptor&) const -> bool = default;
};

/// @brief What the fake driver reports, and what it was asked to do
struct State {
    static constexpr VkDeviceSize kDefaultSize  = 32U;

    /// Descriptor size by type, for heaps and for buffers. For buffers these are the sizes with
    /// robust buffer access; the ones without are reported as 1.
    dakt::array<VkDeviceSize, kTypeCount> sizes = filled();

    /// Alignments that descriptor heaps report
    VkDeviceSize samplerAlignment               = kDefaultSize;
    VkDeviceSize imageAlignment                 = kDefaultSize;
    VkDeviceSize bufferAlignment                = kDefaultSize;
    /// @c descriptorBufferOffsetAlignment of descriptor buffers
    VkDeviceSize bufferOffsetAlignment          = kDefaultSize;

    /// Calls to @c vkWriteResourceDescriptorsEXT and @c vkGetDescriptorEXT
    dakt::vector<NullDescriptor>        written;
    dakt::vector<NullDescriptor>        queried;

    [[nodiscard]] static constexpr auto filled() noexcept -> dakt::array<VkDeviceSize, kTypeCount> {
      dakt::array<VkDeviceSize, kTypeCount> result = {};
      result.fill(kDefaultSize);
      return result;
    }
};

/// @returns The one state of the test. Assign a new object to it to start over.
inline auto state() -> State& {
  static State instance;
  return instance;
}

/// @returns The value of every byte of the fake descriptors of a type. Never zero.
[[nodiscard]] constexpr auto descriptorByte(VkDescriptorType type) noexcept -> uint8t {
  constexpr uint32t kFirst = 0xA0U;
  return static_cast<uint8t>(kFirst + static_cast<uint32t>(type));
}

namespace detail {

VKAPI_ATTR inline auto VKAPI_CALL getPhysicalDeviceDescriptorSize(VkPhysicalDevice /*device*/,
                                                                  VkDescriptorType type)
  -> VkDeviceSize {
  return state().sizes[static_cast<usize>(type)];
}

VKAPI_ATTR inline auto VKAPI_CALL writeResourceDescriptors(VkDevice /*device*/,
                                                           uint32t                            count,
                                                           const VkResourceDescriptorInfoEXT* infos,
                                                           const VkHostAddressRangeEXT* descriptors)
  -> VkResult {
  const dakt::span Infos(infos, count);
  const dakt::span Targets(descriptors, count);

  for (uint32t i = 0U; i < count; i++) {
    const VkDescriptorType Type = Infos[i].type;

    state().written.push_back({
     .sType       = Infos[i].sType,
     .type        = Type,
     .hasResource = Infos[i].data.pImage != nullptr,
     .size        = Targets[i].size,
    });

    dakt::memset(Targets[i].address, descriptorByte(Type), state().sizes[static_cast<usize>(Type)]);
  }

  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL getDescriptor(VkDevice /*device*/,
                                                const VkDescriptorGetInfoEXT* info,
                                                usize                         size,
                                                void*                         descriptor) {
  state().queried.push_back({
   .sType       = info->sType,
   .type        = info->type,
   .hasResource = info->data.pSampledImage != nullptr,
   .size        = size,
  });

  dakt::memset(descriptor, descriptorByte(info->type), size);
}

inline void adjustProperties(VkPhysicalDeviceProperties2& properties) {
  const State& fake   = state();
  const auto   SizeOf = [&fake](VkDescriptorType type) -> usize {
    return fake.sizes[static_cast<usize>(type)];
  };

  if (auto* pHeap = findStruct<VkPhysicalDeviceDescriptorHeapPropertiesEXT>(
        properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT);
      pHeap != nullptr) {
    // The size of the sampler heap depends on this one, all others are asked for by type
    pHeap->samplerDescriptorSize      = SizeOf(VK_DESCRIPTOR_TYPE_SAMPLER);

    pHeap->samplerDescriptorAlignment = fake.samplerAlignment;
    pHeap->imageDescriptorAlignment   = fake.imageAlignment;
    pHeap->bufferDescriptorAlignment  = fake.bufferAlignment;
  }

  if (auto* pBuffer = findStruct<VkPhysicalDeviceDescriptorBufferPropertiesEXT>(
        properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT);
      pBuffer != nullptr) {
    pBuffer->descriptorBufferOffsetAlignment   = fake.bufferOffsetAlignment;

    pBuffer->samplerDescriptorSize             = SizeOf(VK_DESCRIPTOR_TYPE_SAMPLER);
    pBuffer->sampledImageDescriptorSize        = SizeOf(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    pBuffer->storageImageDescriptorSize        = SizeOf(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    pBuffer->inputAttachmentDescriptorSize     = SizeOf(VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT);

    pBuffer->uniformBufferDescriptorSize       = 1U;
    pBuffer->storageBufferDescriptorSize       = 1U;
    pBuffer->uniformTexelBufferDescriptorSize  = 1U;
    pBuffer->storageTexelBufferDescriptorSize  = 1U;

    pBuffer->robustUniformBufferDescriptorSize = SizeOf(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    pBuffer->robustStorageBufferDescriptorSize = SizeOf(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    pBuffer->robustUniformTexelBufferDescriptorSize =
      SizeOf(VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);
    pBuffer->robustStorageTexelBufferDescriptorSize =
      SizeOf(VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER);
  }
}

inline void adjustFeatures(VkPhysicalDeviceFeatures2& features) {
  if (auto* pHeap = findStruct<VkPhysicalDeviceDescriptorHeapFeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_FEATURES_EXT);
      pHeap != nullptr) {
    pHeap->descriptorHeap = VK_TRUE;
  }

  if (auto* pBuffer = findStruct<VkPhysicalDeviceDescriptorBufferFeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT);
      pBuffer != nullptr) {
    pBuffer->descriptorBuffer = VK_TRUE;
  }
}

} // namespace detail

/// @brief Adds the device-level functions to the fake driver. Call once per test program.
inline void install() {
  using util::functionCast;

  addDeviceFunctions(dakt::to_array<FunctionEntry>({
   {"vkWriteResourceDescriptorsEXT",
    functionCast<PFN_vkVoidFunction>(&detail::writeResourceDescriptors)                      },
   {           "vkGetDescriptorEXT", functionCast<PFN_vkVoidFunction>(&detail::getDescriptor)},
  }));
}

/// @brief Entry point of the fake driver with the instance-level functions of descriptor heaps
VKAPI_ATTR inline auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  if (dakt::string_view(name) == "vkGetPhysicalDeviceDescriptorSizeEXT") {
    return util::functionCast<PFN_vkVoidFunction>(&detail::getPhysicalDeviceDescriptorSize);
  }

  return fake::getInstanceProcAddr(instance, name);
}

/// @brief Makes a fake device support descriptor heaps. Replaces its adjust functions.
///
/// The backend uses them by default on RADV, which is the default driver of a fake device.
inline void enableHeap(Device& device) {
  device.extensions.emplace_back(VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME);
  device.adjustFeatures   = &detail::adjustFeatures;
  device.adjustProperties = &detail::adjustProperties;
}

/// @brief Makes a fake device support descriptor buffers. Replaces its adjust functions.
///
/// The backend uses them by default on RADV, unless the device has descriptor heaps as well.
inline void enableBuffer(Device& device) {
  device.extensions.emplace_back(VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME);
  device.adjustFeatures   = &detail::adjustFeatures;
  device.adjustProperties = &detail::adjustProperties;
}

} // namespace test::fake::descriptor_info

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_DESCRIPTOR_INFO_HXX
