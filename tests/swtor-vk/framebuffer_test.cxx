/// @file framebuffer_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks what a framebuffer derives from its render targets, on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_image.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::fake::Device;
using test::fake::driver;

namespace fake_image                       = test::fake::image;
namespace fake_memory                      = test::fake::memory;

constexpr VkImageAspectFlags kColor        = VK_IMAGE_ASPECT_COLOR_BIT;
constexpr VkImageAspectFlags kDepth        = VK_IMAGE_ASPECT_DEPTH_BIT;
constexpr VkImageAspectFlags kStencil      = VK_IMAGE_ASPECT_STENCIL_BIT;

constexpr VkImageUsageFlags  kColorUsage   = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
constexpr VkImageUsageFlags  kDepthUsage   = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

/// Larger than every render target
constexpr SwvkFramebufferSize kDefaultSize = {.width = 16'384U, .height = 8'192U, .layers = 2'048U};
/// Smaller than some render targets in each dimension
constexpr SwvkFramebufferSize kSmallDefault = {.width = 100U, .height = 50U, .layers = 2U};

/// @brief A device with a memory allocator of its own
struct Setup {
    Setup() {
      ::SetEnvironmentVariableA("SWVK_CONFIG", "swvk.enableUnifiedImageLayouts = False");

      driver().devices     = {Device()};
      fake_memory::state() = {};
      fake_image::state()  = {};

      instance =
        makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &fake_memory::getInstanceProcAddr);
      logical   = instance->enumAdapters(0U)->createDevice();
      allocator = dakt::make_unique<SwvkMemoryAllocator>(logical.ptr());
    }

    /// @brief Destroys the allocator and with it all memory that is still cached
    /// @returns Whether every Vulkan object is gone and none was misused
    [[nodiscard]] auto finish() -> bool {
      allocator = nullptr;
      return fake_memory::state().empty() && fake_memory::state().errors == 0U;
    }

    Rc<SwvkInstance>                      instance;
    Rc<SwvkDevice>                        logical;
    dakt::unique_ptr<SwvkMemoryAllocator> allocator;
};

/// @brief The properties of an image that matter to a framebuffer
struct ImageDesc {
    VkFormat              format  = VK_FORMAT_R8G8B8A8_UNORM;
    VkExtent3D            extent  = {.width = 64U, .height = 64U, .depth = 1U};
    uint32t               layers  = 1U;
    uint32t               mips    = 1U;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
};

/// @brief A render target view along with what is expected of it
///
/// All of it is written down by hand, none is read back from the view.
struct Target {
    Rc<SwvkImageView>   view;
    SwvkFramebufferSize size;
    VkSampleCountFlags  samples = 0U;
    VkFormat            format  = VK_FORMAT_UNDEFINED;
    /// Aspects of the format
    VkImageAspectFlags aspects  = 0U;
    /// Aspects that the layout of the view allows to be written
    VkImageAspectFlags writable = 0U;
    /// Targets match each other if they have the same number
    uint32t matchGroup          = 0U;
};

/// @brief Which part of an image a target covers, and what it is expected to be like
struct TargetDesc {
    uint32t             mip   = 0U;
    uint32t             layer = 0U;
    SwvkFramebufferSize size;
    VkImageLayout       layout     = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageAspectFlags  writable   = 0U;
    uint32t             matchGroup = 0U;
};

auto createImage(const Setup& setup, const ImageDesc& desc) -> Rc<SwvkImage> {
  const bool          bColor = (lookupFormatInfo(desc.format)->aspectMask & kColor) != 0U;

  SwvkImageCreateInfo info;
  info.format      = desc.format;
  info.sampleCount = desc.samples;
  info.extent      = desc.extent;
  info.numLayers   = desc.layers;
  info.mipLevels   = desc.mips;
  info.usage       = bColor ? kColorUsage : kDepthUsage;
  info.stages      = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
  info.access      = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  info.layout      = VK_IMAGE_LAYOUT_GENERAL;

  return makeRc<SwvkImage>(setup.logical.ptr(),
                           info,
                           *setup.allocator,
                           VkMemoryPropertyFlags{VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT});
}

auto createTarget(const Rc<SwvkImage>& image, const ImageDesc& imageDesc, const TargetDesc& desc)
  -> Target {
  const VkImageAspectFlags Aspects = lookupFormatInfo(imageDesc.format)->aspectMask;

  SwvkImageViewKey         key;
  key.viewType   = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  key.usage      = (Aspects & kColor) != 0U ? kColorUsage : kDepthUsage;
  key.format     = imageDesc.format;
  key.layout     = desc.layout;
  key.aspects    = Aspects;
  key.mipIndex   = static_cast<uint8t>(desc.mip);
  key.mipCount   = 1U;
  key.layerIndex = static_cast<uint16t>(desc.layer);
  key.layerCount = static_cast<uint16t>(desc.size.layers);

  return {
   .view       = image->createView(key),
   .size       = desc.size,
   .samples    = static_cast<VkSampleCountFlags>(imageDesc.samples),
   .format     = imageDesc.format,
   .aspects    = Aspects,
   .writable   = desc.writable,
   .matchGroup = desc.matchGroup,
  };
}

/// @returns Color targets that differ in size, mip level, layers, sample count and format
auto createColorTargets(const Setup& setup) -> dakt::vector<Target> {
  constexpr ImageDesc kChain = {
   .format = VK_FORMAT_R8G8B8A8_UNORM,
   .extent = {.width = 257U, .height = 64U, .depth = 1U},
   .layers = 6U,
   .mips   = 9U
  };
  constexpr ImageDesc kMulti = {
   .format  = VK_FORMAT_B8G8R8A8_SRGB,
   .extent  = {.width = 1'920U, .height = 1'080U, .depth = 1U},
   .samples = VK_SAMPLE_COUNT_4_BIT
  };
  constexpr ImageDesc kNarrow = {
   .format  = VK_FORMAT_R16G16B16A16_SFLOAT,
   .extent  = {.width = 40U, .height = 2'048U, .depth = 1U},
   .layers  = 3U,
   .samples = VK_SAMPLE_COUNT_8_BIT
  };

  // clang-format off
  constexpr dakt::array kChainViews = {
    TargetDesc{.size = {.width = 257U, .height = 64U, .layers = 6U}, .writable = kColor, .matchGroup = 1U},
    // The same view with another layout is another object that matches
    TargetDesc{.size = {.width = 257U, .height = 64U, .layers = 6U}, .layout = VK_IMAGE_LAYOUT_GENERAL, .writable = kColor | kDepth | kStencil, .matchGroup = 1U},
    TargetDesc{.mip = 1U, .size = {.width = 128U, .height = 32U, .layers = 6U}, .writable = kColor, .matchGroup = 2U},
    TargetDesc{.mip = 8U, .layer = 4U, .size = {.width = 1U, .height = 1U, .layers = 2U}, .writable = kColor, .matchGroup = 3U},
    TargetDesc{.mip = 3U, .layer = 5U, .size = {.width = 32U, .height = 8U, .layers = 1U}, .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .writable = 0U, .matchGroup = 4U},
  };
  constexpr TargetDesc kMultiView  = {.size = {.width = 1'920U, .height = 1'080U, .layers = 1U}, .writable = kColor, .matchGroup = 5U};
  constexpr TargetDesc kNarrowView = {.size = {.width = 40U, .height = 2'048U, .layers = 3U}, .layout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT, .writable = kColor | kDepth | kStencil, .matchGroup = 6U};
  // clang-format on

  dakt::vector<Target> targets;

  // The views of the first image, and one of each other image
  targets.reserve(kChainViews.size() + 2U);

  const Rc<SwvkImage> Chain = createImage(setup, kChain);

  for (const TargetDesc& desc : kChainViews) {
    targets.push_back(createTarget(Chain, kChain, desc));
  }

  targets.push_back(createTarget(createImage(setup, kMulti), kMulti, kMultiView));
  targets.push_back(createTarget(createImage(setup, kNarrow), kNarrow, kNarrowView));
  return targets;
}

/// @returns Depth-stencil targets with every layout that such a view can have
auto createDepthTargets(const Setup& setup) -> dakt::vector<Target> {
  constexpr ImageDesc kCombined = {
   .format  = VK_FORMAT_D24_UNORM_S8_UINT,
   .extent  = {.width = 1'024U, .height = 768U, .depth = 1U},
   .samples = VK_SAMPLE_COUNT_2_BIT
  };
  constexpr ImageDesc kDepthOnly = {
   .format = VK_FORMAT_D32_SFLOAT,
   .extent = {.width = 99U, .height = 200U, .depth = 1U},
   .layers = 4U,
   .mips   = 2U
  };

  constexpr SwvkFramebufferSize kCombinedSize = {.width = 1'024U, .height = 768U, .layers = 1U};

  // clang-format off
  constexpr dakt::array kLayouts = {
    dakt::pair{VK_IMAGE_LAYOUT_UNDEFINED, kDepth | kStencil},
    dakt::pair{VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL, kDepth},
    dakt::pair{VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL, kStencil},
    dakt::pair{VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VkImageAspectFlags{0U}},
    dakt::pair{VK_IMAGE_LAYOUT_GENERAL, kColor | kDepth | kStencil},
  };
  constexpr dakt::array kDepthViews = {
    TargetDesc{.size = {.width = 99U, .height = 200U, .layers = 4U}, .writable = kDepth | kStencil, .matchGroup = 8U},
    TargetDesc{.mip = 1U, .layer = 1U, .size = {.width = 49U, .height = 100U, .layers = 2U}, .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, .writable = 0U, .matchGroup = 9U},
  };
  // clang-format on

  dakt::vector<Target> targets;

  const Rc<SwvkImage>  Combined = createImage(setup, kCombined);

  for (const auto& [layout, writable] : kLayouts) {
    constexpr uint32t kGroup = 7U;
    targets.push_back(createTarget(
      Combined,
      kCombined,
      {.size = kCombinedSize, .layout = layout, .writable = writable, .matchGroup = kGroup}));
  }

  const Rc<SwvkImage> DepthOnly = createImage(setup, kDepthOnly);

  for (const TargetDesc& desc : kDepthViews) {
    targets.push_back(createTarget(DepthOnly, kDepthOnly, desc));
  }

  return targets;
}

/// @brief Steps through values in a fixed, evenly spread order
class Sequence {

  public:
    /// @returns The next value, less than @p count
    [[nodiscard]] auto next(usize count) noexcept -> usize {
      constexpr uint64t kStep   = 0x9E37'79B9'7F4A'7C15ULL;
      constexpr uint32t kShift  = 40U;

      m_value                  += kStep;
      return static_cast<usize>((m_value >> kShift) % count);
    }

  private:
    uint64t m_value = 0U;
};

/// @brief A set of render targets. Null where nothing is bound.
struct Configuration {
    dakt::array<const Target*, kMaxNumRenderTargets> color                           = {};
    const Target*                                    depth                           = nullptr;

    auto               operator==(const Configuration& other) const noexcept -> bool = default;

    [[nodiscard]] auto renderTargets() const -> SwvkRenderTargets {
      SwvkRenderTargets result;

      for (usize i = 0U; i < color.size(); i++) {
        result.color[i].view = color[i] != nullptr ? color[i]->view : nullptr;
      }

      result.depth.view = depth != nullptr ? depth->view : nullptr;
      return result;
    }
};

/// @returns A configuration in which about half of the targets are bound
auto generate(Sequence&                   sequence,
              const dakt::vector<Target>& colorTargets,
              const dakt::vector<Target>& depthTargets) -> Configuration {
  const auto Pick = [&sequence](const dakt::vector<Target>& targets) -> const Target* {
    const usize Index = sequence.next(targets.size() * 2U);
    return Index < targets.size() ? &targets[Index] : nullptr;
  };

  Configuration result;

  for (const Target*& target : result.color) {
    target = Pick(colorTargets);
  }

  result.depth = Pick(depthTargets);
  return result;
}

/// @brief An attachment in the order the framebuffer numbers them
struct ExpectedAttachment {
    const Target* target     = nullptr;
    int32t        colorIndex = 0;
};

/// @returns Color targets in order without the gaps, then the depth-stencil target
auto expectedAttachments(const Configuration& config) -> dakt::vector<ExpectedAttachment> {
  dakt::vector<ExpectedAttachment> result;

  for (usize i = 0U; i < config.color.size(); i++) {
    if (config.color[i] != nullptr) {
      result.push_back({.target = config.color[i], .colorIndex = static_cast<int32t>(i)});
    }
  }

  if (config.depth != nullptr) {
    result.push_back({.target = config.depth, .colorIndex = -1});
  }

  return result;
}

void checkAttachments(test::Checker&                          checker,
                      const SwvkFramebufferInfo&              info,
                      const dakt::vector<ExpectedAttachment>& expected) {
  constexpr dakt::array kAspectMasks = {
   VkImageAspectFlags{0U}, kColor, kDepth, kStencil, kDepth | kStencil};

  checker.check(info.numAttachments() == expected.size(), "number of attachments");

  for (uint32t i = 0U; i < dakt::min<usize>(info.numAttachments(), expected.size()); i++) {
    const Target& target = *expected[i].target;

    checker.check(info.getColorAttachmentIndex(i) == expected[i].colorIndex, "color index");
    checker.check(info.getAttachment(i).view == target.view, "attachment by index");

    for (const VkImageAspectFlags Aspects : kAspectMasks) {
      checker.check(info.isWritable(i, Aspects) == ((Aspects & ~target.writable) == 0U),
                    "writable if the layout allows it for every aspect");
    }
  }
}

/// @brief Checks the queries that take a view, which does not have to be bound
void checkLookups(test::Checker&                          checker,
                  const SwvkFramebufferInfo&              info,
                  const dakt::vector<ExpectedAttachment>& expected,
                  const SwvkFramebufferSize&              size,
                  const dakt::vector<Target>&             targets) {
  for (const Target& target : targets) {
    int32t index = -1;

    for (usize i = 0U; i < expected.size() && index < 0; i++) {
      index = expected[i].target->matchGroup == target.matchGroup ? static_cast<int32t>(i) : -1;
    }

    checker.check(info.findAttachment(target.view) == index, "first attachment that matches");
    checker.check(info.isFullSize(target.view)
                    == (target.size.width
                        == size.width
                        && target.size.height
                        == size.height
                        && target.size.layers
                        == size.layers),
                  "view covers the framebuffer");
  }
}

void checkFormats(test::Checker&             checker,
                  const SwvkFramebufferInfo& info,
                  const Configuration&       config) {
  const SwvkRtInfo RtInfo = info.getRtInfo();

  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    const Target*  pTarget = config.color[i];
    const VkFormat Format  = pTarget != nullptr ? pTarget->format : VK_FORMAT_UNDEFINED;

    checker.check(info.getColorTarget(i).view == (pTarget != nullptr ? pTarget->view : nullptr),
                  "color target");
    checker.check(info.getColorFormat(i) == Format, "color format");
    checker.check(RtInfo.getColorFormat(i) == Format, "color format of the pipeline state");
  }

  const Target*  pDepth = config.depth;
  const VkFormat Format = pDepth != nullptr ? pDepth->format : VK_FORMAT_UNDEFINED;

  checker.check(info.getDepthTarget().view == (pDepth != nullptr ? pDepth->view : nullptr),
                "depth-stencil target");
  checker.check(info.getDepthFormat() == Format, "depth-stencil format");
  checker.check(RtInfo.getDepthStencilFormat() == Format,
                "depth-stencil format of the pipeline state");
  checker.check(RtInfo.getDepthStencilReadOnlyAspects()
                  == (pDepth != nullptr ? pDepth->aspects & ~pDepth->writable : 0U),
                "read-only aspects of the pipeline state");
}

void checkConfiguration(test::Checker&              checker,
                        const Configuration&        config,
                        const SwvkFramebufferSize&  defaultSize,
                        const dakt::vector<Target>& colorTargets,
                        const dakt::vector<Target>& depthTargets) {
  const dakt::vector<ExpectedAttachment> Expected = expectedAttachments(config);

  SwvkFramebufferSize                    size     = defaultSize;

  for (const ExpectedAttachment& attachment : Expected) {
    size.width  = dakt::min(size.width, attachment.target->size.width);
    size.height = dakt::min(size.height, attachment.target->size.height);
    size.layers = dakt::min(size.layers, attachment.target->size.layers);
  }

  const SwvkRenderTargets   Targets = config.renderTargets();
  const SwvkFramebufferInfo Info(Targets, defaultSize);

  checker.check(Info.attachments() == Targets, "render targets are kept");
  checker.check(Info.size().width
                  == size.width
                  && Info.size().height
                  == size.height
                  && Info.size().layers
                  == size.layers,
                "smallest size in each dimension");
  // The last attachment decides, which is the depth-stencil target if there is one
  checker.check(Info.getSampleCount() == (Expected.empty() ? 0U : Expected.back().target->samples),
                "sample count");

  checkAttachments(checker, Info, Expected);
  checkLookups(checker, Info, Expected, size, colorTargets);
  checkLookups(checker, Info, Expected, size, depthTargets);
  checkFormats(checker, Info, config);
}

void checkEmpty(test::Checker& checker) {
  const SwvkFramebufferInfo Default;
  checker.check(Default.size() == SwvkFramebufferSize(), "no size by default");
  checker.check(Default.numAttachments() == 0U && Default.getSampleCount() == 0U,
                "no attachments by default");
  checker.check(Default.attachments() == SwvkRenderTargets(), "no render targets by default");

  const SwvkFramebufferInfo Empty(SwvkRenderTargets(), kDefaultSize);
  checker.check(Empty.size() == kDefaultSize, "default size without attachments");
  checker.check(Empty.getRtInfo().getDepthStencilReadOnlyAspects() == 0U,
                "no read-only aspects without a depth-stencil target");

  const SwvkRenderingInfo Rendering;
  checker.check(Rendering.rendering.colorAttachmentCount
                  == 0U
                  && Rendering.rendering.pDepthAttachment
                  == nullptr
                  && Rendering.rendering.pStencilAttachment
                  == nullptr
                  && Rendering.depth.imageView
                  == VK_NULL_HANDLE
                  && Rendering.stencil.imageView
                  == VK_NULL_HANDLE,
                "rendering info starts out empty");
}

void checkGenerated(test::Checker& checker) {
  constexpr usize kConfigurations = 4'000U;

  Setup           setup;

  {
    const dakt::vector<Target> ColorTargets = createColorTargets(setup);
    const dakt::vector<Target> DepthTargets = createDepthTargets(setup);

    Sequence                   sequence;
    Configuration              previous;

    for (usize i = 0U; i < kConfigurations; i++) {
      const Configuration Config = generate(sequence, ColorTargets, DepthTargets);

      checkConfiguration(
        checker, Config, i % 2U == 0U ? kDefaultSize : kSmallDefault, ColorTargets, DepthTargets);

      checker.check((Config.renderTargets() == previous.renderTargets()) == (Config == previous),
                    "render target sets are compared by view");

      // Change one target only
      Configuration  changed = Config;
      const usize    Slot    = sequence.next(kMaxNumRenderTargets + 1U);
      const Target*& target  = Slot < kMaxNumRenderTargets ? changed.color[Slot] : changed.depth;
      const auto&    pool    = Slot < kMaxNumRenderTargets ? ColorTargets : DepthTargets;
      target                 = &pool[sequence.next(pool.size())];

      checker.check((changed.renderTargets() == Config.renderTargets()) == (changed == Config),
                    "a single target makes a difference");

      previous = Config;
    }

    // One target at a time, so that no other hides it
    for (const Target& target : ColorTargets) {
      Configuration config;
      config.color.back() = &target;
      checkConfiguration(checker, config, kDefaultSize, ColorTargets, DepthTargets);
    }

    for (const Target& target : DepthTargets) {
      Configuration config;
      config.depth = &target;
      checkConfiguration(checker, config, kDefaultSize, ColorTargets, DepthTargets);
    }
  }

  checker.check(setup.finish(), "nothing is leaked");
}

void checkLifetime(test::Checker& checker) {
  Setup setup;

  {
    SwvkFramebufferInfo info;

    {
      constexpr ImageDesc kDesc = {};
      SwvkRenderTargets   targets;
      targets.color[0].view =
        createTarget(
          createImage(setup, kDesc),
          kDesc,
          {
           .size = {.width = kDesc.extent.width, .height = kDesc.extent.height, .layers = 1U}
      })
          .view;
      info = SwvkFramebufferInfo(dakt::move(targets), kDefaultSize);
    }

    checker.check(fake_memory::state().images.size() == 1U, "a framebuffer keeps its targets");

    info = SwvkFramebufferInfo();
    checker.check(fake_memory::state().images.empty(), "and releases them");
  }

  checker.check(setup.finish(), "nothing is leaked");
}

/// @returns What a pair of a read and a write flag amounts to
constexpr auto accessOf(bool read, bool write) noexcept -> SwvkAccess {
  if (write) {
    return SwvkAccess::kWrite;
  }

  return read ? SwvkAccess::kRead : SwvkAccess::kNone;
}

/// @brief One flag per access, in place of the packed mask
struct MaskModel {
    dakt::array<bool, kMaxNumRenderTargets> colorRead    = {};
    dakt::array<bool, kMaxNumRenderTargets> colorWrite   = {};
    bool                                    depthRead    = false;
    bool                                    depthWrite   = false;
    bool                                    stencilRead  = false;
    bool                                    stencilWrite = false;
};

void checkMask(test::Checker& checker, const SwvkAttachmentMask& mask, const MaskModel& model) {
  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    checker.check(mask.getColorAccess(i) == accessOf(model.colorRead[i], model.colorWrite[i]),
                  "color access");
  }

  checker.check(mask.getDepthAccess() == accessOf(model.depthRead, model.depthWrite),
                "depth access");
  checker.check(mask.getStencilAccess() == accessOf(model.stencilRead, model.stencilWrite),
                "stencil access");
}

void checkAttachmentMask(test::Checker& checker) {
  constexpr uint32t kDepthStencilMasks = 16U;

  for (uint32t bits = 0U; bits < kDepthStencilMasks; bits++) {
    SwvkAttachmentMask mask;
    MaskModel          model;

    model.depthRead    = (bits & 1U) != 0U;
    model.depthWrite   = (bits & 2U) != 0U;
    model.stencilRead  = (bits & 4U) != 0U;
    model.stencilWrite = bits >= kDepthStencilMasks / 2U;

    if (model.depthRead) {
      mask.trackDepthRead();
    }

    if (model.depthWrite) {
      mask.trackDepthWrite();
    }

    if (model.stencilRead) {
      mask.trackStencilRead();
    }

    if (model.stencilWrite) {
      mask.trackStencilWrite();
    }

    checkMask(checker, mask, model);

    mask.unifyDepthStencilAccess();
    model.depthRead    = model.depthRead || model.stencilRead;
    model.stencilRead  = model.depthRead;
    model.depthWrite   = model.depthWrite || model.stencilWrite;
    model.stencilWrite = model.depthWrite;
    checkMask(checker, mask, model);

    // Every color target on its own, merged into the mask one after the other
    for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
      SwvkAttachmentMask color;

      if ((i + bits) % 3U != 0U) {
        color.trackColorRead(i);
        model.colorRead[i] = true;
      }

      if ((i + bits) % 2U != 0U) {
        color.trackColorWrite(i);
        model.colorWrite[i] = true;
      }

      mask.merge(color);
      checkMask(checker, mask, model);
    }

    mask.clear();
    checkMask(checker, mask, MaskModel());
  }
}

auto run() -> int {
  test::Checker checker;

  fake_image::install();

  checkEmpty(checker);
  checkGenerated(checker);
  checkLifetime(checker);
  checkAttachmentMask(checker);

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
