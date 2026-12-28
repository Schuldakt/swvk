/// @file fake_vulkan_hud.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What presenting an image with the HUD needs, on the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_HUD_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_HUD_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <hud/hud_renderer.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <support/fake_vulkan_renderpass.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/presenter.hxx>
#include <sync/signal.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// Usage: call install() once, and nothing else's install(): it brings in the render pass and
// command buffer fakes, and pipelines whose create infos can be looked at. Then create a Stage per
// device.
namespace test::fake::hud {

using DeviceOptions = renderpass::DeviceOptions;

/// @brief Adds all functions to the fake driver. Call it once, before a device is created.
inline void install() {
  using util::functionCast;

  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    {"vkCreateGraphicsPipelines", functionCast<PFN_vkVoidFunction>(&pipeline::detail::createGraphicsPipelines)},
    {"vkCreateComputePipelines", functionCast<PFN_vkVoidFunction>(&pipeline::detail::createComputePipelines)},
    {"vkDestroyPipeline", functionCast<PFN_vkVoidFunction>(&pipeline::detail::destroyPipeline)},
  }));
  // clang-format on

  renderpass::install();
}

namespace detail {

VKAPI_ATTR inline void VKAPI_CALL destroySurface(VkInstance /*instance*/,
                                                 VkSurfaceKHR surface,
                                                 const VkAllocationCallbacks* /*allocator*/) {
  // The presenters here never have one
  cmd::detail::expect(surface == VK_NULL_HANDLE);
}

VKAPI_ATTR inline auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  return dakt::string_view(name) == "vkDestroySurfaceKHR"
           ? util::functionCast<PFN_vkVoidFunction>(&destroySurface)
           : cmd::getInstanceProcAddr(instance, name);
}

/// @brief Creates a device like that of the render pass fakes, which can also have presenters
[[nodiscard]] inline auto createDevice(const DeviceOptions& options) -> Rc<SwvkDevice> {
  constexpr VkDeviceSize kHeapSize = 256U * memory::kMib;

  pipeline::reset();
  cmd::reset();
  renderpass::state() = renderpass::State();

  Device device;
  descriptor::useModel(device, descriptor::Model::kLegacy, false);
  device.driverId         = options.driver;
  device.adjustFeatures   = &renderpass::detail::adjustFeatures;
  device.adjustProperties = &renderpass::detail::adjustProperties;

  for (VkMemoryHeap& heap : device.heaps) {
    heap.size = kHeapSize;
  }

  ::SetEnvironmentVariableA("SWVK_CONFIG", options.config);
  ::SetEnvironmentVariableA("SWVK_DEBUG", options.debug);
  driver().devices = {device};

  // The device keeps the instance alive
  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &detail::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

} // namespace detail

/// @brief A device with a context that records
class Stage {

  public:
    explicit Stage(const DeviceOptions& options = {})
        : m_device(detail::createDevice(options))
        , m_context(m_device->createContext()) {
      m_context->beginRecording(m_device->createCommandList());
    }

    ~Stage()                                             = default;

    Stage(const Stage&)                                  = delete;
    Stage(Stage&&)                                       = delete;
    auto               operator=(const Stage&) -> Stage& = delete;
    auto               operator=(Stage&&) -> Stage&      = delete;

    [[nodiscard]] auto device() const noexcept -> const Rc<SwvkDevice>& { return m_device; }

    [[nodiscard]] auto context() const noexcept -> SwvkContext& { return *m_context; }

    /// @returns The command list of the context, ready for commands
    [[nodiscard]] auto list() const -> Rc<SwvkCommandList> {
      return m_context->beginExternalRendering();
    }

    /// @brief Submits what was recorded and waits for it
    void submit() const {
      m_context->flushCommandList(nullptr, 0U);
      m_device->waitForIdle();
    }

    /// @returns The commands that were recorded since the last submission
    /// @param isInit Whether to return those that run before everything else
    [[nodiscard]] static auto commands(bool isInit = false) -> dakt::vector<dakt::string> {
      dakt::vector<dakt::string> result;

      for (const auto& pool : cmd::state().pools) {
        for (const auto& buffer : pool->buffers) {
          // Only the regular commands have render passes
          const bool bRegular =
            dakt::ranges::any_of(buffer->commands, [](const dakt::string& command) -> bool {
              return command.starts_with("BeginRendering");
            });

          if (buffer->state == cmd::BufferState::kRecording && bRegular != isInit) {
            result.insert(result.end(), buffer->commands.begin(), buffer->commands.end());
          }
        }
      }

      return result;
    }

    /// @returns The names of the commands, with spaces in between
    [[nodiscard]] static auto names(bool isInit = false) -> dakt::string {
      dakt::string result;

      for (const dakt::string& command : commands(isInit)) {
        result += result.empty() ? "" : " ";
        result += command.substr(0U, command.find('('));
      }

      return result;
    }

  private:
    Rc<SwvkDevice>  m_device;
    Rc<SwvkContext> m_context;
};

/// @brief Creates an image that can be presented or presented to
[[nodiscard]] inline auto
createImage(SwvkDevice&           device,
            VkFormat              format,
            VkExtent2D            extent,
            VkSampleCountFlagBits samples    = VK_SAMPLE_COUNT_1_BIT,
            VkColorSpaceKHR       colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) -> Rc<SwvkImage> {
  SwvkImageCreateInfo info;
  info.format      = format;
  info.sampleCount = samples;
  info.extent      = {.width = extent.width, .height = extent.height, .depth = 1U};
  info.numLayers   = 1U;
  info.mipLevels   = 1U;
  info.usage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  info.stages =
    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  info.access     = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
  info.layout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  info.colorSpace = colorSpace;
  return device.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

[[nodiscard]] inline auto createView(SwvkImage& image, VkImageUsageFlagBits usage)
  -> Rc<SwvkImageView> {
  SwvkImageViewKey key;
  key.viewType   = VK_IMAGE_VIEW_TYPE_2D;
  key.usage      = usage;
  key.format     = image.info().format;
  key.aspects    = VK_IMAGE_ASPECT_COLOR_BIT;
  key.mipCount   = 1U;
  key.layerCount = 1U;
  return image.createView(key);
}

/// @brief A presenter without a surface, for items that ask for the time of a frame
[[nodiscard]] inline auto createPresenter(const Rc<SwvkDevice>& device) -> Rc<Presenter> {
  return makeRc<Presenter>(
    device,
    Rc<swvk::sync::Signal>(),
    PresenterDesc{.deferSurfaceCreation = true},
    [](VkSurfaceKHR* /*surface*/) -> VkResult { return VK_ERROR_INITIALIZATION_FAILED; });
}

/// @brief Text that a renderer has collected
struct Line {
    int32t       x     = 0;
    int32t       y     = 0;
    uint32t      color = swvk::hud::kHudWhite;
    dakt::string text;
    uint32t      size                                           = swvk::hud::kHudTextSize;

    auto         operator==(const Line&) const noexcept -> bool = default;
};

[[nodiscard]] inline auto linesOf(const swvk::hud::HudRenderer& renderer) -> dakt::vector<Line> {
  dakt::vector<Line> result;

  for (const swvk::hud::HudTextDrawInfo& draw : renderer.textDraws()) {
    result.push_back(
      {.x     = draw.posX,
       .y     = draw.posY,
       .color = draw.color,
       .text  = dakt::string(renderer.textData().substr(draw.textOffset, draw.textLength)),
       .size  = draw.fontSize});
  }

  return result;
}

} // namespace test::fake::hud

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_HUD_HXX
