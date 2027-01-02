/// @file common_texture.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The part that 2D, cube and volume textures and plain surfaces have in common
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <tuple>

#include <com/include.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <d3d9/util.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/memory_report.hxx>
#include <swtor-vk/util.hxx>
#include <util/error.hxx>
#include <util/math.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr DWORD kAttachmentUsages = D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL;

/// Alignment of the rows of a mapped texture, in bytes
constexpr uint32t kRowAlignment   = 4U;

/// @returns Whether a surface is neither a render target nor a depth buffer
auto isPlainSurface(D3DRESOURCETYPE type, const D3D9CommonTextureDesc& desc) noexcept -> bool {
  return type == D3DRTYPE_SURFACE && (desc.usage & kAttachmentUsages) == 0U;
}

/// @brief Checks whether textures of a type can have a format at all
auto isFormatAllowed(const D3D9DeviceEx&          device,
                     D3DRESOURCETYPE              type,
                     const D3D9CommonTextureDesc& desc) -> bool {
  const D3D9Options&        options = device.getOptions();
  const D3D9VkFormatMapping Mapping = device.getAdapter().getFormatMapping(desc.format);

  // Handle DisableA8RT hack for The Sims 2
  if (desc.format
      == D3D9Format::kA8
      && (desc.usage & D3DUSAGE_RENDERTARGET)
      != 0U
      && options.disableA8Rt) {
    return false;
  }

  // Cube textures with depth formats are not supported on any modern native driver, and allowing
  // them triggers a broken code path in Gothic 3. Older drivers, however, both exposed support and
  // allowed their use, and games such as SimCity Societies: Destinations will crash on startup
  // otherwise.
  if (type
      == D3DRTYPE_CUBETEXTURE
      && Mapping.aspect
      != VK_IMAGE_ASPECT_COLOR_BIT
      && !options.supportCubeDepthFormats) {
    return false;
  }

  // If the mapping is invalid then lets return invalid. Some edge cases: the format NULL does not
  // map to anything, but should succeed. SCRATCH textures can still be made if the device does not
  // support the format at all.
  return Mapping.isValid()
         || desc.format
         == D3D9Format::kNullFormat
         || (desc.pool
             == D3DPOOL_SCRATCH
             && device.getAdapter().getUnsupportedFormatInfo(desc.format)->elementSize
             != 0U);
}

/// @brief Checks the size of a texture
auto isExtentAllowed(D3DRESOURCETYPE type, const D3D9CommonTextureDesc& desc) noexcept -> bool {
  if (desc.width == 0U || desc.height == 0U || desc.depth == 0U) {
    return false;
  }

  // Surfaces as well as 2D and cube textures are validated against the largest texture dimension,
  // volume textures against the largest volume extent
  const uint32t Limit =
    type == D3DRTYPE_VOLUMETEXTURE ? caps::kMaxVolumeExtent : caps::kMaxTextureDimension;

  if (desc.width
      > Limit
      || desc.height
      > Limit
      || (type == D3DRTYPE_VOLUMETEXTURE && desc.depth > Limit)) {
    return false;
  }

  if (!isDxtFormat(desc.format)) {
    return true;
  }

  // Native drivers won't allow the creation of DXT format textures that aren't aligned to block
  // dimensions
  const D3D9FormatBlockSize BlockSize = getFormatAlignedBlockSize(desc.format);

  return (BlockSize.width == 0U || desc.width % BlockSize.width == 0U)
         && (BlockSize.height == 0U || desc.height % BlockSize.height == 0U);
}

/// @brief Checks whether the sample count is valid and supported
/// @param [out] sampleCount The sample count, if it is valid
auto checkSampleCount(const D3D9DeviceEx&          device,
                      D3DRESOURCETYPE              type,
                      const D3D9CommonTextureDesc& desc,
                      VkSampleCountFlagBits&       sampleCount) -> HRESULT {
  const HRESULT Result =
    decodeMultiSampleType(desc.multiSample, desc.multisampleQuality, &sampleCount);

  if (FAILED(Result)) {
    return Result;
  }

  // We never create an image for SCRATCH, SYSTEMMEM or NULL FMT D3D9 textures, so there's no point
  // in checking whether the GPU supports the specified sampled count for those.
  if (type == D3DRTYPE_SURFACE && D3D9CommonTexture::usesImage(desc)) {
    // The values are the same except for a single sample
    const auto Type = sampleCount == VK_SAMPLE_COUNT_1_BIT
                        ? D3DMULTISAMPLE_NONE
                        : static_cast<D3DMULTISAMPLE_TYPE>(sampleCount);

    return device.getAdapter().checkDeviceMultiSampleType(desc.format, Type, nullptr);
  }

  // D3D9 only supports MSAA for surfaces. This is unreachable. Only CreateRT or CreateDSV take in a
  // sample count as a parameter. Those create D3DPOOL_DEFAULT surfaces.
  return sampleCount == VK_SAMPLE_COUNT_1_BIT ? D3D_OK : D3DERR_INVALIDCALL;
}

/// @brief Checks the combination of usage, pool and type
auto isUsageAllowed(D3DRESOURCETYPE type, const D3D9CommonTextureDesc& desc) noexcept -> bool {
  const bool bDynamic    = (desc.usage & D3DUSAGE_DYNAMIC) != 0U;
  const bool bAttachment = (desc.usage & kAttachmentUsages) != 0U;

  // Using MANAGED pool with DYNAMIC usage is illegal
  if (isPoolManaged(desc.pool) && bDynamic) {
    return false;
  }

  // D3DUSAGE_WRITEONLY doesn't apply to textures
  if ((desc.usage & D3DUSAGE_WRITEONLY) != 0U) {
    return false;
  }

  // RENDERTARGET and DEPTHSTENCIL must be default pool, and can not also have DYNAMIC usage
  if (bAttachment && (desc.pool != D3DPOOL_DEFAULT || bDynamic)) {
    return false;
  }

  // Volume textures can not be used as render targets. In D3DPOOL_SCRATCH they must not have
  // DYNAMIC usage.
  if (type
      == D3DRTYPE_VOLUMETEXTURE
      && ((desc.usage & D3DUSAGE_RENDERTARGET)
          != 0U
          || (desc.pool == D3DPOOL_SCRATCH && bDynamic))) {
    return false;
  }

  // Auto-Mipgen is only valid on textures (for obvious reasons)
  return type != D3DRTYPE_SURFACE || (desc.usage & D3DUSAGE_AUTOGENMIPMAP) == 0U;
}

/// @brief Checks the combination of format, usage and pool
auto isFormatUsageAllowed(D3DRESOURCETYPE              type,
                          const D3D9CommonTextureDesc& desc,
                          bool                         isExtended) noexcept -> bool {
  const bool bPlainSurface = isPlainSurface(type, desc);
  const bool bDepthStencil = isDepthStencilFormat(desc.format);

  // With the exception of plain offscreen surfaces, depth stencil formats can only be used in
  // D3DPOOL_DEFAULT
  if (!bPlainSurface && desc.pool != D3DPOOL_DEFAULT && bDepthStencil) {
    return false;
  }

  // Depth stencil formats can not have RENDERTARGET usage, and nothing except depth stencil formats
  // can have DEPTHSTENCIL usage
  if ((desc.usage & (bDepthStencil ? D3DUSAGE_RENDERTARGET : D3DUSAGE_DEPTHSTENCIL)) != 0U) {
    return false;
  }

  // ATI2 can not be used for render targets, or for plain surfaces outside of D3DPOOL_SCRATCH in
  // D3D9Ex
  return desc.format
         != D3D9Format::kATI2
         || ((desc.usage & D3DUSAGE_RENDERTARGET)
             == 0U
             && (!isExtended || !bPlainSurface || desc.pool == D3DPOOL_SCRATCH));
}

/// @returns Name of a resource type for debugging tools
auto resourceTypeName(D3DRESOURCETYPE type) noexcept -> const char* {
  switch (type) {
    case D3DRTYPE_SURFACE      : return "Surface";
    case D3DRTYPE_VOLUME       : return "Volume";
    case D3DRTYPE_TEXTURE      : return "Texture";
    case D3DRTYPE_VOLUMETEXTURE: return "VolumeTexture";
    case D3DRTYPE_CUBETEXTURE  : return "CubeTexture";
    default                    : return "Other";
  }
}

/// @returns Whether an UNORM depth format is emulated with D32f
/// @param format The format
/// @param vkFormat The Vulkan format that it is mapped to on this adapter
auto isUpgradedDepthFormat(D3D9Format format, VkFormat vkFormat) -> bool {
  return convertFormatUnfixed(format).format()
         != vkFormat
         && (vkFormat == VK_FORMAT_D32_SFLOAT_S8_UINT || vkFormat == VK_FORMAT_D32_SFLOAT);
}

/// @returns The error for a texture that the driver does not support
auto makeCreationError(const D3D9CommonTextureDesc& desc, D3DRESOURCETYPE type) -> SwvkError {
  return SwvkError(str::format("D3D9: Cannot create texture:",
                               "\n  Type:    ",
                               static_cast<uint32t>(type),
                               "\n  Format:  ",
                               desc.format,
                               "\n  Extent:  ",
                               desc.width,
                               "x",
                               desc.height,
                               "x",
                               desc.depth,
                               "\n  Samples: ",
                               static_cast<uint32t>(desc.multiSample),
                               "\n  Layers:  ",
                               desc.arraySize,
                               "\n  Levels:  ",
                               desc.mipLevels,
                               "\n  Usage:   ",
                               desc.usage,
                               "\n  Pool:    ",
                               static_cast<uint32t>(desc.pool)));
}

} // namespace

D3D9CommonTexture::D3D9CommonTexture(D3D9DeviceEx*                device,
                                     const D3D9CommonTextureDesc& desc,
                                     D3DRESOURCETYPE              resourceType,
                                     void*                        importedPointer)
    : m_device(device)
    , m_desc(desc)
    , m_type(resourceType)
    , m_imported_pointer(importedPointer) {
  if (m_desc.format == D3D9Format::kUnknown) {
    m_desc.format = isDepthStencil() ? D3D9Format::kD24X8 : D3D9Format::kX8R8G8B8;
  }

  m_exposed_mip_levels = isAutomaticMip() ? 1U : m_desc.mipLevels;

  for (uint32t layer = 0U; layer < kMaxLayers; ++layer) {
    addDirtyBox(nullptr, layer);
  }

  if (isManaged()) {
    setAllNeedUpload();
  }

  m_mapping          = m_device->getAdapter().getFormatMapping(m_desc.format);

  m_map_mode         = determineMapMode();
  m_shadow           = determineShadowState();
  m_upgraded_to_d32f = isUpgradedDepthFormat(m_desc.format, m_mapping.format());
  m_supports_fetch4  = determineFetch4Compatibility();
  m_sample_count     = determineSampleCount();

  if (usesImage(m_desc)) {
    m_image = createPrimaryImage();

    if (m_image == nullptr && isAutomaticMip()) [[unlikely]] {
      // AUTOGENMIPMAP is supposed to be treated like a hint according to the docs. So if creating
      // an image with it fails, create one without it.
      m_desc.usage     &= ~static_cast<DWORD>(D3DUSAGE_AUTOGENMIPMAP);
      m_desc.mipLevels  = 1U;
      m_image           = createPrimaryImage();
    }

    if (m_image == nullptr) [[unlikely]] {
      throw makeCreationError(m_desc, m_type);
    }

    if ((m_image->info().usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0U) {
      createSampleView(0U);
    }

    if (!isManaged()) {
      m_size = static_cast<int64t>(m_image->getMemoryInfo().size);

      if (!m_device->changeReportedMemory(-m_size)) {
        throw SwvkError("D3D9: Reporting out of memory from tracking.");
      }
    }
  }

  // Align faces to 16 bytes
  constexpr uint32t kFaceAlignment = 16U;

  for (UINT i = 0U; i < countSubresources(); ++i) {
    if (i % m_desc.mipLevels == 0U) {
      m_total_size = align(m_total_size, kFaceAlignment);
    }

    m_memory_offset[i]  = m_total_size;
    m_total_size       += static_cast<uint32t>(getSubresourceSize(i));
  }

  // Initialization is handled by D3D9Initializer
  if (m_map_mode != D3D9CommonTextureMapMode::kNone && m_desc.pool != D3DPOOL_DEFAULT) {
    ensureBufferExists(false);
  }
}

D3D9CommonTexture::~D3D9CommonTexture() {
  if (m_size != 0) {
    dakt::ignore = m_device->changeReportedMemory(m_size);
  }

  if (m_desc.pool == D3DPOOL_DEFAULT) {
    m_device->decrementLosableCounter();
  }
}

auto D3D9CommonTexture::getSubresourceFromIndex(VkImageAspectFlags aspect,
                                                UINT               subresource) const noexcept
  -> VkImageSubresource {
  return {
   .aspectMask = aspect,
   .mipLevel   = subresource % m_desc.mipLevels,
   .arrayLayer = subresource / m_desc.mipLevels,
  };
}

auto D3D9CommonTexture::normalizeTextureProperties(D3D9DeviceEx&          device,
                                                   D3DRESOURCETYPE        resourceType,
                                                   D3D9CommonTextureDesc& desc) -> HRESULT {
  const bool bExtended = device.isExtended();

  // Resources can't be created in D3DPOOL_MANAGED when using extended devices. Note that the
  // D3DPOOL value of 6 (kD3DPoolManagedEx) can be used.
  if (!isFormatAllowed(device, resourceType, desc)
      || (bExtended && desc.pool == D3DPOOL_MANAGED)
      || !isExtentAllowed(resourceType, desc)) {
    return D3DERR_INVALIDCALL;
  }

  VkSampleCountFlagBits sampleCount = VK_SAMPLE_COUNT_1_BIT;
  const HRESULT         Result      = checkSampleCount(device, resourceType, desc, sampleCount);

  if (FAILED(Result)) {
    return Result;
  }

  if (!isUsageAllowed(resourceType, desc) || !isFormatUsageAllowed(resourceType, desc, bExtended)) {
    return D3DERR_INVALIDCALL;
  }

  // Use the maximum possible mip level count if the supplied mip level count is either unspecified
  // (0) or invalid
  const uint32t MaxMipLevels =
    desc.multiSample <= D3DMULTISAMPLE_NONMASKABLE
      ? util::computeMipLevelCount(
          {.width = desc.width, .height = desc.height, .depth = desc.depth})
      : 1U;

  if ((desc.usage & D3DUSAGE_AUTOGENMIPMAP)
      != 0U
      || desc.mipLevels
      == 0U
      || desc.mipLevels
      > MaxMipLevels) {
    desc.mipLevels = MaxMipLevels;
  }

  if (desc.discard
      && (!isDepthStencilFormat(desc.format) || isLockableDepthStencilFormat(desc.format)))
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // A multisample RT/DS must not be lockable
  if (desc.isLockable && sampleCount > VK_SAMPLE_COUNT_1_BIT) {
    return D3DERR_INVALIDCALL;
  }

  // Offscreen plain surfaces don't allow D3DPOOL_MANAGED, all other surface creation functions
  // implicitly use D3DPOOL_DEFAULT
  if (resourceType == D3DRTYPE_SURFACE && desc.pool == D3DPOOL_MANAGED) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return D3D_OK;
}

auto D3D9CommonTexture::getData(UINT subresource) -> void* {
  if (m_imported_pointer != nullptr) [[unlikely]] {
    // Importing a pointer is only supported for regular 2D textures with 1 mip level
    return m_imported_pointer;
  }

  return m_buffer != nullptr ? m_buffer->mapPtr(m_memory_offset[subresource]) : nullptr;
}

auto D3D9CommonTexture::getDataBytes(UINT subresource) -> dakt::span<dakt::byte> {
  auto* pData = static_cast<dakt::byte*>(getData(subresource));

  if (pData == nullptr) {
    return {};
  }

  // The application only has to provide what the one subresource takes
  const VkDeviceSize Size = m_imported_pointer != nullptr
                              ? getSubresourceSize(subresource)
                              : m_buffer->info().size - m_memory_offset[subresource];
  return {pData, Size};
}

auto D3D9CommonTexture::ensureBufferExists(bool initialize) -> const Rc<SwvkBuffer>& {
  if (m_buffer != nullptr) [[likely]] {
    return m_buffer;
  }

  SwvkBufferCreateInfo info;
  info.size       = getTotalSize();
  info.usage      = VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                    | VK_BUFFER_USAGE_TRANSFER_DST_BIT
                    | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  info.stages     = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT;
  info.access     = VK_ACCESS_TRANSFER_READ_BIT
                    | VK_ACCESS_TRANSFER_WRITE_BIT
                    | VK_ACCESS_HOST_WRITE_BIT
                    | VK_ACCESS_HOST_READ_BIT;
  info.memoryKind = SwvkMemoryKind::kTextureCopy;

  if (m_mapping.conversionFormatInfo.formatType != D3D9ConversionFormat::kNone) {
    info.usage  |= VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
    info.stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  }

  constexpr VkMemoryPropertyFlags kMemoryFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                 | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                 | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

  m_buffer = m_device->getSwvkDevice()->createBuffer(info, kMemoryFlags);

  if (initialize) {
    // We only ever have one subresource with imported pointers
    const usize ImportedSize = m_imported_pointer != nullptr ? getSubresourceSize(0U) : 0U;

    if (ImportedSize != 0U) {
      dakt::memcpy(m_buffer->mapPtr(0U), m_imported_pointer, ImportedSize);
    }

    dakt::memset(m_buffer->mapPtr(ImportedSize), 0, m_total_size - ImportedSize);
  }

  return m_buffer;
}

auto D3D9CommonTexture::getSubresourceSize(UINT subresource) const -> VkDeviceSize {
  const SwvkFormatInfo& formatInfo  = getFormatInfo();

  VkExtent3D            blockSize   = formatInfo.blockSize;
  VkDeviceSize          elementSize = formatInfo.elementSize;

  if (formatInfo.flags.test(SwvkFormatFlag::kMultiPlane)) [[unlikely]] {
    // D3D9 doesn't allow specifying the plane when locking a texture. So the subsampled planes
    // inherit the pitch of the first plane. That means the size is the size of plane 0 * plane
    // count
    const SwvkPlaneFormatInfo& plane = formatInfo.planes[0];
    elementSize                      = plane.elementSize;
    blockSize = {.width = plane.blockSize.width, .height = plane.blockSize.height, .depth = 1U};
  }

  const VkExtent3D BlockCount = util::computeBlockCount(getExtentMip(subresource), blockSize);

  return dakt::min(getPlaneCount(), 2U)
         * align(elementSize * BlockCount.width, kRowAlignment)
         * BlockCount.height
         * BlockCount.depth;
}

auto D3D9CommonTexture::createPrimaryImage() const -> Rc<SwvkImage> {
  const bool bConverted = m_mapping.conversionFormatInfo.formatType != D3D9ConversionFormat::kNone;

  SwvkImageCreateInfo imageInfo;
  imageInfo.type        = getImageTypeFromResourceType(m_type);
  imageInfo.format      = m_mapping.conversionFormatInfo.format != VK_FORMAT_UNDEFINED
                            ? m_mapping.conversionFormatInfo.format
                            : m_mapping.format();
  imageInfo.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  imageInfo.extent      = getExtent();
  imageInfo.numLayers   = m_desc.arraySize;
  imageInfo.mipLevels   = m_desc.mipLevels;
  imageInfo.usage       = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  imageInfo.stages =
    VK_PIPELINE_STAGE_TRANSFER_BIT | m_device->getSwvkDevice()->getShaderPipelineStages();
  imageInfo.access =
    VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
  imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
  imageInfo.layout = VK_IMAGE_LAYOUT_GENERAL;
  imageInfo.shared = m_desc.isBackBuffer ? VK_TRUE : VK_FALSE;

  if (bConverted) {
    imageInfo.usage  |= VK_IMAGE_USAGE_STORAGE_BIT;
    imageInfo.stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    imageInfo.access |= VK_ACCESS_SHADER_WRITE_BIT;
    imageInfo.shared  = VK_TRUE;
  }

  // The description was checked before. The driver has to support what the application asks for,
  // even if the image gets a single sample in the end.
  if (FAILED(decodeMultiSampleType(
        m_desc.multiSample, m_desc.multisampleQuality, &imageInfo.sampleCount))) {
    return nullptr;
  }

  // The image must be marked as mutable if it can be reinterpreted by a view with a different
  // format. Depth-stencil formats cannot be reinterpreted in Vulkan, so we'll ignore those.
  const bool bColorFormat =
    (lookupFormatInfo(m_mapping.format())->aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) != 0U;

  if (isSrgbCompatible() && bColorFormat) {
    imageInfo.flags       |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    imageInfo.viewFormats  = m_mapping.formats;
  }

  if (!m_desc.isAttachmentOnly || (!isRenderTarget() && !isDepthStencil())) {
    imageInfo.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
  }

  // Are we an RT, need to gen mips or an offscreen plain surface?
  if (isRenderTarget() || isAutomaticMip()) {
    imageInfo.usage  |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    imageInfo.stages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    imageInfo.access |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  }

  if (isDepthStencil()) {
    imageInfo.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    imageInfo.stages |=
      VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    imageInfo.access |=
      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  }

  if (isCube()) {
    imageInfo.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
  }

  // Some image formats (i.e. the R32G32B32 ones) are only supported with linear tiling on most GPUs
  if (!checkImageSupport(imageInfo, VK_IMAGE_TILING_OPTIMAL)) {
    imageInfo.tiling = VK_IMAGE_TILING_LINEAR;
  }

  // We must keep LINEAR images in GENERAL layout, but we can choose a better layout for the image
  // based on how it is going to be used by the game.
  if (imageInfo.tiling == VK_IMAGE_TILING_OPTIMAL) {
    imageInfo.layout = optimizeLayout(imageInfo.usage);
  }

  // Check if we can actually create the image
  if (!checkImageSupport(imageInfo, imageInfo.tiling)) {
    return nullptr;
  }

  dakt::string debugName;

  if (m_device->getSwvkDevice()->debugFlags().test(SwvkDebugFlag::kMarkers)) [[unlikely]] {
    debugName           = str::format(resourceTypeName(m_type),
                                      " ",
                                      m_desc.format,
                                      " - ",
                                      imageInfo.extent.width,
                                      "x",
                                      imageInfo.extent.height,
                                      "x",
                                      imageInfo.extent.depth);
    imageInfo.debugName = debugName.c_str();
  }

  imageInfo.sampleCount = m_sample_count;
  return m_device->getSwvkDevice()->createImage(imageInfo, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

auto D3D9CommonTexture::determineSampleCount() const noexcept -> VkSampleCountFlagBits {
  VkSampleCountFlagBits result = VK_SAMPLE_COUNT_1_BIT;

  if (!m_device->hasSingleSamples()) {
    // The description was checked before
    dakt::ignore = decodeMultiSampleType(m_desc.multiSample, m_desc.multisampleQuality, &result);
  }

  return result;
}

auto D3D9CommonTexture::determineShadowState() const noexcept -> bool {
  // These depth formats are fetched without a comparison
  return isDepthFormat(m_desc.format)
         && m_desc.format
         != D3D9Format::kINTZ
         && m_desc.format
         != D3D9Format::kDF16
         && m_desc.format
         != D3D9Format::kDF24;
}

auto D3D9CommonTexture::determineFetch4Compatibility() const noexcept -> bool {
  constexpr auto kSingleChannelFormats = dakt::to_array<D3D9Format>({
   D3D9Format::kINTZ,
   D3D9Format::kDF16,
   D3D9Format::kDF24,
   D3D9Format::kR16F,
   D3D9Format::kR32F,
   D3D9Format::kA8,
   D3D9Format::kL8,
   D3D9Format::kL16,
  });

  return dakt::ranges::contains(kSingleChannelFormats, m_desc.format);
}

auto D3D9CommonTexture::checkImageSupport(const SwvkImageCreateInfo& imageInfo,
                                          VkImageTiling              tiling) const -> bool {
  const dakt::optional<SwvkFormatLimits> Limits = m_device->getSwvkDevice()->getFormatLimits({
   .format = imageInfo.format,
   .type   = imageInfo.type,
   .tiling = tiling,
   .usage  = imageInfo.usage,
   .flags  = imageInfo.flags,
  });

  return Limits
         && imageInfo.extent.width
         <= Limits->maxExtent.width
         && imageInfo.extent.height
         <= Limits->maxExtent.height
         && imageInfo.extent.depth
         <= Limits->maxExtent.depth
         && imageInfo.numLayers
         <= Limits->maxArrayLayers
         && imageInfo.mipLevels
         <= Limits->maxMipLevels
         && (imageInfo.sampleCount & Limits->sampleCounts)
         != 0U;
}

auto D3D9CommonTexture::getImageTypeFromResourceType(D3DRESOURCETYPE type) -> VkImageType {
  switch (type) {
    case D3DRTYPE_SURFACE:
    case D3DRTYPE_TEXTURE:
    case D3DRTYPE_CUBETEXTURE  : return VK_IMAGE_TYPE_2D;
    case D3DRTYPE_VOLUMETEXTURE: return VK_IMAGE_TYPE_3D;
    default                    : throw SwvkError("D3D9CommonTexture: Unhandled resource type");
  }
}

auto D3D9CommonTexture::getImageViewTypeFromResourceType(D3DRESOURCETYPE type, UINT layer)
  -> VkImageViewType {
  switch (type) {
    case D3DRTYPE_SURFACE:
    case D3DRTYPE_TEXTURE      : return VK_IMAGE_VIEW_TYPE_2D;
    case D3DRTYPE_VOLUMETEXTURE: return VK_IMAGE_VIEW_TYPE_3D;
    case D3DRTYPE_CUBETEXTURE:
      return layer == kAllLayers ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
    default: throw SwvkError("D3D9CommonTexture: Unhandled resource type");
  }
}

auto D3D9CommonTexture::optimizeLayout(VkImageUsageFlags usage) noexcept -> VkImageLayout {
  // Filter out unnecessary flags. Transfer operations are handled by the backend in a transparent
  // manner. Feedback loops are handled by hazard tracking.
  constexpr VkImageUsageFlags kIgnored  = VK_IMAGE_USAGE_TRANSFER_DST_BIT
                                          | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                                          | VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
  usage                                &= ~kIgnored;

  // Storage images require GENERAL
  if ((usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0U) {
    return VK_IMAGE_LAYOUT_GENERAL;
  }

  // If the image is used only as an attachment, we never have to transform the image back to a
  // different layout
  if (usage == VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) {
    return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  }

  if (usage == VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) {
    return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  }

  // Fall back to GENERAL if the image is not shader-readable
  if ((usage & VK_IMAGE_USAGE_SAMPLED_BIT) == 0U) {
    return VK_IMAGE_LAYOUT_GENERAL;
  }

  // Otherwise, pick a layout that can be used for reading. Use
  // DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL for a DS texture so it can be used as DS and sampled
  // at the same time without transitioning.
  return (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U
           ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL
           : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

auto D3D9CommonTexture::determineMapMode() const noexcept -> D3D9CommonTextureMapMode {
  if (isNull()) {
    return D3D9CommonTextureMapMode::kNone;
  }

  if (m_desc.pool == D3DPOOL_SYSTEMMEM || m_desc.pool == D3DPOOL_SCRATCH) {
    return D3D9CommonTextureMapMode::kSystemMem;
  }

  return D3D9CommonTextureMapMode::kBacked;
}

auto D3D9CommonTexture::createView(UINT              layer,
                                   UINT              lod,
                                   VkImageUsageFlags usage,
                                   VkImageLayout     layout,
                                   bool              isSrgb) -> Rc<SwvkImageView> {
  const D3D9ConversionFormatInfo& conversion = m_mapping.conversionFormatInfo;
  constexpr VkImageUsageFlags     kAttachments =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

  const bool       bDepthStencil = (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U;

  SwvkImageViewKey viewInfo;
  viewInfo.format            = conversion.format != VK_FORMAT_UNDEFINED
                                 ? pickSrgb(conversion.format, conversion.formatSrgb, isSrgb)
                                 : pickSrgb(m_mapping.format(), m_mapping.formatSrgb(), isSrgb);
  viewInfo.layout            = layout;
  viewInfo.aspects           = lookupFormatInfo(viewInfo.format)->aspectMask;
  viewInfo.usage             = usage;
  viewInfo.viewType          = getImageViewTypeFromResourceType(m_type, layer);
  viewInfo.allowTypeMismatch = (usage & VK_IMAGE_USAGE_SAMPLED_BIT) == 0U ? VK_TRUE : VK_FALSE;
  viewInfo.mipIndex          = static_cast<uint8t>(lod);
  viewInfo.mipCount          = static_cast<uint8t>(m_desc.mipLevels - lod);
  viewInfo.layerIndex        = layer == kAllLayers ? uint16t{0U} : static_cast<uint16t>(layer);
  viewInfo.layerCount = layer == kAllLayers ? static_cast<uint16t>(m_desc.arraySize) : uint16t{1U};
  viewInfo.packedSwizzle = SwvkImageViewKey::packSwizzle(m_mapping.swizzle);

  // Remove the stencil aspect if we are trying to create a regular image view of a depth stencil
  // format
  if (!bDepthStencil) {
    viewInfo.aspects &= ~static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_STENCIL_BIT);
  }

  if ((usage & kAttachments) != 0U) {
    viewInfo.mipCount = 1U;
  }

  // Remove swizzle on depth views
  if (bDepthStencil) {
    viewInfo.packedSwizzle = 0U;
  }

  // Create the underlying image view object
  return m_image->createView(viewInfo);
}

void D3D9CommonTexture::preLoadAll() {
  if (!isManaged()) {
    return;
  }

  const auto Lock = m_device->lockDevice();
  m_device->uploadManagedTexture(*this);
  m_device->markTextureUploaded(*this);
}

void D3D9CommonTexture::preLoadSubresource(UINT subresource) {
  if (!isManaged()) {
    return;
  }

  const auto Lock = m_device->lockDevice();

  if (needsUpload(subresource)) {
    m_device->flushImage(*this, subresource);
    setNeedsUpload(subresource, false);

    if (!needsAnyUpload()) {
      m_device->markTextureUploaded(*this);
    }
  }
}

void D3D9CommonTexture::createSampleView(UINT lod) {
  // This will be a no-op for SYSTEMMEM types given we don't expose the cap to allow texturing with
  // them.
  if (m_map_mode == D3D9CommonTextureMapMode::kSystemMem) [[unlikely]] {
    return;
  }

  // The backend will ignore the view layout anyway for images that have GENERAL (or FEEDBACK_LOOP)
  // as their layout. This will always be the case for images that can be sampled. So just pick
  // UNDEFINED here.
  //
  // We default to DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL for DS images that can be sampled. The
  // backend defaults to DS_READ_ONLY, so we need to set the layout explicitly.
  const VkImageLayout Layout = isDepthStencil()
                                 ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL
                                 : VK_IMAGE_LAYOUT_UNDEFINED;

  m_sample_view.color = createView(kAllLayers, lod, VK_IMAGE_USAGE_SAMPLED_BIT, Layout, false);

  if (isSrgbCompatible()) {
    m_sample_view.srgb = createView(kAllLayers, lod, VK_IMAGE_USAGE_SAMPLED_BIT, Layout, true);
  }
}

auto D3D9CommonTexture::getBufferSlice(UINT subresource) -> SwvkBufferSlice {
  return {m_buffer, m_memory_offset[subresource], getSubresourceSize(subresource)};
}

auto D3D9CommonTexture::getFormatInfo() const -> const SwvkFormatInfo& {
  return m_mapping.isValid() ? *lookupFormatInfo(m_mapping.format())
                             : *m_device->getAdapter().getUnsupportedFormatInfo(m_desc.format);
}

auto D3D9CommonTexture::getPlaneCount() const -> uint32t {
  return vk::getPlaneCount(getFormatInfo().aspectMask);
}

void D3D9CommonTexture::copyBufferToImportedPointer() {
  // Implementing this with VK_EXT_external_memory_host was not feasible due to its alignment
  // requirements.
  if (m_imported_pointer == nullptr || m_buffer == nullptr) [[likely]] {
    return;
  }

  // We only ever have one subresource with imported pointers
  dakt::memcpy(m_imported_pointer, m_buffer->mapPtr(0U), getSubresourceSize(0U));
}

DAKTLIB_END_NAMESPACE_SWVK
