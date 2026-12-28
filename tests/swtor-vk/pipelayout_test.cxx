/// @file pipelayout_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks descriptor set layouts, push data blocks and pipeline layouts on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_info.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

/// Every stage mask of the core graphics stages and compute
constexpr uint32t kStageMaskCount     = 64U;
constexpr uint32t kStageCount         = 6U;
constexpr uint32t kDwordSize          = 4U;

// Upstream's sizes. Descriptors, push data blocks and shader bindings are written to the shader
// cache as bytes; the others are hashed or kept in large arrays.
constexpr usize kShaderDescriptorSize = 16U;
constexpr usize kPushDataBlockSize    = 16U;
constexpr usize kLayoutKeySize        = 248U;
constexpr usize kBindingInfoSize      = 36U;

static_assert(sizeof(SwvkAccessOp) == 2U);
static_assert(sizeof(SwvkBindingInfo) == kBindingInfoSize);
static_assert(sizeof(SwvkShaderDescriptor) == kShaderDescriptorSize);
static_assert(sizeof(SwvkPushDataBlock) == kPushDataBlockSize);
static_assert(sizeof(SwvkDescriptorSetLayoutBinding) == 4U);
static_assert(sizeof(SwvkPipelineLayoutVaBinding) == 4U);
static_assert(sizeof(SwvkShaderBinding) == 4U);
static_assert(sizeof(SwvkPipelineLayoutKey) == kLayoutKeySize);

static_assert(static_cast<uint32t>(SwvkPipelineLayoutFlag::kUsesSamplerHeap) == 1U);
static_assert(static_cast<uint32t>(SwvkDescriptorFlag::kUniformBuffer) == 1U);
static_assert(static_cast<uint32t>(SwvkDescriptorFlag::kMultisampled) == 2U);
static_assert(static_cast<uint32t>(SwvkDescriptorFlag::kPushData) == 4U);

// Layout keys are container keys, builders are returned by value; the objects that own Vulkan
// handles or are pointed at stay where they are
static_assert(dakt::is_nothrow_move_constructible_v<SwvkDescriptorSetLayoutKey>);
static_assert(dakt::is_copy_constructible_v<SwvkDescriptorSetLayoutKey>);
static_assert(dakt::is_trivially_copyable_v<SwvkPipelineLayoutKey>);
static_assert(dakt::is_nothrow_move_constructible_v<SwvkPipelineLayoutBuilder>);
static_assert(dakt::is_copy_assignable_v<SwvkPipelineLayoutBuilder>);
static_assert(!dakt::is_move_constructible_v<SwvkDescriptorSetLayout>);
static_assert(!dakt::is_move_constructible_v<SwvkPipelineLayout>);
static_assert(!dakt::is_move_constructible_v<SwvkShaderBindingMap>);
static_assert(!dakt::is_move_constructible_v<SwvkPipelineBindings>);

void checkAccessOp(test::Checker& checker) {
  constexpr uint16t kConstant = 0x0ABCU;
  constexpr uint16t kStoreUi  = 0xABCEU;
  constexpr uint16t kTooLarge = 0xFABCU;

  // Type in the low four bits
  constexpr uint16t kLoad     = 0x0009U;
  constexpr uint16t kStoreSi  = 0x000FU;

  static_assert(SwvkAccessOp().op == 0U);
  static_assert(SwvkAccessOp(SwvkAccessOpType::kLoad).op == kLoad);
  static_assert(SwvkAccessOp(SwvkAccessOpType::kStoreSi).op == kStoreSi);
  static_assert(SwvkAccessOp(SwvkAccessOpType::kStoreUi, kConstant).op == kStoreUi);

  const SwvkAccessOp Store(SwvkAccessOpType::kStoreUi, kConstant);

  checker.check(static_cast<uint32t>(Store) == kStoreUi, "access op converts to its bits");
  checker.check(SwvkAccessOp(SwvkAccessOpType::kStoreUi, kTooLarge) == Store,
                "the constant is cut to 12 bits");
  checker.check(Store != SwvkAccessOp(SwvkAccessOpType::kStoreUi), "the constant is compared");
  checker.check(SwvkAccessOp(SwvkAccessOpType::kNone) == SwvkAccessOp(), "no access op is zero");
}

/// @brief Dirty tracking against a model with one stage mask per descriptor class
void checkDescriptorState(test::Checker& checker) {
  constexpr uint32t kClassCount = 4U;
  constexpr uint32t kClassBits  = 8U;

  // In the order of the class bits: buffer, view, sampler, address
  using Model                   = dakt::array<uint32t, kClassCount>;

  const auto Matches = [&checker](const SwvkDescriptorState& state, const Model& model) -> void {
    const auto [Buffer, View, Sampler, Va] = model;

    for (uint32t mask = 0U; mask < kStageMaskCount; mask++) {
      const bool bSampler = (Sampler & mask) != 0U;
      const bool bVa      = (Va & mask) != 0U;
      const bool bAny     = ((Buffer | View | Sampler | Va) & mask) != 0U;

      checker.check(state.hasDirtyResources(mask) == bAny, "dirty resources");
      checker.check(state.hasDirtySamplers(mask) == bSampler, "dirty samplers");
      checker.check(state.hasDirtyVas(mask) == bVa, "dirty addresses");
    }

    for (uint32t classes = 0U; classes < (1U << kClassCount); classes++) {
      uint32t classMask = 0U;
      uint32t expected  = 0U;

      for (uint32t i = 0U; i < kClassCount; i++) {
        if ((classes & (1U << i)) != 0U) {
          classMask |= 1U << (i * kClassBits);
          expected  |= model[i];
        }
      }

      checker.check(state.getDirtyStageMask(classMask) == expected, "dirty stage mask");
    }
  };

  constexpr uint32t kFragmentInAll = 0x10101010U;
  static_assert(
    SwvkDescriptorState::computeMask(VK_SHADER_STAGE_FRAGMENT_BIT, SwvkDescriptorClass::kAll)
    == kFragmentInAll);

  Matches(SwvkDescriptorState(), {});

  for (uint32t first = 0U; first < kStageMaskCount; first++) {
    // Any other mask, different for each value of the first
    constexpr uint32t   kStep  = 37U;
    const uint32t       Second = (first * kStep) % kStageMaskCount;

    SwvkDescriptorState state;
    state.dirtyBuffers(first);
    Matches(state, {first, 0U, 0U, first});

    state.dirtyViews(Second);
    Matches(state, {first, Second, 0U, first | Second});

    state.dirtySamplers(first);
    Matches(state, {first, Second, first, first | Second});

    state.clearStages(Second);
    const uint32t Rest = first & ~Second;
    Matches(state, {Rest, 0U, Rest, Rest});

    state.dirtyStages(Second);
    const uint32t All = Rest | Second;
    Matches(state, {All, Second, All, All});
  }
}

constexpr uint32t            kSet         = 3U;
constexpr uint32t            kBinding     = 0x1234U;
constexpr uint32t            kResource    = 0x0456U;
constexpr uint32t            kArraySize   = 5U;
constexpr uint32t            kBlockOffset = 0x0078U;

constexpr VkShaderStageFlags kVs          = VK_SHADER_STAGE_VERTEX_BIT;
constexpr VkShaderStageFlags kFs          = VK_SHADER_STAGE_FRAGMENT_BIT;
constexpr VkShaderStageFlags kCs          = VK_SHADER_STAGE_COMPUTE_BIT;

/// @brief Binding info with a different value in every member
auto makeBinding(VkDescriptorType type) -> SwvkBindingInfo {
  SwvkBindingInfo info;
  info.set             = kSet;
  info.binding         = kBinding;
  info.resourceIndex   = kResource;
  info.descriptorType  = type;
  info.descriptorCount = kArraySize;
  info.viewType        = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  info.access          = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  info.flags           = SwvkDescriptorFlag::kMultisampled | SwvkDescriptorFlag::kPushData;
  info.accessOp        = SwvkAccessOp(SwvkAccessOpType::kUMax);
  info.blockOffset     = kBlockOffset;
  return info;
}

void checkShaderDescriptor(test::Checker& checker) {
  const SwvkShaderDescriptor Descriptor(makeBinding(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), kFs);

  checker.check(Descriptor.getDescriptorType() == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, "type");
  checker.check(Descriptor.getDescriptorCount() == kArraySize, "array size");
  checker.check(Descriptor.getStageMask() == kFs, "stages");
  checker.check(Descriptor.getResourceIndex() == kResource, "resource index");
  checker.check(Descriptor.getViewType() == VK_IMAGE_VIEW_TYPE_2D_ARRAY, "view type");
  checker.check(Descriptor.getAccess() == (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT),
                "access");
  checker.check(Descriptor.getAccessOp() == SwvkAccessOp(SwvkAccessOpType::kUMax), "access op");
  checker.check(Descriptor.getSet() == kSet, "set");
  checker.check(Descriptor.getBinding() == kBinding, "binding");
  checker.check(Descriptor.getBlockOffset() == kBlockOffset, "block offset");
  checker.check(Descriptor.getArrayIndex() == 0U, "array index");
  checker.check(
    Descriptor.isMultisampled() && !Descriptor.isUniformBuffer() && !Descriptor.usesDescriptor(),
    "flags");

  // The bytes that upstream writes to the shader cache, on a little-endian host
  constexpr dakt::array<uint8t, kShaderDescriptorSize> kBytes = {
   0x07U,
   0x10U,
   0x56U,
   0x04U, // type, stages, resource index
   0x05U,
   0x60U,
   0x08U,
   0x00U, // view type, access, access op
   0x06U,
   0x03U,
   0x34U,
   0x12U, // flags, set, binding
   0x00U,
   0x05U,
   0x78U,
   0x00U, // array index, array size, block offset
  };
  checker.check(dakt::bit_cast<dakt::array<uint8t, kShaderDescriptorSize>>(Descriptor) == kBytes,
                "descriptor bytes match upstream");

  const SwvkShaderDescriptor NoImage(SwvkBindingInfo(), kVs);
  checker.check(NoImage.getViewType() == VK_IMAGE_VIEW_TYPE_MAX_ENUM, "no view type");
  checker.check(NoImage.getDescriptorCount() == 1U && NoImage.usesDescriptor(), "default info");
  checker.check(SwvkShaderDescriptor().getDescriptorCount() == 0U, "default descriptor");

  const SwvkShaderDescriptor Remapped = Descriptor.remapBinding(1U, 2U);
  checker.check(Remapped.getSet()
                  == 1U
                  && Remapped.getBinding()
                  == 2U
                  && Remapped.getResourceIndex()
                  == kResource
                  && Remapped.getDescriptorCount()
                  == kArraySize,
                "remapped binding");

  SwvkShaderDescriptor moved = Descriptor;
  moved.setBlockOffset(kArraySize);
  checker.check(moved.getBlockOffset() == kArraySize, "changed block offset");
}

void checkArrayElements(test::Checker& checker) {
  using Entry                          = dakt::pair<VkDescriptorType, uint32t>;

  // Push data sizes of one element: a sampler index, an address, or nothing
  const dakt::array<Entry, 5U> Entries = {
   {
    {VK_DESCRIPTOR_TYPE_SAMPLER, 2U},
    {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8U},
    {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8U},
    {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 0U},
    {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 0U},
    }
  };

  for (const auto& [Type, Size] : Entries) {
    const SwvkShaderDescriptor Descriptor(makeBinding(Type), kFs);
    checker.check(Descriptor.getBlockEntrySize() == Size, "push data element size");

    for (uint32t i = 0U; i < kArraySize; i++) {
      const SwvkShaderDescriptor Element = Descriptor.getArrayElement(i);

      checker.check(Element.getArrayIndex()
                      == i
                      && Element.getDescriptorCount()
                      == 1U
                      && Element.getResourceIndex()
                      == kResource
                      + i
                      && Element.getBlockOffset()
                      == kBlockOffset
                      + (i * Size)
                      && Element.getBinding()
                      == kBinding,
                    "array element");

      // Upstream takes the index relative to the element it is called on
      const SwvkShaderDescriptor Next = Element.getArrayElement(i + 1U);
      checker.check(Next.getArrayIndex() == 1U && Next.getResourceIndex() == kResource + i + 1U,
                    "array element of an array element");
    }
  }
}

/// @brief Sort order: stages, type, set, binding, then offset plus array index
void checkOrder(test::Checker& checker) {
  constexpr uint32t kMaxOffset = 0xFFFFU;

  SwvkBindingInfo   low;
  low.descriptorType                                 = VK_DESCRIPTOR_TYPE_SAMPLER;

  SwvkBindingInfo offset                             = low;
  offset.blockOffset                                 = kMaxOffset;

  SwvkBindingInfo binding                            = low;
  binding.binding                                    = 2U;

  SwvkBindingInfo set                                = low;
  set.set                                            = 1U;

  SwvkBindingInfo type                               = low;
  type.descriptorType                                = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;

  // Each one is larger than the one before because of a more significant member
  const dakt::array<SwvkShaderDescriptor, 6U> Sorted = {
   SwvkShaderDescriptor(low, kVs),
   SwvkShaderDescriptor(offset, kVs),
   SwvkShaderDescriptor(binding, kVs),
   SwvkShaderDescriptor(set, kVs),
   SwvkShaderDescriptor(type, kVs),
   SwvkShaderDescriptor(low, kFs),
  };

  for (usize i = 0U; i < Sorted.size(); i++) {
    for (usize j = 0U; j < Sorted.size(); j++) {
      checker.check(Sorted[i].lt(Sorted[j]) == (i < j), "descriptor order");
    }
  }

  // The members that are not part of the key
  SwvkBindingInfo other = low;
  other.resourceIndex   = kResource;
  other.access          = VK_ACCESS_SHADER_READ_BIT;
  other.descriptorCount = kArraySize;
  const SwvkShaderDescriptor Other(other, kVs);
  checker.check(!Other.lt(Sorted[0U]) && !Sorted[0U].lt(Other), "equal sort keys");

  // An array index on top of the largest offset carries into the binding, as upstream
  SwvkShaderDescriptor carried = Other.getArrayElement(1U);
  carried.setBlockOffset(kMaxOffset);

  SwvkBindingInfo next = low;
  next.binding         = 1U;
  const SwvkShaderDescriptor Next(next, kVs);
  checker.check(!carried.lt(Next) && !Next.lt(carried), "offset overflow in the sort key");
}

void checkPushDataBlock(test::Checker& checker) {
  constexpr uint32t           kOffset    = 32U;
  constexpr uint32t           kSize      = 40U;
  constexpr uint32t           kAlignment = 8U;
  constexpr uint64t           kMask      = 0x0000'0002'0000'0305ULL;

  constexpr SwvkPushDataBlock kBlock(kFs, kOffset, kSize, kAlignment, kMask);

  static_assert(kBlock.getStageMask() == kFs);
  static_assert(kBlock.getOffset() == kOffset);
  static_assert(kBlock.getSize() == kSize);
  static_assert(kBlock.getAlignment() == kAlignment);
  static_assert(kBlock.getResourceDwordMask() == kMask);
  static_assert(!kBlock.isEmpty() && !kBlock.isShared());
  static_assert(SwvkPushDataBlock().isEmpty());
  static_assert(SwvkPushDataBlock(kVs | kFs, 0U, 4U, 4U, 0U).isShared());

  constexpr SwvkPushDataBlock kNoStages(kOffset, kSize, kAlignment, kMask);
  static_assert(kNoStages.getStageMask() == 0U && !kNoStages.isShared());
  static_assert(kNoStages.eq(SwvkPushDataBlock(0U, kOffset, kSize, kAlignment, kMask)));

  // The bytes that upstream writes to the shader cache, on a little-endian host
  constexpr dakt::array<uint8t, kPushDataBlockSize> kBytes = {
   0x10U,
   0x00U,
   0x08U,
   0x00U, // stages, alignment
   0x20U,
   0x00U,
   0x28U,
   0x00U, // offset, size
   0x05U,
   0x03U,
   0x00U,
   0x00U, // resource mask
   0x02U,
   0x00U,
   0x00U,
   0x00U,
  };
  checker.check(dakt::bit_cast<dakt::array<uint8t, kPushDataBlockSize>>(kBlock) == kBytes,
                "push data block bytes match upstream");

  SwvkHashState expected;
  expected.add(kFs);
  expected.add(kAlignment);
  expected.add(kOffset);
  expected.add(kSize);
  expected.add(kMask);
  checker.check(kBlock.hash() == expected.value(), "push data block hash matches upstream");

  const dakt::array<SwvkPushDataBlock, 5U> Different = {
   SwvkPushDataBlock(kVs, kOffset, kSize, kAlignment, kMask),
   SwvkPushDataBlock(kFs, 0U, kSize, kAlignment, kMask),
   SwvkPushDataBlock(kFs, kOffset, kOffset, kAlignment, kMask),
   SwvkPushDataBlock(kFs, kOffset, kSize, 4U, kMask),
   SwvkPushDataBlock(kFs, kOffset, kSize, kAlignment, 0U),
  };

  checker.check(kBlock.eq(kBlock), "equal push data blocks");

  for (const SwvkPushDataBlock& other : Different) {
    checker.check(!kBlock.eq(other) && kBlock.hash() != other.hash(),
                  "every member of a push data block is compared");
  }

  constexpr uint32t kNewOffset = 72U;
  constexpr uint32t kNewSize   = 24U;
  SwvkPushDataBlock moved      = kBlock;
  moved.rebase(kNewOffset, kNewSize);
  checker.check(moved.getOffset()
                  == kNewOffset
                  && moved.getSize()
                  == kNewSize
                  && moved.getResourceDwordMask()
                  == kMask,
                "rebased block");

  SwvkPushDataBlock absolute(kFs, kDwordSize, kSize, kAlignment, 1U);
  absolute.makeAbsolute();
  checker.check(absolute.getOffset()
                  == 0U
                  && absolute.getSize()
                  == kSize
                  + kDwordSize
                  && absolute.getResourceDwordMask()
                  == (1U << kDwordSize),
                "absolute block, with the mask shifted by bytes as upstream");
}

/// @brief Merged blocks cover both ranges and keep every resource bit at its absolute dword
void checkPushDataMerge(test::Checker& checker) {
  constexpr uint32t kDwords     = 12U;
  constexpr uint32t kMaskFactor = 0x9E3779B1U;

  const auto Merge = [&checker](const SwvkPushDataBlock& a, const SwvkPushDataBlock& b) -> void {
    SwvkPushDataBlock merged = a;
    merged.merge(b);

    const uint32t Alignment = dakt::max(a.getAlignment(), b.getAlignment());
    const uint32t Start     = a.isEmpty() ? b.getOffset() : dakt::min(a.getOffset(), b.getOffset());
    const uint32t End       = dakt::max(a.getOffset() + a.getSize(), b.getOffset() + b.getSize());

    // Only the size is aligned, not the end
    uint32t size            = End - Start;

    while (size % Alignment != 0U) {
      size += 1U;
    }

    const uint64t Absolute = (a.getResourceDwordMask() << (a.getOffset() / kDwordSize))
                             | (b.getResourceDwordMask() << (b.getOffset() / kDwordSize));

    checker.check(merged.getStageMask() == (a.getStageMask() | b.getStageMask()), "stages");
    checker.check(merged.getAlignment() == Alignment, "alignment");
    checker.check(merged.getOffset() == Start, "offset");
    checker.check(merged.getSize() == size, "size");
    checker.check(merged.getResourceDwordMask() == Absolute >> (Start / kDwordSize), "mask");
  };

  uint32t bits = 1U;

  for (uint32t offsetA = 0U; offsetA < kDwords; offsetA++) {
    for (uint32t offsetB = 0U; offsetB < kDwords; offsetB++) {
      for (uint32t sizeA = 0U; sizeA < kDwords; sizeA++) {
        for (uint32t sizeB = 1U; sizeB < kDwords; sizeB++) {
          bits                *= kMaskFactor;

          const uint64t MaskA  = bits & ((1U << sizeA) - 1U);
          const uint64t MaskB  = (bits >> bit::kBitsPerWord) & ((1U << sizeB) - 1U);

          // An empty block is a default one, which is how merging starts
          const SwvkPushDataBlock A =
            sizeA != 0U
              ? SwvkPushDataBlock(kVs, offsetA * kDwordSize, sizeA * kDwordSize, kDwordSize, MaskA)
              : SwvkPushDataBlock();
          const SwvkPushDataBlock B(
            kFs, offsetB * kDwordSize, sizeB * kDwordSize, 2U * kDwordSize, MaskB);

          Merge(A, B);

          if (sizeA != 0U) {
            Merge(B, A);
          }
        }
      }
    }
  }
}

/// @brief Where the push data of each stage is, for every stage mask
void checkPushDataPlacement(test::Checker& checker) {
  // Offsets of the shared block and of vertex, hull, domain, geometry and fragment data
  constexpr dakt::array<uint32t, kStageCount> kOffsets        = {0U, 32U, 72U, 112U, 152U, 192U};

  constexpr uint32t                           kComputeSize    = 240U;
  constexpr uint32t                           kFragmentSize   = 48U;
  constexpr uint32t                           kSharedSize     = 32U;
  constexpr uint32t                           kStageSize      = 40U;
  constexpr uint32t                           kGraphicsStages = 5U;

  for (uint32t i = 0U; i < kStageCount; i++) {
    checker.check(SwvkPushDataBlock::computeBlockOffsetForIndex(i) == kOffsets[i],
                  "block offset for index");
  }

  for (uint32t mask = 0U; mask < kStageMaskCount; mask++) {
    uint32t index = 0U;

    for (uint32t i = 0U; i < kGraphicsStages; i++) {
      if (mask == (1U << i)) {
        index = i + 1U;
      }
    }

    uint32t size = dakt::popcount(mask) > 1 ? kSharedSize : kStageSize;

    if ((mask & kCs) != 0U) {
      size = kComputeSize;
    } else if (mask == kFs) {
      size = kFragmentSize;
    }

    checker.check(SwvkPushDataBlock::computeIndex(mask) == index, "block index");
    checker.check(SwvkPushDataBlock::computeBlockOffsetForStage(mask) == kOffsets[index],
                  "block offset for stage");
    checker.check(SwvkPushDataBlock::computeBlockSizeForStage(mask) == size, "block size");
  }
}

void checkSmallBindings(test::Checker& checker) {
  constexpr uint32t                    kCount = 0x0203U;

  const SwvkDescriptorSetLayoutBinding Binding(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kCount, kFs);
  constexpr usize                      kSetBindingHash = 0x0203'1003U;
  checker.check(Binding.getDescriptorType()
                  == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                  && Binding.getDescriptorCount()
                  == kCount
                  && Binding.getStageMask()
                  == kFs,
                "set layout binding");
  checker.check(Binding.hash() == kSetBindingHash, "set layout binding hash");
  checker.check(Binding.eq(Binding)
                  && !Binding.eq({VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kCount, kFs})
                  && !Binding.eq({VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1U, kFs})
                  && !Binding.eq({VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kCount, kVs}),
                "set layout binding equality");

  const SwvkShaderDescriptor           Descriptor(makeBinding(VK_DESCRIPTOR_TYPE_SAMPLER), kVs);
  const SwvkDescriptorSetLayoutBinding FromDescriptor(Descriptor);
  checker.check(FromDescriptor.eq({VK_DESCRIPTOR_TYPE_SAMPLER, kArraySize, kVs}),
                "set layout binding of a descriptor");
  checker.check(SwvkDescriptorSetLayoutBinding().getDescriptorCount() == 0U,
                "default set layout binding");

  constexpr SwvkPipelineLayoutVaBinding kVa     = {.binding = 0x0102U, .vaOffset = 0x0304U};
  constexpr usize                       kVaHash = 0x0304'0102U;
  static_assert(kVa.hash() == kVaHash);
  static_assert(kVa.eq(kVa) && !kVa.eq({}));

  const SwvkShaderBinding Shader(kFs, kSet, kBinding);
  constexpr usize         kShaderHash = 0x1234'0310U;
  checker.check(
    Shader.getStageMask() == kFs && Shader.getSet() == kSet && Shader.getBinding() == kBinding,
    "shader binding");
  checker.check(Shader.hash() == kShaderHash, "shader binding hash");
  checker.check(dakt::bit_cast<uint32t>(Shader) == kShaderHash, "shader binding bytes");
  checker.check(Shader.eq(Shader)
                  && !Shader.eq({kVs, kSet, kBinding})
                  && !Shader.eq({kFs, 0U, kBinding})
                  && !Shader.eq({kFs, kSet, 0U}),
                "shader binding equality");
}

/// @brief Stands in for a set layout, of which the key only uses the address
struct SetLayoutAddress {
    alignas(SwvkDescriptorSetLayout) dakt::byte storage{};

    [[nodiscard]] auto get() const -> const SwvkDescriptorSetLayout* {
      return static_cast<const SwvkDescriptorSetLayout*>(static_cast<const void*>(&storage));
    }
};

void checkLayoutKey(test::Checker& checker) {
  constexpr uint32t      kBlockSize = 16U;
  constexpr uint32t      kFsIndex   = 5U;

  const SetLayoutAddress First;
  const SetLayoutAddress Second;

  const dakt::array      Sets   = {First.get(), Second.get()};
  const dakt::array      Blocks = {
   SwvkPushDataBlock(kVs | kFs, 0U, kBlockSize, kDwordSize, 0U),
   SwvkPushDataBlock(kFs, kBlockSize, kBlockSize, kDwordSize, 3U),
   SwvkPushDataBlock(kVs, 0U, 0U, kDwordSize, 0U),
  };
  const dakt::array VaBindings = {
   SwvkShaderDescriptor(makeBinding(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER), kFs),
  };

  constexpr auto              kType = SwvkPipelineLayoutType::kMerged;
  constexpr auto              kFlag = SwvkPipelineLayoutFlag::kUsesSamplerHeap;

  const SwvkPipelineLayoutKey Key(kType, kFlag, kVs | kFs, Blocks, Sets, VaBindings);

  checker.check(Key.getType() == kType && Key.getFlags().test(kFlag), "layout type and flags");
  checker.check(Key.getStageMask() == (kVs | kFs), "layout stages");
  checker.check(Key.getPushDataMask() == ((1U << kFsIndex) | 1U), "empty blocks are left out");
  checker.check(Key.getPushDataBlock(0U).eq(Blocks[0U])
                  && Key.getPushDataBlock(kFsIndex).eq(Blocks[1U]),
                "layout push data");
  checker.check(Key.getDescriptorSetCount()
                  == 2U
                  && Key.getDescriptorSetLayout(0U)
                  == First.get()
                  && Key.getDescriptorSetLayout(1U)
                  == Second.get(),
                "layout sets");
  checker.check(Key.computeDescriptorSetMask() == 3U, "layout set mask");
  checker.check(Key.getVaBindingCount()
                  == 1U
                  && Key.getVaBinding(0U).binding
                  == kBinding
                  && Key.getVaBinding(0U).vaOffset
                  == kBlockOffset,
                "layout address bindings");

  // The hash upstream computes
  SwvkHashState expected;
  expected.add(1U);
  expected.add(1U);
  expected.add(kVs | kFs);
  expected.add(Key.getPushDataMask());
  expected.add(2U);
  expected.add(1U);
  expected.add(Blocks[0U].hash());
  expected.add(Blocks[1U].hash());
  expected.add(dakt::bit_cast<uintptrt>(First.get()));
  expected.add(dakt::bit_cast<uintptrt>(Second.get()));
  expected.add(Key.getVaBinding(0U).hash());
  checker.check(Key.hash() == expected.value(), "layout key hash matches upstream");

  // The same key, built step by step
  SwvkPipelineLayoutKey steps(kType, {});
  steps.setFlags(kFlag);
  steps.addStages(kVs);
  steps.addStages(kFs);
  steps.addPushData(Blocks[1U]);
  steps.addPushData(Blocks[0U]);
  steps.addVaBinding(VaBindings[0U]);
  checker.check(!steps.eq(Key), "the sets are part of the key");
  steps.setDescriptorSetLayouts(Sets);
  checker.check(steps.eq(Key) && steps.hash() == Key.hash(), "key built in steps");

  // One difference at a time
  dakt::vector<SwvkPipelineLayoutKey> keys;
  keys.push_back(Key);
  keys.emplace_back();
  keys.emplace_back(kType, SwvkPipelineLayoutFlags());
  keys.emplace_back(SwvkPipelineLayoutType::kBuiltIn, kFlag);
  keys.emplace_back(
    SwvkPipelineLayoutType::kIndependent, kFlag, kVs | kFs, Blocks, Sets, VaBindings);

  const dakt::array Swapped = {Second.get(), First.get()};
  keys.push_back(Key);
  keys.back().setDescriptorSetLayouts(Swapped);

  keys.push_back(Key);
  keys.back().addStages(VK_SHADER_STAGE_GEOMETRY_BIT);

  keys.push_back(Key);
  keys.back().addPushData(SwvkPushDataBlock(kFs, kBlockSize, kBlockSize, 2U * kDwordSize, 0U));

  keys.push_back(Key);
  keys.back().addVaBinding(VaBindings[0U]);

  keys.push_back(steps);
  SwvkShaderDescriptor otherOffset = VaBindings[0U];
  otherOffset.setBlockOffset(0U);
  keys.back() =
    SwvkPipelineLayoutKey(kType, kFlag, kVs | kFs, Blocks, Sets, dakt::span(&otherOffset, 1U));

  for (usize i = 0U; i < keys.size(); i++) {
    for (usize j = 0U; j < keys.size(); j++) {
      checker.check(keys[i].eq(keys[j]) == (i == j), "different layout keys");
    }
  }

  dakt::unordered_set<SwvkPipelineLayoutKey, SwvkHash, SwvkEq> set(keys.begin(), keys.end());
  set.insert(steps);
  checker.check(set.size() == keys.size(), "works as an unordered container key");

  // Fewer sets than before: the rest is reset. Sets may be null.
  const dakt::array<const SwvkDescriptorSetLayout*, 2U> OnlySecond = {nullptr, Second.get()};
  steps.setDescriptorSetLayouts(OnlySecond);
  checker.check(steps.getDescriptorSetCount() == 2U && steps.computeDescriptorSetMask() == 2U,
                "null set");
  steps.setDescriptorSetLayouts(dakt::span(Sets).first(1U));
  checker.check(steps.getDescriptorSetCount()
                  == 1U
                  && steps.computeDescriptorSetMask()
                  == 1U
                  && steps.getDescriptorSetLayout(1U)
                  == nullptr,
                "single set");
}

void checkAddressBindingLimit(test::Checker& checker) {
  constexpr usize            kMaxVaBindings = kMaxTotalPushDataSize / sizeof(VkDeviceAddress);

  const SwvkShaderDescriptor Descriptor(makeBinding(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER), kVs);
  SwvkPipelineLayoutKey      key;

  for (usize i = 0U; i < kMaxVaBindings; i++) {
    key.addVaBinding(Descriptor);
  }

  bool thrown = false;

  try {
    key.addVaBinding(Descriptor);
  } catch (const dakt::out_of_range&) {
    thrown = true;
  }

  checker.check(thrown && key.getVaBindingCount() == kMaxVaBindings,
                "more addresses than fit in push data");
}

/// @brief The parts of the containers that are available without the source file
void checkEmptyContainers(test::Checker& checker) {
  const SwvkDescriptorSetLayoutKey SetKey;
  checker.check(SetKey.getBindingCount() == 0U, "empty set layout key");

  const SwvkPipelineLayoutBuilder Builder;
  checker.check(Builder.getStageMask()
                  == 0U
                  && Builder.getPushDataMask()
                  == 0U
                  && Builder.getPushDataBlock(0U).isEmpty()
                  && Builder.getBindings().empty()
                  && Builder.getSamplerHeapBindingCount()
                  == 0U
                  && Builder.getSpecDataBindingCount()
                  == 0U,
                "empty layout builder");

  const SwvkGlobalPipelineBarrier Barrier;
  checker.check(Barrier.stages == 0U && Barrier.access == 0U, "empty barrier");
}

namespace fake = test::fake::descriptor;

using fake::Model;
using test::fake::driver;

// Descriptor sizes and alignments of the fake device. The sizes of image descriptors differ in
// their alignment, and the one of storage images is not a power of two.
constexpr uint32t kSmallDescriptor       = 16U;
constexpr uint32t kTexelDescriptor       = 32U;
constexpr uint32t kSampledDescriptor     = 64U;
constexpr uint32t kStorageDescriptor     = 96U;
constexpr uint32t kBufferSetAlignment    = 128U;
/// Largest descriptor alignment, rounded up to a cache line
constexpr uint32t      kHeapSetAlignment = 64U;

constexpr usize        kSpecDataSize     = kMaxNumSpecConstants * sizeof(uint32t);

constexpr VkDeviceSize kReservedSize     = 0x4'0000U;

/// @brief A device on the fake driver
struct Setup {
    explicit Setup(Model      model,
                   bool       pipelineLibraries = false,
                   VkDriverId driverId          = VK_DRIVER_ID_MESA_RADV) {
      auto& info                 = test::fake::descriptor_info::state();
      info.samplerAlignment      = kSmallDescriptor;
      info.bufferAlignment       = kSmallDescriptor;
      info.imageAlignment        = kTexelDescriptor;
      info.bufferOffsetAlignment = kBufferSetAlignment;

      const auto SetSize         = [&info](VkDescriptorType type, uint32t size) -> void {
        info.sizes[static_cast<usize>(type)] = size;
      };

      SetSize(VK_DESCRIPTOR_TYPE_SAMPLER, kSmallDescriptor);
      SetSize(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSmallDescriptor);
      SetSize(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSmallDescriptor);
      SetSize(VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, kTexelDescriptor);
      SetSize(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSampledDescriptor);
      SetSize(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kStorageDescriptor);

      test::fake::Device physical;
      physical.driverId = driverId;
      fake::useModel(physical, model, pipelineLibraries);
      driver().devices                = {physical};

      const Rc<SwvkInstance> Instance = makeRc<SwvkInstance>(
        SwvkInstanceFlag::kClientApiIsD3D9, &test::fake::descriptor_info::getInstanceProcAddr);
      device = Instance->enumAdapters(0U)->createDevice();
    }

    Rc<SwvkDevice> device;
};

/// @brief Creates layouts the way the pipeline manager does
class TestFactory final : public SwvkPipelineLayoutFactory {

  public:
    TestFactory(SwvkDevice* device, const SwvkPipelineLayoutGlobals& globals)
        : m_device(device)
        , m_globals(globals) {}

    [[nodiscard]] auto createDescriptorSetLayout(const SwvkDescriptorSetLayoutKey& key)
      -> const SwvkDescriptorSetLayout* override {
      return &m_set_layouts.try_emplace(key, m_device, key).first->second;
    }

    [[nodiscard]] auto createPipelineLayout(const SwvkPipelineLayoutKey& key)
      -> const SwvkPipelineLayout* override {
      return &m_pipeline_layouts.try_emplace(key, m_device, key, m_globals).first->second;
    }

  private:
    SwvkDevice*               m_device;
    SwvkPipelineLayoutGlobals m_globals;

    // Pipeline layouts refer to set layouts, so they are destroyed first
    dakt::unordered_map<SwvkDescriptorSetLayoutKey, SwvkDescriptorSetLayout, SwvkHash, SwvkEq>
      m_set_layouts;
    dakt::unordered_map<SwvkPipelineLayoutKey, SwvkPipelineLayout, SwvkHash, SwvkEq>
      m_pipeline_layouts;
};

/// @returns The message of the @ref SwvkError that @p fn throws, or an empty string
template <typename Fn> auto errorOf(const Fn& fn) -> dakt::string {
  try {
    fn();
  } catch (const SwvkError& error) {
    return error.msg();
  }

  return {};
}

auto makeSetKey(dakt::initializer_list<SwvkDescriptorSetLayoutBinding> bindings)
  -> SwvkDescriptorSetLayoutKey {
  SwvkDescriptorSetLayoutKey key;

  for (const SwvkDescriptorSetLayoutBinding& binding : bindings) {
    key.add(binding);
  }

  return key;
}

/// @returns A key with arrays, a binding without descriptors, and types of every size
auto mixedSetKey() -> SwvkDescriptorSetLayoutKey {
  return makeSetKey({
   {      VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2U,       kVs},
   {       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U,       kFs},
   {       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 0U,       kFs},
   {       VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2U,       kFs},
   {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1U, kVs | kFs},
  });
}

void checkSetLayoutKey(test::Checker& checker) {
  SwvkDescriptorSetLayoutKey           key;
  const SwvkDescriptorSetLayoutBinding First(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2U, kFs);
  const SwvkDescriptorSetLayoutBinding Second(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1U, kVs);

  checker.check(key.hash() == SwvkHashState().value(), "hash of an empty set layout key");
  checker.check(key.add(First) == 0U && key.add(Second) == 1U && key.getBindingCount() == 2U,
                "binding indices");
  checker.check(key.getBinding(0U).eq(First) && key.getBinding(1U).eq(Second), "bindings");

  SwvkHashState expected;
  expected.add(First.hash());
  expected.add(Second.hash());
  checker.check(key.hash() == expected.value(), "set layout key hash matches upstream");

  checker.check(key.eq(makeSetKey({First, Second})), "equal set layout keys");
  checker.check(!key.eq(makeSetKey({Second, First}))
                  && !key.eq(makeSetKey({First}))
                  && !makeSetKey({First}).eq(key),
                "order and number of bindings are part of the key");
}

/// @brief Checks the bindings of a Vulkan set layout against the key
void checkSetBindings(test::Checker&                    checker,
                      const fake::SetLayout&            layout,
                      const SwvkDescriptorSetLayoutKey& key) {
  usize count = 0U;

  for (uint32t i = 0U; i < key.getBindingCount(); i++) {
    if (key.getBinding(i).getDescriptorCount() == 0U) {
      continue;
    }

    const VkDescriptorSetLayoutBinding& binding = layout.bindings.at(count);
    checker.check(binding.binding
                    == i
                    && binding.descriptorType
                    == key.getBinding(i).getDescriptorType()
                    && binding.descriptorCount
                    == key.getBinding(i).getDescriptorCount()
                    && binding.stageFlags
                    == key.getBinding(i).getStageMask()
                    && binding.pImmutableSamplers
                    == nullptr,
                  "Vulkan set layout binding");
    count += 1U;
  }

  checker.check(layout.bindings.size() == count, "bindings without descriptors are left out");
}

void checkLegacySetLayout(test::Checker& checker) {
  const Setup                      Fake(Model::kLegacy);
  const SwvkDescriptorSetLayoutKey Key           = mixedSetKey();
  const usize                      LayoutCount   = fake::state().setLayouts.size();
  const usize                      TemplateCount = fake::state().updateTemplates.size();

  {
    const SwvkDescriptorSetLayout Layout(Fake.device.ptr(), Key);
    const SwvkDescriptorSetLayout Empty(Fake.device.ptr(), SwvkDescriptorSetLayoutKey());

    checker.check(fake::state().setLayouts.size()
                    == LayoutCount
                    + 2U
                    && fake::state().updateTemplates.size()
                    == TemplateCount
                    + 1U,
                  "an empty set layout has no update template");

    const fake::SetLayout& set = *fake::state().setLayouts[LayoutCount];
    checkSetBindings(checker, set, Key);
    checker.check(set.flags == 0U, "no set layout flags");

    // Destination binding, array size, and index of the first descriptor in the source array
    constexpr auto              kEntries = dakt::to_array<dakt::array<uint32t, 3U>>({
     {0U, 2U, 0U},
     {1U, 1U, 2U},
     {3U, 2U, 3U},
     {4U, 1U, 5U},
    });

    const fake::UpdateTemplate& update   = *fake::state().updateTemplates[TemplateCount];
    checker.check(update.type
                    == VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET
                    && update.setLayout
                    == Layout.getSetLayout()
                    && update.entries.size()
                    == kEntries.size(),
                  "update template");

    for (usize i = 0U; i < kEntries.size(); i++) {
      const VkDescriptorUpdateTemplateEntry& entry = update.entries.at(i);
      const auto [Binding, Count, FirstDescriptor] = kEntries[i];

      checker.check(entry.dstBinding
                      == Binding
                      && entry.dstArrayElement
                      == 0U
                      && entry.descriptorCount
                      == Count
                      && entry.descriptorType
                      == Key.getBinding(Binding).getDescriptorType()
                      && entry.offset
                      == FirstDescriptor
                      * sizeof(SwvkLegacyDescriptor)
                      && entry.stride
                      == sizeof(SwvkLegacyDescriptor),
                    "update template entry");
    }

    checker.check(Layout.getBindingCount()
                    == Key.getBindingCount()
                    && !Layout.isEmpty()
                    && Layout.getSetUpdateTemplate()
                    != VK_NULL_HANDLE
                    && Layout.getMemorySize()
                    == 0U
                    && Layout.getBindingInfo(0U).descriptorType
                    == VK_DESCRIPTOR_TYPE_MAX_ENUM,
                  "a legacy set layout has no memory layout");
    checker.check(Empty.isEmpty()
                    && Empty.getSetLayout()
                    != VK_NULL_HANDLE
                    && Empty.getSetUpdateTemplate()
                    == VK_NULL_HANDLE,
                  "empty set layout");
    checker.check(set.destroyCalls == 0 && update.destroyCalls == 0, "objects are alive");
  }

  // Failures: nothing may be left behind
  const usize CountBefore                = fake::state().setLayouts.size();
  fake::state().failures.createSetLayout = 1;
  checker.check(errorOf([&]() -> void {
                  const SwvkDescriptorSetLayout Layout(Fake.device.ptr(), Key);
                }) == "SwvkDescriptorSetLayout: Failed to create descriptor set layout",
                "a set layout that cannot be created");

  fake::state().failures.createUpdateTemplate = 1;
  checker.check(errorOf([&]() -> void {
                  const SwvkDescriptorSetLayout Layout(Fake.device.ptr(), Key);
                }) == "SwvkDescriptorSetLayout: Failed to create descriptor update template",
                "an update template that cannot be created");
  checker.check(fake::state().setLayouts.size()
                  == CountBefore
                  + 1U
                  && fake::state().setLayouts.back()->destroyCalls
                  == 1,
                "the set layout is destroyed if its update template cannot be created");
}

/// @brief Checks the memory layout of a set, and that an update writes every descriptor to its
///        place and clears the rest
/// @param offsets Expected offset of each binding
void checkSetMemory(test::Checker&                    checker,
                    const SwvkDevice&                 device,
                    const SwvkDescriptorSetLayout&    layout,
                    const SwvkDescriptorSetLayoutKey& key,
                    dakt::span<const uint32t>         offsets) {
  constexpr usize                                              kMaxSetSize = 2'048U;
  constexpr auto                                               kUntouched  = dakt::byte{0xA5U};

  alignas(kCacheLineSize) dakt::array<dakt::byte, kMaxSetSize> memory      = {};
  dakt::array<dakt::byte, kMaxSetSize>                         expected    = {};
  memory.fill(kUntouched);
  dakt::ranges::fill(dakt::span(expected).subspan(layout.getMemorySize()), kUntouched);

  dakt::vector<dakt::unique_ptr<SwvkDescriptor>> descriptors;
  dakt::vector<const SwvkDescriptor*>            pointers;

  for (uint32t i = 0U; i < key.getBindingCount(); i++) {
    const SwvkDescriptorUpdateInfo Info = layout.getBindingInfo(i);
    checker.check(
      Info.descriptorType == key.getBinding(i).getDescriptorType() && Info.offset == offsets[i],
      "binding layout");

    const usize Size =
      device.getDescriptorProperties().getDescriptorTypeInfo(Info.descriptorType).size;

    for (uint32t j = 0U; j < key.getBinding(i).getDescriptorCount(); j++) {
      SwvkDescriptor& descriptor = *descriptors.emplace_back(dakt::make_unique<SwvkDescriptor>());
      pointers.push_back(&descriptor);

      const usize Value = descriptors.size();
      descriptor.descriptor.fill(static_cast<char>(Value));
      dakt::ranges::fill(dakt::span(expected).subspan(offsets[i] + (j * Size), Size),
                         static_cast<dakt::byte>(Value));
    }
  }

  layout.update(memory, pointers);
  checker.check(memory == expected, "descriptor memory after an update");
}

void checkBufferSetLayout(test::Checker& checker) {
  const Setup                      Fake(Model::kBuffer);
  const SwvkDescriptorSetLayoutKey Key           = mixedSetKey();
  const usize                      LayoutCount   = fake::state().setLayouts.size();
  const usize                      TemplateCount = fake::state().updateTemplates.size();

  {
    const SwvkDescriptorSetLayout Layout(Fake.device.ptr(), Key);
    const fake::SetLayout&        set = *fake::state().setLayouts.at(LayoutCount);

    checkSetBindings(checker, set, Key);
    checker.check(set.flags == VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
                  "set layout for descriptor buffers");
    checker.check(fake::state().updateTemplates.size()
                    == TemplateCount
                    && Layout.getSetUpdateTemplate()
                    == VK_NULL_HANDLE,
                  "no update template with descriptor buffers");

    // Reported by the fake driver: a header of 32 bytes and 128 for each of the six descriptors,
    // rounded up to the offset alignment
    constexpr VkDeviceSize kSize    = 896U;
    constexpr auto         kOffsets = dakt::to_array<uint32t>({32U, 288U, 0U, 416U, 672U});
    checker.check(Layout.getMemorySize() == kSize, "set size with descriptor buffers");
    checkSetMemory(checker, *Fake.device, Layout, Key, kOffsets);
  }

  checker.check(fake::state().setLayouts.at(LayoutCount)->destroyCalls == 1,
                "a set layout for descriptor buffers is destroyed");
}

void checkHeapSetLayout(test::Checker& checker) {
  const Setup                      Fake(Model::kHeap);
  const SwvkDescriptorSetLayoutKey Key         = mixedSetKey();
  const usize                      LayoutCount = fake::state().setLayouts.size();

  {
    const SwvkDescriptorSetLayout Layout(Fake.device.ptr(), Key);

    // By alignment of the size: sampled images (64), storage images and texel buffers (32),
    // uniform buffers (16)
    constexpr VkDeviceSize kSize    = 320U;
    constexpr auto         kOffsets = dakt::to_array<uint32t>({288U, 0U, 64U, 64U, 256U});
    checker.check(Layout.getMemorySize() == kSize, "set size with descriptor heaps");
    checkSetMemory(checker, *Fake.device, Layout, Key, kOffsets);

    // Not a multiple of the alignment: padded at the end
    const SwvkDescriptorSetLayoutKey SmallKey =
      makeSetKey({SwvkDescriptorSetLayoutBinding(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 3U, kVs)});
    const SwvkDescriptorSetLayout Small(Fake.device.ptr(), SmallKey);
    checker.check(Small.getMemorySize() == kHeapSetAlignment, "padded set size");
    checkSetMemory(checker, *Fake.device, Small, SmallKey, dakt::to_array<uint32t>({0U}));

    const SwvkDescriptorSetLayout Empty(Fake.device.ptr(), SwvkDescriptorSetLayoutKey());
    checker.check(Empty.getMemorySize() == 0U && Empty.isEmpty(), "empty set in a heap");
    checker.check(Layout.getSetLayout() == VK_NULL_HANDLE, "no Vulkan object with heaps");
  }

  checker.check(fake::state().setLayouts.size() == LayoutCount,
                "descriptor heaps do not create set layouts");
}

/// @returns A key with a vertex and a fragment push data block, and with one or two set layouts
auto makeLayoutKey(SwvkPipelineLayoutType                           type,
                   VkShaderStageFlags                               stages,
                   dakt::span<const SwvkDescriptorSetLayout* const> sets,
                   bool samplers) -> SwvkPipelineLayoutKey {
  constexpr uint32t       kVertexOffset   = 8U;
  constexpr uint32t       kVertexSize     = 12U;
  constexpr uint32t       kFragmentOffset = 20U;

  SwvkPipelineLayoutFlags flags;

  if (samplers) {
    flags.set(SwvkPipelineLayoutFlag::kUsesSamplerHeap);
  }

  const dakt::array Blocks = {
   SwvkPushDataBlock(kVs, kVertexOffset, kVertexSize, kDwordSize, 1U),
   SwvkPushDataBlock(kFs, kFragmentOffset, kDwordSize, kDwordSize, 0U),
  };

  return {type, flags, stages, Blocks, sets, {}};
}

void checkLegacyPipelineLayout(test::Checker& checker) {
  constexpr VkDeviceSize          kSpecSize       = 128U;
  constexpr VkDeviceSize          kLargeAlignment = 256U;
  constexpr uint32t               kPushDataSize   = 16U;

  const Setup                     Fake(Model::kLegacy);
  const SwvkDescriptorSetLayout   Set(Fake.device.ptr(), mixedSetKey());
  const SwvkDescriptorSetLayout   SamplerSet(Fake.device.ptr(), mixedSetKey());
  const SwvkDescriptorSetLayout   SpecSet(Fake.device.ptr(), mixedSetKey());
  const SwvkPipelineLayoutGlobals Globals = {
   .samplerSetLayout  = SamplerSet.getSetLayout(),
   .specDataSetLayout = SpecSet.getSetLayout(),
  };

  const dakt::array<const SwvkDescriptorSetLayout*, 2U> Sets = {nullptr, &Set};
  const usize First                                          = fake::state().pipelineLayouts.size();

  {
    const SwvkPipelineLayout Merged(
      Fake.device.ptr(),
      makeLayoutKey(SwvkPipelineLayoutType::kMerged, kVs | kFs, Sets, false),
      Globals);
    const SwvkPipelineLayout Independent(
      Fake.device.ptr(),
      makeLayoutKey(SwvkPipelineLayoutType::kIndependent, kVs | kFs, Sets, true),
      Globals);
    const SwvkPipelineLayout Empty(
      Fake.device.ptr(), SwvkPipelineLayoutKey(SwvkPipelineLayoutType::kBuiltIn, {}), Globals);

    const fake::PipelineLayout& merged      = *fake::state().pipelineLayouts.at(First);
    const fake::PipelineLayout& independent = *fake::state().pipelineLayouts.at(First + 1U);
    const fake::PipelineLayout& empty       = *fake::state().pipelineLayouts.at(First + 2U);

    checker.check(merged.flags
                    == 0U
                    && merged.setLayouts
                    == dakt::vector<VkDescriptorSetLayout>{VK_NULL_HANDLE, Set.getSetLayout()},
                  "merged layout: only its own sets, which may be null");
    checker.check(independent.flags
                    == VK_PIPELINE_LAYOUT_CREATE_INDEPENDENT_SETS_BIT_EXT
                    && independent.setLayouts
                    == dakt::vector<VkDescriptorSetLayout>{Globals.samplerSetLayout,
                                                           VK_NULL_HANDLE,
                                                           Set.getSetLayout(),
                                                           Globals.specDataSetLayout},
                  "independent layout: samplers first, specialization data last");
    checker.check(empty.setLayouts.empty() && empty.pushConstants.empty(), "empty layout");

    for (const fake::PipelineLayout* pLayout : {&merged, &independent}) {
      const VkPushConstantRange& range = pLayout->pushConstants.at(0U);
      checker.check(pLayout->pushConstants.size()
                      == 1U
                      && range.stageFlags
                      == (kVs | kFs)
                      && range.offset
                      == 0U
                      && range.size
                      == kPushDataSize,
                    "one push constant range with the size of the merged block");
    }

    checker.check(Merged.getBindPoint()
                    == VK_PIPELINE_BIND_POINT_GRAPHICS
                    && Merged.getShaderStageMask()
                    == (kVs | kFs)
                    && Merged.getPipelineLayout()
                    != VK_NULL_HANDLE
                    && !Merged.usesSamplerHeap()
                    && Independent.usesSamplerHeap()
                    && Merged.getDescriptorSetLayout(1U)
                    == &Set
                    && Merged.getDescriptorSetLayout(0U)
                    == nullptr
                    && Merged.getMappingInfo().mappingCount
                    == 0U,
                  "pipeline layout properties");
    checker.check(Merged.getSpecDataMemorySize()
                    == 0U
                    && Merged.getDescriptorMemorySize()
                    == 0U
                    && Independent.getSpecDataMemorySize()
                    == kSpecSize
                    && Independent.getDescriptorMemorySize()
                    == kSpecSize
                    && Independent.getDescriptorOffsetShift()
                    == 0U,
                  "specialization data is padded to a cache line");
    checker.check(merged.destroyCalls == 0 && independent.destroyCalls == 0, "layouts are alive");
  }

  fake::state().uniformBufferAlignment = kLargeAlignment;
  const Setup              Aligned(Model::kLegacy);
  const SwvkPipelineLayout Independent(
    Aligned.device.ptr(),
    makeLayoutKey(SwvkPipelineLayoutType::kIndependent, kVs, {}, false),
    Globals);
  fake::state().uniformBufferAlignment = 1U;
  checker.check(Independent.getSpecDataMemorySize() == kLargeAlignment,
                "specialization data is padded to the uniform buffer alignment");

  const usize Count                           = fake::state().pipelineLayouts.size();
  fake::state().failures.createPipelineLayout = 1;
  checker.check(errorOf([&]() -> void {
                  const SwvkPipelineLayout Layout(
                    Fake.device.ptr(),
                    makeLayoutKey(SwvkPipelineLayoutType::kMerged, kVs | kFs, Sets, false),
                    Globals);
                })
                  == "SwvkPipelineLayout: Failed to create pipeline layout"
                  && fake::state().pipelineLayouts.size()
                  == Count,
                "a pipeline layout that cannot be created");
}

/// @returns Specialization constants with a different value each, and no zero byte
auto makeSpecData() -> dakt::array<uint32t, kMaxNumSpecConstants> {
  constexpr uint32t                          kFirst = 0x0101'0101U;
  dakt::array<uint32t, kMaxNumSpecConstants> result = {};

  for (uint32t i = 0U; i < result.size(); i++) {
    result[i] = kFirst * (i + 1U);
  }

  return result;
}

/// @brief Checks that specialization data is written at an offset, with zeros around it
void checkSpecData(test::Checker& checker, const SwvkPipelineLayout& layout, usize offset) {
  constexpr usize                   kMaxSize   = 512U;
  constexpr auto                    kUntouched = dakt::byte{0xA5U};

  const auto                        Data       = makeSpecData();
  const auto                        Size       = static_cast<usize>(layout.getSpecDataMemorySize());

  dakt::array<dakt::byte, kMaxSize> memory     = {};
  dakt::array<dakt::byte, kMaxSize> expected   = {};
  memory.fill(kUntouched);
  dakt::ranges::fill(dakt::span(expected).subspan(Size), kUntouched);
  dakt::ranges::copy(dakt::as_bytes(dakt::span(Data)),
                     dakt::span(expected).subspan(offset).begin());

  layout.writeSpecData(memory, Data);
  checker.check(Size >= offset + kSpecDataSize && memory == expected, "specialization data");
}

void checkBufferPipelineLayout(test::Checker& checker) {
  constexpr usize               kSpecOffset = 32U;
  constexpr VkDeviceSize        kSpecSize   = 256U;

  const Setup                   Fake(Model::kBuffer);
  const SwvkDescriptorSetLayout Set(Fake.device.ptr(), mixedSetKey());

  // The fake driver places the only binding behind its 32 byte header
  const SwvkDescriptorSetLayout SpecSet(
    Fake.device.ptr(),
    makeSetKey({SwvkDescriptorSetLayoutBinding(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1U, kVs)}));

  const dakt::array<const SwvkDescriptorSetLayout*, 2U> Sets = {&Set, nullptr};
  const SwvkPipelineLayout                              Layout(
    Fake.device.ptr(),
    makeLayoutKey(SwvkPipelineLayoutType::kIndependent, kVs | kFs, Sets, false),
    {.specDataSetLayout = SpecSet.getSetLayout()});

  checker.check(Layout.getPipelineLayout()
                  != VK_NULL_HANDLE
                  && Layout.getSpecDataMemorySize()
                  == kSpecSize
                  && Layout.getDescriptorMemorySize()
                  == kSpecSize
                  + Set.getMemorySize()
                  && Layout.getDescriptorOffsetShift()
                  == 0U,
                "descriptor memory with descriptor buffers");
  checkSpecData(checker, Layout, kSpecOffset);
}

/// @returns The source data of a mapping as the type that belongs to its source
template <typename T> auto sourceData(const VkDescriptorSetAndBindingMappingEXT& mapping) -> T {
  T result = {};
  dakt::memcpy(&result, &mapping.sourceData, sizeof(result));
  return result;
}

/// @brief Checks everything but the source data of a mapping
auto isMapping(const VkDescriptorSetAndBindingMappingEXT& mapping,
               uint32t                                    set,
               uint32t                                    binding,
               VkSpirvResourceTypeFlagsEXT                resources,
               VkDescriptorMappingSourceEXT               source) -> bool {
  return mapping.sType
         == VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT
         && mapping.pNext
         == nullptr
         && mapping.descriptorSet
         == set
         && mapping.firstBinding
         == binding
         && mapping.bindingCount
         == 1U
         && mapping.resourceMask
         == resources
         && mapping.source
         == source;
}

/// @brief Checks the mappings of all bindings in a set
/// @returns The mappings that follow
auto checkSetMappings(test::Checker&                                        checker,
                      dakt::span<const VkDescriptorSetAndBindingMappingEXT> mappings,
                      const SwvkDevice&                                     device,
                      const SwvkDescriptorSetLayout&                        layout,
                      uint32t                                               set,
                      uint32t                                               pushOffset,
                      uint32t stride) -> dakt::span<const VkDescriptorSetAndBindingMappingEXT> {
  for (uint32t i = 0U; i < layout.getBindingCount(); i++) {
    const SwvkDescriptorUpdateInfo Info = layout.getBindingInfo(i);
    const auto Source = sourceData<VkDescriptorMappingSourcePushIndexEXT>(mappings[i]);

    checker.check(
      isMapping(mappings[i],
                set,
                i,
                VK_SPIRV_RESOURCE_TYPE_ALL_EXT,
                VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT)
        && Source.heapOffset
        == Info.offset
        && Source.pushOffset
        == pushOffset
        && Source.heapIndexStride
        == stride
        && Source.heapArrayStride
        == device.getDescriptorProperties().getDescriptorTypeInfo(Info.descriptorType).size
        && Source.pEmbeddedSampler
        == nullptr
        && Source.useCombinedImageSamplerIndex
        == VK_FALSE,
      "mapping of a set binding");
  }

  return mappings.subspan(layout.getBindingCount());
}

auto mappingsOf(const SwvkPipelineLayout& layout)
  -> dakt::span<const VkDescriptorSetAndBindingMappingEXT> {
  const VkShaderDescriptorSetAndBindingMappingInfoEXT Info = layout.getMappingInfo();
  return {Info.pMappings, Info.mappingCount};
}

void checkHeapPipelineLayout(test::Checker& checker) {
  constexpr uint32t               kBuiltInPushBase = 16U;
  constexpr uint32t               kHeapShift       = 6U;
  constexpr VkDeviceSize          kSpecSize        = 128U;

  const Setup                     Fake(Model::kHeap);
  const SwvkDescriptorSetLayout   Set(Fake.device.ptr(), mixedSetKey());
  const SwvkPipelineLayoutGlobals Globals     = {.samplerHeapReservedSize = kReservedSize};
  const usize                     LayoutCount = fake::state().pipelineLayouts.size();

  const dakt::array<const SwvkDescriptorSetLayout*, 2U> Sets = {&Set, &Set};

  // Independent, with samplers and both sets
  const SwvkPipelineLayout Independent(
    Fake.device.ptr(),
    makeLayoutKey(SwvkPipelineLayoutType::kIndependent, kVs | kFs, Sets, true),
    Globals);
  auto mappings = mappingsOf(Independent);

  checker.check(mappings.size() == (2U * Set.getBindingCount()) + 2U, "number of mappings");

  const auto Samplers = sourceData<VkDescriptorMappingSourceConstantOffsetEXT>(mappings[0U]);
  checker.check(isMapping(mappings[0U],
                          0U,
                          0U,
                          VK_SPIRV_RESOURCE_TYPE_SAMPLER_BIT_EXT,
                          VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT)
                  && Samplers.heapOffset
                  == kReservedSize
                  && Samplers.heapArrayStride
                  == kSmallDescriptor
                  && Samplers.pEmbeddedSampler
                  == nullptr
                  && Samplers.samplerHeapOffset
                  == 0U,
                "mapping of the sampler heap");

  // RADV takes byte offsets
  mappings = checkSetMappings(checker, mappings.subspan(1U), *Fake.device, Set, 1U, 0U, 1U);
  mappings = checkSetMappings(checker, mappings, *Fake.device, Set, 2U, kDwordSize, 1U);

  const auto SpecData = sourceData<VkDescriptorMappingSourceHeapDataEXT>(mappings[0U]);
  checker.check(isMapping(mappings[0U],
                          3U,
                          0U,
                          VK_SPIRV_RESOURCE_TYPE_UNIFORM_BUFFER_BIT_EXT,
                          VK_DESCRIPTOR_MAPPING_SOURCE_RESOURCE_HEAP_DATA_EXT)
                  && SpecData.heapOffset
                  == 0U
                  && SpecData.pushOffset
                  == 2U
                  * kDwordSize,
                "mapping of the specialization data");

  checker.check(Independent.getSpecDataMemorySize()
                  == kSpecSize
                  && Independent.getDescriptorMemorySize()
                  == kSpecSize
                  + (2U * Set.getMemorySize())
                  && Independent.getDescriptorOffsetShift()
                  == 0U,
                "descriptor memory with descriptor heaps");
  checkSpecData(checker, Independent, 0U);

  // Built-in: set offsets behind the push data of the shaders, and a gap for the missing set
  const dakt::array<const SwvkDescriptorSetLayout*, 2U> OnlySecond = {nullptr, &Set};
  const SwvkPipelineLayout                              BuiltIn(
    Fake.device.ptr(),
    makeLayoutKey(SwvkPipelineLayoutType::kBuiltIn, kVs | kFs, OnlySecond, false),
    Globals);
  mappings = checkSetMappings(
    checker, mappingsOf(BuiltIn), *Fake.device, Set, 1U, kBuiltInPushBase + kDwordSize, 1U);
  checker.check(mappings.empty() && BuiltIn.getSpecDataMemorySize() == 0U, "built-in layout");

  // Other vendors get offsets in units of the set alignment
  const Setup                   Nvk(Model::kHeap, false, VK_DRIVER_ID_MESA_NVK);
  const SwvkDescriptorSetLayout NvkSet(Nvk.device.ptr(), mixedSetKey());
  const SwvkPipelineLayout      Scaled(
    Nvk.device.ptr(),
    makeLayoutKey(
      SwvkPipelineLayoutType::kMerged, kVs | kFs, dakt::to_array({&dakt::as_const(NvkSet)}), false),
    Globals);
  checker.check(Scaled.getDescriptorOffsetShift() == kHeapShift, "scaled set offsets");
  checkSetMappings(checker, mappingsOf(Scaled), *Nvk.device, NvkSet, 0U, 0U, kHeapSetAlignment);

  checker.check(Independent.getPipelineLayout()
                  == VK_NULL_HANDLE
                  && fake::state().pipelineLayouts.size()
                  == LayoutCount,
                "descriptor heaps do not create pipeline layouts");
}

using PushData = dakt::array<dakt::byte, kMaxTotalPushDataSize>;

/// @returns Push data with a different value in every byte
auto makePushData(uint32t first) -> PushData {
  constexpr uint32t kFactor = 5U;
  PushData          result  = {};

  for (uint32t i = 0U; i < result.size(); i++) {
    result[i] = static_cast<dakt::byte>(first + (i * kFactor));
  }

  return result;
}

/// @brief Gathers push data for a fragment block, and compares every byte
/// @param dwords Size of the block
/// @param mask Dwords of the block that are resources
/// @param hasVertex Whether there is a vertex block with one constant as well
void checkGatheredData(
  test::Checker& checker, SwvkDevice* device, uint32t dwords, uint32t mask, bool hasVertex) {
  constexpr uint32t kResourceValue = 101U;
  constexpr uint32t kDstValue      = 53U;
  constexpr uint32t kOffset        = 3U * kDwordSize;
  constexpr uint32t kFragmentIndex = SwvkPushDataBlock::computeIndex(kFs);

  const PushData    Constants      = makePushData(0U);
  const PushData    Resources      = makePushData(kResourceValue);

  const dakt::array Blocks         = {
   SwvkPushDataBlock(kVs, 0U, kDwordSize, kDwordSize, 0U),
   SwvkPushDataBlock(kFs, kOffset, dwords * kDwordSize, kDwordSize, mask),
  };

  const SwvkPipelineLayout Layout(
    device,
    SwvkPipelineLayoutKey(SwvkPipelineLayoutType::kMerged,
                          {},
                          kVs | kFs,
                          dakt::span(Blocks).subspan(hasVertex ? 0U : 1U),
                          {},
                          {}),
    {});

  PushData   result   = makePushData(kDstValue);
  PushData   expected = result;

  const auto CopyDword =
    [&expected](const PushData& src, usize srcOffset, usize dstOffset) -> void {
    dakt::ranges::copy(dakt::span(src).subspan(srcOffset, kDwordSize),
                       dakt::span(expected).subspan(dstOffset).begin());
  };

  if (hasVertex) {
    CopyDword(Constants, SwvkPushDataBlock::computeBlockOffsetForStage(kVs), 0U);
  }

  for (uint32t dword = 0U; dword < dwords; dword++) {
    const uint32t Relative = dword * kDwordSize;

    if ((mask & (1U << dword)) != 0U) {
      CopyDword(Resources, kOffset + Relative, kOffset + Relative);
    } else {
      CopyDword(Constants,
                SwvkPushDataBlock::computeBlockOffsetForStage(kFs) + Relative,
                kOffset + Relative);
    }
  }

  Layout.gatherPushData(result, Constants, Resources);
  checker.check(result == expected, "gathered push data");
  checker.check(Layout.needsPushDataGather() == (hasVertex || mask != (1U << dwords) - 1U),
                "resources alone do not need to be gathered");
  checker.check(Layout.getPushDataBlock(kFragmentIndex).eq(Blocks[1U])
                  && Layout.getPushData().getOffset()
                  == (hasVertex ? 0U : kOffset)
                  && Layout.getPushData().getStageMask()
                  == (hasVertex ? kVs | kFs : kFs),
                "push data blocks");
}

void checkGatherPushData(test::Checker& checker) {
  constexpr uint32t kMaxDwords  = 11U;
  constexpr uint32t kMaskFactor = 0x9E3779B1U;
  constexpr uint32t kMaskCount  = 8U;

  const Setup       Fake(Model::kLegacy);
  uint32t           bits = 1U;

  for (uint32t dwords = 1U; dwords <= kMaxDwords; dwords++) {
    const uint32t AllBits = (1U << dwords) - 1U;

    checkGatheredData(checker, Fake.device.ptr(), dwords, 0U, true);
    checkGatheredData(checker, Fake.device.ptr(), dwords, AllBits, false);

    for (uint32t i = 0U; i < kMaskCount; i++) {
      bits *= kMaskFactor;
      checkGatheredData(checker, Fake.device.ptr(), dwords, bits & AllBits, i % 2U == 0U);
    }
  }
}

void checkBindingMap(test::Checker& checker) {
  constexpr uint32t       kFirstOffset  = 32U;
  constexpr uint32t       kSecondOffset = 192U;
  constexpr uint32t       kSize         = 16U;
  constexpr uint32t       kNewOffset    = 100U;

  const SwvkShaderBinding Source(kVs, 1U, 2U);
  SwvkShaderBindingMap    map;

  checker.check(map.mapBinding(Source) == nullptr && map.mapPushData(kVs, 0U) == ~0U,
                "an empty map finds nothing");

  map.addBinding(Source, SwvkShaderBinding(kVs, 0U, 1U));
  map.addBinding(Source, SwvkShaderBinding(kVs, 0U, 3U));
  const SwvkShaderBinding* pMapped = map.mapBinding(Source);
  checker.check(pMapped != nullptr && pMapped->eq(SwvkShaderBinding(kVs, 0U, 3U)),
                "the last mapping of a binding counts");
  checker.check(map.mapBinding(SwvkShaderBinding(kFs, 1U, 2U)) == nullptr,
                "the stage is part of the binding");

  map.addPushData(SwvkPushDataBlock(kVs, kFirstOffset, kSize, kDwordSize, 0U), 0U);
  map.addPushData(SwvkPushDataBlock(kFs, kSecondOffset, kSize, kDwordSize, 0U), kNewOffset);
  checker.check(map.mapPushData(kVs, kFirstOffset)
                  == 0U
                  && map.mapPushData(kVs, kFirstOffset + kSize - 1U)
                  == kSize
                  - 1U
                  && map.mapPushData(kFs, kSecondOffset + kDwordSize)
                  == kNewOffset
                  + kDwordSize,
                "remapped push data offsets");
  checker.check(map.mapPushData(kVs, kFirstOffset + kSize)
                  == ~0U
                  && map.mapPushData(kVs, kFirstOffset - 1U)
                  == ~0U
                  && map.mapPushData(kFs, kFirstOffset)
                  == ~0U,
                "offsets outside of the blocks of a stage");
}

// Binding indices that the shaders of the pipeline tests declare, all in set 0
constexpr uint32t kVsBuffer     = 0U;
constexpr uint32t kVsAddress    = 1U;
constexpr uint32t kFsImage      = 2U;
constexpr uint32t kFsBuffer     = 3U;
constexpr uint32t kFsSampler    = 4U;
constexpr uint32t kFsStorage    = 5U;
constexpr uint32t kVsStorage    = 6U;
constexpr uint32t kSpecBinding  = 7U;
constexpr uint32t kSamplerHeap  = 8U;

constexpr uint32t kSharedSize   = 12U;
constexpr uint32t kVsPushSize   = 16U;
constexpr uint32t kFsPushSize   = 8U;
constexpr uint32t kVsPushOffset = SwvkPushDataBlock::computeBlockOffsetForStage(kVs);
constexpr uint32t kFsPushOffset = SwvkPushDataBlock::computeBlockOffsetForStage(kFs);

auto              makeDescriptor(uint32t             binding,
                                 VkDescriptorType    type,
                                 uint32t             count,
                                 VkAccessFlags       access,
                                 SwvkDescriptorFlags flags,
                                 VkShaderStageFlags  stage) -> SwvkShaderDescriptor {
  SwvkBindingInfo info;
  info.binding         = binding;
  info.resourceIndex   = kResource + binding;
  info.descriptorType  = type;
  info.descriptorCount = count;
  info.access          = access;
  info.flags           = flags;

  if (flags.test(SwvkDescriptorFlag::kPushData)) {
    info.blockOffset = SwvkPushDataBlock::computeBlockOffsetForStage(stage);
  }

  return {info, stage};
}

/// @returns The layout of a vertex shader with a uniform buffer, a buffer address and an image
///          that it only adds to
auto vertexBuilder() -> SwvkPipelineLayoutBuilder {
  SwvkBindingInfo storage;
  storage.binding            = kVsStorage;
  storage.descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  storage.access             = VK_ACCESS_SHADER_WRITE_BIT;
  storage.accessOp           = SwvkAccessOp(SwvkAccessOpType::kAdd);

  const dakt::array Bindings = {
   makeDescriptor(kVsAddress,
                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                  1U,
                  VK_ACCESS_SHADER_READ_BIT,
                  SwvkDescriptorFlag::kPushData,
                  kVs),
   makeDescriptor(kVsBuffer,
                  VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                  1U,
                  VK_ACCESS_UNIFORM_READ_BIT,
                  SwvkDescriptorFlag::kUniformBuffer,
                  kVs),
   SwvkShaderDescriptor(storage, kVs),
  };

  SwvkPipelineLayoutBuilder builder(kVs);
  builder.addPushData(SwvkPushDataBlock(kVs, kVsPushOffset, kVsPushSize, 2U * kDwordSize, 3U));
  builder.addPushData(SwvkPushDataBlock(kVs | kFs, 0U, 2U * kDwordSize, kDwordSize, 0U));
  builder.addBindings(Bindings);
  builder.addSpecDataBuffer(SwvkShaderBinding(kVs, 0U, kSpecBinding));
  return builder;
}

/// @returns The layout of a fragment shader with an array of images, an array of samplers, a
///          uniform buffer and an image that it reads and writes
auto fragmentBuilder() -> SwvkPipelineLayoutBuilder {
  const dakt::array Bindings = {
   makeDescriptor(kFsBuffer,
                  VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                  1U,
                  VK_ACCESS_UNIFORM_READ_BIT,
                  SwvkDescriptorFlag::kUniformBuffer,
                  kFs),
   makeDescriptor(
     kFsImage, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2U, VK_ACCESS_SHADER_READ_BIT, {}, kFs),
   makeDescriptor(
     kFsSampler, VK_DESCRIPTOR_TYPE_SAMPLER, 2U, 0U, SwvkDescriptorFlag::kPushData, kFs),
   makeDescriptor(kFsStorage,
                  VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                  1U,
                  VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                  {},
                  kFs),
  };

  SwvkPipelineLayoutBuilder builder(kFs);
  builder.addPushData(SwvkPushDataBlock(kFs, kFsPushOffset, kFsPushSize, kDwordSize, 1U));
  builder.addPushData(SwvkPushDataBlock(kVs | kFs, 0U, kSharedSize, kDwordSize, 0U));
  builder.addBindings(Bindings);
  builder.addSamplerHeap(SwvkShaderBinding(kFs, 0U, kSamplerHeap));
  builder.addSpecDataBuffer(SwvkShaderBinding(kFs, 0U, kSpecBinding));
  return builder;
}

/// @returns The layout of a pipeline with both shaders
auto graphicsBuilder() -> SwvkPipelineLayoutBuilder {
  SwvkPipelineLayoutBuilder builder;
  builder.addLayout(fragmentBuilder());
  builder.addLayout(vertexBuilder());
  return builder;
}

/// @returns The binding indices of a list, one per array element
auto bindingsOf(SwvkPipelineBindingRange range) -> dakt::vector<uint32t> {
  dakt::vector<uint32t> result;

  for (const SwvkShaderDescriptor& binding : range) {
    result.push_back(binding.getBinding());
  }

  return result;
}

/// @returns The resource indices of a list, one per array element
auto resourcesOf(SwvkPipelineBindingRange range) -> dakt::vector<uint32t> {
  dakt::vector<uint32t> result;

  for (const SwvkShaderDescriptor& binding : range) {
    result.push_back(binding.getResourceIndex());
  }

  return result;
}

using Indices = dakt::vector<uint32t>;

void checkBuilder(test::Checker& checker) {
  SwvkPipelineLayoutBuilder       vertex  = vertexBuilder();
  const SwvkPipelineLayoutBuilder Builder = graphicsBuilder();

  // By type: storage images (3), uniform buffers (6), storage buffers (7)
  checker.check(bindingsOf(vertex.getBindings()) == Indices{kVsStorage, kVsBuffer, kVsAddress},
                "bindings of one stage are ordered by type");
  checker.check(
    bindingsOf(Builder.getBindings())
      == Indices{kVsStorage, kVsBuffer, kVsAddress, kFsSampler, kFsImage, kFsStorage, kFsBuffer},
    "bindings of a pipeline are ordered by stage first");

  checker.check(Builder.getStageMask() == (kVs | kFs), "stages of a pipeline");
  checker.check(Builder.getPushDataMask()
                  == ((1U << 0U)
                      | (1U << SwvkPushDataBlock::computeIndex(kVs))
                      | (1U << SwvkPushDataBlock::computeIndex(kFs))),
                "push data blocks of a pipeline");
  checker.check(
    Builder.getPushDataBlock(0U).eq(SwvkPushDataBlock(kVs | kFs, 0U, kSharedSize, kDwordSize, 0U)),
    "shared push data blocks are merged");
  checker.check(Builder.getSamplerHeapBindingCount()
                  == 1U
                  && Builder.getSamplerHeapBinding(0U).getBinding()
                  == kSamplerHeap
                  && Builder.getSpecDataBindingCount()
                  == 2U
                  && Builder.getSpecDataBinding(0U).getStageMask()
                  == kFs
                  && Builder.getSpecDataBinding(1U).getStageMask()
                  == kVs,
                "sampler heap and specialization data bindings");

  const uint32t MaskBefore = vertex.getPushDataMask();
  vertex.addPushData(SwvkPushDataBlock(kFs, 0U, 0U, kDwordSize, 0U));
  checker.check(vertex.getPushDataMask() == MaskBefore, "empty push data blocks are ignored");

  // Equal bindings keep their order
  SwvkPipelineLayoutBuilder equal;
  dakt::array               same = {
   makeDescriptor(0U, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, 0U, {}, kFs),
   makeDescriptor(0U, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2U, 0U, {}, kFs),
  };
  equal.addBindings(same);
  checker.check(equal.getBindings()[0U].getDescriptorCount()
                  == 1U
                  && equal.getBindings()[1U].getDescriptorCount()
                  == 2U,
                "equal bindings keep their order");
}

/// @brief Checks where a shader binding is mapped to
void checkMapped(test::Checker&              checker,
                 const SwvkShaderBindingMap& map,
                 VkShaderStageFlags          stage,
                 uint32t                     binding,
                 const SwvkShaderBinding&    expected) {
  const SwvkShaderBinding* pMapped = map.mapBinding(SwvkShaderBinding(stage, 0U, binding));
  checker.check(pMapped != nullptr && pMapped->eq(expected), "remapped shader binding");
}

/// @brief Everything that does not depend on the layout type
void checkMetadata(test::Checker& checker, const SwvkPipelineBindings& bindings) {
  constexpr uint32t kDescriptors = 9U;

  checker.check(
    bindings.getNonemptyStageMask() == (kVs | kFs) && bindings.getDescriptorCount() == kDescriptors,
    "stages and number of descriptors");
  checker.check(bindings.getHazardousStageMask() == kFs,
                "order-invariant stores are not hazardous");
  checker.check(
    bindings.getGlobalBarrier().stages
      == (VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT)
      && bindings.getGlobalBarrier().access
      == (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT),
    "global barrier");
  checker.check(bindingsOf(bindings.getReadWriteResources())
                  == Indices{kVsStorage, kFsStorage}
                  && bindingsOf(bindings.getReadOnlyResourcesForStage(VK_SHADER_STAGE_VERTEX_BIT))
                  == Indices{kVsBuffer, kVsAddress}
                  && bindingsOf(bindings.getReadOnlyResourcesForStage(VK_SHADER_STAGE_FRAGMENT_BIT))
                  == Indices{kFsImage, kFsImage, kFsBuffer}
                  && bindings.getReadOnlyResourcesForStage(VK_SHADER_STAGE_GEOMETRY_BIT).empty(),
                "resources for hazard tracking keep the shader's bindings and leave out samplers");
}

/// @brief Checks the parts of the merged layout that are the same for all descriptor models
/// @param pushBase Push data that is reserved for set offsets
void checkMergedBindings(test::Checker&              checker,
                         const SwvkPipelineBindings& bindings,
                         uint32t                     pushBase) {
  constexpr auto              kType    = SwvkPipelineLayoutType::kMerged;
  constexpr uint32t           kAddress = 2U * kDwordSize;

  const SwvkShaderBindingMap& map      = *bindings.getBindingMap(kType);

  // Sampler heap in set 0, views in set 1, uniform buffers in set 2
  checkMapped(checker, map, kVs, kVsStorage, SwvkShaderBinding(kVs, 1U, 0U));
  checkMapped(checker, map, kFs, kFsImage, SwvkShaderBinding(kFs, 1U, 1U));
  checkMapped(checker, map, kFs, kFsStorage, SwvkShaderBinding(kFs, 1U, 2U));
  checkMapped(checker, map, kVs, kVsBuffer, SwvkShaderBinding(kVs, 2U, 0U));
  checkMapped(checker, map, kFs, kFsBuffer, SwvkShaderBinding(kFs, 2U, 1U));
  checkMapped(
    checker, map, kVs, kVsAddress, SwvkShaderBinding(kVs, SwvkDescriptorSets::kVirtual, 0U));
  checkMapped(
    checker, map, kFs, kFsSampler, SwvkShaderBinding(kFs, SwvkDescriptorSets::kVirtual, 1U));
  checkMapped(checker, map, kFs, kSamplerHeap, SwvkShaderBinding(kVs | kFs, 0U, 0U));
  checker.check(map.mapBinding(SwvkShaderBinding(kFs, 0U, kSpecBinding)) == nullptr,
                "merged layouts have no specialization data buffer");

  // Packed tightly: shared data, then the vertex block at the next multiple of 8, then fragment
  const uint32t VsOffset = align(pushBase + kSharedSize, kAddress);
  const uint32t FsOffset = VsOffset + kVsPushSize;
  checker.check(map.mapPushData(kVs, kDwordSize)
                  == pushBase
                  + kDwordSize
                  && map.mapPushData(kVs, kVsPushOffset)
                  == VsOffset
                  && map.mapPushData(kFs, kFsPushOffset + kDwordSize)
                  == FsOffset
                  + kDwordSize,
                "push data offsets in a merged layout");

  const SwvkPushDataBlock Push = bindings.getLayout(kType)->getPushData();
  checker.check(Push.getOffset()
                  == pushBase
                  && Push.getSize()
                  == FsOffset
                  + kFsPushSize
                  - pushBase
                  && Push.getStageMask()
                  == (kVs | kFs),
                "push data of a merged layout");

  const SwvkPipelineBindingRange Samplers  = bindings.getSamplers(kType);
  const SwvkPipelineBindingRange Addresses = bindings.getVaBindings(kType);
  checker.check(Samplers.size()
                  == 2U
                  && Samplers[0U].getBlockOffset()
                  == FsOffset
                  && Samplers[1U].getBlockOffset()
                  == FsOffset
                  + sizeof(uint16t)
                  && Samplers[1U].getResourceIndex()
                  == kResource
                  + kFsSampler
                  + 1U,
                "samplers are passed as push data");
  checker.check(Addresses.size()
                  == 1U
                  && Addresses[0U].getBlockOffset()
                  == VsOffset
                  && Addresses[0U].getSet()
                  == SwvkDescriptorSets::kVirtual,
                "addresses are passed as push data");

  checker.check(
    bindingsOf(bindings.getAllDescriptorsInSet(kType, 0U))
      == Indices{0U, 1U, 1U, 2U}
      && resourcesOf(bindings.getResourcesInSet(kType, 0U))
      == Indices{0U, kResource + kFsImage, kResource + kFsImage + 1U, kResource + kFsStorage}
      && bindings.getUniformBuffersInSet(kType, 0U).empty(),
    "set of the views");
  checker.check(resourcesOf(bindings.getUniformBuffersInSet(kType, 1U))
                  == Indices{kResource + kVsBuffer, kResource + kFsBuffer}
                  && bindings.getAllDescriptorsInSet(kType, 1U).size()
                  == 2U
                  && bindings.getResourcesInSet(kType, 1U).empty(),
                "set of the uniform buffers");

  SwvkDescriptorState views;
  views.dirtyViews(kFs);
  SwvkDescriptorState buffers;
  buffers.dirtyBuffers(kVs);
  SwvkDescriptorState geometry;
  geometry.dirtyStages(VK_SHADER_STAGE_GEOMETRY_BIT);
  checker.check(bindings.getDirtySetMask(kType, views)
                  == 1U
                  && bindings.getDirtySetMask(kType, buffers)
                  == 2U
                  && bindings.getDirtySetMask(kType, geometry)
                  == 0U,
                "dirty sets of a merged layout");
}

void checkGraphicsBindings(test::Checker& checker) {
  constexpr uint32t               kPushDataSize = 40U;
  const Setup                     Fake(Model::kLegacy, true);
  const SwvkDescriptorSetLayout   SamplerSet(Fake.device.ptr(), mixedSetKey());
  const SwvkDescriptorSetLayout   SpecSet(Fake.device.ptr(), mixedSetKey());
  const SwvkPipelineLayoutGlobals Globals = {
   .samplerSetLayout  = SamplerSet.getSetLayout(),
   .specDataSetLayout = SpecSet.getSetLayout(),
  };

  TestFactory                factory(Fake.device.ptr(), Globals);
  const SwvkPipelineBindings Bindings(Fake.device.ptr(), &factory, graphicsBuilder());

  checkMetadata(checker, Bindings);
  checkMergedBindings(checker, Bindings, 0U);

  // Merged
  const SwvkPipelineLayout*   pMerged = Bindings.getLayout(SwvkPipelineLayoutType::kMerged);
  const fake::PipelineLayout& merged  = *fake::state().pipelineLayouts.back();
  checker.check(
    merged.setLayouts
      == dakt::vector<VkDescriptorSetLayout>{Globals.samplerSetLayout,
                                             pMerged->getDescriptorSetLayout(0U)->getSetLayout(),
                                             pMerged->getDescriptorSetLayout(1U)->getSetLayout()}
      && merged.pushConstants.at(0U).size
      == kPushDataSize
      && merged.pushConstants.at(0U).stageFlags
      == (kVs | kFs),
    "Vulkan layout of a merged pipeline");

  const SwvkDescriptorSetLayoutKey Views   = makeSetKey({
   {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1U, kVs},
   {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2U, kFs},
   {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1U, kFs},
  });
  const SwvkDescriptorSetLayoutKey Buffers = makeSetKey({
   {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1U, kVs},
   {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1U, kFs},
  });
  checker.check(pMerged->getDescriptorSetLayout(0U)
                  == factory.createDescriptorSetLayout(Views)
                  && pMerged->getDescriptorSetLayout(1U)
                  == factory.createDescriptorSetLayout(Buffers),
                "set layouts of a merged pipeline");
  checker.check(pMerged->getBindPoint() == VK_PIPELINE_BIND_POINT_GRAPHICS, "graphics pipeline");
}

/// @brief Checks the independent layout of a pipeline library
/// @param pushBase Push data that is reserved for set offsets
void checkIndependentBindings(test::Checker& checker, Model model, uint32t pushBase) {
  constexpr auto                kType      = SwvkPipelineLayoutType::kIndependent;
  constexpr VkShaderStageFlags  kAll       = VK_SHADER_STAGE_ALL_GRAPHICS & (kStageMaskCount - 1U);
  constexpr uint32t             kAllBlocks = kStageMaskCount - 1U;
  constexpr uint32t             kUsedSize  = kMaxTotalPushDataSize - kMaxReservedPushDataSize;

  const Setup                   Fake(model, true);
  const SwvkDescriptorSetLayout SpecSet(Fake.device.ptr(), mixedSetKey());
  TestFactory factory(Fake.device.ptr(), {.specDataSetLayout = SpecSet.getSetLayout()});

  const SwvkPipelineBindings  Both(Fake.device.ptr(), &factory, graphicsBuilder());
  const SwvkPipelineBindings  Vertex(Fake.device.ptr(), &factory, vertexBuilder());
  const SwvkPipelineLayout*   pLayout = Both.getLayout(kType);
  const SwvkShaderBindingMap& map     = *Both.getBindingMap(kType);

  // Sampler heap in set 0, fragment shader in set 1, vertex shader in set 2, constants in set 3
  checkMapped(checker, map, kFs, kFsImage, SwvkShaderBinding(kFs, 1U, 0U));
  checkMapped(checker, map, kFs, kFsStorage, SwvkShaderBinding(kFs, 1U, 1U));
  checkMapped(checker, map, kFs, kFsBuffer, SwvkShaderBinding(kFs, 1U, 2U));
  checkMapped(checker, map, kVs, kVsStorage, SwvkShaderBinding(kVs, 2U, 0U));
  checkMapped(checker, map, kVs, kVsBuffer, SwvkShaderBinding(kVs, 2U, 1U));
  checkMapped(checker, map, kFs, kSamplerHeap, SwvkShaderBinding(kVs | kFs, 0U, 0U));
  checkMapped(checker, map, kFs, kSpecBinding, SwvkShaderBinding(kVs | kFs, 3U, 0U));
  checkMapped(checker, map, kVs, kSpecBinding, SwvkShaderBinding(kVs | kFs, 3U, 0U));

  // Every stage has the space it can use at most
  checker.check(pLayout->getPushDataMask()
                  == kAllBlocks
                  && pLayout->getPushData().getOffset()
                  == pushBase
                  && pLayout->getPushData().getSize()
                  == kUsedSize
                  && pLayout->getPushData().getStageMask()
                  == kAll,
                "push data of an independent layout");
  checker.check(map.mapPushData(kVs, 0U)
                  == pushBase
                  && map.mapPushData(kVs, kVsPushOffset)
                  == pushBase
                  + kVsPushOffset
                  && map.mapPushData(kFs, kFsPushOffset)
                  == pushBase
                  + kFsPushOffset,
                "push data offsets in an independent layout");
  checker.check(pLayout->usesSamplerHeap()
                  && Vertex.getLayout(kType)->usesSamplerHeap()
                  && pLayout->getDescriptorSetLayout(0U)->getBindingCount()
                  == 3U
                  && pLayout->getDescriptorSetLayout(1U)->getBindingCount()
                  == 2U,
                "sets of an independent layout");
  checker.check(Vertex.getLayout(kType)->getDescriptorSetLayout(0U)
                  == nullptr
                  && Vertex.getLayout(kType)->getDescriptorSetLayout(1U)
                  == pLayout->getDescriptorSetLayout(1U)
                  && Vertex.getLayout(SwvkPipelineLayoutType::kMerged)
                  == nullptr,
                "a vertex shader alone has no fragment set and no merged layout");

  SwvkDescriptorState vertexState;
  vertexState.dirtyViews(kVs);
  checker.check(Both.getDirtySetMask(kType, vertexState) == 2U,
                "dirty sets of an independent layout");
}

void checkHeapBindings(test::Checker& checker) {
  const Setup                Fake(Model::kHeap);
  TestFactory                factory(Fake.device.ptr(), {.samplerHeapReservedSize = kReservedSize});
  const SwvkPipelineBindings Bindings(Fake.device.ptr(), &factory, graphicsBuilder());

  checkMetadata(checker, Bindings);
  checker.check(Bindings.getLayout(SwvkPipelineLayoutType::kIndependent) == nullptr,
                "no independent layout without pipeline libraries");

  // One offset per set comes before the push data
  checkMergedBindings(checker, Bindings, 2U * kDwordSize);

  const SwvkPipelineLayout& layout   = *Bindings.getLayout(SwvkPipelineLayoutType::kMerged);
  auto                      mappings = mappingsOf(layout).subspan(1U);
  mappings                           = checkSetMappings(
    checker, mappings, *Fake.device, *layout.getDescriptorSetLayout(0U), 1U, 0U, 1U);
  mappings = checkSetMappings(
    checker, mappings, *Fake.device, *layout.getDescriptorSetLayout(1U), 2U, kDwordSize, 1U);

  checker.check(mappings.size()
                  == 1U
                  && isMapping(mappings[0U],
                               SwvkDescriptorSets::kVirtual,
                               0U,
                               VK_SPIRV_RESOURCE_TYPE_UNIFORM_BUFFER_BIT_EXT
                                 | VK_SPIRV_RESOURCE_TYPE_READ_ONLY_STORAGE_BUFFER_BIT_EXT
                                 | VK_SPIRV_RESOURCE_TYPE_READ_WRITE_STORAGE_BUFFER_BIT_EXT,
                               VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_ADDRESS_EXT)
                  && sourceData<uint32t>(mappings[0U])
                  == Bindings.getVaBindings(SwvkPipelineLayoutType::kMerged)[0U].getBlockOffset(),
                "mapping of an address in push data");
}

void checkComputeBindings(test::Checker& checker) {
  constexpr auto            kType = SwvkPipelineLayoutType::kMerged;

  const Setup               Fake(Model::kLegacy, true);
  TestFactory               factory(Fake.device.ptr(), {});

  SwvkPipelineLayoutBuilder builder(kCs);
  builder.addBindings(dakt::array{
   makeDescriptor(
     0U, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1U, 0U, SwvkDescriptorFlag::kUniformBuffer, kCs),
   makeDescriptor(1U, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1U, VK_ACCESS_SHADER_WRITE_BIT, {}, kCs),
  });

  const SwvkPipelineBindings Bindings(Fake.device.ptr(), &factory, builder);
  const SwvkPipelineLayout&  layout = *Bindings.getLayout(kType);

  checker.check(layout.getBindPoint()
                  == VK_PIPELINE_BIND_POINT_COMPUTE
                  && Bindings.getLayout(SwvkPipelineLayoutType::kIndependent)
                  == nullptr
                  && !layout.usesSamplerHeap()
                  && layout.getDescriptorSetLayout(0U)->getBindingCount()
                  == 2U
                  && layout.getDescriptorSetLayout(1U)
                  == nullptr
                  && fake::state().pipelineLayouts.back()->setLayouts.size()
                  == 1U,
                "a compute shader has everything in one set");
  checkMapped(checker, *Bindings.getBindingMap(kType), kCs, 1U, SwvkShaderBinding(kCs, 0U, 0U));
  checkMapped(checker, *Bindings.getBindingMap(kType), kCs, 0U, SwvkShaderBinding(kCs, 0U, 1U));

  // Without views, the set of the uniform buffers moves to the front
  SwvkPipelineLayoutBuilder buffers(kVs | kFs);
  buffers.addBindings(dakt::array{
   makeDescriptor(
     0U, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1U, 0U, SwvkDescriptorFlag::kUniformBuffer, kFs),
  });
  const SwvkPipelineBindings OneSet(Fake.device.ptr(), &factory, buffers);
  checkMapped(checker, *OneSet.getBindingMap(kType), kFs, 0U, SwvkShaderBinding(kFs, 0U, 0U));
  checker.check(OneSet.getUniformBuffersInSet(kType, 0U).size() == 1U, "empty sets are skipped");

  const SwvkPipelineBindings Nothing(
    Fake.device.ptr(), &factory, SwvkPipelineLayoutBuilder(kVs | kFs));
  checker.check(Nothing.getLayout(kType)
                  != nullptr
                  && fake::state().pipelineLayouts.back()->setLayouts.empty()
                  && Nothing.getNonemptyStageMask()
                  == 0U,
                "a pipeline without resources has a layout without sets");
}

void checkUnsupportedBindings(test::Checker& checker) {
  const Setup Fake(Model::kLegacy);
  TestFactory factory(Fake.device.ptr(), {});

  const auto  ErrorFor = [&](VkDescriptorType type, SwvkDescriptorFlags flags) -> dakt::string {
    SwvkPipelineLayoutBuilder builder(kVs | kFs);
    builder.addBindings(dakt::array{makeDescriptor(0U, type, 1U, 0U, flags, kFs)});

    return errorOf(
      [&]() -> void { const SwvkPipelineBindings Bindings(Fake.device.ptr(), &factory, builder); });
  };

  checker.check(ErrorFor(VK_DESCRIPTOR_TYPE_SAMPLER, {})
                  == "Sampler descriptor without push index found",
                "samplers cannot be descriptors");
  checker.check(ErrorFor(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, {})
                  == "Combined image/sampler descriptors not supported",
                "no combined image and sampler descriptors");
  checker.check(ErrorFor(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SwvkDescriptorFlag::kPushData)
                  == "No push data mapping found for offset 192",
                "push data resources need a push data block");
}

/// @brief Every object that the tests created is destroyed exactly once
void checkDestroyed(test::Checker& checker) {
  const auto DestroyedOnce = [](const auto& object) -> bool { return object->destroyCalls == 1; };

  checker.check(!fake::state().setLayouts.empty()
                  && dakt::ranges::all_of(fake::state().setLayouts, DestroyedOnce),
                "set layouts are destroyed once");
  checker.check(!fake::state().updateTemplates.empty()
                  && dakt::ranges::all_of(fake::state().updateTemplates, DestroyedOnce),
                "update templates are destroyed once");
  checker.check(!fake::state().pipelineLayouts.empty()
                  && dakt::ranges::all_of(fake::state().pipelineLayouts, DestroyedOnce),
                "pipeline layouts are destroyed once");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  checkAccessOp(checker);
  checkDescriptorState(checker);
  checkShaderDescriptor(checker);
  checkArrayElements(checker);
  checkOrder(checker);
  checkPushDataBlock(checker);
  checkPushDataMerge(checker);
  checkPushDataPlacement(checker);
  checkSmallBindings(checker);
  checkLayoutKey(checker);
  checkAddressBindingLimit(checker);
  checkEmptyContainers(checker);

  checkSetLayoutKey(checker);
  checkLegacySetLayout(checker);
  checkBufferSetLayout(checker);
  checkHeapSetLayout(checker);
  checkLegacyPipelineLayout(checker);
  checkBufferPipelineLayout(checker);
  checkHeapPipelineLayout(checker);
  checkGatherPushData(checker);
  checkBindingMap(checker);
  checkBuilder(checker);
  checkGraphicsBindings(checker);
  checkIndependentBindings(checker, Model::kLegacy, 0U);
  checkIndependentBindings(checker, Model::kHeap, kMaxReservedPushDataSize);
  checkHeapBindings(checker);
  checkComputeBindings(checker);
  checkUnsupportedBindings(checker);
  checkDestroyed(checker);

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
