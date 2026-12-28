/// @file descriptor_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks that descriptor infos keep the layout Vulkan reads them with
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <cstring>

#include <support/check.hxx>
#include <swtor-vk/descriptor.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

// Handle values. Nothing dereferences them.
constexpr uint64t      kFirstHandle  = 0x1122334455667788ULL;
constexpr uint64t      kSecondHandle = 0x99AABBCCDDEEFF00ULL;

constexpr VkDeviceSize kOffset       = 256U;
constexpr VkDeviceSize kRange        = 4096U;

/// @brief Reads a descriptor info the way Vulkan does: as a @p T at the address it is given
template <typename T> auto readAs(const SwvkLegacyDescriptor& descriptor) -> T {
  T result = {};
  dakt::memcpy(&result, descriptor.data(), sizeof(T));
  return result;
}

void checkLegacy(test::Checker& checker) {
  const SwvkLegacyDescriptor Empty;
  checker.check(Empty.buffer().buffer
                  == VK_NULL_HANDLE
                  && Empty.buffer().offset
                  == 0U
                  && Empty.buffer().range
                  == 0U
                  && Empty.bufferView()
                  == VK_NULL_HANDLE,
                "a new descriptor is all zero");

  const VkDescriptorBufferInfo BufferInfo = {
   .buffer = dakt::bit_cast<VkBuffer>(kFirstHandle),
   .offset = kOffset,
   .range  = kRange,
  };

  const SwvkLegacyDescriptor Buffer(BufferInfo);
  const auto                 BufferRead = readAs<VkDescriptorBufferInfo>(Buffer);

  checker.check(BufferRead.buffer
                  == BufferInfo.buffer
                  && BufferRead.offset
                  == kOffset
                  && BufferRead.range
                  == kRange,
                "Vulkan reads the buffer info that was stored");
  checker.check(Buffer.buffer().buffer
                  == BufferInfo.buffer
                  && Buffer.buffer().offset
                  == kOffset
                  && Buffer.buffer().range
                  == kRange,
                "buffer info round trip");

  const VkDescriptorImageInfo ImageInfo = {
   .sampler     = dakt::bit_cast<VkSampler>(kFirstHandle),
   .imageView   = dakt::bit_cast<VkImageView>(kSecondHandle),
   .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
  };

  const SwvkLegacyDescriptor Image(ImageInfo);
  const auto                 ImageRead = readAs<VkDescriptorImageInfo>(Image);

  checker.check(ImageRead.sampler
                  == ImageInfo.sampler
                  && ImageRead.imageView
                  == ImageInfo.imageView
                  && ImageRead.imageLayout
                  == ImageInfo.imageLayout,
                "Vulkan reads the image info that was stored");
  checker.check(Image.image().sampler
                  == ImageInfo.sampler
                  && Image.image().imageView
                  == ImageInfo.imageView
                  && Image.image().imageLayout
                  == ImageInfo.imageLayout,
                "image info round trip");

  const SwvkLegacyDescriptor View(dakt::bit_cast<VkBufferView>(kSecondHandle));

  checker.check(readAs<uint64t>(View)
                  == kSecondHandle
                  && dakt::bit_cast<uint64t>(View.bufferView())
                  == kSecondHandle,
                "buffer view round trip");
  checker.check(View.buffer().offset == 0U && View.buffer().range == 0U,
                "a buffer view leaves the rest zero");

  checker.check(Buffer == SwvkLegacyDescriptor(BufferInfo) && Buffer != View, "comparison");
}

void checkDescriptor(test::Checker& checker) {
  // The layout upstream gets from its union, the padding member and the data array
  constexpr usize kLegacySize     = 24U;
  constexpr usize kDataOffset     = 32U;
  constexpr usize kDescriptorSize = 288U;

  static_assert(sizeof(SwvkLegacyDescriptor) == kLegacySize);
  static_assert(offsetof(SwvkDescriptor, legacy) == 0U);
  static_assert(offsetof(SwvkDescriptor, reserved) == kLegacySize);
  static_assert(offsetof(SwvkDescriptor, descriptor) == kDataOffset);
  static_assert(sizeof(SwvkDescriptor) == kDescriptorSize);

  SwvkDescriptor              descriptor;
  const VkHostAddressRangeEXT Range = descriptor.getHostAddressRange();

  checker.check(
    Range.address == descriptor.descriptor.data() && Range.size == SwvkDescriptor::kDataSize,
    "the host address range covers the descriptor data");

  const SwvkSamplerDescriptor Sampler;
  checker.check(Sampler.samplerObject == VK_NULL_HANDLE && Sampler.samplerIndex == 0U,
                "a sampler descriptor starts out null");
}

auto run() -> int {
  test::Checker checker;

  checkLegacy(checker);
  checkDescriptor(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
