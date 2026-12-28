/// @file context_clear_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the clears of the context on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iterator>
#include <span>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_access.hxx>
#include <support/context_samples.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::RealDevice;
using namespace test::samples;
using Access                             = test::context::Access;

/// A quarter of the regular size
constexpr VkExtent3D         kSmall      = {.width = 16U, .height = 8U, .depth = 1U};

constexpr VkImageAspectFlags kAllAspects = kColorAspect | kDepthStencil;

constexpr auto               kFormats    = dakt::to_array<VkFormat>({
 VK_FORMAT_R8G8B8A8_UNORM,
 VK_FORMAT_B8G8R8A8_UNORM,
 VK_FORMAT_A2R10G10B10_UNORM_PACK32,
 VK_FORMAT_R16_SFLOAT,
 VK_FORMAT_R16G16B16A16_SFLOAT,
 VK_FORMAT_R32_SFLOAT,
 VK_FORMAT_D16_UNORM,
 VK_FORMAT_D32_SFLOAT,
 VK_FORMAT_D24_UNORM_S8_UINT,
 VK_FORMAT_D32_SFLOAT_S8_UINT,
});

/// @brief Clears whole views of every format, each aspect alone and together
void checkFormats(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  Sequence random;

  for (const VkFormat Format : kFormats) {
    for (const auto Samples : {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT}) {
      const bool bMulti = Samples != VK_SAMPLE_COUNT_1_BIT;

      Recording  context(real.device());
      Subject    subject = createFilled(
        io,
        context,
        {.format = Format, .layers = 3U, .mips = bMulti ? 1U : 3U, .samples = Samples});

      const Range Middle = {.mip = bMulti ? 0U : 1U, .layer = 1U, .layers = 2U};

      for (const VkImageAspectFlags Subset : kDepthStencilSubsets) {
        const bool               bDepth  = isDepthFormat(Format);
        const VkImageAspectFlags Aspects = bDepth ? Subset & subject.model.aspects() : kColorAspect;

        if (Aspects == 0U) {
          continue;
        }

        const Value Clear = randomValue(random);
        clearTarget(context, createView(*subject.image, Middle), Aspects, Clear);
        subject.clear(Middle, Aspects, subject.whole(Middle), Clear);

        compare(checker, io, context, {&subject}, "a clear of a whole view");
      }
    }
  }
}

/// @brief Checks what the list of deferred clears makes of several of them
void checkDeferred(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  constexpr uint32t kRepeated = 27U;

  Sequence          random;
  Recording         context(real.device());
  const Access      Private(*context);

  Subject           color = createFilled(io, context, {.layers = 2U, .mips = 2U});
  Subject           depth = createFilled(io, context, {.format = kD24S8, .layers = 2U});

  const Range       First = {};
  const Range       Both  = {.layers = 2U};

  // As often as the game repeats them in a frame
  Value last;

  for (uint32t i = 0U; i < kRepeated; i++) {
    last = randomValue(random);
    // A new view object each time would be the same one, so use one of another layout
    clearTarget(context,
                createView(*depth.image,
                           First,
                           i % 2U == 0U ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                                        : VK_IMAGE_LAYOUT_GENERAL),
                kDepthStencil,
                last);
  }

  checker.check(Private.clears().size() == 1U, "repeated clears are merged");
  depth.clear(First, kDepthStencil, depth.whole(First), last);

  // Stencil gets another value, and depth keeps its own
  const Value Stencil = randomValue(random);
  clearTarget(context, createView(*depth.image), kStencil, Stencil);
  checker.check(Private.clears().size() == 1U, "aspects are merged");
  depth.clear(First, kStencil, depth.whole(First), Stencil);

  // Another subresource, and one of another image
  const Range Mip   = {.mip = 1U};
  const Value Small = randomValue(random);
  clearTarget(context, createView(*color.image, Mip), kColorAspect, Small);
  color.clear(Mip, kColorAspect, color.whole(Mip), Small);
  checker.check(Private.clears().size() == 2U, "clears of different images are kept");

  // This one overlaps the first, so everything is executed before
  const Value Large = randomValue(random);
  clearTarget(context, createView(*depth.image, Both), kDepthAspect, Large);
  depth.clear(Both, kDepthAspect, depth.whole(Both), Large);
  checker.check(Private.clears().size() == 1U, "an overlapping clear executes those before");
  compare(checker, io, context, {&color, &depth}, "merged clears");
  checker.check(Private.clears().empty(), "nothing is left");

  // A discard takes the clear back, and a clear the discard
  const Value Again = randomValue(random);
  clearTarget(context, createView(*color.image), kColorAspect, Large);
  clearTarget(context, createView(*color.image), 0U, {}, kColorAspect);
  checker.check(Private.clears().size()
                  == 1U
                  && Private.clears()[0U].clearAspects
                  == 0U
                  && Private.clears()[0U].discardAspects
                  == kColorAspect,
                "a discard after a clear");
  color.discard(First, kColorAspect);
  clearTarget(context, createView(*color.image), kColorAspect, Again);
  checker.check(Private.clears()[0U].discardAspects == 0U, "a clear after a discard");
  color.clear(First, kColorAspect, color.whole(First), Again);

  // Both in one call: stencil is not needed any more
  clearTarget(context, createView(*depth.image), kDepthAspect, Again, kStencil);
  depth.clear(First, kDepthAspect, depth.whole(First), Again);
  depth.discard(First, kStencil);
  checker.check(Private.clears().size() == 2U && Private.clears()[1U].discardAspects == kStencil,
                "a clear with a discard");

  // Discards of overlapping views
  clearTarget(context, createView(*color.image, Both), 0U, {}, kColorAspect);
  color.discard(Both, kColorAspect);
  checker.check(Private.clears().size() == 1U, "an overlapping discard executes those before");
  compare(checker, io, context, {&color, &depth}, "clears and discards");
}

/// @brief Clears images that are new, whose other contents are undefined
void checkNewImages(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  Sequence  random;
  Recording context(real.device());

  for (const VkFormat Format : {kRgba, kD24S8}) {
    for (const auto Samples : {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT}) {
      const Rc<SwvkImage> Image =
        createImage(context.device(), {.format = Format, .samples = Samples});
      Subject     subject = {.image = Image, .model = Contents(*Image)};

      const Value Clear   = randomValue(random);
      clearTarget(context, createView(*Image), subject.model.aspects(), Clear);
      subject.clear({}, kAllAspects, subject.whole({}), Clear);
      compare(checker, io, context, {&subject}, "a clear of a new image");
    }
  }
}

/// @brief Clears views of 3D images, whose layers are slices
void checkVolumes(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  Sequence  random;
  Recording context(real.device());

  Subject   volume =
    createFilled(io,
                 context,
                 {
                  .extent = {.width = kSmall.width, .height = kSmall.height, .depth = 4U},
                  .mips   = 2U,
                  .type   = VK_IMAGE_TYPE_3D,
  });

  const Range Slices = {.mip = 0U, .layer = 1U, .layers = 2U};
  const Range Mip    = {.mip = 1U, .layer = 0U, .layers = 2U};

  for (const Range& range : {Slices, Mip}) {
    const Value Clear = randomValue(random);
    clearTarget(context, createView(*volume.image, range), kColorAspect, Clear);
    volume.clear(range, kColorAspect, volume.whole(range), Clear);
  }

  compare(checker, io, context, {&volume}, "a clear of slices");
}

/// @brief Clears a storage image, first two parts that overlap, then everything
void checkComputeImage(test::Checker&   checker,
                       SampleIo&        io,
                       Recording&       context,
                       Sequence&        random,
                       const ImageDesc& desc) {
  constexpr VkRect2D kOther = {
   .offset = {},
     .extent = {.width = 9U, .height = 7U}
  };

  Subject subject          = createFilled(io, context, desc);

  // For 3D images, only some of the slices
  const bool       bVolume = desc.type == VK_IMAGE_TYPE_3D;
  const uint32t    First   = bVolume ? 1U : 0U;
  const uint32t    Slices  = bVolume ? 4U : 1U;
  const Range      Cleared = {.layer = First, .layers = bVolume ? Slices : desc.layers};

  SwvkImageViewKey key;
  key.viewType   = desc.layers > 1U ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
  key.viewType   = bVolume ? VK_IMAGE_VIEW_TYPE_3D : key.viewType;
  key.format     = desc.format;
  key.usage      = VK_IMAGE_USAGE_STORAGE_BIT;
  key.layout     = VK_IMAGE_LAYOUT_GENERAL;
  key.aspects    = kColorAspect;
  key.mipCount   = 1U;
  key.layerCount = static_cast<uint16t>(desc.layers);

  const Rc<SwvkImageView> View = subject.image->createView(key);

  for (const VkRect2D& rect : {kPart, kOther}) {
    const Value Clear = randomValue(random);
    context->clearImageView(
      View,
      {.x = rect.offset.x, .y = rect.offset.y, .z = static_cast<int32t>(First)},
      {.width = rect.extent.width, .height = rect.extent.height, .depth = Slices},
      kColorAspect,
      Clear.get(kColorAspect));
    subject.clear(Cleared, kColorAspect, rect, Clear);
  }

  compare(checker, io, context, {&subject}, "a clear with a compute shader");

  // The old contents are discarded. In a new list, so that it is executed before all others.
  const Value All = randomValue(random);
  context->clearImageView(
    View, {}, subject.image->mipLevelExtent(0U), kColorAspect, All.get(kColorAspect));
  subject.clear({.layers = subject.model.extent(0U).depth}, kColorAspect, subject.whole({}), All);
  compare(checker, io, context, {&subject}, "a clear of a whole storage image");
}

/// @brief Clears new images that cannot be rendered to
void checkStorageOnly(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  Sequence            random;
  Recording           context(real.device());

  const Rc<SwvkImage> Image = createImage(
    context.device(), {.usage = VK_IMAGE_USAGE_STORAGE_BIT, .layout = VK_IMAGE_LAYOUT_GENERAL});
  Subject          subject = {.image = Image, .model = Contents(*Image)};

  SwvkImageViewKey key;
  key.viewType                 = VK_IMAGE_VIEW_TYPE_2D;
  key.format                   = Image->info().format;
  key.usage                    = VK_IMAGE_USAGE_STORAGE_BIT;
  key.layout                   = VK_IMAGE_LAYOUT_GENERAL;
  key.aspects                  = kColorAspect;
  key.mipCount                 = 1U;
  key.layerCount               = 1U;

  const Rc<SwvkImageView> View = Image->createView(key);

  const Value             All  = randomValue(random);
  const Value             Part = randomValue(random);
  context->clearImageView(View, {}, Image->mipLevelExtent(0U), kColorAspect, All.get(kColorAspect));
  clearPart(context, View, kColorAspect, kPart, Part);
  subject.clear({}, kColorAspect, subject.whole({}), All);
  subject.clear({}, kColorAspect, kPart, Part);
  compare(checker, io, context, {&subject}, "clears of an image with storage usage only");
}

/// @brief Clears views for storage images, which takes a compute shader
void checkCompute(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  constexpr dakt::array kStorageFormats = {
   VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32_SFLOAT};
  constexpr VkExtent3D kVolume = {.width = 32U, .height = 16U, .depth = 6U};

  Sequence             random;
  Recording            context(real.device());

  for (const VkFormat Format : kStorageFormats) {
    ImageDesc desc;
    desc.format = Format;
    desc.usage  = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    desc.layout = VK_IMAGE_LAYOUT_GENERAL;
    checkComputeImage(checker, io, context, random, desc);

    desc.layers = 3U;
    checkComputeImage(checker, io, context, random, desc);

    desc.layers = 1U;
    desc.type   = VK_IMAGE_TYPE_3D;
    desc.extent = kVolume;
    checkComputeImage(checker, io, context, random, desc);
  }
}

/// @brief Clears views that have the color components in another order
void checkSwizzle(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  Sequence         random;
  Recording        context(real.device());

  Subject          subject     = createFilled(io, context, {});

  SwvkImageViewKey key         = createView(*subject.image)->info();
  key.packedSwizzle            = SwvkImageViewKey::packSwizzle({.r = VK_COMPONENT_SWIZZLE_B,
                                                                .g = VK_COMPONENT_SWIZZLE_R,
                                                                .b = VK_COMPONENT_SWIZZLE_G,
                                                                .a = VK_COMPONENT_SWIZZLE_A});
  const Rc<SwvkImageView> View = subject.image->createView(key);

  // Shaders read red from blue, so the red value goes there
  const auto Swizzle           = [](const Value& value) -> Value {
    return {
     .codes = {value.codes[1U], value.codes[2U], value.codes[0U], value.codes[3U]}
    };
  };

  const Value Target = randomValue(random);
  clearTarget(context, View, kColorAspect, Target);
  subject.clear({}, kColorAspect, subject.whole({}), Swizzle(Target));
  compare(checker, io, context, {&subject}, "components of a cleared target");

  // The same through the other method, for a whole view and for a part of it
  const Value Whole = randomValue(random);
  clearPart(context, View, kColorAspect, subject.whole({}), Whole);
  subject.clear({}, kColorAspect, subject.whole({}), Swizzle(Whole));
  compare(checker, io, context, {&subject}, "components of a cleared view");

  const Value Part = randomValue(random);
  clearPart(context, View, kColorAspect, kPart, Part);
  subject.clear({}, kColorAspect, kPart, Swizzle(Part));
  compare(checker, io, context, {&subject}, "components of a part of a view");
}

/// @brief Clears views that have another format than their image
///
/// Some drivers need another command for this.
void checkViewFormats(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  constexpr dakt::array kViewFormats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};

  Sequence              random;
  Recording             context(real.device());
  Subject               subject  = createFilled(io, context, {.layers = 2U}, kViewFormats);

  SwvkImageViewKey      key      = createView(*subject.image, {.layers = 2U})->info();
  key.format                     = VK_FORMAT_R8G8B8A8_SRGB;
  const Rc<SwvkImageView> View   = subject.image->createView(key);

  const auto              Encode = [&subject](const VkRect2D& rect, const Value& value) -> void {
    Color result = value.color();

    for (uint32t i = 0U; i < result.size(); i++) {
      result[i] = i < 3U ? encodeSrgb(result[i]) : result[i];
    }

    subject.set({.layers = 2U}, kColorAspect, rect, [&result](VkImageAspectFlags) -> Color {
      return result;
    });
  };

  const Value Whole = randomValue(random);
  clearTarget(context, View, kColorAspect, Whole);
  Encode(subject.whole({}), Whole);
  compare(checker, io, context, {&subject}, "a clear of an sRGB view");

  const Value Part = randomValue(random);
  clearPart(context, View, kColorAspect, kPart, Part);
  Encode(kPart, Part);
  compare(checker, io, context, {&subject}, "a clear of a part of an sRGB view");
}

/// @brief Clears parts of views that are not bound, of every format
void checkParts(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  Sequence random;

  for (const VkFormat Format : kFormats) {
    for (const auto Samples : {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT}) {
      Recording context(real.device());
      Subject   subject =
        createFilled(io, context, {.format = Format, .layers = 3U, .samples = Samples});
      const Range Layers = {.layer = 1U, .layers = 2U};

      for (const VkImageAspectFlags Subset : kDepthStencilSubsets) {
        const VkImageAspectFlags Aspects =
          isDepthFormat(Format) ? Subset & subject.model.aspects() : kColorAspect;

        if (Aspects != 0U) {
          const Value Clear = randomValue(random);
          clearPart(context, createView(*subject.image, Layers), Aspects, kPart, Clear);
          subject.clear(Layers, Aspects, kPart, Clear);
        }
      }

      compare(checker, io, context, {&subject}, "a clear of a part of a view");
    }
  }

  // Areas that are partly or entirely outside. A negative offset does not make the area smaller.
  Recording        context(real.device());
  Subject          subject = createFilled(io, context, {});
  constexpr int32t kFar    = 28;
  constexpr int32t kLow    = 12;
  const Value      Corner  = randomValue(random);
  const Value      Outside = randomValue(random);

  clearPart(context,
            createView(*subject.image),
            kColorAspect,
            {
             .offset = {.x = kFar, .y = kLow},
               .extent = kPart.extent
  },
            Corner);
  subject.clear(
    {
  },
    kColorAspect,
    {.offset = {.x = kFar, .y = kLow}, .extent = {.width = 4U, .height = 4U}},
    Corner);

  clearPart(context,
            createView(*subject.image),
            kColorAspect,
            {
             .offset = { .x = -kFar,       .y = 0},
               .extent = {.width = 2U, .height = 2U}
  },
            Corner);
  subject.clear(
    {
  },
    kColorAspect,
    {.offset = {}, .extent = {.width = 2U, .height = 2U}},
    Corner);

  clearPart(context,
            createView(*subject.image),
            kColorAspect,
            {
             .offset = {.x = 0, .y = kFar},
               .extent = kPart.extent
  },
            Outside);
  compare(checker, io, context, {&subject}, "a clear at the edge");
}

/// @brief Checks which clears become a part of the render pass, and which do not
void checkFolding(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  Sequence                random;
  Recording               context(real.device());
  const Access            Private(*context);
  const bool              bTiler = context.device().perfHints().preferRenderPassOps;

  Subject                 color  = createFilled(io, context, {});
  Subject                 depth  = createFilled(io, context, {.format = kD24S8});
  const Rc<SwvkImageView> Color  = createView(*color.image);
  const Rc<SwvkImageView> Depth  = createView(*depth.image);
  const Rc<SwvkImageView> ReadOnly =
    createView(*depth.image, {}, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);

  const auto LoadOps = [&Private]() -> dakt::array<VkAttachmentLoadOp, 3U> {
    const SwvkRenderingInfo& info = Private.om().renderingInfo;
    return {info.color[0U].loadOp, info.depth.loadOp, info.stencil.loadOp};
  };

  const auto ClearBoth = [&]() -> void {
    const Value First  = randomValue(random);
    const Value Second = randomValue(random);
    clearTarget(context, Color, kColorAspect, First);
    clearTarget(context, Depth, kDepthStencil, Second);
    color.clear({}, kColorAspect, color.whole({}), First);
    depth.clear({}, kDepthStencil, depth.whole({}), Second);
  };

  const auto Begin = [&]() -> void {
    // The part of the color target that is cleared here begins the render pass
    const Value Part = randomValue(random);
    clearPart(context, Color, kColorAspect, kPart, Part);
    color.clear({}, kColorAspect, kPart, Part);
    checker.check(Private.isActive(), "the render pass has begun");
  };

  constexpr auto kLoad  = VK_ATTACHMENT_LOAD_OP_LOAD;
  constexpr auto kClear = VK_ATTACHMENT_LOAD_OP_CLEAR;

  // Clears of what is bound begin the pass
  bindTargets(context, Color, Depth);
  Begin();
  Private.endRenderPass(true);
  ClearBoth();
  Begin();
  checker.check(LoadOps() == dakt::array{kClear, kClear, kClear}, "clears begin the pass");
  compare(checker, io, context, {&color, &depth}, "clears at the beginning of a pass");

  // In the middle of a pass, the clears are recorded when something else happens in it
  Begin();
  ClearBoth();
  checker.check(Private.isActive() && Private.clears().size() == 2U, "clears wait");
  Begin();
  checker.check(Private.isActive() && Private.clears().empty(), "clears inside of the pass");
  // Nothing has used the depth target before, so on tilers it is cleared by the pass
  checker.check(LoadOps() == dakt::array{kLoad, bTiler ? kClear : kLoad, bTiler ? kClear : kLoad},
                "clears that are moved to the beginning of the pass");
  compare(checker, io, context, {&color, &depth}, "clears in the middle of a pass");

  // Not if the pass has used the target before
  Begin();
  const Value Before = randomValue(random);
  clearPart(context, Depth, kDepthStencil, kPart, Before);
  depth.clear({}, kDepthStencil, kPart, Before);
  ClearBoth();
  Begin();
  checker.check(LoadOps() == dakt::array{kLoad, kLoad, kLoad}, "clears stay behind earlier ones");
  compare(checker, io, context, {&color, &depth}, "clears of what the pass has used");

  // A target that was only read has to be stored after all. The mask stands for a draw that tests
  // depth and does not write it.
  Begin();
  Private.om().attachmentMask.trackDepthRead();
  Private.om().attachmentMask.trackStencilRead();
  ClearBoth();
  Begin();
  Private.endRenderPass(true);
  checker.check(Private.om().renderingInfo.depth.storeOp
                  == VK_ATTACHMENT_STORE_OP_STORE
                  && Private.om().renderingInfo.stencil.storeOp
                  == VK_ATTACHMENT_STORE_OP_STORE,
                "a cleared target is stored");
  compare(checker, io, context, {&color, &depth}, "clears of what the pass has read");

  // A compute shader cannot run in the pass, or before it if the image is in use already
  Subject storage =
    createFilled(io,
                 context,
                 {.usage  = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                  .layout = VK_IMAGE_LAYOUT_GENERAL});
  SwvkImageViewKey key     = Color->info();
  key.usage                = VK_IMAGE_USAGE_STORAGE_BIT;
  key.layout               = VK_IMAGE_LAYOUT_GENERAL;
  const Value StorageValue = randomValue(random);
  Begin();
  Private.flags().clr(SwvkContextFlag::kGpDirtyPipeline);
  clearPart(context, storage.image->createView(key), kColorAspect, kPart, StorageValue);
  storage.clear({}, kColorAspect, kPart, StorageValue);
  checker.check(!Private.isActive() && Private.flags().test(SwvkContextFlag::kGpDirtyPipeline),
                "a compute shader ends the pass");
  compare(checker, io, context, {&color, &storage}, "a compute shader between render passes");

  // Not if shaders read the target in the same pass
  bindTargets(context, Color, Depth, kColorAspect);
  Begin();
  Private.endRenderPass(true);
  ClearBoth();
  Begin();
  checker.check(LoadOps() == dakt::array{kLoad, kClear, kClear}, "no clear in a feedback loop");
  compare(checker, io, context, {&color, &depth}, "a clear before a feedback loop");

  // Not if the target is bound for reading only
  bindTargets(context, Color, ReadOnly);
  Begin();
  Private.endRenderPass(true);
  ClearBoth();
  Begin();
  checker.check(LoadOps()[0U] == kClear && LoadOps()[1U] != kClear && LoadOps()[2U] != kClear,
                "no clear of what cannot be written");
  ClearBoth();
  Begin();
  compare(checker, io, context, {&color, &depth}, "clears of a read-only target");

  // A part of a depth target that is read-only, and one aspect only
  const Value Part = randomValue(random);
  clearPart(context, Depth, kDepthAspect, kPart, Part);
  depth.clear({}, kDepthAspect, kPart, Part);
  bindTargets(context, Color, Depth);
  clearPart(context, Depth, kStencil, kPart, Part);
  depth.clear({}, kStencil, kPart, Part);
  compare(checker, io, context, {&color, &depth}, "parts of a depth target");
}

/// @brief Checks clears that cover the framebuffer, but only a part of a larger target
void checkMixedSizes(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  constexpr VkRect2D kCorner = {
   .offset = {},
     .extent = {.width = 3U, .height = 2U}
  };
  constexpr VkRect2D kQuarter = {
   .offset = {},
     .extent = {.width = 16U, .height = 8U}
  };

  Sequence     random;
  Recording    context(real.device());
  const Access Private(*context);
  const bool   bTiler   = context.device().perfHints().preferRenderPassOps;

  Subject      color    = createFilled(io, context, {.extent = kSmall});
  Subject      depth    = createFilled(io, context, {.format = kD24S8});
  const Value  Part     = randomValue(random);
  const Value  Again    = randomValue(random);
  const Value  NotInRow = randomValue(random);

  bindTargets(context, createView(*color.image), createView(*depth.image));

  // Covers the framebuffer
  clearPart(context, createView(*depth.image), kDepthStencil, kQuarter, Part);
  depth.clear({}, kDepthStencil, kQuarter, Part);
  checker.check((Private.om().renderingInfo.depth.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) == bTiler,
                "a clear of the whole framebuffer");

  // Again, in the same pass
  clearPart(context, createView(*depth.image), kDepthAspect, kQuarter, Again);
  depth.clear({}, kDepthAspect, kQuarter, Again);
  checker.check(Private.isActive(), "still in the pass");

  // Larger than the framebuffer
  clearPart(context, createView(*depth.image), kDepthStencil, kPart, NotInRow);
  depth.clear({}, kDepthStencil, kPart, NotInRow);
  checker.check(!Private.isActive(), "not possible in the pass");

  compare(checker, io, context, {&color, &depth}, "targets of different sizes");

  // Everything, which is more than the framebuffer: before a pass, and in the middle of one
  for (uint32t i = 0U; i < 2U; i++) {
    const Value Whole = randomValue(random);
    clearTarget(context, createView(*depth.image), kDepthStencil, Whole);
    depth.clear({}, kDepthStencil, depth.whole({}), Whole);
    clearPart(context, createView(*color.image), kColorAspect, kCorner, Whole);
    color.clear({}, kColorAspect, kCorner, Whole);

    const Value Corner = randomValue(random);
    clearPart(context, createView(*depth.image), kDepthStencil, kCorner, Corner);
    depth.clear({}, kDepthStencil, kCorner, Corner);
    checker.check(Private.isActive(), "a pass after a clear of the larger target");
  }

  compare(checker, io, context, {&color, &depth}, "clears of the larger target");
}

/// @brief Clears the used half of the shadow map as the game does in every frame
///
/// 37 times per frame, 27 of them without anything in between. Before some of them it changes to
/// the back buffer and back.
void checkShadowMap(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  constexpr uint32t    kClears = 37U;
  constexpr uint32t    kDraws  = 4U;
  constexpr VkExtent3D kMap    = {.width = 128U, .height = 64U, .depth = 1U};
  constexpr VkRect2D   kHalf   = {
   .offset = {},
     .extent = {.width = 64U, .height = 64U}
  };

  Sequence  random;
  Recording context(real.device());

  Subject   map      = createFilled(io,
                                    context,
                                    {.format = VK_FORMAT_R32_SFLOAT,
                                     .extent = kMap,
                                     .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
  Subject   mapDepth = createFilled(
    io,
    context,
    {.format = kD24S8, .extent = kMap, .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL});
  Subject back = createFilled(io, context, {.samples = VK_SAMPLE_COUNT_4_BIT});
  Subject backDepth =
    createFilled(io, context, {.format = kD24S8, .samples = VK_SAMPLE_COUNT_4_BIT});

  const Rc<SwvkImageView> Map       = createView(*map.image);
  const Rc<SwvkImageView> MapDepth  = createView(*mapDepth.image);
  const Rc<SwvkImageView> Back      = createView(*back.image);
  const Rc<SwvkImageView> BackDepth = createView(*backDepth.image);

  for (uint32t i = 0U; i < kClears; i++) {
    bindTargets(context, Map, MapDepth);

    const Value Clear = randomValue(random);
    clearPart(context, MapDepth, kDepthAspect, kHalf, Clear);
    mapDepth.clear({}, kDepthAspect, kHalf, Clear);

    if (i % kDraws == 0U) {
      bindTargets(context, Back, BackDepth);

      // Stands for the draws with the light
      const Value Draw = randomValue(random);
      clearPart(context, Back, kColorAspect, kPart, Draw);
      back.clear({}, kColorAspect, kPart, Draw);
    }
  }

  compare(checker, io, context, {&map, &mapDepth, &back, &backDepth}, "clears of a shadow map");
}

/// @brief Clears random parts of random views and repeats them on the host
void checkRandom(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  constexpr uint32t kRounds         = 6U;
  constexpr uint32t kSteps          = 150U;
  constexpr uint32t kActions        = 20U;
  // Actions from the one before to this one do the same
  constexpr uint32t     kBind       = 4U;
  constexpr uint32t     kDiscard    = 5U;
  constexpr uint32t     kClearWhole = 9U;

  Sequence              random;
  Recording             context(real.device());

  dakt::vector<Subject> subjects;
  subjects.push_back(createFilled(io, context, {.layers = 3U, .mips = 2U}));
  subjects.push_back(createFilled(io, context, {.format = kD24S8, .layers = 3U, .mips = 2U}));
  subjects.push_back(createFilled(io, context, {.layers = 2U, .samples = VK_SAMPLE_COUNT_4_BIT}));
  subjects.push_back(
    createFilled(io, context, {.format = kD24S8, .layers = 2U, .samples = VK_SAMPLE_COUNT_4_BIT}));
  // Textures, which leave their regular layout for every clear, one subresource at a time
  subjects.push_back(createFilled(
    io, context, {.layers = 2U, .mips = 2U, .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}));
  subjects.push_back(createFilled(io,
                                  context,
                                  {.format = kD24S8,
                                   .layers = 2U,
                                   .mips   = 2U,
                                   .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL}));

  const auto RandomRange = [&random](const Subject& subject) -> Range {
    const SwvkImageCreateInfo& info   = subject.image->info();
    const uint32t              Layers = 1U + random.next(info.numLayers);

    return {.mip    = random.next(info.mipLevels),
            .layer  = random.next(info.numLayers - Layers + 1U),
            .layers = Layers};
  };

  const auto RandomAspects = [&random](const Subject& subject) -> VkImageAspectFlags {
    return (subject.model.aspects() & kColorAspect) != 0U
             ? kColorAspect
             : kDepthStencilSubsets[random.next(static_cast<uint32t>(kDepthStencilSubsets.size()))];
  };

  const auto Bind = [&]() -> void {
    constexpr dakt::array kLayouts = {
     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
     VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
    };

    // Color and depth targets of a pass are neighbors, with the same number of samples
    const uint32t First  = random.next(3U) * 2U;
    const Range   Color  = RandomRange(subjects[First]);
    const Range   Depth  = RandomRange(subjects[First + 1U]);
    const auto    Layout = kLayouts[random.next(static_cast<uint32t>(kLayouts.size()))];

    bindTargets(context,
                random.once(4U) ? nullptr : createView(*subjects[First].image, Color),
                random.once(4U) ? nullptr : createView(*subjects[First + 1U].image, Depth, Layout));
  };

  for (uint32t round = 0U; round < kRounds; round++) {
    for (uint32t step = 0U; step < kSteps; step++) {
      const uint32t Action          = random.next(kActions);
      Subject&      subject         = subjects[random.next(static_cast<uint32t>(subjects.size()))];
      const Range   Used            = RandomRange(subject);
      const Rc<SwvkImageView>  View = createView(*subject.image, Used);
      const VkImageAspectFlags Aspects = RandomAspects(subject);
      const Value              Clear   = randomValue(random);
      const VkRect2D           Whole   = subject.whole(Used);

      if (Action == 0U) {
        context->flushCommandList(nullptr, 0U);
      } else if (Action == 1U) {
        // Executes everything
        context->transformImage(subject.image,
                                subject.image->getAvailableSubresources(),
                                subject.image->info().layout,
                                subject.image->info().layout);
      } else if (Action <= kBind) {
        Bind();
      } else if (Action == kDiscard) {
        const VkImageAspectFlags Rest = subject.model.aspects() & ~Aspects;
        clearTarget(context, View, Aspects, Clear, Rest);
        subject.clear(Used, Aspects, Whole, Clear);
        subject.discard(Used, Rest);
      } else if (Action <= kClearWhole) {
        clearTarget(context, View, Aspects, Clear);
        subject.clear(Used, Aspects, Whole, Clear);
      } else {
        const auto Width  = static_cast<int32t>(Whole.extent.width);
        const auto Height = static_cast<int32t>(Whole.extent.height);
        const auto X      = static_cast<int32t>(random.next(Whole.extent.width));
        const auto Y      = static_cast<int32t>(random.next(Whole.extent.height));

        VkRect2D   rect   = {
         .offset = {                                                     .x = X,.y = Y                                                                         },
         .extent = {.width  = 1U + random.next(static_cast<uint32t>(Width - X)),
                    .height = 1U + random.next(static_cast<uint32t>(Height - Y))}
        };

        // Often half of it or everything, like the game
        if (random.once(2U)) {
          rect                = Whole;
          rect.extent.width >>= random.next(2U);
        }

        clearPart(context, View, Aspects, rect, Clear);
        subject.clear(Used, Aspects, rect, Clear);
      }
    }

    dakt::vector<const Subject*> all;
    dakt::ranges::transform(subjects,
                            dakt::back_inserter(all),
                            [](const Subject& subject) -> const Subject* { return &subject; });
    compare(checker, io, context, all, "contents after random clears");
  }
}

void checkAll(test::Checker& checker, const RealDevice& real) {

  SampleIo io(real.device());

  checkFormats(checker, real, io);
  checkDeferred(checker, real, io);
  checkNewImages(checker, real, io);
  checkVolumes(checker, real, io);
  checkStorageOnly(checker, real, io);
  checkCompute(checker, real, io);
  checkSwizzle(checker, real, io);
  checkViewFormats(checker, real, io);
  checkParts(checker, real, io);
  checkFolding(checker, real, io);
  checkMixedSizes(checker, real, io);
  checkShadowMap(checker, real, io);
  checkRandom(checker, real, io);
}

void run(test::Checker& checker) {
  const auto CheckAll = [&checker](const RealDevice& real) -> void { checkAll(checker, real); };

  // Every access is checked against the barriers of the context
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  test::real::forEachModel(checker, CheckAll);
  // With layout transitions, which drivers with unified layouts do not need
  test::real::forEachModel(checker, CheckAll, {.config = "swvk.enableUnifiedImageLayouts = False"});
  // With render passes that can still change until they end
  test::real::forEachModel(checker, CheckAll, {.config = "swvk.tilerMode = True"});
  test::real::forEachModel(
    checker, CheckAll, {.config = "swvk.tilerMode = True;swvk.enableUnifiedImageLayouts = False"});
  // With debug labels
  test::real::forEachModel(checker, CheckAll, {.debug = "capture"});

  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", nullptr);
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
