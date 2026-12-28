/// @file context_samples.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Writes and reads every sample of the images that a context works with
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_CONTEXT_SAMPLES_HXX
#define SWVK_TESTS_SUPPORT_CONTEXT_SAMPLES_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <exception>
#include <iostream>
#include <limits>
#include <map>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_recording.hxx> // IWYU pragma: export
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader_builtin.hxx>
#include <swtor-vk/util.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test::samples {

using context::Recording;
using context::Sequence;

/// The value of a sample. Depth and stencil only have the first component.
using Color                                       = dakt::array<float, 4U>;

inline constexpr VkImageAspectFlags kColorAspect  = VK_IMAGE_ASPECT_COLOR_BIT;
inline constexpr VkImageAspectFlags kDepthAspect  = VK_IMAGE_ASPECT_DEPTH_BIT;
inline constexpr VkImageAspectFlags kStencil      = VK_IMAGE_ASPECT_STENCIL_BIT;
inline constexpr VkImageAspectFlags kDepthStencil = kDepthAspect | kStencil;

inline constexpr dakt::array        kAspects      = {
 VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT};

inline constexpr VkFormat kRgba            = VK_FORMAT_R8G8B8A8_UNORM;
inline constexpr VkFormat kD24S8           = VK_FORMAT_D24_UNORM_S8_UINT;

inline constexpr uint32t  kCodeMask        = 0xFFU;
inline constexpr float    kMaxCode         = 255.0F;

/// Size of images, unless a test says otherwise
inline constexpr VkExtent3D kDefaultExtent = {.width = 32U, .height = 16U, .depth = 1U};

/// @brief What an image may differ in
struct ImageDesc {
    VkFormat              format  = VK_FORMAT_R8G8B8A8_UNORM;
    VkExtent3D            extent  = kDefaultExtent;
    uint32t               layers  = 1U;
    uint32t               mips    = 1U;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkImageType           type    = VK_IMAGE_TYPE_2D;
    /// In addition to being sampled. 0 stands for an attachment.
    VkImageUsageFlags usage       = 0U;
    /// The regular layout. Undefined stands for that of an attachment.
    VkImageLayout layout          = VK_IMAGE_LAYOUT_UNDEFINED;
};

[[nodiscard]] inline auto isDepthFormat(VkFormat format) noexcept -> bool {
  return (lookupFormatInfo(format)->aspectMask & kDepthStencil) != 0U;
}

[[nodiscard]] inline auto attachmentUsage(VkFormat format) noexcept -> VkImageUsageFlagBits {
  return isDepthFormat(format) ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                               : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
}

[[nodiscard]] inline auto attachmentLayout(VkFormat format) noexcept -> VkImageLayout {
  return isDepthFormat(format) ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                               : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
}

/// @brief Creates an image that says exactly what is done with it
///
/// Synchronization validation then finds everything that the context does not announce.
/// @param device The device
/// @param desc What the image differs in
/// @param viewFormats Formats of all views, if there are several
[[nodiscard]] inline auto
createImage(SwvkDevice& device, const ImageDesc& desc, dakt::span<const VkFormat> viewFormats = {})
  -> Rc<SwvkImage> {
  constexpr VkImageUsageFlags kAttachment =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

  const bool          bDepth = isDepthFormat(desc.format);

  SwvkImageCreateInfo info;
  info.type        = desc.type;
  info.format      = desc.format;
  info.flags       = desc.type == VK_IMAGE_TYPE_3D ? VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT
                                                   : VkImageCreateFlags{0U};
  info.sampleCount = desc.samples;
  info.extent      = desc.extent;
  info.numLayers   = desc.layers;
  info.mipLevels   = desc.mips;
  info.usage =
    VK_IMAGE_USAGE_SAMPLED_BIT | (desc.usage != 0U ? desc.usage : attachmentUsage(desc.format));
  info.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  info.access = VK_ACCESS_SHADER_READ_BIT;

  if ((info.usage & kAttachment) != 0U) {
    info.stages |= bDepth ? VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                              | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                          : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    info.access |=
      bDepth
        ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
        : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  }

  if ((info.usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0U) {
    info.access |= VK_ACCESS_SHADER_WRITE_BIT;
  }

  if ((info.usage & (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) != 0U) {
    info.stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
    info.access |= VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
  }

  if (!viewFormats.empty()) {
    info.flags       |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    info.viewFormats  = viewFormats;
  }

  info.layout =
    desc.layout != VK_IMAGE_LAYOUT_UNDEFINED ? desc.layout : attachmentLayout(desc.format);
  info.debugName = "Test image";
  return device.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

/// @returns Number of layers of an image, or slices of a mip level of a 3D image
[[nodiscard]] inline auto layersOf(const SwvkImage& image, uint32t mip) noexcept -> uint32t {
  return image.info().type == VK_IMAGE_TYPE_3D ? image.mipLevelExtent(mip).depth
                                               : image.info().numLayers;
}

/// @returns A view of all layers and aspects of a mip level for rendering
[[nodiscard]] inline auto createTarget(SwvkImage& image, uint32t mip) -> Rc<SwvkImageView> {
  SwvkImageViewKey key;
  key.viewType   = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  key.format     = image.info().format;
  key.usage      = attachmentUsage(key.format);
  key.layout     = attachmentLayout(key.format);
  key.aspects    = image.formatInfo()->aspectMask;
  key.mipIndex   = static_cast<uint8t>(mip);
  key.mipCount   = 1U;
  key.layerCount = static_cast<uint16t>(layersOf(image, mip));
  return image.createView(key);
}

/// @brief Where a sample is
struct Position {
    uint32t x      = 0U;
    uint32t y      = 0U;
    uint32t layer  = 0U;
    uint32t sample = 0U;
    uint32t mip    = 0U;
};

/// @returns The stencil value that @ref SampleIo::fill writes. Depth is this divided by 255.
[[nodiscard]] constexpr auto codeAt(const Position& at) noexcept -> uint32t {
  constexpr uint32t kStepX      = 13U;
  constexpr uint32t kStepY      = 29U;
  constexpr uint32t kStepLayer  = 71U;
  constexpr uint32t kStepSample = 53U;
  constexpr uint32t kStepMip    = 101U;

  return ((at.x * kStepX)
          + (at.y * kStepY)
          + (at.layer * kStepLayer)
          + (at.sample * kStepSample)
          + (at.mip * kStepMip))
         & kCodeMask;
}

/// @returns The value of one aspect that @ref SampleIo::fill writes
[[nodiscard]] constexpr auto patternAt(VkImageAspectFlags aspect, const Position& at) noexcept
  -> Color {
  const auto Code = static_cast<float>(codeAt(at));

  if (aspect == kStencil) {
    return {Code, 0.0F, 0.0F, 0.0F};
  }

  const float fScaled = Code / kMaxCode;
  return aspect == kDepthAspect ? Color{fScaled, 0.0F, 0.0F, 0.0F}
                                : Color{fScaled, 1.0F - fScaled, fScaled, 1.0F};
}

/// @brief Every sample of an image
///
/// Holds what is expected, or what was read. A value that is not a number can be anything.
class Contents {

  public:
    explicit Contents(const SwvkImage& image)
        : m_aspects(image.formatInfo()->aspectMask)
        , m_mips(image.info().mipLevels)
        , m_samples(static_cast<uint32t>(image.info().sampleCount)) {
      for (const VkImageAspectFlagBits Aspect : kAspects) {
        for (uint32t mip = 0U; mip < image.info().mipLevels; mip++) {
          VkExtent3D extent = image.mipLevelExtent(mip);
          extent.depth      = layersOf(image, mip);

          const usize Count =
            (m_aspects & Aspect) != 0U ? usize{util::flattenImageExtent(extent)} * m_samples : 0U;
          m_levels.push_back({.extent = extent, .values = dakt::vector<Color>(Count, kAnything)});
        }
      }
    }

    [[nodiscard]] auto aspects() const noexcept -> VkImageAspectFlags { return m_aspects; }

    [[nodiscard]] auto mips() const noexcept -> uint32t { return m_mips; }

    [[nodiscard]] auto samples() const noexcept -> uint32t { return m_samples; }

    /// @returns Size of a mip level, with the number of layers as its depth
    [[nodiscard]] auto extent(uint32t mip) const noexcept -> VkExtent3D {
      return m_levels[mip].extent;
    }

    [[nodiscard]] auto at(VkImageAspectFlags aspect, const Position& at) noexcept -> Color& {
      Level& level = levelOf(aspect, at.mip);
      return level.values[indexOf(level, at)];
    }

    [[nodiscard]] auto at(VkImageAspectFlags aspect, const Position& at) const noexcept
      -> const Color& {
      const Level& level = m_levels[levelIndex(aspect, at.mip)];
      return level.values[indexOf(level, at)];
    }

    [[nodiscard]] auto values(VkImageAspectFlags aspect, uint32t mip) noexcept
      -> dakt::span<Color> {
      return levelOf(aspect, mip).values;
    }

    /// @brief Calls a function for every sample
    /// @param fn Called with the aspect, the position and the value, which it may change
    template <typename Fn> void forEach(const Fn& fn) {
      for (const VkImageAspectFlagBits Aspect : kAspects) {
        if ((m_aspects & Aspect) != 0U) {
          for (uint32t mip = 0U; mip < m_mips; mip++) {
            Level& level = levelOf(Aspect, mip);

            for (usize i = 0U; i < level.values.size(); i++) {
              fn(Aspect, positionOf(level, mip, i), level.values[i]);
            }
          }
        }
      }
    }

    /// The value of samples that nothing is known about
    static constexpr Color kAnything = {dakt::numeric_limits<float>::quiet_NaN(), 0.0F, 0.0F, 0.0F};

  private:
    struct Level {
        VkExtent3D          extent = {};
        dakt::vector<Color> values;
    };

    VkImageAspectFlags m_aspects = 0U;
    uint32t            m_mips    = 0U;
    uint32t            m_samples = 1U;
    /// All mip levels of color, then of depth, then of stencil
    dakt::vector<Level> m_levels;

    [[nodiscard]] auto  levelIndex(VkImageAspectFlags aspect, uint32t mip) const noexcept -> usize {
      const auto Plane = static_cast<usize>(dakt::countr_zero(aspect));
      return (Plane * m_mips) + mip;
    }

    [[nodiscard]] auto levelOf(VkImageAspectFlags aspect, uint32t mip) noexcept -> Level& {
      return m_levels[levelIndex(aspect, mip)];
    }

    [[nodiscard]] auto indexOf(const Level& level, const Position& at) const noexcept -> usize {
      const usize Row = (usize{at.layer} * level.extent.height) + at.y;
      return (((Row * level.extent.width) + at.x) * m_samples) + at.sample;
    }

    [[nodiscard]] auto positionOf(const Level& level, uint32t mip, usize index) const noexcept
      -> Position {
      const auto Texel = static_cast<uint32t>(index / m_samples);
      const auto Row   = Texel / level.extent.width;

      return {.x      = Texel % level.extent.width,
              .y      = Row % level.extent.height,
              .layer  = Row / level.extent.height,
              .sample = static_cast<uint32t>(index % m_samples),
              .mip    = mip};
    }
};

/// @returns The number of components that a format has
[[nodiscard]] inline auto channelsOf(VkFormat format, VkImageAspectFlags aspect) noexcept
  -> uint32t {
  return aspect == kColorAspect ? static_cast<uint32t>(dakt::popcount(
                                    static_cast<uint32t>(lookupFormatInfo(format)->componentMask)))
                                : 1U;
}

/// @brief Fills and reads images in the command list of a context
///
/// Barriers before the commands of this class come only from the context, for what the image was
/// created with.
class SampleIo {

  public:
    /// @brief Contents that can be read once the command list is done
    class Pending {
        friend SampleIo;

      public:
        /// @returns What the image had
        [[nodiscard]] auto get() const -> Contents {
          Contents contents = m_contents;

          for (const Part& part : m_parts) {
            const auto Values = contents.values(part.aspect, part.mip);

            if (part.isUint) {
              dakt::vector<dakt::array<uint32t, 4U>> words(Values.size());
              dakt::memcpy(words.data(), part.buffer->mapPtr(0U), Values.size_bytes());

              for (usize i = 0U; i < words.size(); i++) {
                dakt::ranges::transform(words[i], Values[i].begin(), [](uint32t word) -> float {
                  return static_cast<float>(word);
                });
              }
            } else {
              dakt::memcpy(Values.data(), part.buffer->mapPtr(0U), Values.size_bytes());
            }
          }

          return contents;
        }

      private:
        struct Part {
            VkImageAspectFlags aspect = 0U;
            uint32t            mip    = 0U;
            Rc<SwvkBuffer>     buffer;
            bool               isUint = false;
        };

        explicit Pending(const SwvkImage& image)
            : m_contents(image) {}

        Contents           m_contents;
        dakt::vector<Part> m_parts;
    };

    explicit SampleIo(const Rc<SwvkDevice>& device)
        : m_device(device) {}

    ~SampleIo() {
      const auto& vkd = m_device->vkd();

      try {
        m_device->waitForIdle();
      } catch (...) {
        dakt::terminate();
      }

      for (const auto& [key, pipeline] : m_pipelines) {
        vkd->vkDestroyPipeline(vkd->device(), pipeline, nullptr);
      }
    }

    SampleIo(const SampleIo&)                    = delete;
    SampleIo(SampleIo&&)                         = delete;
    auto operator=(const SampleIo&) -> SampleIo& = delete;
    auto operator=(SampleIo&&) -> SampleIo&      = delete;

    /// @brief Gives every sample of an image its own value
    /// @returns The new contents
    auto fill(SwvkContext& context, const Rc<SwvkImage>& image) -> Contents {
      const VkFormat            Format  = image->info().format;
      const SwvkPipelineLayout* pLayout = m_device->createBuiltInPipelineLayout(
        {}, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(FillArgs), {});

      context.transformImage(image,
                             image->getAvailableSubresources(),
                             VK_IMAGE_LAYOUT_UNDEFINED,
                             image->pickLayout(attachmentLayout(Format)));

      const Rc<SwvkCommandList> List = context.beginExternalRendering();
      List->track(image, SwvkAccess::kWrite);

      for (uint32t mip = 0U; mip < image->info().mipLevels; mip++) {
        fillLevel(*List, pLayout, *image, mip);
      }

      const bool bDepth = isDepthFormat(Format);
      context.emitGraphicsBarrier(bDepth ? VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                                             | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                                         : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                  bDepth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                                         : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                  image->info().stages,
                                  image->info().access);

      Contents contents(*image);
      contents.forEach([](VkImageAspectFlags aspect, const Position& at, Color& value) -> void {
        value = patternAt(aspect, at);
      });
      return contents;
    }

    /// @brief Fills an image again
    /// @param context The context
    /// @param image The image
    /// @param contents Replaced with the new contents
    void refill(SwvkContext& context, const Rc<SwvkImage>& image, Contents& contents) {
      contents = fill(context, image);
    }

    /// @brief Reads every sample of an image with a compute shader
    [[nodiscard]] auto read(SwvkContext& context, const Rc<SwvkImage>& image) -> Pending {
      const VkImageLayout Layout = image->pickLayout(
        isDepthFormat(image->info().format) ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                            : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

      // Executes deferred clears and returns to the regular layout first
      context.transformImage(
        image, image->getAvailableSubresources(), image->info().layout, Layout);

      // The barriers of the context only include what the image was created for
      if ((image->info().stages & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) == 0U) {
        context.emitGraphicsBarrier(image->info().stages,
                                    image->info().access,
                                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                    VK_ACCESS_SHADER_READ_BIT);
      }

      const Rc<SwvkCommandList> List = context.beginExternalRendering();
      List->track(image, SwvkAccess::kRead);

      Pending result(*image);

      for (const VkImageAspectFlagBits Aspect : kAspects) {
        if ((image->formatInfo()->aspectMask & Aspect) != 0U) {
          for (uint32t mip = 0U; mip < image->info().mipLevels; mip++) {
            readLevel(*List, *image, Aspect, mip, result);
          }
        }
      }

      context.emitGraphicsBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                  VK_ACCESS_SHADER_WRITE_BIT,
                                  image->info().stages | VK_PIPELINE_STAGE_HOST_BIT,
                                  image->info().access | VK_ACCESS_HOST_READ_BIT);
      return result;
    }

  private:
    struct FillArgs {
        uint32t layer      = 0U;
        /// Value of the first sample of the first texel
        uint32t base       = 0U;
        uint32t stencilBit = 0U;
    };

    struct ReadArgs {
        VkExtent3D extent = {};
    };

    /// Whether it writes, the format, the aspect, the number of samples, and the view type
    using Key                            = dakt::tuple<bool, VkFormat, uint32t, uint32t, uint32t>;

    using Shader                         = SwvkBuiltInShader;

    static constexpr auto      kExec     = SwvkCmdBuffer::kExecBuffer;

    static constexpr auto      kBindings = dakt::to_array<SwvkDescriptorSetLayoutBinding>({
     {       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT},
     {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1U, VK_SHADER_STAGE_COMPUTE_BIT},
    });

    Rc<SwvkDevice>             m_device;
    dakt::map<Key, VkPipeline> m_pipelines;

    template <typename T> [[nodiscard]] static auto bytesOf(const T& value) {
      return dakt::as_bytes(dakt::span(&value, 1U));
    }

    [[nodiscard]] static auto makeWrite(VkDescriptorType type, const SwvkDescriptor* descriptor)
      -> SwvkDescriptorWrite {
      SwvkDescriptorWrite write;
      write.descriptorType = type;
      write.descriptor     = descriptor;
      return write;
    }

    [[nodiscard]] static auto sampledType(const SwvkImage& image, VkImageAspectFlagBits aspect)
      -> dxbc_spv::ir::ScalarType {
      return Shader::determineSampledType(image.info().format, aspect);
    }

    void fillLevel(SwvkCommandList&          list,
                   const SwvkPipelineLayout* layout,
                   SwvkImage&                image,
                   uint32t                   mip) {
      constexpr uint32t        kStencilEnd = kCodeMask + 1U;

      const Rc<SwvkImageView>  Target      = createTarget(image, mip);
      const VkExtent3D         Extent      = image.mipLevelExtent(mip);
      const VkImageAspectFlags Aspects     = image.formatInfo()->aspectMask;

      auto                     attachment =
        vk::makeStruct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
      attachment.imageView   = Target->handle();
      attachment.imageLayout = Target->getLayout();
      attachment.loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR;
      attachment.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;

      auto info              = vk::makeStruct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
      info.renderArea.extent = {.width = Extent.width, .height = Extent.height};
      info.layerCount        = Target->info().layerCount;

      if ((Aspects & kColorAspect) != 0U) {
        info.colorAttachmentCount = 1U;
        info.pColorAttachments    = &attachment;
      }

      if ((Aspects & kDepthAspect) != 0U) {
        info.pDepthAttachment = &attachment;
      }

      if ((Aspects & kStencil) != 0U) {
        info.pStencilAttachment = &attachment;
      }

      const VkViewport Viewport = {.x        = 0.0F,
                                   .y        = 0.0F,
                                   .width    = static_cast<float>(Extent.width),
                                   .height   = static_cast<float>(Extent.height),
                                   .minDepth = 0.0F,
                                   .maxDepth = 1.0F};

      list.cmdBeginRendering(kExec, info);
      list.cmdSetViewport(dakt::span(&Viewport, 1U));
      list.cmdSetScissor(dakt::span(&info.renderArea, 1U));

      for (const VkImageAspectFlagBits Aspect : kAspects) {
        if ((Aspects & Aspect) == 0U) {
          continue;
        }

        list.cmdBindPipeline(
          kExec, VK_PIPELINE_BIND_POINT_GRAPHICS, getFill(layout, image.info(), Aspect));

        for (uint32t layer = 0U; layer < info.layerCount; layer++) {
          // Shaders cannot export stencil everywhere, so it is written one bit at a time
          for (uint32t bit = 1U; bit < (Aspect == kStencil ? kStencilEnd : 2U); bit <<= 1U) {
            const FillArgs Args = {
             .layer = layer, .base = codeAt({.layer = layer, .mip = mip}), .stencilBit = bit};
            list.bindResources(kExec, layout, {}, bytesOf(Args));

            if (Aspect == kStencil) {
              list.cmdSetStencilWriteMask(VK_STENCIL_FACE_FRONT_AND_BACK, bit);
            }

            list.cmdDraw(3U, 1U, 0U, 0U);
          }
        }
      }

      list.cmdEndRendering(kExec);
    }

    void readLevel(SwvkCommandList&      list,
                   SwvkImage&            image,
                   VkImageAspectFlagBits aspect,
                   uint32t               mip,
                   Pending&              result) {
      const bool       bVolume = image.info().type == VK_IMAGE_TYPE_3D;
      const bool       bUint   = sampledType(image, aspect) != dxbc_spv::ir::ScalarType::kF32;

      SwvkImageViewKey key;
      key.viewType   = bVolume ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
      key.usage      = VK_IMAGE_USAGE_SAMPLED_BIT;
      key.format     = image.info().format;
      key.layout     = isDepthFormat(key.format) ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                 : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      key.aspects    = aspect;
      key.mipIndex   = static_cast<uint8t>(mip);
      key.mipCount   = 1U;
      key.layerCount = static_cast<uint16t>(image.info().numLayers);

      const Rc<SwvkImageView> View   = image.createView(key);
      const VkExtent3D        Extent = result.m_contents.extent(mip);
      const VkDeviceSize      Size   = result.m_contents.values(aspect, mip).size_bytes();

      SwvkBufferCreateInfo    info;
      info.size   = Size;
      info.usage  = VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
      info.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT;
      info.access = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;

      const Rc<SwvkBuffer> Buffer = m_device->createBuffer(info,
                                                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                             | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                             | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
      const Rc<SwvkBufferView> Texels =
        Buffer->createView({.format = texelFormat(bUint),
                            .usage  = VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT,
                            .offset = 0U,
                            .size   = Size});

      list.track(Buffer, SwvkAccess::kWrite);

      const SwvkPipelineLayout* pLayout = m_device->createBuiltInPipelineLayout(
        {}, VK_SHADER_STAGE_COMPUTE_BIT, sizeof(ReadArgs), kBindings);
      const ReadArgs    Args   = {.extent = Extent};
      const dakt::array Writes = {
       makeWrite(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, View->getDescriptor()),
       makeWrite(VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, Texels->getDescriptor(false)),
      };

      list.cmdBindPipeline(
        kExec, VK_PIPELINE_BIND_POINT_COMPUTE, getRead(pLayout, image, aspect, key.viewType));
      list.bindResources(kExec, pLayout, Writes, bytesOf(Args));
      list.cmdDispatch(kExec, Extent.width, Extent.height, Extent.depth);

      result.m_parts.push_back({.aspect = VkImageAspectFlags{static_cast<uint32t>(aspect)},
                                .mip    = mip,
                                .buffer = Buffer,
                                .isUint = bUint});
    }

    [[nodiscard]] static constexpr auto texelFormat(bool isUint) noexcept -> VkFormat {
      return isUint ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT;
    }

    [[nodiscard]] auto getFill(const SwvkPipelineLayout*  layout,
                               const SwvkImageCreateInfo& image,
                               VkImageAspectFlagBits      aspect) -> VkPipeline {
      const Key Id(true, image.format, aspect, image.sampleCount, 0U);

      if (const auto Entry = m_pipelines.find(Id); Entry != m_pipelines.end()) {
        return Entry->second;
      }

      return m_pipelines.try_emplace(Id, createFill(layout, image, aspect)).first->second;
    }

    [[nodiscard]] auto getRead(const SwvkPipelineLayout* layout,
                               const SwvkImage&          image,
                               VkImageAspectFlagBits     aspect,
                               VkImageViewType           viewType) -> VkPipeline {
      const Key Id(false, image.info().format, aspect, image.info().sampleCount, viewType);

      if (const auto Entry = m_pipelines.find(Id); Entry != m_pipelines.end()) {
        return Entry->second;
      }

      return m_pipelines.try_emplace(Id, createRead(layout, image, aspect, viewType)).first->second;
    }

    /// @returns Code of the pixel shader that writes one aspect of the pattern
    [[nodiscard]] static auto createFillPs(const SwvkPipelineLayout*  layout,
                                           const SwvkImageCreateInfo& image,
                                           VkImageAspectFlagBits aspect) -> dakt::vector<uint32t> {
      namespace ir = dxbc_spv::ir;

      const ir::Type          Uint(ir::ScalarType::kU32);
      const ir::Type          Float(ir::ScalarType::kF32);
      constexpr ir::BasicType kScalar(ir::ScalarType::kU32);

      ir::Builder             builder;
      Shader                  ps(layout, "fill_ps");
      const auto              Pixel = ps.buildPixelShader(builder);
      const ir::SsaDef        Bit =
        Shader::declarePushData(builder, kScalar, offsetof(FillArgs, stencilBit), "bit");
      const ir::SsaDef Coords = Shader::declareBuiltInInput(
        builder, ir::BasicType(ir::ScalarType::kF32, 4U), ir::BuiltIn::kPosition);

      ir::SsaDef code = Shader::declarePushData(builder, kScalar, offsetof(FillArgs, base), "base");
      const auto Add  = [&](ir::SsaDef value, uint32t factor) -> void {
        const ir::SsaDef Product =
          builder.add(ir::Op::makeIMul(Uint, value, builder.makeConstant(factor)));
        code = builder.add(ir::Op::makeIAdd(Uint, code, Product));
      };

      for (uint32t i = 0U; i < 2U; i++) {
        const ir::SsaDef Coord = Shader::emitExtractVector(builder, Coords, i, 1U);
        Add(builder.add(ir::Op::makeConvertFtoI(Uint, Coord)),
            codeAt({.x = i == 0U ? 1U : 0U, .y = i}));
      }

      if (image.sampleCount != VK_SAMPLE_COUNT_1_BIT) {
        Add(Pixel.sampleId, codeAt({.sample = 1U}));
      }

      code = builder.add(ir::Op::makeIAnd(Uint, code, builder.makeConstant(kCodeMask)));

      const ir::SsaDef Scaled = builder.add(ir::Op::makeFDiv(
        Float, builder.add(ir::Op::makeConvertItoF(Float, code)), builder.makeConstant(kMaxCode)));

      if (aspect == VK_IMAGE_ASPECT_STENCIL_BIT) {
        const ir::SsaDef Masked = builder.add(ir::Op::makeIAnd(Uint, code, Bit));
        const ir::SsaDef Cond   = builder.add(
          ir::Op::makeIEq(ir::Type(ir::ScalarType::kBool), Masked, builder.makeConstant(0U)));
        const ir::SsaDef Merge = Shader::emitConditionalBlock(builder, Cond);
        builder.add(ir::Op::makeDemote());
        builder.setCursor(Merge);
      } else if (aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
        Shader::exportBuiltIn(builder, ir::BuiltIn::kDepth, Scaled);
      } else {
        const ir::SsaDef One     = builder.makeConstant(1.0F);
        const ir::SsaDef Inverse = builder.add(ir::Op::makeFSub(Float, One, Scaled));
        Shader::exportOutput(builder,
                             0U,
                             builder.add(ir::Op::makeCompositeConstruct(
                               ir::Type(ir::ScalarType::kF32, 4U), Scaled, Inverse, Scaled, One)),
                             "color");
      }

      return ps.buildShader(builder);
    }

    [[nodiscard]] auto createFill(const SwvkPipelineLayout*  layout,
                                  const SwvkImageCreateInfo& image,
                                  VkImageAspectFlagBits      aspect) const -> VkPipeline {
      namespace ir                         = dxbc_spv::ir;

      constexpr dakt::array kDynamicStates = {VK_DYNAMIC_STATE_STENCIL_WRITE_MASK};

      ir::Builder           vsBuilder;
      Shader                vs(layout, "fill_vs");
      vs.buildFullscreenVertexShader(vsBuilder);
      Shader::exportBuiltIn(
        vsBuilder,
        ir::BuiltIn::kLayerIndex,
        Shader::declarePushData(
          vsBuilder, ir::BasicType(ir::ScalarType::kU32), offsetof(FillArgs, layer), "layer"));

      const bool bStencil = aspect == VK_IMAGE_ASPECT_STENCIL_BIT;

      auto       dsState  = vk::makeStruct<VkPipelineDepthStencilStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
      dsState.depthTestEnable               = bStencil ? VK_FALSE : VK_TRUE;
      dsState.depthWriteEnable              = bStencil ? VK_FALSE : VK_TRUE;
      dsState.depthCompareOp                = VK_COMPARE_OP_ALWAYS;
      dsState.stencilTestEnable             = bStencil ? VK_TRUE : VK_FALSE;
      dsState.front                         = {.failOp      = VK_STENCIL_OP_REPLACE,
                                               .passOp      = VK_STENCIL_OP_REPLACE,
                                               .depthFailOp = VK_STENCIL_OP_REPLACE,
                                               .compareOp   = VK_COMPARE_OP_ALWAYS,
                                               .compareMask = 0U,
                                               .writeMask   = 0U,
                                               .reference   = kCodeMask};
      dsState.back                          = dsState.front;

      const dakt::vector<uint32t>    VsCode = vs.buildShader(vsBuilder);
      const dakt::vector<uint32t>    PsCode = createFillPs(layout, image, aspect);

      util::SwvkBuiltInGraphicsState state;
      state.vs          = util::SwvkBuiltInShaderStage(VsCode);
      state.fs          = util::SwvkBuiltInShaderStage(PsCode);
      state.sampleCount = image.sampleCount;

      if (isDepthFormat(image.format)) {
        state.depthFormat = image.format;
        state.dsState     = &dsState;
      } else {
        state.colorFormats[0U] = image.format;
      }

      if (bStencil) {
        state.dynamicStates = kDynamicStates;
      }

      return m_device->createBuiltInGraphicsPipeline(layout, state);
    }

    [[nodiscard]] auto createRead(const SwvkPipelineLayout* layout,
                                  const SwvkImage&          image,
                                  VkImageAspectFlagBits     aspect,
                                  VkImageViewType           viewType) const -> VkPipeline {
      namespace ir = dxbc_spv::ir;

      const ir::Type Uint(ir::ScalarType::kU32);

      const auto     Sampled = sampledType(image, aspect);
      const auto     Samples = static_cast<uint32t>(image.info().sampleCount);

      ir::Builder    builder;
      Shader         cs(layout, "read_cs");
      const auto Compute = cs.buildComputeShader(builder, {.width = 1U, .height = 1U, .depth = 1U});
      const ir::SsaDef Source = Shader::declareImageSrv(
        builder, 0U, "image", viewType, image.info().format, aspect, image.info().sampleCount);
      const ir::SsaDef Target = Shader::declareTexelBufferUav(
        builder, 1U, "target", texelFormat(Sampled != ir::ScalarType::kF32));
      const ir::SsaDef Extent =
        Shader::declarePushData(builder, ir::BasicType(ir::ScalarType::kU32, 3U), 0U, "extent");

      const auto Get = [&builder](ir::SsaDef vector, uint32t index) -> ir::SsaDef {
        return Shader::emitExtractVector(builder, vector, index, 1U);
      };

      const auto MulAdd = [&](ir::SsaDef a, ir::SsaDef b, ir::SsaDef c) -> ir::SsaDef {
        const ir::SsaDef Product = builder.add(ir::Op::makeIMul(Uint, a, b));
        return builder.add(ir::Op::makeIAdd(Uint, Product, c));
      };

      const bool       bVolume = viewType == VK_IMAGE_VIEW_TYPE_3D;
      const bool       bMulti  = Samples != 1U;
      const ir::SsaDef Layer   = bVolume ? ir::SsaDef() : Get(Compute.globalId, 2U);
      const ir::SsaDef Coord =
        Shader::emitExtractVector(builder, Compute.globalId, 0U, bVolume ? 3U : 2U);
      const ir::SsaDef Row =
        MulAdd(Get(Compute.globalId, 2U), Get(Extent, 1U), Get(Compute.globalId, 1U));
      const ir::SsaDef Index = MulAdd(Row, Get(Extent, 0U), Get(Compute.globalId, 0U));

      for (uint32t i = 0U; i < Samples; i++) {
        const ir::SsaDef Sample = bMulti ? builder.makeConstant(i) : ir::SsaDef();
        const ir::SsaDef Mip    = bMulti ? ir::SsaDef() : builder.makeConstant(0U);
        const ir::SsaDef Value  = builder.add(ir::Op::makeImageLoad(
          ir::Type(Sampled, 4U), Source, Mip, Layer, Coord, Sample, ir::SsaDef()));
        const ir::SsaDef Address =
          MulAdd(Index, builder.makeConstant(Samples), builder.makeConstant(i));
        builder.add(ir::Op::makeBufferStore(Target, Address, Value, 0U));
      }

      const dakt::vector<uint32t> Code = cs.buildShader(builder);
      return m_device->createBuiltInComputePipeline(layout, util::SwvkBuiltInShaderStage(Code));
    }
};

/// @brief Compares every sample
/// @param found What was read
/// @param expected What it has to be. Values that are not a number match everything.
/// @param format Format of the image
/// @param tolerance Allowed difference of color and depth. Stencil has to be exact.
/// @returns Whether they match. The first difference is printed.
[[nodiscard]] inline auto
matches(Contents& found, const Contents& expected, VkFormat format, float tolerance) -> bool {
  bool equal = true;

  found.forEach([&](VkImageAspectFlags aspect, const Position& at, const Color& value) -> void {
    const Color& right = expected.at(aspect, at);

    if (!equal || dakt::isnan(right[0U])) {
      return;
    }

    for (uint32t i = 0U; i < channelsOf(format, aspect); i++) {
      // Half of a step of the alpha component if that has two bits
      constexpr float kTwoBits = 0.17F;
      const bool      bTwoBits = format == VK_FORMAT_A2R10G10B10_UNORM_PACK32 && i == 3U;
      const float     fValue   = bTwoBits ? kTwoBits : tolerance;
      const float     fLimit   = aspect == kStencil ? 0.0F : fValue;

      if (!(dakt::abs(value[i] - right[i]) <= fLimit)) {
        equal = false;
        dakt::cout
          << "  aspect "
          << aspect
          << ", mip "
          << at.mip
          << ", layer "
          << at.layer
          << ", x "
          << at.x
          << ", y "
          << at.y
          << ", sample "
          << at.sample
          << ", component "
          << i
          << ": "
          << value[i]
          << " instead of "
          << right[i]
          << '\n';
        return;
      }
    }
  });

  return equal;
}

/// @brief Compares every sample of one aspect with a function of its position
/// @param found What was read
/// @param aspect The aspect
/// @param format Format of the image
/// @param tolerance Allowed difference of color and depth. Stencil has to be exact.
/// @param expected Called with the position. Returns the value.
template <typename Fn>
[[nodiscard]] auto matches(
  Contents& found, VkImageAspectFlags aspect, VkFormat format, float tolerance, const Fn& expected)
  -> bool {
  Contents values = found;
  values.forEach([&](VkImageAspectFlags current, const Position& at, Color& value) -> void {
    value = current == aspect ? expected(at) : Contents::kAnything;
  });

  return matches(found, values, format, tolerance);
}

/// Most formats have 8 bits per component, and the clear values are fractions of 255
inline constexpr float kTolerance = 0.6F / kMaxCode;

inline constexpr auto  kDepthStencilSubsets =
  dakt::to_array<VkImageAspectFlags>({kDepthAspect, kStencil, kDepthStencil});

/// @brief What to clear to
struct Value {
    /// Components of the color, or depth in the first and stencil in the second one. All of them
    /// are out of 255, except stencil.
    dakt::array<uint32t, 4U> codes = {};

    [[nodiscard]] auto       color() const noexcept -> Color {
      Color result = {};
      dakt::ranges::transform(codes, result.begin(), [](uint32t code) -> float {
        return static_cast<float>(code) / kMaxCode;
      });
      return result;
    }

    /// @returns What a sample of the aspect has after the clear
    [[nodiscard]] auto of(VkImageAspectFlags aspect) const noexcept -> Color {
      if (aspect == kStencil) {
        return {static_cast<float>(codes[1U]), 0.0F, 0.0F, 0.0F};
      }

      return color();
    }

    [[nodiscard]] auto get(VkImageAspectFlags aspects) const noexcept -> VkClearValue {
      if ((aspects & kColorAspect) != 0U) {
        return dakt::bit_cast<VkClearValue>(color());
      }

      return dakt::bit_cast<VkClearValue>(
        dakt::array<uint32t, 4U>{dakt::bit_cast<uint32t>(color()[0U]), codes[1U], 0U, 0U});
    }
};

[[nodiscard]] inline auto randomValue(Sequence& random) noexcept -> Value {
  Value value;
  dakt::ranges::generate(value.codes,
                         [&random]() -> uint32t { return random.next(kCodeMask + 1U); });
  return value;
}

/// @brief A subresource range that a view can have
struct Range {
    uint32t mip    = 0U;
    uint32t layer  = 0U;
    uint32t layers = 1U;
};

[[nodiscard]] inline auto createView(SwvkImage&    image,
                                     const Range&  range  = {},
                                     VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED)
  -> Rc<SwvkImageView> {
  SwvkImageViewKey key;
  key.viewType   = range.layers > 1U ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
  key.format     = image.info().format;
  key.usage      = attachmentUsage(key.format);
  key.layout     = layout != VK_IMAGE_LAYOUT_UNDEFINED ? layout : attachmentLayout(key.format);
  key.aspects    = image.formatInfo()->aspectMask;
  key.mipIndex   = static_cast<uint8t>(range.mip);
  key.mipCount   = 1U;
  key.layerIndex = static_cast<uint16t>(range.layer);
  key.layerCount = static_cast<uint16t>(range.layers);
  return image.createView(key);
}

/// @brief An image and what it has to contain
struct Subject {
    Rc<SwvkImage> image;
    Contents      model;

    /// @brief Repeats a clear on the host
    void clear(const Range& range, VkImageAspectFlags aspects, const VkRect2D& rect, Value value) {
      set(range, aspects, rect, [&value](VkImageAspectFlags aspect) -> Color {
        return value.of(aspect);
      });
    }

    void discard(const Range& range, VkImageAspectFlags aspects) {
      set(range, aspects, whole(range), [](VkImageAspectFlags /*aspect*/) -> Color {
        return Contents::kAnything;
      });
    }

    [[nodiscard]] auto whole(const Range& range) const noexcept -> VkRect2D {
      const VkExtent3D Extent = model.extent(range.mip);
      return {
       .offset = {},
         .extent = {.width = Extent.width, .height = Extent.height}
      };
    }

    template <typename Fn>
    void
    set(const Range& range, VkImageAspectFlags aspects, const VkRect2D& rect, const Fn& valueOf) {
      for (const VkImageAspectFlagBits Aspect : kAspects) {
        if ((aspects & model.aspects() & Aspect) == 0U) {
          continue;
        }

        Position at = {.mip = range.mip};

        for (uint32t i = 0U; i < range.layers; i++) {
          at.layer = range.layer + i;

          for (uint32t y = 0U; y < rect.extent.height; y++) {
            at.y = static_cast<uint32t>(rect.offset.y) + y;

            for (uint32t x = 0U; x < rect.extent.width; x++) {
              at.x = static_cast<uint32t>(rect.offset.x) + x;

              for (at.sample = 0U; at.sample < model.samples(); at.sample++) {
                model.at(Aspect, at) = valueOf(Aspect);
              }
            }
          }
        }
      }
    }
};

[[nodiscard]] inline auto createFilled(SampleIo&                  io,
                                       const Recording&           context,
                                       const ImageDesc&           desc,
                                       dakt::span<const VkFormat> viewFormats = {}) -> Subject {
  const Rc<SwvkImage> Image = createImage(context.device(), desc, viewFormats);
  return {.image = Image, .model = io.fill(*context, Image)};
}

/// @brief Reads images and compares them
inline void compare(Checker&                            checker,
                    SampleIo&                           io,
                    Recording&                          context,
                    const dakt::vector<const Subject*>& subjects,
                    dakt::string_view                   what,
                    float                               tolerance = kTolerance) {
  dakt::vector<SampleIo::Pending> results;
  results.reserve(subjects.size());

  for (const Subject* pSubject : subjects) {
    results.push_back(io.read(*context, pSubject->image));
  }

  context.finish();

  for (usize i = 0U; i < subjects.size(); i++) {
    Contents found = results[i].get();
    checker.check(matches(found, subjects[i]->model, subjects[i]->image->info().format, tolerance),
                  what);
  }
}

/// @brief Clears a view like a draw target
inline void clearTarget(const Recording&         context,
                        const Rc<SwvkImageView>& view,
                        VkImageAspectFlags       clear,
                        const Value&             value,
                        VkImageAspectFlags       discard = 0U) {
  context->clearRenderTarget({.view = view}, clear, value.get(view->info().aspects), discard);
}

/// @brief Clears a part of a view
inline void clearPart(const Recording&         context,
                      const Rc<SwvkImageView>& view,
                      VkImageAspectFlags       aspects,
                      const VkRect2D&          rect,
                      const Value&             value) {
  context->clearImageView(view,
                          {.x = rect.offset.x, .y = rect.offset.y, .z = 0},
                          {.width = rect.extent.width, .height = rect.extent.height, .depth = 1U},
                          aspects,
                          value.get(aspects));
}

/// An area that touches no edge of the images
inline constexpr VkRect2D kPart = {
 .offset = {      .x = 5,       .y = 3},
   .extent = {.width = 20U, .height = 9U}
};

/// @brief Binds a color and a depth target
inline void bindTargets(const Recording&         context,
                        const Rc<SwvkImageView>& color,
                        const Rc<SwvkImageView>& depth,
                        VkImageAspectFlags       feedbackLoop = 0U) {
  SwvkRenderTargets targets;
  targets.color[0U].view = color;
  targets.depth.view     = depth;
  context->bindRenderTargets(dakt::move(targets), feedbackLoop);
}

/// @returns The value that an sRGB image stores for a linear one
[[nodiscard]] inline auto encodeSrgb(float value) -> float {
  constexpr float kLimit  = 0.0031308F;
  constexpr float kLinear = 12.92F;
  constexpr float kOffset = 0.055F;
  constexpr float kPower  = 2.4F;

  return value <= kLimit ? value * kLinear
                         : ((1.0F + kOffset) * dakt::pow(value, 1.0F / kPower)) - kOffset;
}

} // namespace test::samples

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_CONTEXT_SAMPLES_HXX
