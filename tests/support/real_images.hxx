/// @file real_images.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Images on the Vulkan driver of the machine, and copies of their contents on the host
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_REAL_IMAGES_HXX
#define SWVK_TESTS_SUPPORT_REAL_IMAGES_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <iostream>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_recording.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/util.hxx>
#include <util/bit.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Tests of the context that compare every texel of an image with a model on the host. Contents
/// are written and read with plain Vulkan commands, not with the methods under test.
namespace test::images {

using context::Bytes;
using context::createBuffer;
using context::createStaging;
using context::kSysmem;
using context::kVidmem;
using context::readBytes;
using context::Recording;
using context::Sequence;

inline constexpr VkImageAspectFlags kDepthAspect   = VK_IMAGE_ASPECT_DEPTH_BIT;
inline constexpr VkImageAspectFlags kStencilAspect = VK_IMAGE_ASPECT_STENCIL_BIT;
inline constexpr VkImageAspectFlags kDepthStencil  = kDepthAspect | kStencilAspect;

/// Width and height of images, unless a test says otherwise
inline constexpr uint32t kDefaultSize              = 16U;

/// @brief What an image of a test may differ in
struct ImageDesc {
    VkFormat              format  = VK_FORMAT_R8G8B8A8_UNORM;
    VkExtent3D            extent  = {.width = kDefaultSize, .height = kDefaultSize, .depth = 1U};
    uint32t               layers  = 1U;
    uint32t               mips    = 1U;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkImageType           type    = VK_IMAGE_TYPE_2D;
    /// In addition to being sampled and copied
    VkImageUsageFlags  usage      = 0U;
    VkImageCreateFlags flags      = 0U;
    /// Format of views, if there is another one
    VkFormat viewFormat           = VK_FORMAT_UNDEFINED;
};

/// @brief Creates an image that only announces what it is used for, as the frontend does
[[nodiscard]] inline auto createImage(SwvkDevice& device, const ImageDesc& desc) -> Rc<SwvkImage> {
  const dakt::array   Formats = {desc.format, desc.viewFormat};

  SwvkImageCreateInfo info;
  info.type        = desc.type;
  info.format      = desc.format;
  info.flags       = desc.flags;
  info.sampleCount = desc.samples;
  info.extent      = desc.extent;
  info.numLayers   = desc.layers;
  info.mipLevels   = desc.mips;
  info.usage       = desc.usage
                     | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                     | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                     | VK_IMAGE_USAGE_SAMPLED_BIT;
  info.stages      = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  info.access =
    VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
  info.layout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  info.debugName = "Test image";

  if (desc.viewFormat != VK_FORMAT_UNDEFINED) {
    info.viewFormats = Formats;
  }

  if ((desc.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0U) {
    info.stages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    info.access |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    info.layout  = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  }

  if ((desc.usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U) {
    info.stages |=
      VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    info.access |=
      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    info.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  }

  return device.createImage(info, kVidmem);
}

/// @brief One aspect of one subresource, tightly packed
struct Part {
    VkImageSubresource subresource = {};
    VkExtent3D         extent      = {};
    /// Size in blocks
    VkExtent3D         blocks      = {};
    usize              texelSize   = 0U;
    usize              offset      = 0U;

    [[nodiscard]] auto size() const noexcept -> usize {
      return texelSize * util::flattenImageExtent(blocks);
    }
};

/// @brief The contents of an image as they should be
///
/// Depth and stencil are apart, as in Vulkan copies: D24 takes four bytes, of which the last is
/// undefined. Positions of compressed formats are in blocks.
class HostImage {

  public:
    HostImage() = default;

    explicit HostImage(const SwvkImage& image)
        : m_format(image.info().format) {
      constexpr usize       kAlignment = 16U;

      const SwvkFormatInfo& format     = *image.formatInfo();
      usize                 offset     = 0U;

      for (const VkImageAspectFlags Aspect :
           {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT}) {
        if ((format.aspectMask & Aspect) == 0U) {
          continue;
        }

        for (uint32t mip = 0U; mip < image.info().mipLevels; mip++) {
          for (uint32t layer = 0U; layer < image.info().numLayers; layer++) {
            Part part;
            part.subresource = {.aspectMask = Aspect, .mipLevel = mip, .arrayLayer = layer};
            part.extent      = image.mipLevelExtent(mip);
            part.blocks      = util::computeBlockCount(part.extent, format.blockSize);
            part.texelSize   = texelSizeOf(m_format, Aspect);
            part.offset      = offset;

            offset           = align(offset + part.size(), kAlignment);
            m_parts.push_back(part);
          }
        }
      }

      m_data.resize(offset);
    }

    /// @returns Bytes per texel or block of one aspect
    [[nodiscard]] static auto texelSizeOf(VkFormat format, VkImageAspectFlags aspect) noexcept
      -> usize {
      if (aspect == VK_IMAGE_ASPECT_STENCIL_BIT) {
        return 1U;
      }

      if (aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
        return format == VK_FORMAT_D16_UNORM ? 2U : 4U;
      }

      return lookupFormatInfo(format)->elementSize;
    }

    [[nodiscard]] auto format() const noexcept -> VkFormat { return m_format; }

    [[nodiscard]] auto parts() const noexcept -> dakt::span<const Part> { return m_parts; }

    [[nodiscard]] auto data() const noexcept -> const Bytes& { return m_data; }

    void               randomize(Sequence& random) {
      m_data = random.bytes(m_data.size());

      // Bytes that no copy keeps
      if (m_format == VK_FORMAT_D24_UNORM_S8_UINT) {
        forEachUnused([this](usize index) -> void { m_data[index] = 0U; });
      }
    }

    /// @brief Takes the contents of a buffer that @ref readImage has filled
    void               assign(const SwvkBuffer& buffer) { m_data = readBytes(buffer); }

    [[nodiscard]] auto part(VkImageAspectFlags aspect, uint32t mip, uint32t layer) const
      -> const Part& {
      for (const Part& part : m_parts) {
        if (part.subresource.aspectMask
            == aspect
            && part.subresource.mipLevel
            == mip
            && part.subresource.arrayLayer
            == layer) {
          return part;
        }
      }

      throw dakt::exception();
    }

    /// @returns The bytes of a texel or block
    [[nodiscard]] auto at(const Part& part, uint32t x, uint32t y, uint32t z) -> dakt::span<uint8t> {
      return dakt::span(m_data).subspan(indexOf(part, x, y, z), part.texelSize);
    }

    /// @copydoc at
    [[nodiscard]] auto at(const Part& part, uint32t x, uint32t y, uint32t z) const
      -> dakt::span<const uint8t> {
      return dakt::span(m_data).subspan(indexOf(part, x, y, z), part.texelSize);
    }

    /// @brief Compares the contents of a buffer that @ref readImage has filled
    /// @param buffer The buffer
    /// @param depthTolerance Allowed difference of integer depth values
    /// @returns Whether all bytes are the same. Prints the first difference.
    [[nodiscard]] auto matches(const SwvkBuffer& buffer, uint32t depthTolerance = 0U) const
      -> bool {
      const Bytes Found = readBytes(buffer);

      for (const Part& part : m_parts) {
        for (usize i = 0U; i < part.size(); i += part.texelSize) {
          if (!isSameTexel(part, Found, part.offset + i, depthTolerance)) {
            const usize Texel = i / part.texelSize;
            const usize Row   = Texel / part.blocks.width;

            dakt::cout
              << "  first difference in aspect "
              << part.subresource.aspectMask
              << ", level "
              << part.subresource.mipLevel
              << ", layer "
              << part.subresource.arrayLayer
              << " at "
              << Texel
              % part.blocks.width
              << ", "
              << Row
              % part.blocks.height
              << ", "
              << Row
              / part.blocks.height
              << " of format "
              << static_cast<uint32t>(m_format)
              << ": "
              << word(part, Found, part.offset + i)
              << " instead of "
              << word(part, m_data, part.offset + i)
              << '\n';
            return false;
          }
        }
      }

      return true;
    }

  private:
    static constexpr usize    kDepth24Bytes = 3U;

    VkFormat                  m_format      = VK_FORMAT_UNDEFINED;
    dakt::vector<Part>        m_parts;
    Bytes                     m_data;

    [[nodiscard]] static auto indexOf(const Part& part, uint32t x, uint32t y, uint32t z) noexcept
      -> usize {
      const usize Row = ((usize{z} * part.blocks.height) + y) * part.blocks.width;
      return part.offset + ((Row + x) * part.texelSize);
    }

    template <typename Fn> void forEachUnused(const Fn& fn) const {
      for (const Part& part : m_parts) {
        if (part.subresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT) {
          for (usize i = 0U; i < part.size(); i += part.texelSize) {
            fn(part.offset + i + kDepth24Bytes);
          }
        }
      }
    }

    /// @returns The first four bytes of a texel that mean something
    [[nodiscard]] auto word(const Part& part, const Bytes& data, usize index) const -> uint32t {
      const bool bDepth24 = m_format
                            == VK_FORMAT_D24_UNORM_S8_UINT
                            && part.subresource.aspectMask
                            == VK_IMAGE_ASPECT_DEPTH_BIT;

      uint32t    result   = 0U;
      dakt::memcpy(&result,
                   &data[index],
                   bDepth24 ? kDepth24Bytes : dakt::min(part.texelSize, sizeof(result)));
      return result;
    }

    [[nodiscard]] auto
    isSameTexel(const Part& part, const Bytes& found, usize index, uint32t tolerance) const
      -> bool {
      if (part.subresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT) {
        const uint32t Found = word(part, found, index);
        const uint32t Right = word(part, m_data, index);
        return dakt::max(Found, Right) - dakt::min(Found, Right) <= tolerance;
      }

      return dakt::memcmp(&found[index], &m_data[index], part.texelSize) == 0;
    }
};

/// @brief Waits for everything before, for commands that the context does not know about
inline void fullBarrier(const Recording& context) {
  context->emitGraphicsBarrier(
    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
    VK_ACCESS_MEMORY_WRITE_BIT,
    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
    VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT);
}

/// @brief Gives a command of the test access to an image, in the general layout
[[nodiscard]] inline auto acquire(const Recording& context, const Rc<SwvkImage>& image)
  -> Rc<SwvkCommandList> {
  Rc<SwvkCommandList> list = context->beginExternalRendering();
  list->track(image, SwvkAccess::kWrite);

  // The old layout does not matter as long as it is another one: the image knows its own
  context->transformImage(image,
                          image->getAvailableSubresources(),
                          VK_IMAGE_LAYOUT_PREINITIALIZED,
                          VK_IMAGE_LAYOUT_GENERAL);
  fullBarrier(context);
  return list;
}

[[nodiscard]] inline auto makeRegion(const Part& part, const SwvkBuffer& buffer) noexcept
  -> VkBufferImageCopy2 {
  auto region         = vk::makeStruct<VkBufferImageCopy2>(VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2);
  region.bufferOffset = buffer.getSliceInfo().offset + part.offset;
  region.imageSubresource = vk::makeSubresourceLayers(part.subresource);
  region.imageExtent      = part.extent;
  return region;
}

/// @brief Writes the whole image
inline void
writeImage(const Recording& context, const Rc<SwvkImage>& image, const HostImage& host) {
  const Rc<SwvkBuffer>      Staging = createStaging(context.device(), host.data());
  const Rc<SwvkCommandList> List    = acquire(context, image);
  List->track(Staging, SwvkAccess::kRead);

  for (const Part& part : host.parts()) {
    const VkBufferImageCopy2 Region = makeRegion(part, *Staging);

    auto                     copyInfo =
      vk::makeStruct<VkCopyBufferToImageInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2);
    copyInfo.srcBuffer      = Staging->getSliceInfo().buffer;
    copyInfo.dstImage       = image->handle();
    copyInfo.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    copyInfo.regionCount    = 1U;
    copyInfo.pRegions       = &Region;
    List->cmdCopyBufferToImage(SwvkCmdBuffer::kExecBuffer, copyInfo);

    // Depth and stencil of a texel may share memory
    fullBarrier(context);
  }
}

/// @brief Reads the whole image
/// @returns The buffer that has the contents once the commands are done
[[nodiscard]] inline auto readImage(const Recording&     context,
                                    const Rc<SwvkImage>& image,
                                    const HostImage&     host) -> Rc<SwvkBuffer> {
  Rc<SwvkBuffer>            result = createBuffer(context.device(), host.data().size(), kSysmem);
  const Rc<SwvkCommandList> List   = acquire(context, image);
  List->track(result, SwvkAccess::kWrite);

  for (const Part& part : host.parts()) {
    const VkBufferImageCopy2 Region = makeRegion(part, *result);

    auto                     copyInfo =
      vk::makeStruct<VkCopyImageToBufferInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2);
    copyInfo.srcImage       = image->handle();
    copyInfo.srcImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    copyInfo.dstBuffer      = result->getSliceInfo().buffer;
    copyInfo.regionCount    = 1U;
    copyInfo.pRegions       = &Region;
    List->cmdCopyImageToBuffer(SwvkCmdBuffer::kExecBuffer, copyInfo);
  }

  fullBarrier(context);
  return result;
}

/// @brief An image, and what should be in it
struct TestImage {
    Rc<SwvkImage> image;
    HostImage     host;
};

[[nodiscard]] inline auto
createRandom(const Recording& context, Sequence& random, const ImageDesc& desc) -> TestImage {
  TestImage result;
  result.image = createImage(context.device(), desc);
  result.host  = HostImage(*result.image);
  result.host.randomize(random);
  writeImage(context, result.image, result.host);
  return result;
}

/// @brief Compares images with their models
///
/// Collects images while commands are recorded and compares them once they are done.
class Comparison {

  public:
    void add(const Recording&  context,
             const TestImage&  image,
             dakt::string_view what,
             uint32t           depthTolerance = 0U) {
      m_entries.push_back({.buffer    = readImage(context, image.image, image.host),
                           .host      = image.host,
                           .what      = what,
                           .tolerance = depthTolerance});
    }

    /// @param checker Counts the checks
    void check(Checker& checker) {
      for (const Entry& entry : m_entries) {
        checker.check(entry.host.matches(*entry.buffer, entry.tolerance), entry.what);
      }

      m_entries.clear();
    }

  private:
    struct Entry {
        Rc<SwvkBuffer>    buffer;
        HostImage         host;
        dakt::string_view what;
        uint32t           tolerance = 0U;
    };

    dakt::vector<Entry> m_entries;
};

} // namespace test::images

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_REAL_IMAGES_HXX
