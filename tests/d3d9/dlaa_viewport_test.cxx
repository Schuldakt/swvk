/// @file dlaa_viewport_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks which draws get the jitter for DLAA in their viewport, on a fake driver
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <array>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string_view>
#include <tuple>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_jitter.hxx>
#include <d3d9/dlaa_object.hxx>
#include <d3d9/dlaa_scene.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/context_access.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_renderpass.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <util/library.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace test::d3d9 {

struct Dlaa {
    using Type = dakt::unique_ptr<D3D9Dlaa> D3D9DeviceEx::*;
    friend auto                             memberOf(Dlaa tag) noexcept -> Type;
};

template struct Expose<Dlaa, &D3D9DeviceEx::m_dlaa>;

} // namespace test::d3d9

namespace {

using test::DeviceSetup;
using test::d3d9::Access;
using test::dlaa::makeFrontView;
using test::dlaa::makeSky;
using test::dlaa::placeObject;
using test::dlaa::Position;
using test::dlaa::View;
using test::draw::Canvas;
using test::draw::Color;
using test::draw::kEverything;
using test::draw::kHalf;
using test::draw::kSize;

constexpr UINT  kShadowSize  = 256U;
constexpr float kDistance    = 10.0F;
/// What the viewport of Direct3D 9 is moved by anyway
constexpr float kPixelCenter = 0.5F;

// The driver

/// @brief The pipelines that were created. They are never looked at.
struct Pipelines {
    Mutex                                   mutex;
    dakt::vector<dakt::unique_ptr<uint32t>> objects;
};

auto pipelines() -> Pipelines& {
  static Pipelines instance;
  return instance;
}

VKAPI_ATTR auto VKAPI_CALL createGraphicsPipelines(VkDevice /*device*/,
                                                   VkPipelineCache /*cache*/,
                                                   uint32t /*count*/,
                                                   const VkGraphicsPipelineCreateInfo* /*info*/,
                                                   const VkAllocationCallbacks* /*allocator*/,
                                                   VkPipeline* pipeline) -> VkResult {
  const dakt::scoped_lock Lock(pipelines().mutex);
  pipelines().objects.push_back(dakt::make_unique<uint32t>(0U));
  void* pHandle = pipelines().objects.back().get();
  *pipeline     = static_cast<VkPipeline>(pHandle);
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroyPipeline(VkDevice /*device*/,
                                           VkPipeline /*pipeline*/,
                                           const VkAllocationCallbacks* /*allocator*/) {
}

VKAPI_ATTR void VKAPI_CALL updateDescriptorSets(VkDevice /*device*/,
                                                uint32t /*writeCount*/,
                                                const VkWriteDescriptorSet* /*writes*/,
                                                uint32t /*copyCount*/,
                                                const VkCopyDescriptorSet* /*copies*/) {
}

// The game

/// @brief Draws the passes of a frame, and looks at the viewport of each
class Game {

  public:
    Game(test::Checker& checker, const char* config)
        : m_checker(&checker)
        , m_setup(test::fake::renderpass::createDevice({.config = config}))
        , m_canvas(m_setup)
        , m_access(m_setup.device())
        , m_shader(m_canvas.createVertexShader(test::dlaa::makeObjectShader()))
        , m_white(m_canvas.createPixelShader(test::draw::makeConstantShader()))
        , m_declaration(test::dlaa::createObjectDeclaration(m_canvas))
        , m_target(m_canvas.createTarget())
        , m_depth(m_canvas.createDepth())
        , m_color_copy(m_canvas.createTarget())
        , m_depth_copy(m_canvas.createDepth())
        , m_shadow_depth(m_canvas.createDepth(kShadowSize))
        , m_dlaa((m_setup.device()->*memberOf(test::d3d9::Dlaa{})).get()) {
      m_setup->CreateRenderTarget(kShadowSize,
                                  kShadowSize,
                                  D3DFMT_A8R8G8B8,
                                  D3DMULTISAMPLE_NONE,
                                  0U,
                                  FALSE,
                                  &m_shadow,
                                  nullptr);

      if (m_dlaa != nullptr) {
        m_dlaa->tracker.setBackBuffer({
         .id     = getSurface(m_target.ptr())->getCommonTexture(),
         .width  = static_cast<uint32t>(kSize),
         .height = static_cast<uint32t>(kSize),
        });
      }
    }

    [[nodiscard]] auto dlaa() const noexcept -> D3D9Dlaa* { return m_dlaa; }

    /// @brief Draws a frame, and expects an offset for the scene and for nothing else
    void play(const DlaaOffset& jitter) const {
      constexpr DlaaOffset kNone;

      m_canvas.reset();
      m_setup->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
      bind(m_target, m_depth);
      m_setup->Clear(0U, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, Color::kBlack, 1.0F, 0U);

      drawObject(makeFrontView());
      expect(jitter, "depth prepass");

      drawFullScreen();
      expect(kNone, "a full-screen draw between the passes");

      m_setup->Clear(0U, nullptr, D3DCLEAR_TARGET, Color::kBlack, 1.0F, 0U);

      // A shadow map between two passes, and nothing that changes the viewport besides
      drawObject(makeFrontView());
      expect(jitter, "base pass");
      bind(m_shadow, m_shadow_depth);
      drawObject(makeFrontView());
      expect(kNone, "shadow map or portrait", kShadowSize);
      bind(m_target, m_depth);

      drawLight(jitter);

      drawObject(makeSky(makeFrontView()));
      expect(jitter, "sky");

      m_setup->SetVertexShader(nullptr);
      drawTriangle();
      expect(kNone, "fixed function");

      checkSmallViewport(jitter);

      m_setup->StretchRect(m_depth.ptr(), nullptr, m_depth_copy.ptr(), nullptr, D3DTEXF_NONE);
      m_setup->StretchRect(m_target.ptr(), nullptr, m_color_copy.ptr(), nullptr, D3DTEXF_NONE);
      drawObject(makeFrontView());
      expect(jitter, "transparent object");

      drawFullScreen();
      expect(kNone, "the point");
      drawObject(makeFrontView());
      expect(kNone, "particles after the point");
      drawFullScreen();
      expect(kNone, "interface");
    }

  private:
    test::Checker*                   m_checker;
    DeviceSetup                      m_setup;
    Canvas                           m_canvas;
    Access                           m_access;
    Com<IDirect3DVertexShader9>      m_shader;
    Com<IDirect3DPixelShader9>       m_white;
    Com<IDirect3DVertexDeclaration9> m_declaration;
    Com<IDirect3DSurface9>           m_target;
    Com<IDirect3DSurface9>           m_depth;
    Com<IDirect3DSurface9>           m_color_copy;
    Com<IDirect3DSurface9>           m_depth_copy;
    Com<IDirect3DSurface9>           m_shadow;
    Com<IDirect3DSurface9>           m_shadow_depth;
    D3D9Dlaa*                        m_dlaa;

    void bind(const Com<IDirect3DSurface9>& target, const Com<IDirect3DSurface9>& depth) const {
      m_setup->SetRenderTarget(0U, target.ptr());
      m_setup->SetDepthStencilSurface(depth.ptr());
    }

    void drawTriangle() const {
      const View                      View     = makeFrontView();
      const dakt::array<Position, 3U> Vertices = {placeObject(View, -1.0F, -1.0F, kDistance),
                                                  placeObject(View, 1.0F, -1.0F, kDistance),
                                                  placeObject(View, 0.0F, 1.0F, kDistance)};
      m_setup->SetVertexDeclaration(m_declaration.ptr());
      m_setup->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1U, Vertices.data(), sizeof(Position));
    }

    void drawObject(const View& view) const {
      m_setup->SetVertexShader(m_shader.ptr());
      m_setup->SetPixelShader(m_white.ptr());
      test::dlaa::setObjectCamera(*m_setup.device(), view);
      drawTriangle();
    }

    /// @brief Draws an object again as the game does it for a light, with a scissor rectangle
    void drawLight(const DlaaOffset& jitter) const {
      constexpr RECT kScissor = {.left = 2, .top = 3, .right = kHalf, .bottom = kHalf + 1};
      m_setup->SetScissorRect(&kScissor);
      m_setup->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
      m_setup->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
      drawObject(makeFrontView());
      expect(jitter, "light pass");
      inspect([&](const VkViewport& /*viewport*/, const VkRect2D& scissor) -> void {
        m_checker->check(scissor.offset.x
                           == kScissor.left
                           && scissor.offset.y
                           == kScissor.top
                           && scissor.extent.width
                           == static_cast<uint32t>(kScissor.right - kScissor.left)
                           && scissor.extent.height
                           == static_cast<uint32t>(kScissor.bottom - kScissor.top),
                         "the scissor rectangle stays");
      });
      m_setup->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
      m_setup->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    }

    /// @brief The offset is in pixels, whatever the game sets, and the game does not see it
    void checkSmallViewport(const DlaaOffset& jitter) const {
      constexpr D3DVIEWPORT9 kSmall = {.X      = 4U,
                                       .Y      = 8U,
                                       .Width  = DWORD{kHalf},
                                       .Height = DWORD{kHalf} / 2U,
                                       .MinZ   = 0.0F,
                                       .MaxZ   = 1.0F};
      D3DVIEWPORT9           before = {};
      D3DVIEWPORT9           after  = {};
      m_setup->GetViewport(&before);
      m_setup->SetViewport(&kSmall);
      drawObject(makeFrontView());
      m_setup->GetViewport(&after);
      m_setup->SetViewport(&before);

      m_checker->check(after.X == kSmall.X && after.Y == kSmall.Y, "the viewport of the game");
      inspect([&](const VkViewport& viewport, const VkRect2D& /*scissor*/) -> void {
        m_checker->check(viewport.x
                           == static_cast<float>(kSmall.X)
                           + kPixelCenter
                           + jitter.x
                           && viewport.y
                           == static_cast<float>(kSmall.Y + kSmall.Height)
                           + kPixelCenter
                           + jitter.y
                           && viewport.width
                           == static_cast<float>(kSmall.Width)
                           && viewport.height
                           == -static_cast<float>(kSmall.Height),
                         "a part of the target");
      });
    }

    /// @brief Draws a quad with transformed vertices, and leaves everything else as it was
    void drawFullScreen() const {
      m_setup->SetFVF(test::draw::WindowVertex::kFvf);
      m_canvas.drawQuad(kEverything, Color::kWhite);
    }

    /// @brief Calls a function with the viewport and scissor rectangle of the last draw
    template <typename Fn> void inspect(const Fn& fn) const {
      m_access.emit([&fn](SwvkContext* context) -> void {
        const auto& state = test::context::Access(*context).state();
        fn(state.vp.viewports[0U], state.vp.scissorRects[0U]);
      });
      m_setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
    }

    /// @brief Checks the last draw, whose viewport is the whole target
    void expect(const DlaaOffset& offset, dakt::string_view what, UINT size = UINT{kSize}) const {
      const auto Size = static_cast<float>(size);

      inspect([&](const VkViewport& viewport, const VkRect2D& scissor) -> void {
        m_checker->check(
          viewport.x == kPixelCenter + offset.x && viewport.y == Size + kPixelCenter + offset.y,
          what);
        m_checker->check(viewport.width == Size && viewport.height == -Size, "the size");
        m_checker->check(what == "light pass" || scissor.extent.width == size, "the scissor");
      });
    }
};

/// @brief The device is as it was without the option
void checkInert(test::Checker& checker) {
  // The fake driver can only have one device at a time
  {
    const Game Plain(checker, "");
    checker.check(Plain.dlaa() == nullptr, "no analysis");
    Plain.play({});
    Plain.play({});
  }

  for (const char* szConfig :
       {"d3d9.dlaaDebug = state", "d3d9.dlaa = True; d3d9.dlaaEvaluate = False; d3d9.dlaaJitterPhases = 0"}) {
    const Game Observed(checker, szConfig);

    for (uint32t i = 0U; i < 2U; i++) {
      Observed.play({});
      checker.check(Observed.dlaa()->viewportUpdates == 0U, "no additional work");
      checker.check(Observed.dlaa()->tracker.endFrame().state == DlaaFrameState::kReady, "ready");
    }
  }
}

void checkFrames(test::Checker& checker) {
  constexpr uint32t kPhases = 3U;

  const Game        Playing(checker, "d3d9.dlaa = True; d3d9.dlaaEvaluate = False; d3d9.dlaaJitterPhases = 3");
  D3D9Dlaa*         pDlaa = Playing.dlaa();

  if (pDlaa == nullptr) {
    checker.check(false, "the analysis");
    return;
  }

  Playing.play({});
  checker.check(pDlaa->tracker.endFrame().state == DlaaFrameState::kReady, "the first frame");

  for (uint32t i = 0U; i <= kPhases; i++) {
    const DlaaOffset Offset = getHaltonOffset((i % kPhases) + 1U);
    checker.check(pDlaa->tracker.current().jitter == Offset, "known before the first draw");
    pDlaa->viewportUpdates = 0U;
    Playing.play(Offset);
    checker.check(pDlaa->viewportUpdates != 0U, "updates are counted");
    checker.check(pDlaa->tracker.endFrame().jitter == Offset, "the offset of the frame");
  }

  // Nothing was drawn, as while loading
  dakt::ignore = pDlaa->tracker.endFrame();
  Playing.play({});
}

auto run() -> int {
  using util::functionCast;

  test::Checker checker;

  // The first of two functions with the same name is used
  test::fake::addDeviceFunctions(dakt::to_array<test::fake::FunctionEntry>({
   {"vkCreateGraphicsPipelines", functionCast<PFN_vkVoidFunction>(&createGraphicsPipelines)},
   {        "vkDestroyPipeline",         functionCast<PFN_vkVoidFunction>(&destroyPipeline)},
   {   "vkUpdateDescriptorSets",    functionCast<PFN_vkVoidFunction>(&updateDescriptorSets)},
  }));
  test::fake::renderpass::install();

  test::Checker::phase("without jitter");
  checkInert(checker);
  test::Checker::phase("with jitter");
  checkFrames(checker);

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
