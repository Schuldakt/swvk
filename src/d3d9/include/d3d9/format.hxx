/// @file format.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Direct3D 9 formats and the Vulkan formats they map to
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_FORMAT_HXX
#define SWVK_D3D9_FORMAT_HXX

#include <core/config>

#include <array>
#include <ostream>

#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/format.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Packs four characters into a format code, the first one in the lowest byte
[[nodiscard]] constexpr auto makeFourCc(char c0, char c1, char c2, char c3) noexcept -> uint32t {
  const auto Byte = [](char character, uint32t index) noexcept -> uint32t {
    return uint32t{static_cast<uint8t>(character)} << (index * bit::kBitsPerByte);
  };

  return Byte(c0, 0U) | Byte(c1, 1U) | Byte(c2, 2U) | Byte(c3, 3U);
}

/// @brief Formats. Same values as @c D3DFORMAT, which lacks the driver-specific ones.
enum class D3D9Format : uint32t {
  kUnknown           = 0U,

  kR8G8B8            = 20U,
  kA8R8G8B8          = 21U,
  kX8R8G8B8          = 22U,
  kR5G6B5            = 23U,
  kX1R5G5B5          = 24U,
  kA1R5G5B5          = 25U,
  kA4R4G4B4          = 26U,
  kR3G3B2            = 27U,
  kA8                = 28U,
  kA8R3G3B2          = 29U,
  kX4R4G4B4          = 30U,
  kA2B10G10R10       = 31U,
  kA8B8G8R8          = 32U,
  kX8B8G8R8          = 33U,
  kG16R16            = 34U,
  kA2R10G10B10       = 35U,
  kA16B16G16R16      = 36U,
  kA8P8              = 40U,
  kP8                = 41U,
  kL8                = 50U,
  kA8L8              = 51U,
  kA4L4              = 52U,
  kV8U8              = 60U,
  kL6V5U5            = 61U,
  kX8L8V8U8          = 62U,
  kQ8W8V8U8          = 63U,
  kV16U16            = 64U,
  kW11V11U10         = 65U,
  kA2W10V10U10       = 67U,
  kUYVY              = makeFourCc('U', 'Y', 'V', 'Y'),
  kR8G8B8G8          = makeFourCc('R', 'G', 'B', 'G'),
  kYUY2              = makeFourCc('Y', 'U', 'Y', '2'),
  kG8R8G8B8          = makeFourCc('G', 'R', 'G', 'B'),
  kDXT1              = makeFourCc('D', 'X', 'T', '1'),
  kDXT2              = makeFourCc('D', 'X', 'T', '2'),
  kDXT3              = makeFourCc('D', 'X', 'T', '3'),
  kDXT4              = makeFourCc('D', 'X', 'T', '4'),
  kDXT5              = makeFourCc('D', 'X', 'T', '5'),
  kD16Lockable       = 70U,
  kD32               = 71U,
  kD15S1             = 73U,
  kD24S8             = 75U,
  kD24X8             = 77U,
  kD24X4S4           = 79U,
  kD16               = 80U,
  kD32FLockable      = 82U,
  kD24FS8            = 83U,
  kD32Lockable       = 84U,
  kS8Lockable        = 85U,
  kL16               = 81U,
  kVertexData        = 100U,
  kIndex16           = 101U,
  kIndex32           = 102U,
  kQ16W16V16U16      = 110U,
  kMulti2Argb8       = makeFourCc('M', 'E', 'T', '1'),
  kR16F              = 111U,
  kG16R16F           = 112U,
  kA16B16G16R16F     = 113U,
  kR32F              = 114U,
  kG32R32F           = 115U,
  kA32B32G32R32F     = 116U,
  kCxV8U8            = 117U,
  kA1                = 118U,
  kA2B10G10R10XrBias = 119U,
  kBinaryBuffer      = 199U,

  // Driver Hacks / Unofficial Formats
  kATI1              = makeFourCc('A', 'T', 'I', '1'),
  kATI2              = makeFourCc('A', 'T', 'I', '2'),
  kINST              = makeFourCc('I', 'N', 'S', 'T'),
  kDF24              = makeFourCc('D', 'F', '2', '4'),
  kDF16              = makeFourCc('D', 'F', '1', '6'),
  kNullFormat        = makeFourCc('N', 'U', 'L', 'L'),
  kGET4              = makeFourCc('G', 'E', 'T', '4'),
  kGET1              = makeFourCc('G', 'E', 'T', '1'),
  kNVDB              = makeFourCc('N', 'V', 'D', 'B'),
  kA2M1              = makeFourCc('A', '2', 'M', '1'),
  kA2M0              = makeFourCc('A', '2', 'M', '0'),
  kATOC              = makeFourCc('A', 'T', 'O', 'C'),
  kINTZ              = makeFourCc('I', 'N', 'T', 'Z'),
  kRAWZ              = makeFourCc('R', 'A', 'W', 'Z'),
  kRESZ              = makeFourCc('R', 'E', 'S', 'Z'),

  kNV11              = makeFourCc('N', 'V', '1', '1'),
  kNV12              = makeFourCc('N', 'V', '1', '2'),
  kP010              = makeFourCc('P', '0', '1', '0'), ///< Same as NV12 but 10 bit
  kP016              = makeFourCc('P', '0', '1', '6'), ///< Same as NV12 but 16 bit
  kY210              = makeFourCc('Y', '2', '1', '0'),
  kY216              = makeFourCc('Y', '2', '1', '6'),
  kY410              = makeFourCc('Y', '4', '1', '0'),
  kAYUV              = makeFourCc('A', 'Y', 'U', 'V'),
  kYV12              = makeFourCc('Y', 'V', '1', '2'),
  kOpaque420         = makeFourCc('4', '2', '0', 'O'),

  // Not supported but exist
  kAI44              = makeFourCc('A', 'I', '4', '4'),
  kIA44              = makeFourCc('I', 'A', '4', '4'),
  kCENT              = makeFourCc('C', 'E', 'N', 'T'),
  kR2VB              = makeFourCc('R', '2', 'V', 'B'),
  kCOPM              = makeFourCc('C', 'O', 'P', 'M'),
  kSSAA              = makeFourCc('S', 'S', 'A', 'A'),
  kNVCS              = makeFourCc('N', 'V', 'C', 'S'),
  kNVHS              = makeFourCc('N', 'V', 'H', 'S'),
  kNVHU              = makeFourCc('N', 'V', 'H', 'U'),

  kEXT1              = makeFourCc('E', 'X', 'T', '1'),
  kFXT1              = makeFourCc('F', 'X', 'T', '1'),
  kGXT1              = makeFourCc('G', 'X', 'T', '1'),
  kHXT1              = makeFourCc('H', 'X', 'T', '1'),
  kAL16              = makeFourCc('A', 'L', '1', '6'),
  kAR16              = makeFourCc('A', 'R', '1', '6'),
  kR16               = makeFourCc(' ', 'R', '1', '6'),
  kL16FourCc         = makeFourCc(' ', 'L', '1', '6'),
};

[[nodiscard]] constexpr auto enumerateFormat(D3DFORMAT format) noexcept -> D3D9Format {
  return static_cast<D3D9Format>(format);
}

/// @brief Writes the name of a format, such as @c D3D9Format::A8R8G8B8, or its value as a number
///
/// Defined with the other names, in names.cxx.
auto operator<<(dakt::ostream& os, D3D9Format e) -> dakt::ostream&;

/// @brief Formats that have to be converted by a compute shader when an image is uploaded
enum class D3D9ConversionFormat : uint8t {
  kNone = 0,
  kYuy2,
  kUyvy,
  kL6V5U5,
  kX8L8V8U8,
  kA2W10V10U10,
  kW11V11U10,
  kNv12,
  kYv12,
};

/// @brief Number of values of @ref D3D9ConversionFormat, including @c kNone
inline constexpr usize kD3D9ConversionFormatCount = 9U;

/// @brief The conversion a format needs, and the format that it results in
struct D3D9ConversionFormatInfo {
    D3D9ConversionFormat formatType = D3D9ConversionFormat::kNone;
    VkFormat             format     = VK_FORMAT_UNDEFINED;
    VkFormat             formatSrgb = VK_FORMAT_UNDEFINED;
};

/// @brief Size in pixels that the dimensions of an image have to be a multiple of, 0 for any
struct D3D9FormatBlockSize {
    uint8t width  = 0U;
    uint8t height = 0U;
    uint8t depth  = 0U;
};

/// @brief Format mapping
///
/// Maps a D3D9 format to a set of Vulkan formats.
struct D3D9VkFormatMapping {
    /// The corresponding format, then the corresponding sRGB format. Contiguous so that both can
    /// be passed to Vulkan as the list of view formats.
    dakt::array<VkFormat, 2> formats = {VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED};
    /// Defined aspects for the color format
    VkImageAspectFlags aspect        = 0U;
    /// Color component swizzle
    VkComponentMapping swizzle       = {
     .r = VK_COMPONENT_SWIZZLE_IDENTITY,
     .g = VK_COMPONENT_SWIZZLE_IDENTITY,
     .b = VK_COMPONENT_SWIZZLE_IDENTITY,
     .a = VK_COMPONENT_SWIZZLE_IDENTITY,
    };
    D3D9ConversionFormatInfo     conversionFormatInfo = {};

    [[nodiscard]] constexpr auto format() const noexcept -> VkFormat { return formats[0]; }
    [[nodiscard]] constexpr auto formatSrgb() const noexcept -> VkFormat { return formats[1]; }

    [[nodiscard]] constexpr auto isValid() const noexcept -> bool {
      return format() != VK_FORMAT_UNDEFINED;
    }
};

/// @brief Maps a format without regard to what the adapter supports
/// @returns The mapping, which is not valid for unsupported formats
[[nodiscard]] auto convertFormatUnfixed(D3D9Format format) -> D3D9VkFormatMapping;

/// @brief Queries the block size of formats that require some form of alignment
[[nodiscard]] auto getFormatAlignedBlockSize(D3D9Format format) noexcept -> D3D9FormatBlockSize;

/// @brief Format table
///
/// Initializes a format table for a specific device and provides methods to look up formats.
class D3D9VkFormatTable {

  public:
    /// @param adapter Adapter to query format support from
    /// @param vendorId PCI vendor ID that is reported to the application, which may differ from
    ///                 the one of the adapter
    /// @param isExtended Whether the interface is a D3D9Ex one
    /// @param options Frontend options
    D3D9VkFormatTable(const SwvkAdapter& adapter,
                      uint32t            vendorId,
                      bool               isExtended,
                      const D3D9Options& options);

    /// @brief Retrieves info for a given D3D9 format
    /// @param format The D3D9 format to look up
    /// @returns Format info
    [[nodiscard]] auto getFormatMapping(D3D9Format format) const -> D3D9VkFormatMapping;

    /// @brief Retrieves format info for unsupported formats
    /// @param format The D3D9 format to look up
    /// @returns Format info, with an element size of 0 for formats that are not known. Never
    ///          @c nullptr.
    [[nodiscard]] auto getUnsupportedFormatInfo(D3D9Format format) const noexcept
      -> const SwvkFormatInfo*;

  private:
    bool m_is_extended;

    bool m_d24s8_support;
    bool m_d16s8_support;

    bool m_df_support;
    bool m_x4r4g4b4_support;
    bool m_d16_lockable_support;

    bool m_d32f_lockable_support;
    bool m_d24fs8_support;

    /// @returns Whether the vendor or an option rules out a format that has a mapping
    [[nodiscard]] auto isDisabled(D3D9Format format) const noexcept -> bool;
};

[[nodiscard]] constexpr auto isFourCcFormat(D3D9Format format) noexcept -> bool {
  // kBinaryBuffer is the largest non-FOURCC format
  return format > D3D9Format::kBinaryBuffer;
}

/// @returns Whether a format is a FOURCC that Direct3D 9 itself does not define
[[nodiscard]] constexpr auto isVendorFormat(D3D9Format format) noexcept -> bool {
  switch (format) {
    case D3D9Format::kMulti2Argb8:
    case D3D9Format::kUYVY:
    case D3D9Format::kR8G8B8G8:
    case D3D9Format::kYUY2:
    case D3D9Format::kG8R8G8B8:
    case D3D9Format::kDXT1:
    case D3D9Format::kDXT2:
    case D3D9Format::kDXT3:
    case D3D9Format::kDXT4:
    case D3D9Format::kDXT5       : return false;
    default                      : return isFourCcFormat(format);
  }
}

[[nodiscard]] constexpr auto isDxtFormat(D3D9Format format) noexcept -> bool {
  switch (format) {
    case D3D9Format::kDXT1:
    case D3D9Format::kDXT2:
    case D3D9Format::kDXT3:
    case D3D9Format::kDXT4:
    case D3D9Format::kDXT5: return true;
    default               : return false;
  }
}

/// @brief Checks whether @c IDirect3DSurface9::GetDC works on a format
///
/// The documentation lists R5G6B5, X1R5G5B5, R8G8B8, and X8R8G8B8 only. However, the equivalent
/// formats A1R5G5B5 and A8R8G8B8 are also supported.
[[nodiscard]] constexpr auto isSurfaceGetDcCompatibleFormat(D3D9Format format) noexcept -> bool {
  switch (format) {
    case D3D9Format::kR5G6B5:
    case D3D9Format::kX1R5G5B5:
    case D3D9Format::kA1R5G5B5:
    case D3D9Format::kR8G8B8:
    case D3D9Format::kX8R8G8B8:
    case D3D9Format::kA8R8G8B8: return true;
    default                   : return false;
  }
}

[[nodiscard]] constexpr auto isDepthFormat(D3D9Format format) noexcept -> bool {
  switch (format) {
    case D3D9Format::kD16Lockable:
    case D3D9Format::kD32:
    case D3D9Format::kD15S1:
    case D3D9Format::kD24S8:
    case D3D9Format::kD24X8:
    case D3D9Format::kD24X4S4:
    case D3D9Format::kD16:
    case D3D9Format::kD32FLockable:
    case D3D9Format::kD24FS8:
    case D3D9Format::kD32Lockable:
    case D3D9Format::kDF16:
    case D3D9Format::kDF24:
    case D3D9Format::kINTZ        : return true;
    default                       : return false;
  }
}

[[nodiscard]] constexpr auto isDepthStencilFormat(D3D9Format format) noexcept -> bool {
  return isDepthFormat(format) || format == D3D9Format::kS8Lockable;
}

[[nodiscard]] constexpr auto isLockableDepthStencilFormat(D3D9Format format) noexcept -> bool {
  switch (format) {
    case D3D9Format::kS8Lockable:
    case D3D9Format::kD16Lockable:
    case D3D9Format::kD32Lockable:
    case D3D9Format::kD32FLockable: return true;
    default                       : return false;
  }
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_FORMAT_HXX
