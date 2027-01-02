/// @file motion_vectors_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the motion vector pass and the files with images on the driver of the machine
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_recording.hxx>
#include <support/motion_cameras.hxx>
#include <support/real_images.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/motion_vectors.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::images::Bytes;
using test::images::createImage;
using test::images::HostImage;
using test::images::kDepthAspect;
using test::images::kDepthStencil;
using test::images::kStencilAspect;
using test::images::readBytes;
using test::images::readImage;
using test::images::Recording;
using test::images::Sequence;
using test::images::writeImage;
using test::motion::kDepth24Max;
using test::motion::kJitters;
using test::motion::kWorldDepth;
using test::motion::makeCameras;
using test::motion::Pose;
using test::motion::Vector2;
using test::real::RealDevice;

/// Not a multiple of the size of a workgroup
constexpr VkExtent2D            kExtent      = {.width = 645U, .height = 363U};
constexpr VkImageAspectFlagBits kColorAspect = VK_IMAGE_ASPECT_COLOR_BIT;

constexpr Pose                  kBefore      = {
 .position = {430.0, 5.0, -230.0},
   .yaw = 37.0, .pitch = -8.0
};
constexpr Pose kNow = {
 .position = {430.1, 5.02, -229.9},
   .yaw = 38.5, .pitch = -8.5
};

constexpr uint32t kDepth24Mask = 0xFFFFFFU;

/// @brief A folder for the files of this process, which is removed at the end
class TemporaryFolder {

  public:
    TemporaryFolder()
        : m_path(dakt::filesystem::temp_directory_path()
                 / dakt::format("swvk_motion_{}", ::GetCurrentProcessId())) {}

    ~TemporaryFolder() {
      try {
        dakt::error_code error;
        dakt::filesystem::remove_all(m_path, error);
      } catch (...) {
        dakt::terminate();
      }
    }

    TemporaryFolder(const TemporaryFolder&)                                  = delete;
    TemporaryFolder(TemporaryFolder&&)                                       = delete;
    auto               operator=(const TemporaryFolder&) -> TemporaryFolder& = delete;
    auto               operator=(TemporaryFolder&&) -> TemporaryFolder&      = delete;

    [[nodiscard]] auto file(dakt::string_view name) const -> dakt::string {
      return str::fromWs((m_path / name).native());
    }

  private:
    dakt::filesystem::path m_path;
};

/// @brief A file of @c dumpImage
struct Dump {
    bool    isValid   = false;
    uint32t width     = 0U;
    uint32t height    = 0U;
    uint32t format    = 0U;
    uint32t texelSize = 0U;
    Bytes   texels;
};

auto readWord(dakt::span<const uint8t> bytes, usize offset) -> uint32t {
  uint32t result = 0U;
  dakt::memcpy(&result, &bytes[offset], sizeof(result));
  return result;
}

/// Written from the description of the format, with nothing from the code under test
auto parseDump(const dakt::string& path) -> Dump {
  constexpr dakt::string_view kMagic      = "SWVKIMG1";
  constexpr usize             kHeaderSize = 24U;
  constexpr usize             kHeight     = 12U;
  constexpr usize             kFormat     = 16U;
  constexpr usize             kTexelSize  = 20U;

  dakt::ifstream              stream(str::toPath(path), dakt::ios::binary);
  const dakt::vector<char>    Characters((dakt::istreambuf_iterator<char>(stream)), {});

  if (Characters.size()
      < kHeaderSize
      || dakt::string_view(Characters.data(), kMagic.size())
      != kMagic) {
    return {};
  }

  Bytes bytes(Characters.size());
  dakt::memcpy(bytes.data(), Characters.data(), bytes.size());

  Dump result;
  result.width     = readWord(bytes, kMagic.size());
  result.height    = readWord(bytes, kHeight);
  result.format    = readWord(bytes, kFormat);
  result.texelSize = readWord(bytes, kTexelSize);
  result.texels.assign(dakt::next(bytes.begin(), kHeaderSize), bytes.end());
  result.isValid = result.texels.size() == usize{result.width} * result.height * result.texelSize;
  return result;
}

/// @returns The value of a half float
auto decodeHalf(uint32t half) -> double {
  constexpr uint32t kMantissaBits  = 10U;
  constexpr uint32t kMantissaMask  = 0x3FFU;
  constexpr uint32t kExponentMask  = 0x1FU;
  constexpr uint32t kSign          = 0x8000U;
  constexpr int     kBias          = 25;
  constexpr int     kSmallExponent = -24;

  const auto        Exponent       = static_cast<int>((half >> kMantissaBits) & kExponentMask);
  const uint32t     Mantissa       = half & kMantissaMask;
  const double      dValue =
    Exponent == 0
      ? dakt::ldexp(static_cast<double>(Mantissa), kSmallExponent)
      : dakt::ldexp(static_cast<double>(Mantissa | (kMantissaMask + 1U)), Exponent - kBias);
  return (half & kSign) != 0U ? -dValue : dValue;
}

/// @returns The distance between half floats of this size
auto getHalfStep(double value) -> double {
  constexpr int kDigits   = 10;
  constexpr int kSmallest = -14;
  const double  dSize     = dakt::abs(value);
  return dakt::ldexp(
    1.0, (dSize > 0.0 ? dakt::max(dakt::ilogb(dSize), kSmallest) : kSmallest) - kDigits);
}

auto getMotion(const Bytes& texels, uint32t width, uint32t x, uint32t y) -> Vector2 {
  constexpr uint32t kHalfBits = 16U;
  constexpr uint32t kHalfMask = 0xFFFFU;
  const uint32t     Texel     = readWord(texels, ((usize{y} * width) + x) * sizeof(uint32t));
  return {decodeHalf(Texel & kHalfMask), decodeHalf(Texel >> kHalfBits)};
}

/// @returns A depth buffer as the game's: planes at several distances, and the sky at the right
auto getPattern(uint32t x, uint32t y, VkExtent2D extent) -> double {
  constexpr auto kDistances  = dakt::to_array<double>({0.05, 0.3, 1.0, 4.0, 20.0, 150.0, 1'100.0});

  // The sky, nothing drawn, and exactly at the limit
  constexpr auto    kSky     = dakt::to_array<double>({0.95, 1.0, kWorldDepth.scale});
  constexpr uint32t kSkyPart = 4U;

  if (x >= extent.width - (extent.width / kSkyPart)) {
    return kSky[y % kSky.size()];
  }

  // Slanted, so that neighbors differ
  return kWorldDepth.toDepth(kDistances[(x + (y * 3U)) % kDistances.size()]);
}

void writeDepth(HostImage& host, uint32t x, uint32t y, double depth) {
  const auto& part = host.part(kDepthAspect, 0U, 0U);
  uint32t     bits = 0U;

  if (host.format() == VK_FORMAT_D24_UNORM_S8_UINT) {
    bits = static_cast<uint32t>(dakt::lround(depth * kDepth24Max));
  } else {
    bits = dakt::bit_cast<uint32t>(static_cast<float>(depth));
  }

  dakt::memcpy(host.at(part, x, y, 0U).data(), &bits, sizeof(bits));
}

auto readDepth(const HostImage& host, uint32t x, uint32t y) -> double {
  const auto&   part = host.part(kDepthAspect, 0U, 0U);
  const uint32t Bits = readWord(host.at(part, x, y, 0U), 0U);

  return host.format() == VK_FORMAT_D24_UNORM_S8_UINT
           ? static_cast<double>(Bits & kDepth24Mask) / kDepth24Max
           : static_cast<double>(dakt::bit_cast<float>(Bits));
}

/// @returns A depth buffer that is only drawn to and copied, as the game's
auto createDepth(SwvkDevice& device, VkFormat format, VkExtent2D extent) -> Rc<SwvkImage> {
  SwvkImageCreateInfo info;
  info.type        = VK_IMAGE_TYPE_2D;
  info.format      = format;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = {.width = extent.width, .height = extent.height, .depth = 1U};
  info.numLayers   = 1U;
  info.mipLevels   = 1U;
  info.usage       = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                     | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                     | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  info.stages      = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                     | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                     | VK_PIPELINE_STAGE_TRANSFER_BIT;
  info.access      = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                     | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                     | VK_ACCESS_TRANSFER_READ_BIT
                     | VK_ACCESS_TRANSFER_WRITE_BIT;
  info.layout      = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  info.debugName   = "Depth of the test";
  return device.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

/// @returns An image for the vectors. It does not say that it is written by a shader.
auto createMotion(SwvkDevice& device, VkExtent2D extent) -> Rc<SwvkImage> {
  return createImage(device,
                     {
                      .format = VK_FORMAT_R16G16_SFLOAT,
                      .extent = {.width = extent.width, .height = extent.height, .depth = 1U}
  });
}

auto createView(SwvkImage& image, VkImageAspectFlags aspects, VkImageUsageFlagBits usage)
  -> Rc<SwvkImageView> {
  SwvkImageViewKey key;
  key.viewType   = VK_IMAGE_VIEW_TYPE_2D;
  key.format     = image.info().format;
  key.usage      = usage;
  key.aspects    = aspects;
  key.mipCount   = 1U;
  key.layerCount = 1U;
  return image.createView(key);
}

/// @brief How far the vectors are from the right ones
struct Result {
    /// In pixels
    double worst       = 0.0;
    /// In steps of a half float, after the error of the shader
    double  worstSteps = 0.0;
    double  longest    = 0.0;
    uint32t nonZero    = 0U;
};

template <typename Depth>
auto compare(const Bytes& texels, const SwvkMotionCameras& cameras, const Depth& getDepth)
  -> Result {
  /// Largest error of the floats in the shader, see core_motion_vectors_test
  constexpr double kShaderError = 0.002;

  Result           result;

  for (uint32t y = 0U; y < cameras.extent.height; y++) {
    for (uint32t x = 0U; x < cameras.extent.width; x++) {
      const Vector2 Expected = referenceMotion(cameras, x, y, getDepth(x, y));
      const Vector2 Found    = getMotion(texels, cameras.extent.width, x, y);

      for (usize i = 0U; i < Found.size(); i++) {
        const double dError = dakt::abs(Found[i] - Expected[i]);
        result.worst        = dakt::max(result.worst, dError);
        result.worstSteps   = dakt::max(
          result.worstSteps, dakt::max(dError - kShaderError, 0.0) / getHalfStep(Expected[i]));
        result.longest  = dakt::max(result.longest, dakt::abs(Expected[i]));
        result.nonZero += Found[i] != 0.0 ? 1U : 0U;
      }
    }
  }

  return result;
}

void checkPass(test::Checker& checker, const RealDevice& real, VkFormat format) {
  constexpr float kClearDepth  = 0.5F;
  // The shader rounds to the nearest half float
  constexpr double      kSteps = 0.5;

  SwvkDevice&           device = *real.device();
  const TemporaryFolder Folder;

  const Rc<SwvkImage>   Depth  = createDepth(device, format, kExtent);
  const Rc<SwvkImage>   Motion = createMotion(device, kExtent);

  Sequence              random;
  HostImage             host(*Depth);
  host.randomize(random);

  for (uint32t y = 0U; y < kExtent.height; y++) {
    for (uint32t x = 0U; x < kExtent.width; x++) {
      writeDepth(host, x, y, getPattern(x, y, kExtent));
    }
  }

  const HostImage MotionHost(*Motion);
  Recording       context(real.device());
  writeImage(context, Depth, host);

  const Rc<SwvkImageView> DepthView =
    createView(*Depth, kDepthStencil, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
  const Rc<SwvkImageView> MotionView =
    createView(*Motion, kColorAspect, VK_IMAGE_USAGE_SAMPLED_BIT);

  const auto GetDepth = [&host](uint32t x, uint32t y) -> double { return readDepth(host, x, y); };

  for (const auto& [current, previous] : kJitters) {
    SwvkMotionCameras cameras = makeCameras(kNow, kBefore, kExtent);
    cameras.jitter            = current;
    cameras.previousJitter    = previous;

    context->computeMotionVectors(MotionView, DepthView, makeMotionVectorInfo(cameras));
    const Rc<SwvkBuffer> Moving = readImage(context, Motion, MotionHost);

    SwvkMotionCameras    still  = makeCameras(kNow, kNow, kExtent);
    still.jitter                = current;
    still.previousJitter        = previous;

    context->computeMotionVectors(MotionView, DepthView, makeMotionVectorInfo(still));
    const Rc<SwvkBuffer> Still = readImage(context, Motion, MotionHost);
    context.finish();

    const Result Moved = compare(readBytes(*Moving), cameras, GetDepth);
    checker.check(Moved.worstSteps <= kSteps, "every pixel has the vector of the reference");
    checker.check(Moved.nonZero > 0U, "there is motion");
    checker.check(compare(readBytes(*Still), still, GetDepth).nonZero == 0U,
                  "exactly no motion with a camera that stands still");

    dakt::cout
      << "  format "
      << static_cast<uint32t>(format)
      << ": largest error "
      << Moved.worst
      << " pixels, "
      << Moved.worstSteps
      << " steps of a half float, longest vector "
      << Moved.longest
      << '\n';
  }

  // The files have the same contents, and the context goes on after them
  const SwvkMotionCameras Cameras = makeCameras(kNow, kBefore, kExtent);
  context->computeMotionVectors(MotionView, DepthView, makeMotionVectorInfo(Cameras));
  context->dumpImage(MotionView, Folder.file("new/folder/motion.img"));
  context->dumpImage(DepthView, Folder.file("depth.img"));

  const Dump MotionDump = parseDump(Folder.file("new/folder/motion.img"));
  checker.check(MotionDump.isValid
                  && MotionDump.width
                  == kExtent.width
                  && MotionDump.height
                  == kExtent.height
                  && MotionDump.format
                  == VK_FORMAT_R16G16_SFLOAT
                  && MotionDump.texelSize
                  == sizeof(uint32t),
                "the header of the vectors");
  checker.check(
    MotionDump.isValid && compare(MotionDump.texels, Cameras, GetDepth).worstSteps <= kSteps,
    "the file has the vectors");

  const Dump DepthDump = parseDump(Folder.file("depth.img"));
  checker.check(DepthDump.isValid
                  && DepthDump.format
                  == static_cast<uint32t>(format)
                  && DepthDump.texelSize
                  == sizeof(uint32t),
                "the header of the depth");

  const auto& depthPart = host.part(kDepthAspect, 0U, 0U);
  checker.check(
    DepthDump.isValid
      && dakt::ranges::equal(DepthDump.texels,
                             dakt::span(host.data()).subspan(depthPart.offset, depthPart.size())),
    "the file has the depth, without the unused bits");

  // The pass has not changed depth and stencil
  const Rc<SwvkBuffer> After = readImage(context, Depth, host);
  context.finish();
  checker.check(host.matches(*After), "depth and stencil keep their contents");

  // It can be written again, waits for the pass, and the next pass for that. Then NGX would follow.
  context->computeMotionVectors(MotionView, DepthView, makeMotionVectorInfo(Cameras));
  context->clearImageView(DepthView,
                          {
  },
                          Depth->mipLevelExtent(0U),
                          kDepthStencil,
                          {.depthStencil = {.depth = kClearDepth, .stencil = 1U}});
  context->computeMotionVectors(MotionView, DepthView, makeMotionVectorInfo(Cameras));
  static_cast<void>(context->beginExternalRendering());
  const Rc<SwvkBuffer> Cleared = readImage(context, Motion, MotionHost);
  context.finish();

  const auto GetCleared = [format](uint32t /*x*/, uint32t /*y*/) -> double {
    return format == VK_FORMAT_D24_UNORM_S8_UINT
             ? static_cast<double>(dakt::lround(kClearDepth * kDepth24Max)) / kDepth24Max
             : static_cast<double>(kClearDepth);
  };
  checker.check(compare(readBytes(*Cleared), Cameras, GetCleared).worstSteps <= kSteps,
                "the depth can be written and read again");
}

/// Colors as they are stored, and nothing for what has no place in the format
void checkOtherDumps(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D  kSize = {.width = 37U, .height = 5U, .depth = 1U};

  const TemporaryFolder Folder;
  Sequence              random;
  Recording             context(real.device());

  for (const VkFormat Format :
       {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT}) {
    const auto Image =
      test::images::createRandom(context, random, {.format = Format, .extent = kSize});
    const dakt::string Path = Folder.file("color.img");
    context->dumpImage(createView(*Image.image, kColorAspect, VK_IMAGE_USAGE_SAMPLED_BIT), Path);

    const Dump Color = parseDump(Path);
    checker.check(Color.isValid
                    && Color.width
                    == kSize.width
                    && Color.height
                    == kSize.height
                    && Color.format
                    == static_cast<uint32t>(Format)
                    && dakt::ranges::equal(
                      Color.texels, dakt::span(Image.host.data()).first(Color.texels.size())),
                  "colors as stored");
  }

  const auto Compressed = test::images::createRandom(
    context, random, {.format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK, .extent = kSize});
  const dakt::string Path = Folder.file("compressed.img");
  context->dumpImage(createView(*Compressed.image, kColorAspect, VK_IMAGE_USAGE_SAMPLED_BIT), Path);
  checker.check(!dakt::filesystem::exists(str::toPath(Path)), "no file for compressed images");
}

void measureCost(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent2D kSize   = {.width = 3'440U, .height = 1'440U};
  constexpr uint32t    kRuns   = 60U;
  constexpr double     kNsToUs = 1e-3;

  SwvkDevice&          device  = *real.device();
  const Rc<SwvkImage>  Depth   = createDepth(device, VK_FORMAT_D24_UNORM_S8_UINT, kSize);
  const Rc<SwvkImage>  Motion  = createMotion(device, kSize);

  HostImage            host(*Depth);

  for (uint32t y = 0U; y < kSize.height; y++) {
    for (uint32t x = 0U; x < kSize.width; x++) {
      writeDepth(host, x, y, getPattern(x, y, kSize));
    }
  }

  Recording context(real.device());
  writeImage(context, Depth, host);

  const Rc<SwvkImageView> DepthView =
    createView(*Depth, kDepthStencil, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
  const Rc<SwvkImageView> MotionView =
    createView(*Motion, kColorAspect, VK_IMAGE_USAGE_SAMPLED_BIT);
  const auto Info = makeMotionVectorInfo(makeCameras(kNow, kBefore, kSize));

  // Moves both images to where they can be used
  context->computeMotionVectors(MotionView, DepthView, Info);
  context.finish();

  dakt::vector<double> times;

  for (uint32t run = 0U; run < kRuns; run++) {
    const Rc<SwvkQuery> First = device.createGpuQuery(VK_QUERY_TYPE_TIMESTAMP, 0U);
    const Rc<SwvkQuery> Last  = device.createGpuQuery(VK_QUERY_TYPE_TIMESTAMP, 0U);
    First->begin();
    Last->begin();
    static_cast<void>(context->beginExternalRendering());
    context->writeTimestamp(First);
    context->computeMotionVectors(MotionView, DepthView, Info);
    static_cast<void>(context->beginExternalRendering());
    context->writeTimestamp(Last);
    First->end();
    Last->end();
    context.finish();

    SwvkQueryData first;
    SwvkQueryData last;

    if (First->getData(first)
        == SwvkGpuQueryStatus::kAvailable
        && Last->getData(last)
        == SwvkGpuQueryStatus::kAvailable) {
      const auto Period =
        static_cast<double>(device.properties().core.properties.limits.timestampPeriod);
      times.push_back(static_cast<double>(last.value - first.value) * Period * kNsToUs);
    }
  }

  checker.check(times.size() == kRuns, "every run was measured");

  if (!times.empty()) {
    dakt::ranges::sort(times);
    dakt::cout
      << "  3440x1440 on the GPU: at least "
      << times.front()
      << " us, median "
      << times[times.size() / 2U]
      << " us, at most "
      << times.back()
      << " us\n";
  }
}

void run(test::Checker& checker) {
  // Checks every access that the layer knows of against the barriers
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  test::real::forEachModel(checker, [&checker](RealDevice& real) -> void {
    checkPass(checker, real, VK_FORMAT_D24_UNORM_S8_UINT);
    checkPass(checker, real, VK_FORMAT_D32_SFLOAT_S8_UINT);
    checkOtherDumps(checker, real);
  });

  // Image layouts that change, which drivers with unified layouts do not need
  RealDevice layouts(checker, {.config = "swvk.enableUnifiedImageLayouts = False"});
  checkPass(checker, layouts, VK_FORMAT_D24_UNORM_S8_UINT);
  layouts.finish();

  // The layer has judged the same calls above, and would be part of the time
  RealDevice real(checker, {.validate = false});
  measureCost(checker, real);
  real.finish();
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
