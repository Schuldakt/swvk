/// @file context_storage_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks how the context initializes and moves resources, in cases that take a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/objects.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake                          = test::fake::cmd;
namespace memory                        = test::fake::memory;

using Lines                             = dakt::vector<dakt::string>;

constexpr VkMemoryPropertyFlags kVidmem = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

/// More than any function is called
constexpr uint32t kAlwaysFails          = 1'000U;

/// @brief A context on a device of its own, whose command lists are never executed
class Setup {

  public:
    explicit Setup(const fake::DeviceOptions& options = {})
        : m_device((fake::reset(), fake::createDevice(options)))
        , m_context(makeRc<SwvkContext>(m_device)) {
      begin();
    }

    [[nodiscard]] auto operator->() const noexcept -> SwvkContext* { return m_context.ptr(); }

    [[nodiscard]] auto device() const noexcept -> SwvkDevice& { return *m_device; }

    /// @brief Ends the command list and begins the next one
    /// @param transfer Whether to return the commands for the transfer queue, or all others
    /// @returns The commands of the list
    [[nodiscard]] auto finish(bool transfer) -> Lines {
      const Rc<SwvkCommandList> List   = m_context->endRecording(nullptr);
      const uint32t             Family = m_device->queues().transfer.queueFamily;
      Lines                     result;

      for (const auto& pool : fake::state().pools) {
        for (const auto& buffer : pool->buffers) {
          if ((pool->queueFamily == Family) == transfer) {
            result.insert(result.end(), buffer->commands.begin(), buffer->commands.end());
          }

          buffer->commands.clear();
        }
      }

      begin();
      return result;
    }

  private:
    Rc<SwvkDevice>  m_device;
    Rc<SwvkContext> m_context;

    void            begin() { m_context->beginRecording(m_device->createCommandList()); }
};

auto count(const Lines& lines, dakt::string_view command) -> usize {
  return static_cast<usize>(dakt::ranges::count_if(
    lines, [command](const dakt::string& line) -> bool { return line.starts_with(command); }));
}

/// @returns Whether there is a line that begins and ends with the given texts
auto contains(const Lines& lines, dakt::string_view command, dakt::string_view end) -> bool {
  return dakt::ranges::any_of(lines, [command, end](const dakt::string& line) -> bool {
    return line.starts_with(command) && line.ends_with(end);
  });
}

auto createImage(SwvkDevice&       device,
                 VkFormat          format,
                 uint32t           size,
                 uint32t           layers,
                 uint32t           mips,
                 VkImageUsageFlags usage = 0U) -> Rc<SwvkImage> {
  SwvkImageCreateInfo info;
  info.format      = format;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = {.width = size, .height = size, .depth = 1U};
  info.numLayers   = layers;
  info.mipLevels   = mips;
  info.usage       = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  info.stages      = VK_PIPELINE_STAGE_TRANSFER_BIT;
  info.access      = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
  info.layout      = VK_IMAGE_LAYOUT_GENERAL;
  return device.createImage(info, kVidmem);
}

auto createBuffer(SwvkDevice& device, VkDeviceSize size, VkBufferUsageFlags usage)
  -> Rc<SwvkBuffer> {
  return device.createBuffer(
    {
     .size   = size,
     .usage  = usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
     .stages = VK_PIPELINE_STAGE_TRANSFER_BIT,
     .access = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
    },
    kVidmem);
}

/// @brief Compressed images without a buffer on their memory, which are filled from a zero buffer
void checkZeroBuffer(test::Checker& checker, bool transferQueue) {
  constexpr VkFormat kFormat = VK_FORMAT_BC3_UNORM_BLOCK;
  constexpr uint32t  kSmall  = 64U;
  // 2.25 MiB of blocks
  constexpr uint32t kLarge   = 1'536U;
  constexpr uint32t kLayers  = 6U;
  constexpr uint32t kMips    = 3U;

  Setup             setup({.transferQueue = transferQueue});
  memory::state().prefersDedicated = true;

  {
    const Rc<SwvkImage> First  = createImage(setup.device(), kFormat, kSmall, kLayers, kMips);
    const Rc<SwvkImage> Second = createImage(setup.device(), kFormat, kSmall, 1U, 1U);
    const Rc<SwvkImage> Large  = createImage(setup.device(), kFormat, kLarge, 1U, 1U);

    checker.check(First->storage()->getBufferInfo().buffer == VK_NULL_HANDLE,
                  "memory without a buffer");

    setup->initImage(First, VK_IMAGE_LAYOUT_UNDEFINED);
    setup->initImage(Second, VK_IMAGE_LAYOUT_UNDEFINED);

    const Lines Small = setup.finish(true);
    checker.check(count(Small, "CopyBufferToImage2") == (kLayers * kMips) + 1U,
                  "one copy for each subresource");
    checker.check(
      count(Small, "FillBuffer") == 1U && contains(Small, "FillBuffer", ", 1048576, 0)"),
      "both use the same zero buffer");

    setup->initImage(Large, VK_IMAGE_LAYOUT_UNDEFINED);

    const Lines Bigger = setup.finish(true);
    checker.check(count(Bigger, "CopyBufferToImage2")
                    == 1U
                    && count(Bigger, "FillBuffer")
                    == 1U
                    && contains(Bigger, "FillBuffer", ", 3145728, 0)"),
                  "a larger image takes a larger zero buffer");

    setup->initImage(First, VK_IMAGE_LAYOUT_UNDEFINED);
    checker.check(count(setup.finish(true), "FillBuffer") == 0U, "which is kept");
  }

  memory::state().prefersDedicated = false;
}

/// @brief Buffers that are not a part of a larger one, with sizes that a fill cannot handle
void checkOddBuffers(test::Checker& checker) {
  constexpr VkDeviceSize kSmall = 4'099U;
  constexpr VkDeviceSize kLarge = (VkDeviceSize{1U} << 20U) + 3U;

  Setup                  setup;

  // The backend creates these on their own
  const VkBufferUsageFlags Usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT;
  const Rc<SwvkBuffer>     Small = createBuffer(setup.device(), kSmall, Usage);
  const Rc<SwvkBuffer>     Large = createBuffer(setup.device(), kLarge, Usage);
  checker.check(Small->storage()->flags().test(SwvkAllocationFlag::kOwnsBuffer), "its own buffer");

  setup->initBuffer(Small);
  Lines lines = setup.finish(true);
  checker.check(count(lines, "FillBuffer") == 1U && count(lines, "CopyBuffer2") == 1U,
                "a small buffer is only copied to, after the zero buffer is filled");
  checker.check(contains(lines, "CopyBuffer2", "{0, 0, 4099}]})"), "with a single copy");

  setup->initBuffer(Large);
  lines = setup.finish(true);
  checker.check(contains(lines, "FillBuffer", ", 0, 1048576, 0)")
                  && contains(lines, "CopyBuffer2", "{0, 1048576, 3}]})"),
                "only the last bytes of a large buffer are copied");
}

/// @brief Requests for usage that the driver, or the memory, does not allow
void checkRejected(test::Checker& checker) {
  constexpr dakt::array<VkFormat, 1U> kSampledFormat = {VK_FORMAT_R8G8B8A8_UNORM};

  Setup                               setup;
  memory::state().prefersDedicated = true;

  {
    const Rc<SwvkImage> Image = createImage(setup.device(), VK_FORMAT_B8G8R8A8_UNORM, 4U, 1U, 1U);
    setup->initImage(Image, VK_IMAGE_LAYOUT_UNDEFINED);

    const auto         Storage = Image->storage();
    SwvkImageUsageInfo usage;
    usage.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    checker.check(!setup->ensureImageCompatibility(Image, usage), "the format cannot be sampled");

    usage.viewFormats                = kSampledFormat;
    memory::state().allocateFailures = kAlwaysFails;
    checker.check(!setup->ensureImageCompatibility(Image, usage), "there is no memory");
    checker.check(
      Image->storage() == Storage && (Image->info().usage & VK_IMAGE_USAGE_SAMPLED_BIT) == 0U,
      "nothing has changed");

    memory::state().allocateFailures = 0U;
    checker.check(setup->ensureImageCompatibility(Image, usage) && Image->storage() != Storage,
                  "a view format can be sampled");

    constexpr VkImageCreateFlags kFlags =
      VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    checker.check((Image->info().flags & kFlags) == kFlags, "with the flags for it");
    checker.check(count(setup.finish(false), "CopyImage2") == 1U, "one copy");
  }

  memory::state().prefersDedicated = false;
}

/// @brief What the memory allocator asks for at the end of a command list
void checkQueued(test::Checker& checker) {
  Setup      setup({.debug = "capture"});

  const auto Request = [&setup](SwvkPagedResource* resource) -> void {
    setup.device().objects().memoryManager().requestMakeResident(resource,
                                                                 SwvkAllocationMode::kNoFallback);
  };

  memory::state().prefersDedicated = true;

  {
    const Rc<SwvkImage> Image        = createImage(setup.device(), VK_FORMAT_D16_UNORM, 4U, 2U, 2U);
    const auto          Before       = Image->storage();

    memory::state().allocateFailures = kAlwaysFails;
    Request(Image.ptr());
    checker.check(!contains(setup.finish(false), "BeginDebugUtilsLabelEXT", "(Memory defrag)")
                    && Image->storage()
                    == Before,
                  "nothing happens without memory");
    memory::state().allocateFailures = 0U;

    Request(Image.ptr());
    Lines lines = setup.finish(false);
    checker.check(count(lines, "CopyImage2") == 0U && Image->storage() != Before,
                  "an image without contents is not copied");
    checker.check(!Image->isInitialized(Image->getAvailableSubresources()), "it still has none");

    const Rc<SwvkBuffer> Buffer = createBuffer(setup.device(), 4U, 0U);
    setup->initImage(Image, VK_IMAGE_LAYOUT_UNDEFINED);
    setup->initBuffer(Buffer);
    static_cast<void>(setup.finish(false));

    Request(Image.ptr());
    Request(Buffer.ptr());
    lines = setup.finish(false);
    checker.check(count(lines, "CopyImage2")
                    == 1U
                    && count(lines, "CopyBuffer2")
                    == 1U
                    && count(lines, "PipelineBarrier2")
                    == 2U,
                  "two copies share the barriers");
    // From the regular use of the buffer, which is every kind of transfer, to a transfer
    checker.check(count(lines, "PipelineBarrier2({[{4096, 6144, 4096, 6144}], [{") == 1U,
                  "the copy of the buffer waits for earlier uses");
    checker.check(contains(lines, "BeginDebugUtilsLabelEXT", "(Memory defrag)")
                    && count(lines, "EndDebugUtilsLabelEXT")
                    == count(lines, "BeginDebugUtilsLabelEXT"),
                  "with a debug label");
  }

  memory::state().prefersDedicated = false;
}

/// @brief Images that Vulkan can clear, but NVIDIA's driver only if they can be attachments
void checkClears(test::Checker& checker, VkDriverId driver) {
  constexpr VkFormat kFormat = VK_FORMAT_B8G8R8A8_UNORM;
  constexpr uint32t  kSize   = 64U;
  constexpr uint32t  kMips   = 3U;

  Setup              setup({.driver = driver});
  const bool         bNvidia = driver == VK_DRIVER_ID_NVIDIA_PROPRIETARY;

  const auto         Init    = [&](VkFormat format, VkImageUsageFlags usage) -> bool {
    const Rc<SwvkImage> Image = createImage(setup.device(), format, kSize, 1U, kMips, usage);
    setup->initImage(Image, VK_IMAGE_LAYOUT_UNDEFINED);

    const usize Copies = count(setup.finish(true), "CopyBufferToImage2");
    checker.check(Copies == 0U || Copies == kMips, "one copy for each level, or none");
    return Copies == 0U;
  };

  checker.check(Init(kFormat, VK_IMAGE_USAGE_SAMPLED_BIT) != bNvidia, "a texture");
  checker.check(Init(kFormat, VK_IMAGE_USAGE_STORAGE_BIT) != bNvidia, "an image for shaders");
  checker.check(Init(kFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT), "a target is cleared");
  checker.check(
    Init(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)
      && Init(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_USAGE_SAMPLED_BIT),
    "and so is depth");
}

void run(test::Checker& checker) {
  fake::install();

  checkZeroBuffer(checker, true);
  checkZeroBuffer(checker, false);
  checkOddBuffers(checker);
  checkRejected(checker);
  checkQueued(checker);
  checkClears(checker, VK_DRIVER_ID_MESA_RADV);
  checkClears(checker, VK_DRIVER_ID_NVIDIA_PROPRIETARY);
  checker.check(fake::isClean(), "nothing is left, and Vulkan was used correctly");
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;
    dakt::swvk::run(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
