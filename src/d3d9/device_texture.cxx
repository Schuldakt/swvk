/// @file device_texture.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The methods of the device that create, fill and copy textures and surfaces
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

#include <com/include.hxx>
#include <com/object.hxx>
#include <com/pointer.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/stencil_bits.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture.hxx>
#include <d3d9/util.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/frame_calls.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/util.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/flush.hxx>
#include <util/math.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Alignment of the rows of a mapped texture, in bytes
constexpr uint32t kRowAlignment     = 4U;

constexpr DWORD   kAttachmentUsages = D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL;

using Offsets                       = dakt::array<VkOffset3D, 2U>;

/// @brief Checks the handle of a resource that the application wants to open
///
/// Resources are never shared, so there is none that could be opened.
/// @param sharedHandle The parameter of the create function
/// @returns Whether a new resource can be created
auto isNewResource(const HANDLE* sharedHandle) -> bool {
  if (sharedHandle == nullptr || *sharedHandle == nullptr) [[likely]] {
    return true;
  }

  Logger::warn("D3D9DeviceEx: Shared resources are not supported");
  return false;
}

/// @brief Tells the application that a new resource cannot be shared
/// @param sharedHandle The parameter of the create function
void rejectSharing(HANDLE* sharedHandle) {
  if (sharedHandle != nullptr) [[unlikely]] {
    Logger::error("D3D9DeviceEx: Failed to create shared resource: not supported");
    *sharedHandle = INVALID_HANDLE_VALUE;
  }
}

/// @returns Whether a coordinate is a multiple of a block size, which is a power of two
auto isAligned(UINT coordinate, uint32t blockSize) noexcept -> bool {
  return coordinate % blockSize == 0U;
}

/// @brief Checks whether a box may be locked in the first level of a texture
auto isLockBoxValid(const D3D9CommonTexture& texture, const D3DBOX& box) noexcept -> bool {
  const D3D9FormatBlockSize BlockSize = getFormatAlignedBlockSize(texture.desc().format);

  // Locks of D3DPOOL_DEFAULT surfaces and volume textures with formats which need to be block
  // aligned, must be validated for mip level 0.
  if (BlockSize.width
      == 0U
      || BlockSize.height
      == 0U
      || (texture.getType() != D3DRTYPE_VOLUMETEXTURE && texture.getPool() != D3DPOOL_DEFAULT)) {
    return true;
  }

  return isAligned(box.Left, BlockSize.width)
         && isAligned(box.Right, BlockSize.width)
         && isAligned(box.Top, BlockSize.height)
         && isAligned(box.Bottom, BlockSize.height);
}

/// @brief Checks whether a texture can be locked at all with some flags
auto isLockAllowed(const D3D9CommonTexture& texture, UINT subresource, DWORD flags) -> bool {
  constexpr DWORD kReadDiscard = D3DLOCK_DISCARD | D3DLOCK_READONLY;

  // Don't allow multiple lockings
  return !texture.isLocked(subresource)
         && ((flags & kReadDiscard) != kReadDiscard || texture.getPool() != D3DPOOL_DEFAULT)
         && texture.desc().isLockable;
}

/// @brief Removes the lock flags that have no effect
/// @param isFullLevel Whether the whole level is locked
/// @param isDeviceLost Whether the device is lost
auto resolveLockFlags(const D3D9CommonTextureDesc& desc,
                      DWORD                        flags,
                      bool                         isFullLevel,
                      bool                         isDeviceLost) noexcept -> DWORD {
  // We only ever wait for textures that were used with GetRenderTargetData or GetFrontBufferData
  // anyway. Games like Beyond Good and Evil break if this doesn't succeed.
  flags &= ~DWORD{D3DLOCK_DONOTWAIT};

  // Tests show that D3D9 drivers ignore DISCARD when the device is lost. If we are not locking the
  // entire image a partial discard is meant to occur. We can't really implement that, so just
  // ignore discard if we are not locking the full resource. DISCARD is also ignored for MANAGED and
  // SYSTEMMEM. DISCARD is not ignored for non-DYNAMIC unlike what the docs say.
  if ((flags & D3DLOCK_NOOVERWRITE)
      != 0U
      || isDeviceLost
      || !isFullLevel
      || desc.pool
      != D3DPOOL_DEFAULT) {
    flags &= ~DWORD{D3DLOCK_DISCARD};
  }

  return flags;
}

/// @returns Whether a box contains a whole mip level
auto isFullLevel(const D3DBOX* box, VkExtent3D levelExtent) noexcept -> bool {
  if (box == nullptr) [[likely]] {
    return true;
  }

  VkOffset3D offset = {};
  VkExtent3D extent = {};
  convertBox(*box, offset, extent);

  return offset
         == VkOffset3D()
         && extent.width
         >= levelExtent.width
         && extent.height
         >= levelExtent.height
         && extent.depth
         >= levelExtent.depth;
}

/// @returns Whether the application gets to see a compressed format as an ordinary one
auto isAtiFormat(D3D9Format format) noexcept -> bool {
  return format == D3D9Format::kATI1 || format == D3D9Format::kATI2;
}

/// @brief Size of what the application sees as one element of a format
struct LockElement {
    VkDeviceSize size      = 1U;
    VkExtent3D   blockSize = {.width = 1U, .height = 1U, .depth = 1U};
};

/// @returns The elements that offsets and pitches of a lock are made of
auto getLockElement(const D3D9CommonTexture& texture) -> LockElement {
  // The API didn't treat this as a block compressed format here. So we need to lie here. The game
  // is expected to use this info and do a workaround. It's stupid. I know.
  if (isAtiFormat(texture.desc().format)) [[unlikely]] {
    return {};
  }

  const SwvkFormatInfo& formatInfo = texture.getFormatInfo();

  if (formatInfo.flags.test(SwvkFormatFlag::kMultiPlane)) [[unlikely]] {
    const SwvkPlaneFormatInfo& plane = formatInfo.planes[0];
    return {
     .size      = plane.elementSize,
     .blockSize = {.width = plane.blockSize.width, .height = plane.blockSize.height, .depth = 1U},
    };
  }

  return {.size = formatInfo.elementSize, .blockSize = formatInfo.blockSize};
}

/// @brief Describes a locked level to the application
/// @param memory Memory of the level
/// @param levelExtent Size of the level
/// @param box The part that is locked, or @c nullptr for everything
auto makeLockedBox(const LockElement& element,
                   void*              memory,
                   VkExtent3D         levelExtent,
                   const D3DBOX*      box) noexcept -> D3DLOCKED_BOX {
  const VkExtent3D BlockCount = util::computeBlockCount(levelExtent, element.blockSize);
  const auto RowPitch = static_cast<uint32t>(align(element.size * BlockCount.width, kRowAlignment));
  const uint32t SlicePitch = RowPitch * BlockCount.height;

  uint32t       offset     = 0U;

  if (box != nullptr) [[unlikely]] {
    offset = (box->Front / element.blockSize.depth * SlicePitch)
             + (box->Top / element.blockSize.height * RowPitch)
             + (box->Left / element.blockSize.width * static_cast<uint32t>(element.size));
  }

  return {
   .RowPitch   = static_cast<INT>(RowPitch),
   .SlicePitch = static_cast<INT>(SlicePitch),
   .pBits      = dakt::next(static_cast<dakt::byte*>(memory), ptrdifft{offset}),
  };
}

/// @brief Scales a box in a mip level up to the first level, for which the dirty box is tracked
auto scaleToFirstLevel(D3DBOX box, UINT mipLevel, const D3D9CommonTextureDesc& desc) noexcept
  -> D3DBOX {
  return {
   .Left   = box.Left << mipLevel,
   .Top    = box.Top << mipLevel,
   .Right  = dakt::min(box.Right << mipLevel, desc.width),
   .Bottom = dakt::min(box.Bottom << mipLevel, desc.height),
   .Front  = dakt::min(box.Front << mipLevel, desc.depth),
   .Back   = box.Back << mipLevel,
  };
}

auto isEmptyBox(const D3DBOX& box) noexcept -> bool {
  return box.Left >= box.Right || box.Top >= box.Bottom || box.Front >= box.Back;
}

/// @brief The part of a level that an upload copies
struct UploadRegion {
    /// First block to read
    VkOffset3D srcBlock   = {};
    /// Number of blocks
    VkExtent3D blockCount = {};
    /// First texel to write
    VkOffset3D dstOffset  = {};
    /// Number of texels
    VkExtent3D extent     = {};
};

/// @brief Extends an upload to whole blocks and cuts it off at the ends of both levels
/// @param blockSize Size of a block of the format
/// @param srcOffset First texel to read
/// @param srcExtent Number of texels
/// @param srcLevel Size of the source level
/// @param dstOffset First texel to write
/// @param dstLevel Size of the destination level
/// @returns The region, or nothing if there is nothing to copy
auto computeUploadRegion(VkExtent3D blockSize,
                         VkOffset3D srcOffset,
                         VkExtent3D srcExtent,
                         VkExtent3D srcLevel,
                         VkOffset3D dstOffset,
                         VkExtent3D dstLevel) noexcept -> dakt::optional<UploadRegion> {
  const auto IsInside = [](VkOffset3D offset, VkExtent3D level) noexcept -> bool {
    return dakt::cmp_less(offset.x, level.width)
           && dakt::cmp_less(offset.y, level.height)
           && dakt::cmp_less(offset.z, level.depth);
  };

  // Upstream does not check this, and copies from or to memory outside of the level
  if (!IsInside(srcOffset, srcLevel) || !IsInside(dstOffset, dstLevel)) [[unlikely]] {
    return dakt::nullopt;
  }

  // What is left of a level behind an offset, in blocks
  const auto RemainingBlocks = [blockSize](VkOffset3D block,
                                           VkExtent3D level) noexcept -> VkExtent3D {
    const VkExtent3D Blocks = util::computeBlockCount(level, blockSize);
    return {
     .width  = Blocks.width - static_cast<uint32t>(block.x),
     .height = Blocks.height - static_cast<uint32t>(block.y),
     .depth  = Blocks.depth - static_cast<uint32t>(block.z),
    };
  };

  const VkOffset3D SrcBlock  = util::computeBlockOffset(srcOffset, blockSize);
  const VkOffset3D DstBlock  = util::computeBlockOffset(dstOffset, blockSize);

  srcExtent.width           += static_cast<uint32t>(srcOffset.x) % blockSize.width;
  srcExtent.height          += static_cast<uint32t>(srcOffset.y) % blockSize.height;
  srcExtent.depth           += static_cast<uint32t>(srcOffset.z) % blockSize.depth;

  UploadRegion region;
  region.srcBlock   = SrcBlock;
  region.blockCount = util::minExtent3D(
    util::computeBlockCount(srcExtent, blockSize),
    util::minExtent3D(RemainingBlocks(SrcBlock, srcLevel), RemainingBlocks(DstBlock, dstLevel)));

  region.dstOffset = {
   .x = DstBlock.x * static_cast<int32t>(blockSize.width),
   .y = DstBlock.y * static_cast<int32t>(blockSize.height),
   .z = DstBlock.z * static_cast<int32t>(blockSize.depth),
  };
  region.extent = util::snapExtent3D(
    region.dstOffset, util::computeBlockExtent(region.blockCount, blockSize), dstLevel);

  return region;
}

/// @returns A staging buffer slice as bytes
auto stagingBytes(const D3D9BufferSlice& slice) noexcept -> dakt::span<dakt::byte> {
  return {static_cast<dakt::byte*>(slice.mapPtr), slice.slice.length()};
}

/// @brief Checks the rectangle of @c UpdateSurface
auto isUpdateRectValid(const RECT& rect, VkExtent3D levelExtent, VkExtent3D blockSize) noexcept
  -> bool {
  if (rect.left < 0 || rect.top < 0 || rect.right <= rect.left || rect.bottom <= rect.top) {
    return false;
  }

  VkOffset3D offset = {};
  VkExtent3D extent = {};
  convertRect(rect, offset, extent);

  return util::isBlockAligned(offset, blockSize)
         && (extent
             == levelExtent
             || (extent.width % blockSize.width == 0U && extent.height % blockSize.height == 0U));
}

/// @returns The whole level, or a rectangle of it
auto makeBlitOffsets(const RECT* rect, VkExtent3D levelExtent) noexcept -> Offsets {
  if (rect == nullptr) {
    return {
     VkOffset3D{},
     VkOffset3D{
                .x = static_cast<int32t>(levelExtent.width),
                .y = static_cast<int32t>(levelExtent.height),
                .z = 1,
                }
    };
  }

  return {
   VkOffset3D{ .x = rect->left,    .y = rect->top, .z = 0},
   VkOffset3D{.x = rect->right, .y = rect->bottom, .z = 1}
  };
}

/// @returns Size of the area between two offsets that are in order
auto getBlitExtent(const Offsets& offsets) noexcept -> VkExtent3D {
  return {
   .width  = static_cast<uint32t>(offsets[1].x - offsets[0].x),
   .height = static_cast<uint32t>(offsets[1].y - offsets[0].y),
   .depth  = static_cast<uint32t>(offsets[1].z - offsets[0].z),
  };
}

/// @brief One side of @c StretchRect
struct StretchSurface {
    const D3D9CommonTexture* texture = nullptr;
    const RECT*              rect    = nullptr;
    VkImageSubresourceLayers layers  = {};
    VkExtent3D               level   = {};
    Offsets                  offsets = {};
    VkExtent3D               extent  = {};

    StretchSurface(const D3D9Surface& surface, const RECT* area)
        : texture(surface.getCommonTexture())
        , rect(area) {
      const SwvkImage& image = *texture->getImage();
      layers                 = vk::makeSubresourceLayers(
        texture->getSubresourceFromIndex(image.formatInfo()->aspectMask, surface.getSubresource()));
      level   = image.mipLevelExtent(layers.mipLevel);
      offsets = makeBlitOffsets(rect, level);
      extent  = getBlitExtent(offsets);
    }

    [[nodiscard]] auto image() const noexcept -> const Rc<SwvkImage>& {
      return texture->getImage();
    }

    [[nodiscard]] auto format() const noexcept -> D3D9Format { return texture->desc().format; }

    [[nodiscard]] auto samples() const noexcept -> VkSampleCountFlagBits {
      return image()->info().sampleCount;
    }

    [[nodiscard]] auto isSurface() const noexcept -> bool {
      return texture->getType() == D3DRTYPE_SURFACE;
    }

    [[nodiscard]] auto isAttachment() const noexcept -> bool {
      return (texture->desc().usage & kAttachmentUsages) != 0U;
    }

    /// The only way to get a surface with resource type D3DRTYPE_SURFACE without USAGE_RT or
    /// USAGE_DS is CreateOffscreenPlainSurface
    [[nodiscard]] auto isPlainSurface() const noexcept -> bool {
      return isSurface() && !isAttachment();
    }

    [[nodiscard]] auto isCompressed() const noexcept -> bool {
      return image()->formatInfo()->flags.test(SwvkFormatFlag::kBlockCompressed);
    }

    /// @returns Whether an offset starts a block of the format
    [[nodiscard]] auto isBlockAligned(VkOffset3D offset) const noexcept -> bool {
      return util::isBlockAligned({.x = offset.x, .y = offset.y, .z = 0},
                                  image()->formatInfo()->blockSize);
    }

    /// @returns A view of the level for a blit
    [[nodiscard]] auto createView(VkImageViewType   type,
                                  VkImageUsageFlags usage,
                                  VkFormat          format) const -> Rc<SwvkImageView> {
      SwvkImageViewKey viewInfo;
      viewInfo.viewType      = type;
      viewInfo.usage         = usage;
      viewInfo.format        = format;
      viewInfo.aspects       = layers.aspectMask;
      viewInfo.mipIndex      = static_cast<uint8t>(layers.mipLevel);
      viewInfo.mipCount      = 1U;
      viewInfo.layerIndex    = static_cast<uint16t>(layers.baseArrayLayer);
      viewInfo.layerCount    = static_cast<uint16t>(layers.layerCount);
      viewInfo.packedSwizzle = SwvkImageViewKey::packSwizzle(texture->getFormatMapping().swizzle);
      return image()->createView(viewInfo);
    }
};

/// @brief Checks the additional restrictions of @c StretchRect for depth stencil surfaces
auto isDepthStretchAllowed(const StretchSurface& src,
                           const StretchSurface& dst,
                           bool                  isInScene) noexcept -> bool {
  const bool bSrcDepth = isDepthStencilFormat(src.format());
  const bool bDstDepth = isDepthStencilFormat(dst.format());

  if (!bSrcDepth && !bDstDepth) [[likely]] {
    return true;
  }

  // Whole surfaces of the same size and format, outside of a scene
  return bSrcDepth
         && bDstDepth
         && !src.texture->desc().discard
         && !dst.texture->desc().discard
         && src.extent
         == dst.extent
         && src.format()
         == dst.format()
         && src.isSurface()
         && dst.isSurface()
         && !isInScene
         && src.extent
         == src.level
         && dst.extent
         == dst.level;
}

/// @brief Checks which kinds of surfaces @c StretchRect can copy between
///
/// When the documentation says 'Stretching is not supported', that means StretchRect in general.
/// When it says 'You many not stretch between source and destination rectangles' that means
/// different rectangle sizes.
auto isStretchAllowed(const StretchSurface& src,
                      const StretchSurface& dst,
                      bool                  isExtended) noexcept -> bool {
  // Using an offscreen plain surface as the destination is only valid if the source is also an
  // offscreen plain surface
  if (dst.isPlainSurface() && !src.isPlainSurface()) {
    return false;
  }

  if (src.extent != dst.extent) {
    // Stretching between source and destination rectangles isn't allowed if either format is a
    // compressed format, and only allowed if the destination is a render target
    return !src.isCompressed() && !dst.isCompressed() && dst.isAttachment();
  }

  // D3D9Ex allows StretchRect to regular (non-RT) textures if it is a simple copy. (not in the
  // documentation but works in practice) Yes, the rects have to be null. Even passing a rect that
  // is the same size as the texture is invalid.
  const bool bFullCopyEx =
    isExtended && src.rect == nullptr && dst.rect == nullptr && src.format() == dst.format();

  // Allow textures as destination only if it's a full copy (see above) or if the source is an
  // offscreen plain surface. (Allowed on D3D8 drivers, so just allow it.)
  return dst.isSurface() || dst.isAttachment() || bFullCopyEx || src.isPlainSurface();
}

/// @brief How @c StretchRect resolves the color or depth of a surface
struct StretchResolve {
    VkResolveModeFlagBits mode = VK_RESOLVE_MODE_AVERAGE_BIT;
    /// The sample that is taken, if they are not averaged
    uint32t sample             = 0U;
};

/// @brief Averages color, and takes one sample of depth and stencil
///
/// Microsoft's Direct3D 9 on Nvidia's driver always takes the same one. Measured with D24S8, D24X8
/// and D16; the positions of the samples are Vulkan's standard ones. Upstream averages depth, which
/// gives values between two surfaces that nothing has, and takes the first sample of stencil.
auto getStretchResolve(const StretchSurface& src) noexcept -> StretchResolve {
  constexpr uint32t kSampleOf4 = 3U;
  constexpr uint32t kSampleOf8 = 6U;

  if ((src.layers.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) == 0U) {
    return {};
  }

  switch (src.samples()) {
    case VK_SAMPLE_COUNT_4_BIT:
      return {.mode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, .sample = kSampleOf4};
    case VK_SAMPLE_COUNT_8_BIT:
      return {.mode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, .sample = kSampleOf8};
    default: return {.mode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, .sample = 0U};
  }
}

/// @brief Checks whether @c StretchRect can use a copy or a resolve
auto isStretchCopy(const StretchSurface& src, const StretchSurface& dst) noexcept -> bool {
  // Copies are only supported on similar formats and if the extents match, and only from more
  // samples to one. They only work if we are block aligned.
  return src.extent
         == dst.extent
         && areFormatsSimilar(src.format(), dst.format())
         && (src.samples() == dst.samples() || dst.samples() == VK_SAMPLE_COUNT_1_BIT)
         && (src.rect
             == nullptr
             || (src.isBlockAligned(src.offsets[0]) && src.isBlockAligned(src.offsets[1])))
         && (dst.rect == nullptr || dst.isBlockAligned(dst.offsets[0]));
}

/// @brief Checks whether a blit has to average linear light
///
/// It resolves the 8-bit formats then, but the target differs in whether it has alpha. If the size
/// changes, Microsoft's runtime does not average, and conversions to other formats average stored
/// values.
auto isLinearLightBlit(const StretchSurface& src, const StretchSurface& dst) noexcept -> bool {
  return src.samples()
         != VK_SAMPLE_COUNT_1_BIT
         && dst.samples()
         == VK_SAMPLE_COUNT_1_BIT
         && src.extent
         == dst.extent
         && src.texture->isSrgbCompatible()
         && dst.texture->isSrgbCompatible();
}

/// @returns A color as the value to clear an image with
auto decodeClearColor(D3DCOLOR color) noexcept -> VkClearValue {
  constexpr uint32t kMask       = 0xFFU;
  constexpr float   kScale      = 255.0F;
  constexpr uint32t kRedShift   = 16U;
  constexpr uint32t kGreenShift = 8U;
  constexpr uint32t kAlphaShift = 24U;

  const auto        Component   = [color](uint32t shift) noexcept -> float {
    return static_cast<float>((color >> shift) & kMask) / kScale;
  };

  return dakt::bit_cast<VkClearValue>(dakt::array<float, 4U>{
   Component(kRedShift), Component(kGreenShift), Component(0U), Component(kAlphaShift)});
}

/// @brief Everything about a fill that the context needs
struct ColorFillInfo {
    Rc<SwvkImage>            image;
    VkImageSubresourceLayers layers = {};
    VkOffset3D               offset = {};
    VkExtent3D               extent = {};
    VkClearValue             value  = {};

    /// @returns A view of the level
    [[nodiscard]] auto createView(VkFormat format, VkImageUsageFlags usage) const
      -> Rc<SwvkImageView> {
      SwvkImageViewKey viewInfo;
      viewInfo.viewType   = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
      viewInfo.format     = format;
      viewInfo.usage      = usage;
      viewInfo.aspects    = layers.aspectMask;
      viewInfo.mipIndex   = static_cast<uint8t>(layers.mipLevel);
      viewInfo.mipCount   = 1U;
      viewInfo.layerIndex = static_cast<uint16t>(layers.baseArrayLayer);
      viewInfo.layerCount = static_cast<uint16t>(layers.layerCount);
      return image->createView(viewInfo);
    }
};

/// @brief Fills a part of a block-compressed image with blocks of one color
void fillCompressedImage(SwvkContext& context, const ColorFillInfo& info) {
  constexpr VkDeviceSize kLargeBlockSize = 16U;

  const SwvkFormatInfo&  formatInfo      = *info.image->formatInfo();
  const VkFormat         BlockFormat =
    formatInfo.elementSize == kLargeBlockSize ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32_UINT;

  SwvkImageUsageInfo usage;
  usage.usage       = VK_IMAGE_USAGE_STORAGE_BIT;
  usage.flags       = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT
                      | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT
                      | VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
  usage.viewFormats = dakt::span(&BlockFormat, 1U);
  usage.layout      = VK_IMAGE_LAYOUT_GENERAL;

  context.ensureImageCompatibility(info.image, usage);

  const VkClearColorValue Color = util::encodeClearBlockValue(
    info.image->info().format, dakt::bit_cast<VkClearColorValue>(info.value));

  context.clearImageView(info.createView(BlockFormat, VK_IMAGE_USAGE_STORAGE_BIT),
                         util::computeBlockOffset(info.offset, formatInfo.blockSize),
                         util::computeBlockCount(info.extent, formatInfo.blockSize),
                         VK_IMAGE_ASPECT_COLOR_BIT,
                         dakt::bit_cast<VkClearValue>(Color));
}

/// @brief Fills a part of an image with a color
void fillImage(SwvkContext& context, const ColorFillInfo& info) {
  SwvkImageUsageInfo usage;
  usage.usage  = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  usage.stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  usage.access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

  context.ensureImageCompatibility(info.image, usage);

  Rc<SwvkImageView> view =
    info.createView(info.image->info().format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);

  if (info.offset
      == VkOffset3D()
      && info.extent
      == info.image->mipLevelExtent(info.layers.mipLevel)) {
    context.clearRenderTarget(
      SwvkAttachment{.view = dakt::move(view)}, info.layers.aspectMask, info.value, 0U);
  } else {
    context.clearImageView(view, info.offset, info.extent, info.layers.aspectMask, info.value);
  }
}

/// @returns Name of a pool for the frame diagnostics
constexpr auto describePool(D3DPOOL pool) noexcept -> dakt::string_view {
  switch (pool) {
    case D3DPOOL_DEFAULT  : return "default";
    case D3DPOOL_MANAGED  : return "managed";
    case D3DPOOL_SYSTEMMEM: return "system memory";
    default               : return "scratch";
  }
}

} // namespace

// Creation

auto STDMETHODCALLTYPE D3D9DeviceEx::GetAvailableTextureMem() -> UINT {
  // This is not meant to be accurate. The values are also wildly incorrect in d3d9... But some
  // games rely on this inaccurate value...

  // Clamp to megabyte range, as per spec
  constexpr UINT kRange = 0xFFF0'0000U;

  // Can't have negative memory! Ensure the maximum is returned if available memory overflows
  return static_cast<UINT>(dakt::clamp<int64t>(m_available_memory.load(), 0, kRange)) & kRange;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateTexture(UINT                width,
                                                   UINT                height,
                                                   UINT                levels,
                                                   DWORD               usage,
                                                   D3DFORMAT           format,
                                                   D3DPOOL             pool,
                                                   IDirect3DTexture9** ppTexture,
                                                   HANDLE*             pSharedHandle) -> HRESULT {
  initReturnPtr(ppTexture);

  if (ppTexture == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  D3D9CommonTextureDesc desc;
  desc.width     = width;
  desc.height    = height;
  desc.depth     = 1U;
  desc.arraySize = 1U;
  desc.mipLevels = levels;
  desc.usage     = usage;
  desc.format    = enumerateFormat(format);
  desc.pool      = pool;
  // Docs: "Textures placed in the D3DPOOL_DEFAULT pool cannot be locked unless they are dynamic
  // textures or they are private, FOURCC, driver formats."
  desc.isLockable =
    pool != D3DPOOL_DEFAULT || (usage & D3DUSAGE_DYNAMIC) != 0U || isVendorFormat(desc.format);

  const HRESULT Result =
    D3D9CommonTexture::normalizeTextureProperties(*this, D3DRTYPE_TEXTURE, desc);

  if (FAILED(Result)) {
    return Result;
  }

  void* pImportedPointer = nullptr;

  // On Windows Vista (so most likely D3D9Ex), pSharedHandle can be used to pass initial data for a
  // texture, but only for a very specific type of texture
  if (pSharedHandle != nullptr && pool == D3DPOOL_SYSTEMMEM && levels == 1U) [[unlikely]] {
    pImportedPointer = *pSharedHandle;
    pSharedHandle    = nullptr;
  }

  // Shared textures have to be in POOL_DEFAULT
  if (pSharedHandle != nullptr && pool != D3DPOOL_DEFAULT) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (!isNewResource(pSharedHandle)) [[unlikely]] {
    return E_INVALIDARG;
  }

  try {
    const int64t Start   = SwvkFrameLog::now();
    const auto   Texture = makeCom<D3D9Texture2D>(this, desc, isExtended(), pImportedPointer);
    initTexture(*Texture->getCommonTexture());
    noteCreation(Start, *Texture->getCommonTexture());
    rejectSharing(pSharedHandle);

    *ppTexture = Texture.ref();
    return D3D_OK;
  } catch (const SwvkError& e) {
    Logger::error(e.msg());
    return D3DERR_OUTOFVIDEOMEMORY;
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateVolumeTexture(UINT                      width,
                                                         UINT                      height,
                                                         UINT                      depth,
                                                         UINT                      levels,
                                                         DWORD                     usage,
                                                         D3DFORMAT                 format,
                                                         D3DPOOL                   pool,
                                                         IDirect3DVolumeTexture9** ppVolumeTexture,
                                                         HANDLE* pSharedHandle) -> HRESULT {
  initReturnPtr(ppVolumeTexture);

  // Pointer import with D3DPOOL_SYSTEMMEM is not allowed on CreateVolumeTexture
  if (ppVolumeTexture == nullptr || (pSharedHandle != nullptr && pool != D3DPOOL_DEFAULT))
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (pSharedHandle != nullptr) [[unlikely]] {
    Logger::error("CreateVolumeTexture: Shared volume textures not supported");
  }

  D3D9CommonTextureDesc desc;
  desc.width      = width;
  desc.height     = height;
  desc.depth      = depth;
  desc.arraySize  = 1U;
  desc.mipLevels  = levels;
  desc.usage      = usage;
  desc.format     = enumerateFormat(format);
  desc.pool       = pool;
  // Docs: "Textures placed in the D3DPOOL_DEFAULT pool cannot be locked unless they are dynamic
  // textures. Volume textures do not exempt private, FOURCC, driver formats from these checks."
  desc.isLockable = pool != D3DPOOL_DEFAULT || (usage & D3DUSAGE_DYNAMIC) != 0U;

  const HRESULT Result =
    D3D9CommonTexture::normalizeTextureProperties(*this, D3DRTYPE_VOLUMETEXTURE, desc);

  if (FAILED(Result)) {
    return Result;
  }

  if (!isNewResource(pSharedHandle)) [[unlikely]] {
    return E_INVALIDARG;
  }

  try {
    const int64t Start   = SwvkFrameLog::now();
    const auto   Texture = makeCom<D3D9Texture3D>(this, desc, isExtended());
    initTexture(*Texture->getCommonTexture());
    noteCreation(Start, *Texture->getCommonTexture());

    *ppVolumeTexture = Texture.ref();
    return D3D_OK;
  } catch (const SwvkError& e) {
    Logger::error(e.msg());
    return D3DERR_OUTOFVIDEOMEMORY;
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateCubeTexture(UINT                    edgeLength,
                                                       UINT                    levels,
                                                       DWORD                   usage,
                                                       D3DFORMAT               format,
                                                       D3DPOOL                 pool,
                                                       IDirect3DCubeTexture9** ppCubeTexture,
                                                       HANDLE* pSharedHandle) -> HRESULT {
  constexpr UINT kFaces = 6U;

  initReturnPtr(ppCubeTexture);

  // Pointer import with D3DPOOL_SYSTEMMEM is not allowed on CreateCubeTexture
  if (ppCubeTexture == nullptr || (pSharedHandle != nullptr && pool != D3DPOOL_DEFAULT))
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (pSharedHandle != nullptr) [[unlikely]] {
    Logger::error("CreateCubeTexture: Shared cube textures not supported");
  }

  D3D9CommonTextureDesc desc;
  desc.width     = edgeLength;
  desc.height    = edgeLength;
  desc.depth     = 1U;
  desc.arraySize = kFaces;
  desc.mipLevels = levels;
  desc.usage     = usage;
  desc.format    = enumerateFormat(format);
  desc.pool      = pool;
  // See CreateTexture
  desc.isLockable =
    pool != D3DPOOL_DEFAULT || (usage & D3DUSAGE_DYNAMIC) != 0U || isVendorFormat(desc.format);

  const HRESULT Result =
    D3D9CommonTexture::normalizeTextureProperties(*this, D3DRTYPE_CUBETEXTURE, desc);

  if (FAILED(Result)) {
    return Result;
  }

  if (!isNewResource(pSharedHandle)) [[unlikely]] {
    return E_INVALIDARG;
  }

  try {
    const int64t Start   = SwvkFrameLog::now();
    const auto   Texture = makeCom<D3D9TextureCube>(this, desc, isExtended());
    initTexture(*Texture->getCommonTexture());
    noteCreation(Start, *Texture->getCommonTexture());

    *ppCubeTexture = Texture.ref();
    return D3D_OK;
  } catch (const SwvkError& e) {
    Logger::error(e.msg());
    return D3DERR_OUTOFVIDEOMEMORY;
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateVertexBuffer(UINT                     length,
                                                        DWORD                    usage,
                                                        DWORD                    fvf,
                                                        D3DPOOL                  pool,
                                                        IDirect3DVertexBuffer9** ppVertexBuffer,
                                                        HANDLE* pSharedHandle) -> HRESULT {
  return createBuffer<D3D9VertexBuffer>(
    {
     .type   = D3DRTYPE_VERTEXBUFFER,
     .size   = length,
     .usage  = usage,
     .format = D3D9Format::kVertexData,
     .pool   = pool,
     .fvf    = fvf,
    },
    ppVertexBuffer,
    pSharedHandle);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateIndexBuffer(UINT                    length,
                                                       DWORD                   usage,
                                                       D3DFORMAT               format,
                                                       D3DPOOL                 pool,
                                                       IDirect3DIndexBuffer9** ppIndexBuffer,
                                                       HANDLE* pSharedHandle) -> HRESULT {
  return createBuffer<D3D9IndexBuffer>(
    {
     .type   = D3DRTYPE_INDEXBUFFER,
     .size   = length,
     .usage  = usage,
     .format = enumerateFormat(format),
     .pool   = pool,
    },
    ppIndexBuffer,
    pSharedHandle);
}

template <typename Buffer, typename Interface>
auto D3D9DeviceEx::createBuffer(const D3D9BufferDesc& desc,
                                Interface**           ppBuffer,
                                HANDLE*               sharedHandle) -> HRESULT {
  initReturnPtr(ppBuffer);

  if (ppBuffer == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (sharedHandle != nullptr && desc.pool != D3DPOOL_DEFAULT) [[unlikely]] {
    return D3DERR_NOTAVAILABLE;
  }

  if (sharedHandle != nullptr) [[unlikely]] {
    Logger::error("D3D9DeviceEx: Shared buffers not supported");
  }

  if (FAILED(D3D9CommonBuffer::validateBufferProperties(desc, isExtended()))) {
    return D3DERR_INVALIDCALL;
  }

  if (!isNewResource(sharedHandle)) [[unlikely]] {
    return E_INVALIDARG;
  }

  try {
    const int64t Start  = SwvkFrameLog::now();
    const auto   Object = makeCom<Buffer>(this, desc, isExtended());

    // The device cannot be reset if there's any remaining default resources. Counted before
    // anything can throw, because the destructor of the buffer counts down.
    if (desc.pool == D3DPOOL_DEFAULT) {
      incrementLosableCounter();
    }

    m_initializer.initBuffer(Object->getCommonBuffer());
    noteCreation(Start, desc);

    *ppBuffer = Object.ref();
    return D3D_OK;
  } catch (const SwvkError& e) {
    Logger::error(e.msg());
    return D3DERR_INVALIDCALL;
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateRenderTarget(UINT                width,
                                                        UINT                height,
                                                        D3DFORMAT           format,
                                                        D3DMULTISAMPLE_TYPE multiSample,
                                                        DWORD               multisampleQuality,
                                                        BOOL                lockable,
                                                        IDirect3DSurface9** ppSurface,
                                                        HANDLE* pSharedHandle) -> HRESULT {
  return CreateRenderTargetEx(
    width, height, format, multiSample, multisampleQuality, lockable, ppSurface, pSharedHandle, 0U);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateRenderTargetEx(UINT                width,
                                                          UINT                height,
                                                          D3DFORMAT           format,
                                                          D3DMULTISAMPLE_TYPE multiSample,
                                                          DWORD               multisampleQuality,
                                                          BOOL                lockable,
                                                          IDirect3DSurface9** ppSurface,
                                                          HANDLE*             pSharedHandle,
                                                          DWORD               usage) -> HRESULT {
  D3D9CommonTextureDesc desc;
  desc.width              = width;
  desc.height             = height;
  desc.usage              = usage;
  desc.format             = enumerateFormat(format);
  desc.pool               = D3DPOOL_DEFAULT;
  desc.multiSample        = multiSample;
  desc.multisampleQuality = multisampleQuality;
  desc.isLockable         = lockable != FALSE;

  return createSurface(desc, D3DUSAGE_RENDERTARGET, ppSurface, pSharedHandle);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateDepthStencilSurface(UINT                width,
                                                               UINT                height,
                                                               D3DFORMAT           format,
                                                               D3DMULTISAMPLE_TYPE multiSample,
                                                               DWORD multisampleQuality,
                                                               BOOL  discard,
                                                               IDirect3DSurface9** ppSurface,
                                                               HANDLE* pSharedHandle) -> HRESULT {
  return CreateDepthStencilSurfaceEx(
    width, height, format, multiSample, multisampleQuality, discard, ppSurface, pSharedHandle, 0U);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateDepthStencilSurfaceEx(UINT                width,
                                                                 UINT                height,
                                                                 D3DFORMAT           format,
                                                                 D3DMULTISAMPLE_TYPE multiSample,
                                                                 DWORD multisampleQuality,
                                                                 BOOL  discard,
                                                                 IDirect3DSurface9** ppSurface,
                                                                 HANDLE*             pSharedHandle,
                                                                 DWORD usage) -> HRESULT {
  D3D9CommonTextureDesc desc;
  desc.width              = width;
  desc.height             = height;
  desc.usage              = usage;
  desc.format             = enumerateFormat(format);
  desc.pool               = D3DPOOL_DEFAULT;
  desc.multiSample        = multiSample;
  desc.multisampleQuality = multisampleQuality;
  desc.discard            = discard != FALSE;
  desc.isLockable         = isLockableDepthStencilFormat(desc.format);

  return createSurface(desc, D3DUSAGE_DEPTHSTENCIL, ppSurface, pSharedHandle);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateOffscreenPlainSurface(UINT                width,
                                                                 UINT                height,
                                                                 D3DFORMAT           format,
                                                                 D3DPOOL             pool,
                                                                 IDirect3DSurface9** ppSurface,
                                                                 HANDLE* pSharedHandle) -> HRESULT {
  return CreateOffscreenPlainSurfaceEx(width, height, format, pool, ppSurface, pSharedHandle, 0U);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateOffscreenPlainSurfaceEx(UINT                width,
                                                                   UINT                height,
                                                                   D3DFORMAT           format,
                                                                   D3DPOOL             pool,
                                                                   IDirect3DSurface9** ppSurface,
                                                                   HANDLE* pSharedHandle,
                                                                   DWORD   usage) -> HRESULT {
  D3D9CommonTextureDesc desc;
  desc.width      = width;
  desc.height     = height;
  desc.usage      = usage;
  desc.format     = enumerateFormat(format);
  desc.pool       = pool;
  // Docs: Off-screen plain surfaces are always lockable, regardless of their pool types
  desc.isLockable = true;

  return createSurface(desc, 0U, ppSurface, pSharedHandle);
}

auto D3D9DeviceEx::createSurface(D3D9CommonTextureDesc desc,
                                 DWORD                 attachmentUsage,
                                 IDirect3DSurface9**   ppSurface,
                                 HANDLE*               sharedHandle) -> HRESULT {
  initReturnPtr(ppSurface);

  if (ppSurface
      == nullptr
      || !D3D9CommonTexture::validateExUsages(desc.usage, sharedHandle != nullptr)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // Because they are always lockable, image surfaces / offscreen plain surfaces are restricted to
  // using lockable depth stencil formats
  if (attachmentUsage
      == 0U
      && isDepthStencilFormat(desc.format)
      && !isLockableDepthStencilFormat(desc.format)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  desc.usage            |= attachmentUsage;
  desc.depth             = 1U;
  desc.arraySize         = 1U;
  desc.mipLevels         = 1U;
  desc.isAttachmentOnly  = true;

  const HRESULT Result =
    D3D9CommonTexture::normalizeTextureProperties(*this, D3DRTYPE_SURFACE, desc);

  if (FAILED(Result)) {
    return Result;
  }

  void* pImportedPointer = nullptr;

  // On Windows Vista (so most likely D3D9Ex), pSharedHandle can be used to pass initial data for an
  // offscreen plain surface, but only for a very specific type of offscreen plain surface
  if (sharedHandle != nullptr && desc.pool == D3DPOOL_SYSTEMMEM) [[unlikely]] {
    pImportedPointer = *sharedHandle;
    sharedHandle     = nullptr;
  }

  // Shared offscreen plain surfaces have to be in POOL_DEFAULT
  if (sharedHandle != nullptr && desc.pool != D3DPOOL_DEFAULT) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (!isNewResource(sharedHandle)) [[unlikely]] {
    return E_INVALIDARG;
  }

  try {
    const int64t Start = SwvkFrameLog::now();
    const auto Surface = makeCom<D3D9Surface>(this, desc, isExtended(), nullptr, pImportedPointer);
    initTexture(*Surface->getCommonTexture());
    noteCreation(Start, *Surface->getCommonTexture());
    rejectSharing(sharedHandle);

    *ppSurface = Surface.ref();
    return D3D_OK;
  } catch (const SwvkError& e) {
    Logger::error(e.msg());
    return D3DERR_OUTOFVIDEOMEMORY;
  }
}

void D3D9DeviceEx::initTexture(D3D9CommonTexture& texture) {
  // The device cannot be reset if there's any remaining default resources. Counted before anything
  // can throw, because the destructor of the texture counts down.
  if (texture.getPool() == D3DPOOL_DEFAULT) {
    incrementLosableCounter();
  }

  m_initializer.initTexture(texture);
}

void D3D9DeviceEx::noteCreation(int64t start, D3D9CommonTexture& texture) const {
  SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics();

  if (pDiagnostics == nullptr) [[likely]] {
    return;
  }

  const D3D9CommonTextureDesc& desc  = texture.desc();
  SwvkFrameEvent               event = SwvkFrameEvent::kTexture;

  if ((desc.usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0U) {
    event = SwvkFrameEvent::kTarget;
  } else if (texture.getType() == D3DRTYPE_SURFACE) {
    event = SwvkFrameEvent::kSurface;
  }

  pDiagnostics->addEvent(event,
                         start,
                         texture.getTotalSize(),
                         dakt::format("{}x{}x{}, {} layers, {} levels, {}, {}",
                                      desc.width,
                                      desc.height,
                                      desc.depth,
                                      desc.arraySize,
                                      desc.mipLevels,
                                      str::format(desc.format),
                                      describePool(desc.pool)));
}

void D3D9DeviceEx::noteCreation(int64t start, const D3D9BufferDesc& desc) const {
  if (SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics(); pDiagnostics != nullptr)
    [[unlikely]] {
    pDiagnostics->addEvent(SwvkFrameEvent::kBuffer,
                           start,
                           desc.size,
                           dakt::format("{}{}, {}",
                                        (desc.usage & D3DUSAGE_DYNAMIC) != 0U ? "dynamic " : "",
                                        desc.type == D3DRTYPE_INDEXBUFFER ? "indices" : "vertices",
                                        describePool(desc.pool)));
  }
}

auto D3D9DeviceEx::determineInitialTextureMemory() const -> int64t {
  constexpr VkDeviceSize kMegabyte       = VkDeviceSize{1U} << 20U;
  // Windows will typically "reserve" some amount of video memory, presumably for back buffers,
  // which gets subtracted from the reported size, e.g. in case of 4 GB it will report a total of
  // 4286578687 available bytes. The reserved amount varies depending on the number of back buffers
  // and the back buffer resolution, however 8 MB has been generally observed for 1080p.
  constexpr VkDeviceSize kReservedMemory = kMegabyte * 8U;

  // Apparently we need to return video and system memory combined:
  // https://github.com/doitsujin/dxvk/pull/1436
  const SwvkAdapterInfo& info            = m_device->adapter()->info();
  const VkDeviceSize     Total           = info.deviceMemory + info.systemMemory;

  // The value returned is a 32-bit value, so we need to clamp it
  const VkDeviceSize Limit = (VkDeviceSize{m_options.maxAvailableMemory} * kMegabyte) - 1U;

  return static_cast<int64t>(dakt::min(Total, Limit) - kReservedMemory);
}

// Locks and uploads

auto D3D9DeviceEx::lockImage(D3D9CommonTexture& texture,
                             UINT               face,
                             UINT               mipLevel,
                             D3DLOCKED_BOX&     lockedBox,
                             const D3DBOX*      box,
                             DWORD              flags) -> HRESULT {
  const auto                   Timer       = timeCall(SwvkFrameCall::kLockTexture);
  const auto                   Lock        = lockDevice();

  const D3D9CommonTextureDesc& desc        = texture.desc();
  const uint32t                Subresource = texture.calcSubresource(face, mipLevel);

  if (!isLockAllowed(texture, Subresource, flags)
      || (box != nullptr && mipLevel == 0U && !isLockBoxValid(texture, *box))) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const VkExtent3D LevelExtent = texture.getExtentMip(mipLevel);

  flags         = resolveLockFlags(desc, flags, isFullLevel(box, LevelExtent), isDeviceLost());

  void* pMemory = prepareLock(texture, Subresource, flags);

  if (pMemory == nullptr) [[unlikely]] {
    return D3DERR_WASSTILLDRAWING;
  }

  lockedBox = makeLockedBox(getLockElement(texture), pMemory, LevelExtent, box);

  texture.setLocked(Subresource, true);

  const bool bReadOnly      = (flags & D3DLOCK_READONLY) != 0U;
  const bool bNoDirtyUpdate = (flags & D3DLOCK_NO_DIRTY_UPDATE) != 0U;

  if ((desc.pool == D3DPOOL_DEFAULT || !bNoDirtyUpdate) && !bReadOnly) {
    if (box != nullptr && mipLevel != 0U) {
      const D3DBOX ScaledBox = scaleToFirstLevel(*box, mipLevel, desc);
      texture.addDirtyBox(&ScaledBox, face);
    } else {
      texture.addDirtyBox(box, face);
    }
  }

  if (texture.isManaged() && !bReadOnly) {
    // Managed textures are uploaded at draw time
    texture.setNeedsUpload(Subresource, true);
    m_texture_slot_tracking.needsUpload |= findTextureSlots(texture, m_texture_slot_tracking.bound);
  }

  return D3D_OK;
}

auto D3D9DeviceEx::prepareLock(D3D9CommonTexture& texture, UINT subresource, DWORD flags) -> void* {
  // If we recently wrote to the texture on the gpu, then we need to copy -> buffer. We are also
  // always dirty if we are a render target, a depth stencil.
  const bool bRenderable    = (texture.desc().usage & kAttachmentUsages) != 0U;
  const bool bNeedsReadback = texture.needsReadback(subresource) || bRenderable;

  if (texture.getData(subresource)
      == nullptr
      || (texture.getBuffer() == nullptr && (texture.needsAnyReadback() || bRenderable)))
    [[unlikely]] {
    // Creating a buffer is done for the entire resource and invalidates the pointers. So do it once
    // for the entire resource if any subresource gives us a reason. Do it even if we might be able
    // to bypass the readback for this subresource later.
    texture.ensureBufferExists(true);
  }

  texture.setNeedsReadback(subresource, false);

  // The texture (or the buffer) was written to on the GPU. This can be either the image (for
  // D3DPOOL_DEFAULT) or the buffer directly (for D3DPOOL_SYSTEMMEM). Upstream also reads back for a
  // discard, except for textures without an image.
  const bool bDiscard = texture.getImage() == nullptr && (flags & D3DLOCK_DISCARD) != 0U;

  if (bNeedsReadback && !bDiscard && !readBackTexture(texture, subresource, flags)) [[unlikely]] {
    return nullptr;
  }

  return texture.getData(subresource);
}

auto D3D9DeviceEx::readBackTexture(D3D9CommonTexture& texture, UINT subresource, DWORD flags)
  -> bool {
  if (texture.getFormatMapping().conversionFormatInfo.formatType != D3D9ConversionFormat::kNone)
    [[unlikely]] {
    Logger::error(str::format("Reading back format ",
                              texture.desc().format,
                              " is not supported. It is uploaded using the format converter."));
  }

  if (texture.getImage() != nullptr) {
    // If an image exists, all GPU writes modify that. Copy it to the mapping buffer. Without a
    // packed format, the context takes the format from the image.
    emitCs([cSlice  = texture.getBufferSlice(subresource),
            cImage  = texture.getImage(),
            cLayers = vk::makeSubresourceLayers(
              texture.getSubresourceFromIndex(texture.getFormatInfo().aspectMask, subresource)),
            cExtent = texture.getExtentMip(subresource),
            cPackedFormat =
              getPackedDepthStencilFormat(texture.desc().format)](SwvkContext* context) -> void {
      context->copyImageToBuffer(cSlice.buffer(),
                                 cSlice.offset(),
                                 kRowAlignment,
                                 0U,
                                 cPackedFormat,
                                 cImage,
                                 cLayers,
                                 VkOffset3D(),
                                 cExtent);
    });

    texture.trackMappingBufferSequenceNumber(subresource, getCurrentSequenceNumber());
  }

  // Wait until the buffer is idle which may include the copy (and resolve) we just issued
  return waitForResource(
    *texture.getBuffer(), texture.getMappingBufferSequenceNumber(subresource), flags);
}

auto D3D9DeviceEx::unlockImage(D3D9CommonTexture& texture, UINT face, UINT mipLevel) -> HRESULT {
  const auto    Timer       = timeCall(SwvkFrameCall::kUnlockTexture);
  const auto    Lock        = lockDevice();

  const uint32t Subresource = texture.calcSubresource(face, mipLevel);

  // Don't allow multiple unlockings, except for D3DRTYPE_TEXTURE
  if (!texture.isLocked(Subresource)) [[unlikely]] {
    return texture.getType() == D3DRTYPE_TEXTURE ? D3D_OK : D3DERR_INVALIDCALL;
  }

  texture.setLocked(Subresource, false);

  // Managed textures are uploaded at draw time, and others in system memory not at all
  if (texture.getMapMode() != D3D9CommonTextureMapMode::kBacked || texture.isManaged()) {
    return D3D_OK;
  }

  // Flush image contents from staging if we aren't read only
  if (!isEmptyBox(texture.getDirtyBox(face))) {
    flushImage(texture, Subresource);

    // Other levels that are still locked need the box for their own upload. Without this, every
    // lock of a part would upload everything that was ever locked, which hurt this game in
    // particular.
    if (!texture.isAnySubresourceLocked()) {
      texture.clearDirtyBoxes();
    }
  }

  // Toss our staging buffer if we're not dynamic. The texture converter cannot handle converting
  // back. So just keep textures in memory as a workaround.
  if (!texture.isDynamic()
      && !texture.isAnySubresourceLocked()
      && texture.getFormatMapping().conversionFormatInfo.formatType
      == D3D9ConversionFormat::kNone) {
    texture.destroyBuffer();
  }

  return D3D_OK;
}

void D3D9DeviceEx::flushImage(D3D9CommonTexture& texture, UINT subresource) {
  const VkImageSubresource Position = texture.getSubresourceFromIndex(0U, subresource);

  // The dirty box is only tracked for mip 0. Scale it for the mip level we're gonna upload.
  VkOffset3D offset                 = {};
  VkExtent3D extent                 = {};
  convertBox(texture.getDirtyBox(Position.arrayLayer), offset, extent);

  offset = util::computeMipLevelOffset(offset, Position.mipLevel);
  extent = util::computeMipLevelExtent(extent, Position.mipLevel);

  updateTextureFromBuffer(texture, texture, subresource, subresource, offset, extent, offset);

  if (texture.isAutomaticMip()) {
    markTextureMipsDirty(texture);
  }

  texture.setNeedsUpload(subresource, false);

  if (!texture.needsAnyUpload()) {
    markTextureUploaded(texture);
  }
}

void D3D9DeviceEx::updateTextureFromBuffer(D3D9CommonTexture& dstTexture,
                                           D3D9CommonTexture& srcTexture,
                                           UINT               dstSubresource,
                                           UINT               srcSubresource,
                                           VkOffset3D         srcOffset,
                                           VkExtent3D         srcExtent,
                                           VkOffset3D         dstOffset) {
  // The format NULL has no image. Upstream crashes.
  if (dstTexture.getImage() == nullptr) [[unlikely]] {
    return;
  }

  // Wait until the amount of used staging memory is under a certain threshold to avoid using too
  // much memory
  throttleAllocation();

  waitForReadback(srcTexture, srcSubresource);

  // Nobody looks at the data
  dstTexture.addStencilBits(kAllStencilBits);

  if (dstTexture.getFormatMapping().conversionFormatInfo.formatType == D3D9ConversionFormat::kNone)
    [[likely]] {
    copyTextureData(
      dstTexture, srcTexture, dstSubresource, srcSubresource, srcOffset, srcExtent, dstOffset);
  } else if (!convertTextureData(dstTexture,
                                 srcTexture,
                                 dstSubresource,
                                 srcSubresource,
                                 srcOffset,
                                 srcExtent,
                                 dstOffset)) {
    return;
  }

  considerFlush(GpuFlushType::kImplicitWeakHint);
}

void D3D9DeviceEx::waitForReadback(D3D9CommonTexture& texture, UINT subresource) {
  if (!texture.needsReadback(subresource)) [[likely]] {
    return;
  }

  // The src texture has to be in POOL_SYSTEMMEM, so it cannot use AUTOMIPGEN. That means that
  // needsReadback is only true if the texture has been used with GetRTData or GetFrontbufferData
  // before. Those functions create a buffer, so the buffer always exists here.
  const uint64t SequenceNumber = texture.getMappingBufferSequenceNumber(subresource);

  if (!waitForResource(
        *texture.getBuffer(), SequenceNumber, D3DLOCK_DONOTWAIT | D3DLOCK_READONLY)) {
    // If we run into this frequently, consider dynamically skipping the staging buffer if the src
    // texture needs a sync
    Logger::warn("Stalling in UpdateTextureFromBuffer.");
    dakt::ignore = waitForResource(*texture.getBuffer(), SequenceNumber, D3DLOCK_READONLY);
  }

  texture.setNeedsReadback(subresource, false);
}

void D3D9DeviceEx::copyTextureData(D3D9CommonTexture& dstTexture,
                                   D3D9CommonTexture& srcTexture,
                                   UINT               dstSubresource,
                                   UINT               srcSubresource,
                                   VkOffset3D         srcOffset,
                                   VkExtent3D         srcExtent,
                                   VkOffset3D         dstOffset) {
  // The texture does not use a format that needs to be converted in a compute shader. So we just
  // need to make sure the passed size and offset are not out of range and properly aligned, copy
  // the data to a staging buffer and then copy that on the GPU to the actual image.
  const SwvkFormatInfo&              formatInfo = dstTexture.getFormatInfo();
  const VkExtent3D                   SrcLevel   = srcTexture.getExtentMip(srcSubresource);

  const dakt::optional<UploadRegion> Region =
    computeUploadRegion(formatInfo.blockSize,
                        srcOffset,
                        srcExtent,
                        SrcLevel,
                        dstOffset,
                        dstTexture.getExtentMip(dstSubresource));

  if (!Region) [[unlikely]] {
    return;
  }

  const VkExtent3D   LevelBlocks = util::computeBlockCount(SrcLevel, formatInfo.blockSize);
  const VkDeviceSize RowPitch    = align(LevelBlocks.width * formatInfo.elementSize, kRowAlignment);
  const VkDeviceSize SlicePitch  = RowPitch * LevelBlocks.height;
  const VkDeviceSize SrcStart =
    (static_cast<VkDeviceSize>(Region->srcBlock.z) * SlicePitch)
    + (static_cast<VkDeviceSize>(Region->srcBlock.y) * RowPitch)
    + (static_cast<VkDeviceSize>(Region->srcBlock.x) * formatInfo.elementSize);

  const VkDeviceSize Size = util::flattenImageExtent(Region->blockCount) * formatInfo.elementSize;
  const D3D9BufferSlice Slice = allocStagingBuffer(Size);
  noteUpload(SwvkFrameUpload::kTexture, Size);

  util::packImageData(stagingBytes(Slice),
                      srcTexture.getDataBytes(srcSubresource).subspan(SrcStart),
                      Region->blockCount,
                      formatInfo.elementSize,
                      RowPitch,
                      SlicePitch);

  emitCs([cSrcSlice  = Slice.slice,
          cDstImage  = dstTexture.getImage(),
          cDstLayers = vk::makeSubresourceLayers(
            dstTexture.getSubresourceFromIndex(formatInfo.aspectMask, dstSubresource)),
          cDstOffset = Region->dstOffset,
          cDstExtent = Region->extent,
          cPackedFormat =
            getPackedDepthStencilFormat(dstTexture.desc().format)](SwvkContext* context) -> void {
    context->copyBufferToImage(cDstImage,
                               cDstLayers,
                               cDstOffset,
                               cDstExtent,
                               cSrcSlice.buffer(),
                               cSrcSlice.offset(),
                               0U,
                               0U,
                               cPackedFormat);
  });

  srcTexture.trackMappingBufferSequenceNumber(srcSubresource, getCurrentSequenceNumber());
}

auto D3D9DeviceEx::convertTextureData(D3D9CommonTexture& dstTexture,
                                      D3D9CommonTexture& srcTexture,
                                      UINT               dstSubresource,
                                      UINT               srcSubresource,
                                      VkOffset3D         srcOffset,
                                      VkExtent3D         srcExtent,
                                      VkOffset3D         dstOffset) -> bool {
  const VkExtent3D SrcLevel = srcTexture.getExtentMip(srcSubresource);

  // The compute shader does not support only converting a subrect of the texture
  if (srcOffset != VkOffset3D() || dstOffset != VkOffset3D() || srcExtent != SrcLevel)
    [[unlikely]] {
    Logger::warn("Offset and rect not supported with the texture converter.");
  }

  if (SrcLevel != dstTexture.getExtentMip(dstSubresource)) [[unlikely]] {
    Logger::error("Different extents are not supported with the texture converter.");
    return false;
  }

  const D3D9ConversionFormatInfo& conversion = dstTexture.getFormatMapping().conversionFormatInfo;

  if (!m_converter.prepare(conversion.formatType)) [[unlikely]] {
    return false;
  }

  // The same elements that the application sees when it locks the texture. The second plane follows
  // the first one with the same pitch.
  const LockElement Element     = getLockElement(srcTexture);
  const uint32t     Planes      = dakt::min(srcTexture.getPlaneCount(), 2U);

  VkExtent3D        blockCount  = util::computeBlockCount(SrcLevel, Element.blockSize);
  blockCount.height            *= Planes;

  const VkDeviceSize RowPitch   = align(blockCount.width * Element.size, kRowAlignment);

  // Upstream counts the planes twice in the distance of the slices, and reads past the end of
  // volumes. The converter can not handle the 4 aligned pitch so we always repack into a staging
  // buffer
  const VkDeviceSize    Size    = srcTexture.getSubresourceSize(srcSubresource);
  const D3D9BufferSlice Slice   = allocStagingBuffer(Size);
  noteUpload(SwvkFrameUpload::kTexture, Size);

  util::packImageData(stagingBytes(Slice),
                      srcTexture.getDataBytes(srcSubresource),
                      blockCount,
                      Element.size,
                      RowPitch,
                      RowPitch * blockCount.height);

  emitCs([&converter  = m_converter,
          cConversion = conversion,
          cDstImage   = dstTexture.getImage(),
          cDstLayers  = vk::makeSubresourceLayers(dstTexture.getSubresourceFromIndex(
            lookupFormatInfo(conversion.format)->aspectMask, dstSubresource)),
          cSrcSlice   = Slice.slice](SwvkContext* context) -> void {
    converter.convertFormat(
      *context->beginExternalRendering(), cConversion, cDstImage, cDstLayers, cSrcSlice);
  });

  return true;
}

void D3D9DeviceEx::emitGenerateMips(D3D9CommonTexture& texture) {
  if (texture.isManaged()) {
    uploadManagedTexture(texture);
  }

  emitCs([cImageView = texture.getSampleView(false),
          cFilter    = decodeFilter(texture.getMipFilter())](SwvkContext* context) -> void {
    context->generateMipmaps(cImageView, cFilter);
  });
}

void D3D9DeviceEx::uploadManagedTexture(D3D9CommonTexture& texture) {
  for (UINT subresource = 0U; subresource < texture.countSubresources(); ++subresource) {
    if (texture.needsUpload(subresource)) {
      flushImage(texture, subresource);
    }
  }

  texture.clearDirtyBoxes();
}

void D3D9DeviceEx::uploadManagedTextures(uint32t mask) {
  for (const uint32t Slot : bit::BitMask(mask)) {
    // Guaranteed to not be nullptr...
    uploadManagedTexture(*m_state.textures[Slot].getCommonTexture());
  }

  m_texture_slot_tracking.needsUpload &= ~mask;
}

void D3D9DeviceEx::generateTextureMips(uint32t mask) {
  for (const uint32t Slot : bit::BitMask(mask)) {
    // Guaranteed to not be nullptr...
    D3D9CommonTexture& texture = *m_state.textures[Slot].getCommonTexture();

    if (texture.needsMipGen()) [[likely]] {
      emitGenerateMips(texture);

      if (!isTextureBoundAsAttachment(texture)) [[likely]] {
        texture.setNeedsMipGen(false);
      }
    }
  }

  m_texture_slot_tracking.needsMipGen &= ~mask;
}

void D3D9DeviceEx::markTextureMipsDirty(D3D9CommonTexture& texture) {
  texture.setNeedsMipGen(true);

  // One slot is enough, no need to add another index for this
  const uint32t Slots                  = findTextureSlots(texture, m_texture_slot_tracking.bound);
  m_texture_slot_tracking.needsMipGen |= Slots & (~Slots + 1U);
}

void D3D9DeviceEx::markTextureMipsUnDirty(D3D9CommonTexture& texture) {
  if (isTextureBoundAsAttachment(texture)) [[unlikely]] {
    // We need to keep the texture marked as needing mipmap generation because we don't set that
    // when rendering
    return;
  }

  texture.setNeedsMipGen(false);
  m_texture_slot_tracking.needsMipGen &=
    ~findTextureSlots(texture, m_texture_slot_tracking.needsMipGen);
}

void D3D9DeviceEx::markTextureUploaded(const D3D9CommonTexture& texture) {
  m_texture_slot_tracking.needsUpload &=
    ~findTextureSlots(texture, m_texture_slot_tracking.needsUpload);
}

void D3D9DeviceEx::markTextureBindingDirty(IDirect3DBaseTexture9* texture) {
  const auto Lock = lockDevice();

  for (const uint32t Slot : bit::BitMask(m_texture_slot_tracking.bound)) {
    if (m_state.textures[Slot].get() == texture) {
      m_texture_slot_tracking.textureDirty |= 1U << Slot;
    }
  }
}

auto D3D9DeviceEx::findTextureSlots(const D3D9CommonTexture& texture, uint32t mask) const
  -> uint32t {
  uint32t slots = 0U;

  for (const uint32t Slot : bit::BitMask(mask)) {
    if (m_state.textures[Slot].getCommonTexture() == &texture) {
      slots |= 1U << Slot;
    }
  }

  return slots;
}

// Copies

auto STDMETHODCALLTYPE D3D9DeviceEx::UpdateSurface(IDirect3DSurface9* pSourceSurface,
                                                   const RECT*        pSourceRect,
                                                   IDirect3DSurface9* pDestinationSurface,
                                                   const POINT*       pDestPoint) -> HRESULT {
  const auto  Lock = lockDevice();

  const auto* pSrc = getSurface(pSourceSurface);
  const auto* pDst = getSurface(pDestinationSurface);

  if (pSrc == nullptr || pDst == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  D3D9CommonTexture&           srcTexture = *pSrc->getCommonTexture();
  D3D9CommonTexture&           dstTexture = *pDst->getCommonTexture();
  const D3D9CommonTextureDesc& srcDesc    = srcTexture.desc();
  const D3D9CommonTextureDesc& dstDesc    = dstTexture.desc();

  if (srcDesc.pool
      != D3DPOOL_SYSTEMMEM
      || dstDesc.pool
      != D3DPOOL_DEFAULT
      || srcDesc.format
      != dstDesc.format
      || srcDesc.multiSample
      != D3DMULTISAMPLE_NONE
      || dstDesc.multiSample
      != D3DMULTISAMPLE_NONE) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const VkExtent3D BlockSize = lookupFormatInfo(dstTexture.getFormatMapping().format())->blockSize;

  VkOffset3D       srcOffset = {};
  VkOffset3D       dstOffset = {};
  VkExtent3D       extent    = srcTexture.getExtentMip(pSrc->getSubresource());

  if (pSourceRect != nullptr) {
    if (!isUpdateRectValid(*pSourceRect, extent, BlockSize)) {
      return D3DERR_INVALIDCALL;
    }

    convertRect(*pSourceRect, srcOffset, extent);
  }

  if (pDestPoint != nullptr) {
    dstOffset = {.x = pDestPoint->x, .y = pDestPoint->y, .z = 0};

    if (dstOffset.x < 0 || dstOffset.y < 0 || !util::isBlockAligned(dstOffset, BlockSize)) {
      return D3DERR_INVALIDCALL;
    }
  }

  // The source surface must be in D3DPOOL_SYSTEMMEM so we just treat it as just another texture
  // upload except with a different source
  updateTextureFromBuffer(dstTexture,
                          srcTexture,
                          pDst->getSubresource(),
                          pSrc->getSubresource(),
                          srcOffset,
                          extent,
                          dstOffset);

  markWrittenByGpu(dstTexture, pDst->getSubresource());
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::UpdateTexture(IDirect3DBaseTexture9* pSourceTexture,
                                                   IDirect3DBaseTexture9* pDestinationTexture)
  -> HRESULT {
  const auto         Lock        = lockDevice();

  D3D9CommonTexture* pSrcTexture = getCommonTexture(pSourceTexture);
  D3D9CommonTexture* pDstTexture = getCommonTexture(pDestinationTexture);

  if (pSrcTexture == nullptr || pDstTexture == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  const D3D9CommonTextureDesc& srcDesc     = pSrcTexture->desc();
  const D3D9CommonTextureDesc& dstDesc     = pDstTexture->desc();
  const bool                   bSrcAutoMip = pSrcTexture->isAutomaticMip();
  const bool                   bDstAutoMip = pDstTexture->isAutomaticMip();

  if (srcDesc.pool
      != D3DPOOL_SYSTEMMEM
      || dstDesc.pool
      != D3DPOOL_DEFAULT
      || (srcDesc.mipLevels < dstDesc.mipLevels && !bDstAutoMip)
      || dstDesc.format
      != srcDesc.format
      || (bSrcAutoMip && !bDstAutoMip)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const uint32t    SrcMipLevels = bSrcAutoMip ? 1U : srcDesc.mipLevels;
  const uint32t    DstMipLevels = bDstAutoMip ? 1U : dstDesc.mipLevels;

  const VkExtent3D SrcExtent    = pSrcTexture->getExtent();
  const VkExtent3D DstExtent    = pDstTexture->getExtent();
  uint32t          srcMipOffset = 0U;

  if (SrcMipLevels > 1U || DstMipLevels > 1U) {
    // UpdateTexture can be used with textures that have different mip lengths. It will either match
    // the the top mips or the bottom ones. If the largest mip maps don't match in size, we try to
    // take the smallest ones of the source.
    if (SrcExtent != DstExtent) {
      srcMipOffset = srcDesc.mipLevels - DstMipLevels;

      if (util::computeMipLevelExtent(SrcExtent, srcMipOffset) != DstExtent) {
        return D3DERR_INVALIDCALL;
      }
    }
  } else if (SrcExtent.width
             > DstExtent.width
             || SrcExtent.height
             > DstExtent.height
             || SrcExtent.depth
             > DstExtent.depth) [[unlikely]] {
    // UpdateTexture does not validate dimensions for textures with only one mip
    Logger::warn("D3D9DeviceEx::UpdateTexture: Source dimensions exceed the destination");
  }

  for (uint32t layer = 0U; layer < dakt::min(srcDesc.arraySize, dstDesc.arraySize); ++layer) {
    // The docs claim that the dirty box is just a performance optimization, however in practice
    // games rely on it
    const D3DBOX& box = pSrcTexture->getDirtyBox(layer);

    if (isEmptyBox(box)) {
      continue;
    }

    // The dirty box is only tracked for mip level 0
    VkOffset3D firstOffset = {};
    VkExtent3D firstExtent = {};
    convertBox(box, firstOffset, firstExtent);

    for (uint32t mipLevel = 0U; mipLevel < DstMipLevels; ++mipLevel) {
      // Scale the dirty box for the respective mip level
      const uint32t    SrcMipLevel    = mipLevel + srcMipOffset;
      const uint32t    DstSubresource = pDstTexture->calcSubresource(layer, mipLevel);
      const VkOffset3D Offset         = util::computeMipLevelOffset(firstOffset, SrcMipLevel);

      // The source surface must be in D3DPOOL_SYSTEMMEM so we just treat it as just another texture
      // upload except with a different source
      updateTextureFromBuffer(*pDstTexture,
                              *pSrcTexture,
                              DstSubresource,
                              pSrcTexture->calcSubresource(layer, SrcMipLevel),
                              Offset,
                              util::computeMipLevelExtent(firstExtent, SrcMipLevel),
                              Offset);

      // The contents of the mapping no longer match the image
      pDstTexture->setNeedsReadback(DstSubresource, true);
    }
  }

  pSrcTexture->clearDirtyBoxes();

  if (bDstAutoMip && DstMipLevels != dstDesc.mipLevels) {
    markTextureMipsDirty(*pDstTexture);
  }

  considerFlush(GpuFlushType::kImplicitWeakHint);

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetRenderTargetData(IDirect3DSurface9* pRenderTarget,
                                                         IDirect3DSurface9* pDestSurface)
  -> HRESULT {
  const auto Lock = lockDevice();

  if (isDeviceLost()) [[unlikely]] {
    return D3DERR_DEVICELOST;
  }

  const auto* pSrc = getSurface(pRenderTarget);
  const auto* pDst = getSurface(pDestSurface);

  if (pSrc == nullptr || pDst == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (pSrc == pDst) {
    return D3D_OK;
  }

  const D3D9CommonTexture& srcTexture = *pSrc->getCommonTexture();
  D3D9CommonTexture&       dstTexture = *pDst->getCommonTexture();

  if (srcTexture.desc().format
      != dstTexture.desc().format
      || pSrc->getSurfaceExtent()
      != pDst->getSurfaceExtent()
      || srcTexture.getPool()
      != D3DPOOL_DEFAULT
      || dstTexture.getPool()
      != D3DPOOL_SYSTEMMEM
      || srcTexture.desc().multiSample
      != D3DMULTISAMPLE_NONE) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // The format NULL has no contents. Upstream crashes.
  if (srcTexture.getImage() == nullptr) [[unlikely]] {
    return D3D_OK;
  }

  const uint32t    DstSubresource = pDst->getSubresource();
  const VkExtent3D SrcExtent      = srcTexture.getExtentMip(pSrc->getSubresource());

  // The copy does not write anything else if there are other levels
  dstTexture.ensureBufferExists(dstTexture.desc().mipLevels > 1U);

  emitCs([cSlice  = dstTexture.getBufferSlice(DstSubresource),
          cImage  = srcTexture.getImage(),
          cLayers = vk::makeSubresourceLayers(srcTexture.getSubresourceFromIndex(
            srcTexture.getImage()->formatInfo()->aspectMask, pSrc->getSubresource())),
          cExtent = SrcExtent](SwvkContext* context) -> void {
    context->copyImageToBuffer(cSlice.buffer(),
                               cSlice.offset(),
                               kRowAlignment,
                               0U,
                               VK_FORMAT_UNDEFINED,
                               cImage,
                               cLayers,
                               VkOffset3D(),
                               cExtent);
  });

  dstTexture.setNeedsReadback(DstSubresource, true);
  dstTexture.trackMappingBufferSequenceNumber(DstSubresource, getCurrentSequenceNumber());

  if (dstTexture.getImportedPointer() != nullptr) [[unlikely]] {
    // D3D9 applications using this don't lock the destination surface for synchronization.
    // (Launcher for Warhammer 40k Darktide) So we have to block here and sync the contents.
    Logger::warn("Stalling in GetRenderTargetData because we have to sync an imported pointer.");
    dakt::ignore = waitForResource(*dstTexture.getBuffer(),
                                   dstTexture.getMappingBufferSequenceNumber(DstSubresource),
                                   D3DLOCK_READONLY);
    dstTexture.copyBufferToImportedPointer();
    dstTexture.setNeedsReadback(DstSubresource, false);
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::StretchRect(IDirect3DSurface9*   pSourceSurface,
                                                 const RECT*          pSourceRect,
                                                 IDirect3DSurface9*   pDestSurface,
                                                 const RECT*          pDestRect,
                                                 D3DTEXTUREFILTERTYPE filter) -> HRESULT {
  const auto  Lock = lockDevice();

  const auto* pDst = getSurface(pDestSurface);
  const auto* pSrc = getSurface(pSourceSurface);

  if (pSrc
      == nullptr
      || pDst
      == nullptr
      || pDst->getCommonTexture()->getPool()
      != D3DPOOL_DEFAULT
      || pSrc->getCommonTexture()->getPool()
      != D3DPOOL_DEFAULT
      || pDst->getCommonTexture()->getImage()
      == nullptr
      || pSrc->getCommonTexture()->getImage()
      == nullptr
      || (filter != D3DTEXF_NONE && filter != D3DTEXF_LINEAR && filter != D3DTEXF_POINT))
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const StretchSurface Src(*pSrc, pSourceRect);
  const StretchSurface Dst(*pDst, pDestRect);

  if (isBlitRegionInvalid(Src.offsets, Src.level) || isBlitRegionInvalid(Dst.offsets, Dst.level))
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (util::flattenImageExtent(Src.extent) == 0U || util::flattenImageExtent(Dst.extent) == 0U)
    [[unlikely]] {
    return D3D_OK;
  }

  if (!isDepthStretchAllowed(Src, Dst, m_in_scene)
      || pSrc
      == pDst
      || !isStretchAllowed(Src, Dst, isExtended())) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const bool bCopy    = isStretchCopy(Src, Dst);
  const bool bResolve = Src.samples() != Dst.samples() && Src.samples() != VK_SAMPLE_COUNT_1_BIT;

  // Compressed destination formats are forbidden for blits
  if ((!bCopy || bResolve) && Dst.isCompressed()) {
    return D3DERR_INVALIDCALL;
  }

  if (!bCopy) {
    const bool     bStretch = Src.extent != Dst.extent;
    const bool     bLinear  = isLinearLightBlit(Src, Dst);
    const VkFormat DstFormat =
      bLinear ? Dst.texture->getResolveFormat() : Dst.image()->info().format;
    const VkFormat SrcFormat =
      bLinear ? Src.texture->getResolveFormat() : Src.image()->info().format;

    emitCs(
      [cDstView =
         Dst.createView(VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_USAGE_TRANSFER_DST_BIT, DstFormat),
       cSrcView = Src.createView(VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, SrcFormat),
       cDstOffsets = Dst.offsets,
       cSrcOffsets = Src.offsets,
       cFilter =
         bStretch ? decodeFilter(filter) : VK_FILTER_NEAREST](SwvkContext* context) -> void {
        context->blitImageView(cDstView, cDstOffsets, cSrcView, cSrcOffsets, cFilter);
      });
  } else if (bResolve) {
    const VkImageResolve Region = {
     .srcSubresource = Src.layers,
     .srcOffset      = Src.offsets[0],
     .dstSubresource = Dst.layers,
     .dstOffset      = Dst.offsets[0],
     .extent         = Src.extent,
    };

    emitCs([cDstImage = Dst.image(),
            cSrcImage = Src.image(),
            cRegion   = Region,
            cFormat   = Src.texture->getResolveFormat(),
            cResolve  = getStretchResolve(Src),
            cBits     = Src.texture->getStencilBits()](SwvkContext* context) -> void {
      context->resolveImage(cDstImage,
                            cSrcImage,
                            cRegion,
                            cFormat,
                            cResolve.mode,
                            VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
                            cResolve.sample,
                            cBits);
    });
  } else {
    emitCs([cDstImage  = Dst.image(),
            cSrcImage  = Src.image(),
            cDstLayers = Dst.layers,
            cSrcLayers = Src.layers,
            cDstOffset = Dst.offsets[0],
            cSrcOffset = Src.offsets[0],
            cExtent    = Src.extent](SwvkContext* context) -> void {
      context->copyImage(
        cDstImage, cDstLayers, cDstOffset, cSrcImage, cSrcLayers, cSrcOffset, cExtent);
    });
  }

  pDst->getCommonTexture()->addStencilBits(pSrc->getCommonTexture()->getStencilBits());
  markWrittenByGpu(*pDst->getCommonTexture(), pDst->getSubresource());

  if (m_dlaa != nullptr) [[unlikely]] {
    observeDlaaCopy(*pSrc, *pDst);
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::ColorFill(IDirect3DSurface9* pSurface,
                                               const RECT*        pRect,
                                               D3DCOLOR           color) -> HRESULT {
  const auto  Lock = lockDevice();

  const auto* pDst = getSurface(pSurface);

  if (pDst == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  D3D9CommonTexture& texture = *pDst->getCommonTexture();

  if (texture.isNull()) {
    return D3D_OK;
  }

  if (texture.getPool() != D3DPOOL_DEFAULT) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  ColorFillInfo info;
  info.image  = texture.getImage();
  info.layers = {
   .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
   .mipLevel       = pDst->getMipLevel(),
   .baseArrayLayer = pDst->getFace(),
   .layerCount     = 1U,
  };
  info.extent = texture.getExtentMip(pDst->getSubresource());
  info.value  = decodeClearColor(color);

  if (pRect != nullptr) {
    convertRect(*pRect, info.offset, info.extent);
  }

  if (info.image->formatInfo()->aspectMask != VK_IMAGE_ASPECT_COLOR_BIT) {
    return D3DERR_INVALIDCALL;
  }

  emitCs([cInfo = dakt::move(info)](SwvkContext* context) -> void {
    if (cInfo.image->formatInfo()->flags.test(SwvkFormatFlag::kBlockCompressed)) {
      fillCompressedImage(*context, cInfo);
    } else {
      fillImage(*context, cInfo);
    }
  });

  markWrittenByGpu(texture, pDst->getSubresource());
  return D3D_OK;
}

void D3D9DeviceEx::markWrittenByGpu(D3D9CommonTexture& texture, UINT subresource) {
  // The contents of the mapping no longer match the image
  texture.setNeedsReadback(subresource, true);

  if (texture.isAutomaticMip()) {
    markTextureMipsDirty(texture);
  }
}

DAKTLIB_END_NAMESPACE_SWVK
