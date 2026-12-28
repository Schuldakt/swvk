/// @file meta_copy_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the pipelines that copy images on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>
#include <string_view>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/include.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_meta.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/meta_copy.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace meta                         = test::fake::meta;
using Model                            = test::fake::descriptor::Model;

using ImageCopy                        = SwvkMetaImageCopy;
using InputCopy                        = SwvkMetaInputAttachmentImageCopy;
using BufferToImage                    = SwvkMetaBufferToImageCopy;
using ImageToBuffer                    = SwvkMetaImageToBufferCopy;

constexpr VkShaderStageFlags kGraphics = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
constexpr VkImageAspectFlags kColor    = VK_IMAGE_ASPECT_COLOR_BIT;
constexpr VkImageAspectFlags kDepth    = VK_IMAGE_ASPECT_DEPTH_BIT;
constexpr VkImageAspectFlags kStencil  = VK_IMAGE_ASPECT_STENCIL_BIT;

/// @brief Aspects that are written, and whether stencil is written bit by bit
struct AspectCase {
    VkFormat           format         = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags aspects        = 0U;
    VkBool32           bitwiseStencil = VK_FALSE;
};

constexpr auto kAspects = dakt::to_array<AspectCase>({
 {.format = VK_FORMAT_R16_UNORM, .aspects = kColor},
 {.format = VK_FORMAT_R32G32_UINT, .aspects = kColor},
 {.format = VK_FORMAT_D16_UNORM, .aspects = kDepth},
 {.format = VK_FORMAT_D24_UNORM_S8_UINT, .aspects = kDepth},
 {.format = VK_FORMAT_D24_UNORM_S8_UINT, .aspects = kStencil},
 {.format = VK_FORMAT_D24_UNORM_S8_UINT, .aspects = kDepth | kStencil},
 {.format = VK_FORMAT_D24_UNORM_S8_UINT, .aspects = kStencil, .bitwiseStencil = VK_TRUE},
});

/// @brief A view type and a sample count that go together
struct ShapeCase {
    VkImageViewType       viewType = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
    VkSampleCountFlagBits samples  = VK_SAMPLE_COUNT_1_BIT;
};

constexpr auto kShapes = dakt::to_array<ShapeCase>({
 {.viewType = VK_IMAGE_VIEW_TYPE_1D},
 {.viewType = VK_IMAGE_VIEW_TYPE_1D_ARRAY},
 {.viewType = VK_IMAGE_VIEW_TYPE_2D},
 {.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY},
 {.viewType = VK_IMAGE_VIEW_TYPE_3D},
 {.viewType = VK_IMAGE_VIEW_TYPE_2D, .samples = VK_SAMPLE_COUNT_4_BIT},
 {.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY, .samples = VK_SAMPLE_COUNT_8_BIT},
});

auto binding(VkDescriptorType type, VkShaderStageFlags stages) -> SwvkDescriptorSetLayoutBinding {
  return {type, 1U, stages};
}

auto makeImageCopyKeys() -> dakt::vector<ImageCopy::Key> {
  dakt::vector<ImageCopy::Key> keys;

  for (const ShapeCase& shape : kShapes) {
    for (const AspectCase& aspect : kAspects) {
      keys.push_back({.srcViewType    = shape.viewType,
                      .dstFormat      = aspect.format,
                      .dstAspects     = aspect.aspects,
                      .samples        = shape.samples,
                      .bitwiseStencil = aspect.bitwiseStencil});
    }
  }

  return keys;
}

/// @returns Keys for data with the same format as the image
auto makeBufferToImageKeys() -> dakt::vector<BufferToImage::Key> {
  dakt::vector<BufferToImage::Key> keys;

  for (const ShapeCase& shape : kShapes) {
    for (const AspectCase& aspect : kAspects) {
      const bool bColor = aspect.aspects == kColor;
      keys.push_back({.dstViewType    = shape.viewType,
                      .srcFormat      = aspect.format,
                      .dstFormat      = aspect.format,
                      .bufferFormat   = bColor ? aspect.format : VK_FORMAT_R32_UINT,
                      .dstAspects     = aspect.aspects,
                      .samples        = shape.samples,
                      .bitwiseStencil = aspect.bitwiseStencil});
    }
  }

  return keys;
}

auto makeImageToBufferKeys() -> dakt::vector<ImageToBuffer::Key> {
  dakt::vector<ImageToBuffer::Key> keys;

  for (const ShapeCase& shape : kShapes) {
    if (shape.samples == VK_SAMPLE_COUNT_1_BIT) {
      for (const VkFormat Format :
           {VK_FORMAT_D16_UNORM, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT}) {
        keys.push_back(
          {.srcViewType = shape.viewType, .srcFormat = Format, .dstFormat = VK_FORMAT_R32_UINT});
      }
    }
  }

  return keys;
}

/// @returns Keys in which each member varies on its own
auto makeInputCopyKeys() -> dakt::vector<InputCopy::Key> {
  InputCopy::Key key;
  key.srcViewType  = VK_IMAGE_VIEW_TYPE_2D;
  key.dstViewType  = VK_IMAGE_VIEW_TYPE_2D;
  key.dstFormat    = VK_FORMAT_R8G8B8A8_UNORM;
  key.colorFormats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_UNDEFINED, VK_FORMAT_R8G8B8A8_SRGB};

  dakt::vector<InputCopy::Key> keys = {key};

  key.srcAttachment                 = 2U;
  keys.push_back(key);
  key.srcViewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  keys.push_back(key);
  key.dstViewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  keys.push_back(key);
  key.depthFormat = VK_FORMAT_D32_SFLOAT;
  keys.push_back(key);
  key.depthFormat = VK_FORMAT_D24_UNORM_S8_UINT;
  keys.push_back(key);
  key.colorFormats[1U] = VK_FORMAT_R16G16_SFLOAT;
  keys.push_back(key);
  key.colorFormats.back() = VK_FORMAT_R16_SFLOAT;
  keys.push_back(key);
  key.dstFormat = VK_FORMAT_R8G8B8A8_SRGB;
  keys.push_back(key);
  return keys;
}

/// @returns What a pipeline that draws to these aspects of an image is created with
auto expectedFor(VkFormat              format,
                 VkImageAspectFlags    aspects,
                 VkSampleCountFlagBits samples,
                 VkBool32              bitwiseStencil) -> meta::ExpectedPipeline {
  meta::ExpectedPipeline expected;
  expected.samples = samples;

  if (aspects == kColor) {
    expected.colorFormats = {format};
    return expected;
  }

  expected.depthFormat = format;
  expected.stencilFormat =
    (lookupFormatInfo(format)->aspectMask & kStencil) != 0U ? format : VK_FORMAT_UNDEFINED;
  expected.writesDepth    = (aspects & kDepth) != 0U;
  expected.writesStencil  = (aspects & kStencil) != 0U;
  expected.dynamicStencil = bitwiseStencil != VK_FALSE;
  return expected;
}

/// @brief Checks what the shaders of copies to images have in common
void checkDrawShaders(test::Checker&     checker,
                      VkPipeline         pipeline,
                      VkImageViewType    viewType,
                      VkImageAspectFlags aspects,
                      VkBool32           bitwiseStencil) {
  const auto Vs      = meta::codeOf(pipeline, VK_SHADER_STAGE_VERTEX_BIT);
  const auto Ps      = meta::codeOf(pipeline, VK_SHADER_STAGE_FRAGMENT_BIT);

  const bool bVolume = viewType == VK_IMAGE_VIEW_TYPE_3D;
  const bool bArray =
    viewType == VK_IMAGE_VIEW_TYPE_1D_ARRAY || viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY;

  checker.check(meta::hasBuiltIn(Vs, spv::BuiltInLayer) == (bVolume || bArray), "layer output");
  checker.check(meta::hasBuiltIn(Vs, spv::BuiltInInstanceIndex) == bVolume,
                "layers of 3D images are instances");
  checker.check(meta::hasBuiltIn(Ps, spv::BuiltInFragDepth) == ((aspects & kDepth) != 0U),
                "depth output");
  checker.check(meta::hasBuiltIn(Ps, spv::BuiltInFragStencilRefEXT)
                  == ((aspects & kStencil) != 0U && bitwiseStencil == VK_FALSE),
                "stencil output");
  checker.check((meta::countOps(Ps, spv::OpDemoteToHelperInvocation) != 0U)
                  == (bitwiseStencil != VK_FALSE),
                "stencil bits are written by not discarding");
}

void checkImageCopy(test::Checker& checker, SwvkMetaCopyObjects& objects, Model model) {
  constexpr uint32t kPushSize = 32U;

  for (const ImageCopy::Key& key : makeImageCopyKeys()) {
    const ImageCopy Meta = objects.getPipeline(key);

    meta::checkGraphics(
      checker,
      Meta.pipeline,
      expectedFor(key.dstFormat, key.dstAspects, key.samples, key.bitwiseStencil));
    checkDrawShaders(checker, Meta.pipeline, key.srcViewType, key.dstAspects, key.bitwiseStencil);

    const auto Ps = meta::codeOf(Meta.pipeline, VK_SHADER_STAGE_FRAGMENT_BIT);
    checker.check(meta::countOps(Ps, spv::OpImageFetch)
                    == (key.dstAspects == (kDepth | kStencil) ? 2U : 1U),
                  "one load per aspect");
    checker.check(meta::hasBuiltIn(Ps, spv::BuiltInSampleId)
                    == (key.samples != VK_SAMPLE_COUNT_1_BIT),
                  "samples are copied one by one");

    if (model == Model::kLegacy) {
      const auto Image = binding(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_SHADER_STAGE_FRAGMENT_BIT);
      meta::checkLayout(
        checker, Meta.layout, false, kPushSize, kGraphics, dakt::array{Image, Image});
    }
  }
}

void checkBufferToImage(test::Checker& checker, SwvkMetaCopyObjects& objects, Model model) {
  constexpr uint32t kPushSize = 40U;

  for (const BufferToImage::Key& key : makeBufferToImageKeys()) {
    const BufferToImage Meta = objects.getPipeline(key);

    meta::checkGraphics(
      checker,
      Meta.pipeline,
      expectedFor(key.dstFormat, key.dstAspects, key.samples, key.bitwiseStencil));
    checkDrawShaders(checker, Meta.pipeline, key.dstViewType, key.dstAspects, key.bitwiseStencil);
    checker.check(
      meta::countOps(meta::codeOf(Meta.pipeline, VK_SHADER_STAGE_FRAGMENT_BIT), spv::OpImageFetch)
        == 1U,
      "one load from the buffer");

    if (model == Model::kLegacy) {
      meta::checkLayout(checker,
                        Meta.layout,
                        false,
                        kPushSize,
                        kGraphics,
                        dakt::array{binding(VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
                                            VK_SHADER_STAGE_FRAGMENT_BIT)});
    }
  }
}

void checkImageToBuffer(test::Checker& checker, SwvkMetaCopyObjects& objects, Model model) {
  constexpr uint32t               kPushSize = 44U;
  constexpr VkShaderStageFlagBits kStage    = VK_SHADER_STAGE_COMPUTE_BIT;
  constexpr VkExtent3D            kLinear   = {.width = 64U, .height = 1U, .depth = 1U};
  constexpr VkExtent3D            kPlane    = {.width = 8U, .height = 8U, .depth = 1U};
  constexpr VkExtent3D            kVolume   = {.width = 4U, .height = 4U, .depth = 4U};

  for (const ImageToBuffer::Key& key : makeImageToBufferKeys()) {
    const ImageToBuffer Meta = objects.getPipeline(key);
    const auto          Cs   = meta::codeOf(Meta.pipeline, kStage);

    VkExtent3D          size = kPlane;

    if (key.srcViewType == VK_IMAGE_VIEW_TYPE_3D) {
      size = kVolume;
    } else if (key.srcViewType
               == VK_IMAGE_VIEW_TYPE_1D
               || key.srcViewType
               == VK_IMAGE_VIEW_TYPE_1D_ARRAY) {
      size = kLinear;
    }

    checker.check(Meta.workgroupSize == size && meta::workgroupSizeOf(Cs) == size,
                  "workgroup size of a view type");
    checker.check(meta::countOps(Cs, spv::OpImageWrite)
                    == 1U
                    && meta::countOps(Cs, spv::OpImageFetch)
                    == (key.srcFormat == VK_FORMAT_D24_UNORM_S8_UINT ? 2U : 1U),
                  "one load per aspect, and one store");

    if (model == Model::kLegacy) {
      const auto Image = binding(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kStage);
      meta::checkLayout(
        checker,
        Meta.layout,
        false,
        kPushSize,
        kStage,
        dakt::array{binding(VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, kStage), Image, Image});
    }
  }
}

/// @brief Copies out of a render pass, the only shaders that load an input attachment
void checkInputCopy(test::Checker& checker, SwvkMetaCopyObjects& objects, Model model) {
  constexpr uint32t kPushSize = 24U;

  for (const InputCopy::Key& key : makeInputCopyKeys()) {
    const InputCopy Meta = objects.getPipeline(key);

    // The pipeline has all attachments of the render pass, with holes, and writes none of them
    const auto Used =
      dakt::ranges::find_if(key.colorFormats.rbegin(),
                            key.colorFormats.rend(),
                            [](VkFormat format) -> bool { return format != VK_FORMAT_UNDEFINED; });

    meta::ExpectedPipeline expected;
    expected.colorFormats.assign(key.colorFormats.begin(), Used.base());
    expected.writesColor = false;
    expected.depthFormat = key.depthFormat;
    expected.stencilFormat =
      key.depthFormat == VK_FORMAT_D24_UNORM_S8_UINT ? key.depthFormat : VK_FORMAT_UNDEFINED;
    meta::checkGraphics(checker, Meta.pipeline, expected);

    const auto Vs    = meta::codeOf(Meta.pipeline, VK_SHADER_STAGE_VERTEX_BIT);
    const auto Ps    = meta::codeOf(Meta.pipeline, VK_SHADER_STAGE_FRAGMENT_BIT);
    const bool bSrgb = key.colorFormats[key.srcAttachment]
                       == VK_FORMAT_R8G8B8A8_SRGB
                       && key.dstFormat
                       != VK_FORMAT_R8G8B8A8_SRGB;

    checker.check(meta::hasBuiltIn(Vs, spv::BuiltInLayer)
                    == (key.srcViewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY),
                  "layer output");
    checker.check(
      meta::countOps(Ps, spv::OpImageRead) == 1U && meta::countOps(Ps, spv::OpImageWrite) == 1U,
      "one load from the attachment, and one store");
    checker.check((meta::countOps(Ps, spv::OpFunctionCall) != 0U) == bSrgb,
                  "conversion to sRGB, which storage images do not do");

    bool hasIndex = false;
    meta::forEachInstruction(Ps, [&](spv::Op op, dakt::span<const uint32t> args) -> void {
      hasIndex = hasIndex
                 || (op
                     == spv::OpDecorate
                     && args[1U]
                     == static_cast<uint32t>(spv::DecorationInputAttachmentIndex)
                     && args[2U]
                     == key.srcAttachment);
    });
    checker.check(hasIndex, "index of the attachment");

    if (model == Model::kLegacy) {
      meta::checkLayout(
        checker,
        Meta.layout,
        false,
        kPushSize,
        kGraphics,
        dakt::array{binding(VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, VK_SHADER_STAGE_FRAGMENT_BIT),
                    binding(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_SHADER_STAGE_FRAGMENT_BIT)});
    }
  }
}

void checkFormats(test::Checker& checker) {
  const auto Check = [&checker](VkFormat           dst,
                                VkImageAspectFlags dstAspect,
                                VkFormat           src,
                                VkImageAspectFlags srcAspect,
                                VkFormat           dstView,
                                VkFormat           srcView) -> void {
    const SwvkMetaCopyFormats Formats =
      SwvkMetaCopyObjects::getCopyImageFormats(dst, dstAspect, src, srcAspect);
    checker.check(Formats.dstFormat == dstView && Formats.srcFormat == srcView,
                  "view formats of a copy");
  };

  constexpr VkFormat kNone  = VK_FORMAT_UNDEFINED;
  constexpr VkFormat kD16   = VK_FORMAT_D16_UNORM;
  constexpr VkFormat kD32   = VK_FORMAT_D32_SFLOAT;
  constexpr VkFormat kD24S8 = VK_FORMAT_D24_UNORM_S8_UINT;
  constexpr VkFormat kR16   = VK_FORMAT_R16_UNORM;
  constexpr VkFormat kR32   = VK_FORMAT_R32_SFLOAT;
  constexpr VkFormat kBc1   = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
  constexpr VkFormat kBc3   = VK_FORMAT_BC3_UNORM_BLOCK;
  constexpr VkFormat kUint2 = VK_FORMAT_R32G32_UINT;
  constexpr VkFormat kUint4 = VK_FORMAT_R32G32B32A32_UINT;

  Check(kR16, kColor, kD16, kDepth, kR16, kD16);
  Check(kR32, kColor, kD32, kDepth, kR32, kD32);
  Check(kD16, kDepth, kR16, kColor, kD16, kR16);
  Check(kD32, kDepth, kR32, kColor, kD32, kR32);
  Check(kD24S8, kDepth | kStencil, kD24S8, kDepth | kStencil, kD24S8, kD24S8);
  Check(kR16, kColor, kR32, kColor, kR16, kR16);
  Check(kBc1, kColor, kBc1, kColor, kUint2, kUint2);
  Check(kBc3, kColor, kUint4, kColor, kUint4, kUint4);
  Check(kUint2, kColor, kBc1, kColor, kUint2, kUint2);
  Check(kR32, kColor, kD24S8, kDepth, kNone, kNone);
  Check(kD24S8, kDepth, kR32, kColor, kNone, kNone);
  Check(kR16, kColor, kD24S8, kStencil, kNone, kNone);
}

void run(test::Checker& checker) {
  meta::install();
  const meta::ShaderDump Dump("swvk_meta_copy_test");

  for (const Model Used : {Model::kLegacy, Model::kBuffer, Model::kHeap}) {
    const Rc<SwvkDevice> Device = meta::makeDevice(Used);
    SwvkMetaCopyObjects  objects(Device.ptr());

    checkImageCopy(checker, objects, Used);
    checkBufferToImage(checker, objects, Used);
    checkImageToBuffer(checker, objects, Used);
    checkInputCopy(checker, objects, Used);
  }

  checker.check(Dump.has("meta_vs_copy_image_2d_array_r16_unorm_msx8")
                  && Dump.has("meta_ps_copy_image_3d_d16_unorm")
                  && Dump.has("meta_ps_copy_input_attachment_2d_array_to_2d_r8g8b8a8_srgb_rt2")
                  && Dump.has("meta_ps_copy_buffer_to_image_2d_d24_unorm_s8_uint_msx4")
                  && Dump.has("meta_cs_copy_image_to_buffer_2d_d32_sfloat"),
                "names of the shaders");

  checkFormats(checker);

  meta::checkCache<SwvkMetaCopyObjects, ImageCopy::Key>(checker, makeImageCopyKeys());
  meta::checkCache<SwvkMetaCopyObjects, InputCopy::Key>(checker, makeInputCopyKeys());
  meta::checkCache<SwvkMetaCopyObjects, BufferToImage::Key>(checker, makeBufferToImageKeys());
  meta::checkCache<SwvkMetaCopyObjects, ImageToBuffer::Key>(checker, makeImageToBufferKeys());
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;
    dakt::swvk::run(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
