/// @file context_copy_buffer_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks copies of the context between buffers and images on the driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_samples.hxx>
#include <support/real_images.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/util.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using namespace test::images;
using test::real::RealDevice;
using test::samples::codeAt;
using test::samples::Color;
using test::samples::Contents;
using test::samples::kCodeMask;
using test::samples::patternAt;
using test::samples::Position;
using test::samples::SampleIo;

constexpr usize kOffsetAlignment = 16U;

/// @brief Where an area of an image is, in texels as it is passed to the context
struct Region {
    VkImageSubresourceLayers subresource = {};
    VkOffset3D               offset      = {};
    VkExtent3D               extent      = {};
    /// The same in blocks, without what is outside of the image
    VkOffset3D blockOffset               = {};
    VkExtent3D blocks                    = {};
};

/// @brief Layout of an area in a buffer, as the client API defines it
struct Layout {
    usize              offset         = 0U;
    usize              rowAlignment   = 0U;
    usize              sliceAlignment = 0U;
    usize              elementSize    = 0U;
    usize              rowPitch       = 0U;
    usize              slicePitch     = 0U;
    usize              layerPitch     = 0U;

    [[nodiscard]] auto at(uint32t x, uint32t y, uint32t z, uint32t layer) const noexcept -> usize {
      return offset + (layer * layerPitch) + (z * slicePitch) + (y * rowPitch) + (x * elementSize);
    }
};

/// @returns The size of something that starts at multiples of the alignment. An alignment that is
///          larger than the size may be any number.
auto pitchOf(usize size, usize alignment) -> usize {
  if (alignment == 0U) {
    return size;
  }

  return alignment > size ? alignment : (size + alignment - 1U) / alignment * alignment;
}

void computePitches(Layout& layout, const Region& region, bool isVolume) {
  layout.rowPitch    = pitchOf(region.blocks.width * layout.elementSize,
                               layout.rowAlignment > layout.elementSize ? layout.rowAlignment : 0U);
  layout.slicePitch  = region.blocks.height * layout.rowPitch;
  const bool bSlices = isVolume && layout.sliceAlignment > layout.elementSize;
  layout.slicePitch  = pitchOf(layout.slicePitch, bSlices ? layout.sliceAlignment : 0U);
  layout.layerPitch  = pitchOf(region.blocks.depth * layout.slicePitch, layout.sliceAlignment);
}

/// @returns Size of the area in the buffer, with all padding
auto sizeOf(const Layout& layout, const Region& region) -> usize {
  return region.subresource.layerCount * layout.layerPitch;
}

/// @brief Calls a function with each texel of a region, and its address in the buffer
template <typename Fn> void forEachTexel(const Region& region, const Layout& layout, const Fn& fn) {
  for (uint32t layer = 0U; layer < region.subresource.layerCount; layer++) {
    for (uint32t z = 0U; z < region.blocks.depth; z++) {
      for (uint32t y = 0U; y < region.blocks.height; y++) {
        for (uint32t x = 0U; x < region.blocks.width; x++) {
          fn(VkOffset3D{.x = region.blockOffset.x + static_cast<int32t>(x),
                        .y = region.blockOffset.y + static_cast<int32t>(y),
                        .z = region.blockOffset.z + static_cast<int32t>(z)},
             region.subresource.baseArrayLayer + layer,
             layout.at(x, y, z, layer));
        }
      }
    }
  }
}

/// @returns The bytes of one aspect of a texel
template <typename Host>
auto texelOf(
  Host& host, const Region& region, VkImageAspectFlags aspect, VkOffset3D pos, uint32t layer) {
  return host.at(host.part(aspect, region.subresource.mipLevel, layer),
                 static_cast<uint32t>(pos.x),
                 static_cast<uint32t>(pos.y),
                 static_cast<uint32t>(pos.z));
}

/// @brief Picks a part of one mip level
/// @param whole Whether to take all of it, instead of a random part
auto pickRegion(Sequence& random, const SwvkImage& image, bool whole) -> Region {
  const SwvkFormatInfo& format = *image.formatInfo();
  const uint32t         Mip    = random.next(image.info().mipLevels);
  const VkExtent3D      Extent = image.mipLevelExtent(Mip);
  const VkExtent3D      Blocks = util::computeBlockCount(Extent, format.blockSize);

  const uint32t Layers = whole ? image.info().numLayers : 1U + random.next(image.info().numLayers);

  Region        region;
  region.subresource = {
   .aspectMask     = format.aspectMask,
   .mipLevel       = Mip,
   .baseArrayLayer = random.next(image.info().numLayers - Layers + 1U),
   .layerCount     = Layers,
  };
  region.blocks = Blocks;
  region.extent = Extent;

  if (whole) {
    return region;
  }

  const auto Pick = [&random](uint32t& size, int32t& offset) -> void {
    const uint32t Size = 1U + random.next(size);
    offset             = static_cast<int32t>(random.next(size - Size + 1U));
    size               = Size;
  };

  Pick(region.blocks.width, region.blockOffset.x);
  Pick(region.blocks.height, region.blockOffset.y);
  Pick(region.blocks.depth, region.blockOffset.z);

  // Where the image ends within a block, this is more than there is
  region.extent = util::computeBlockExtent(region.blocks, format.blockSize);
  region.offset = {
   .x = region.blockOffset.x * static_cast<int32t>(format.blockSize.width),
   .y = region.blockOffset.y * static_cast<int32t>(format.blockSize.height),
   .z = region.blockOffset.z * static_cast<int32t>(format.blockSize.depth),
  };
  return region;
}

/// @brief Picks alignments that Vulkan can express
auto pickLayout(Sequence& random, const Region& region, usize elementSize, bool isVolume)
  -> Layout {
  constexpr usize kDword   = 4U;
  constexpr usize kAligned = 64U;

  Layout          layout;
  layout.elementSize = elementSize;

  switch (random.next(4U)) {
    // What the frontend uses to read back
    case 1U: layout.rowAlignment = kDword; break;
    case 2U: layout.rowAlignment = kAligned; break;
    // A row length
    case 3U:
      layout.rowAlignment = (region.blocks.width + 1U + random.next(4U)) * elementSize;
      break;
    default: break;
  }

  computePitches(layout, region, isVolume);

  if (random.next(3U) == 0U) {
    layout.sliceAlignment =
      isVolume
        ? layout.rowPitch * (region.blocks.height + 1U + random.next(3U))
        : align((region.blocks.height + random.next(3U)) * layout.rowPitch, kOffsetAlignment);
    computePitches(layout, region, isVolume);
  }

  return layout;
}

/// @brief A buffer, and what should be in it
struct TestBuffer {
    Rc<SwvkBuffer> buffer;
    Bytes          host;
};

/// @brief Runs random copies between a set of images and buffers, and repeats them on the host
class RandomCopies {

  public:
    /// @param real The device
    /// @param blockExtent Size of the compressed 2D images
    RandomCopies(const RealDevice& real, VkExtent3D blockExtent)
        : m_context(real.device()) {
      constexpr VkExtent3D kSquare = {.width = 16U, .height = 16U, .depth = 1U};
      constexpr VkExtent3D kOdd    = {.width = 13U, .height = 7U, .depth = 1U};
      constexpr VkExtent3D kVolume = {.width = 12U, .height = 8U, .depth = 6U};

      for (const ImageDesc& desc : {
            // Images with one subresource can be written before the other commands
            ImageDesc{.format = VK_FORMAT_B8G8R8A8_UNORM, .extent = kSquare},
            ImageDesc{.format = VK_FORMAT_BC3_UNORM_BLOCK, .extent = kSquare},
            ImageDesc{.format = VK_FORMAT_R8_UNORM, .extent = kOdd},
            ImageDesc{
                      .format = VK_FORMAT_R5G6B5_UNORM_PACK16, .extent = kOdd, .layers = 3U, .mips = 3U},
            ImageDesc{.format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
                      .extent = blockExtent,
                      .layers = 6U,
                      .mips   = 5U},
            ImageDesc{.format = VK_FORMAT_BC2_UNORM_BLOCK, .extent = blockExtent, .mips = 5U},
            ImageDesc{.format = VK_FORMAT_R16G16B16A16_SFLOAT,
                      .extent = kVolume,
                      .mips   = 3U,
                      .type   = VK_IMAGE_TYPE_3D},
            ImageDesc{
                      .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = kVolume, .type = VK_IMAGE_TYPE_3D},
            ImageDesc{.format = VK_FORMAT_BC3_UNORM_BLOCK,
                      .extent = kVolume,
                      .mips   = 2U,
                      .type   = VK_IMAGE_TYPE_3D},
      }) {
        m_images.push_back(createRandom(m_context, m_random, desc));
      }

      for (const VkMemoryPropertyFlags Memory : {kVidmem, kVidmem, kSysmem}) {
        TestBuffer& entry = m_buffers.emplace_back();
        entry.buffer      = createBuffer(m_context.device(), kBufferSize, Memory);
        entry.host        = m_random.bytes(kBufferSize);
        m_context->copyBuffer(
          entry.buffer, 0U, createStaging(m_context.device(), entry.host), 0U, kBufferSize);
      }
    }

    void run() {
      constexpr uint32t kSteps   = 1'500U;
      constexpr uint32t kActions = 32U;

      for (uint32t step = 0U; step < kSteps; step++) {
        const uint32t Action = m_random.next(kActions);

        if (Action == 0U) {
          m_context->flushCommandList(nullptr, 0U);
        } else if (Action <= 3U) {
          copyBuffers();
        } else {
          copyImage(Action % 3U);
        }
      }
    }

    void check(test::Checker& checker) {
      Comparison                   images;
      dakt::vector<Rc<SwvkBuffer>> results;

      for (const TestImage& image : m_images) {
        images.add(m_context, image, "an image after random copies");
      }

      for (const TestBuffer& entry : m_buffers) {
        results.push_back(createBuffer(m_context.device(), kBufferSize, kSysmem));
        m_context->copyBuffer(results.back(), 0U, entry.buffer, 0U, kBufferSize);
      }

      m_context.finish();
      images.check(checker);

      for (usize i = 0U; i < results.size(); i++) {
        checker.check(readBytes(*results[i]) == m_buffers[i].host, "a buffer after random copies");
      }
    }

  private:
    static constexpr uint32t kBufferSize = 64U << 10U;

    Recording                m_context;
    Sequence                 m_random;
    dakt::vector<TestImage>  m_images;
    dakt::vector<TestBuffer> m_buffers;

    /// @returns A random offset at which some data fits
    auto pickOffset(usize size) -> usize {
      const usize Slots = (kBufferSize - size) / kOffsetAlignment;
      return m_random.next(static_cast<uint32t>(Slots) + 1U) * kOffsetAlignment;
    }

    /// @brief Copies between buffers, which has to wait for reads and writes of all bytes
    void copyBuffers() {
      TestBuffer&       dst   = m_buffers[m_random.next(2U)];
      const TestBuffer& src   = m_buffers[m_random.next(3U)];
      const uint32t     Size  = 1U + m_random.next(kBufferSize / 4U);
      const uint32t     Start = m_random.next(kBufferSize - Size + 1U);

      if (src.buffer == dst.buffer) {
        return;
      }

      dakt::ranges::copy(dakt::span(src.host).subspan(Start, Size),
                         dakt::span(dst.host).subspan(Start).begin());
      m_context->copyBuffer(dst.buffer, Start, src.buffer, Start, Size);
    }

    /// @param action 0: from an image to a buffer. 1: to an image, from a buffer that the GPU
    ///               writes. 2: to an image, from new data.
    void copyImage(uint32t action) {
      TestImage&   entry   = m_images[m_random.next(static_cast<uint32t>(m_images.size()))];
      const bool   bVolume = entry.image->info().type == VK_IMAGE_TYPE_3D;
      const Region Area    = pickRegion(m_random, *entry.image, m_random.next(3U) == 0U);
      Layout layout = pickLayout(m_random, Area, entry.image->formatInfo()->elementSize, bVolume);

      TestBuffer  staging;
      TestBuffer* pBuffer = &m_buffers[m_random.next(3U)];

      if (action == 2U) {
        staging.host   = m_random.bytes(sizeOf(layout, Area));
        staging.buffer = createStaging(m_context.device(), staging.host);
        pBuffer        = &staging;
      } else {
        layout.offset = pickOffset(sizeOf(layout, Area));
      }

      forEachTexel(Area, layout, [&](VkOffset3D pos, uint32t layer, usize address) -> void {
        const auto Texel  = texelOf(entry.host, Area, VK_IMAGE_ASPECT_COLOR_BIT, pos, layer);
        const auto Memory = dakt::span(pBuffer->host).subspan(address, layout.elementSize);

        if (action == 0U) {
          dakt::ranges::copy(Texel, Memory.begin());
        } else {
          dakt::ranges::copy(Memory, Texel.begin());
        }
      });

      if (action == 0U) {
        m_context->copyImageToBuffer(pBuffer->buffer,
                                     layout.offset,
                                     layout.rowAlignment,
                                     layout.sliceAlignment,
                                     VK_FORMAT_UNDEFINED,
                                     entry.image,
                                     Area.subresource,
                                     Area.offset,
                                     Area.extent);
      } else {
        m_context->copyBufferToImage(entry.image,
                                     Area.subresource,
                                     Area.offset,
                                     Area.extent,
                                     pBuffer->buffer,
                                     layout.offset,
                                     layout.rowAlignment,
                                     layout.sliceAlignment,
                                     entry.image->info().format);
      }
    }
};

/// @brief Runs random copies with synchronization validation, and with several command lists at a
/// time
void checkRandomCopies(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D kExtent = {.width = 32U, .height = 16U, .depth = 1U};

  RandomCopies         copies(real, kExtent);
  copies.run();
  copies.check(checker);
}

/// @brief The same with compressed images that have levels of 14x6 and 7x3 texels
///
/// Without synchronization validation, for a problem of the layer. It rounds the size of such
/// levels down, and takes the last blocks of a level for another level, or even for another image:
/// a write to one image and a read of a part of the other, both with plain Vulkan commands, are
/// reported as a hazard.
void checkPartialBlocks(test::Checker& checker) {
  constexpr VkExtent3D kExtent = {.width = 28U, .height = 12U, .depth = 1U};

  const auto           Check   = [&](const RealDevice& real) -> void {
    RandomCopies copies(real, kExtent);
    copies.run();
    copies.check(checker);
  };

  test::real::forEachModel(checker, Check);
}

/// @brief Uses the last row of padded data right after the copy
///
/// The end of the row is far behind what the data would take without padding.
void checkPadding(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D   kExtent   = {.width = 4U, .height = 4U, .depth = 1U};
  constexpr VkDeviceSize kRowPitch = 256U;
  constexpr VkDeviceSize kLastRow  = 3U * kRowPitch;
  constexpr VkDeviceSize kRowSize  = 16U;

  Recording              context(real.device());
  Sequence               random;
  const TestImage        Image  = createRandom(context, random, {.extent = kExtent});
  const Rc<SwvkBuffer>   Padded = createBuffer(context.device(), 4U * kRowPitch, kVidmem);
  const Rc<SwvkBuffer>   Result = createBuffer(context.device(), kRowSize, kSysmem);

  context->copyImageToBuffer(Padded,
                             0U,
                             kRowPitch,
                             0U,
                             VK_FORMAT_UNDEFINED,
                             Image.image,
                             {.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                              .mipLevel       = 0U,
                              .baseArrayLayer = 0U,
                              .layerCount     = 1U},
                             {},
                             kExtent);
  context->copyBuffer(Result, 0U, Padded, kLastRow, kRowSize);
  context.finish();

  const Bytes& host = Image.host.data();
  checker.check(dakt::ranges::equal(readBytes(*Result), dakt::span(host).last(kRowSize)),
                "the last row of padded data");
}

/// @brief A format of depth-stencil data in a buffer, and an image to go with it
struct PackedCase {
    VkFormat packed         = VK_FORMAT_UNDEFINED;
    VkFormat image          = VK_FORMAT_UNDEFINED;
    /// Bytes per texel
    usize size              = 0U;
    /// Allowed difference in units of the last bit, since values go through a float
    uint32t imageTolerance  = 0U;
    uint32t bufferTolerance = 0U;
};

constexpr uint32t kDepth24Bits = 24U;
constexpr uint32t kMaxUnorm24  = (1U << kDepth24Bits) - 1U;

constexpr auto    kPackedCases = dakt::to_array<PackedCase>({
 {          .packed          = VK_FORMAT_D16_UNORM,
  .image           = VK_FORMAT_D16_UNORM,
  .size            = 2U,
  .imageTolerance  = 0U,
  .bufferTolerance = 1U},
 {.packed          = VK_FORMAT_X8_D24_UNORM_PACK32,
  .image           = VK_FORMAT_D24_UNORM_S8_UINT,
  .size            = 4U,
  .imageTolerance  = 1U,
  .bufferTolerance = 1U},
 {  .packed          = VK_FORMAT_D24_UNORM_S8_UINT,
  .image           = VK_FORMAT_D24_UNORM_S8_UINT,
  .size            = 4U,
  .imageTolerance  = 1U,
  .bufferTolerance = 1U},
 {  .packed          = VK_FORMAT_D24_UNORM_S8_UINT,
  .image           = VK_FORMAT_D32_SFLOAT_S8_UINT,
  .size            = 4U,
  .imageTolerance  = 1U,
  .bufferTolerance = 1U},
 {         .packed          = VK_FORMAT_D32_SFLOAT,
  .image           = VK_FORMAT_D32_SFLOAT,
  .size            = 4U,
  .imageTolerance  = 0U,
  .bufferTolerance = 0U},
 { .packed          = VK_FORMAT_D32_SFLOAT_S8_UINT,
  .image           = VK_FORMAT_D32_SFLOAT_S8_UINT,
  .size            = 8U,
  .imageTolerance  = 0U,
  .bufferTolerance = 0U},
});

/// @brief Depth as it is in the memory of an image, and stencil
struct DepthStencil {
    uint32t depth   = 0U;
    uint32t stencil = 0U;
};

auto isFloatDepth(VkFormat format) -> bool {
  return format == VK_FORMAT_D32_SFLOAT || format == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

auto isDepth24(VkFormat format) -> bool {
  return format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_X8_D24_UNORM_PACK32;
}

/// @brief Reads a texel from a buffer, and converts it to the format of an image
auto unpack(const PackedCase& format, dakt::span<const uint8t> texel) -> DepthStencil {
  dakt::array<uint32t, 2U> words = {};
  dakt::memcpy(words.data(), texel.data(), texel.size());

  DepthStencil result = {.depth = words[0], .stencil = words[1]};

  if (isDepth24(format.packed)) {
    result = {.depth = words[0] & kMaxUnorm24, .stencil = words[0] >> kDepth24Bits};

    if (isFloatDepth(format.image)) {
      result.depth = dakt::bit_cast<uint32t>(
        static_cast<float>(static_cast<double>(result.depth) / static_cast<double>(kMaxUnorm24)));
    }
  }

  return result;
}

/// @brief Writes a texel of an image to a buffer
auto pack(const PackedCase& format, DepthStencil value) -> dakt::array<uint32t, 2U> {
  if (!isDepth24(format.packed)) {
    return {value.depth, value.stencil};
  }

  if (isFloatDepth(format.image)) {
    value.depth = static_cast<uint32t>(static_cast<double>(dakt::bit_cast<float>(value.depth))
                                       * static_cast<double>(kMaxUnorm24));
  }

  return {(value.depth & kMaxUnorm24) | (value.stencil << kDepth24Bits), 0U};
}

/// @brief Compares a texel in a buffer
auto isTexel(const PackedCase&        format,
             dakt::span<const uint8t> found,
             dakt::span<const uint8t> right) -> bool {
  const DepthStencil Found = unpack({.packed = format.packed, .image = format.packed}, found);
  const DepthStencil Right = unpack({.packed = format.packed, .image = format.packed}, right);
  return Found.stencil
         == Right.stencil
         && dakt::max(Found.depth, Right.depth)
         - dakt::min(Found.depth, Right.depth)
         <= format.bufferTolerance;
}

/// @returns The aspects that data of the case has, one or both of them at a time
auto aspectCombinations(const PackedCase& format) -> dakt::vector<VkImageAspectFlags> {
  if ((lookupFormatInfo(format.packed)->aspectMask & kStencilAspect) == 0U) {
    return {kDepthAspect};
  }

  return {kDepthStencil, kDepthAspect, kStencilAspect};
}

/// @brief Copies packed depth-stencil data to images and back
void checkDepthStencil(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D kExtent  = {.width = 21U, .height = 13U, .depth = 1U};
  constexpr uint32t    kLayers  = 3U;
  constexpr uint32t    kRepeats = 6U;

  struct Result {
      Rc<SwvkBuffer> buffer;
      Bytes          host;
      PackedCase     format;
  };

  Recording            context(real.device());
  Sequence             random;
  Comparison           images;
  dakt::vector<Result> buffers;

  for (const PackedCase& format : kPackedCases) {
    TestImage entry = createRandom(context,
                                   random,
                                   {.format = format.image,
                                    .extent = kExtent,
                                    .layers = kLayers,
                                    .mips   = 3U,
                                    .usage  = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT});

    for (const VkImageAspectFlags Aspects : aspectCombinations(format)) {
      for (uint32t i = 0U; i < kRepeats; i++) {
        Region region                 = pickRegion(random, *entry.image, i % 3U == 0U);
        region.subresource.aspectMask = Aspects;

        // Slices of texel buffers are as long as the alignment says, also without volumes
        Layout layout                 = pickLayout(random, region, format.size, true);
        layout.offset                 = kOffsetAlignment * random.next(4U);

        // From the image first, so that the buffer has values that cannot be told from new ones
        Result& result                = buffers.emplace_back();
        result.format                 = format;
        result.host                   = random.bytes(layout.offset + sizeOf(layout, region));
        result.buffer                 = createBuffer(
          context.device(), result.host.size(), kSysmem, VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT);
        context->copyBuffer(
          result.buffer, 0U, createStaging(context.device(), result.host), 0U, result.host.size());

        forEachTexel(region, layout, [&](VkOffset3D pos, uint32t layer, usize address) -> void {
          DepthStencil value;
          const auto   Depth = texelOf(entry.host, region, kDepthAspect, pos, layer);
          dakt::memcpy(&value.depth, Depth.data(), Depth.size());

          // Depth is always written, and stencil is 0 if it is not asked for
          if ((Aspects & kStencilAspect) != 0U) {
            value.stencil = texelOf(entry.host, region, kStencilAspect, pos, layer)[0];
          }

          const auto Words = pack(format, value);
          dakt::memcpy(&result.host[address], Words.data(), format.size);
        });

        context->copyImageToBuffer(result.buffer,
                                   layout.offset,
                                   layout.rowAlignment,
                                   layout.sliceAlignment,
                                   format.packed,
                                   entry.image,
                                   region.subresource,
                                   region.offset,
                                   region.extent);

        // And something else to the same place
        Bytes data = random.bytes(result.host.size());

        forEachTexel(region, layout, [&](VkOffset3D pos, uint32t layer, usize address) -> void {
          const DepthStencil Value = unpack(format, dakt::span(data).subspan(address, format.size));

          if ((Aspects & kDepthAspect) != 0U) {
            const auto Depth = texelOf(entry.host, region, kDepthAspect, pos, layer);
            dakt::memcpy(Depth.data(), &Value.depth, Depth.size());
          }

          if ((Aspects & kStencilAspect) != 0U) {
            texelOf(entry.host, region, kStencilAspect, pos, layer)[0] =
              static_cast<uint8t>(Value.stencil);
          }
        });

        context->copyBufferToImage(
          entry.image,
          region.subresource,
          region.offset,
          region.extent,
          createStaging(context.device(), data, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT),
          layout.offset,
          layout.rowAlignment,
          layout.sliceAlignment,
          format.packed);

        images.add(context, entry, "depth-stencil data in an image", format.imageTolerance);

        // Differences must not add up
        writeImage(context, entry.image, entry.host);
      }
    }
  }

  context.finish();
  images.check(checker);

  for (const Result& result : buffers) {
    const Bytes Found   = readBytes(*result.buffer);
    bool        correct = true;

    for (usize i = 0U; i < Found.size(); i += result.format.size) {
      correct = correct
                && isTexel(result.format,
                           dakt::span(Found).subspan(i, result.format.size),
                           dakt::span(result.host).subspan(i, result.format.size));
    }

    checker.check(correct, "depth-stencil data in a buffer");
  }
}

constexpr VkRect2D kSampledArea = {
 .offset = {     .x = 3,       .y = 2},
 .extent = {.width = 9U, .height = 8U},
};
constexpr uint32t kSampledLayers = 2U;
/// Distance between the pattern in the image and that in the buffer
constexpr uint32t kPatternShift  = 7U;

/// @returns The pattern for @ref kSampledArea, as packed depth-stencil data or as BGRA colors
auto patternData(bool isDepth) -> Bytes {
  constexpr uint32t kOpaque = 0xFF000000U;
  constexpr uint32t kRed    = 1U << 16U;
  constexpr uint32t kGreen  = 1U << 8U;

  Bytes             data;

  for (uint32t layer = 0U; layer < kSampledLayers; layer++) {
    for (uint32t y = 0U; y < kSampledArea.extent.height; y++) {
      for (uint32t x = 0U; x < kSampledArea.extent.width; x++) {
        const uint32t Code  = codeAt({.x = x + kPatternShift, .y = y, .layer = layer});
        const uint32t Color = kOpaque | (Code * kRed) | ((kCodeMask - Code) * kGreen) | Code;
        const uint32t Depth = (Code * (kMaxUnorm24 / kCodeMask)) | (Code << kDepth24Bits);
        const auto    Texel =
          dakt::bit_cast<dakt::array<uint8t, sizeof(uint32t)>>(isDepth ? Depth : Color);
        data.insert(data.end(), Texel.begin(), Texel.end());
      }
    }
  }

  return data;
}

/// @returns What a sample is after the upload
auto patternSample(VkImageAspectFlags aspect, Position at) -> Color {
  const uint32t AreaX = at.x - static_cast<uint32t>(kSampledArea.offset.x);
  const uint32t AreaY = at.y - static_cast<uint32t>(kSampledArea.offset.y);

  if (AreaX < kSampledArea.extent.width && AreaY < kSampledArea.extent.height) {
    at.x      = AreaX + kPatternShift;
    at.y      = AreaY;
    at.sample = 0U;
  }

  return patternAt(aspect, at);
}

/// @brief Uploads to multisampled images, where all samples of a pixel get the same value
void checkMultisampled(test::Checker& checker, const RealDevice& real) {
  constexpr float kTolerance = 1.0e-4F;

  Recording       context(real.device());
  SampleIo        io(real.device());

  for (const VkFormat Format : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_D24_UNORM_S8_UINT}) {
    const bool              bDepth = Format == VK_FORMAT_D24_UNORM_S8_UINT;
    const VkImageUsageFlags Usage =
      bDepth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const Rc<SwvkImage> Image = createImage(context.device(),
                                            {.format  = Format,
                                             .layers  = kSampledLayers,
                                             .samples = VK_SAMPLE_COUNT_4_BIT,
                                             .usage   = Usage});
    io.fill(*context, Image);

    context->copyBufferToImage(
      Image,
      {.aspectMask     = Image->formatInfo()->aspectMask,
       .mipLevel       = 0U,
       .baseArrayLayer = 0U,
       .layerCount     = kSampledLayers},
      {.x = kSampledArea.offset.x, .y = kSampledArea.offset.y, .z = 0},
      {.width = kSampledArea.extent.width, .height = kSampledArea.extent.height, .depth = 1U},
      createStaging(
        context.device(), patternData(bDepth), VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT),
      0U,
      0U,
      0U,
      Format);

    const SampleIo::Pending Result = io.read(*context, Image);
    context.finish();
    Contents found = Result.get();

    for (const VkImageAspectFlagBits Aspect : test::samples::kAspects) {
      if ((found.aspects() & Aspect) != 0U) {
        checker.check(
          matches(found,
                  Aspect,
                  Format,
                  kTolerance,
                  [Aspect](const Position& at) -> Color { return patternSample(Aspect, at); }),
          "all samples have the value of the buffer");
      }
    }
  }
}

/// @brief Draws to images that the frontend never has to draw to
///
/// Any depth format for the buffer takes the way through a shader. Compressed images are copied
/// block by block then, whatever that format is.
void checkUnusualTargets(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D kExtent  = {.width = 24U, .height = 16U, .depth = 1U};
  constexpr VkExtent3D kVolume  = {.width = 12U, .height = 8U, .depth = 6U};
  constexpr uint32t    kRepeats = 8U;

  Recording            context(real.device());
  Sequence             random;
  Comparison           images;

  for (const ImageDesc& desc : {
        ImageDesc{.format     = VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
                  .extent     = kExtent,
                  .mips       = 2U,
                  .viewFormat = VK_FORMAT_R32G32_UINT              },
        ImageDesc{     .format     = VK_FORMAT_BC3_UNORM_BLOCK,
                  .extent     = kExtent,
                  .mips       = 2U,
                  .viewFormat = VK_FORMAT_R32G32B32A32_UINT        },
        ImageDesc{              .format = VK_FORMAT_R32_SFLOAT,
                  .extent = kVolume,
                  .type   = VK_IMAGE_TYPE_3D,
                  .flags  = VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT},
  }) {
    ImageDesc full = desc;
    full.usage     = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

    if (desc.viewFormat != VK_FORMAT_UNDEFINED) {
      full.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT
                   | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT
                   | VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
    }

    TestImage entry = createRandom(context, random, full);

    for (uint32t i = 0U; i < kRepeats; i++) {
      const Region Area   = pickRegion(random, *entry.image, i % 3U == 0U);
      const Layout Buffer = pickLayout(random, Area, entry.image->formatInfo()->elementSize, true);
      const Bytes  Data   = random.bytes(sizeOf(Buffer, Area));

      forEachTexel(Area, Buffer, [&](VkOffset3D pos, uint32t layer, usize address) -> void {
        dakt::ranges::copy(
          dakt::span(Data).subspan(address, Buffer.elementSize),
          texelOf(entry.host, Area, VK_IMAGE_ASPECT_COLOR_BIT, pos, layer).begin());
      });

      context->copyBufferToImage(
        entry.image,
        Area.subresource,
        Area.offset,
        Area.extent,
        createStaging(context.device(), Data, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT),
        0U,
        Buffer.rowAlignment,
        Buffer.sliceAlignment,
        VK_FORMAT_D32_SFLOAT);
    }

    images.add(context, entry, "a color image that was drawn to");
  }

  context.finish();
  images.check(checker);
}

void checkAll(test::Checker& checker, const RealDevice& real) {
  checkRandomCopies(checker, real);
  checkPadding(checker, real);
  checkDepthStencil(checker, real);
  checkMultisampled(checker, real);
  checkUnusualTargets(checker, real);
}

void run(test::Checker& checker) {
  const auto CheckAll = [&checker](const RealDevice& real) -> void { checkAll(checker, real); };

  // Every access is checked against the barriers of the context
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  test::real::forEachModel(checker, CheckAll);
  // With layout transitions, which drivers with unified layouts do not need
  test::real::forEachModel(checker, CheckAll, {.config = "swvk.enableUnifiedImageLayouts = False"});
  // With debug names and labels
  test::real::forEachModel(checker, CheckAll, {.debug = "capture"});

  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", nullptr);
  checkPartialBlocks(checker);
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
