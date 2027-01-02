/// @file dlaa_join_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks what DLAA does to the picture of a frame, on the driver of the machine
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_jitter.hxx>
#include <d3d9/dlaa_motion.hxx>
#include <d3d9/dlaa_object.hxx>
#include <d3d9/dlaa_scene.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <d3d9/present_scene.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_ngx.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/motion_vectors.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <util/env.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace test::d3d9 {

struct Dlaa {
    using Type = dakt::unique_ptr<D3D9Dlaa> D3D9DeviceEx::*;
    friend auto                             memberOf(Dlaa tag) noexcept -> Type;
};

struct Decide {
    using Type = void (D3D9DeviceEx::*)(const D3DPRESENT_PARAMETERS&);
    friend auto       memberOf(Decide tag) noexcept -> Type;
};

struct EndFrame {
    using Type = void (D3D9DeviceEx::*)();
    friend auto       memberOf(EndFrame tag) noexcept -> Type;
};

template struct Expose<Dlaa, &D3D9DeviceEx::m_dlaa>;
template struct Expose<Decide, &D3D9DeviceEx::decideDlaa>;
template struct Expose<EndFrame, &D3D9DeviceEx::endDlaaFrame>;

} // namespace test::d3d9

namespace {

namespace fs = dakt::filesystem;

using test::DeviceSetup;
using test::dlaa::makeFrontView;
using test::dlaa::makeSky;
using test::dlaa::placeObject;
using test::dlaa::Position;
using test::dlaa::View;
using test::draw::Canvas;
using test::draw::Color;
using test::draw::Image;
using test::draw::kEverything;
using test::draw::kHalf;
using test::draw::kSize;
using test::fake::ngx::FakeApi;
using test::fake::ngx::LibraryFolder;
using test::fake::ngx::Names;
using test::fake::ngx::Script;
using test::real::Model;
using test::real::modelOf;
using test::real::RealDevice;

using FloatColor                    = dakt::array<float, 4U>;

/// Distances of the two objects
constexpr float      kNear          = 10.0F;
constexpr float      kFar           = 100.0F;

constexpr D3DCOLOR   kAlpha         = 0xFF00'0000U;
constexpr D3DCOLOR   kEmpty         = 0x4010'2030U;
constexpr D3DCOLOR   kWorld         = 0x33CC'3300U;
constexpr D3DCOLOR   kSky           = 0x9900'66FFU;
constexpr FloatColor kWorldColor    = {0.8F, 0.2F, 0.0F, 0.2F};
constexpr FloatColor kSkyColor      = {0.0F, 0.4F, 1.0F, 0.6F};

/// What the stand-in for NGX writes everywhere, and the same as a color without its alpha
constexpr VkClearColorValue kResult = {
 .float32 = {0.2F, 0.4F, 0.6F, 0.8F}
};
constexpr D3DCOLOR kResultColor   = 0x0033'6699U;

/// Pixels that are far from every edge
constexpr POINT       kWorldPixel = {.x = 10, .y = 40};
constexpr POINT       kSkyPixel   = {.x = 50, .y = 10};
constexpr POINT       kEmptyPixel = {.x = 50, .y = 50};

constexpr const char* kRaw        = "d3d9.dlaa = True; d3d9.dlaaEvaluate = False";

/// @returns The scene as the game draws it, without jitter
auto makeScene() -> Image {
  Image result(kEmpty);
  result.fill({.left = 0, .top = 0, .right = kHalf, .bottom = kSize}, kWorld);
  result.fill({.left = kHalf, .top = 0, .right = kSize, .bottom = kHalf}, kSky);
  return result;
}

/// @brief How the game gets the scene to the passes after it
enum class Copies : uint8t {
  kBoth, ///< Copies of depth and color, as with multisampling
  kNone, ///< It is drawn to a texture that they read, as without
};

/// @brief The pictures of a frame
struct Pictures {
    /// The texture with the scene
    Image scene;
    /// What the next pass of the game makes of it
    Image next;
};

/// @brief A game with two objects and a camera
class Game {

  public:
    /// @param real The device. With legacy descriptors, a shader has all types of a sampler, and
    /// the
    ///             layer checks the image against those that are never used (VUID 06479 and 07752).
    ///             So nothing reads the scene then, and everything of DLAA is still validated.
    Game(test::Checker& checker, const RealDevice& real, const DeviceSetup& setup)
        : m_checker(&checker)
        , m_reads_scene(modelOf(*real.device()) != Model::kLegacy)
        , m_canvas(setup)
        , m_shader(m_canvas.createVertexShader(test::dlaa::makeObjectShader()))
        , m_color_shader(m_canvas.createPixelShader(test::draw::makeConstantShader()))
        , m_texture_shader(m_canvas.createPixelShader(test::draw::makeTextureShader()))
        , m_declaration(test::dlaa::createObjectDeclaration(m_canvas))
        , m_target(m_canvas.createTarget())
        , m_depth(m_canvas.createDepth())
        , m_copy(m_canvas.createTexture(D3DUSAGE_RENDERTARGET))
        , m_depth_copy(m_canvas.createDepth()) {
      m_copy->GetSurfaceLevel(0U, &m_copy_surface);
      decide();
    }

    /// @returns Whether the pass after the scene reads it, as in the game
    [[nodiscard]] auto readsScene() const noexcept -> bool { return m_reads_scene; }

    [[nodiscard]] auto dlaa() const noexcept -> D3D9Dlaa& {
      return *(m_canvas.device()->*memberOf(test::d3d9::Dlaa{}));
    }

    /// @brief What @c Reset does for DLAA, with "High" in the menu of the game
    void decide() const {
      auto parameters             = test::present9::zeroed<D3DPRESENT_PARAMETERS>();
      parameters.BackBufferWidth  = UINT{kSize};
      parameters.BackBufferHeight = UINT{kSize};
      parameters.Windowed         = TRUE;
      parameters.MultiSampleType  = D3DMULTISAMPLE_4_SAMPLES;
      (m_canvas.device()->*memberOf(test::d3d9::Decide{}))(parameters);

      dlaa().tracker.setBackBuffer({
       .id     = getSurface(m_target.ptr())->getCommonTexture(),
       .width  = static_cast<uint32t>(kSize),
       .height = static_cast<uint32t>(kSize),
      });
    }

    /// @brief Draws a frame up to the first pass after the scene
    [[nodiscard]] auto draw(const View& camera, Copies copies = Copies::kBoth) const -> Pictures {
      constexpr DWORD kEveryPart = D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL;

      m_canvas.reset();
      m_canvas->SetRenderTarget(0U,
                                copies == Copies::kBoth ? m_target.ptr() : m_copy_surface.ptr());
      m_canvas->SetDepthStencilSurface(m_depth.ptr());
      m_canvas->Clear(0U, nullptr, kEveryPart, Color::kBlack, 1.0F, 0U);
      m_canvas->Clear(0U, nullptr, D3DCLEAR_TARGET, kEmpty, 1.0F, 0U);

      m_canvas->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
      m_canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
      m_canvas->SetVertexDeclaration(m_declaration.ptr());
      m_canvas->SetVertexShader(m_shader.ptr());
      m_canvas->SetPixelShader(m_color_shader.ptr());

      drawObject(makeFrontView(), camera, kWorldColor, kNear, {-1.0F, -1.0F, 0.0F, 1.0F});
      drawObject(
        makeSky(makeFrontView()), makeSky(camera), kSkyColor, kFar, {0.0F, 0.0F, 1.0F, 1.0F});

      if (copies == Copies::kBoth) {
        m_canvas->StretchRect(m_depth.ptr(), nullptr, m_depth_copy.ptr(), nullptr, D3DTEXF_NONE);
        m_canvas->StretchRect(m_target.ptr(), nullptr, m_copy_surface.ptr(), nullptr, D3DTEXF_NONE);
      }

      // The first pass after the scene reads the texture and draws to the back buffer
      m_canvas.reset();
      m_canvas->SetRenderTarget(0U, m_target.ptr());

      if (m_reads_scene) {
        m_canvas->SetPixelShaderConstantF(0U, FloatColor{}.data(), 1U);
        m_canvas->SetPixelShader(m_texture_shader.ptr());
        m_canvas->SetTexture(0U, m_copy.ptr());
      }

      m_canvas.drawQuad(kEverything, Color::kWhite);

      const DlaaFrame& frame = dlaa().tracker.current();
      m_checker->check(frame.state == DlaaFrameState::kReady && frame.sky, "a frame for DLAA");
      m_checker->check(frame.isCopied == (copies == Copies::kBoth), "the copies");

      return {.scene = m_canvas.read(m_copy_surface.ptr()), .next = m_canvas.read(m_target.ptr())};
    }

    /// @brief Ends the frame as @c Present does
    void endFrame() const { (m_canvas.device()->*memberOf(test::d3d9::EndFrame{}))(); }

    void synchronize() const {
      m_canvas.device()->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
    }

  private:
    test::Checker*                   m_checker;
    bool                             m_reads_scene;
    Canvas                           m_canvas;
    Com<IDirect3DVertexShader9>      m_shader;
    Com<IDirect3DPixelShader9>       m_color_shader;
    Com<IDirect3DPixelShader9>       m_texture_shader;
    Com<IDirect3DVertexDeclaration9> m_declaration;
    Com<IDirect3DSurface9>           m_target;
    Com<IDirect3DSurface9>           m_depth;
    Com<IDirect3DTexture9>           m_copy;
    Com<IDirect3DSurface9>           m_copy_surface;
    Com<IDirect3DSurface9>           m_depth_copy;

    /// @brief Draws a rectangle that faces the first camera
    /// @param place The camera that it was placed for
    /// @param camera The camera that looks at it
    /// @param rect Left, bottom, right and top on the screen of the first camera, from -1 to 1
    void drawObject(const View&       place,
                    const View&       camera,
                    const FloatColor& color,
                    float             distance,
                    const FloatColor& rect) const {
      const auto [Left, Bottom, Right, Top] = rect;
      test::dlaa::setObjectCamera(*m_canvas.device(), camera);
      m_canvas->SetPixelShaderConstantF(0U, color.data(), 1U);

      const dakt::array<Position, 4U> Vertices = {placeObject(place, Left, Bottom, distance),
                                                  placeObject(place, Right, Bottom, distance),
                                                  placeObject(place, Left, Top, distance),
                                                  placeObject(place, Right, Top, distance)};
      m_canvas->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2U, Vertices.data(), sizeof(Position));
    }
};

/// @returns Whether two pictures have the same alpha
auto hasSameAlpha(const Image& a, const Image& b) -> bool {
  for (LONG y = 0; y < kSize; y++) {
    for (LONG x = 0; x < kSize; x++) {
      if (((a.at(x, y) ^ b.at(x, y)) & kAlpha) != 0U) {
        return false;
      }
    }
  }

  return true;
}

/// @returns The colors of the result with the alpha of a picture
auto makeReplaced(const Image& scene) -> Image {
  Image result = scene;

  for (LONG y = 0; y < kSize; y++) {
    for (D3DCOLOR& pixel : result.row(y)) {
      pixel = (pixel & kAlpha) | kResultColor;
    }
  }

  return result;
}

/// @brief Without NVIDIA's runtime, the scene stays as the game drew it, with jitter
void checkRaw(test::Checker& checker, RealDevice& real) {
  {
    const DeviceSetup Setup(real.device());
    const Game        Playing(checker, real, Setup);
    checker.check(Playing.dlaa().isActive(), "active without the runtime");

    const Pictures First = Playing.draw(makeFrontView());
    checker.check(
      First.scene == makeScene() && (!Playing.readsScene() || First.next == First.scene),
      "nothing changes");
    Playing.endFrame();
    checker.check(Playing.dlaa().tracker.current().jitter != DlaaOffset(), "there is jitter");
    Playing.endFrame();
  }

  real.checkMessages("raw");
}

/// @returns The color for a motion, as in dlaa_compose.comp
auto toMotionColor(const dakt::array<double, 2U>& motion, D3DCOLOR alpha) -> D3DCOLOR {
  constexpr double   kLongest = 32.0;
  constexpr double   kMaximum = 255.0;
  constexpr double   kMiddle  = 0.5;
  constexpr uint32t  kRed     = 16U;
  constexpr uint32t  kGreen   = 8U;
  constexpr D3DCOLOR kBlue    = 0x80U;

  const auto         Channel  = [](double value) -> D3DCOLOR {
    const double dPart  = dakt::clamp(value / kLongest, -1.0, 1.0);
    const double dShown = kMiddle + (kMiddle * dakt::copysign(dakt::sqrt(dakt::abs(dPart)), dPart));
    return static_cast<D3DCOLOR>(dakt::lround(dShown * kMaximum));
  };

  return alpha | (Channel(motion[0U]) << kRed) | (Channel(motion[1U]) << kGreen) | kBlue;
}

/// @brief The view of the motion vectors, for a camera that stands still and one that moves
void checkMotion(test::Checker& checker, RealDevice& real) {
  constexpr double kTurn = 0.1;
  constexpr double kMove = 0.3;

  /// @brief A pixel, its value in the depth buffer, and its alpha
  struct Case {
      POINT    pixel = {};
      double   depth = 1.0;
      D3DCOLOR alpha = 0U;
  };

  const View Still                   = makeFrontView();
  const View Sky                     = makeSky(Still);
  View       moving                  = Still;
  moving.yaw                        += kTurn;
  moving.position[0U]               += kMove;

  const dakt::array<Case, 3U> Cases  = {
   Case{
        .pixel = kWorldPixel, .depth = Still.depth + (Still.offset / kNear), .alpha = kWorld & kAlpha},
   Case{  .pixel = kSkyPixel,      .depth = Sky.depth + (Sky.offset / kFar),   .alpha = kSky & kAlpha},
   Case{.pixel = kEmptyPixel,                                  .depth = 1.0, .alpha = kEmpty & kAlpha},
  };

  {
    const DeviceSetup Setup(real.device());
    const Game        Playing(checker, real, Setup);

    // Jitter is on from the second frame, and the camera moves in the last one
    for (uint32t frame = 0U; frame < 3U; frame++) {
      const Image Shown = Playing.draw(frame < 2U ? Still : moving).scene;
      const auto  Cameras =
        makeMotionCameras(Playing.dlaa().tracker.current(), Playing.dlaa().tracker.previous());

      for (const Case& entry : Cases) {
        const auto Motion = referenceMotion(Cameras, entry.pixel.x, entry.pixel.y, entry.depth);
        Image      expected(toMotionColor(Motion, entry.alpha));
        Image      found(Shown.at(entry.pixel.x, entry.pixel.y));
        checker.check(found.isClose(expected, 2), "the color of a vector");
        checker.check((dakt::hypot(Motion[0U], Motion[1U]) > 1.0) == (frame == 2U), "moves");
      }

      // There is no back buffer that could show the bars
      dakt::ignore = Playing.dlaa().tracker.endFrame();
      Playing.dlaa().forgetImages();
    }
  }

  real.checkMessages("motion");
}

/// @brief A stand-in for NGX fills its output with one color, which has to be everywhere then
void checkResult(test::Checker& checker, RealDevice& real) {
  Script     script;
  const auto Vkd    = real.device()->vkd();

  script.onEvaluate = [&Vkd](VkCommandBuffer commands, const SwvkNgxFrame& frame) -> void {
    constexpr VkImageSubresourceRange kWhole = {
     .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
     .baseMipLevel   = 0U,
     .levelCount     = 1U,
     .baseArrayLayer = 0U,
     .layerCount     = 1U,
    };
    Vkd->vkCmdClearColorImage(
      commands, frame.output.image, VK_IMAGE_LAYOUT_GENERAL, &kResult, 1U, &kWhole);
  };

  {
    const DeviceSetup Setup(real.device(),
                            false,
                            D3DCREATE_HARDWARE_VERTEXPROCESSING,
                            dakt::make_unique<FakeApi>(script));
    const Game        Playing(checker, real, Setup);
    checker.check(script.calls == Names{"init", "query", "create 64x64"}, "started");
    checker.check(Playing.dlaa().isActive(), "active");

    const Image Expected = makeReplaced(makeScene());

    for (const Copies Way : {Copies::kBoth, Copies::kNone}) {
      const Pictures Shown = Playing.draw(makeFrontView(), Way);
      const auto&    frame = Playing.dlaa().tracker.current();
      Playing.synchronize();

      checker.check(Shown.scene.isClose(makeReplaced(Shown.scene), 1), "the colors of the result");
      checker.check(Way == Copies::kNone || hasSameAlpha(Shown.scene, Expected),
                    "the alpha of the game");
      checker.check(!Playing.readsScene() || Shown.next == Shown.scene, "the next pass reads it");
      checker.check(script.frame.jitterX
                      == frame.jitter.x
                      && script.frame.jitterY
                      == frame.jitter.y
                      && script.frame.reset
                      == (Way == Copies::kBoth),
                    "the offset, and a reset in the first frame");
      checker.check(script.frame.depth.format
                      == VK_FORMAT_D24_UNORM_S8_UINT
                      && script.frame.motionVectors.format
                      == VK_FORMAT_R16G16_SFLOAT,
                    "the depth goes in as it is");
      Playing.endFrame();
    }

    // It fails once, and that is the end of it until the next reset
    script.calls.clear();
    script.evaluateError  = SwvkNgxError::kUnsupportedFormat;
    const Pictures Failed = Playing.draw(makeFrontView());
    checker.check((Failed.scene.at(kWorldPixel.x, kWorldPixel.y) & ~kAlpha) == (kWorld & ~kAlpha),
                  "the scene stays");
    Playing.endFrame();
    checker.check(!Playing.dlaa().isActive() && Setup->hasSingleSamples(), "stopped");
    checker.check(Playing.dlaa().tracker.current().jitter == DlaaOffset(), "without jitter");

    script.evaluateError.reset();
    checker.check(Playing.draw(makeFrontView()).scene == makeScene(), "the plain scene");
    Playing.endFrame();
    checker.check(script.calls == Names{"evaluate"}, "there is no other attempt");

    Playing.decide();
    checker.check(script.calls == Names{"evaluate", "release", "create 64x64"}, "but in a reset");
    checker.check(Playing.dlaa().isActive(), "active again");
    checker.check(Playing.draw(makeFrontView()).scene.isClose(Expected, 1), "and it works");
    Playing.endFrame();
    script.calls.clear();
  }

  checker.check(script.calls == Names{"release", "shutdown"}, "the end");
  real.checkMessages("result");
}

/// @returns The numbers at the start of a file of SwvkContext::dumpImage, without the first 8 bytes
auto readHeader(const fs::path& path) -> dakt::array<uint32t, 4U> {
  constexpr dakt::string_view kMagic = "SWVKIMG1";
  dakt::ifstream              file(path, dakt::ios::binary);
  const dakt::vector<char>    Bytes{dakt::istreambuf_iterator<char>(file), {}};
  dakt::array<uint32t, 4U>    result = {};

  if (Bytes.size()
      > kMagic.size()
      + sizeof(result)
      && dakt::string_view(Bytes.data(), kMagic.size())
      == kMagic) {
    dakt::memcpy(result.data(), &Bytes[kMagic.size()], sizeof(result));

    // The pixels have to follow
    if (Bytes.size()
        - kMagic.size()
        - sizeof(result)
        != usize{result[0U]}
        * result[1U]
        * result[3U]) {
      result = {};
    }
  }

  return result;
}

void checkFiles(test::Checker& checker, RealDevice& real, const fs::path& folder) {
  const fs::path Target = folder / "dump";
  fs::remove_all(Target);
  ::SetEnvironmentVariableA("SWVK_DLAA_DUMP", Target.string().c_str());
  ::SetEnvironmentVariableA("SWVK_DLAA_DUMP_FRAMES", "1");

  {
    const DeviceSetup Setup(real.device());
    const Game        Playing(checker, real, Setup);

    for (uint32t i = 0U; i < 3U; i++) {
      dakt::ignore = Playing.draw(makeFrontView());
      Playing.endFrame();
    }

    Playing.synchronize();
  }

  ::SetEnvironmentVariableA("SWVK_DLAA_DUMP", nullptr);
  ::SetEnvironmentVariableA("SWVK_DLAA_DUMP_FRAMES", nullptr);

  constexpr auto kSide      = static_cast<uint32t>(kSize);
  /// Four images and the list
  constexpr ptrdifft kFiles = 5;

  for (const auto& [szName, Format] : dakt::to_array<dakt::pair<const char*, VkFormat>>({
        { "color",    VK_FORMAT_B8G8R8A8_UNORM},
        { "depth", VK_FORMAT_D24_UNORM_S8_UINT},
        {"motion",     VK_FORMAT_R16G16_SFLOAT},
        {"output",    VK_FORMAT_B8G8R8A8_UNORM}
  })) {
    const auto Header = readHeader(Target / dakt::format("f000001_{}.img", szName));
    checker.check(Header == dakt::array{kSide, kSide, static_cast<uint32t>(Format), 4U}, szName);
  }

  dakt::ifstream lines(Target / "frames.txt");
  dakt::string   line;
  checker.check(dakt::getline(lines, line) && line.starts_with("1 "), "a line for the frame");
  checker.check(!dakt::getline(lines, line), "and only one");
  lines.close();

  checker.check(dakt::distance(fs::directory_iterator(Target), fs::directory_iterator()) == kFiles,
                "no other files");
  real.checkMessages("files");
}

/// @brief The whole way with NVIDIA's runtime. The quality is not judged here.
void checkRuntime(test::Checker& checker, RealDevice& real) {
  constexpr uint32t kFrames    = 32U;
  constexpr int     kTolerance = 6;

  {
    const DeviceSetup Setup(real.device());
    const Game        Playing(checker, real, Setup);
    checker.check(Playing.dlaa().isActive(), "the runtime works");

    for (uint32t i = 0U; i < kFrames; i++) {
      const Pictures Shown = Playing.draw(makeFrontView());

      for (const auto& [Pixel, Expected] :
           {dakt::pair(kWorldPixel, kWorld), dakt::pair(kSkyPixel, kSky)}) {
        checker.check(Image(Shown.scene.at(Pixel.x, Pixel.y)).isClose(Image(Expected), kTolerance),
                      "a color");
      }

      Playing.endFrame();
    }

    checker.check(Playing.dlaa().isActive(), "it never failed");
  }

  real.checkMessages("runtime");
}

void run(test::Checker& checker) {
  constexpr dakt::string_view kLibraryDirectory = SWVK_TESTS_NGX_DLL_DIR;
  const LibraryFolder         Folder;

  test::Checker::phase("without the runtime");
  test::real::forEachModel(
    checker, [&](RealDevice& real) -> void { checkRaw(checker, real); }, {.config = kRaw});

  test::Checker::phase("motion vectors");
  test::real::forEachModel(
    checker,
    [&](RealDevice& real) -> void { checkMotion(checker, real); },
    {.config = "d3d9.dlaa = True; d3d9.dlaaEvaluate = False; d3d9.dlaaDebug = motion"});

  test::Checker::phase("files");
  {
    RealDevice real(checker, {.config = kRaw});
    checkFiles(checker, real, Folder.path());
    real.finish();
  }

  const dakt::string Config   = Folder.config();
  bool               isNvidia = false;

  {
    RealDevice real(checker, {.config = Config.c_str()});
    isNvidia = real.device()->hasNgxExtensions();
    real.finish();
  }

  if (!isNvidia) {
    dakt::cout << "  no SDK, or no device for NVIDIA's runtime: the rest is left out\n";
    return;
  }

  test::Checker::phase("a stand-in for the runtime");
  test::real::forEachModel(checker,
                           [&](RealDevice& real) -> void { checkResult(checker, real); },
                           {.config = Config.c_str()});

  // Each start of the runtime also starts NVIDIA's updater
  if (env::getEnvVar("SWVK_TEST_NGX") != "1" || kLibraryDirectory.empty()) {
    dakt::cout << "  SWVK_TEST_NGX is not 1: NVIDIA's runtime is left out\n";
    return;
  }

  test::Checker::phase("NVIDIA's runtime");
  const dakt::string Real =
    dakt::format("d3d9.dlaa = True;swvk.ngxPath = \"{}\"", kLibraryDirectory);
  RealDevice real(checker, {.config = Real.c_str()});
  checkRuntime(checker, real);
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
