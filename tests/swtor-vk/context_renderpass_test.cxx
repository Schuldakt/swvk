/// @file context_renderpass_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks how the context records render passes, field by field, on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_access.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_renderpass.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/implicit_resolve.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/renderpass.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::renderpass;
namespace cmd  = test::fake::cmd;

using fake::Attachment;
using test::context::Access;
using Words                = dakt::array<uint32t, 4U>;
using Lines                = dakt::vector<dakt::string>;

constexpr uint32t  kWidth  = 64U;
constexpr uint32t  kHeight = 32U;
constexpr VkRect2D kFull   = {
 .offset = {         .x = 0,            .y = 0},
 .extent = {.width = kWidth, .height = kHeight},
};

constexpr VkFormat           kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat           kDepthFormat = VK_FORMAT_D24_UNORM_S8_UINT;

constexpr VkImageAspectFlags kColor       = VK_IMAGE_ASPECT_COLOR_BIT;
constexpr VkImageAspectFlags kDepth       = VK_IMAGE_ASPECT_DEPTH_BIT;
constexpr VkImageAspectFlags kStencil     = VK_IMAGE_ASPECT_STENCIL_BIT;

constexpr const char*        kTiler       = "swvk.tilerMode = True";

constexpr VkClearColorValue  kRed         = {
 .float32 = {1.0F, 0.0F, 0.0F, 1.0F}
};
constexpr uint32t                  kStencilValue = 7U;
constexpr VkClearDepthStencilValue kHalf         = {.depth = 0.5F, .stencil = kStencilValue};

/// All load operations. The last one is what batched clears use for an aspect they leave alone.
constexpr dakt::array kLoadOps                   = {
 VK_ATTACHMENT_LOAD_OP_LOAD,
 VK_ATTACHMENT_LOAD_OP_CLEAR,
 VK_ATTACHMENT_LOAD_OP_DONT_CARE,
 VK_ATTACHMENT_LOAD_OP_NONE,
};

constexpr dakt::array kAccesses = {SwvkAccess::kNone, SwvkAccess::kRead, SwvkAccess::kWrite};

constexpr VkPipelineStageFlags2 kDepthStages =
  VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
constexpr VkPipelineStageFlags2 kOutput = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

[[nodiscard]] auto              wordsOf(const VkClearColorValue& value) noexcept -> Words {
  return dakt::bit_cast<Words>(value);
}

[[nodiscard]] auto isSame(const VkRect2D& a, const VkRect2D& b) noexcept -> bool {
  return a.offset == b.offset && a.extent == b.extent;
}

/// @returns The words of a clear value with only some of the members
[[nodiscard]] auto depthWords(bool hasDepth, bool hasStencil) noexcept -> Words {
  return {
   hasDepth ? dakt::bit_cast<uint32t>(kHalf.depth) : 0U, hasStencil ? kHalf.stencil : 0U, 0U, 0U};
}

/// @brief What an image is created with
struct ImageOptions {
    VkFormat              format  = kColorFormat;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    uint32t               layers  = 1U;
    uint32t               mips    = 1U;
    VkImageUsageFlags     usage   = 0U;
    const char*           name    = nullptr;
};

/// @brief A device with a context that is recording
class Setup {

  public:
    explicit Setup(const fake::DeviceOptions& options = {})
        : m_device(fake::createDevice(options))
        , m_context(makeRc<SwvkContext>(m_device))
        , m_access(*m_context) {
      m_context->beginRecording(m_device->createCommandList());
    }

    [[nodiscard]] auto device() const noexcept -> SwvkDevice& { return *m_device; }

    [[nodiscard]] auto operator->() const noexcept -> SwvkContext* { return m_context.ptr(); }

    [[nodiscard]] auto pass() const noexcept -> const Access& { return m_access; }

    [[nodiscard]] auto createImage(const ImageOptions& options) const -> Rc<SwvkImage> {
      const bool          bDepth = options.format == kDepthFormat;

      SwvkImageCreateInfo info;
      info.format      = options.format;
      info.flags       = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
      info.sampleCount = options.samples;
      info.extent      = {.width = kWidth, .height = kHeight, .depth = 1U};
      info.numLayers   = options.layers;
      info.mipLevels   = options.mips;
      info.usage       = options.usage
                         | VK_IMAGE_USAGE_SAMPLED_BIT
                         | (bDepth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                   : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
      info.stages      = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      info.access      = VK_ACCESS_SHADER_READ_BIT;
      info.layout      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      info.debugName   = options.name;
      return m_device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    }

    /// @returns A view of all layers of an image for rendering
    [[nodiscard]] static auto createView(SwvkImage&    image,
                                         VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED,
                                         VkFormat      format = VK_FORMAT_UNDEFINED)
      -> Rc<SwvkImageView> {
      const bool       bDepth = image.info().format == kDepthFormat;

      SwvkImageViewKey key;
      key.viewType =
        image.info().numLayers > 1U ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
      key.usage =
        bDepth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      key.format     = format != VK_FORMAT_UNDEFINED ? format : image.info().format;
      key.layout     = bDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                              : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      key.aspects    = bDepth ? kDepth | kStencil : kColor;
      key.mipCount   = 1U;
      key.layerCount = static_cast<uint16t>(image.info().numLayers);

      if (layout != VK_IMAGE_LAYOUT_UNDEFINED) {
        key.layout = layout;
      }

      return image.createView(key);
    }

    [[nodiscard]] auto createTarget(const ImageOptions& options = {}) const -> SwvkAttachment {
      return {.view = createView(*createImage(options))};
    }

    /// @brief Binds render targets as a draw does
    void bind(const SwvkRenderTargets& targets, VkImageAspectFlags loop = 0U) const {
      m_context->bindRenderTargets(SwvkRenderTargets(targets), loop);
      m_access.updateRenderTargets();
    }

    /// @brief Begins and ends a render pass, so that the targets have contents
    void initialize(const SwvkRenderTargets& targets) const {
      bind(targets);
      m_access.beginRenderPass();
      m_access.endRenderPass(true);
    }

    /// @brief Ends the render pass
    ///
    /// Resolves that do not fit into it go to a method that may not be ported yet.
    /// @returns The render pass, without the resolves after it. Only for tilers.
    [[nodiscard]] auto end() const -> const fake::Pass& {
      const usize Index = fake::state().passes.size();

      try {
        m_access.endRenderPass(true);
      } catch (const SwvkError& error) {
        if (!dakt::string_view(error.what()).starts_with("Not ported")) {
          throw;
        }
      }

      for (uint32t i = 0U; i <= kMaxNumRenderTargets; i++) {
        m_access.resolve(i) = SwvkDeferredResolve();
      }

      return fake::state().passes[Index];
    }

    /// @brief Ends the command list and checks that everything was used correctly
    void finish(test::Checker& checker) const {
      m_device->submitCommandList(m_context->endRecording(nullptr), 0U);
      m_device->waitForIdle();
      checker.check(cmd::state().errors == 0 && test::fake::memory::state().errors == 0U,
                    "Vulkan is used correctly");
    }

  private:
    Rc<SwvkDevice>  m_device;
    Rc<SwvkContext> m_context;
    Access          m_access;
};

/// @returns The last render pass
auto lastPass() -> const fake::Pass& {
  return fake::state().passes.back();
}

/// @returns The commands from the last render pass on
auto linesFromPass() -> Lines {
  const Lines& lines = cmd::commandsOf(lastPass().commands);
  usize        index = lines.size();

  while (index != 0U && !lines[index - 1U].starts_with("BeginRendering")) {
    index -= 1U;
  }

  return {lines.begin() + static_cast<ptrdifft>(index - 1U), lines.end()};
}

/// @returns The commands before the last render pass
auto linesBeforePass() -> Lines {
  Lines lines = cmd::commandsOf(lastPass().commands);
  lines.resize(lines.size() - linesFromPass().size());
  return lines;
}

/// @returns The text of a pipeline barrier with one image
auto barrierText(VkPipelineStageFlags2 srcStages,
                 VkAccessFlags2        srcAccess,
                 VkPipelineStageFlags2 dstStages,
                 VkAccessFlags2        dstAccess,
                 VkImageLayout         from,
                 VkImageLayout         to,
                 const SwvkImage&      image) -> dakt::string {
  auto barrier = vk::makeStruct<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
  barrier.srcStageMask     = srcStages;
  barrier.srcAccessMask    = srcAccess;
  barrier.dstStageMask     = dstStages;
  barrier.dstAccessMask    = dstAccess;
  barrier.oldLayout        = from;
  barrier.newLayout        = to;
  barrier.image            = image.handle();
  barrier.subresourceRange = image.getAvailableSubresources();
  return cmd::detail::Format::text(barrier);
}

/// @returns The text of a barrier without an image
auto barrierText(VkPipelineStageFlags2 srcStages,
                 VkAccessFlags2        srcAccess,
                 VkPipelineStageFlags2 dstStages,
                 VkAccessFlags2        dstAccess) -> dakt::string {
  return cmd::detail::Format::braces(srcStages, srcAccess, dstStages, dstAccess);
}

/// @returns Whether one of the commands contains the text
auto contains(const Lines& lines, dakt::string_view text) -> bool {
  return dakt::ranges::any_of(
    lines, [text](const dakt::string& line) -> bool { return line.contains(text); });
}

/// @brief Load operations, clear values and chained structures of a pass that begins at once
void checkAttachments(test::Checker& checker, const fake::DeviceOptions& options) {
  constexpr VkImageUsageFlags kLoop = VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;

  const Setup                 Fixture(options);
  const Access&               pass = Fixture.pass();

  SwvkRenderTargets           targets;
  targets.color[0U] = Fixture.createTarget({.layers = 2U});
  targets.color[2U] =
    Fixture.createTarget({.layers = 2U, .usage = kLoop | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT});
  targets.depth = Fixture.createTarget({.format = kDepthFormat, .layers = 2U, .usage = kLoop});
  Fixture.bind(targets);

  const auto Layout = [&options](VkImageLayout layout) -> VkImageLayout {
    return options.unifiedLayouts ? VK_IMAGE_LAYOUT_GENERAL : layout;
  };

  Attachment first;
  first.view   = targets.color[0U].view->handle();
  first.layout = Layout(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  // Nothing to load yet
  first.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;

  if (options.maintenance10) {
    first.flags = 0U;
  }

  Attachment second = first;
  second.view       = targets.color[2U].view->handle();
  second.loadOp     = VK_ATTACHMENT_LOAD_OP_CLEAR;
  second.clearValue = wordsOf(kRed);

  Attachment depth;
  depth.view   = targets.depth.view->handle();
  depth.layout = Layout(VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
  depth.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;

  if (options.unifiedLayouts) {
    second.feedbackLoop = true;
    depth.feedbackLoop  = true;
  }

  Attachment stencil = depth;
  stencil.loadOp     = VK_ATTACHMENT_LOAD_OP_CLEAR;
  stencil.clearValue = depthWords(false, true);

  const VkRenderingFlags Flags =
    options.localRead && options.maintenance10
      ? VkRenderingFlags{VK_RENDERING_LOCAL_READ_CONCURRENT_ACCESS_CONTROL_BIT_KHR}
      : 0U;

  SwvkRenderPassOps& ops  = pass.om().renderPassOps;
  ops.colorOps[2U]        = {.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .clearValue = kRed};
  ops.depthOps.loadOpS    = VK_ATTACHMENT_LOAD_OP_CLEAR;
  ops.depthOps.clearValue = kHalf;
  pass.beginRenderPass();

  const auto Matches = [&]() -> bool {
    const fake::Pass& recorded = lastPass();
    return recorded.flags
           == Flags
           && isSame(recorded.area, kFull)
           && recorded.layers
           == 2U
           && recorded.colors
           == dakt::vector{first, Attachment(), second}
           && recorded.depth
           == depth
           && recorded.stencil
           == stencil;
  };

  checker.check(Matches(), "a pass that clears some attachments");
  checker.check(ops.colorOps[2U].loadOp
                  == VK_ATTACHMENT_LOAD_OP_LOAD
                  && ops.depthOps.loadOpD
                  == VK_ATTACHMENT_LOAD_OP_LOAD
                  && ops.depthOps.loadOpS
                  == VK_ATTACHMENT_LOAD_OP_LOAD,
                "the next pass clears nothing");

  // Everything has contents now
  pass.endRenderPass(true);
  first.loadOp       = VK_ATTACHMENT_LOAD_OP_LOAD;
  second.loadOp      = VK_ATTACHMENT_LOAD_OP_LOAD;
  second.clearValue  = {};
  depth.loadOp       = VK_ATTACHMENT_LOAD_OP_CLEAR;
  depth.clearValue   = depthWords(true, false);
  stencil.loadOp     = VK_ATTACHMENT_LOAD_OP_LOAD;
  stencil.clearValue = depth.clearValue;

  ops.depthOps       = {.loadOpD    = VK_ATTACHMENT_LOAD_OP_CLEAR,
                        .loadOpS    = VK_ATTACHMENT_LOAD_OP_LOAD,
                        .clearValue = kHalf};
  pass.beginRenderPass();
  checker.check(Matches(), "a pass that keeps the rest");
  pass.endRenderPass(true);

  checker.check(linesFromPass()[1U] == "EndRendering()", "nothing in between");

  // Without color, and without anything
  targets.color = {};
  Fixture.bind(targets);
  pass.beginRenderPass();
  checker.check(lastPass().colors.empty() && lastPass().hasDepth, "a depth pass");
  pass.endRenderPass(true);

  Fixture.bind(SwvkRenderTargets());
  pass.beginRenderPass();
  const SwvkFramebufferSize Size = Fixture.device().getDefaultFramebufferSize();
  checker.check(lastPass().colors.empty()
                  && !lastPass().hasDepth
                  && !lastPass().hasStencil
                  && lastPass().area.extent
                  == VkExtent2D{.width = Size.width, .height = Size.height}
                  && lastPass().layers
                  == Size.layers,
                "a pass without attachments");
  Fixture.finish(checker);
}

/// @brief Store operations of depth and stencil, depending on what the layout allows
void checkDepthLayouts(test::Checker& checker, bool maintenance7) {
  constexpr auto      kLayouts = dakt::to_array<dakt::pair<VkImageLayout, VkImageAspectFlags>>({
   {          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, kDepth | kStencil},
   {VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL,            kDepth},
   {VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL,          kStencil},
   {           VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,                0U},
  });

  const Setup         Fixture({.maintenance7 = maintenance7});
  const Access&       pass  = Fixture.pass();
  const Rc<SwvkImage> Image = Fixture.createImage({.format = kDepthFormat});

  SwvkRenderTargets   targets;
  targets.depth.view = Setup::createView(*Image);
  Fixture.initialize(targets);

  for (const auto& [Layout, Writable] : kLayouts) {
    targets.depth.view = Setup::createView(*Image, Layout);
    Fixture.bind(targets);

    for (uint32t clears = 0U; clears < 4U; clears++) {
      const bool bClearDepth           = (clears & 1U) != 0U;
      const bool bClearStencil         = (clears & 2U) != 0U;

      pass.om().renderPassOps.depthOps = {
       .loadOpD    = bClearDepth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
       .loadOpS    = bClearStencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
       .clearValue = kHalf};
      pass.beginRenderPass();
      pass.endRenderPass(true);

      // Without the extension, one writable aspect makes both of them writable
      const VkImageAspectFlags Stored =
        !maintenance7 && Writable != 0U ? kDepth | kStencil : Writable;
      const auto StoreOp = [](bool isStored) -> VkAttachmentStoreOp {
        return isStored ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_NONE;
      };

      checker.check(lastPass().depth.layout
                      == Layout
                      && lastPass().depth.storeOp
                      == StoreOp(bClearDepth || (Stored & kDepth) != 0U)
                      && lastPass().stencil.storeOp
                      == StoreOp(bClearStencil || (Stored & kStencil) != 0U),
                    "store operations of a depth layout");
    }
  }

  Fixture.finish(checker);
}

/// @brief Clears with another format than that of the image, on drivers that get them wrong
void checkLateClears(test::Checker& checker) {
  for (const bool bTiler : {false, true}) {
    const Setup         Fixture({.driver = VK_DRIVER_ID_NVIDIA_PROPRIETARY,
                                 .config = bTiler ? kTiler : "swvk.tilerMode = False"});
    const Access&       pass  = Fixture.pass();
    const Rc<SwvkImage> Image = Fixture.createImage({});

    SwvkRenderTargets   targets;
    targets.color[0U] = Fixture.createTarget();
    targets.color[1U].view =
      Setup::createView(*Image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_FORMAT_R8G8B8A8_SRGB);
    Fixture.bind(targets);

    for (uint32t i = 0U; i < 2U; i++) {
      pass.om().renderPassOps.colorOps[i] = {.loadOp     = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                             .clearValue = kRed};
    }

    pass.beginRenderPass();
    checker.check(fake::state().clears.size()
                    == 1U
                    && fake::state().clears[0U].aspects
                    == kColor
                    && fake::state().clears[0U].attachment
                    == 1U
                    && fake::state().clears[0U].value
                    == wordsOf(kRed),
                  "a clear after the beginning");
    checker.check(pass.om().renderAreaLo
                    == VkOffset2D{}
                    && pass.om().renderAreaHi
                    == VkOffset2D{.x = kWidth, .y = kHeight}
                    && pass.om().renderLayered,
                  "the clear covers everything");
    pass.endRenderPass(true);
    checker.check(lastPass().colors[0U].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR, "the regular clear");

    if (!bTiler) {
      checker.check(lastPass().colors[1U].loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                    "no load for a late clear");
      checker.check(
        contains(linesFromPass(), "ClearAttachments([{1, 1}], [{{{0, 0}, {64, 32}}, 0, 1}])"),
        "the area of a late clear");
    }

    Fixture.finish(checker);
  }
}

/// @brief Tracks an access of a draw
void trackAccess(SwvkAttachmentMask& mask, uint32t attachment, SwvkAccess access) {
  if (access == SwvkAccess::kNone) {
    return;
  }

  const bool bWrite = access == SwvkAccess::kWrite;

  if (attachment == 0U) {
    bWrite ? mask.trackColorWrite(0U) : mask.trackColorRead(0U);
  } else if (attachment == 1U) {
    bWrite ? mask.trackDepthWrite() : mask.trackDepthRead();
  } else {
    bWrite ? mask.trackStencilWrite() : mask.trackStencilRead();
  }
}

/// @brief An attachment before the pass ends, and what upstream makes of it
struct OpCase {
    VkAttachmentLoadOp loadOp   = VK_ATTACHMENT_LOAD_OP_LOAD;
    SwvkAccess         access   = SwvkAccess::kNone;
    bool               resolved = false;

    /// @returns The access including those of clears and resolves
    [[nodiscard]] auto total() const noexcept -> SwvkAccess {
      const SwvkAccess Clear =
        loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? SwvkAccess::kWrite : SwvkAccess::kNone;
      return dakt::max({access, Clear, resolved ? SwvkAccess::kRead : SwvkAccess::kNone});
    }

    /// @returns Whether the recorded operations are right
    [[nodiscard]] auto matches(const Attachment& recorded, SwvkAccess unified) const noexcept
      -> bool {
      VkAttachmentLoadOp  load  = loadOp;
      VkAttachmentStoreOp store = VK_ATTACHMENT_STORE_OP_STORE;

      if (unified == SwvkAccess::kNone) {
        load  = VK_ATTACHMENT_LOAD_OP_NONE;
        store = VK_ATTACHMENT_STORE_OP_NONE;
      } else if (unified == SwvkAccess::kRead) {
        store = loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE ? VK_ATTACHMENT_STORE_OP_DONT_CARE
                                                          : VK_ATTACHMENT_STORE_OP_NONE;
      }

      return recorded.loadOp
             == load
             && recorded.storeOp
             == store
             && (recorded.resolveMode != VK_RESOLVE_MODE_NONE)
             == resolved;
    }
};

/// @returns Every combination for one attachment
auto allCases() -> dakt::vector<OpCase> {
  dakt::vector<OpCase> cases;

  for (const VkAttachmentLoadOp LoadOp : kLoadOps) {
    for (const SwvkAccess Kind : kAccesses) {
      for (const bool bResolved : {false, true}) {
        cases.push_back({.loadOp = LoadOp, .access = Kind, .resolved = bResolved});
      }
    }
  }

  return cases;
}

/// @brief All combinations of load operations, accesses and resolves at the end of a pass
void checkFinalOps(test::Checker& checker, bool maintenance7) {
  const Setup         Fixture({.maintenance7 = maintenance7, .config = kTiler});
  const Access&       pass  = Fixture.pass();
  const auto          Cases = allCases();
  const Rc<SwvkImage> Color = Fixture.createImage({});
  const Rc<SwvkImage> Depth = Fixture.createImage({.format = kDepthFormat});

  SwvkRenderTargets   targets;
  targets.color[0U] = Fixture.createTarget({.samples = VK_SAMPLE_COUNT_4_BIT});
  targets.depth = Fixture.createTarget({.format = kDepthFormat, .samples = VK_SAMPLE_COUNT_4_BIT});
  Fixture.initialize(targets);

  const auto Id = [&pass](const SwvkAttachment& attachment) -> uint32t {
    return static_cast<uint32t>(pass.om().framebufferInfo.findAttachment(attachment.view));
  };

  const auto Mode = [](bool isResolved) -> VkResolveModeFlagBits {
    return isResolved ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_NONE;
  };

  for (usize i = 0U; i < Cases.size() * Cases.size(); i++) {
    // Color goes through its cases along with depth
    const OpCase& depth   = Cases[i % Cases.size()];
    const OpCase& stencil = Cases[i / Cases.size()];
    const OpCase& color   = Cases[(i + (i / Cases.size())) % Cases.size()];

    pass.beginRenderPass();
    SwvkRenderingInfo& info = pass.om().renderingInfo;
    info.color[0U].loadOp   = color.loadOp;
    info.depth.loadOp       = depth.loadOp;
    info.stencil.loadOp     = stencil.loadOp;

    trackAccess(pass.om().attachmentMask, 0U, color.access);
    trackAccess(pass.om().attachmentMask, 1U, depth.access);
    trackAccess(pass.om().attachmentMask, 2U, stencil.access);

    if (color.resolved) {
      pass.resolve(Id(targets.color[0U])) = {
       .imageView = Setup::createView(*Color), .layerMask = 1U, .flags = 0U};
    }

    if (depth.resolved || stencil.resolved) {
      pass.resolve(Id(targets.depth)) = {.imageView   = Setup::createView(*Depth),
                                         .layerMask   = 1U,
                                         .depthMode   = Mode(depth.resolved),
                                         .stencilMode = Mode(stencil.resolved),
                                         .flags       = 0U};
    }

    const fake::Pass& recorded      = Fixture.end();

    SwvkAccess        depthAccess   = depth.total();
    SwvkAccess        stencilAccess = stencil.total();

    if (!maintenance7) {
      depthAccess   = dakt::max(depthAccess, stencilAccess);
      stencilAccess = depthAccess;
    }

    checker.check(color.matches(recorded.colors[0U], color.total())
                    && depth.matches(recorded.depth, depthAccess)
                    && stencil.matches(recorded.stencil, stencilAccess),
                  "load and store operations at the end");

    // The area is only trimmed if nothing goes beyond the draws, of which there are none here
    const auto Trims = [](const OpCase& item) -> bool {
      return !item.resolved && item.loadOp != VK_ATTACHMENT_LOAD_OP_CLEAR;
    };
    const bool bTrim = Trims(color) && Trims(depth) && Trims(stencil);
    checker.check((recorded.area.extent == VkExtent2D{.width = 1U, .height = 1U})
                    == bTrim
                    && (bTrim || isSame(recorded.area, kFull)),
                  "render area without draws");
  }

  Fixture.finish(checker);
}

/// @brief The secondary command buffer of a pass, its render area and its layers
void checkSecondary(test::Checker& checker) {
  constexpr VkRect2D kFirst = {
   .offset = {     .x = 8,       .y = 4},
   .extent = {.width = 8U, .height = 4U},
  };
  constexpr VkRect2D kSecond = {
   .offset = {     .x = 32,       .y = 2},
   .extent = {.width = 16U, .height = 3U},
  };

  const Setup       Fixture({.maintenance10 = true, .localRead = true, .config = kTiler});
  const Access&     pass = Fixture.pass();

  SwvkRenderTargets targets;
  targets.color[1U] = Fixture.createTarget(
    {.samples = VK_SAMPLE_COUNT_4_BIT, .layers = 2U, .usage = VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT});
  targets.depth =
    Fixture.createTarget({.format = kDepthFormat, .samples = VK_SAMPLE_COUNT_4_BIT, .layers = 2U});
  Fixture.bind(targets);
  pass.beginRenderPass();

  checker.check(fake::state().passes.empty() && fake::state().inheritances.size() == 1U,
                "rendering has not begun yet");

  const fake::Inheritance& inherited = fake::state().inheritances.back();
  checker.check(inherited.colorFormats
                  == dakt::vector{VK_FORMAT_UNDEFINED, kColorFormat}
                  && inherited.depthFormat
                  == kDepthFormat
                  && inherited.stencilFormat
                  == kDepthFormat
                  && inherited.samples
                  == VK_SAMPLE_COUNT_4_BIT,
                "what the secondary command buffer inherits");

  pass.om().adjustRenderArea(kFirst, false);
  pass.om().adjustRenderArea(kSecond, false);
  pass.endRenderPass(true);

  constexpr VkRenderingFlags kFlags = VK_RENDERING_LOCAL_READ_CONCURRENT_ACCESS_CONTROL_BIT_KHR;
  constexpr VkRect2D         kBoth  = {
   .offset = {      .x = 8,       .y = 2},
   .extent = {.width = 40U, .height = 6U},
  };
  checker.check(inherited.flags
                  == kFlags
                  && lastPass().flags
                  == (kFlags | VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT),
                "flags in both places");
  checker.check(isSame(lastPass().area, kBoth) && lastPass().layers == 1U, "area of the draws");

  const Lines Recorded = linesFromPass();
  checker.check(Recorded[1U]
                  == "ExecuteCommands(["
                  + cmd::name(inherited.commands)
                  + "])"
                  && Recorded[2U]
                  == "EndRendering()",
                "rendering is recorded at the end");

  // Layered draws need all layers
  pass.beginRenderPass();
  pass.om().adjustRenderArea(kFirst, true);
  pass.endRenderPass(true);
  checker.check(isSame(lastPass().area, kFirst) && lastPass().layers == 2U, "layered rendering");
  Fixture.finish(checker);
}

/// @brief Clears that wait for the time after the render pass make it discard its attachments
void checkDiscards(test::Checker& checker) {
  const Setup         Fixture({.maintenance7 = true, .config = kTiler});
  const Access&       pass  = Fixture.pass();

  const Rc<SwvkImage> Color = Fixture.createImage({.samples = VK_SAMPLE_COUNT_4_BIT, .layers = 2U});

  SwvkRenderTargets   targets;
  targets.color[1U].view = Setup::createView(*Color);
  targets.depth =
    Fixture.createTarget({.format = kDepthFormat, .samples = VK_SAMPLE_COUNT_4_BIT, .layers = 2U});
  Fixture.initialize(targets);

  // Resolves of one of the layers, which cannot be a part of the pass
  const SwvkRenderTargets Results = {
   .depth = Fixture.createTarget({.format = kDepthFormat, .layers = 2U}),
   .color = {Fixture.createTarget({.layers = 2U})},
  };

  SwvkImageViewKey firstLayer = targets.color[1U].view->info();
  firstLayer.layerCount       = 1U;

  SwvkImageViewKey depthOnly  = targets.depth.view->info();
  depthOnly.aspects           = kDepth;

  struct Case {
      Rc<SwvkImageView>  view;
      VkImageAspectFlags clears   = 0U;
      VkImageAspectFlags discards = 0U;
      /// Aspects that are not stored
      VkImageAspectFlags lost     = 0U;
  };

  const dakt::vector<Case> Cases = {
   {.view = targets.color[1U].view, .clears = kColor, .lost = kColor},
   {.view = targets.color[1U].view, .discards = kColor, .lost = kColor},
   {.view = Color->createView(firstLayer), .clears = kColor},
   {.view = targets.depth.view, .clears = kDepth, .discards = kStencil, .lost = kDepth | kStencil},
   {.view = targets.depth.view, .clears = kDepth, .lost = kDepth},
   {.view = targets.depth.view, .discards = kStencil, .lost = kStencil},
   {.view = targets.depth.view->image()->createView(depthOnly), .clears = kDepth},
  };

  for (const Case& item : Cases) {
    for (const bool bResolve : {false, true}) {
      pass.beginRenderPass();
      trackAccess(pass.om().attachmentMask, 1U, SwvkAccess::kWrite);
      trackAccess(pass.om().attachmentMask, 2U, SwvkAccess::kWrite);
      pass.om().attachmentMask.trackColorWrite(1U);

      pass.clears().push_back({.imageView      = item.view,
                               .discardAspects = item.discards,
                               .clearAspects   = item.clears,
                               .clearValue     = {}});

      if (bResolve) {
        // They still need the contents
        const auto Defer = [&pass](const SwvkAttachment& src, const SwvkAttachment& dst) -> void {
          const int32t Id = pass.om().framebufferInfo.findAttachment(src.view);
          pass.resolve(static_cast<uint32t>(Id)) = {.imageView   = dst.view,
                                                    .layerMask   = 2U,
                                                    .depthMode   = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
                                                    .stencilMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
                                                    .flags       = 0U};
        };

        Defer(targets.color[1U], Results.color[0U]);
        Defer(targets.depth, Results.depth);
      }

      const fake::Pass& recorded = Fixture.end();
      pass.clears().clear();

      const auto StoreOp = [&](VkImageAspectFlags aspect) -> VkAttachmentStoreOp {
        return !bResolve && (item.lost & aspect) != 0U ? VK_ATTACHMENT_STORE_OP_DONT_CARE
                                                       : VK_ATTACHMENT_STORE_OP_STORE;
      };

      checker.check(recorded.colors[1U].storeOp
                      == StoreOp(kColor)
                      && recorded.depth.storeOp
                      == StoreOp(kDepth)
                      && recorded.stencil.storeOp
                      == StoreOp(kStencil),
                    "attachments that are discarded");
    }
  }

  Fixture.finish(checker);
}

/// @brief Resolves that become a part of the render pass, and those that cannot
void checkResolves(test::Checker& checker) {
  constexpr VkRenderingAttachmentFlagsKHR kFlags =
    VK_RENDERING_ATTACHMENT_RESOLVE_ENABLE_TRANSFER_FUNCTION_BIT_KHR;
  constexpr VkImageLayout         kAttachment  = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  constexpr VkImageLayout         kDepthLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  constexpr VkPipelineStageFlags2 kShader      = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  constexpr VkAccessFlags2        kSampled     = VK_ACCESS_2_SHADER_READ_BIT;
  constexpr VkAccessFlags2        kWrites      = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;

  const Setup                     Fixture({.maintenance10 = true, .config = kTiler});
  const Access&                   pass = Fixture.pass();

  SwvkRenderTargets               targets;
  targets.color[0U] = Fixture.createTarget({.samples = VK_SAMPLE_COUNT_4_BIT});
  targets.depth = Fixture.createTarget({.format = kDepthFormat, .samples = VK_SAMPLE_COUNT_4_BIT});
  Fixture.initialize(targets);

  const auto Defer = [&](const SwvkAttachment&    attachment,
                         const Rc<SwvkImageView>& view,
                         VkResolveModeFlagBits    depth,
                         VkResolveModeFlagBits    stencil) -> void {
    const auto Id = static_cast<uint32t>(pass.om().framebufferInfo.findAttachment(attachment.view));
    pass.resolve(Id) = {.imageView   = view,
                        .layerMask   = 1U,
                        .depthMode   = depth,
                        .stencilMode = stencil,
                        .flags       = kFlags};
  };

  // Images that were not used in this list
  const Rc<SwvkImage>     Color     = Fixture.createImage({});
  const Rc<SwvkImage>     Depth     = Fixture.createImage({.format = kDepthFormat});
  const Rc<SwvkImageView> ColorView = Setup::createView(*Color);
  const Rc<SwvkImageView> DepthView = Setup::createView(*Depth);

  pass.beginRenderPass();
  Defer(targets.color[0U], ColorView, VK_RESOLVE_MODE_AVERAGE_BIT, VK_RESOLVE_MODE_NONE);
  Defer(targets.depth, DepthView, VK_RESOLVE_MODE_AVERAGE_BIT, VK_RESOLVE_MODE_SAMPLE_ZERO_BIT);
  pass.endRenderPass(true);

  const auto IsResolved = [](const Attachment&     attachment,
                             VkResolveModeFlagBits mode,
                             SwvkImageView&        view,
                             VkImageLayout         layout) -> bool {
    return attachment.resolveMode
           == mode
           && attachment.resolveView
           == view.handle()
           && attachment.resolveLayout
           == layout;
  };

  checker.check(
    IsResolved(lastPass().colors[0U], VK_RESOLVE_MODE_AVERAGE_BIT, *ColorView, kAttachment)
      && lastPass().colors[0U].flags
      == kFlags,
    "a resolve attachment");
  checker.check(
    IsResolved(lastPass().depth, VK_RESOLVE_MODE_AVERAGE_BIT, *DepthView, kDepthLayout)
      && IsResolved(lastPass().stencil, VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, *DepthView, kDepthLayout),
    "resolve attachments with two modes");
  checker.check(isSame(lastPass().area, kFull), "a resolve needs everything");

  // Depth is resolved with the stage of color attachments as well
  for (const auto& [pImage, NewLayout] : {
        dakt::pair{Color.ptr(),  kAttachment},
        dakt::pair{Depth.ptr(), kDepthLayout}
  }) {
    checker.check(
      contains(
        linesBeforePass(),
        barrierText(
          kShader, kSampled, kOutput, kWrites, VK_IMAGE_LAYOUT_UNDEFINED, NewLayout, *pImage)),
      "the barrier before a resolve");
    checker.check(
      contains(linesFromPass(),
               barrierText(kOutput, kWrites, kShader, kSampled, NewLayout, NewLayout, *pImage)),
      "the barrier after a resolve");
  }

  // The aspect that is not resolved keeps its contents, so the old layout has to be named
  const Rc<SwvkImage> Kept = Fixture.createImage({.format = kDepthFormat});
  Kept->trackLayout(Kept->getAvailableSubresources(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  pass.beginRenderPass();
  Defer(
    targets.depth, Setup::createView(*Kept), VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, VK_RESOLVE_MODE_NONE);
  pass.endRenderPass(true);
  checker.check(contains(linesBeforePass(),
                         barrierText(kShader,
                                     kSampled,
                                     kOutput,
                                     kWrites,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                     kDepthLayout,
                                     *Kept)),
                "the barrier before a resolve of one aspect");

  // Again: the images have been written, but nothing in this pass has read them
  const auto Storage = Color->storage();
  pass.beginRenderPass();
  Defer(targets.color[0U], ColorView, VK_RESOLVE_MODE_AVERAGE_BIT, VK_RESOLVE_MODE_NONE);
  pass.endRenderPass(true);
  checker.check(
    IsResolved(lastPass().colors[0U], VK_RESOLVE_MODE_AVERAGE_BIT, *ColorView, kAttachment)
      && Color->storage()
      == Storage,
    "a second resolve in the same list");

  // What was used in this list before gets new storage, if all of it is written
  const auto Resolve = [&](const Rc<SwvkImage>& image, VkResolveModeFlagBits stencil) -> bool {
    const bool bDepth = image->info().format == kDepthFormat;
    pass.list().track(image, SwvkAccess::kWrite);
    pass.beginRenderPass();
    Defer(bDepth ? targets.depth : targets.color[0U],
          Setup::createView(*image),
          VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
          stencil);
    const fake::Pass& recorded = Fixture.end();
    return (bDepth ? recorded.depth : recorded.colors[0U]).resolveMode != VK_RESOLVE_MODE_NONE;
  };

  {
    const Rc<SwvkImage> Used   = Fixture.createImage({});
    const auto          Before = Used->storage();
    checker.check(Resolve(Used, VK_RESOLVE_MODE_NONE) && Used->storage() != Before,
                  "new storage for an image that was used");

    // Again, looking at the descriptors
    const Rc<SwvkImage> Bound = Fixture.createImage({});
    pass.list().track(Bound, SwvkAccess::kWrite);
    pass.beginRenderPass();
    pass.descriptors().clearStages(VK_SHADER_STAGE_ALL_GRAPHICS);
    Defer(targets.color[0U],
          Setup::createView(*Bound),
          VK_RESOLVE_MODE_AVERAGE_BIT,
          VK_RESOLVE_MODE_NONE);
    pass.endRenderPass(true);
    checker.check(pass.descriptors().getDirtyStageMask(SwvkDescriptorClass::kView)
                    == VK_SHADER_STAGE_FRAGMENT_BIT,
                  "views of an image with new storage are bound again");
  }

  {
    const Rc<SwvkImage> Used   = Fixture.createImage({.format = kDepthFormat});
    const auto          Before = Used->storage();
    checker.check(!Resolve(Used, VK_RESOLVE_MODE_NONE) && Used->storage() == Before,
                  "not if the other aspect stays");
  }

  {
    // Memory of its own, so that the allocator has to ask for it
    constexpr uint32t   kFailures = 16U;
    const Rc<SwvkImage> Used      = Fixture.createImage({});
    const auto          Before    = Used->storage();
    auto&               memory    = test::fake::memory::state();

    memory.requiresDedicated      = true;
    memory.allocateFailures       = kFailures;
    checker.check(!Resolve(Used, VK_RESOLVE_MODE_NONE) && Used->storage() == Before,
                  "without memory, the resolve is late");
    checker.check(memory.allocateFailures < kFailures, "there was no memory");
    memory.requiresDedicated = false;
    memory.allocateFailures  = 0U;
  }

  {
    // Only one of two mip levels
    const Rc<SwvkImage> Used = Fixture.createImage({.mips = 2U});
    checker.check(!Resolve(Used, VK_RESOLVE_MODE_NONE), "not if other subresources stay");
  }

  // Only one of two layers
  targets.color[0U] = Fixture.createTarget({.samples = VK_SAMPLE_COUNT_4_BIT, .layers = 2U});
  targets.depth     = {};
  Fixture.initialize(targets);
  pass.beginRenderPass();
  Defer(targets.color[0U],
        Fixture.createTarget({.layers = 2U}).view,
        VK_RESOLVE_MODE_AVERAGE_BIT,
        VK_RESOLVE_MODE_NONE);
  pass.resolve(0U).layerMask = 2U;
  checker.check(Fixture.end().colors[0U].resolveMode == VK_RESOLVE_MODE_NONE,
                "only resolves of all layers are a part of the pass");
  Fixture.finish(checker);
}

/// @brief The first transition of a target for a pass that does not wait for earlier ones
void checkFirstTransition(test::Checker& checker) {
  const Setup         Fixture;
  const Access&       pass  = Fixture.pass();
  const Rc<SwvkImage> Color = Fixture.createImage({});

  SwvkRenderTargets   targets;
  targets.color[0U].view = Setup::createView(*Color);
  Fixture.bind(targets);
  pass.flags().set(SwvkContextFlag::kGpRenderPassUnsynchronized);
  pass.beginRenderPass();
  checker.check(linesBeforePass().empty(), "the first transition goes before all commands");
  pass.endRenderPass(true);
  Fixture.finish(checker);
}

/// @brief The barriers around render passes
void checkBarriers(test::Checker& checker) {
  constexpr VkImageLayout         kRead    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  constexpr VkImageLayout         kRender  = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  constexpr VkImageLayout         kLoop    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
  constexpr VkPipelineStageFlags2 kShader  = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  constexpr VkAccessFlags2        kSampled = VK_ACCESS_2_SHADER_READ_BIT;
  constexpr VkAccessFlags2        kAccess =
    VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
  constexpr VkAccessFlags2 kWrites = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;

  const Setup              Fixture;
  const Access&            pass  = Fixture.pass();
  const Rc<SwvkImage>      Color = Fixture.createImage({});

  SwvkRenderTargets        targets;
  targets.color[0U].view = Setup::createView(*Color);
  Fixture.bind(targets);
  pass.beginRenderPass();
  checker.check(
    contains(
      linesBeforePass(),
      barrierText(kShader, kSampled, kOutput, kAccess, VK_IMAGE_LAYOUT_UNDEFINED, kRender, *Color)),
    "the first transition is right before the pass");
  pass.endRenderPass(true);
  // Without a transition, it does not name the image and only waits for writes
  checker.check(contains(linesFromPass(), barrierText(kOutput, kWrites, kShader, kSampled)),
                "the barrier after a pass");

  // For shaders, and back. The image was used now, so the order matters.
  pass.endRenderPass(false);
  checker.check(contains(linesFromPass(),
                         barrierText(kShader, kSampled, kShader, kSampled, kRender, kRead, *Color)),
                "back to the regular layout");
  pass.beginRenderPass();
  checker.check(contains(linesBeforePass(),
                         barrierText(kShader, kSampled, kOutput, kAccess, kRead, kRender, *Color)),
                "the barrier before a pass");

  // Resources that the draws did not track
  pass.passBarrier() = {.stages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                        .access = VK_ACCESS_UNIFORM_READ_BIT};
  pass.endRenderPass(true);
  // In one barrier with that of the attachment
  const VkPipelineStageFlags2 Shaders = Fixture.device().getShaderPipelineStages();
  checker.check(
    contains(linesFromPass(),
             barrierText(kOutput | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
                         kWrites,
                         Shaders | kOutput | kDepthStages | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                         kSampled))
      && pass.passBarrier().stages
      == 0U,
    "the barrier for untracked resources");

  // A pass that tracks everything leaves its barriers to whoever needs them
  pass.beginRenderPass();
  pass.flags().set(SwvkContextFlag::kGpRenderPassUnsynchronized);
  pass.endRenderPass(true);
  checker.check(linesFromPass().size()
                  == 2U
                  && !pass.flags().test(SwvkContextFlag::kGpRenderPassUnsynchronized),
                "an unsynchronized pass");

  // Which is the next pass here
  pass.beginRenderPass();
  const Lines Before = linesBeforePass();
  checker.check(
    Before[Before.size() - 3U]
      == "EndRendering()"
      && contains({Before[Before.size() - 2U]}, barrierText(kOutput, kWrites, kShader, kSampled)),
    "the barriers of an unsynchronized pass");
  pass.endRenderPass(true);

  // Shaders may read a depth target at the same time if it is read-only
  const Rc<SwvkImage> Depth = Fixture.createImage({.format = kDepthFormat});
  targets                   = SwvkRenderTargets();
  targets.depth.view        = Setup::createView(*Depth);
  Fixture.initialize(targets);
  targets.depth.view = Setup::createView(*Depth, kLoop);
  Fixture.bind(targets);
  pass.beginRenderPass();
  checker.check(contains(linesBeforePass(),
                         barrierText(kShader,
                                     kSampled,
                                     kDepthStages | Shaders,
                                     VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | kSampled,
                                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                     kLoop,
                                     *Depth)),
                "the barrier before a pass with read-only depth");
  pass.endRenderPass(true);

  // The old contents are only dropped if both aspects are cleared
  targets.depth.view = Setup::createView(*Depth);
  Fixture.bind(targets);

  for (const bool bBoth : {false, true}) {
    pass.endRenderPass(false);
    pass.om().renderPassOps.depthOps.loadOpD = VK_ATTACHMENT_LOAD_OP_CLEAR;
    pass.om().renderPassOps.depthOps.loadOpS =
      bBoth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    pass.beginRenderPass();
    checker.check(contains({linesBeforePass().back()},
                           barrierText(kShader,
                                       kSampled,
                                       kDepthStages,
                                       VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                                         | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                                       bBoth ? VK_IMAGE_LAYOUT_UNDEFINED : kRead,
                                       VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                       *Depth)),
                  "the barrier before a pass that clears depth");
    pass.endRenderPass(true);
  }

  Fixture.finish(checker);
}

/// @brief A pass that is synchronized waits for everything before it, whatever its targets are
void checkPendingBarriers(test::Checker& checker) {
  const Setup       Fixture({.unifiedLayouts = true});
  const Access&     pass = Fixture.pass();

  SwvkRenderTargets targets;
  targets.color[0U] = Fixture.createTarget();
  Fixture.bind(targets);
  pass.beginRenderPass();
  pass.flags().set(SwvkContextFlag::kGpRenderPassUnsynchronized);
  pass.endRenderPass(true);
  checker.check(linesFromPass().size() == 2U, "the barrier is still pending");

  targets.color[0U] = Fixture.createTarget();
  Fixture.bind(targets);
  pass.beginRenderPass();
  checker.check(linesBeforePass().back().starts_with("PipelineBarrier2"),
                "it is recorded before the next pass");
  pass.endRenderPass(true);
  Fixture.finish(checker);
}

/// @brief Rendering to a multisampled image makes its implicit resolves out of date
void checkImplicitResolves(test::Checker& checker) {
  const Setup       Fixture;
  const Access&     pass = Fixture.pass();

  SwvkRenderTargets targets;
  targets.color[0U] = Fixture.createTarget({.samples = VK_SAMPLE_COUNT_4_BIT});
  Fixture.initialize(targets);

  SwvkImageViewKey key            = targets.color[0U].view->info();
  key.usage                       = VK_IMAGE_USAGE_SAMPLED_BIT;
  key.layout                      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  const Rc<SwvkImageView> Sampled = targets.color[0U].view->image()->createView(key);

  // Asks for the resolved image as a draw does, and executes what is necessary
  const auto NeedsResolve         = [&pass, &Sampled]() -> bool {
    SwvkImplicitResolveTracker& tracker = pass.implicitResolves();
    const Rc<SwvkImageView>     View    = tracker.getResolveView(*Sampled, 1U);
    pass.list().track(View->image(), SwvkAccess::kWrite);

    SwvkImplicitResolveOp resolve;
    const bool            bPending = tracker.extractResolve(resolve);

    while (tracker.extractResolve(resolve)) {
    }

    return bPending;
  };

  checker.check(NeedsResolve() && !NeedsResolve(), "one resolve is enough");
  pass.beginRenderPass();
  checker.check(NeedsResolve(), "a render pass takes another one");
  pass.endRenderPass(true);
  Fixture.finish(checker);
}

/// @brief When new render targets end the render pass, and the pipeline state they set
void checkUpdate(test::Checker& checker) {
  const Setup       Fixture;
  const Access&     pass = Fixture.pass();
  const auto&       gp   = pass.state().gp.state;

  SwvkRenderTargets targets;
  targets.color[1U] = Fixture.createTarget({.samples = VK_SAMPLE_COUNT_2_BIT});
  targets.depth = Fixture.createTarget({.format = kDepthFormat, .samples = VK_SAMPLE_COUNT_2_BIT});

  // Red and blue are the other way around
  SwvkImageViewKey  swapped                = targets.color[1U].view->info();
  constexpr uint16t kSwapped               = 0x6345U;
  swapped.packedSwizzle                    = kSwapped;
  targets.color[1U].view                   = targets.color[1U].view->image()->createView(swapped);
  pass.om().renderPassOps.depthOps.loadOpD = VK_ATTACHMENT_LOAD_OP_CLEAR;
  pass.flags().clr(SwvkContextFlag::kGpDirtyPipelineState);
  Fixture.bind(targets);

  checker.check(pass.om().framebufferInfo.attachments()
                  == targets
                  && pass.om().renderPassOps.depthOps.loadOpD
                  == VK_ATTACHMENT_LOAD_OP_LOAD
                  && pass.flags().test(SwvkContextFlag::kGpDirtyPipelineState)
                  && !pass.flags().test(SwvkContextFlag::kGpDirtyRenderTargets),
                "new render targets");
  checker.check(gp.ms.sampleCount()
                  == VK_SAMPLE_COUNT_2_BIT
                  && gp.rt.getColorFormat(0U)
                  == VK_FORMAT_UNDEFINED
                  && gp.rt.getColorFormat(1U)
                  == kColorFormat
                  && gp.rt.getDepthStencilFormat()
                  == kDepthFormat,
                "formats and sample count for the pipeline");
  checker.check(gp.omSwizzle[1U].rIndex()
                  == 2U
                  && gp.omSwizzle[1U].gIndex()
                  == 1U
                  && gp.omSwizzle[1U].bIndex()
                  == 0U
                  && gp.omSwizzle[0U].rIndex()
                  == 0U,
                "component mapping for the pipeline");

  // The flags of a pass that begins
  pass.flags().clrAll();
  pass.flags().set(SwvkContextFlag::kGpRenderPassSuspended, SwvkContextFlag::kGpIndependentSets);
  pass.beginRenderPass();
  const SwvkContextFlags Expected(SwvkContextFlag::kGpRenderPassActive,
                                  SwvkContextFlag::kGpDirtyPipelineState,
                                  SwvkContextFlag::kGpDirtyVertexBuffers,
                                  SwvkContextFlag::kGpDirtyIndexBuffer,
                                  SwvkContextFlag::kGpDirtyBlendConstants,
                                  SwvkContextFlag::kGpDirtyStencilTest,
                                  SwvkContextFlag::kGpDirtyStencilRef,
                                  SwvkContextFlag::kGpDirtyMultisampleState,
                                  SwvkContextFlag::kGpDirtyRasterizerState,
                                  SwvkContextFlag::kGpDirtySampleLocations,
                                  SwvkContextFlag::kGpDirtyViewport,
                                  SwvkContextFlag::kGpDirtyDepthBias,
                                  SwvkContextFlag::kGpDirtyDepthBounds,
                                  SwvkContextFlag::kGpDirtyDepthClip,
                                  SwvkContextFlag::kGpDirtyDepthTest,
                                  SwvkContextFlag::kGpDirtySpecDataBlock);
  checker.check(pass.flags().raw() == Expected.raw(), "flags after the beginning");

  // A second call does nothing
  const usize Passes = fake::state().passes.size();
  pass.beginRenderPass();
  checker.check(fake::state().passes.size() == Passes, "only one pass at a time");

  // Another set that turns out to be the same in the end
  Fixture->bindRenderTargets(SwvkRenderTargets(), 0U);
  Fixture->bindRenderTargets(SwvkRenderTargets(targets), 0U);
  pass.updateRenderTargets();
  checker.check(pass.isActive() && !pass.flags().test(SwvkContextFlag::kGpDirtyRenderTargets),
                "the same render targets");

  // Unless something waits for the end of the pass, whether the targets are dirty or not
  for (const bool bDirty : {false, true}) {
    pass.beginRenderPass();
    pass.flags().set(SwvkContextFlag::kGpRenderPassNeedsFlush);

    if (bDirty) {
      pass.flags().set(SwvkContextFlag::kGpDirtyRenderTargets);
    }

    pass.updateRenderTargets();
    checker.check(!pass.isActive()
                    && pass.flags().test(SwvkContextFlag::kGpRenderPassSuspended)
                    && !pass.flags().test(SwvkContextFlag::kGpRenderPassNeedsFlush),
                  "a pass that has to be flushed");
  }

  pass.beginRenderPass();
  pass.updateRenderTargets();
  checker.check(pass.isActive(), "nothing to update");

  // Nothing is rendered to without rasterization
  pass.state().gp.flags.set(SwvkGraphicsPipelineFlag::kHasRasterizerDiscard);
  pass.flags().set(SwvkContextFlag::kGpDirtyRenderTargets);
  pass.updateRenderTargets();
  checker.check(!pass.isActive()
                  && pass.om().framebufferInfo.numAttachments()
                  == 0U
                  && pass.om().renderTargets
                  == targets
                  && gp.ms.sampleCount()
                  == 0U,
                "no targets with rasterizer discard");
  Fixture.finish(checker);
}

/// @brief Labels of render passes, and occlusion queries inside of them
void checkLabelsAndQueries(test::Checker& checker) {
  for (const bool bTiler : {false, true}) {
    const Setup Fixture({.config = bTiler ? kTiler : "swvk.tilerMode = False", .debug = "capture"});
    const Access& pass  = Fixture.pass();

    const auto    Label = [&](const SwvkRenderTargets& targets) -> dakt::string {
      Fixture.bind(targets);
      pass.beginRenderPass();
      pass.endRenderPass(true);

      const Lines Before = linesBeforePass();
      const auto  Entry =
        dakt::ranges::find_if(Before.rbegin(), Before.rend(), [](const dakt::string& line) -> bool {
          return line.starts_with("BeginDebugUtilsLabelEXT");
        });
      checker.check(linesFromPass().back() == "EndDebugUtilsLabelEXT()", "the end of a label");
      return Entry != Before.rend() ? *Entry : dakt::string();
    };

    SwvkRenderTargets targets;
    targets.color[0U] = Fixture.createTarget({.samples = VK_SAMPLE_COUNT_4_BIT, .name = "A"});
    targets.color[2U] = Fixture.createTarget({.samples = VK_SAMPLE_COUNT_4_BIT, .name = "B"});
    targets.depth =
      Fixture.createTarget({.format = kDepthFormat, .samples = VK_SAMPLE_COUNT_4_BIT, .name = "C"});

    const dakt::string All = Label(targets);
    checker.check(All.starts_with("BeginDebugUtilsLabelEXT(Render pass 1 (0: A")
                    && All.contains(", 2: B")
                    && All.contains(", DS:C")
                    && All.ends_with(", 4x MSAA))"),
                  "label of a pass with everything");

    targets.color = {};
    checker.check(Label(targets).starts_with("BeginDebugUtilsLabelEXT(Depth pass 2 (DS:C"),
                  "label of a depth pass");

    targets.color[1U]         = Fixture.createTarget({.name = "D"});
    targets.depth             = {};
    const dakt::string Single = Label(targets);
    checker.check(Single.starts_with("BeginDebugUtilsLabelEXT(Color pass 3 (1: D")
                    && !Single.contains("MSAA"),
                  "label of a color pass");
    checker.check(Label({}) == "BeginDebugUtilsLabelEXT(Render pass 4 (No attachments))",
                  "label without attachments");

    // Queries begin and end in the command buffer with the draws
    const Rc<SwvkQuery> Query = Fixture.device().createGpuQuery(VK_QUERY_TYPE_OCCLUSION, 0U);
    Fixture.bind(targets);
    Query->begin();
    Fixture->beginQuery(Query);
    pass.beginRenderPass();
    pass.endRenderPass(true);
    Fixture->endQuery(Query);
    Query->end();

    const Lines Queries =
      bTiler ? cmd::commandsOf(fake::state().inheritances.back().commands) : linesFromPass();
    const auto Begin = dakt::ranges::find_if(
      Queries, [](const dakt::string& line) -> bool { return line.starts_with("BeginQuery"); });
    const auto End = dakt::ranges::find_if(
      Queries, [](const dakt::string& line) -> bool { return line.starts_with("EndQuery"); });
    const auto EndPass = dakt::ranges::find(Queries, "EndRendering()");
    checker.check(Begin != Queries.end() && End > Begin && (bTiler || End < EndPass),
                  "a query inside of a pass");
    Fixture.finish(checker);
  }
}

void run(test::Checker& checker) {
  fake::install();

  for (const bool bFirst : {false, true}) {
    for (const bool bSecond : {false, true}) {
      checkAttachments(checker, {.unifiedLayouts = bFirst, .maintenance10 = bSecond});
      checkAttachments(checker,
                       {.maintenance7 = bFirst, .maintenance10 = bSecond, .localRead = true});
    }

    checkDepthLayouts(checker, bFirst);
    checkFinalOps(checker, bFirst);
  }

  checkLateClears(checker);
  checkSecondary(checker);
  checkDiscards(checker);
  checkResolves(checker);
  checkFirstTransition(checker);
  checkBarriers(checker);
  checkPendingBarriers(checker);
  checkImplicitResolves(checker);
  checkUpdate(checker);
  checkLabelsAndQueries(checker);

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
