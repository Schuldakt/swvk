/// @file implicit_resolve_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks implicit resolves and the cache of resolve images on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <string_view>
#include <type_traits>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_image.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/implicit_resolve.hxx>
#include <swtor-vk/memory.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake_image                     = test::fake::image;
namespace fake_memory                    = test::fake::memory;

constexpr VkImageAspectFlags kColor      = VK_IMAGE_ASPECT_COLOR_BIT;
constexpr VkImageAspectFlags kDepth      = VK_IMAGE_ASPECT_DEPTH_BIT;
constexpr VkImageAspectFlags kStencil    = VK_IMAGE_ASPECT_STENCIL_BIT;

constexpr VkImageUsageFlags  kColorUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
constexpr VkImageUsageFlags  kDepthUsage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

// Upstream's limits of the cache
constexpr VkDeviceSize kMaxMemory        = 64U * fake_memory::kMib;
constexpr uint64t      kMaxLifetime      = 256U;
constexpr uint64t      kMinLifetime      = 16U;

static_assert(!dakt::is_copy_constructible_v<SwvkImplicitResolveTracker>);

/// @returns A device whose images are only accounted for, and keep the layouts they are given
auto createDevice() -> Rc<SwvkDevice> {
  constexpr VkDeviceSize kLocalHeap     = 4'096U * fake_memory::kMib;
  constexpr VkDeviceSize kHostHeap      = 128U * fake_memory::kMib;

  fake_memory::state()                  = {};
  fake_image::state()                   = {};

  // Only affects the input images, since short-lived images never get memory of their own
  fake_memory::state().prefersDedicated = true;

  test::fake::Device device;
  device.heaps = {
   {.size = kLocalHeap, .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT},
   { .size = kHostHeap,                              .flags = 0U},
  };
  return fake_memory::createDevice(device, "swvk.enableUnifiedImageLayouts = False");
}

/// @brief Checks that a device that is gone left nothing behind
void checkCleanedUp(test::Checker& checker) {
  checker.check(fake_memory::state().empty(), "every fake object is destroyed");
  checker.check(fake_memory::state().errors == 0U, "Vulkan is used correctly");
}

/// @brief A multisampled image
struct ImageDesc {
    VkFormat format            = VK_FORMAT_UNDEFINED;
    /// Second format that views can have
    VkFormat viewFormat        = VK_FORMAT_UNDEFINED;
    uint32t  width             = 0U;
    uint32t  height            = 0U;
    uint32t  layers            = 1U;
    /// Aspects of both formats
    VkImageAspectFlags aspects = kColor;
};

/// @brief A view of one of the images
struct ViewDesc {
    usize              image   = 0U;
    VkFormat           format  = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags aspects = kColor;
    uint32t            layer   = 0U;
    uint32t            layers  = 1U;
};

// clang-format off
constexpr auto kImages = dakt::to_array<ImageDesc>({
  {.format = VK_FORMAT_R8G8B8A8_UNORM, .viewFormat = VK_FORMAT_R8G8B8A8_SRGB, .width = 1'024U, .height = 1'000U},
  {.format = VK_FORMAT_D24_UNORM_S8_UINT, .viewFormat = VK_FORMAT_D24_UNORM_S8_UINT, .width = 2'048U, .height = 2'048U, .aspects = kDepth | kStencil},
  {.format = VK_FORMAT_R16G16B16A16_SFLOAT, .viewFormat = VK_FORMAT_R16G16B16A16_SFLOAT, .width = 512U, .height = 512U, .layers = 6U},
  {.format = VK_FORMAT_D32_SFLOAT, .viewFormat = VK_FORMAT_D32_SFLOAT, .width = 100U, .height = 60U, .layers = 3U, .aspects = kDepth},
  // More than half of the budget on its own, and more than all of it
  {.format = VK_FORMAT_B8G8R8A8_UNORM, .viewFormat = VK_FORMAT_B8G8R8A8_SRGB, .width = 4'096U, .height = 2'560U},
  {.format = VK_FORMAT_B8G8R8A8_UNORM, .viewFormat = VK_FORMAT_B8G8R8A8_SRGB, .width = 4'096U, .height = 4'160U},
});

constexpr auto kViews = dakt::to_array<ViewDesc>({
  {.image = 0U, .format = VK_FORMAT_R8G8B8A8_UNORM},
  {.image = 0U, .format = VK_FORMAT_R8G8B8A8_SRGB},
  {.image = 1U, .format = VK_FORMAT_D24_UNORM_S8_UINT, .aspects = kDepth},
  {.image = 1U, .format = VK_FORMAT_D24_UNORM_S8_UINT, .aspects = kStencil},
  {.image = 2U, .format = VK_FORMAT_R16G16B16A16_SFLOAT, .layers = 6U},
  {.image = 2U, .format = VK_FORMAT_R16G16B16A16_SFLOAT, .layer = 2U, .layers = 3U},
  {.image = 2U, .format = VK_FORMAT_R16G16B16A16_SFLOAT, .layer = 5U},
  {.image = 3U, .format = VK_FORMAT_D32_SFLOAT, .aspects = kDepth, .layer = 1U, .layers = 2U},
  {.image = 4U, .format = VK_FORMAT_B8G8R8A8_SRGB},
  {.image = 5U, .format = VK_FORMAT_B8G8R8A8_UNORM},
});
// clang-format on

/// @brief The images and views that a shader would sample
struct Inputs {
    dakt::vector<Rc<SwvkImage>>     images;
    dakt::vector<Rc<SwvkImageView>> views;
};

auto createInputs(SwvkDevice& device) -> Inputs {
  Inputs inputs;
  inputs.images.reserve(kImages.size());
  inputs.views.reserve(kViews.size());

  for (const ImageDesc& desc : kImages) {
    const dakt::array   Formats = {desc.format, desc.viewFormat};

    SwvkImageCreateInfo info;
    info.format       = desc.format;
    info.sampleCount  = VK_SAMPLE_COUNT_4_BIT;
    info.extent       = {.width = desc.width, .height = desc.height, .depth = 1U};
    info.numLayers    = desc.layers;
    info.mipLevels    = 1U;
    info.usage        = VK_IMAGE_USAGE_SAMPLED_BIT;
    info.usage       |= desc.aspects == kColor ? kColorUsage : kDepthUsage;
    info.stages       = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
    info.access       = VK_ACCESS_SHADER_READ_BIT;
    info.layout       = VK_IMAGE_LAYOUT_GENERAL;
    info.viewFormats  = Formats;
    inputs.images.push_back(device.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
  }

  for (const ViewDesc& desc : kViews) {
    SwvkImageViewKey key;
    key.viewType   = desc.layers > 1U ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    key.usage      = VK_IMAGE_USAGE_SAMPLED_BIT;
    key.format     = desc.format;
    key.aspects    = desc.aspects;
    key.mipCount   = 1U;
    key.layerIndex = static_cast<uint16t>(desc.layer);
    key.layerCount = static_cast<uint16t>(desc.layers);
    inputs.views.push_back(inputs.images[desc.image]->createView(key));
  }

  return inputs;
}

/// @brief Checks how the resolve image and view for an input view were created
void checkResolveView(test::Checker&       checker,
                      const SwvkDevice&    device,
                      const SwvkImageView& input,
                      const SwvkImageView& view,
                      const ViewDesc&      desc) {
  const ImageDesc&           image       = kImages[desc.image];
  const bool                 bColor      = desc.aspects == kColor;
  const SwvkImageCreateInfo& Info        = view.image()->info();

  const VkImageUsageFlags    Usage       = bColor ? kColorUsage : kDepthUsage;
  const VkPipelineStageFlags OutputStage = bColor ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                                                  : VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  const VkAccessFlags        Access =
    bColor ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

  checker.check(Info.type == VK_IMAGE_TYPE_2D && Info.format == desc.format, "type and format");
  checker.check(Info.sampleCount == VK_SAMPLE_COUNT_1_BIT && Info.mipLevels == 1U,
                "resolve images have one sample and one mip level");
  checker.check(Info.extent.width
                  == image.width
                  && Info.extent.height
                  == image.height
                  && Info.extent.depth
                  == 1U
                  && Info.numLayers
                  == desc.layers,
                "same size, but only the layers of the view");
  checker.check(Info.usage == (VK_IMAGE_USAGE_SAMPLED_BIT | Usage), "image usage");
  checker.check(Info.stages == (device.getShaderPipelineStages() | OutputStage), "stages");
  checker.check(Info.access == (VK_ACCESS_SHADER_READ_BIT | Access), "access");
  checker.check(Info.tiling
                  == VK_IMAGE_TILING_OPTIMAL
                  && Info.layout
                  == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                  && Info.transient
                  == VK_TRUE,
                "tiling, layout and lifetime");

  const fake_image::CreatedImage& Created = fake_image::state().images.back();
  checker.check(Created.info.samples
                  == VK_SAMPLE_COUNT_1_BIT
                  && Created.info.format
                  == desc.format
                  && Created.info.arrayLayers
                  == desc.layers,
                "the Vulkan image");

  SwvkImageViewKey expected = input.info();
  expected.usage            = VK_IMAGE_USAGE_SAMPLED_BIT;
  expected.layerIndex       = 0U;
  checker.check(view.info().eq(expected), "same view, but it starts at the first layer");
}

/// @brief Upstream's rules, without the images
struct Model {
    struct Entry {
        usize input        = 0U;
        /// Number of the resolve image, in the order they are created
        usize        image = 0U;
        VkDeviceSize size  = 0U;
        bool         done  = false;
    };

    struct Op {
        usize input = 0U;
        usize image = 0U;
    };

    dakt::vector<Entry> entries;
    dakt::vector<Op>    ops;
    /// Last use by resolve image number
    dakt::vector<uint64t> lastUse;

    [[nodiscard]] auto    find(usize input) -> Entry* {
      for (Entry& entry : entries) {
        if (entry.input == input) {
          return &entry;
        }
      }

      return nullptr;
    }

    void request(Entry& entry) {
      if (!entry.done) {
        ops.push_back({.input = entry.input, .image = entry.image});
        entry.done = true;
      }
    }

    void cleanup(VkDeviceSize added, uint64t now) {
      dakt::vector<Entry> kept;
      VkDeviceSize        total = added;

      for (const Entry& entry : entries) {
        if (lastUse[entry.image] + kMaxLifetime >= now) {
          kept.push_back(entry);
          total += entry.size;
        }
      }

      while (total > kMaxMemory) {
        // The first one of the oldest that are old enough
        usize oldest = kept.size();

        for (usize i = 0U; i < kept.size(); i++) {
          const uint64t Use = lastUse[kept[i].image];

          if (Use
              + kMinLifetime
              < now
              && (oldest == kept.size() || Use < lastUse[kept[oldest].image])) {
            oldest = i;
          }
        }

        if (oldest == kept.size()) {
          break;
        }

        total -= kept[oldest].size;

        dakt::vector<Entry> rest;
        for (usize i = 0U; i < kept.size(); i++) {
          if (i != oldest) {
            rest.push_back(kept[i]);
          }
        }
        kept = rest;
      }

      entries = kept;
    }

    void invalidate(usize image, const VkImageSubresourceRange& range) {
      for (Entry& entry : entries) {
        const ViewDesc& view      = kViews[entry.input];
        const bool      bLayers   = view.layer
                                    < range.baseArrayLayer
                                    + range.layerCount
                                    && range.baseArrayLayer
                                    < view.layer
                                    + view.layers;
        const bool      bFirstMip = range.baseMipLevel == 0U && range.levelCount != 0U;

        if (view.image
            == image
            && bLayers
            && bFirstMip
            && (view.aspects & range.aspectMask)
            != 0U) {
          entry.done = false;
        }
      }
    }

    /// @returns Number of resolve images that the cache or a pending operation holds
    [[nodiscard]] auto liveImages() const -> usize {
      dakt::vector<usize> images;
      images.reserve(entries.size() + ops.size());

      for (const Entry& entry : entries) {
        images.push_back(entry.image);
      }

      for (const Op& op : ops) {
        if (!dakt::ranges::contains(images, op.image)) {
          images.push_back(op.image);
        }
      }

      return images.size();
    }
};

/// @brief Steps through values in a fixed, evenly spread order
class Sequence {

  public:
    /// @returns The next value, less than @p count
    [[nodiscard]] auto next(usize count) noexcept -> usize {
      constexpr uint64t kStep    = 0x9E37'79B9'7F4A'7C15ULL;
      constexpr uint64t kFactor  = 0xBF58'476D'1CE4'E5B9ULL;
      constexpr uint32t kShift   = 32U;

      m_value                   += kStep;
      const uint64t Mixed        = (m_value ^ (m_value >> kShift)) * kFactor;
      return static_cast<usize>((Mixed >> kShift) % count);
    }

  private:
    uint64t m_value = 0U;
};

/// @brief Drives a tracker and the model with the same calls
class Comparison {

  public:
    Comparison(test::Checker& checker, const Rc<SwvkDevice>& device)
        : m_checker(&checker)
        , m_device(device)
        , m_inputs(createInputs(*device))
        , m_tracker(device) {}

    void advance(uint64t count) noexcept { m_now += count; }

    /// @param input Index of the view
    /// @param track Whether the caller marks the resolve image as used
    void request(usize input, bool track) {
      const usize             CreatedBefore = fake_image::state().images.size();
      const Rc<SwvkImageView> View     = m_tracker.getResolveView(*m_inputs.views[input], m_now);
      const bool              bCreated = fake_image::state().images.size() != CreatedBefore;

      Model::Entry*           pEntry   = m_model.find(input);
      m_checker->check(bCreated == (pEntry == nullptr), "an image is created if none is cached");

      if (pEntry == nullptr) {
        const VkDeviceSize Size = View->image()->getMemoryInfo().size;
        m_model.cleanup(Size, m_now);
        m_model.lastUse.push_back(0U);
        m_model.entries.push_back({.input = input, .image = m_images.size(), .size = Size});
        m_images.push_back(View->image());

        pEntry = &m_model.entries.back();
        checkResolveView(*m_checker, *m_device, *m_inputs.views[input], *View, kViews[input]);
      }

      m_model.request(*pEntry);
      m_checker->check(View->image() == m_images[pEntry->image], "the cached image is returned");

      if (track) {
        View->image()->trackId(m_now, SwvkAccess::kRead);
        m_model.lastUse[pEntry->image] = dakt::max(m_model.lastUse[pEntry->image], m_now);
      }
    }

    void extract() {
      SwvkImplicitResolveOp op;
      op.resolveFormat      = VK_FORMAT_R8_UNORM;

      const bool bExtracted = m_tracker.extractResolve(op);
      m_checker->check(bExtracted == !m_model.ops.empty(), "whether there is a resolve");

      if (!bExtracted || m_model.ops.empty()) {
        m_checker->check(op.inputImage
                           == nullptr
                           && op.resolveImage
                           == nullptr
                           && op.resolveFormat
                           == VK_FORMAT_UNDEFINED
                           && op.resolveRegion.extent.width
                           == 0U,
                         "nothing is left of the previous operation");
        return;
      }

      const Model::Op Expected = m_model.ops.back();
      m_model.ops.pop_back();
      checkOp(op, Expected);
    }

    void extractAll() {
      while (m_tracker.hasPendingResolves() && !m_model.ops.empty()) {
        extract();
      }

      extract();
    }

    void invalidate(usize image, const VkImageSubresourceRange& range) {
      m_tracker.invalidate(*m_inputs.images[image], range);
      m_model.invalidate(image, range);
    }

    void cleanup() {
      m_tracker.cleanup(m_now);
      m_model.cleanup(0U, m_now);
    }

    /// @brief Compares what can be seen from outside
    void checkState() {
      m_checker->check(m_tracker.hasPendingResolves() == !m_model.ops.empty(), "pending resolves");
      m_checker->check(fake_memory::state().images.size() == kImages.size() + m_model.liveImages(),
                       "exactly the expected resolve images are alive");
    }

    /// @returns Number of cached resolve images
    [[nodiscard]] auto cached() const noexcept -> usize { return m_model.entries.size(); }

    /// @returns Number of resolve images created so far
    [[nodiscard]] auto created() const noexcept -> usize { return m_images.size(); }

    [[nodiscard]] auto pending() const noexcept -> usize { return m_model.ops.size(); }

  private:
    test::Checker*             m_checker;
    Rc<SwvkDevice>             m_device;
    Inputs                     m_inputs;
    SwvkImplicitResolveTracker m_tracker;
    Model                      m_model;
    /// Resolve images by number, only for comparison: they may be gone
    dakt::vector<const SwvkImage*> m_images;
    uint64t                        m_now = 1U;

    void checkOp(const SwvkImplicitResolveOp& op, const Model::Op& expected) {
      const ViewDesc&       view   = kViews[expected.input];
      const ImageDesc&      image  = kImages[view.image];
      const VkImageResolve& region = op.resolveRegion;

      m_checker->check(op.inputImage == m_inputs.images[view.image], "input image");
      m_checker->check(op.resolveImage.ptr() == m_images[expected.image], "resolve image");
      m_checker->check(op.resolveFormat == view.format, "the format of the view is used");
      // All aspects of the format, even if the view has only one of them
      m_checker->check(region.srcSubresource.aspectMask
                         == image.aspects
                         && region.dstSubresource.aspectMask
                         == image.aspects,
                       "aspects");
      m_checker->check(region.srcSubresource.mipLevel
                         == 0U
                         && region.srcSubresource.baseArrayLayer
                         == view.layer
                         && region.srcSubresource.layerCount
                         == view.layers,
                       "source layers");
      m_checker->check(region.dstSubresource.mipLevel
                         == 0U
                         && region.dstSubresource.baseArrayLayer
                         == 0U
                         && region.dstSubresource.layerCount
                         == view.layers,
                       "destination layers");
      m_checker->check(region.srcOffset.x
                         == 0
                         && region.srcOffset.y
                         == 0
                         && region.srcOffset.z
                         == 0
                         && region.dstOffset.x
                         == 0
                         && region.dstOffset.y
                         == 0
                         && region.dstOffset.z
                         == 0,
                       "no offsets");
      m_checker->check(region.extent.width
                         == image.width
                         && region.extent.height
                         == image.height
                         && region.extent.depth
                         == 1U,
                       "the whole image is resolved");
    }
};

/// @returns A range of a single layer
auto layerRange(VkImageAspectFlags aspects, uint32t layer) -> VkImageSubresourceRange {
  return {
   .aspectMask     = aspects,
   .baseMipLevel   = 0U,
   .levelCount     = 1U,
   .baseArrayLayer = layer,
   .layerCount     = 1U,
  };
}

/// @brief Checks the rules one by one, with the expected numbers written down
void checkRules(test::Checker& checker) {
  constexpr usize kDepthView   = 2U;
  constexpr usize kStencilView = 3U;
  constexpr usize kLayerView   = 5U;
  constexpr usize kLargeView   = 8U;
  constexpr usize kHugeView    = 9U;

  {
    Comparison compare(checker, createDevice());
    compare.checkState();
    compare.extract();

    compare.request(kDepthView, true);
    compare.request(kDepthView, true);
    checker.check(compare.pending() == 1U, "a view is only resolved once");

    compare.request(kStencilView, true);
    checker.check(compare.pending() == 2U && compare.created() == 2U,
                  "each view has a resolve image");
    compare.extractAll();
    compare.checkState();

    // A write to depth leaves the stencil view alone
    compare.invalidate(1U, layerRange(kDepth, 0U));
    compare.request(kStencilView, true);
    checker.check(compare.pending() == 0U, "other aspects stay valid");
    compare.request(kDepthView, true);
    checker.check(compare.pending() == 1U && compare.created() == 2U,
                  "the image is resolved again, not created again");
    compare.extractAll();

    // Layers 2 to 4
    compare.request(kLayerView, true);
    compare.extractAll();
    compare.invalidate(2U, layerRange(kColor, 1U));
    compare.request(kLayerView, true);
    checker.check(compare.pending() == 0U, "other layers do not matter");
    compare.invalidate(2U, layerRange(kColor, 4U));
    compare.request(kLayerView, true);
    checker.check(compare.pending() == 1U, "the last layer does");
    compare.extractAll();
    compare.checkState();

    // Lifetimes end one command list after the limit
    compare.advance(kMaxLifetime);
    compare.cleanup();
    compare.checkState();
    checker.check(compare.cached() == 3U, "images are kept for 256 command lists");
    compare.advance(1U);
    compare.cleanup();
    compare.checkState();
    checker.check(compare.cached() == 0U, "and destroyed after that");

    // Together more than the budget
    compare.request(kLargeView, true);
    compare.request(kDepthView, true);
    compare.request(kStencilView, true);
    checker.check(compare.cached() == 3U, "recently used images are kept at any size");
    compare.advance(kMinLifetime);
    compare.cleanup();
    checker.check(compare.cached() == 3U, "for 16 command lists");
    compare.advance(1U);
    compare.cleanup();
    checker.check(compare.cached() == 2U, "then the first of the oldest is destroyed");
    // It is still alive, since its resolve has not been extracted
    compare.checkState();
    compare.extractAll();
    compare.checkState();

    compare.request(kHugeView, true);
    checker.check(compare.cached() == 1U, "a new image displaces older ones");
    compare.extractAll();
    compare.checkState();
  }

  checkCleanedUp(checker);
}

/// @brief Compares long sequences of calls with the model
/// @param maxStep Largest number of command lists between two calls
void checkSequence(test::Checker& checker, usize maxStep) {
  constexpr usize       kCalls      = 6'000U;
  constexpr usize       kActions    = 12U;
  constexpr usize       kRequest    = 6U;
  constexpr usize       kExtract    = 7U;
  constexpr usize       kDraw       = 9U;
  constexpr usize       kWrite      = 11U;
  constexpr usize       kLayers     = 7U;
  constexpr usize       kMaxPending = 3U;
  constexpr dakt::array kAspects    = {kColor, kDepth, kStencil, kDepth | kStencil};

  {
    Comparison compare(checker, createDevice());
    Sequence   sequence;

    for (usize i = 0U; i < kCalls; i++) {
      compare.advance(sequence.next(maxStep + 1U));

      if (const usize Action = sequence.next(kActions); Action < kRequest) {
        // Some callers forget to track the image, which makes it the oldest
        compare.request(sequence.next(kViews.size()), sequence.next(kActions) != 0U);
      } else if (Action < kExtract) {
        compare.extract();
      } else if (Action < kDraw) {
        compare.extractAll();
      } else if (Action < kWrite) {
        VkImageSubresourceRange range = layerRange(kAspects[sequence.next(kAspects.size())],
                                                   static_cast<uint32t>(sequence.next(kLayers)));
        range.layerCount              = static_cast<uint32t>(sequence.next(4U));
        range.baseMipLevel            = sequence.next(4U) == 0U ? 1U : 0U;
        compare.invalidate(sequence.next(kImages.size()), range);
      } else {
        compare.cleanup();
      }

      compare.checkState();

      // Pending operations keep images alive that the cache has dropped
      if (compare.pending() == kMaxPending) {
        compare.extractAll();
      }
    }

    compare.extractAll();
    compare.checkState();
    checker.check(compare.created() > kViews.size(), "images were destroyed and created again");
  }

  checkCleanedUp(checker);
}

/// @brief Checks that a resolve image that cannot be created leaves no trace
void checkFailure(test::Checker& checker) {
  {
    const Rc<SwvkDevice>       Device = createDevice();
    const Inputs               Images = createInputs(*Device);
    SwvkImplicitResolveTracker tracker(Device);

    fake_memory::state().createImageFailures = 1U;

    bool thrown                              = false;
    try {
      static_cast<void>(tracker.getResolveView(*Images.views.front(), 1U));
    } catch (const SwvkError&) {
      thrown = true;
    }

    checker.check(thrown && !tracker.hasPendingResolves(), "no resolve without an image");

    const Rc<SwvkImageView> View = tracker.getResolveView(*Images.views.front(), 1U);
    checker.check(View != nullptr && tracker.hasPendingResolves(), "the next attempt succeeds");
  }

  checkCleanedUp(checker);
}

auto run() -> int {
  test::Checker   checker;

  constexpr usize kFrequent = 2U;
  constexpr usize kMixed    = 20U;
  constexpr usize kRare     = 150U;

  fake_image::install();

  checkRules(checker);
  checkSequence(checker, kFrequent);
  checkSequence(checker, kMixed);
  checkSequence(checker, kRare);
  checkFailure(checker);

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
