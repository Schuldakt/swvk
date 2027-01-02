/// @file dlaa_renderer.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Replaces the picture of the scene with the one that DLAA makes of it
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <array>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include <d3d9/dlaa_pass.hxx>
#include <d3d9/dlaa_renderer.hxx>
#include <d3d9/options.hxx>
#include <d3d9/shaders/dlaa_compose_comp.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/ngx.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <swtor-vk/options.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Push constants of dlaa_compose.comp
struct ComposeArgs {
    VkExtent2D extent    = {};
    /// The motion vectors instead of the picture
    VkBool32 showsMotion = VK_FALSE;
};

auto isSameExtent(const SwvkImage& image, VkExtent2D extent) noexcept -> bool {
  return image.info().extent.width == extent.width && image.info().extent.height == extent.height;
}

} // namespace

DlaaRenderer::DlaaRenderer(const Rc<SwvkDevice>&        device,
                           const D3D9Options&           options,
                           dakt::unique_ptr<SwvkNgxApi> api)
    : m_device(device)
    , m_ngx(options.dlaaEvaluate ? makeRc<SwvkNgx>(device, dakt::move(api)) : nullptr)
    , m_compose(device, shaders::kD3d9DlaaComposeComp, 2U, sizeof(ComposeArgs))
    , m_shows_motion(options.dlaaDebug == D3D9DlaaDebug::kMotion) {
}

auto DlaaRenderer::start() -> bool {
  if (m_ngx == nullptr) {
    Logger::warn("DLAA: d3d9.dlaaEvaluate is off, so there is no anti-aliasing at all");
    return true;
  }

  return m_ngx->init().has_value();
}

auto DlaaRenderer::createImage(SwvkContext&      context,
                               VkFormat          format,
                               VkImageUsageFlags attachmentUsage,
                               const char*       name) const -> Rc<SwvkImage> {
  SwvkImageCreateInfo info;
  info.format      = format;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = {.width = m_extent.width, .height = m_extent.height, .depth = 1U};
  info.numLayers   = 1U;
  info.mipLevels   = 1U;
  info.usage       = VK_IMAGE_USAGE_SAMPLED_BIT
                     | VK_IMAGE_USAGE_STORAGE_BIT
                     | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                     | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                     | attachmentUsage;
  info.stages      = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
  info.access      = VK_ACCESS_SHADER_READ_BIT
                     | VK_ACCESS_SHADER_WRITE_BIT
                     | VK_ACCESS_TRANSFER_READ_BIT
                     | VK_ACCESS_TRANSFER_WRITE_BIT;
  info.layout      = VK_IMAGE_LAYOUT_GENERAL;

  if (attachmentUsage != 0U) {
    info.stages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    info.access |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  }

  info.debugName      = name;

  Rc<SwvkImage> image = m_device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  context.initImage(image, VK_IMAGE_LAYOUT_UNDEFINED);
  return image;
}

auto DlaaRenderer::createImages(SwvkContext& context, VkExtent2D extent) -> bool {
  if (m_motion != nullptr && m_extent.width == extent.width && m_extent.height == extent.height) {
    return true;
  }

  // The command lists that use the old ones keep them
  m_extent = extent;
  m_motion = nullptr;
  m_output = nullptr;

  try {
    if (m_ngx != nullptr) {
      m_output = createImage(context, VK_FORMAT_R8G8B8A8_UNORM, 0U, "DLAA output");
    }

    // The pipelines for objects, too, so that no frame waits for them
    context.prepareObjectMotion();

    m_motion = createImage(
      context, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, "DLAA motion vectors");
    return true;
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
    return false;
  }
}

auto DlaaRenderer::createFeature(SwvkContext& context, VkExtent2D extent, SwvkNgxPreset preset)
  -> dakt::optional<SwvkNgxPreset> {
  constexpr SwvkNgxPreset kFallback = SwvkNgxPreset::kK;

  const auto              Result = m_ngx->setFeature(context, {.extent = extent, .preset = preset});

  if (Result) {
    return preset;
  }

  // These have nothing to do with the model
  if (preset
      == kFallback
      || Result.error()
      == SwvkNgxError::kInvalidSize
      || Result.error()
      == SwvkNgxError::kDeviceLost
      || !m_ngx->setFeature(context, {.extent = extent, .preset = kFallback})) {
    return dakt::nullopt;
  }

  Logger::warn(dakt::format("DLAA: Preset {} does not work, using {} in its place",
                            presetName(preset),
                            presetName(kFallback)));
  return kFallback;
}

auto DlaaRenderer::configure(SwvkContext& context, VkExtent2D extent, SwvkNgxPreset preset)
  -> dakt::optional<SwvkNgxPreset> {
  m_has_failed = false;

  const dakt::optional<SwvkNgxPreset> Result =
    m_ngx != nullptr ? createFeature(context, extent, preset) : dakt::optional(preset);

  if (!Result || !m_compose.prepare() || !createImages(context, extent)) {
    // Its memory is of no use until the next attempt
    release(context);
    return dakt::nullopt;
  }

  return Result;
}

void DlaaRenderer::release(SwvkContext& context) {
  if (m_ngx != nullptr) {
    m_ngx->releaseFeature(context);
  }

  // The command lists that use them keep them
  m_motion = nullptr;
  m_output = nullptr;
}

auto DlaaRenderer::evaluate(SwvkContext&          context,
                            const Rc<SwvkImage>&  color,
                            const Rc<SwvkImage>&  depth,
                            const DlaaRenderArgs& args) -> bool {
  if (m_ngx == nullptr || m_has_failed) {
    return false;
  }

  const auto Result = m_ngx->evaluate(context,
                                      {
                                       .color         = color,
                                       .depth         = depth,
                                       .motionVectors = m_motion,
                                       .output        = m_output,
                                       .jitterX       = args.jitter.x,
                                       .jitterY       = args.jitter.y,
                                       .reset         = args.reset,
                                      });

  m_has_failed      = !Result;
  return Result.has_value();
}

void DlaaRenderer::draw(SwvkContext&          context,
                        const Rc<SwvkImage>&  color,
                        const Rc<SwvkImage>&  depth,
                        const DlaaRenderArgs& args) {
  if (m_motion == nullptr || !isSameExtent(*color, m_extent) || !isSameExtent(*depth, m_extent)) {
    return;
  }

  // Both get their new usage before there are views of them
  if (!prepareDlaaImage(context, color, VK_IMAGE_USAGE_SAMPLED_BIT)
      || !prepareDlaaImage(context, depth, VK_IMAGE_USAGE_SAMPLED_BIT)) {
    return;
  }

  const auto Dump = [&](const Rc<SwvkImage>& image, const char* name) -> void {
    if (!args.dumpPath.empty()) [[unlikely]] {
      context.dumpImage(createDlaaImageView(*image, VK_IMAGE_USAGE_SAMPLED_BIT),
                        args.dumpPath + name);
    }
  };

  Dump(color, "color.img");
  Dump(depth, "depth.img");

  context.computeMotionVectors(createDlaaImageView(*m_motion, VK_IMAGE_USAGE_STORAGE_BIT),
                               createDlaaImageView(*depth, VK_IMAGE_USAGE_SAMPLED_BIT),
                               args.motion);
  context.drawObjectMotion(createDlaaImageView(*m_motion, VK_IMAGE_USAGE_STORAGE_BIT),
                           createDlaaImageView(*depth, VK_IMAGE_USAGE_SAMPLED_BIT),
                           args.objects);
  Dump(m_motion, "motion.img");

  const bool bEvaluated = evaluate(context, color, depth, args);

  if (m_shows_motion || bEvaluated) {
    const ComposeArgs Args = {
     .extent      = m_extent,
     .showsMotion = m_shows_motion ? VK_TRUE : VK_FALSE,
    };

    m_compose.run(context,
                  color,
                  dakt::array{color, m_shows_motion ? m_motion : m_output},
                  dakt::as_bytes(dakt::span(&Args, 1U)));
  }

  Dump(color, "output.img");
}

void DlaaRenderer::stop() {
  m_motion = nullptr;
  m_output = nullptr;
  m_ngx    = nullptr;
}

DAKTLIB_END_NAMESPACE_SWVK
