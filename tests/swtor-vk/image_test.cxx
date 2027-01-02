/// @file image_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks images, image views and layout tracking on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <support/fake_vulkan_image.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::fake::Device;
using test::fake::driver;
using test::fake::image::CreatedImage;
using test::fake::image::CreatedView;

namespace fake_image  = test::fake::image;
namespace fake_memory = test::fake::memory;

static_assert(dakt::is_base_of_v<SwvkPagedResource, SwvkImage>);
static_assert(!dakt::is_copy_constructible_v<SwvkImage>
              && !dakt::is_move_constructible_v<SwvkImage>
              && !dakt::is_copy_constructible_v<SwvkImageView>
              && !dakt::is_move_constructible_v<SwvkImageView>);

constexpr VkMemoryPropertyFlags kDeviceLocal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kHostVisible =
  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

constexpr VkImageUsageFlags  kFeedbackLoop = VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;

constexpr VkImageAspectFlags kDepthStencil =
  VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

constexpr uint32t kCubeFaces        = 6U;

/// Turns the unified layout path off, so that layouts are what was asked for
constexpr const char* kPlainLayouts = "swvk.enableUnifiedImageLayouts = False";

/// @brief A device with a memory allocator of its own
struct Setup {
    explicit Setup(const char* config = kPlainLayouts, const Device& device = Device()) {
      ::SetEnvironmentVariableA("SWVK_CONFIG", config);

      driver().devices     = {device};
      fake_memory::state() = {};
      fake_image::state()  = {};

      instance =
        makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &fake_memory::getInstanceProcAddr);
      logical = instance->enumAdapters(0U)->createDevice();
      countDeviceObjects();
      allocator = dakt::make_unique<SwvkMemoryAllocator>(logical.ptr());
    }

    [[nodiscard]] auto create(const SwvkImageCreateInfo& info,
                              VkMemoryPropertyFlags memory = kDeviceLocal) const -> Rc<SwvkImage> {
      return makeRc<SwvkImage>(logical.ptr(), info, *allocator, memory);
    }

    [[nodiscard]] auto import(const SwvkImageCreateInfo& info, VkImage handle) const
      -> Rc<SwvkImage> {
      return makeRc<SwvkImage>(logical.ptr(), info, handle, *allocator, kDeviceLocal);
    }

    /// @brief Remembers what the device has allocated for itself
    ///
    /// That is its sampler heap, unless it uses the legacy model.
    void countDeviceObjects() noexcept {
      deviceMemories = fake_memory::state().memories.size();
      deviceBuffers  = fake_memory::state().buffers.size();
    }

    /// @brief Destroys the allocator and with it all memory that is still cached
    /// @returns Whether only what the device was created with is left and nothing was misused
    [[nodiscard]] auto finish() -> bool {
      allocator                      = nullptr;

      const fake_memory::State& fake = fake_memory::state();
      return fake.memories.size()
             == deviceMemories
             && fake.buffers.size()
             == deviceBuffers
             && fake.images.empty()
             && fake.imageViews.empty()
             && fake.bufferViews.empty()
             && fake.errors
             == 0U;
    }

    Rc<SwvkInstance>                      instance;
    Rc<SwvkDevice>                        logical;
    dakt::unique_ptr<SwvkMemoryAllocator> allocator;

    /// Alive right after the device was created
    usize deviceMemories = 0U;
    usize deviceBuffers  = 0U;
};

/// @returns A sampled 2D color image with a full set of stages and the given size
auto colorImage(VkExtent3D extent, uint32t layers = 1U, uint32t mips = 1U) -> SwvkImageCreateInfo {
  SwvkImageCreateInfo info;
  info.type        = VK_IMAGE_TYPE_2D;
  info.format      = VK_FORMAT_R8G8B8A8_UNORM;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = extent;
  info.numLayers   = layers;
  info.mipLevels   = mips;
  info.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  info.stages      = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
  info.access      = VK_ACCESS_SHADER_READ_BIT;
  info.layout      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  return info;
}

constexpr VkExtent3D kSmall = {.width = 64U, .height = 32U, .depth = 1U};

/// @returns A view of the whole of @p image
auto fullView(const SwvkImage& image, VkImageViewType type, VkImageUsageFlags usage)
  -> SwvkImageViewKey {
  SwvkImageViewKey key;
  key.viewType   = type;
  key.usage      = usage;
  key.format     = image.info().format;
  key.aspects    = image.formatInfo()->aspectMask;
  key.mipCount   = static_cast<uint8t>(image.info().mipLevels);
  key.layerCount = static_cast<uint16t>(image.info().numLayers);
  return key;
}

auto lastImage() -> const CreatedImage& {
  return fake_image::state().images.back();
}

auto lastView() -> const CreatedView& {
  return fake_image::state().views.back();
}

void checkDefaults(test::Checker& checker) {
  const SwvkImageCreateInfo Create;
  checker.check(Create.type
                  == VK_IMAGE_TYPE_2D
                  && Create.format
                  == VK_FORMAT_UNDEFINED
                  && Create.tiling
                  == VK_IMAGE_TILING_OPTIMAL
                  && Create.layout
                  == VK_IMAGE_LAYOUT_UNDEFINED
                  && Create.initialLayout
                  == VK_IMAGE_LAYOUT_UNDEFINED
                  && Create.colorSpace
                  == VK_COLOR_SPACE_MAX_ENUM_KHR
                  && Create.viewFormats.empty()
                  && Create.debugName
                  == nullptr,
                "default create info");

  const SwvkImageUsageInfo Usage;
  checker.check((Usage.flags | Usage.usage | Usage.stages | Usage.access)
                  == 0U
                  && Usage.layout
                  == VK_IMAGE_LAYOUT_UNDEFINED
                  && Usage.colorSpace
                  == VK_COLOR_SPACE_MAX_ENUM_KHR
                  && Usage.viewFormats.empty()
                  && Usage.stableGpuAddress
                  == VK_FALSE,
                "default usage info changes nothing");
}

/// @brief Compares the create info the driver received with the one that was asked for
void checkCreateInfo(test::Checker& checker, const SwvkImageCreateInfo& info) {
  const VkImageCreateInfo& created = lastImage().info;

  checker.check(created.flags
                  == info.flags
                  && created.imageType
                  == info.type
                  && created.format
                  == info.format
                  && created.extent
                  == info.extent
                  && created.mipLevels
                  == info.mipLevels
                  && created.arrayLayers
                  == info.numLayers
                  && created.samples
                  == info.sampleCount
                  && created.tiling
                  == info.tiling
                  && created.initialLayout
                  == info.initialLayout,
                "create info is passed on");
  checker.check(
    created.sharingMode == VK_SHARING_MODE_EXCLUSIVE && created.queueFamilyIndexCount == 0U,
    "images are exclusive to a queue family");
}

void checkCreation(test::Checker& checker) {
  constexpr VkExtent3D kLine   = {.width = 256U, .height = 1U, .depth = 1U};
  constexpr VkExtent3D kVolume = {.width = 32U, .height = 16U, .depth = 8U};

  Setup                setup;

  SwvkImageCreateInfo  line  = colorImage(kLine, 3U, 4U);
  line.type                  = VK_IMAGE_TYPE_1D;

  SwvkImageCreateInfo volume = colorImage(kVolume, 1U, 2U);
  volume.type                = VK_IMAGE_TYPE_3D;
  volume.flags               = VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;

  SwvkImageCreateInfo cube   = colorImage(kSmall, kCubeFaces, 1U);
  cube.flags                 = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;

  SwvkImageCreateInfo target = colorImage(kSmall);
  target.sampleCount         = VK_SAMPLE_COUNT_4_BIT;
  target.usage               = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

  for (const SwvkImageCreateInfo& info : dakt::array{line, volume, cube, target}) {
    const Rc<SwvkImage> Image = setup.create(info);

    checkCreateInfo(checker, info);
    checker.check(lastImage().info.usage == info.usage, "usage is passed on");
    checker.check(lastImage().chain.empty(), "nothing is chained without view formats");
    checker.check(Image->handle() == lastImage().handle, "image handle");
    checker.check(
      Image->memFlags() == kDeviceLocal && Image->mapPtr(0U) == nullptr && Image->canRelocate(),
      "device-local images are not mapped and can move");
    checker.check(
      Image->getMemoryInfo().memory != VK_NULL_HANDLE && Image->getMemoryInfo().size != 0U,
      "image has memory");
    checker.check(Image->formatInfo() == lookupFormatInfo(info.format), "format info");
  }

  SwvkImageCreateInfo depth = colorImage(kSmall);
  depth.format              = VK_FORMAT_D32_SFLOAT_S8_UINT;

  const Rc<SwvkImage> Depth = setup.create(depth);
  checker.check(lastImage().info.usage
                  == (depth.usage | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)
                  && Depth->info().usage
                  == lastImage().info.usage,
                "depth-stencil images are always attachments");

  SwvkImageCreateInfo stages = colorImage(kSmall);
  stages.stages              = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
                               | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                               | VK_PIPELINE_STAGE_TRANSFER_BIT;
  checker.check(setup.create(stages)->getShaderStages()
                  == (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT),
                "shader stages follow from the pipeline stages");
}

void checkLifetime(test::Checker& checker) {
  Setup             setup;

  Rc<SwvkImage>     image = setup.create(colorImage(kSmall));
  Rc<SwvkImageView> view =
    image->createView(fullView(*image, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_USAGE_SAMPLED_BIT));

  checker.check(view->handle() != VK_NULL_HANDLE, "view is created");

  image = nullptr;
  checker.check(
    fake_memory::state().images.size() == 1U && view->image()->handle() == lastImage().handle,
    "a view keeps its image alive");

  view = nullptr;
  checker.check(fake_memory::state().images.empty() && fake_memory::state().imageViews.empty(),
                "the image goes with its last view");
  checker.check(setup.finish(), "nothing is leaked");
}

/// @brief The handle and the views of an image that was created during a present can be used
void checkPresenting(test::Checker& checker) {
  Setup      setup;
  const auto IsBound = []() -> bool {
    return fake_memory::fromHandle<fake_memory::Image>(lastImage().handle).memory != nullptr;
  };

  setup.allocator->setPresenting(true);

  {
    const Rc<SwvkImage> Image = setup.create(colorImage(kSmall));
    checker.check(!IsBound(), "an image is not bound to its memory during a present");
    checker.check(Image->handle() == lastImage().handle && IsBound(), "asking for it binds it");
  }

  {
    const Rc<SwvkImage>     Image = setup.create(colorImage(kSmall));
    const Rc<SwvkImageView> View =
      Image->createView(fullView(*Image, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_USAGE_SAMPLED_BIT));
    checker.check(!IsBound(), "a view that nothing uses does not bind it");
    checker.check(View->handle() != VK_NULL_HANDLE && IsBound(), "using the view does");
  }

  checker.check(fake_memory::state().images.size() == 2U, "both are destroyed after the present");

  setup.allocator->setPresenting(false);
  setup.allocator->performTimedTasks();
  checker.check(fake_memory::state().images.empty(), "and not later");
  checker.check(setup.finish(), "nothing is leaked");
}

/// @returns Whether creating an image throws the error of the backend
auto failsToCreate(const Setup& setup) -> bool {
  try {
    const Rc<SwvkImage> Image = setup.create(colorImage(kSmall));
    return false;
  } catch (const SwvkError&) {
    return true;
  }
}

void checkFailure(test::Checker& checker) {
  Setup setup;

  fake_memory::state().createImageFailures = 1U;
  checker.check(failsToCreate(setup), "an image that cannot be created throws");

  // No heap has room for anything
  fake_memory::state().heapLimits = {0U, 0U};
  checker.check(failsToCreate(setup), "an image without memory throws");
  checker.check(fake_memory::state().images.empty(), "the image is destroyed");

  fake_memory::state().heapLimits.clear();
  checker.check(!failsToCreate(setup), "the allocator is still usable");
  checker.check(setup.finish(), "failures leak nothing");
}

void checkFormatList(test::Checker& checker) {
  constexpr dakt::array kFormats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};
  constexpr dakt::array kAdded   = {
   VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_B8G8R8A8_UNORM};
  constexpr dakt::array kAll = {VK_FORMAT_R8G8B8A8_UNORM,
                                VK_FORMAT_R8G8B8A8_SRGB,
                                VK_FORMAT_R8G8B8A8_UINT,
                                VK_FORMAT_B8G8R8A8_UNORM};

  Setup                 setup;

  SwvkImageCreateInfo   info = colorImage(kSmall);
  info.viewFormats           = kFormats;

  const Rc<SwvkImage> Fixed  = setup.create(info);
  checker.check(lastImage().chain.empty(), "no format list without the mutable flag");

  info.flags                = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;

  const Rc<SwvkImage> Image = setup.create(info);
  checker.check(lastImage().chain
                  == dakt::vector{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO}
                  && dakt::ranges::equal(lastImage().viewFormats, kFormats),
                "mutable images pass the format list");
  checker.check(dakt::ranges::equal(Image->info().viewFormats, kFormats)
                  && Image->info().viewFormats.data()
                  != kFormats.data(),
                "the image keeps a copy of the list");
  checker.check(Image->isViewCompatible(VK_FORMAT_R8G8B8A8_UNORM)
                  && Image->isViewCompatible(VK_FORMAT_R8G8B8A8_SRGB)
                  && !Image->isViewCompatible(VK_FORMAT_R8G8B8A8_UINT),
                "view format compatibility");

  SwvkImageUsageInfo usage;
  usage.viewFormats                  = kAdded;

  Rc<SwvkResourceAllocation> storage = Image->allocateStorageWithUsage(usage, {});
  checker.check(dakt::ranges::equal(lastImage().viewFormats, kAll),
                "new storage gets the formats that are not in the list yet");
  checker.check(Image->info().viewFormats.size() == kFormats.size(),
                "allocating storage does not change the image");

  Image->assignStorageWithUsage(dakt::move(storage), usage);
  checker.check(dakt::ranges::equal(Image->info().viewFormats, kAll)
                  && Image->isViewCompatible(VK_FORMAT_B8G8R8A8_UNORM),
                "assigning it adds them to the image");

  // Without a list, the format of the image itself is all there is
  info.viewFormats         = {};
  const Rc<SwvkImage> Bare = setup.create(info);
  checker.check(lastImage().chain.empty()
                  && Bare->isViewCompatible(info.format)
                  && !Bare->isViewCompatible(VK_FORMAT_R8G8B8A8_SRGB),
                "no list is passed if there is none");

  constexpr dakt::array kPlaneFormats = {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM};
  info.format                         = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
  info.viewFormats                    = kPlaneFormats;
  const Rc<SwvkImage> Planar          = setup.create(info);
  checker.check(lastImage().chain.empty() && Planar->isViewCompatible(VK_FORMAT_R8_UNORM),
                "planar images do not pass the list");
}

/// @returns The Morton code of two or three coordinates, one bit at a time
auto interleave(dakt::span<const uint32t> coords) -> uint64t {
  constexpr uint32t kCoordBits = 16U;

  uint64t           result     = 0U;

  for (uint32t bit = 0U; bit < kCoordBits; bit++) {
    for (uint32t i = 0U; i < coords.size(); i++) {
      result |= uint64t{(coords[i] >> bit) & 1U} << ((bit * coords.size()) + i);
    }
  }

  return result;
}

/// @brief Compares the hazard tracking addresses of an image with upstream's formula
void checkAddresses(test::Checker& checker, const SwvkImage& image) {
  constexpr uint32t          kSubresourceBits = 48U;
  constexpr uint32t          kSliceBits       = 32U;
  constexpr int32t           kCoordCount      = 200;
  constexpr int32t           kStepX           = 73;
  constexpr int32t           kStepY           = 149;
  constexpr int32t           kStepZ           = 31;

  const SwvkImageCreateInfo& info             = image.info();

  for (uint32t mip = 0U; mip < info.mipLevels; mip++) {
    for (uint32t layer = 0U; layer < info.numLayers; layer++) {
      const uint64t Base = uint64t{(info.numLayers * mip) + layer} << kSubresourceBits;

      checker.check(image.getSubresourceStartAddress(mip, layer) == Base, "start address");
      checker.check(image.getSubresourceEndAddress(mip, layer)
                      == Base
                      + ((uint64t{1U} << kSubresourceBits) - 1U),
                    "end address");

      for (int32t i = 0; i < kCoordCount; i++) {
        const VkOffset3D Coord    = {.x = i * kStepX, .y = i * kStepY, .z = i * kStepZ};
        const auto       X        = static_cast<uint32t>(Coord.x);
        const auto       Y        = static_cast<uint32t>(Coord.y);
        const auto       Z        = static_cast<uint32t>(Coord.z);

        uint64t          expected = 0U;

        if (info.type == VK_IMAGE_TYPE_1D) {
          expected = X;
        } else if (info.type == VK_IMAGE_TYPE_2D) {
          expected = interleave(dakt::array{X, Y});
        } else if (info.format == VK_FORMAT_BC1_RGBA_UNORM_BLOCK) {
          expected = interleave(dakt::array{X, Y}) + (uint64t{Z} << kSliceBits);
        } else {
          expected = interleave(dakt::array{X, Y, Z});
        }

        checker.check(image.getSubresourceAddressAt(mip, layer, Coord) == Base + expected,
                      "address of a texel");
      }
    }
  }
}

/// @brief Compares the mip level sizes of an image with upstream's formula
void checkExtents(test::Checker& checker, const SwvkImage& image) {
  const VkExtent3D         Extent = image.info().extent;
  const VkImageAspectFlags Aspect = image.formatInfo()->aspectMask;

  for (uint32t mip = 0U; mip < image.info().mipLevels; mip++) {
    const VkExtent3D Expected = {
     .width  = dakt::max(Extent.width >> mip, 1U),
     .height = dakt::max(Extent.height >> mip, 1U),
     .depth  = dakt::max(Extent.depth >> mip, 1U),
    };

    checker.check(image.mipLevelExtent(mip) == Expected, "mip level size");
    checker.check(image.mipLevelExtent(mip, Aspect) == Expected, "mip level size of the aspect");

    const VkImageSubresourceLayers Layers = {
     .aspectMask     = Aspect,
     .mipLevel       = mip,
     .baseArrayLayer = 0U,
     .layerCount     = 1U,
    };
    VkImageSubresourceLayers otherAspect  = Layers;
    otherAspect.aspectMask                = VK_IMAGE_ASPECT_STENCIL_BIT;

    VkExtent3D smaller                    = Expected;
    smaller.width                        -= 1U;

    checker.check(image.isFullSubresource(Layers, Expected)
                    && !image.isFullSubresource(Layers, smaller)
                    && !image.isFullSubresource(otherAspect, Expected),
                  "full subresource");
  }
}

void checkArithmetic(test::Checker& checker) {
  constexpr VkExtent3D kOdd    = {.width = 100U, .height = 37U, .depth = 1U};
  constexpr VkExtent3D kVolume = {.width = 40U, .height = 24U, .depth = 12U};
  constexpr uint32t    kMips   = 6U;

  const Setup          Fake;

  SwvkImageCreateInfo  line  = colorImage(kOdd, 3U, 4U);
  line.type                  = VK_IMAGE_TYPE_1D;

  SwvkImageCreateInfo volume = colorImage(kVolume, 1U, 4U);
  volume.type                = VK_IMAGE_TYPE_3D;

  SwvkImageCreateInfo blocks = volume;
  blocks.format              = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;

  for (const SwvkImageCreateInfo& info :
       dakt::array{line, colorImage(kOdd, 3U, kMips), volume, blocks}) {
    const Rc<SwvkImage> Image = Fake.create(info);

    checkAddresses(checker, *Image);
    checkExtents(checker, *Image);
    checker.check(Image->getAvailableSubresources()
                    == VkImageSubresourceRange{.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                                               .baseMipLevel   = 0U,
                                               .levelCount     = info.mipLevels,
                                               .baseArrayLayer = 0U,
                                               .layerCount     = info.numLayers},
                  "available subresources");
  }

  SwvkImageCreateInfo planar   = colorImage(kSmall);
  planar.format                = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
  const Rc<SwvkImage>  Planar  = Fake.create(planar);
  constexpr VkExtent3D kChroma = {.width = 32U, .height = 16U, .depth = 1U};
  checker.check(Planar->mipLevelExtent(0U, VK_IMAGE_ASPECT_PLANE_0_BIT)
                  == kSmall
                  && Planar->mipLevelExtent(0U, VK_IMAGE_ASPECT_PLANE_1_BIT)
                  == kChroma,
                "planes have their own size");

  const uint64t Id = static_cast<uint64t>(Planar->getResourceId());
  checker.check(
    Id * alignof(SwvkResourceAllocation) == dakt::bit_cast<uintptrt>(Planar->storage().ptr()),
    "resource ID is the address of the storage");
}

/// @brief The layout of every subresource, tracked one at a time
class LayoutModel {

  public:
    LayoutModel(const SwvkImage& image, uint32t planes)
        : m_mips(image.info().mipLevels)
        , m_layers(image.info().numLayers)
        , m_layouts(usize{planes} * m_mips * m_layers, image.info().initialLayout) {}

    [[nodiscard]] auto at(uint32t plane, uint32t mip, uint32t layer) -> VkImageLayout& {
      return m_layouts[(((usize{plane} * m_mips) + mip) * m_layers) + layer];
    }

    /// @returns Every subresource of a range
    [[nodiscard]] auto select(const VkImageSubresourceRange& range)
      -> dakt::vector<VkImageLayout*> {
      dakt::vector<VkImageLayout*> result;

      for (const uint32t Plane : planesOf(range.aspectMask)) {
        for (uint32t m = 0U; m < range.levelCount; m++) {
          for (uint32t l = 0U; l < range.layerCount; l++) {
            result.push_back(&at(Plane, range.baseMipLevel + m, range.baseArrayLayer + l));
          }
        }
      }

      return result;
    }

    /// @returns The layout that all subresources of a range have in common, if there is one
    [[nodiscard]] auto query(const VkImageSubresourceRange& range) -> VkImageLayout {
      const dakt::vector<VkImageLayout*> Selected = select(range);
      const VkImageLayout                First    = *Selected.front();

      return dakt::ranges::all_of(
               Selected,
               [First](const VkImageLayout* pLayout) -> bool { return *pLayout == First; })
               ? First
               : VK_IMAGE_LAYOUT_MAX_ENUM;
    }

  private:
    uint32t                     m_mips;
    uint32t                     m_layers;
    dakt::vector<VkImageLayout> m_layouts;

    [[nodiscard]] static auto   planesOf(VkImageAspectFlags aspects) -> dakt::vector<uint32t> {
      dakt::vector<uint32t> planes;

      for (uint32t plane = 0U; plane < 3U; plane++) {
        if ((aspects & (VK_IMAGE_ASPECT_PLANE_0_BIT << plane)) != 0U) {
          planes.push_back(plane);
        }
      }

      return planes.empty() ? dakt::vector<uint32t>{0U} : planes;
    }
};

/// @brief Compares every subresource and a range with the model
void compareLayouts(test::Checker&                 checker,
                    const SwvkImage&               image,
                    LayoutModel&                   model,
                    const VkImageSubresourceRange& range) {
  const auto IsInitialized = [](VkImageLayout layout) -> bool {
    return layout != VK_IMAGE_LAYOUT_UNDEFINED && layout != VK_IMAGE_LAYOUT_PREINITIALIZED;
  };

  checker.check(image.queryLayout(range) == model.query(range), "layout of a range");
  checker.check(image.isInitialized(range)
                  == dakt::ranges::all_of(model.select(range),
                                          [&IsInitialized](const VkImageLayout* pLayout) -> bool {
                                            return IsInitialized(*pLayout);
                                          }),
                "initialization of a range");

  for (uint32t mip = 0U; mip < image.info().mipLevels; mip++) {
    for (uint32t layer = 0U; layer < image.info().numLayers; layer++) {
      VkImageAspectFlags aspects = image.formatInfo()->aspectMask;

      for (uint32t plane = 0U; aspects != 0U; plane++) {
        const VkImageSubresource Subresource = {
         .aspectMask = vk::getNextAspect(aspects),
         .mipLevel   = mip,
         .arrayLayer = layer,
        };
        const VkImageLayout Expected = model.at(plane, mip, layer);

        checker.check(image.queryLayout(Subresource) == Expected, "layout of a subresource");
        checker.check(image.isInitialized(Subresource) == IsInitialized(Expected),
                      "initialization of a subresource");
      }
    }
  }
}

/// @brief Tracks many layout changes and compares each result with the model
void checkTracking(test::Checker&                       checker,
                   SwvkImage&                           image,
                   dakt::span<const VkImageAspectFlags> aspects) {
  constexpr dakt::array kLayouts = {
   VK_IMAGE_LAYOUT_GENERAL,
   VK_IMAGE_LAYOUT_UNDEFINED,
   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
   VK_IMAGE_LAYOUT_PREINITIALIZED,
   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
  };
  constexpr uint32t kSteps      = 400U;
  constexpr uint32t kIncrement  = 0x9E3779B9U;
  constexpr uint32t kShift      = 16U;
  constexpr uint32t kFullPeriod = 16U;

  uint32t           state       = 0U;

  // Not random, but it does visit all kinds of combinations
  const auto Next               = [&state](uint32t limit) -> uint32t {
    state += kIncrement;
    return ((state ^ (state >> kShift)) >> 3U) % limit;
  };

  const auto NextRange = [&](VkImageAspectFlags aspect) -> VkImageSubresourceRange {
    const uint32t Mip   = Next(image.info().mipLevels);
    const uint32t Layer = Next(image.info().numLayers);

    return {
     .aspectMask     = aspect,
     .baseMipLevel   = Mip,
     .levelCount     = 1U + Next(image.info().mipLevels - Mip),
     .baseArrayLayer = Layer,
     .layerCount     = 1U + Next(image.info().numLayers - Layer),
    };
  };

  LayoutModel model(image, vk::getPlaneCount(image.formatInfo()->aspectMask));
  compareLayouts(checker, image, model, image.getAvailableSubresources());

  for (uint32t i = 0U; i < kSteps; i++) {
    const VkImageLayout           Layout = kLayouts[Next(kLayouts.size())];
    const VkImageSubresourceRange Range  = i % kFullPeriod == 0U
                                             ? image.getAvailableSubresources()
                                             : NextRange(aspects[Next(aspects.size())]);

    image.trackLayout(Range, Layout);

    for (VkImageLayout* pLayout : model.select(Range)) {
      *pLayout = Layout;
    }

    compareLayouts(checker, image, model, NextRange(aspects[Next(aspects.size())]));
  }
}

void checkLayouts(test::Checker& checker) {
  constexpr VkImageAspectFlags kPlanes =
    VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT | VK_IMAGE_ASPECT_PLANE_2_BIT;

  const Setup Fake;

  // 24 subresources, more than the image stores without allocating memory
  SwvkImageCreateInfo color = colorImage(kSmall, kCubeFaces, 4U);
  const Rc<SwvkImage> Color = Fake.create(color);
  checkTracking(checker, *Color, dakt::array{VkImageAspectFlags{VK_IMAGE_ASPECT_COLOR_BIT}});

  // Both aspects share one layout
  SwvkImageCreateInfo depth = colorImage(kSmall, 2U, 3U);
  depth.format              = VK_FORMAT_D24_UNORM_S8_UINT;
  depth.initialLayout       = VK_IMAGE_LAYOUT_PREINITIALIZED;
  const Rc<SwvkImage> Depth = Fake.create(depth);
  checker.check(lastImage().info.initialLayout == VK_IMAGE_LAYOUT_PREINITIALIZED,
                "initial layout is passed on");
  checkTracking(checker,
                *Depth,
                dakt::array{VkImageAspectFlags{VK_IMAGE_ASPECT_DEPTH_BIT},
                            VkImageAspectFlags{VK_IMAGE_ASPECT_STENCIL_BIT},
                            kDepthStencil});

  SwvkImageCreateInfo planar = colorImage(kSmall, 2U, 2U);
  planar.format              = VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM;
  const Rc<SwvkImage> Planar = Fake.create(planar);
  checkTracking(
    checker,
    *Planar,
    dakt::array{VkImageAspectFlags{VK_IMAGE_ASPECT_PLANE_0_BIT},
                VkImageAspectFlags{VK_IMAGE_ASPECT_PLANE_1_BIT},
                VkImageAspectFlags{VK_IMAGE_ASPECT_PLANE_2_BIT},
                VkImageAspectFlags{VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_2_BIT},
                kPlanes});
}

void checkPickLayout(test::Checker& checker) {
  constexpr dakt::array kLayouts = {
   VK_IMAGE_LAYOUT_GENERAL,
   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
  };
  constexpr VkImageLayout kLoop = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT;

  const Setup             Fake;

  const Rc<SwvkImage>     Optimal = Fake.create(colorImage(kSmall));
  const Rc<SwvkImage>     Loop    = Fake.create(colorImage(kSmall));
  Loop->setLayout(kLoop);

  SwvkImageCreateInfo linear = colorImage(kSmall);
  linear.tiling              = VK_IMAGE_TILING_LINEAR;
  const Rc<SwvkImage> Linear = Fake.create(linear, kHostVisible);

  checker.check(!Optimal->hasUnifiedLayout()
                  && Optimal->info().layout
                  == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                "without unified layouts the image keeps its layout");
  checker.check(Loop->info().layout == kLoop, "the layout can be changed");

  for (usize i = 0U; i < kLayouts.size(); i++) {
    const VkImageLayout Layout = kLayouts[i];

    checker.check(Optimal->pickLayout(Layout) == Layout, "optimal images use any layout");
    checker.check(Linear->pickLayout(Layout) == VK_IMAGE_LAYOUT_GENERAL,
                  "linear images are always general");
    checker.check(Loop->pickLayout(Layout) == (i < 3U ? Layout : kLoop),
                  "images with feedback loops only leave their layout for transfers");
  }
}

/// @returns A device that supports the unified image layouts extension
auto unifiedDevice() -> Device {
  Device device;
  device.driverId = VK_DRIVER_ID_NVIDIA_PROPRIETARY;
  device.extensions.emplace_back(VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);
  device.adjustFeatures = [](VkPhysicalDeviceFeatures2& features) -> void {
    if (auto* pUnified = test::fake::findStruct<VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR>(
          features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR);
        pUnified != nullptr) {
      pUnified->unifiedImageLayouts = VK_TRUE;
    }
  };
  return device;
}

void checkUnifiedLayout(test::Checker& checker) {
  SwvkImageCreateInfo loop     = colorImage(kSmall);
  loop.usage                  |= kFeedbackLoop;

  SwvkImageCreateInfo samples  = colorImage(kSmall);
  samples.sampleCount          = VK_SAMPLE_COUNT_4_BIT;

  SwvkImageUsageInfo addLoop;
  addLoop.usage  = kFeedbackLoop;
  addLoop.layout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT;

  {
    // RADV with a subgroup size of 32, but without the extension
    const Setup         Fake("");
    const Rc<SwvkImage> Image = Fake.create(colorImage(kSmall));

    checker.check(Image->hasUnifiedLayout()
                    && Image->info().layout
                    == VK_IMAGE_LAYOUT_GENERAL
                    && Image->pickLayout(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
                    == VK_IMAGE_LAYOUT_GENERAL,
                  "RADV images are always general");
    checker.check(!Fake.create(loop)->hasUnifiedLayout()
                    && !Fake.create(samples)->hasUnifiedLayout(),
                  "except for feedback loops and MSAA");

    Image->setLayout(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    checker.check(Image->info().layout == VK_IMAGE_LAYOUT_GENERAL,
                  "the layout of such an image cannot be changed");

    Image->assignStorageWithUsage(Image->storage(), addLoop);
    checker.check(!Image->hasUnifiedLayout() && Image->info().layout == addLoop.layout,
                  "adding feedback loops ends the unified layout");
  }

  {
    const Setup         Fake("", unifiedDevice());
    const Rc<SwvkImage> Image = Fake.create(colorImage(kSmall));

    checker.check(Image->hasUnifiedLayout()
                    && Fake.create(loop)->hasUnifiedLayout()
                    && Fake.create(samples)->hasUnifiedLayout(),
                  "with the extension every image is general");

    Image->assignStorageWithUsage(Image->storage(), addLoop);
    checker.check(Image->hasUnifiedLayout()
                    && Image->info().layout
                    == VK_IMAGE_LAYOUT_GENERAL
                    && (Image->info().usage & kFeedbackLoop)
                    != 0U,
                  "and stays that way with feedback loops");
  }

  {
    Device device;
    device.driverId = VK_DRIVER_ID_NVIDIA_PROPRIETARY;
    const Setup Fake("", device);
    checker.check(!Fake.create(colorImage(kSmall))->hasUnifiedLayout(),
                  "other drivers need the extension");
  }
}

void checkViewKeys(test::Checker& checker) {
  Setup               setup;
  const Rc<SwvkImage> Image = setup.create(colorImage(kSmall, 4U, 3U));

  SwvkImageViewKey key = fullView(*Image, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_USAGE_SAMPLED_BIT);
  key.mipIndex         = 1U;
  key.mipCount         = 2U;
  key.layerIndex       = 1U;
  key.layerCount       = 3U;
  key.packedSwizzle    = SwvkImageViewKey::packSwizzle({.r = VK_COMPONENT_SWIZZLE_B,
                                                        .g = VK_COMPONENT_SWIZZLE_G,
                                                        .b = VK_COMPONENT_SWIZZLE_R,
                                                        .a = VK_COMPONENT_SWIZZLE_ONE});

  const Rc<SwvkImageView> View = Image->createView(key);
  checker.check(fake_image::state().views.empty(), "Vulkan views are created on demand");
  checker.check(View == Image->createView(key), "the same key gives the same view");

  checker.check(View->type()
                  == key.viewType
                  && View->image()
                  == Image.ptr()
                  && View->formatInfo()
                  == lookupFormatInfo(key.format)
                  && View->info().layout
                  == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                "view properties");
  checker.check(View->subresources()
                  == VkImageSubresourceRange{.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                                             .baseMipLevel   = 1U,
                                             .levelCount     = 2U,
                                             .baseArrayLayer = 1U,
                                             .layerCount     = 3U}
                  && View->imageSubresources()
                  == View->subresources(),
                "view subresources");
  checker.check(View->mipLevelExtent(1U) == Image->mipLevelExtent(2U),
                "mip levels count from the first one in the view");

  const SwvkDescriptor*       pDescriptor = View->getDescriptor();
  const VkDescriptorImageInfo Legacy      = pDescriptor->legacy.image();
  checker.check(View->handle()
                  == lastView().handle
                  && Legacy.imageView
                  == lastView().handle
                  && Legacy.imageLayout
                  == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                "view handle and descriptor");
  checker.check(View->getDescriptor(VK_IMAGE_VIEW_TYPE_MAX_ENUM)
                  == pDescriptor
                  && View->getDescriptor(key.viewType)
                  == pDescriptor
                  && fake_image::state().views.size()
                  == 1U,
                "a Vulkan view is created once");

  const VkImageViewCreateInfo& created = lastView().info;
  checker.check(created.image
                  == Image->handle()
                  && created.viewType
                  == key.viewType
                  && created.format
                  == key.format
                  && created.subresourceRange
                  == View->subresources()
                  && created.components.r
                  == VK_COMPONENT_SWIZZLE_B
                  && created.components.a
                  == VK_COMPONENT_SWIZZLE_ONE
                  && lastView().usage
                  == VK_IMAGE_USAGE_SAMPLED_BIT,
                "Vulkan view create info");

  checker.check(View->handle(VK_IMAGE_VIEW_TYPE_2D)
                  == lastView().handle
                  && lastView().info.viewType
                  == VK_IMAGE_VIEW_TYPE_2D
                  && lastView().info.subresourceRange.layerCount
                  == 1U,
                "a compatible type has one layer if it is not arrayed");

  SwvkImageViewKey strict        = key;
  strict.allowTypeMismatch       = VK_FALSE;
  const Rc<SwvkImageView> Strict = Image->createView(strict);
  checker.check(Strict != View && Strict->matchesView(View), "different keys can match");
  checker.check(Strict->getDescriptor(VK_IMAGE_VIEW_TYPE_2D)
                  == nullptr
                  && Strict->handle(VK_IMAGE_VIEW_TYPE_2D)
                  == VK_NULL_HANDLE
                  && Strict->handle()
                  == View->handle(),
                "a strict view only has its own type, and shares the Vulkan view");
  checker.check(View->handle(VK_IMAGE_VIEW_TYPE_3D) == VK_NULL_HANDLE,
                "an incompatible type gives a null handle");
}

void checkViewRelations(test::Checker& checker) {
  const Setup            Fake;
  const Rc<SwvkImage>    Image = Fake.create(colorImage(kSmall, 4U, 4U));
  const Rc<SwvkImage>    Other = Fake.create(colorImage(kSmall, 4U, 4U));

  const SwvkImageViewKey Full =
    fullView(*Image, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_USAGE_SAMPLED_BIT);
  const Rc<SwvkImageView> View = Image->createView(Full);

  checker.check(View->matchesView(View) && View->checkSubresourceOverlap(View),
                "a view matches itself");

  const Rc<SwvkImageView> Foreign = Other->createView(Full);
  checker.check(!View->matchesView(Foreign) && !View->checkSubresourceOverlap(Foreign),
                "views of different images have nothing in common");

  SwvkImageViewKey format = Full;
  format.format           = VK_FORMAT_R8G8B8A8_SRGB;
  SwvkImageViewKey type   = Full;
  type.viewType           = VK_IMAGE_VIEW_TYPE_2D;
  SwvkImageViewKey usage  = Full;
  usage.usage             = VK_IMAGE_USAGE_STORAGE_BIT;
  checker.check(!View->matchesView(Image->createView(format))
                  && !View->matchesView(Image->createView(type))
                  && View->matchesView(Image->createView(usage)),
                "matching views have the same type and format, but any usage");

  for (uint32t a = 0U; a < 4U; a++) {
    for (uint32t b = 0U; b < 4U; b++) {
      SwvkImageViewKey first        = Full;
      first.mipIndex                = static_cast<uint8t>(a);
      first.mipCount                = 1U;
      SwvkImageViewKey second       = Full;
      second.layerIndex             = static_cast<uint16t>(b);
      second.layerCount             = 1U;
      SwvkImageViewKey third        = first;
      third.mipIndex                = static_cast<uint8t>(b);

      const Rc<SwvkImageView> First = Image->createView(first);
      checker.check(First->checkSubresourceOverlap(Image->createView(second)),
                    "a mip level and a layer overlap");
      checker.check(First->checkSubresourceOverlap(Image->createView(third)) == (a == b),
                    "different mip levels do not overlap");
    }
  }
}

void checkViewLayouts(test::Checker& checker) {
  struct Case {
      VkImageUsageFlags usage;
      VkImageLayout     color;
      VkImageLayout     depth;
  };

  constexpr auto      kCases = dakt::to_array<Case>({
   {                             .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
    .color = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    .depth = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL },
   {             .usage = VK_IMAGE_USAGE_SAMPLED_BIT | kFeedbackLoop,
    .color = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    .depth = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL },
   {                             .usage = VK_IMAGE_USAGE_STORAGE_BIT,
    .color = VK_IMAGE_LAYOUT_GENERAL,
    .depth = VK_IMAGE_LAYOUT_GENERAL                         },
   {                    .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
    .color = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    .depth = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL        },
   {            .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
    .color = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
    .depth = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL},
   {.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT,
    .color = VK_IMAGE_LAYOUT_UNDEFINED,
    .depth = VK_IMAGE_LAYOUT_UNDEFINED                       },
   {                        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
    .color = VK_IMAGE_LAYOUT_UNDEFINED,
    .depth = VK_IMAGE_LAYOUT_UNDEFINED                       },
  });

  const Setup         Fake;
  const Rc<SwvkImage> Color = Fake.create(colorImage(kSmall));

  SwvkImageCreateInfo depth = colorImage(kSmall);
  depth.format              = VK_FORMAT_D32_SFLOAT;
  const Rc<SwvkImage> Depth = Fake.create(depth);

  for (const Case& item : kCases) {
    const SwvkImageViewKey ColorKey = fullView(*Color, VK_IMAGE_VIEW_TYPE_2D, item.usage);
    const SwvkImageViewKey DepthKey = fullView(*Depth, VK_IMAGE_VIEW_TYPE_2D, item.usage);

    checker.check(Color->createView(ColorKey)->getLayout()
                    == item.color
                    && Depth->createView(DepthKey)->getLayout()
                    == item.depth,
                  "the view layout follows from its usage");

    SwvkImageViewKey explicitKey = ColorKey;
    explicitKey.layout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    checker.check(Color->createView(explicitKey)->getLayout()
                    == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  "unless the view defines one");
  }

  const Rc<SwvkImageView> Transfer =
    Color->createView(fullView(*Color, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_USAGE_TRANSFER_SRC_BIT));
  checker.check(Transfer->getDescriptor() == nullptr, "a transfer-only view has no Vulkan view");
}

/// @brief An image to create views of every type for
struct ViewTypeCase {
    VkImageType        imageType  = VK_IMAGE_TYPE_2D;
    VkImageCreateFlags flags      = 0U;
    VkImageViewType    nativeType = VK_IMAGE_VIEW_TYPE_2D;
    uint32t            layers     = 1U;
    uint32t            mips       = 1U;
    /// Layer count of the Vulkan view by view type, 0 if there is none
    dakt::array<uint32t, static_cast<usize>(VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) + 1U> expected = {};
};

void checkViewTypes(test::Checker& checker) {
  constexpr VkImageCreateFlags k2dCompatible   = VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
  constexpr VkImageCreateFlags kCubeCompatible = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;

  // The order of the view types is 1D, 2D, 3D, cube, 1D array, 2D array, cube array
  constexpr auto       kCases                  = dakt::to_array<ViewTypeCase>({
   {.imageType  = VK_IMAGE_TYPE_1D,
    .flags      = 0U,
    .nativeType = VK_IMAGE_VIEW_TYPE_1D_ARRAY,
    .layers     = 4U,
    .mips       = 1U,
    .expected   = {1U, 0U, 0U, 0U, 4U, 0U, 0U}  },
   {.imageType  = VK_IMAGE_TYPE_2D,
    .flags      = 0U,
    .nativeType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
    .layers     = 15U,
    .mips       = 1U,
    .expected   = {0U, 1U, 0U, 0U, 0U, 15U, 0U} },
   {.imageType  = VK_IMAGE_TYPE_2D,
    .flags      = kCubeCompatible,
    .nativeType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
    .layers     = 15U,
    .mips       = 2U,
    .expected   = {0U, 1U, 0U, 6U, 0U, 15U, 12U}},
   {.imageType  = VK_IMAGE_TYPE_2D,
    .flags      = kCubeCompatible,
    .nativeType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
    .layers     = 5U,
    .mips       = 1U,
    .expected   = {0U, 1U, 0U, 0U, 0U, 5U, 0U}  },
   {.imageType  = VK_IMAGE_TYPE_3D,
    .flags      = 0U,
    .nativeType = VK_IMAGE_VIEW_TYPE_3D,
    .layers     = 1U,
    .mips       = 1U,
    .expected   = {0U, 0U, 1U, 0U, 0U, 0U, 0U}  },
   {.imageType  = VK_IMAGE_TYPE_3D,
    .flags      = k2dCompatible,
    .nativeType = VK_IMAGE_VIEW_TYPE_3D,
    .layers     = 1U,
    .mips       = 1U,
    .expected   = {0U, 1U, 1U, 0U, 0U, 8U, 0U}  },
   {.imageType  = VK_IMAGE_TYPE_3D,
    .flags      = k2dCompatible,
    .nativeType = VK_IMAGE_VIEW_TYPE_3D,
    .layers     = 1U,
    .mips       = 2U,
    .expected   = {0U, 0U, 1U, 0U, 0U, 0U, 0U}  },
   {.imageType  = VK_IMAGE_TYPE_3D,
    .flags      = k2dCompatible,
    .nativeType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
    .layers     = 1U,
    .mips       = 2U,
    .expected   = {0U, 1U, 1U, 0U, 0U, 1U, 0U}  },
  });

  constexpr VkExtent3D kVolume                 = {.width = 16U, .height = 16U, .depth = 8U};

  const Setup          Fake;

  for (const ViewTypeCase& item : kCases) {
    SwvkImageCreateInfo info =
      colorImage(item.imageType == VK_IMAGE_TYPE_3D ? kVolume : kSmall, item.layers, item.mips);
    info.type                     = item.imageType;
    info.flags                    = item.flags;

    const Rc<SwvkImage>     Image = Fake.create(info);
    const Rc<SwvkImageView> View =
      Image->createView(fullView(*Image, item.nativeType, VK_IMAGE_USAGE_SAMPLED_BIT));

    for (usize i = 0U; i < item.expected.size(); i++) {
      const auto        Type     = static_cast<VkImageViewType>(i);
      const usize       Before   = fake_image::state().views.size();
      const VkImageView Handle   = View->handle(Type);
      const bool        bCreated = fake_image::state().views.size() == Before + 1U;

      checker.check(bCreated == (item.expected[i] != 0U) && bCreated == (Handle != VK_NULL_HANDLE),
                    "a Vulkan view is created for compatible types only");

      if (bCreated) {
        checker.check(lastView().info.viewType
                        == Type
                        && lastView().info.subresourceRange.layerCount
                        == item.expected[i],
                      "type and layer count of the Vulkan view");
      }
    }

    if (item.imageType == VK_IMAGE_TYPE_3D) {
      checker.check(View->imageSubresources().baseArrayLayer
                      == 0U
                      && View->imageSubresources().layerCount
                      == 1U
                      && View->imageSubresources().levelCount
                      == item.mips,
                    "a 3D image only has one layer");
    }
  }
}

void checkViewUsage(test::Checker& checker) {
  constexpr VkImageUsageFlags kColorTarget = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

  const Setup                 Fake;

  const auto Swizzled = [](const SwvkImage& image, VkImageUsageFlags usage) -> SwvkImageViewKey {
    SwvkImageViewKey key = fullView(image, VK_IMAGE_VIEW_TYPE_2D, usage);
    key.packedSwizzle    = SwvkImageViewKey::packSwizzle({.r = VK_COMPONENT_SWIZZLE_A,
                                                          .g = VK_COMPONENT_SWIZZLE_A,
                                                          .b = VK_COMPONENT_SWIZZLE_A,
                                                          .a = VK_COMPONENT_SWIZZLE_A});
    return key;
  };

  SwvkImageCreateInfo info        = colorImage(kSmall);
  info.usage                     |= kColorTarget;
  info.sampleCount                = VK_SAMPLE_COUNT_4_BIT;

  const Rc<SwvkImage>     Plain   = Fake.create(info);
  const Rc<SwvkImageView> Target  = Plain->createView(Swizzled(*Plain, kColorTarget));

  checker.check(Target->handle()
                  != VK_NULL_HANDLE
                  && lastView().usage
                  == kColorTarget
                  && lastView().info.components.r
                  == VK_COMPONENT_SWIZZLE_IDENTITY,
                "render targets are not swizzled");
  checker.check(Target->isMultisampled(), "the view knows the sample count");

  info.usage                         |= kFeedbackLoop | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
  info.sampleCount                    = VK_SAMPLE_COUNT_1_BIT;

  const Rc<SwvkImage>     Loop        = Fake.create(info);
  const Rc<SwvkImageView> LoopTarget  = Loop->createView(Swizzled(*Loop, kColorTarget));
  checker.check(LoopTarget->handle()
                  != VK_NULL_HANDLE
                  && lastView().usage
                  == (kColorTarget
                      | kFeedbackLoop
                      | VK_IMAGE_USAGE_SAMPLED_BIT
                      | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT)
                  && LoopTarget->info().usage
                  == kColorTarget,
                "usage for feedback loops and input attachments is added to render targets");
  checker.check(!LoopTarget->isMultisampled(), "one sample is not multisampled");

  const Rc<SwvkImageView> Sampled =
    Loop->createView(Swizzled(*Loop, VK_IMAGE_USAGE_SAMPLED_BIT | kFeedbackLoop));
  checker.check(Sampled->handle()
                  != VK_NULL_HANDLE
                  && lastView().usage
                  == (VK_IMAGE_USAGE_SAMPLED_BIT | kFeedbackLoop)
                  && lastView().info.components.r
                  == VK_COMPONENT_SWIZZLE_A,
                "sampled views are swizzled");

  // Stores are only reported if the image allows the access and a pipeline did it
  info.access                       = VK_ACCESS_SHADER_WRITE_BIT;
  const Rc<SwvkImage>     Stores    = Fake.create(info);
  const Rc<SwvkImageView> StoreView = Stores->createView(Swizzled(*Stores, kColorTarget));
  const bool              bBefore   = StoreView->hasGfxStores();
  Stores->trackGfxStores();
  Loop->trackGfxStores();
  checker.check(!bBefore && StoreView->hasGfxStores() && !LoopTarget->hasGfxStores(),
                "graphics stores");
}

void checkDescriptorHeap(test::Checker& checker) {
  Device device;
  test::fake::descriptor_info::enableHeap(device);

  Setup setup(kPlainLayouts, device);
  checker.check(setup.logical->canUseDescriptorHeap(), "the device uses descriptor heaps");
  // Without mapped video memory it is in a chunk of system memory, which has a global buffer
  checker.check(setup.deviceMemories == 1U && setup.deviceBuffers == 2U,
                "the device has allocated its sampler heap and nothing else");

  {
    SwvkImageCreateInfo info       = colorImage(kSmall);
    info.usage                    |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const Rc<SwvkImage>     Image  = setup.create(info);
    const Rc<SwvkImageView> Sampled =
      Image->createView(fullView(*Image, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_USAGE_SAMPLED_BIT));
    const Rc<SwvkImageView> Target = Image->createView(
      fullView(*Image, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));

    const SwvkDescriptor* pDescriptor = Sampled->getDescriptor();
    const uint8t          Byte =
      test::fake::descriptor_info::descriptorByte(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);

    checker.check(pDescriptor
                    != nullptr
                    && dakt::bit_cast<uint8t>(pDescriptor->descriptor.front())
                    == Byte
                    && Sampled->handle()
                    == VK_NULL_HANDLE,
                  "shader resources have a descriptor but no Vulkan view");
    checker.check(Target->handle() != VK_NULL_HANDLE, "render targets have a Vulkan view");
  }

  checker.check(setup.finish(), "nothing is leaked with descriptor heaps");

  setup.logical = nullptr;
  checker.check(fake_memory::state().empty(), "the sampler heap goes with the device");
}

void checkRelocation(test::Checker& checker) {
  Setup setup;

  {
    const Rc<SwvkImage>     Image = setup.create(colorImage(kSmall));
    const Rc<SwvkImageView> View =
      Image->createView(fullView(*Image, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_USAGE_SAMPLED_BIT));

    const VkImage     OldImage = Image->handle();
    const VkImageView OldView  = View->handle();
    const VkImageView OldFlat  = View->handle(VK_IMAGE_VIEW_TYPE_2D);
    const uint64t     OldId    = static_cast<uint64t>(Image->getResourceId());

    Image->trackLayout(Image->getAvailableSubresources(), VK_IMAGE_LAYOUT_GENERAL);

    Rc<SwvkResourceAllocation> storage = Image->relocateStorage({});
    checker.check(storage != nullptr && Image->handle() == OldImage && View->handle() == OldView,
                  "allocating new storage changes nothing yet");
    checkCreateInfo(checker, Image->info());

    const SwvkResourceAllocation*    pNew = storage.ptr();
    const Rc<SwvkResourceAllocation> Old  = Image->assignStorage(dakt::move(storage));

    checker.check(Old->getImageInfo().image
                    == OldImage
                    && Image->storage()
                    == pNew
                    && Image->handle()
                    == lastImage().handle
                    && Image->handle()
                    != OldImage
                    && static_cast<uint64t>(Image->getResourceId())
                    != OldId,
                  "assigning it replaces the image");
    checker.check(Image->queryLayout(Image->getAvailableSubresources()) == VK_IMAGE_LAYOUT_GENERAL,
                  "layout tracking is left to the caller");

    const usize Before = fake_image::state().views.size();
    checker.check(View->handle()
                    != OldView
                    && View->handle(VK_IMAGE_VIEW_TYPE_2D)
                    != OldFlat
                    && fake_image::state().views.size()
                    == Before
                    + 2U
                    && lastView().info.image
                    == Image->handle(),
                  "all Vulkan views in use are created again");

    // Now only change properties
    const VkImageView  Current = View->handle();
    SwvkImageUsageInfo usage;
    usage.flags                    = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    usage.usage                    = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    usage.stages                   = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    usage.access                   = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    usage.colorSpace               = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;

    const SwvkImageCreateInfo Info = Image->info();
    Image->assignStorageWithUsage(Image->storage(), usage);
    checker.check(Image->info().flags
                    == (Info.flags | usage.flags)
                    && Image->info().usage
                    == (Info.usage | usage.usage)
                    && Image->info().stages
                    == (Info.stages | usage.stages)
                    && Image->info().access
                    == (Info.access | usage.access)
                    && Image->info().colorSpace
                    == usage.colorSpace
                    && Image->info().layout
                    == Info.layout,
                  "properties are added to the image");
    checker.check(View->handle() == Current, "views of the same storage are reused");

    Image->trackGfxStores();
    checker.check(View->hasGfxStores(), "the view picks up the new access flags");

    usage.layout = VK_IMAGE_LAYOUT_GENERAL;
    Image->assignStorageWithUsage(Image->storage(), usage);
    checker.check(Image->info().layout == VK_IMAGE_LAYOUT_GENERAL, "the layout can be changed");

    Rc<SwvkResourceAllocation> other = Image->allocateStorageWithUsage({}, {});
    checker.check(lastImage().info.usage
                    == Image->info().usage
                    && lastImage().info.flags
                    == Image->info().flags,
                  "new storage has the added properties");
    other                  = nullptr;

    usage.stableGpuAddress = VK_TRUE;
    Image->assignStorageWithUsage(Image->storage(), usage);
    checker.check(!Image->canRelocate() && Image->relocateStorage({}) == nullptr,
                  "an image with a stable address cannot move");
    Image->assignStorageWithUsage(Image->storage(), {});
    checker.check(!Image->canRelocate(), "and never can again");
  }

  checker.check(setup.finish(), "relocation leaks nothing");
}

void checkHostVisible(test::Checker& checker) {
  constexpr VkDeviceSize kOffset = 100U;

  Setup                  setup;
  SwvkImageCreateInfo    info = colorImage(kSmall);
  info.tiling                 = VK_IMAGE_TILING_LINEAR;

  {
    const Rc<SwvkImage> Image = setup.create(info, kHostVisible);
    auto*               pBase = static_cast<dakt::byte*>(Image->mapPtr(0U));
    checker.check(pBase
                    != nullptr
                    && pBase
                    == Image->storage()->mapPtr()
                    && Image->mapPtr(kOffset)
                    == dakt::next(pBase, static_cast<ptrdifft>(kOffset)),
                  "host-visible images are mapped");
    checker.check(!Image->canRelocate() && Image->relocateStorage({}) == nullptr,
                  "mapped images cannot move");
  }

  checker.check(setup.finish(), "nothing is leaked");
}

void checkDedicated(test::Checker& checker) {
  Setup setup;
  fake_memory::state().prefersDedicated = true;

  SwvkImageCreateInfo info              = colorImage(kSmall);
  const Rc<SwvkImage> Normal            = setup.create(info);
  checker.check(fake_memory::state().memories.back()->dedicatedImage == Normal->handle(),
                "images get the dedicated memory they prefer");

  info.transient                = VK_TRUE;
  const Rc<SwvkImage> Transient = setup.create(info);
  checker.check(fake_memory::state().memories.back()->dedicatedImage == VK_NULL_HANDLE,
                "transient images do not");
}

/// @returns Relocation requests after asking for @p image to be made resident
auto requestResidency(const Setup& setup, SwvkImage& image) -> dakt::vector<SwvkRelocationEntry> {
  image.requestResidency();
  return setup.allocator->pollRelocationList(4U, fake_memory::kMib);
}

void checkResidency(test::Checker& checker) {
  {
    const Setup         Fake;
    const Rc<SwvkImage> Image = Fake.create(colorImage(kSmall));
    checker.check(requestResidency(Fake, *Image).empty(), "a new image is resident");
    checker.check(!Image->requestEviction() && Image->requestEviction(), "and can be evicted");
  }

  {
    const Setup Fake;

    // The dedicated allocation fails, also when it is tried again, but a chunk can be created
    fake_memory::state().prefersDedicated = true;
    fake_memory::state().allocateFailures = 2U;

    const Rc<SwvkImage> Image             = Fake.create(colorImage(kSmall));
    const auto          Entries           = requestResidency(Fake, *Image);
    checker.check(Entries.size()
                    == 1U
                    && Entries.front().resource
                    == Image
                    && Entries.front().mode.test(SwvkAllocationMode::kNoSuballocation),
                  "a suballocated image that prefers dedicated memory is suboptimal");
  }

  {
    const Setup Full;
    fake_memory::state().heapLimits = {0U};

    const Rc<SwvkImage> Image       = Full.create(colorImage(kSmall));
    checker.check((Image->storage()->getMemoryProperties() & kDeviceLocal) == 0U,
                  "without video memory, system memory is used");
    checker.check(!Image->requestEviction() && !Image->requestEviction(),
                  "such an image is evicted already");

    const auto Entries = requestResidency(Full, *Image);
    checker.check(Entries.size()
                    == 1U
                    && Entries.front().resource
                    == Image
                    && !Entries.front().mode.test(SwvkAllocationMode::kNoSuballocation),
                  "and is moved once it is used");
  }
}

void checkImport(test::Checker& checker) {
  Setup               setup;
  const auto&         vkd  = setup.logical->vkd();

  SwvkImageCreateInfo info = colorImage(kSmall);
  info.initialLayout       = VK_IMAGE_LAYOUT_PREINITIALIZED;
  info.usage               = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

  auto createInfo          = vk::makeStruct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
  createInfo.extent        = kSmall;
  createInfo.arrayLayers   = 1U;

  VkImage ImageHandle      = VK_NULL_HANDLE;
  vkd->vkCreateImage(vkd->device(), &createInfo, nullptr, &ImageHandle);

  {
    const Rc<SwvkImage> Image = setup.import(info, ImageHandle);

    checker.check(Image->handle()
                    == ImageHandle
                    && fake_image::state().images.size()
                    == 1U
                    && fake_memory::state().memories.empty(),
                  "an imported image is used as it is");
    checker.check(Image->storage()->flags().test(SwvkAllocationFlag::kImported)
                    && Image->getMemoryInfo().memory
                    == VK_NULL_HANDLE
                    && Image->mapPtr(1U)
                    == nullptr,
                  "its memory is unknown");
    checker.check(!Image->canRelocate() && Image->relocateStorage({}) == nullptr,
                  "imported images cannot move");
    checker.check(Image->queryLayout(Image->getAvailableSubresources())
                    == VK_IMAGE_LAYOUT_PREINITIALIZED
                    && !Image->isInitialized(Image->getAvailableSubresources())
                    && Image->info().layout
                    == info.layout
                    && !Image->hasUnifiedLayout(),
                  "layouts of an imported image");

    const Rc<SwvkImageView> View = Image->createView(
      fullView(*Image, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    checker.check(View->handle() != VK_NULL_HANDLE && lastView().info.image == ImageHandle,
                  "imported images can have views");
  }

  checker.check(fake_memory::state().images.size() == 1U && fake_memory::state().imageViews.empty(),
                "the image outlives the object, its views do not");

  vkd->vkDestroyImage(vkd->device(), ImageHandle, nullptr);
  checker.check(setup.finish(), "nothing is leaked");
}

void checkDebugNames(test::Checker& checker) {
  SwvkImageCreateInfo info = colorImage(kSmall);
  info.debugName           = "Texture";

  {
    const Setup         Fake;
    const Rc<SwvkImage> Image = Fake.create(info);
    Image->setDebugName("Other");
    checker.check(fake_image::state().names.empty()
                    && dakt::string_view(Image->getDebugName()).empty()
                    && Image->info().debugName
                    == nullptr,
                  "there are no names by default");
  }

  const Setup         Fake("swvk.enableDebugUtils = True");
  auto&               names = fake_image::state().names;

  const Rc<SwvkImage> Image = Fake.create(info);
  checker.check(names.size()
                  == 1U
                  && names.back().handle
                  == vk::getObjectHandle(Image->handle())
                  && names.back().name
                  == str::format("Texture (", Image->cookie(), ")")
                  && names.back().name
                  == Image->getDebugName()
                  && Image->info().debugName
                  == Image->getDebugName(),
                "the name and the cookie are assigned to the image");

  Image->setDebugName("Other");
  checker.check(
    names.size() == 2U && names.back().name == str::format("Other (", Image->cookie(), ")"),
    "the name can be changed");

  Image->assignStorage(Image->allocateStorage());
  checker.check(names.size()
                  == 3U
                  && names.back().handle
                  == vk::getObjectHandle(Image->handle())
                  && names.back().name
                  == Image->getDebugName(),
                "new storage gets the name as well");

  info.debugName                = "";
  const Rc<SwvkImage> Anonymous = Fake.create(info);
  checker.check(names.back().name == str::format("Image (", Anonymous->cookie(), ")"),
                "images without a name are called Image");

  info.debugName               = "Swap chain";
  const usize         Count    = names.size();
  const Rc<SwvkImage> Imported = Fake.import(info, Image->handle());
  checker.check(names.size() == Count, "imported images are not named");
}

auto run() -> int {
  test::Checker checker;

  fake_image::install();

  checkDefaults(checker);
  checkCreation(checker);
  checkLifetime(checker);
  checkPresenting(checker);
  checkFailure(checker);
  checkFormatList(checker);
  checkArithmetic(checker);
  checkLayouts(checker);
  checkPickLayout(checker);
  checkUnifiedLayout(checker);
  checkViewKeys(checker);
  checkViewRelations(checker);
  checkViewLayouts(checker);
  checkViewTypes(checker);
  checkViewUsage(checker);
  checkDescriptorHeap(checker);
  checkRelocation(checker);
  checkHostVisible(checker);
  checkDedicated(checker);
  checkResidency(checker);
  checkImport(checker);
  checkDebugNames(checker);

  checker.check(fake_memory::state().empty() && fake_memory::state().errors == 0U,
                "the last device leaks nothing");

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
