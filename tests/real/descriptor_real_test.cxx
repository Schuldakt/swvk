/// @file descriptor_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks descriptors, their layouts and pools on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <emmintrin.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <span>
#include <string_view>
#include <unordered_set>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_info.hxx>
#include <swtor-vk/descriptor_pool.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/stats.hxx>
#include <util/error.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::Model;
using test::real::RealDevice;

constexpr VkDeviceSize          kBufferSize   = 65'536U;

constexpr VkMemoryPropertyFlags kVidmem       = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kMappedVidmem = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
                                                | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

constexpr VkShaderStageFlags kGraphics = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

/// Resource descriptors that can be null
constexpr auto kNullableTypes          = dakt::to_array<VkDescriptorType>({
 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
 VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
 VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
 VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
 VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
});

/// @brief Asks the driver for a null descriptor
auto writeNullDescriptor(const SwvkDevice& device, VkDescriptorType type) -> SwvkDescriptor {
  const auto&    vkd = device.vkd();
  SwvkDescriptor result;

  if (device.canUseDescriptorHeap()) {
    auto info =
      vk::makeStruct<VkResourceDescriptorInfoEXT>(VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT);
    info.type                         = type;

    const VkHostAddressRangeEXT Range = result.getHostAddressRange();
    vkd->vkWriteResourceDescriptorsEXT(vkd->device(), 1U, &info, &Range);
  } else {
    auto info = vk::makeStruct<VkDescriptorGetInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT);
    info.type = type;

    vkd->vkGetDescriptorEXT(vkd->device(),
                            &info,
                            device.getDescriptorProperties().getDescriptorTypeInfo(type).size,
                            result.descriptor.data());
  }

  return result;
}

void checkProperties(test::Checker& checker, const RealDevice& real) {
  const SwvkDevice&               device = *real.device();
  const SwvkDescriptorProperties& info   = device.getDescriptorProperties();
  const Model                     Active = test::real::modelOf(device);

  if (Active == Model::kLegacy) {
    checker.check(info.getMaxDescriptorSize() == 0U, "the legacy model has no descriptor sizes");
    return;
  }

  checker.check(info.getMaxDescriptorSize()
                  <= SwvkDescriptor::kDataSize
                  && info.getDescriptorSetAlignment()
                  >= kCacheLineSize,
                "largest descriptor and set alignment");
  checker.check(info.getDescriptorTypeInfo(VK_DESCRIPTOR_TYPE_SAMPLER).size != 0U, "samplers");

  for (const VkDescriptorType Type : kNullableTypes) {
    const SwvkDescriptorTypeInfo TypeInfo = info.getDescriptorTypeInfo(Type);
    checker.check(TypeInfo.size != 0U && TypeInfo.size % TypeInfo.alignment == 0U,
                  "size and alignment of a descriptor type");

    if (Active == Model::kHeap) {
      checker.check(TypeInfo.size >= device.adapter()->vki()->vkGetPhysicalDeviceDescriptorSizeEXT(
                      device.adapter()->handle(), Type),
                    "the driver's size fits");
    }

    const SwvkDescriptor Expected = writeNullDescriptor(device, Type);
    checker.check(info.getNullDescriptor(Type)->descriptor == Expected.descriptor,
                  "null descriptors are those of the driver");
  }
}

/// @brief One descriptor of every kind that the frontend binds, from real resources
struct Resources {
    explicit Resources(const RealDevice& real)
        : buffer(real.device()->createBuffer(
            {
             .size   = kBufferSize,
             .usage  = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
                       | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                       | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
             .stages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
             .access = VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT,
            },
            kMappedVidmem))
        , image(real.device()->createImage(imageInfo(), kVidmem))
        , bufferView(buffer->createView({.format = VK_FORMAT_R32_UINT,
                                         .usage  = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
                                         .offset = 0U,
                                         .size   = kBufferSize}))
        , imageView(image->createView({.viewType   = VK_IMAGE_VIEW_TYPE_2D,
                                       .usage      = VK_IMAGE_USAGE_SAMPLED_BIT,
                                       .format     = VK_FORMAT_B8G8R8A8_UNORM,
                                       .aspects    = VK_IMAGE_ASPECT_COLOR_BIT,
                                       .mipCount   = 1U,
                                       .layerCount = 1U})) {}

    static auto imageInfo() -> SwvkImageCreateInfo {
      constexpr VkExtent3D kExtent = {.width = 64U, .height = 64U, .depth = 1U};

      SwvkImageCreateInfo  info;
      info.format      = VK_FORMAT_B8G8R8A8_UNORM;
      info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
      info.extent      = kExtent;
      info.numLayers   = 1U;
      info.mipLevels   = 1U;
      info.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      info.stages      = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      info.access      = VK_ACCESS_SHADER_READ_BIT;
      info.layout      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      return info;
    }

    /// @returns The descriptors in the order of @ref mixedKey
    [[nodiscard]] auto descriptors() const -> dakt::array<const SwvkDescriptor*, 4U> {
      return {
       imageView->getDescriptor(),
       imageView->getDescriptor(),
       bufferView->getDescriptor(false),
       bufferView->getDescriptor(true),
      };
    }

    Rc<SwvkBuffer>     buffer;
    Rc<SwvkImage>      image;
    Rc<SwvkBufferView> bufferView;
    Rc<SwvkImageView>  imageView;
};

/// @returns A set with two images, a texel buffer and a storage buffer
auto mixedKey() -> SwvkDescriptorSetLayoutKey {
  SwvkDescriptorSetLayoutKey key;
  key.add({VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2U, VK_SHADER_STAGE_FRAGMENT_BIT});
  key.add({VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1U, kGraphics});
  key.add({VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U, VK_SHADER_STAGE_VERTEX_BIT});
  return key;
}

auto singleKey(VkDescriptorType type, uint32t count = 1U) -> SwvkDescriptorSetLayoutKey {
  SwvkDescriptorSetLayoutKey key;
  key.add({type, count, kGraphics});
  return key;
}

/// @brief Writes descriptors to the memory that shaders would read them from
void checkUpdateList(test::Checker& checker, const RealDevice& real) {
  const Model Active = test::real::modelOf(*real.device());

  if (Active == Model::kLegacy) {
    return;
  }

  const Resources               Bound(real);
  const auto                    Descriptors = Bound.descriptors();
  const SwvkDescriptorSetLayout Layout(real.device().ptr(), mixedKey());

  const VkBufferUsageFlags      Usage = Active == Model::kHeap
                                          ? VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT
                                          : VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT;

  const Rc<SwvkBuffer>          Heap  = real.device()->createBuffer(
    {
     .size   = kBufferSize,
     .usage  = Usage,
     .stages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
     .access = VK_ACCESS_SHADER_READ_BIT,
    },
    kMappedVidmem);

  const dakt::span<dakt::byte> Memory(static_cast<dakt::byte*>(Heap->mapPtr(0U)), kBufferSize);
  const auto                   SetSize = static_cast<usize>(Layout.getMemorySize());

  checker.check(SetSize
                  != 0U
                  && SetSize
                  % real.device()->getDescriptorProperties().getDescriptorSetAlignment()
                  == 0U,
                "size of a set");

  // Two sets behind each other
  constexpr dakt::byte kUntouched{0xA5U};
  dakt::ranges::fill(Memory.first(3U * SetSize), kUntouched);

  for (usize set = 0U; set < 2U; set++) {
    Layout.update(Memory.subspan(set * SetSize, SetSize), Descriptors);
  }

  // The writes are non-temporal
  _mm_sfence();

  const auto Matches = [&](usize set, uint32t binding, uint32t element, usize index) -> bool {
    const SwvkDescriptorUpdateInfo Info = Layout.getBindingInfo(binding);
    const usize                    Size =
      real.device()->getDescriptorProperties().getDescriptorTypeInfo(Info.descriptorType).size;

    return dakt::ranges::equal(
      Memory.subspan((set * SetSize) + Info.offset + (element * Size), Size),
      dakt::as_bytes(dakt::span(Descriptors[index]->descriptor)).first(Size));
  };

  for (usize set = 0U; set < 2U; set++) {
    checker.check(Matches(set, 0U, 0U, 0U)
                    && Matches(set, 0U, 1U, 1U)
                    && Matches(set, 1U, 0U, 2U)
                    && Matches(set, 2U, 0U, 3U),
                  "descriptors arrive where the layout says");
  }

  checker.check(dakt::ranges::all_of(Memory.subspan(2U * SetSize, SetSize),
                                     [](dakt::byte value) -> bool { return value == kUntouched; }),
                "nothing is written past a set");

  if (Active == Model::kBuffer) {
    // Bind the memory, so that the driver and the validation layer see the address
    SwvkPipelineLayoutKey key(SwvkPipelineLayoutType::kMerged, {});
    key.addStages(kGraphics);
    key.setDescriptorSetLayouts(dakt::array<const SwvkDescriptorSetLayout*, 1U>{&Layout});
    const SwvkPipelineLayout Pipeline(real.device().ptr(), key, {});

    auto                     binding = vk::makeStruct<VkDescriptorBufferBindingInfoEXT>(
      VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT);
    binding.address = Heap->getSliceInfo().gpuAddress;
    binding.usage   = Heap->info().usage;

    test::real::execute(*real.device(), [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
      constexpr uint32t  kBufferIndex = 0U;
      const VkDeviceSize Offset       = Layout.getMemorySize();

      vkd.vkCmdBindDescriptorBuffersEXT(cmd, 1U, &binding);
      vkd.vkCmdSetDescriptorBufferOffsetsEXT(cmd,
                                             VK_PIPELINE_BIND_POINT_GRAPHICS,
                                             Pipeline.getPipelineLayout(),
                                             0U,
                                             1U,
                                             &kBufferIndex,
                                             &Offset);
    });
  }
}

/// @brief The set layout of the specialization data, which the pipeline manager will create
class SpecDataLayout {

  public:
    explicit SpecDataLayout(const SwvkDevice& device)
        : m_vkd(device.vkd()) {
      if (device.canUseDescriptorHeap()) {
        return;
      }

      const bool                         bBuffer = device.canUseDescriptorBuffer();

      const VkDescriptorSetLayoutBinding Binding = {
       .binding = 0U,
       .descriptorType =
         bBuffer ? VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
       .descriptorCount    = bBuffer ? uint32t{kMaxNumSpecConstants * sizeof(uint32t)} : 1U,
       .stageFlags         = VK_SHADER_STAGE_ALL_GRAPHICS,
       .pImmutableSamplers = nullptr,
      };

      auto info = vk::makeStruct<VkDescriptorSetLayoutCreateInfo>(
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
      info.bindingCount = 1U;
      info.pBindings    = &Binding;

      if (bBuffer) {
        info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
      }

      if (m_vkd->vkCreateDescriptorSetLayout(m_vkd->device(), &info, nullptr, &m_layout)
          != VK_SUCCESS) {
        throw SwvkError("Failed to create the set layout of the spec data");
      }
    }

    ~SpecDataLayout() { m_vkd->vkDestroyDescriptorSetLayout(m_vkd->device(), m_layout, nullptr); }

    SpecDataLayout(const SpecDataLayout&)                                  = delete;
    SpecDataLayout(SpecDataLayout&&)                                       = delete;
    auto               operator=(const SpecDataLayout&) -> SpecDataLayout& = delete;
    auto               operator=(SpecDataLayout&&) -> SpecDataLayout&      = delete;

    [[nodiscard]] auto handle() const noexcept -> VkDescriptorSetLayout { return m_layout; }

  private:
    Rc<vk::DeviceFn>      m_vkd;
    VkDescriptorSetLayout m_layout = VK_NULL_HANDLE;
};

void checkLayouts(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t             kSamplers  = 64U;
  constexpr uint32t             kPushSize  = 32U;
  constexpr uint32t             kStageSize = 40U;

  SwvkDevice*                   pDevice    = real.device().ptr();
  const Model                   Active     = test::real::modelOf(*pDevice);

  const SwvkDescriptorSetLayout Empty(pDevice, {});
  const SwvkDescriptorSetLayout Views(pDevice, mixedKey());
  const SwvkDescriptorSetLayout Buffers(pDevice, singleKey(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4U));

  for (const SwvkDescriptorSetLayout* pLayout : {&Empty, &Views, &Buffers}) {
    checker.check((pLayout->getSetLayout() != VK_NULL_HANDLE) == (Active != Model::kHeap),
                  "set layouts exist unless there is a descriptor heap");
    checker.check((pLayout->getSetUpdateTemplate() != VK_NULL_HANDLE)
                    == (Active == Model::kLegacy && !pLayout->isEmpty()),
                  "update templates are for legacy sets");
    checker.check((pLayout->getMemorySize() != 0U)
                    == (Active != Model::kLegacy && !pLayout->isEmpty()),
                  "memory size of a set");
  }

  // The sampler set only exists without a descriptor heap; the class has no layout there
  const SwvkDescriptorSetLayout Samplers(pDevice, singleKey(VK_DESCRIPTOR_TYPE_SAMPLER, kSamplers));
  const SpecDataLayout          SpecData(*pDevice);
  const SwvkPipelineLayoutGlobals Globals = {
   .samplerSetLayout        = Samplers.getSetLayout(),
   .specDataSetLayout       = SpecData.handle(),
   .samplerHeapReservedSize = 0U,
  };

  SwvkPipelineLayoutKey merged(SwvkPipelineLayoutType::kMerged,
                               SwvkPipelineLayoutFlag::kUsesSamplerHeap);
  merged.addStages(kGraphics);
  merged.addPushData(SwvkPushDataBlock(kGraphics, 0U, kPushSize, sizeof(uint32t), 0U));
  merged.addPushData(
    SwvkPushDataBlock(VK_SHADER_STAGE_FRAGMENT_BIT, kPushSize, kStageSize, sizeof(uint32t), 0U));
  merged.setDescriptorSetLayouts(dakt::array<const SwvkDescriptorSetLayout*, 2U>{&Views, &Buffers});

  const SwvkPipelineLayout Merged(pDevice, merged, Globals);
  checker.check((Merged.getPipelineLayout() != VK_NULL_HANDLE) == (Active != Model::kHeap),
                "pipeline layouts exist unless there is a descriptor heap");
  checker.check(Merged.getDescriptorMemorySize()
                  == Views.getMemorySize()
                  + Buffers.getMemorySize()
                  && Merged.getPushData().getSize()
                  == kPushSize
                  + kStageSize,
                "sizes of a merged layout");
  checker.check((Merged.getMappingInfo().mappingCount != 0U) == (Active == Model::kHeap),
                "only descriptor heaps need mappings");

  // The largest amount of push data
  SwvkPipelineLayoutKey compute(SwvkPipelineLayoutType::kMerged, {});
  compute.addStages(VK_SHADER_STAGE_COMPUTE_BIT);
  compute.addPushData(SwvkPushDataBlock(
    VK_SHADER_STAGE_COMPUTE_BIT, 0U, uint32t{kMaxTotalPushDataSize}, sizeof(uint32t), 0U));
  compute.setDescriptorSetLayouts(dakt::array<const SwvkDescriptorSetLayout*, 1U>{&Empty});
  const SwvkPipelineLayout Compute(pDevice, compute, Globals);
  checker.check(Compute.getBindPoint() == VK_PIPELINE_BIND_POINT_COMPUTE, "a compute layout");

  if (!pDevice->canUseGraphicsPipelineLibrary()) {
    return;
  }

  // The layout of a pipeline library that only knows its own set
  SwvkPipelineLayoutKey library(SwvkPipelineLayoutType::kIndependent, {});
  library.addStages(VK_SHADER_STAGE_FRAGMENT_BIT);
  library.setDescriptorSetLayouts(dakt::array<const SwvkDescriptorSetLayout*, 2U>{&Views, nullptr});

  const SwvkPipelineLayout Library(pDevice, library, Globals);
  checker.check(Library.getSpecDataMemorySize() >= kMaxNumSpecConstants * sizeof(uint32t),
                "room for the specialization constants");
}

/// @brief Legacy sets: allocation, updates with a template, and binding
void checkSets(test::Checker& checker, const RealDevice& real) {
  if (test::real::modelOf(*real.device()) != Model::kLegacy) {
    return;
  }

  SwvkDevice*                   pDevice = real.device().ptr();
  const Resources               Bound(real);
  const SwvkDescriptorSetLayout Views(pDevice, mixedKey());
  const SwvkDescriptorSetLayout Buffers(pDevice, singleKey(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER));

  SwvkPipelineLayoutKey         key(SwvkPipelineLayoutType::kMerged, {});
  key.addStages(kGraphics);
  key.setDescriptorSetLayouts(dakt::array<const SwvkDescriptorSetLayout*, 2U>{&Views, &Buffers});
  const SwvkPipelineLayout         Layout(pDevice, key, {});

  const Rc<SwvkDescriptorPool>     Pool = makeRc<SwvkDescriptorPool>(pDevice);
  dakt::array<VkDescriptorSet, 2U> sets = {};
  Pool->alloc(1U, &Layout, 3U, sets);
  checker.check(sets[0U] != VK_NULL_HANDLE && sets[1U] != VK_NULL_HANDLE, "sets are allocated");

  dakt::array<SwvkLegacyDescriptor, 4U> views;
  dakt::ranges::transform(
    Bound.descriptors(), views.begin(), [](const SwvkDescriptor* descriptor) -> auto {
      return descriptor->legacy;
    });
  const SwvkLegacyDescriptor Constants = Bound.buffer->getDescriptor(0U, kBufferSize);

  test::real::execute(*pDevice, [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
    vkd.vkUpdateDescriptorSetWithTemplate(
      vkd.device(), sets[0U], Views.getSetUpdateTemplate(), views.data());
    vkd.vkUpdateDescriptorSetWithTemplate(
      vkd.device(), sets[1U], Buffers.getSetUpdateTemplate(), &Constants);
    vkd.vkCmdBindDescriptorSets(cmd,
                                Layout.getBindPoint(),
                                Layout.getPipelineLayout(),
                                0U,
                                static_cast<uint32t>(sets.size()),
                                sets.data(),
                                0U,
                                nullptr);
  });
}

/// @brief Fills several descriptor pools and recycles them
void checkPools(test::Checker& checker, const RealDevice& real) {
  constexpr usize   kCount      = 3'000U;
  constexpr uint64t kFirstFrame = 1U;
  constexpr uint64t kLastFrame  = 2U;

  const SwvkDevice& device      = *real.device();

  if (test::real::modelOf(device) != Model::kLegacy) {
    return;
  }

  const auto PoolCount = [&real]() -> uint64t {
    return real.device()->getStatCounters().getCtr(SwvkStatCounter::kDescriptorPoolCount);
  };

  // More images per set than a pool has for all its sets, so that pools run out of descriptors
  const SwvkDescriptorSetLayout Layout(real.device().ptr(),
                                       singleKey(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 3U));

  {
    const Rc<SwvkDescriptorPool>         Pool = makeRc<SwvkDescriptorPool>(real.device().ptr());
    dakt::unordered_set<VkDescriptorSet> sets;

    for (usize i = 0U; i < kCount; i++) {
      sets.insert(Pool->alloc(kFirstFrame, &Layout));
    }

    const uint64t Created = PoolCount();
    checker.check(sets.size() == kCount && !sets.contains(VK_NULL_HANDLE), "sets are different");
    checker.check(Created >= 3U, "a full pool is followed by a new one");

    Pool->notifyCompletion(kFirstFrame);

    for (usize i = 0U; i < kCount; i++) {
      static_cast<void>(Pool->alloc(kLastFrame, &Layout));
    }

    checker.check(PoolCount() <= Created + 1U, "completed pools are used again");

    SwvkStatCounters counters;
    Pool->updateStats(counters);
    checker.check(counters.getCtr(SwvkStatCounter::kDescriptorSetCount) == 2U * kCount,
                  "allocated sets are counted");
  }

  checker.check(PoolCount() == 0U, "all pools are destroyed");
}

void run(test::Checker& checker) {
  test::real::forEachModel(checker, [&checker](const RealDevice& real) -> void {
    checkProperties(checker, real);
    checkUpdateList(checker, real);
    checkLayouts(checker, real);
    checkSets(checker, real);
    checkPools(checker, real);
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
