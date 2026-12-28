/// @file adapter_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks what the adapter reports about formats, capabilities, identity and display modes
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <config/config.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/instance.hxx>
#include <util/library.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>
#include <wsi/monitor.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using enum D3D9Format;

constexpr auto    kAmd      = static_cast<uint32t>(SwvkGpuVendor::kAmd);
constexpr auto    kNvidia   = static_cast<uint32t>(SwvkGpuVendor::kNvidia);
constexpr auto    kIntel    = static_cast<uint32t>(SwvkGpuVendor::kIntel);
constexpr uint32t kOther    = 0x5143U;
constexpr uint32t kDeviceId = 0x1234U;
constexpr uint8t  kUuidByte = 0xABU;
constexpr float   kMaxPoint = 63.0F;

/// @brief What the fake driver supports in this test
struct Support {
    /// The only format with all features. Every other one can only be sampled and used as depth.
    VkFormat           full         = VK_FORMAT_B8G8R8A8_UNORM;
    VkSampleCountFlags colorCounts  = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;
    VkSampleCountFlags depthCounts  = VK_SAMPLE_COUNT_1_BIT;
    /// Sample counts of an image format query
    VkSampleCountFlags formatCounts = VK_SAMPLE_COUNT_1_BIT;
    bool               luid         = false;
    /// The last image format query
    VkImageUsageFlags  queriedUsage = 0U;
    VkImageCreateFlags queriedFlags = 0U;
};

auto support() -> Support& {
  static Support instance;
  return instance;
}

VKAPI_ATTR void VKAPI_CALL getFormatProperties(VkPhysicalDevice /*handle*/,
                                               VkFormat             format,
                                               VkFormatProperties2* out) {
  for (auto* pItem = static_cast<VkBaseOutStructure*>(out->pNext); pItem != nullptr;
       pItem       = pItem->pNext) {
    if (pItem->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
      auto& properties = *static_cast<VkFormatProperties3*>(static_cast<void*>(pItem));
      properties.optimalTilingFeatures =
        VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT;
      properties.linearTilingFeatures = 0U;
      properties.bufferFeatures       = 0U;

      if (format == support().full) {
        properties.optimalTilingFeatures |= VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT;
        // The features of both tilings count
        properties.linearTilingFeatures   = VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT;
      }
    }
  }
}

VKAPI_ATTR auto VKAPI_CALL getImageFormatProperties(VkPhysicalDevice /*handle*/,
                                                    const VkPhysicalDeviceImageFormatInfo2* info,
                                                    VkImageFormatProperties2* out) -> VkResult {
  support().queriedUsage                  = info->usage;
  support().queriedFlags                  = info->flags;
  out->imageFormatProperties.sampleCounts = support().formatCounts;
  return support().formatCounts != 0U ? VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED;
}

VKAPI_ATTR auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  const dakt::string_view Name = name;

  if (Name.starts_with("vkGetPhysicalDeviceFormatProperties2")) {
    return util::functionCast<PFN_vkVoidFunction>(&getFormatProperties);
  }

  if (Name.starts_with("vkGetPhysicalDeviceImageFormatProperties2")) {
    return util::functionCast<PFN_vkVoidFunction>(&getImageFormatProperties);
  }

  return test::fake::getInstanceProcAddr(instance, name);
}

void adjustProperties(VkPhysicalDeviceProperties2& properties) {
  VkPhysicalDeviceLimits& limits           = properties.properties.limits;
  limits.framebufferColorSampleCounts      = support().colorCounts;
  limits.framebufferDepthSampleCounts      = support().depthCounts;
  dakt::span(limits.pointSizeRange).back() = kMaxPoint;

  auto* pVk11 = test::fake::findStruct<VkPhysicalDeviceVulkan11Properties>(
    properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES);

  if (pVk11 != nullptr && support().luid) {
    pVk11->deviceLUIDValid = VK_TRUE;
    dakt::ranges::fill(pVk11->deviceLUID, kUuidByte);
  }
}

/// @returns Options that report the real graphics card
auto honestOptions() -> D3D9Options {
  D3D9Options result(nullptr, Config());
  result.hideIntelGpu = false;
  return result;
}

/// @brief An adapter with everything it refers to
class Fixture {

  public:
    explicit Fixture(uint32t      vendorId,
                     D3D9Options  options     = honestOptions(),
                     bool         isExtended  = false,
                     VkDriverId   driverId    = VK_DRIVER_ID_NVIDIA_PROPRIETARY,
                     dakt::string displayName = {})
        : m_options(dakt::move(options))
        , m_instance(createInstance(vendorId, driverId))
        , m_adapter(create(isExtended, dakt::move(displayName))) {}

    /// @returns Another adapter for the same graphics card
    [[nodiscard]] auto create(bool isExtended = false, dakt::string displayName = {}) const
      -> Rc<D3D9Adapter> {
      return makeRc<D3D9Adapter>(*m_instance,
                                 m_instance->enumAdapters(0U),
                                 m_options,
                                 isExtended,
                                 kOrdinal,
                                 dakt::move(displayName));
    }

    [[nodiscard]] auto    operator->() const -> D3D9Adapter* { return m_adapter.ptr(); }
    [[nodiscard]] auto    adapter() const -> const Rc<D3D9Adapter>& { return m_adapter; }

    static constexpr UINT kOrdinal = 2U;

  private:
    D3D9Options      m_options;
    Rc<SwvkInstance> m_instance;
    Rc<D3D9Adapter>  m_adapter;

    static auto      createInstance(uint32t vendorId, VkDriverId driverId) -> Rc<SwvkInstance> {
      test::fake::Device device;
      device.vendorId              = vendorId;
      device.deviceId              = kDeviceId;
      device.driverId              = driverId;
      device.uuidByte              = kUuidByte;
      device.adjustProperties      = &adjustProperties;
      test::fake::driver().devices = {device};
      return makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &getInstanceProcAddr);
    }
};

void checkIdentity(test::Checker& checker) {
  const auto Identify = [](const Fixture& adapter) -> D3DADAPTER_IDENTIFIER9 {
    D3DADAPTER_IDENTIFIER9 result = {};
    return adapter->getAdapterIdentifier(&result) == D3D_OK ? result : D3DADAPTER_IDENTIFIER9{};
  };
  const auto Is = [](const D3DADAPTER_IDENTIFIER9& identifier,
                     uint32t                       vendorId,
                     uint32t                       deviceId,
                     dakt::string_view             description,
                     dakt::string_view             driver) -> bool {
    return identifier.VendorId
           == vendorId
           && identifier.DeviceId
           == deviceId
           && vk::fixedString(identifier.Description)
           == description
           && vk::fixedString(identifier.Driver)
           == driver;
  };

  constexpr uint32t      kRadeon    = 0x73DFU;
  constexpr uint32t      kGeForce   = 0x2487U;

  D3DADAPTER_IDENTIFIER9 identifier = Identify(Fixture(kNvidia));
  checker.check(Is(identifier, kNvidia, kDeviceId, "Fake GPU", "nvd3dum.dll"), "real Nvidia card");
  checker.check(identifier.WHQLLevel
                  == 0U
                  && dakt::bit_cast<int64t>(identifier.DriverVersion)
                  == dakt::numeric_limits<int64t>::max(),
                "driver version");
  checker.check(
    dakt::ranges::all_of(dakt::as_bytes(dakt::span(&identifier.DeviceIdentifier, 1U)),
                         [](dakt::byte value) -> bool { return value == dakt::byte{kUuidByte}; }),
    "the UUID is the device identifier");
  checker.check(vk::fixedString(identifier.DeviceName).starts_with(R"(\\.\DISPLAY)"),
                "name of the display");
  checker.check(Identify(Fixture(kNvidia, honestOptions(), true)).WHQLLevel == 1U, "D3D9Ex");
  checker.check(Fixture(kNvidia)->getAdapterIdentifier(nullptr) == D3DERR_INVALIDCALL, "null");

  checker.check(Is(Identify(Fixture(kAmd)), kAmd, kDeviceId, "Fake GPU", "aticfx64.dll"),
                "real AMD card");
  checker.check(Is(Identify(Fixture(kIntel)), kIntel, kDeviceId, "Fake GPU", "igdumd64.dll"),
                "real Intel card");

  // Intel cards are hidden by default, and cards of other vendors always
  const D3D9Options Defaults(nullptr, Config());
  checker.check(
    Is(Identify(Fixture(kIntel, Defaults)), kAmd, kRadeon, "AMD Radeon RX 6700 XT", "aticfx64.dll"),
    "hidden Intel card");
  checker.check(
    Is(Identify(Fixture(kOther)), kAmd, kRadeon, "AMD Radeon RX 6700 XT", "aticfx64.dll"),
    "other vendor");

  D3D9Options options = honestOptions();
  options.hideAmdGpu  = true;
  checker.check(Is(Identify(Fixture(kAmd, options)),
                   kNvidia,
                   kGeForce,
                   "NVIDIA GeForce RTX 3060",
                   "nvd3dum.dll"),
                "hidden AMD card");

  options.hideNvidiaGpu       = true;
  constexpr uint32t kNoVendor = 0xDEADU;
  constexpr uint32t kNoDevice = 0xBEEFU;
  checker.check(Is(Identify(Fixture(kNvidia, options)),
                   kNoVendor,
                   kNoDevice,
                   "Generic Graphics Card",
                   "aticfx64.dll"),
                "AMD and Nvidia are hidden");
  checker.check(Fixture(kNvidia, options, false, VK_DRIVER_ID_MESA_NVK)->getVendorId() == kNvidia,
                "NVK has an option of its own");

  options                  = honestOptions();
  options.hideNvidiaGpu    = true;
  options.customDeviceId   = 1;
  options.customDeviceDesc = "Custom";
  checker.check(Is(Identify(Fixture(kNvidia, options)), kAmd, 1U, "Custom", "aticfx64.dll"),
                "custom device in place of a hidden card");

  options.customVendorId = static_cast<int32t>(kIntel);
  checker.check(Is(Identify(Fixture(kNvidia, options)), kIntel, 1U, "Custom", "igdumd64.dll"),
                "a custom vendor is not hidden");
}

void checkDeviceType(test::Checker& checker) {
  checker.check(D3D9Adapter::checkDeviceType(kX8R8G8B8, kA8R8G8B8, false)
                  == D3D_OK
                  && D3D9Adapter::checkDeviceType(kX8R8G8B8, kUnknown, true)
                  == D3D_OK,
                "supported combinations");
  checker.check(D3D9Adapter::checkDeviceType(kA8R8G8B8, kA8R8G8B8, false)
                  == D3DERR_NOTAVAILABLE
                  && D3D9Adapter::checkDeviceType(kX8R8G8B8, kR5G6B5, false)
                  == D3DERR_NOTAVAILABLE,
                "unsupported combinations");
}

/// @returns Result for a surface with the usual display format
auto checkSurface(const Fixture& adapter, DWORD usage, D3D9Format format) -> HRESULT {
  return adapter->checkDeviceFormat(kX8R8G8B8, usage, D3DRTYPE_SURFACE, format);
}

void checkFormatArguments(test::Checker& checker) {
  const Fixture Adapter(kNvidia);

  checker.check(Adapter->checkDeviceFormat(kUnknown, 0U, D3DRTYPE_TEXTURE, kA8R8G8B8)
                  == D3DERR_INVALIDCALL
                  && Adapter->checkDeviceFormat(kX8R8G8B8, 0U, D3DRTYPE_VERTEXBUFFER, kA8R8G8B8)
                  == D3DERR_INVALIDCALL
                  && Adapter->checkDeviceFormat(kX8R8G8B8, 0U, D3DRTYPE_INDEXBUFFER, kIndex16)
                  == D3DERR_INVALIDCALL,
                "invalid arguments");
  checker.check(Adapter->checkDeviceFormat(kA8R8G8B8, 0U, D3DRTYPE_TEXTURE, kA8R8G8B8)
                  == D3DERR_NOTAVAILABLE,
                "format that displays do not have");
  checker.check(checkSurface(Adapter, D3DUSAGE_DEPTHSTENCIL, kA8R8G8B8)
                  == D3DERR_NOTAVAILABLE
                  && checkSurface(Adapter, D3DUSAGE_DEPTHSTENCIL, kD24S8)
                  == D3D_OK,
                "depth buffers need a depth format");
  checker.check(checkSurface(Adapter, 0U, kD24S8)
                  == D3DERR_NOTAVAILABLE
                  && checkSurface(Adapter, 0U, kD32FLockable)
                  == D3D_OK
                  && Adapter->checkDeviceFormat(kX8R8G8B8, 0U, D3DRTYPE_TEXTURE, kD24S8)
                  == D3D_OK,
                "plain surfaces need a lockable depth format");
  checker.check(
    Adapter->checkDeviceFormat(kX8R8G8B8, D3DUSAGE_RENDERTARGET, D3DRTYPE_VOLUMETEXTURE, kA8R8G8B8)
      == D3DERR_NOTAVAILABLE,
    "volume textures are no render targets");
  checker.check(Adapter->checkDeviceFormat(kX8R8G8B8, D3DUSAGE_DMAP, D3DRTYPE_TEXTURE, kA8R8G8B8)
                  == D3DERR_NOTAVAILABLE,
                "displacement maps");
  checker.check(Adapter->checkDeviceFormat(kX8R8G8B8, 0U, D3DRTYPE_TEXTURE, kR8G8B8)
                  == D3DERR_NOTAVAILABLE,
                "format without a Vulkan counterpart");
}

void checkFormatSupport(test::Checker& checker) {
  const Fixture Adapter(kNvidia);
  const auto    Texture = [&Adapter](DWORD usage, D3D9Format format) -> HRESULT {
    return Adapter->checkDeviceFormat(kX8R8G8B8, usage, D3DRTYPE_TEXTURE, format);
  };

  checker.check(
    Texture(0U, kA8R8G8B8)
      == D3D_OK
      && Texture(D3DUSAGE_RENDERTARGET, kA8R8G8B8)
      == D3D_OK
      && Texture(D3DUSAGE_RENDERTARGET | D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING, kA8R8G8B8)
      == D3D_OK,
    "format with every feature");
  checker.check(Texture(0U, kR5G6B5)
                  == D3D_OK
                  && Texture(D3DUSAGE_RENDERTARGET, kR5G6B5)
                  == D3DERR_NOTAVAILABLE,
                "format that can only be sampled");
  checker.check(Texture(D3DUSAGE_AUTOGENMIPMAP, kA8R8G8B8)
                  == D3D_OK
                  && Texture(D3DUSAGE_AUTOGENMIPMAP, kR5G6B5)
                  == D3DOK_NOAUTOGEN,
                "generated mipmaps have to be rendered");
  checker.check(Texture(D3DUSAGE_QUERY_SRGBREAD, kA8R8G8B8)
                  == D3D_OK
                  && Texture(D3DUSAGE_QUERY_SRGBREAD, kR32F)
                  == D3DERR_NOTAVAILABLE
                  && Texture(D3DUSAGE_QUERY_SRGBWRITE, kR32F)
                  == D3DERR_NOTAVAILABLE,
                "formats without an sRGB counterpart");

  const auto Cube = [](const Fixture& adapter) -> HRESULT {
    return adapter->checkDeviceFormat(
      kX8R8G8B8, D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_CUBETEXTURE, kD24S8);
  };
  D3D9Options options             = honestOptions();
  options.supportCubeDepthFormats = true;
  checker.check(Cube(Adapter) == D3DERR_NOTAVAILABLE && Cube(Fixture(kNvidia, options)) == D3D_OK,
                "depth formats for cube textures");
}

void checkFeatureFormats(test::Checker& checker) {
  const Fixture Nvidia(kNvidia);
  const Fixture Amd(kAmd);
  const Fixture Intel(kIntel);

  /// @brief The adapters that support a feature
  struct Row {
      D3D9Format format = kUnknown;
      DWORD      usage  = 0U;
      bool       nvidia = false;
      bool       amd    = false;
      bool       intel  = false;
  };

  static constexpr auto kRows = dakt::to_array<Row>({
   {.format = kNullFormat,
    .usage  = D3DUSAGE_RENDERTARGET,
    .nvidia = true,
    .amd    = true,
    .intel  = true},
   {.format = kNullFormat, .usage = 0U},
   {.format = kRESZ, .usage = D3DUSAGE_RENDERTARGET, .amd = true},
   {.format = kATOC, .usage = 0U, .nvidia = true, .intel = true},
   {.format = kSSAA, .usage = 0U},
   {.format = kNVDB, .usage = 0U, .nvidia = true},
   {.format = kR2VB, .usage = 0U},
   {.format = kINST, .usage = 0U, .amd = true},
   {.format = kCENT, .usage = 0U},
  });

  for (const Row& row : kRows) {
    const auto Expected = [](bool available) -> HRESULT {
      return available ? D3D_OK : D3DERR_NOTAVAILABLE;
    };
    checker.check(checkSurface(Nvidia, row.usage, row.format)
                    == Expected(row.nvidia)
                    && checkSurface(Amd, row.usage, row.format)
                    == Expected(row.amd)
                    && checkSurface(Intel, row.usage, row.format)
                    == Expected(row.intel),
                  "format that stands for a driver feature");
  }

  checker.check(Amd->checkDeviceFormat(kX8R8G8B8, 0U, D3DRTYPE_TEXTURE, kINST)
                  == D3DERR_NOTAVAILABLE,
                "features are only reported for surfaces");

  support().full      = VK_FORMAT_R8_UNORM;
  D3D9Options options = honestOptions();
  options.disableA8Rt = true;
  checker.check(checkSurface(Nvidia, D3DUSAGE_RENDERTARGET, kA8)
                  == D3D_OK
                  && checkSurface(Fixture(kNvidia, options), D3DUSAGE_RENDERTARGET, kA8)
                  == D3DERR_NOTAVAILABLE,
                "A8 render targets can be turned off");
  support() = {};
}

void checkMultiSample(test::Checker& checker) {
  const Fixture Adapter(kNvidia);
  DWORD         quality = 0U;

  const auto Check = [&Adapter, &quality](D3D9Format format, D3DMULTISAMPLE_TYPE type) -> HRESULT {
    quality = 0U;
    return Adapter->checkDeviceMultiSampleType(format, type, &quality);
  };

  checker.check(Check(kA8R8G8B8, D3DMULTISAMPLE_4_SAMPLES) == D3D_OK && quality == 1U, "4 samples");
  checker.check(Check(kA8R8G8B8, D3DMULTISAMPLE_NONMASKABLE) == D3D_OK && quality == 3U,
                "quality levels up to the largest sample count");
  checker.check(Check(kA8R8G8B8, D3DMULTISAMPLE_3_SAMPLES) == D3DERR_NOTAVAILABLE, "3 samples");
  checker.check(
    Check(kUnknown, D3DMULTISAMPLE_NONE)
      == D3DERR_INVALIDCALL
      && Check(kA8R8G8B8, dakt::bit_cast<D3DMULTISAMPLE_TYPE>(D3DMULTISAMPLE_16_SAMPLES + 1))
      == D3DERR_INVALIDCALL
      && quality
      == 1U,
    "invalid arguments");
  checker.check(Check(kR8G8B8, D3DMULTISAMPLE_NONE) == D3DERR_NOTAVAILABLE, "unsupported format");
  checker.check(Check(kNullFormat, D3DMULTISAMPLE_NONE)
                  == D3D_OK
                  && Check(kNullFormat, D3DMULTISAMPLE_4_SAMPLES)
                  == D3DERR_NOTAVAILABLE,
                "the null format needs the counts of colors and depth");

  for (const D3D9Format Format : {kD16Lockable, kD32FLockable, kINTZ, kDXT1, kDXT5}) {
    checker.check(Check(Format, D3DMULTISAMPLE_4_SAMPLES) == D3DERR_NOTAVAILABLE,
                  "formats without multisampling");
    checker.check(Check(Format, D3DMULTISAMPLE_NONE) == D3D_OK, "a single sample");
  }

  // The generic limit has no 4 samples for depth, so the format is asked
  checker.check(Check(kD24S8, D3DMULTISAMPLE_4_SAMPLES) == D3DERR_NOTAVAILABLE, "depth buffer");
  checker.check((support().queriedUsage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U,
                "query for a depth buffer");

  support().formatCounts = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_8_BIT;
  checker.check(Check(kA8R8G8B8, D3DMULTISAMPLE_8_SAMPLES) == D3D_OK, "count of a single format");
  checker.check((support().queriedUsage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
                  != 0U
                  && (support().queriedFlags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)
                  != 0U,
                "query for a render target with an sRGB view");
  checker.check(Check(kR32F, D3DMULTISAMPLE_8_SAMPLES)
                  == D3D_OK
                  && (support().queriedFlags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)
                  == 0U,
                "query for a render target without one");

  support().formatCounts = 0U;
  checker.check(Check(kA8R8G8B8, D3DMULTISAMPLE_8_SAMPLES) == D3DERR_NOTAVAILABLE,
                "image format that is not supported");
  checker.check(Adapter->checkDeviceMultiSampleType(kA8R8G8B8, D3DMULTISAMPLE_NONE, nullptr)
                  == D3D_OK,
                "quality levels are optional");
  support() = {};
}

void checkFormatPairs(test::Checker& checker) {
  const Fixture Adapter(kNvidia);

  checker.check(Adapter->checkDepthStencilMatch(kA8R8G8B8, kD24S8)
                  == D3D_OK
                  && Adapter->checkDepthStencilMatch(kNullFormat, kD24S8)
                  == D3D_OK,
                "depth buffers match every render target");
  checker.check(Adapter->checkDepthStencilMatch(kA8R8G8B8, kA8R8G8B8)
                  == D3DERR_NOTAVAILABLE
                  && Adapter->checkDepthStencilMatch(kR8G8B8, kD24S8)
                  == D3DERR_NOTAVAILABLE
                  && Adapter->checkDepthStencilMatch(kA8R8G8B8, kD16Lockable)
                  == D3DERR_NOTAVAILABLE,
                "unsupported formats");

  checker.check(D3D9Adapter::checkDeviceFormatConversion(kYUY2, kX8R8G8B8)
                  == D3D_OK
                  && D3D9Adapter::checkDeviceFormatConversion(kA8R8G8B8, kA16B16G16R16F)
                  == D3D_OK,
                "conversions");
  checker.check(D3D9Adapter::checkDeviceFormatConversion(kUnknown, kX8R8G8B8)
                  == D3DERR_NOTAVAILABLE
                  && D3D9Adapter::checkDeviceFormatConversion(kATI1, kX8R8G8B8)
                  == D3DERR_NOTAVAILABLE
                  && D3D9Adapter::checkDeviceFormatConversion(kYUY2, kR8G8B8)
                  == D3DERR_NOTAVAILABLE,
                "conversions that are not supported");
}

/// @returns Capabilities with every byte zero. The structure has an enumeration without that value.
auto emptyCaps() -> D3DCAPS9 {
  return dakt::bit_cast<D3DCAPS9>(dakt::array<dakt::byte, sizeof(D3DCAPS9)>{});
}

void checkCaps(test::Checker& checker) {
  const auto Query = [](const Fixture& adapter) -> D3DCAPS9 {
    D3DCAPS9 result = emptyCaps();
    return adapter->getDeviceCaps(D3DDEVTYPE_HAL, &result) == D3D_OK ? result : emptyCaps();
  };

  const D3DCAPS9 Caps = Query(Fixture(kNvidia));
  checker.check(Caps.DeviceType
                  == D3DDEVTYPE_HAL
                  && Caps.AdapterOrdinal
                  == Fixture::kOrdinal
                  && Caps.MaxPointSize
                  == kMaxPoint,
                "device");
  checker.check(Caps.VertexShaderVersion
                  == D3DVS_VERSION(3U, 0U)
                  && Caps.PixelShaderVersion
                  == D3DPS_VERSION(3U, 0U)
                  && Caps.VertexTextureFilterCaps
                  != 0U
                  && Caps.MaxPixelShader30InstructionSlots
                  != 0U,
                "shader model 3");
  checker.check((Caps.Caps2 & D3DCAPS2_CANSHARERESOURCE)
                  == 0U
                  && (Caps.PrimitiveMiscCaps & D3DPMISCCAPS_POSTBLENDSRGBCONVERT)
                  == 0U
                  && (Caps.SrcBlendCaps & D3DPBLENDCAPS_SRCCOLOR2)
                  == 0U,
                "capabilities of D3D9Ex are not reported");
  checker.check(Caps.MasterAdapterOrdinal
                  == 0U
                  && Caps.AdapterOrdinalInGroup
                  == 0U
                  && Caps.NumberOfAdaptersInGroup
                  == 1U,
                "no adapter group");

  const D3DCAPS9 Extended = Query(Fixture(kNvidia, honestOptions(), true));
  checker.check((Extended.Caps2 & D3DCAPS2_CANSHARERESOURCE)
                  != 0U
                  && (Extended.PrimitiveMiscCaps & D3DPMISCCAPS_POSTBLENDSRGBCONVERT)
                  != 0U
                  && (Extended.DestBlendCaps & D3DPBLENDCAPS_INVSRCCOLOR2)
                  != 0U,
                "capabilities of D3D9Ex");

  /// @brief Versions that are reported for the option d3d9.shaderModel
  struct Row {
      uint32t model  = 0U;
      DWORD   vertex = 0U;
      DWORD   pixel  = 0U;
  };

  static constexpr auto kRows = dakt::to_array<Row>({
   {.model = 0U, .vertex = D3DVS_VERSION(1U, 1U), .pixel = D3DPS_VERSION(0U, 0U)},
   {.model = 1U, .vertex = D3DVS_VERSION(1U, 1U), .pixel = D3DPS_VERSION(1U, 4U)},
   {.model = 2U, .vertex = D3DVS_VERSION(2U, 0U), .pixel = D3DPS_VERSION(2U, 0U)},
  });

  for (const Row& row : kRows) {
    D3D9Options options    = honestOptions();
    options.shaderModel    = row.model;

    const D3DCAPS9 Limited = Query(Fixture(kNvidia, options));
    checker.check(Limited.VertexShaderVersion
                    == row.vertex
                    && Limited.PixelShaderVersion
                    == row.pixel
                    && (Limited.PixelShader1xMaxValue > 0.0F)
                    == (row.model > 0U)
                    && (Limited.PS20Caps.NumTemps != 0)
                    == (row.model >= 2U)
                    && Limited.VertexTextureFilterCaps
                    == 0U
                    && Limited.MaxVertexShader30InstructionSlots
                    == 0U,
                  "limited shader model");
  }

  const Fixture Adapter(kNvidia);
  D3DCAPS9      caps = emptyCaps();
  checker.check(Adapter->getDeviceCaps(D3DDEVTYPE_HAL, nullptr)
                  == D3DERR_INVALIDCALL
                  && Adapter->getDeviceCaps(D3DDEVTYPE_SW, &caps)
                  == D3DERR_NOTAVAILABLE,
                "no software device");
}

void checkGroups(test::Checker& checker) {
  const Fixture Adapter(kNvidia);
  const auto    Second = Adapter.create();

  D3DCAPS9      caps   = emptyCaps();
  Adapter->setAdapterGroup({Adapter.adapter().ptr(), Second.ptr()});
  Second->setAdapterGroup({Adapter.adapter().ptr(), Second.ptr()});

  checker.check(Adapter->getDeviceCaps(D3DDEVTYPE_HAL, &caps)
                  == D3D_OK
                  && caps.MasterAdapterOrdinal
                  == Fixture::kOrdinal
                  && caps.AdapterOrdinalInGroup
                  == 0U
                  && caps.NumberOfAdaptersInGroup
                  == 2U,
                "master adapter");
  checker.check(Second->getDeviceCaps(D3DDEVTYPE_HAL, &caps)
                  == D3D_OK
                  && caps.MasterAdapterOrdinal
                  == Fixture::kOrdinal
                  && caps.AdapterOrdinalInGroup
                  == 1U
                  && caps.NumberOfAdaptersInGroup
                  == 0U,
                "subordinate adapter");
}

constexpr D3DDISPLAYMODEFILTER kDesktopFormat = {
 .Size             = sizeof(D3DDISPLAYMODEFILTER),
 .Format           = D3DFMT_X8R8G8B8,
 .ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE,
};

/// @returns The modes that an adapter lists for the usual display format
auto listModes(const Fixture& adapter) -> dakt::vector<D3DDISPLAYMODEEX> {
  dakt::vector<D3DDISPLAYMODEEX> result(adapter->getAdapterModeCountEx(&kDesktopFormat));

  for (UINT i = 0U; i < result.size(); i++) {
    if (adapter->enumAdapterModesEx(&kDesktopFormat, i, &result[i]) != D3D_OK) {
      return {};
    }
  }

  return result;
}

auto getRefreshRate(const wsi::WsiMode& mode) -> uint32t {
  return mode.refreshRate.numerator / mode.refreshRate.denominator;
}

/// @returns The refresh rate that an adapter has to report, 0 if the system only knows the default
auto getReportedRate(const wsi::WsiMode& mode) -> uint32t {
  const uint32t Rate = getRefreshRate(mode);
  return Rate > 1U ? Rate : 0U;
}

/// @returns Whether an adapter lists exactly the modes of the display that a predicate accepts,
///          each of them once
template <typename Fn>
auto listsModes(const dakt::vector<D3DDISPLAYMODEEX>& modes, const Fn& predicate) -> bool {
  const HMONITOR     Monitor = wsi::getDefaultMonitor();
  dakt::vector<bool> found(modes.size());
  uint32t            index = 0U;

  for (auto mode = wsi::getDisplayMode(Monitor, index); mode;
       mode      = wsi::getDisplayMode(Monitor, index)) {
    constexpr uint32t kBitsPerPixel  = 32U;
    index                           += 1U;

    if (mode->interlaced || mode->bitsPerPixel != kBitsPerPixel || !predicate(*mode)) {
      continue;
    }

    const auto Iter = dakt::ranges::find_if(modes, [&mode](const D3DDISPLAYMODEEX& other) -> bool {
      return other.Width
             == mode->width
             && other.Height
             == mode->height
             && other.RefreshRate
             == getReportedRate(*mode);
    });

    if (Iter == modes.end()) {
      return false;
    }

    found[static_cast<usize>(dakt::ranges::distance(modes.begin(), Iter))] = true;
  }

  return dakt::ranges::all_of(found, [](bool value) -> bool { return value; });
}

void checkModes(test::Checker& checker) {
  const Fixture                        Adapter(kNvidia);
  const dakt::vector<D3DDISPLAYMODEEX> Modes = listModes(Adapter);

  checker.check(listsModes(Modes, [](const wsi::WsiMode&) -> bool { return true; }),
                "every mode of the display");
  checker.check(
    dakt::ranges::is_sorted(Modes,
                            [](const D3DDISPLAYMODEEX& a, const D3DDISPLAYMODEEX& b) -> bool {
                              if (a.Width != b.Width) {
                                return a.Width < b.Width;
                              }

                              return a.Height != b.Height ? a.Height < b.Height
                                                          : a.RefreshRate > b.RefreshRate;
                            }),
    "sorted by size, highest refresh rate first");
  checker.check(dakt::ranges::all_of(
                  Modes,
                  [](const D3DDISPLAYMODEEX& mode) -> bool {
                    return mode.Format == D3DFMT_X8R8G8B8 && mode.Size == sizeof(D3DDISPLAYMODEEX);
                  }),
                "format of the modes");

  D3DDISPLAYMODEEX mode = {};
  checker.check(Adapter->enumAdapterModesEx(&kDesktopFormat, static_cast<UINT>(Modes.size()), &mode)
                  == D3DERR_INVALIDCALL
                  && Adapter->enumAdapterModesEx(nullptr, 0U, &mode)
                  == D3DERR_INVALIDCALL
                  && Adapter->enumAdapterModesEx(&kDesktopFormat, 0U, nullptr)
                  == D3DERR_INVALIDCALL,
                "invalid arguments");

  D3DDISPLAYMODEFILTER filter = kDesktopFormat;
  filter.ScanLineOrdering     = D3DSCANLINEORDERING_INTERLACED;
  checker.check(Adapter->getAdapterModeCountEx(&filter)
                  == 0U
                  && Adapter->enumAdapterModesEx(&filter, 0U, &mode)
                  == D3DERR_INVALIDCALL
                  && Adapter->getAdapterModeCountEx(nullptr)
                  == 0U,
                "no interlaced modes");

  filter        = kDesktopFormat;
  filter.Format = D3DFMT_A8R8G8B8;
  checker.check(Adapter->getAdapterModeCountEx(&filter)
                  == 0U
                  && Adapter->enumAdapterModesEx(&filter, 0U, &mode)
                  == D3DERR_INVALIDCALL,
                "format that displays do not have");
}

void checkModeFilters(test::Checker& checker) {
  const auto Desktop = wsi::getDesktopDisplayMode(wsi::getDefaultMonitor());
  checker.check(Desktop.has_value(), "desktop mode");

  if (!Desktop) {
    return;
  }

  const uint32t DesktopRate = getRefreshRate(*Desktop);
  D3D9Options   options     = honestOptions();
  options.forceRefreshRate  = DesktopRate;
  checker.check(listsModes(listModes(Fixture(kNvidia, options)),
                           [DesktopRate](const wsi::WsiMode& mode) -> bool {
                             return DesktopRate == 0U || getRefreshRate(mode) == DesktopRate;
                           }),
                "forced refresh rate");

  options                  = honestOptions();
  options.forceAspectRatio = str::format(Desktop->width, ":", Desktop->height);
  checker.check(listsModes(listModes(Fixture(kNvidia, options)),
                           [&Desktop](const wsi::WsiMode& mode) -> bool {
                             return uint64t{mode.width}
                                    * Desktop->height
                                    == uint64t{mode.height}
                                    * Desktop->width;
                           }),
                "forced aspect ratio");

  options                        = honestOptions();
  options.modeCountCompatibility = true;
  checker.check(listsModes(listModes(Fixture(kNvidia, options)),
                           [&Desktop, DesktopRate](const wsi::WsiMode& mode) -> bool {
                             constexpr uint32t     kRate  = 60U;
                             static constexpr auto kSizes = dakt::to_array<wsi::WsiSize>({
                              { .width = 640U,  .height = 480U},
                              { .width = 800U,  .height = 600U},
                              {.width = 1024U,  .height = 768U},
                              {.width = 1280U, .height = 1024U},
                              {.width = 1280U,  .height = 720U},
                              {.width = 1920U, .height = 1080U},
                             });

                             const uint32t         Rate   = getRefreshRate(mode);
                             const bool            bDesktop =
                               mode.width == Desktop->width && mode.height == Desktop->height;
                             const bool bCommon = dakt::ranges::any_of(
                               kSizes, [&mode](const wsi::WsiSize& size) -> bool {
                                 return size.width == mode.width && size.height == mode.height;
                               });
                             return (bDesktop && (Rate == DesktopRate || Rate == kRate))
                                    || (bCommon && Rate == kRate);
                           }),
                "a short list for games that cannot handle many modes");

  // A rate that no display has. Without any mode, games do not start.
  options                  = honestOptions();
  options.forceRefreshRate = 1U;
  checker.check(listsModes(listModes(Fixture(kNvidia, options)),
                           [](const wsi::WsiMode&) -> bool { return true; }),
                "options that leave out every mode are ignored");
}

void checkDisplay(test::Checker& checker) {
  const Fixture      Adapter(kNvidia);
  const HMONITOR     Monitor  = wsi::getDefaultMonitor();
  const auto         Current  = wsi::getCurrentDisplayMode(Monitor);
  const auto         Name     = wsi::getDisplayName(Monitor);

  D3DDISPLAYMODEEX   mode     = {};
  D3DDISPLAYROTATION rotation = D3DDISPLAYROTATION_90;
  checker.check(Adapter->getAdapterDisplayModeEx(&mode, &rotation)
                  == D3DERR_INVALIDCALL
                  && Adapter->getAdapterDisplayModeEx(nullptr, &rotation)
                  == D3DERR_INVALIDCALL,
                "structure without a size");

  mode.Size = sizeof(mode);
  checker.check(Adapter->getAdapterDisplayModeEx(&mode, &rotation)
                  == D3D_OK
                  && rotation
                  == D3DDISPLAYROTATION_IDENTITY
                  && Current.has_value()
                  && mode.Width
                  == Current->width
                  && mode.Height
                  == Current->height
                  && mode.RefreshRate
                  == getReportedRate(*Current),
                "current mode");

  checker.check(Adapter->getMonitor() == Monitor, "primary monitor");
  checker.check(Name.has_value()
                  && Adapter.create(false, str::fromWs(*Name))->getMonitor()
                  == Monitor
                  && Adapter.create(false, "missing")->getMonitor()
                  == Monitor,
                "monitor by name");
}

void checkLuid(test::Checker& checker) {
  LUID luid = {};
  checker.check(Fixture(kNvidia)->getAdapterLuid(nullptr) == D3DERR_INVALIDCALL, "null");

  support().luid                             = true;
  dakt::array<uint8t, sizeof(LUID)> expected = {};
  expected.fill(kUuidByte);
  checker.check(Fixture(kNvidia)->getAdapterLuid(&luid)
                  == D3D_OK
                  && dakt::bit_cast<dakt::array<uint8t, sizeof(LUID)>>(luid)
                  == expected,
                "LUID of the driver");
  support() = {};
}

auto run() -> int {
  test::Checker checker;

  checkIdentity(checker);
  checkDeviceType(checker);
  checkFormatArguments(checker);
  checkFormatSupport(checker);
  checkFeatureFormats(checker);
  checkMultiSample(checker);
  checkFormatPairs(checker);
  checkCaps(checker);
  checkGroups(checker);
  checkModes(checker);
  checkModeFilters(checker);
  checkDisplay(checker);
  checkLuid(checker);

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
