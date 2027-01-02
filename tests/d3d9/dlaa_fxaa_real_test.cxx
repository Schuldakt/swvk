/// @file dlaa_fxaa_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks that the picture of DLAA goes through the game's FXAA unchanged, on the driver of
///        the machine
/// @version 0.1
/// @date 2026-12-28
///
/// The second part takes the shaders of the game, which are not part of the repository, and is left
/// out without them.

#include <core/config>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <memory>
#include <string_view>
#include <tuple>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>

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

namespace fs = dakt::filesystem;

using test::DeviceSetup;
using test::draw::Canvas;
using test::draw::Color;
using test::draw::Image;
using test::draw::kEverything;
using test::draw::kSize;
using test::real::RealDevice;

using Vector                  = dakt::array<float, 4U>;

/// Register of the threshold in the shader of this test
constexpr uint32t kThreshold  = 5U;
/// What the application sets it to, and the color that this is
constexpr Vector   kGame      = {0.2F, 0.4F, 0.6F, 1.0F};
constexpr D3DCOLOR kGameColor = 0xFF33'6699U;

/// @returns A pixel shader that shows the constant with the threshold of FXAA
/// @param name What the constant is called
auto makeThresholdShader(const char* name) -> dxbc_spv::sm3::test::Bytecode {
  using namespace dxbc_spv::sm3;
  using namespace dxbc_spv::sm3::test;

  constexpr uint32t kFloats = 2U;
  constexpr uint32t kModel  = 3U;

  Bytecode          code(ShaderType::kPixel, kModel, 0U);
  code
    .addComment(makeConstantTable({
     {.name = name, .registerSet = kFloats, .index = kThreshold, .count = 1U},
  }))
    .add(OpCode::kMov,
         {makeDst(RegisterType::kColorOut, 0U), makeSrc(RegisterType::kConst, kThreshold)});
  return code.end();
}

/// @brief A device whose target counts as the back buffer
class Screen {

  public:
    explicit Screen(const DeviceSetup& setup)
        : m_canvas(setup)
        , m_target(m_canvas.createTarget()) {
      dlaa().tracker.setBackBuffer({
       .id     = getSurface(m_target.ptr())->getCommonTexture(),
       .width  = static_cast<uint32t>(kSize),
       .height = static_cast<uint32t>(kSize),
      });
    }

    [[nodiscard]] auto canvas() const noexcept -> const Canvas& { return m_canvas; }

    [[nodiscard]] auto dlaa() const noexcept -> D3D9Dlaa& {
      return *(m_canvas.device()->*memberOf(test::d3d9::Dlaa{}));
    }

    void begin() const {
      m_canvas.reset();
      m_canvas.bind(m_target.ptr());
    }

    /// @param hasPicture Whether the scene is the picture of DLAA
    [[nodiscard]] auto draw(IDirect3DPixelShader9* shader, bool hasPicture) const -> Image {
      m_canvas->SetPixelShader(shader);
      dlaa().hasPicture = hasPicture;
      m_canvas.drawQuad(kEverything, Color::kWhite);
      return m_canvas.read(m_target.ptr());
    }

  private:
    Canvas                 m_canvas;
    Com<IDirect3DSurface9> m_target;
};

void checkConstant(test::Checker& checker, const Screen& screen) {
  const Canvas& canvas = screen.canvas();
  const auto    Fxaa = canvas.createPixelShader(makeThresholdShader("fxaaQualityEdgeThresholdMin"));
  const auto    Other = canvas.createPixelShader(makeThresholdShader("somethingElse"));

  screen.begin();
  canvas->SetPixelShaderConstantF(kThreshold, kGame.data(), 1U);

  checker.check(screen.draw(Fxaa.ptr(), false).isClose(Image(kGameColor), 1), "FXAA stays");
  checker.check(screen.draw(Fxaa.ptr(), true) == Image(Color::kWhite), "a very high threshold");
  checker.check(screen.draw(Fxaa.ptr(), true) == Image(Color::kWhite), "the same again");

  // These two have the same constants
  checker.check(screen.draw(Other.ptr(), true).isClose(Image(kGameColor), 1), "another shader");
  checker.check(screen.draw(Fxaa.ptr(), true) == Image(Color::kWhite), "and back");
  checker.check(screen.draw(Fxaa.ptr(), false).isClose(Image(kGameColor), 1), "without DLAA");

  dakt::ignore = screen.draw(Fxaa.ptr(), true);
  Vector found = {};
  canvas->GetPixelShaderConstantF(kThreshold, found.data(), 1U);
  checker.check(found == kGame, "the application sees its own value");

  checker.check(screen.dlaa().game.endFrame() && screen.dlaa().game.setting().hasFxaa,
                "the setting of the game");
}

auto readFile(const fs::path& path) -> dakt::vector<char> {
  dakt::ifstream file(path, dakt::ios_base::binary);
  return {dakt::istreambuf_iterator<char>(file), dakt::istreambuf_iterator<char>()};
}

/// @brief The last pass of the game with FXAA has to equal the one without, but only with DLAA
void checkGame(test::Checker& checker, const Screen& screen, const fs::path& shaders) {
  /// @brief The same pass without and with FXAA
  struct Pair {
      const char* plain = nullptr;
      const char* fxaa  = nullptr;
  };

  static constexpr auto kPairs = dakt::to_array<Pair>({
   {.plain = "ps_a39e74e66b9556c8.pso", .fxaa = "ps_ece647fc261ce4cb.pso"},
   {.plain = "ps_561770665d95a73f.pso", .fxaa = "ps_f1e71c5e044b1896.pso"},
  });

  // As the game sets them: offsets to the pixels around, the size, and what FXAA 3.11 suggests
  constexpr float kStep        = 1.0F / static_cast<float>(kSize);
  constexpr auto  kConsts      = dakt::to_array<Vector>({
   {        0.0F,        kStep,  0.0F,  0.0F},
   {       kStep,         0.0F,  0.0F,  0.0F},
   {        0.0F,       -kStep,  0.0F,  0.0F},
   {      -kStep,         0.0F,  0.0F,  0.0F},
   {       kStep,       -kStep,  0.0F,  0.0F},
   {      -kStep,        kStep,  0.0F,  0.0F},
   {float{kSize}, float{kSize}, kStep, kStep},
   {       0.75F,         0.0F,  0.0F,  0.0F},
   {      0.166F,         0.0F,  0.0F,  0.0F},
   {     0.0833F,         0.0F,  0.0F,  0.0F},
  });

  constexpr DWORD kScene       = 3U;
  constexpr DWORD kTable       = 8U;

  if (!fs::exists(shaders / kPairs.front().fxaa)) {
    dakt::cout << "  the shaders of the game are not there: the rest is left out\n";
    return;
  }

  const Canvas& canvas  = screen.canvas();
  const auto    Texture = canvas.createTexture(D3DUSAGE_DYNAMIC);
  Image         scene(Color::kBlack);

  // Hard edges that are nearly horizontal, which FXAA works on
  for (LONG y = 0; y < kSize; y++) {
    for (LONG x = 0; x < kSize; x++) {
      constexpr LONG kSlope  = 11;
      constexpr LONG kPeriod = 16;
      scene.at(x, y) = (y + (x / kSlope)) % kPeriod < kPeriod / 2 ? Color::kWhite : Color::kBlue;
    }
  }

  Canvas::write(*Texture.ptr(), scene);

  Com<IDirect3DVolumeTexture9> table;
  canvas->CreateVolumeTexture(
    2U, 2U, 2U, 1U, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &table, nullptr);
  D3DLOCKED_BOX box = {};

  if (table->LockBox(0U, &box, nullptr, 0U) == D3D_OK) {
    // Each corner has its own color
    for (LONG z = 0; z < 2; z++) {
      for (LONG y = 0; y < 2; y++) {
        const D3DCOLOR Row = (z != 0 ? Color::kBlue : 0U) | (y != 0 ? Color::kGreen : 0U);
        const dakt::array<D3DCOLOR, 2U> Colors = {Row, Row | Color::kRed};
        dakt::memcpy(dakt::next(static_cast<dakt::byte*>(box.pBits),
                                (ptrdifft{z} * box.SlicePitch) + (ptrdifft{y} * box.RowPitch)),
                     Colors.data(),
                     sizeof(Colors));
      }
    }

    table->UnlockBox(0U);
  }

  for (const auto& [szPlain, szFxaa] : kPairs) {
    const auto Create = [&](const char* name) -> Com<IDirect3DPixelShader9> {
      const dakt::vector<char>   Code = readFile(shaders / name);
      Com<IDirect3DPixelShader9> shader;
      canvas->CreatePixelShader(static_cast<const DWORD*>(static_cast<const void*>(Code.data())),
                                &shader);
      return shader;
    };

    const auto Plain = Create(szPlain);
    const auto Fxaa  = Create(szFxaa);

    screen.begin();
    canvas->SetTexture(kScene, Texture.ptr());
    canvas->SetTexture(kTable, table.ptr());
    // FXAA moves the place that it reads by a part of a pixel
    for (const DWORD dwSampler : {kScene, kTable}) {
      canvas->SetSamplerState(dwSampler, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
      canvas->SetSamplerState(dwSampler, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    }
    canvas->SetPixelShaderConstantF(0U, kConsts.front().data(), static_cast<UINT>(kConsts.size()));

    const Image Expected = screen.draw(Plain.ptr(), true);
    checker.check(Expected != Image(Color::kBlack), "there is a picture");
    checker.check(screen.draw(Fxaa.ptr(), false) != Expected, "FXAA blurs edges");
    checker.check(screen.draw(Fxaa.ptr(), true) == Expected, "it is removed, in every pixel");
  }
}

void run(test::Checker& checker) {
  test::real::forEachModel(
    checker,
    [&](RealDevice& real) -> void {
      {
        const DeviceSetup Setup(real.device());
        const Screen      Shown(Setup);
        checkConstant(checker, Shown);

        // With descriptor sets, the layer reports a comparison with depth that every shader has for
        // each 2D texture and that is turned off here. draw_real_test.cxx says more about it.
        if (test::real::modelOf(*real.device()) != test::real::Model::kLegacy) {
          checkGame(checker, Shown, fs::path(SWVK_SHADER_CORPUS_DIR) / "shaders");
        }
      }

      real.checkMessages("FXAA");
    },
    {.config = "d3d9.dlaa = True; d3d9.dlaaEvaluate = False"});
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
