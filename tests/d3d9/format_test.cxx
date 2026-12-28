/// @file format_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the format table against upstream, entry by entry
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <initializer_list>
#include <string_view>

#include <config/config.hxx>
#include <d3d9/format.hxx>
#include <d3d9/format_table.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/instance.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using enum D3D9Format;

constexpr auto kNoVendor = uint32t{0U};
constexpr auto kAmd      = static_cast<uint32t>(SwvkGpuVendor::kAmd);
constexpr auto kNvidia   = static_cast<uint32t>(SwvkGpuVendor::kNvidia);
constexpr auto kIntel    = static_cast<uint32t>(SwvkGpuVendor::kIntel);

constexpr auto sameSwizzle(const VkComponentMapping& a, const VkComponentMapping& b) -> bool {
  return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

/// @returns Whether a mapping is the one upstream has for a format
auto matches(const D3D9VkFormatMapping& mapping, const test::FormatRow& row) -> bool {
  return mapping.format()
         == row.linear
         && mapping.formatSrgb()
         == row.srgb
         && mapping.aspect
         == row.aspect
         && sameSwizzle(mapping.swizzle, row.swizzle)
         && mapping.conversionFormatInfo.formatType
         == row.conversion
         && mapping.conversionFormatInfo.format
         == row.conversionTarget
         && mapping.conversionFormatInfo.formatSrgb
         == VK_FORMAT_UNDEFINED
         && mapping.isValid()
         == (row.linear != VK_FORMAT_UNDEFINED);
}

/// @brief Checks a predicate on every format
/// @param expected The formats for which it is true
template <typename Fn>
void checkPredicate(test::Checker&                     checker,
                    const Fn&                          predicate,
                    dakt::initializer_list<D3D9Format> expected,
                    dakt::string_view                  what) {
  for (const test::FormatRow& row : test::kFormatRows) {
    checker.check(predicate(row.format) == dakt::ranges::contains(expected, row.format), what);
  }
}

void checkTable(test::Checker& checker) {
  constexpr uint32t kUnlisted = 1'000U;

  for (const test::FormatRow& row : test::kFormatRows) {
    checker.check(static_cast<uint32t>(row.format) == row.value, "value of an enumerator");
    checker.check(matches(convertFormatUnfixed(row.format), row), "mapping of a format");
  }

  checker.check(!convertFormatUnfixed(dakt::bit_cast<D3D9Format>(kUnlisted)).isValid(),
                "a value that is not a format");
  checker.check(enumerateFormat(D3DFMT_DXT5) == kDXT5 && enumerateFormat(D3DFMT_D24S8) == kD24S8,
                "D3DFORMAT values convert");
  checker.check(static_cast<usize>(D3D9ConversionFormat::kYv12) + 1U == kD3D9ConversionFormatCount,
                "number of conversions");
}

void checkPredicates(test::Checker& checker) {
  checkPredicate(checker, &isDxtFormat, {kDXT1, kDXT2, kDXT3, kDXT4, kDXT5}, "isDxtFormat");
  checkPredicate(checker,
                 &isSurfaceGetDcCompatibleFormat,
                 {kR5G6B5, kX1R5G5B5, kA1R5G5B5, kR8G8B8, kX8R8G8B8, kA8R8G8B8},
                 "isSurfaceGetDcCompatibleFormat");
  checkPredicate(checker,
                 &isDepthFormat,
                 {kD16Lockable,
                  kD32,
                  kD15S1,
                  kD24S8,
                  kD24X8,
                  kD24X4S4,
                  kD16,
                  kD32FLockable,
                  kD24FS8,
                  kD32Lockable,
                  kDF16,
                  kDF24,
                  kINTZ},
                 "isDepthFormat");
  checkPredicate(checker,
                 &isLockableDepthStencilFormat,
                 {kS8Lockable, kD16Lockable, kD32Lockable, kD32FLockable},
                 "isLockableDepthStencilFormat");

  for (const test::FormatRow& row : test::kFormatRows) {
    constexpr uint32t kLastPlainFormat = 199U;

    const bool        bFourCc          = row.value > kLastPlainFormat;
    const bool        bDefined         = dakt::ranges::contains(
      dakt::to_array({kMulti2Argb8, kUYVY, kR8G8B8G8, kYUY2, kG8R8G8B8}), row.format);

    checker.check(isDepthStencilFormat(row.format)
                    == (isDepthFormat(row.format) || row.format == kS8Lockable),
                  "isDepthStencilFormat");
    checker.check(isFourCcFormat(row.format) == bFourCc, "isFourCcFormat");
    checker.check(isVendorFormat(row.format) == (bFourCc && !bDefined && !isDxtFormat(row.format)),
                  "isVendorFormat");
  }
}

void checkBlockSizes(test::Checker& checker) {
  constexpr uint8t kDxtSize = 4U;

  for (const test::FormatRow& row : test::kFormatRows) {
    const D3D9FormatBlockSize Size = getFormatAlignedBlockSize(row.format);

    if (isDxtFormat(row.format) || row.format == kATI1 || row.format == kATI2) {
      checker.check(Size.width == kDxtSize && Size.height == kDxtSize && Size.depth == 1U,
                    "block-compressed formats have blocks of 4 by 4");
    } else if (row.format == kYUY2 || row.format == kUYVY) {
      checker.check(Size.width == 2U && Size.height == 1U && Size.depth == 1U,
                    "packed video formats have blocks of 2 by 1");
    } else {
      checker.check(Size.width == 0U && Size.height == 0U && Size.depth == 0U, "no block size");
    }
  }
}

/// @brief The depth-stencil formats that the fake driver supports in this test
struct DepthSupport {
    bool d24s8  = false;
    bool d16s8  = false;
    /// Whether the support is for linear images
    bool linear = false;
};

auto depthSupport() -> DepthSupport& {
  static DepthSupport support;
  return support;
}

VKAPI_ATTR void VKAPI_CALL getFormatProperties(VkPhysicalDevice /*handle*/,
                                               VkFormat             format,
                                               VkFormatProperties2* out) {
  const DepthSupport Support          = depthSupport();
  const bool         bSupported       = (format == VK_FORMAT_D24_UNORM_S8_UINT && Support.d24s8)
                                        || (format == VK_FORMAT_D16_UNORM_S8_UINT && Support.d16s8);

  // One of the two features alone is not enough
  const VkFormatFeatureFlags2 Partial = VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT;
  const VkFormatFeatureFlags2 Full    = Partial | VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT;

  for (auto* pItem = static_cast<VkBaseOutStructure*>(out->pNext); pItem != nullptr;
       pItem       = pItem->pNext) {
    if (pItem->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
      auto& properties = *static_cast<VkFormatProperties3*>(static_cast<void*>(pItem));
      properties.optimalTilingFeatures = bSupported && !Support.linear ? Full : Partial;
      properties.linearTilingFeatures  = bSupported && Support.linear ? Full : Partial;
      properties.bufferFeatures        = 0U;
    }
  }
}

/// @brief The fake driver, with the format support of this test
VKAPI_ATTR auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  if (dakt::string_view(name).starts_with("vkGetPhysicalDeviceFormatProperties2")) {
    return util::functionCast<PFN_vkVoidFunction>(&getFormatProperties);
  }

  return test::fake::getInstanceProcAddr(instance, name);
}

/// @brief Creates format tables for a device
class TableFactory {

  public:
    TableFactory()
        : m_instance(
            makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &getInstanceProcAddr)) {}

    [[nodiscard]] auto create(DepthSupport       support,
                              uint32t            vendorId,
                              bool               isExtended = false,
                              const D3D9Options& options    = D3D9Options(nullptr, Config())) const
      -> D3D9VkFormatTable {
      depthSupport() = support;
      return {*m_instance->enumAdapters(0U), vendorId, isExtended, options};
    }

  private:
    Rc<SwvkInstance> m_instance;
};

constexpr DepthSupport kFullSupport = {.d24s8 = true, .d16s8 = true};

/// @brief Checks which formats a table leaves out
/// @param removed The formats that are not valid although they have a mapping
void checkRemoved(test::Checker&                     checker,
                  const D3D9VkFormatTable&           table,
                  dakt::initializer_list<D3D9Format> removed,
                  dakt::string_view                  what) {
  for (const test::FormatRow& row : test::kFormatRows) {
    const D3D9VkFormatMapping Mapping = table.getFormatMapping(row.format);

    if (dakt::ranges::contains(removed, row.format)) {
      checker.check(!Mapping.isValid() && Mapping.aspect == 0U, what);
    } else {
      checker.check(matches(Mapping, row), what);
    }
  }
}

void checkVendors(test::Checker& checker, const TableFactory& factory) {
  checkRemoved(checker, factory.create(kFullSupport, kAmd), {kW11V11U10, kD24FS8}, "AMD");
  checkRemoved(checker,
               factory.create(kFullSupport, kNvidia),
               {kW11V11U10, kD24FS8, kD16Lockable, kDF16, kDF24},
               "Nvidia");
  checkRemoved(checker,
               factory.create(kFullSupport, kIntel),
               {kW11V11U10, kD16Lockable, kD32FLockable},
               "Intel");
  checkRemoved(checker,
               factory.create(kFullSupport, kNoVendor),
               {kW11V11U10, kD16Lockable, kD24FS8},
               "other vendors");

  D3D9Options options(nullptr, Config());
  options.supportDfFormats = false;
  options.supportX4R4G4B4  = false;
  checkRemoved(checker,
               factory.create(kFullSupport, kAmd, false, options),
               {kW11V11U10, kD24FS8, kDF16, kDF24, kX4R4G4B4},
               "formats turned off by options");
}

void checkDepthFallback(test::Checker& checker, const TableFactory& factory) {
  const auto Is = [](const D3D9VkFormatTable& table, D3D9Format format, VkFormat expected) -> bool {
    return table.getFormatMapping(format).format() == expected;
  };

  const auto FallsBack = [&Is](const D3D9VkFormatTable& table) -> bool {
    return Is(table, kD24S8, VK_FORMAT_D32_SFLOAT_S8_UINT)
           && Is(table, kINTZ, VK_FORMAT_D32_SFLOAT_S8_UINT)
           && Is(table, kD24X8, VK_FORMAT_D32_SFLOAT)
           && Is(table, kDF24, VK_FORMAT_D32_SFLOAT)
           && Is(table, kD16, VK_FORMAT_D16_UNORM);
  };

  checker.check(FallsBack(factory.create({}, kAmd)), "no 24-bit depth: 32-bit formats");
  checker.check(FallsBack(factory.create({.d16s8 = true}, kAmd)), "the same with D16S8 support");
  checker.check(Is(factory.create({.d24s8 = true}, kAmd), kD24S8, VK_FORMAT_D24_UNORM_S8_UINT),
                "24-bit depth without D16S8 support");
  checker.check(
    Is(factory.create({.d24s8 = true, .linear = true}, kAmd), kD24S8, VK_FORMAT_D24_UNORM_S8_UINT),
    "support for linear images counts");

  D3D9Options options(nullptr, Config());
  options.useD32forD24 = true;
  checker.check(FallsBack(factory.create(kFullSupport, kAmd, false, options)), "useD32forD24");
}

void checkUnsupportedInfo(test::Checker& checker, const TableFactory& factory) {
  /// @brief A format without a Vulkan counterpart
  struct Row {
      D3D9Format         format   = kUnknown;
      VkDeviceSize       size     = 0U;
      VkImageAspectFlags aspect   = 0U;
      bool               extended = false;
  };

  // Transcribed from GetUnsupportedFormatInfo
  static constexpr auto kRows = dakt::to_array<Row>({
   {.format = kR8G8B8, .size = 3U, .aspect = VK_IMAGE_ASPECT_COLOR_BIT},
   {.format = kR3G3B2, .size = 1U, .aspect = VK_IMAGE_ASPECT_COLOR_BIT},
   {.format = kX4R4G4B4, .size = 2U, .aspect = VK_IMAGE_ASPECT_COLOR_BIT},
   {.format = kA8R3G3B2, .size = 2U, .aspect = VK_IMAGE_ASPECT_COLOR_BIT},
   {.format = kA8P8, .size = 2U, .aspect = VK_IMAGE_ASPECT_COLOR_BIT},
   {.format = kP8, .size = 1U, .aspect = VK_IMAGE_ASPECT_COLOR_BIT},
   {.format = kW11V11U10, .size = 4U, .aspect = VK_IMAGE_ASPECT_COLOR_BIT},
   {.format = kCxV8U8, .size = 2U, .aspect = VK_IMAGE_ASPECT_COLOR_BIT},
   {.format = kD16Lockable, .size = 2U, .aspect = VK_IMAGE_ASPECT_DEPTH_BIT},
   {.format = kD32FLockable, .size = 4U, .aspect = VK_IMAGE_ASPECT_DEPTH_BIT},
   {.format = kD32Lockable, .size = 4U, .aspect = VK_IMAGE_ASPECT_DEPTH_BIT, .extended = true},
   {.format = kS8Lockable, .size = 1U, .aspect = VK_IMAGE_ASPECT_STENCIL_BIT, .extended = true},
  });

  for (const bool bExtended : {false, true}) {
    const D3D9VkFormatTable Table = factory.create(kFullSupport, kAmd, bExtended);

    for (const test::FormatRow& format : test::kFormatRows) {
      Row expected;

      for (const Row& row : kRows) {
        if (row.format == format.format && (bExtended || !row.extended)) {
          expected = row;
        }
      }

      const SwvkFormatInfo* pInfo = Table.getUnsupportedFormatInfo(format.format);
      checker.check(pInfo->elementSize
                      == expected.size
                      && pInfo->aspectMask
                      == expected.aspect
                      && pInfo->flags.isClear()
                      && pInfo->blockSize.width
                      == 1U,
                    "info for an unsupported format");
    }
  }
}

auto run() -> int {
  test::Checker checker;

  checkTable(checker);
  checkPredicates(checker);
  checkBlockSizes(checker);

  test::fake::driver().devices = {test::fake::Device()};
  const TableFactory Factory;

  checkVendors(checker, Factory);
  checkDepthFallback(checker, Factory);
  checkUnsupportedInfo(checker, Factory);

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
