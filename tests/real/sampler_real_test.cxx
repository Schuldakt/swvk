/// @file sampler_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks samplers and the sampler pool of the device on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <bit>
#include <cstdlib>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/sampler.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::Model;
using test::real::RealDevice;

using Color                  = dakt::array<float, 4>;
using Samplers               = dakt::vector<Rc<SwvkSampler>>;

/// The D3D9 texture address modes
constexpr auto kAddressModes = dakt::to_array<VkSamplerAddressMode>({
 VK_SAMPLER_ADDRESS_MODE_REPEAT,
 VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
 VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
 VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
 VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
});

/// The highest level of detail, as the frontend sets it for textures with mip maps
constexpr float kMaxLod      = 16.0F;

/// @returns A key for a texture with mip maps, as the frontend builds it
auto makeKey(VkFilter filter, VkSamplerAddressMode address) -> SwvkSamplerKey {
  SwvkSamplerKey key;
  key.setFilter(filter,
                filter,
                filter == VK_FILTER_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR
                                           : VK_SAMPLER_MIPMAP_MODE_NEAREST);
  key.setAddressModes(address, address, address);
  key.setLodRange(0.0F, kMaxLod, 0.0F);
  return key;
}

/// @returns A key with border address modes for an image view of the given format
auto makeBorderKey(const Color& color, VkFormat format) -> SwvkSamplerKey {
  SwvkSamplerKey key = makeKey(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
  key.setBorderColor(dakt::bit_cast<VkClearColorValue>(color));
  key.setViewProperties({}, format);
  return key;
}

/// @returns Every combination of filters and address modes
auto filterKeys() -> dakt::vector<SwvkSamplerKey> {
  dakt::vector<SwvkSamplerKey> keys;

  for (const VkFilter Min : {VK_FILTER_NEAREST, VK_FILTER_LINEAR}) {
    for (const VkFilter Mag : {VK_FILTER_NEAREST, VK_FILTER_LINEAR}) {
      for (const VkSamplerMipmapMode Mip :
           {VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_MIPMAP_MODE_LINEAR}) {
        for (const VkSamplerAddressMode Address : kAddressModes) {
          SwvkSamplerKey key = makeKey(Min, Address);
          key.setFilter(Min, Mag, Mip);
          keys.push_back(key);
        }
      }
    }
  }

  return keys;
}

/// @returns Mixed address modes, cube maps, depth comparison, anisotropy and levels of detail
auto specialKeys() -> dakt::vector<SwvkSamplerKey> {
  constexpr auto               kAnisotropies = dakt::to_array<uint32t>({1U, 2U, 4U, 8U, 16U});
  constexpr auto               kBiases       = dakt::to_array<float>({-2.0F, -0.5F, 0.75F, 3.0F});
  constexpr auto               kMinLods      = dakt::to_array<float>({1.0F, 4.0F, 12.0F});

  const SwvkSamplerKey         Base = makeKey(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT);

  dakt::vector<SwvkSamplerKey> keys;

  keys.push_back(Base);
  keys.back().setAddressModes(VK_SAMPLER_ADDRESS_MODE_REPEAT,
                              VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT);

  // A cube map without filtering across its faces
  keys.push_back(makeKey(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE));
  keys.back().setLegacyCubeFilter(true);

  // A shadow map
  keys.push_back(makeKey(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE));
  keys.back().setDepthCompare(true, VK_COMPARE_OP_LESS_OR_EQUAL);

  // A texture without mip maps
  keys.push_back(Base);
  keys.back().setLodRange(0.0F, 1.0F, 0.0F);

  for (const uint32t Anisotropy : kAnisotropies) {
    keys.push_back(Base);
    keys.back().setAniso(Anisotropy);
  }

  for (const float fBias : kBiases) {
    keys.push_back(Base);
    keys.back().setLodRange(0.0F, kMaxLod, fBias);
  }

  for (const float fMinLod : kMinLods) {
    keys.push_back(Base);
    keys.back().setLodRange(fMinLod, kMaxLod, 0.0F);
  }

  return keys;
}

/// @returns Border colors: those that every device has, and custom ones
auto borderKeys() -> dakt::vector<SwvkSamplerKey> {
  constexpr auto               kColors = dakt::to_array<Color>({
   { 0.0F, 0.0F,  0.0F, 0.0F},
   { 0.0F, 0.0F,  0.0F, 1.0F},
   { 1.0F, 1.0F,  1.0F, 1.0F},
   { 1.0F, 0.0F,  0.0F, 1.0F},
   {0.25F, 0.5F, 0.75F, 1.0F},
   { 0.5F, 0.5F,  0.5F, 0.0F},
  });

  dakt::vector<SwvkSamplerKey> keys;

  for (const Color& color : kColors) {
    for (const VkFormat Format :
         {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_BC3_UNORM_BLOCK}) {
      keys.push_back(makeBorderKey(color, Format));
    }
  }

  // The view of an L8 texture
  keys.push_back(makeBorderKey(kColors.back(), VK_FORMAT_R8_UNORM));
  keys.back().setViewProperties({.r = VK_COMPONENT_SWIZZLE_R,
                                 .g = VK_COMPONENT_SWIZZLE_R,
                                 .b = VK_COMPONENT_SWIZZLE_R,
                                 .a = VK_COMPONENT_SWIZZLE_ONE},
                                VK_FORMAT_R8_UNORM);

  // Shadow maps with a border
  for (const float fDepth : {0.0F, 0.5F, 1.0F}) {
    keys.push_back(makeBorderKey({fDepth, fDepth, fDepth, fDepth}, VK_FORMAT_D32_SFLOAT));
    keys.back().setDepthCompare(true, VK_COMPARE_OP_LESS_OR_EQUAL);
  }

  return keys;
}

/// @brief Creates the samplers that D3D9 can ask for, and asks for each of them again
void checkCombinations(test::Checker& checker, const RealDevice& real) {
  SwvkDevice&                  device   = *real.device();
  const bool                   bObjects = !device.canUseDescriptorHeap() || device.hasCudaInterop();
  const uint32t                Before   = device.getSamplerStats().liveCount;

  dakt::vector<SwvkSamplerKey> keys     = filterKeys();

  for (const auto& more : {specialKeys(), borderKeys()}) {
    keys.insert(keys.end(), more.begin(), more.end());
  }

  checker.check(Before == 1U, "a new device has a default sampler");

  Samplers                     samplers;
  dakt::unordered_set<uint32t> indices;

  for (const SwvkSamplerKey& key : keys) {
    const Rc<SwvkSampler>&      sampler    = samplers.emplace_back(device.createSampler(key));
    const SwvkSamplerDescriptor Descriptor = sampler->getDescriptor();

    checker.check(sampler->key().eq(key), "the sampler has the properties that were asked for");
    checker.check((Descriptor.samplerObject != VK_NULL_HANDLE) == bObjects,
                  "sampler objects exist unless there is a descriptor heap");
    checker.check(Descriptor.samplerIndex < SwvkSamplerPool::kMaxSamplerCount,
                  "index of a sampler");
    indices.insert(Descriptor.samplerIndex);
  }

  checker.check(indices.size() == keys.size(),
                "every key is different and has an index of its own");
  // The default sampler is a plain linear one with clamped addresses, which is among the keys
  checker.check(indices.contains(0U) && device.getSamplerStats().liveCount == keys.size(),
                "samplers in use, one of them is the default sampler");

  bool same = true;

  for (usize i = 0U; i < keys.size(); i++) {
    same = same && device.createSampler(keys[i]) == samplers[i];
  }

  checker.check(same && device.getSamplerStats().liveCount == keys.size(),
                "equal keys share a sampler");

  // Unused samplers are kept, and used again
  const SwvkSampler* pFirst = samplers.front().ptr();
  samplers.clear();
  checker.check(device.getSamplerStats().liveCount == Before, "no sampler is in use anymore");
  checker.check(device.createSampler(keys.front()).ptr() == pFirst, "an unused sampler comes back");
}

/// @brief Uses more samplers than the pool has, so that slots are recycled
void checkLimit(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kCount = SwvkSamplerPool::kMaxSamplerCount;

  SwvkDevice&       device = *real.device();

  const auto        KeyFor = [](uint32t index) -> SwvkSamplerKey {
    SwvkSamplerKey key     = makeKey(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    // In steps of 1/256, which is what a key can tell apart
    key.properties.lodBias = index;
    return key;
  };

  Samplers samplers;

  // One slot belongs to the default sampler
  while (samplers.size() + 1U < kCount) {
    samplers.push_back(device.createSampler(KeyFor(static_cast<uint32t>(samplers.size()))));
  }

  checker.check(device.getSamplerStats().liveCount == kCount, "every slot is in use");

  const Rc<SwvkSampler> Extra = device.createSampler(KeyFor(kCount));
  checker.check(Extra->getDescriptor().samplerIndex == 0U && !Extra->key().eq(KeyFor(kCount)),
                "a full pool gives the default sampler");

  const uint16t Freed = samplers.back()->getDescriptor().samplerIndex;
  samplers.pop_back();

  const Rc<SwvkSampler> Recycled = device.createSampler(KeyFor(kCount));
  checker.check(
    Recycled->getDescriptor().samplerIndex == Freed && Recycled->key().eq(KeyFor(kCount)),
    "an unused slot is taken over");
}

/// @brief Checks which global objects exist, and where the heap is
void checkBindings(test::Checker& checker, const RealDevice& real) {
  SwvkDevice&                         device = *real.device();
  const Model                         Active = test::real::modelOf(device);

  const SwvkSamplerDescriptorSet      Set    = device.getSamplerDescriptorSet();
  const SwvkDescriptorHeapBindingInfo Heap   = device.getSamplerDescriptorHeap();

  checker.check((Set.set != VK_NULL_HANDLE)
                  == (Active == Model::kLegacy)
                  && (Set.layout != VK_NULL_HANDLE)
                  == (Active != Model::kHeap),
                "global sampler set and its layout");

  if (Active == Model::kLegacy) {
    checker.check(Heap.buffer == VK_NULL_HANDLE && Heap.gpuAddress == 0U && Heap.bufferSize == 0U,
                  "the legacy model has no sampler heap");
    return;
  }

  const auto&        heapInfo   = device.properties().extDescriptorHeap;
  const auto&        bufferInfo = device.properties().extDescriptorBuffer;
  const bool         bHeap      = Active == Model::kHeap;

  const VkDeviceSize Alignment =
    bHeap ? heapInfo.samplerHeapAlignment : bufferInfo.descriptorBufferOffsetAlignment;
  const VkDeviceSize Reserved = bHeap ? heapInfo.minSamplerHeapReservedRange : 0U;
  const VkDeviceSize Size =
    bHeap ? heapInfo.samplerDescriptorSize : bufferInfo.samplerDescriptorSize;

  checker.check(
    Heap.buffer != VK_NULL_HANDLE && Heap.gpuAddress != 0U && Heap.gpuAddress % Alignment == 0U,
    "address of the sampler heap");
  checker.check(Heap.reservedSize
                  == Reserved
                  && Heap.bufferSize
                  >= Reserved
                  + (Size * SwvkSamplerPool::kMaxSamplerCount),
                "the sampler heap has room for every sampler");
}

/// @brief Binds the global set or heap, so that the driver and the validation layer look at it
void checkBinding(const RealDevice& real) {
  constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

  SwvkDevice&                  device  = *real.device();
  const SwvkSamplerDescriptorSet      Set  = device.getSamplerDescriptorSet();
  const SwvkDescriptorHeapBindingInfo Heap = device.getSamplerDescriptorHeap();

  if (device.canUseDescriptorHeap()) {
    auto info = vk::makeStruct<VkBindHeapInfoEXT>(VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT);
    info.heapRange.address = Heap.gpuAddress;
    info.heapRange.size    = Heap.bufferSize;
    info.reservedRangeSize = Heap.reservedSize;

    test::real::execute(device, [&info](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
      vkd.vkCmdBindSamplerHeapEXT(cmd, &info);
    });
    return;
  }

  // The sampler set is the first one of a pipeline that uses samplers
  const SwvkDescriptorSetLayout Empty(&device, {});
  SwvkPipelineLayoutKey         key(SwvkPipelineLayoutType::kMerged,
                                    SwvkPipelineLayoutFlag::kUsesSamplerHeap);
  key.addStages(kStages);
  key.setDescriptorSetLayouts(dakt::array<const SwvkDescriptorSetLayout*, 1U>{&Empty});

  const SwvkPipelineLayout Layout(&device,
                                  key,
                                  {.samplerSetLayout        = Set.layout,
                                   .specDataSetLayout       = VK_NULL_HANDLE,
                                   .samplerHeapReservedSize = 0U});

  test::real::execute(device, [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
    if (!device.canUseDescriptorBuffer()) {
      vkd.vkCmdBindDescriptorSets(
        cmd, Layout.getBindPoint(), Layout.getPipelineLayout(), 0U, 1U, &Set.set, 0U, nullptr);
      return;
    }

    constexpr uint32t      kIndex  = 0U;
    constexpr VkDeviceSize kOffset = 0U;

    auto                   binding = vk::makeStruct<VkDescriptorBufferBindingInfoEXT>(
      VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT);
    binding.address = Heap.gpuAddress;
    binding.usage =
      VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

    vkd.vkCmdBindDescriptorBuffersEXT(cmd, 1U, &binding);
    vkd.vkCmdSetDescriptorBufferOffsetsEXT(
      cmd, Layout.getBindPoint(), Layout.getPipelineLayout(), 0U, 1U, &kIndex, &kOffset);
  });
}

void run(test::Checker& checker) {
  test::real::forEachModel(checker, [&checker](const RealDevice& real) -> void {
    checkBindings(checker, real);
    checkCombinations(checker, real);
    checkBinding(real);
    checkLimit(checker, real);
  });
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
