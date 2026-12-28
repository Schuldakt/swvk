/// @file descriptor_info.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Descriptor sizes, null descriptors and optimized descriptor set updates
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <emmintrin.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_info.hxx>
#include <swtor-vk/device.hxx>
#include <util/math.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr usize kDwordSize  = sizeof(int);
constexpr usize kQwordSize  = sizeof(long long);
constexpr usize kVectorSize = sizeof(__m128i);

/// @returns The largest power of two that divides @p offset, or 0 if @p offset is 0
constexpr auto offsetAlignment(uint32t offset) noexcept -> uint32t {
  return offset & (~offset + 1U);
}

/// @brief Copies bytes without reading the destination into the cache
/// @tparam Size Number of bytes: 4, 8 or 16. For 16, @p dst must be aligned to 16 bytes.
template <usize Size>
DAKTLIB_ALWAYS_INLINE inline void copyNonTemporal(dakt::byte* dst, const char* src) noexcept {
  static_assert(Size == kDwordSize || Size == kQwordSize || Size == kVectorSize);

  void*       pDst = dst;
  const void* pSrc = src;

  if constexpr (Size == kDwordSize) {
    int value = 0;
    dakt::memcpy(&value, pSrc, sizeof(value));
    _mm_stream_si32(static_cast<int*>(pDst), value);
  } else if constexpr (Size == kQwordSize) {
    long long value = 0;
    dakt::memcpy(&value, pSrc, sizeof(value));
    _mm_stream_si64(static_cast<long long*>(pDst), value);
  } else {
    _mm_stream_si128(static_cast<__m128i*>(pDst),
                     _mm_loadu_si128(static_cast<const __m128i*>(pSrc)));
  }
}

/// @brief Clears bytes without reading them into the cache
/// @tparam Size Number of bytes: 4, 8 or 16. For 16, @p dst must be aligned to 16 bytes.
template <usize Size> DAKTLIB_ALWAYS_INLINE inline void clearNonTemporal(dakt::byte* dst) noexcept {
  static_assert(Size == kDwordSize || Size == kQwordSize || Size == kVectorSize);

  void* pDst = dst;

  if constexpr (Size == kDwordSize) {
    _mm_stream_si32(static_cast<int*>(pDst), 0);
  } else if constexpr (Size == kQwordSize) {
    _mm_stream_si64(static_cast<long long*>(pDst), 0);
  } else {
    _mm_stream_si128(static_cast<__m128i*>(pDst), _mm_setzero_si128());
  }
}

/// @brief Copies descriptors of any size and alignment
void copyGeneric(dakt::span<dakt::byte>                  dst,
                 dakt::span<const SwvkDescriptor* const> descriptors,
                 const SwvkDescriptorUpdateRange&        range) {
  usize offset = range.dstOffset;

  for (const SwvkDescriptor* pSource : descriptors.subspan(range.srcIndex, range.descriptorCount)) {
    dakt::memcpy(
      dst.subspan(offset).data(), pSource->descriptor.data(), usize{range.descriptorSize});
    offset += range.descriptorSize;
  }
}

/// @brief Clears a range of any size and alignment
void padGeneric(dakt::span<dakt::byte> dst,
                dakt::span<const SwvkDescriptor* const> /*descriptors*/,
                const SwvkDescriptorUpdateRange& range) {
  dakt::memset(dst.subspan(range.dstOffset).data(), 0, usize{range.descriptorSize});
}

/// @brief Copies descriptors of a known size
///
/// The vectors of a descriptor come first, so descriptors start at an aligned address.
template <usize Size>
void copyAligned(dakt::span<dakt::byte>                  dst,
                 dakt::span<const SwvkDescriptor* const> descriptors,
                 const SwvkDescriptorUpdateRange&        range) {
  static_assert(Size % kDwordSize == 0U && Size <= SwvkDescriptor::kDataSize);

  usize offset = range.dstOffset;

  for (const SwvkDescriptor* pSource : descriptors.subspan(range.srcIndex, range.descriptorCount)) {
    const dakt::span Src(pSource->descriptor);
    const auto       Dst      = dst.subspan(offset);

    usize            position = 0U;

    for (; position + kVectorSize <= Size; position += kVectorSize) {
      copyNonTemporal<kVectorSize>(Dst.subspan(position).data(), Src.subspan(position).data());
    }

    if constexpr ((Size & kQwordSize) != 0U) {
      copyNonTemporal<kQwordSize>(Dst.subspan(position).data(), Src.subspan(position).data());
      position += kQwordSize;
    }

    if constexpr ((Size & kDwordSize) != 0U) {
      copyNonTemporal<kDwordSize>(Dst.subspan(position).data(), Src.subspan(position).data());
    }

    offset += Size;
  }
}

/// @brief Clears a range that ends at an aligned address
///
/// The vectors come last, since it is the end of the range that is aligned.
DAKTLIB_ALWAYS_INLINE inline void clearAligned(dakt::span<dakt::byte> dst, usize size) {
  usize position = 0U;

  if ((size & kDwordSize) != 0U) {
    clearNonTemporal<kDwordSize>(dst.data());
    position += kDwordSize;
  }

  if ((size & kQwordSize) != 0U) {
    clearNonTemporal<kQwordSize>(dst.subspan(position).data());
    position += kQwordSize;
  }

  for (usize i = 0U; i < size / kVectorSize; i++) {
    clearNonTemporal<kVectorSize>(dst.subspan(position).data());
    position += kVectorSize;
  }
}

/// @brief Clears a range of a known size that ends at an aligned address
template <usize Size>
void padAligned(dakt::span<dakt::byte> dst,
                dakt::span<const SwvkDescriptor* const> /*descriptors*/,
                const SwvkDescriptorUpdateRange& range) {
  clearAligned(dst.subspan(range.dstOffset), Size);
}

/// @brief Clears a range of any size that ends at an aligned address
void padAlignedAnySize(dakt::span<dakt::byte> dst,
                       dakt::span<const SwvkDescriptor* const> /*descriptors*/,
                       const SwvkDescriptorUpdateRange& range) {
  clearAligned(dst.subspan(range.dstOffset), range.descriptorSize);
}

/// @brief An update function and the only descriptor or padding size it works for
struct SizedUpdateFn {
    uint32t                 size = 0U;
    SwvkDescriptorUpdateFn* fn   = nullptr;
};

constexpr auto kCopyFns    = dakt::to_array<SizedUpdateFn>({
 {  .size = 4U,   .fn = &copyAligned<4U>},
 {  .size = 8U,   .fn = &copyAligned<8U>},
 { .size = 16U,  .fn = &copyAligned<16U>},
 { .size = 24U,  .fn = &copyAligned<24U>},
 { .size = 32U,  .fn = &copyAligned<32U>},
 { .size = 48U,  .fn = &copyAligned<48U>},
 { .size = 64U,  .fn = &copyAligned<64U>},
 { .size = 96U,  .fn = &copyAligned<96U>},
 {.size = 128U, .fn = &copyAligned<128U>},
 {.size = 160U, .fn = &copyAligned<160U>},
 {.size = 192U, .fn = &copyAligned<192U>},
 {.size = 224U, .fn = &copyAligned<224U>},
 {.size = 256U, .fn = &copyAligned<256U>},
});

constexpr auto kPaddingFns = dakt::to_array<SizedUpdateFn>({
 { .size = 4U,  .fn = &padAligned<4U>},
 { .size = 8U,  .fn = &padAligned<8U>},
 {.size = 12U, .fn = &padAligned<12U>},
 {.size = 16U, .fn = &padAligned<16U>},
 {.size = 24U, .fn = &padAligned<24U>},
 {.size = 32U, .fn = &padAligned<32U>},
 {.size = 40U, .fn = &padAligned<40U>},
 {.size = 48U, .fn = &padAligned<48U>},
 {.size = 56U, .fn = &padAligned<56U>},
 {.size = 64U, .fn = &padAligned<64U>},
});

/// @returns The function for exactly @p size bytes, or @p fallback if there is none
auto findUpdateFn(dakt::span<const SizedUpdateFn> functions,
                  uint32t                         size,
                  SwvkDescriptorUpdateFn*         fallback) noexcept -> SwvkDescriptorUpdateFn* {
  for (const SizedUpdateFn& entry : functions) {
    if (entry.size == size) {
      return entry.fn;
    }
  }

  return fallback;
}

/// @brief Picks the function that copies descriptors
/// @param alignment Alignment of the first descriptor in the set, 0 at the start of the set
/// @param size Descriptor size
auto getCopyFn(uint32t alignment, uint32t size) noexcept -> SwvkDescriptorUpdateFn* {
  if (alignment >= kVectorSize || alignment >= size || alignment == 0U) {
    return findUpdateFn(kCopyFns, size, &copyGeneric);
  }

  return &copyGeneric;
}

/// @brief Picks the function that clears the space between descriptors
/// @param alignment Alignment of the end of the range
/// @param size Number of bytes to clear
auto getPaddingFn(uint32t alignment, uint32t size) noexcept -> SwvkDescriptorUpdateFn* {
  if (alignment >= kVectorSize || alignment >= size) {
    return findUpdateFn(kPaddingFns, size, &padAlignedAnySize);
  }

  return &padGeneric;
}

/// @returns Offset of the first byte after a range
constexpr auto rangeEnd(const SwvkDescriptorUpdateRange& range) noexcept -> uint32t {
  return range.dstOffset + (uint32t{range.descriptorSize} * range.descriptorCount);
}

/// @returns Whether resource descriptors of the given type can be null
constexpr auto hasNullDescriptor(VkDescriptorType type) noexcept -> bool {
  return type != VK_DESCRIPTOR_TYPE_SAMPLER && type != VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
}

} // namespace

SwvkDescriptorUpdateList::SwvkDescriptorUpdateList(
  SwvkDevice* device, uint32t setSize, dakt::span<const SwvkDescriptorUpdateInfo> descriptorInfos)
    : m_device(device) {
  // Concatenate update infos with view indices (if any) and sort by offset, so that we can more
  // easily process the list.
  using Entry = dakt::pair<uint32t, SwvkDescriptorUpdateInfo>;

  dakt::vector<Entry> list;
  list.reserve(descriptorInfos.size());

  for (const SwvkDescriptorUpdateInfo& info : descriptorInfos) {
    list.emplace_back(static_cast<uint32t>(list.size()), info);
  }

  dakt::ranges::sort(
    list, {}, [](const Entry& entry) noexcept -> uint32t { return entry.second.offset; });

  // Iterate over ranges and insert padding and copies as necessary, while merging ranges as best
  // we can. Skip buffers here as they will be written separately with an API call.
  SwvkDescriptorUpdateRange range;
  VkDescriptorType          rangeType = VK_DESCRIPTOR_TYPE_MAX_ENUM;

  for (const auto& [Index, Info] : list) {
    // Merge consecutive ranges of the same descriptor type
    bool canMerge =
      Info.descriptorType == rangeType && Index == uint32t{range.srcIndex} + range.descriptorCount;

    if (canMerge && range.descriptorCount > 1U) {
      canMerge = Info.offset == rangeEnd(range);
    }

    // If there is padding between descriptors of the same type for whatever reason, just
    // increase the amount of data we copy.
    if (canMerge && range.descriptorCount == 1U) {
      range.descriptorSize = static_cast<uint16t>(Info.offset - range.dstOffset);
    }

    if (canMerge) {
      range.descriptorCount += 1U;
    } else {
      addCopy(range);
      addPadding(rangeEnd(range), Info.offset);

      range = {
       .dstOffset       = static_cast<uint16t>(Info.offset),
       .srcIndex        = static_cast<uint16t>(Index),
       .descriptorCount = 1U,
       .descriptorSize  = static_cast<uint16t>(getDescriptorSize(Info.descriptorType)),
      };

      rangeType = Info.descriptorType;
    }
  }

  // Add final copy range and padding to ensure we fill entire cache lines and do not accidentally
  // read back memory during updates.
  addCopy(range);
  addPadding(rangeEnd(range), setSize);
}

void SwvkDescriptorUpdateList::addCopy(const SwvkDescriptorUpdateRange& range) {
  if (range.descriptorCount == 0U) {
    return;
  }

  m_entries.push_back({
   .range = range,
   .fn    = getCopyFn(offsetAlignment(range.dstOffset), range.descriptorSize),
  });
}

void SwvkDescriptorUpdateList::addPadding(uint32t loOffset, uint32t hiOffset) {
  if (loOffset >= hiOffset) {
    return;
  }

  const uint32t Size = hiOffset - loOffset;

  m_entries.push_back({
   .range =
     {
             .dstOffset       = static_cast<uint16t>(loOffset),
             .srcIndex        = 0U,
             .descriptorCount = 1U,
             .descriptorSize  = static_cast<uint16t>(Size),
             },
   .fn = getPaddingFn(offsetAlignment(hiOffset), Size),
  });
}

auto SwvkDescriptorUpdateList::getDescriptorSize(VkDescriptorType type) const -> uint32t {
  return m_device->getDescriptorProperties().getDescriptorTypeInfo(type).size;
}

SwvkDescriptorProperties::SwvkDescriptorProperties(SwvkDevice* device) {
  if (device->canUseDescriptorHeap()) {
    initDescriptorHeapProperties(device);
  } else if (device->canUseDescriptorBuffer()) {
    initDescriptorBufferProperties(device);
  }
}

void SwvkDescriptorProperties::initDescriptorHeapProperties(const SwvkDevice* device) {
  const auto& vkd = device->vkd();
  const auto& vki = device->adapter()->vki();

  // Query tight descriptor sizes for each type, but pad them out to the required alignment since
  // we have no use for the memory in between descriptors. This may still be useful on devices
  // where raw buffer descriptors are smaller than texel buffer descriptors.
  const VkPhysicalDeviceDescriptorHeapPropertiesEXT& properties =
    device->properties().extDescriptorHeap;

  const auto Types = dakt::to_array<dakt::pair<VkDescriptorType, VkDeviceSize>>({
   {             VK_DESCRIPTOR_TYPE_SAMPLER, properties.samplerDescriptorAlignment},
   {      VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,  properties.bufferDescriptorAlignment},
   {      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,  properties.bufferDescriptorAlignment},
   {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,   properties.imageDescriptorAlignment},
   {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,   properties.imageDescriptorAlignment},
   {       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,   properties.imageDescriptorAlignment},
   {       VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,   properties.imageDescriptorAlignment},
   {    VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,   properties.imageDescriptorAlignment},
  });

  for (const auto& [Type, Alignment] : Types) {
    const auto         Index = static_cast<usize>(Type);
    const VkDeviceSize Size =
      vki->vkGetPhysicalDeviceDescriptorSizeEXT(device->adapter()->handle(), Type);

    m_descriptor_types[Index] = {
     .size      = static_cast<uint16t>(align(Size, Alignment)),
     .alignment = static_cast<uint16t>(Alignment),
    };

    m_set_alignment = dakt::max(m_set_alignment, Alignment);

    if (hasNullDescriptor(Type)) {
      auto nullInfo =
        vk::makeStruct<VkResourceDescriptorInfoEXT>(VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT);
      nullInfo.type                        = Type;

      const VkHostAddressRangeEXT NullData = m_null_descriptors[Index].getHostAddressRange();
      vkd->vkWriteResourceDescriptorsEXT(vkd->device(), 1U, &nullInfo, &NullData);
    }
  }

  // Pad to full cache lines for better write patterns
  m_set_alignment = dakt::max<VkDeviceSize>(m_set_alignment, kCacheLineSize);

  logDescriptorProperties();
}

void SwvkDescriptorProperties::initDescriptorBufferProperties(const SwvkDevice* device) {
  const auto&                                          vkd = device->vkd();
  const VkPhysicalDeviceDescriptorBufferPropertiesEXT& properties =
    device->properties().extDescriptorBuffer;

  const auto Sizes = dakt::to_array<dakt::pair<VkDescriptorType, usize>>({
   {             VK_DESCRIPTOR_TYPE_SAMPLER,                  properties.samplerDescriptorSize},
   {      VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,      properties.robustUniformBufferDescriptorSize},
   {      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,      properties.robustStorageBufferDescriptorSize},
   {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, properties.robustUniformTexelBufferDescriptorSize},
   {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, properties.robustStorageTexelBufferDescriptorSize},
   {       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,             properties.sampledImageDescriptorSize},
   {       VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,             properties.storageImageDescriptorSize},
   {    VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,          properties.inputAttachmentDescriptorSize},
  });

  for (const auto& [Type, Size] : Sizes) {
    const auto Index          = static_cast<usize>(Type);

    // We don't get alignments from this extension
    m_descriptor_types[Index] = {.size = static_cast<uint16t>(Size), .alignment = 1U};

    if (hasNullDescriptor(Type)) {
      auto nullInfo =
        vk::makeStruct<VkDescriptorGetInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT);
      nullInfo.type = Type;

      vkd->vkGetDescriptorEXT(
        vkd->device(), &nullInfo, Size, m_null_descriptors[Index].descriptor.data());
    }
  }

  m_set_alignment =
    dakt::max<VkDeviceSize>(kCacheLineSize, properties.descriptorBufferOffsetAlignment);

  logDescriptorProperties();
}

void SwvkDescriptorProperties::logDescriptorProperties() {
  const auto Size = [this](VkDescriptorType type) noexcept -> uint16t {
    return getDescriptorTypeInfo(type).size;
  };

  Logger::info(str::format("Descriptor sizes (set alignment: ",
                           m_set_alignment,
                           ")",
                           "\n  Sampler              : ",
                           Size(VK_DESCRIPTOR_TYPE_SAMPLER),
                           "\n  Uniform buffer       : ",
                           Size(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER),
                           "\n  Storage buffer       : ",
                           Size(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
                           "\n  Uniform texel buffer : ",
                           Size(VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER),
                           "\n  Storage texel buffer : ",
                           Size(VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER),
                           "\n  Sampled image        : ",
                           Size(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE),
                           "\n  Storage image        : ",
                           Size(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
                           "\n  Input attachment     : ",
                           Size(VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT)));
}

DAKTLIB_END_NAMESPACE_SWVK
