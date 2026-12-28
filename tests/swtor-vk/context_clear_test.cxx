/// @file context_clear_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the load operations and layouts of clears, which pixels do not show everywhere
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <span>
#include <string>
#include <string_view>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_renderpass.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake                        = test::fake::renderpass;
namespace cmd                         = test::fake::cmd;

constexpr VkImageAspectFlags kDepth   = VK_IMAGE_ASPECT_DEPTH_BIT;
constexpr VkImageAspectFlags kStencil = VK_IMAGE_ASPECT_STENCIL_BIT;

constexpr auto               kLoad    = VK_ATTACHMENT_LOAD_OP_LOAD;
constexpr auto               kClear   = VK_ATTACHMENT_LOAD_OP_CLEAR;
constexpr auto               kDiscard = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
constexpr auto               kStore   = VK_ATTACHMENT_STORE_OP_STORE;

constexpr VkRect2D           kPart    = {
 .offset = {     .x = 4,       .y = 2},
 .extent = {.width = 8U, .height = 4U},
};

/// @brief A context on a fake device, with one image
class Setup {

  public:
    Setup(const fake::DeviceOptions& options, VkFormat format, VkImageUsageFlags usage)
        : m_device(fake::createDevice(options))
        , m_context(makeRc<SwvkContext>(m_device)) {
      constexpr VkExtent3D kExtent = {.width = 64U, .height = 32U, .depth = 1U};

      m_context->beginRecording(m_device->createCommandList());

      SwvkImageCreateInfo info;
      info.format      = format;
      info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
      info.extent      = kExtent;
      info.numLayers   = 1U;
      info.mipLevels   = 1U;
      info.usage  = usage
                    | VK_IMAGE_USAGE_SAMPLED_BIT
                    | (usage == VK_IMAGE_USAGE_STORAGE_BIT ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                                                           : VkImageUsageFlags{0U});
      info.stages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      info.access = VK_ACCESS_SHADER_READ_BIT;
      info.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      m_image     = m_device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

      SwvkImageViewKey key;
      key.viewType   = VK_IMAGE_VIEW_TYPE_2D;
      key.usage      = usage;
      key.format     = format;
      key.aspects    = m_image->formatInfo()->aspectMask;
      key.mipCount   = 1U;
      key.layerCount = 1U;
      key.layout     = usage == VK_IMAGE_USAGE_STORAGE_BIT
                         ? VK_IMAGE_LAYOUT_GENERAL
                         : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
      m_view         = m_image->createView(key);
    }

    [[nodiscard]] auto operator->() const noexcept -> SwvkContext* { return m_context.ptr(); }

    [[nodiscard]] auto image() const noexcept -> const Rc<SwvkImage>& { return m_image; }

    [[nodiscard]] auto view() const noexcept -> const Rc<SwvkImageView>& { return m_view; }

    /// @brief Executes everything that waits, and returns to the regular layout
    void flush() const {
      m_context->transformImage(m_image,
                                m_image->getAvailableSubresources(),
                                m_image->info().layout,
                                m_image->info().layout);
    }

    /// @brief Forgets the first transition, before which the image has no contents
    void resetDiscards() { m_first_discards = countAll(); }

    /// @returns Number of transitions of the image that throw its contents away
    [[nodiscard]] auto countDiscards() const -> usize { return countAll() - m_first_discards; }

    void               finish(test::Checker& checker) const {
      m_device->submitCommandList(m_context->endRecording(nullptr), 0U);
      m_device->waitForIdle();
      checker.check(cmd::state().errors == 0, "Vulkan is used correctly");
    }

  private:
    Rc<SwvkDevice>     m_device;
    Rc<SwvkContext>    m_context;
    Rc<SwvkImage>      m_image;
    Rc<SwvkImageView>  m_view;
    usize              m_first_discards = 0U;

    [[nodiscard]] auto countAll() const -> usize {
      const dakt::string Text  = dakt::format("{}, {}, {}",
                                              static_cast<int>(VK_IMAGE_LAYOUT_UNDEFINED),
                                              static_cast<int>(m_view->getLayout()),
                                              cmd::name(m_image->handle()));
      usize              count = 0U;

      for (const auto& pool : cmd::state().pools) {
        for (const auto& buffer : pool->buffers) {
          for (const dakt::string& line : buffer->commands) {
            count += line.contains(Text) ? 1U : 0U;
          }
        }
      }

      return count;
    }
};

[[nodiscard]] auto hasOps(const fake::Attachment& attachment,
                          VkAttachmentLoadOp      loadOp,
                          VkAttachmentStoreOp     storeOp) -> bool {
  return attachment.loadOp == loadOp && attachment.storeOp == storeOp;
}

/// @brief Clears one aspect, both, or one while the other is discarded
void checkAspects(test::Checker& checker, const fake::DeviceOptions& options) {
  Setup Fixture(options, VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);

  // An aspect that is not cleared
  const auto KeepLoad  = options.maintenance7 ? VK_ATTACHMENT_LOAD_OP_NONE : kLoad;
  const auto KeepStore = options.maintenance7 ? VK_ATTACHMENT_STORE_OP_NONE : kStore;

  Fixture->clearRenderTarget({.view = Fixture.view()}, kDepth | kStencil, {}, 0U);
  checker.check(fake::state().passes.empty(), "a clear waits");
  Fixture.flush();
  checker.check(fake::state().passes.size()
                  == 1U
                  && hasOps(fake::state().passes[0U].depth, kClear, kStore)
                  && hasOps(fake::state().passes[0U].stencil, kClear, kStore),
                "both aspects");
  Fixture.resetDiscards();

  Fixture->clearRenderTarget({.view = Fixture.view()}, kDepth, {}, 0U);
  Fixture.flush();
  checker.check(fake::state().passes.size()
                  == 2U
                  && hasOps(fake::state().passes[1U].depth, kClear, kStore)
                  && hasOps(fake::state().passes[1U].stencil, KeepLoad, KeepStore)
                  && Fixture.countDiscards()
                  == 0U,
                "stencil is kept");

  Fixture->clearRenderTarget({.view = Fixture.view()}, kStencil, {}, kDepth);
  Fixture.flush();
  checker.check(
    fake::state().passes.size()
      == 3U
      && hasOps(fake::state().passes[2U].depth, kDiscard, VK_ATTACHMENT_STORE_OP_DONT_CARE)
      && hasOps(fake::state().passes[2U].stencil, kClear, kStore)
      && Fixture.countDiscards()
      == 1U,
    "depth is discarded");

  // A discard alone is not worth a render pass
  Fixture->clearRenderTarget({.view = Fixture.view()}, 0U, {}, kDepth);
  Fixture.flush();
  checker.check(fake::state().passes.size() == 3U, "nothing is cleared");

  Fixture->clearImageView(Fixture.view(),
                          {.x = kPart.offset.x, .y = kPart.offset.y, .z = 0},
                          {.width = kPart.extent.width, .height = kPart.extent.height, .depth = 1U},
                          kStencil,
                          {});
  checker.check(fake::state().passes.size()
                  == 4U
                  && hasOps(fake::state().passes[3U].depth, KeepLoad, KeepStore)
                  && hasOps(fake::state().passes[3U].stencil, kClear, kStore)
                  && fake::state().passes[3U].area.offset
                  == kPart.offset
                  && fake::state().passes[3U].area.extent
                  == kPart.extent
                  && Fixture.countDiscards()
                  == 1U,
                "a part of one aspect");
  Fixture.finish(checker);
}

/// @brief Checks when a compute shader keeps the contents of an image
void checkStorage(test::Checker& checker, const fake::DeviceOptions& options) {
  constexpr VkImageAspectFlags kColor = VK_IMAGE_ASPECT_COLOR_BIT;

  // Images that cannot be rendered to never go through the undefined layout, so this one can be
  Setup Fixture(options, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_STORAGE_BIT);

  Fixture->clearImageView(Fixture.view(), {}, Fixture.image()->info().extent, kColor, {});
  Fixture.flush();
  Fixture.resetDiscards();

  Fixture->clearImageView(Fixture.view(), {}, {.width = 1U, .height = 1U, .depth = 1U}, kColor, {});
  checker.check(Fixture.countDiscards() == 0U, "a part of a storage image");
  Fixture.flush();

  Fixture->clearImageView(Fixture.view(), {}, Fixture.image()->info().extent, kColor, {});
  checker.check(Fixture.countDiscards() == 1U && fake::state().passes.empty(),
                "a whole storage image");
  Fixture.finish(checker);
}

VKAPI_ATTR auto VKAPI_CALL createPipelines(VkDevice /*device*/,
                                           VkPipelineCache /*cache*/,
                                           uint32t count,
                                           const VkComputePipelineCreateInfo* /*infos*/,
                                           const VkAllocationCallbacks* /*allocator*/,
                                           VkPipeline* pipelines) -> VkResult {
  dakt::ranges::fill(dakt::span(pipelines, count), cmd::makeHandle<VkPipeline>(1U));
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroyPipeline(VkDevice /*device*/,
                                           VkPipeline /*pipeline*/,
                                           const VkAllocationCallbacks* /*allocator*/) {
}

void run(test::Checker& checker) {
  using util::functionCast;

  test::fake::addDeviceFunctions(dakt::to_array<test::fake::FunctionEntry>({
   {"vkCreateComputePipelines", functionCast<PFN_vkVoidFunction>(&createPipelines)},
   {       "vkDestroyPipeline", functionCast<PFN_vkVoidFunction>(&destroyPipeline)},
  }));
  fake::install();

  for (const bool bUnified : {false, true}) {
    for (const bool bSeparate : {false, true}) {
      checkAspects(checker, {.unifiedLayouts = bUnified, .maintenance7 = bSeparate});
    }

    checkStorage(checker, {.unifiedLayouts = bUnified});
  }

  checker.check(cmd::isClean(), "nothing is left");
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
