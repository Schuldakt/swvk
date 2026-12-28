/// @file draw_game_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws with the shaders of the game through the Direct3D 9 device, on the driver of the
///        machine
/// @version 0.1
/// @date 2026-12-26
///
/// Takes one pass of every material, and all pairs that the game draws its interface with. Each one
/// draws twice: with a texture in every slot that the shaders declare, and without any. What comes
/// out is not known, but it has to be the same with every way to bind descriptors.
///
/// The shaders are not part of the repository, so the test is skipped without them.

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <ostream>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/game_passes.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader_analysis.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/stats.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fs  = dakt::filesystem;
namespace sm3 = dxbc_spv::sm3;

using test::DeviceSetup;
using test::draw::Canvas;
using test::draw::Color;
using test::draw::Image;
using test::draw::kEverything;
using test::draw::kSize;
using test::game::Pass;
using test::real::RealDevice;

using Vector = dakt::array<float, 4>;
using Code   = dakt::vector<uint8t>;
using Slot   = dakt::pair<uint32t, sm3::TextureType>;

/// @brief A pass with the code of its shaders
struct Shaders {
    Pass pass;
    /// Empty for transformed vertices
    Code vs;
    Code ps;
};

auto readFile(const fs::path& path) -> Code {
  dakt::ifstream           file(path, dakt::ios_base::binary);
  const dakt::vector<char> Data{dakt::istreambuf_iterator<char>(file),
                                dakt::istreambuf_iterator<char>()};
  Code                     bytes(Data.size());
  dakt::ranges::transform(
    Data, bytes.begin(), [](char value) -> uint8t { return static_cast<uint8t>(value); });
  return bytes;
}

auto functionOf(const Code& code) -> const DWORD* {
  return static_cast<const DWORD*>(static_cast<const void*>(code.data()));
}

/// @returns The samplers that a shader declares
auto findSamplers(const Code& code) -> dakt::vector<Slot> {
  dakt::vector<Slot> result;
  sm3::Parser        parser{dxbc_spv::util::ByteReader(code)};

  while (parser) {
    const sm3::Instruction Op = parser.parseInstruction();

    if (!Op) {
      break;
    }

    if (Op.getOpCode()
        == sm3::OpCode::kDcl
        && Op.getDst().getRegisterType()
        == sm3::RegisterType::kSampler) {
      result.emplace_back(Op.getDst().getIndex(), Op.getDcl().getTextureType());
    }
  }

  return result;
}

/// @brief Everything that the draws of all passes share
class Scene {

  public:
    explicit Scene(const DeviceSetup& setup)
        : m_canvas(setup)
        , m_target(m_canvas.createTarget())
        , m_second(m_canvas.createTarget())
        , m_flat(m_canvas.createTexture(D3DUSAGE_DYNAMIC)) {
      Image image(Color::kBlack);

      for (LONG y = 0; y < kSize; y++) {
        for (LONG x = 0; x < kSize; x++) {
          constexpr uint32t kStepX = 0x01'0003U;
          constexpr uint32t kStepY = 0x0300U;
          image.at(x, y) =
            Color::kBlack | (static_cast<uint32t>(x) * kStepX) | (static_cast<uint32t>(y) * kStepY);
        }
      }

      Canvas::write(*m_flat.ptr(), image);
      m_canvas->CreateCubeTexture(1U, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &m_cube, nullptr);
      m_canvas->CreateVolumeTexture(
        1U, 1U, 1U, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &m_volume, nullptr);
    }

    /// @brief Draws a pass
    /// @param useTextures Whether to bind a texture for each sampler
    /// @returns The pixels of the target
    [[nodiscard]] auto draw(test::Checker& checker, const Shaders& shaders, bool useTextures) const
      -> Image {
      m_canvas.reset();
      m_canvas.bind(m_target.ptr());
      m_canvas->SetRenderTarget(1U, m_second.ptr());

      Com<IDirect3DPixelShader9>  ps;
      Com<IDirect3DVertexShader9> vs;
      checker.check(m_canvas->CreatePixelShader(functionOf(shaders.ps), &ps) == D3D_OK,
                    shaders.pass.name());
      m_canvas->SetPixelShader(ps.ptr());

      if (useTextures) {
        for (const auto& [Sampler, Type] : findSamplers(shaders.ps)) {
          m_canvas->SetTexture(Sampler, textureOf(Type));
        }
      }

      setConstants();

      if (shaders.vs.empty()) {
        checker.check(m_canvas.tryDrawQuad(kEverything, Color::kWhite) == D3D_OK,
                      "without a shader");
        return m_canvas.read(m_target.ptr());
      }

      checker.check(m_canvas->CreateVertexShader(functionOf(shaders.vs), &vs) == D3D_OK,
                    shaders.pass.name());
      m_canvas->SetVertexShader(vs.ptr());
      checker.check(drawVertices(shaders.vs) == D3D_OK, "with a shader");
      return m_canvas.read(m_target.ptr());
    }

  private:
    Canvas                 m_canvas;
    Com<IDirect3DSurface9> m_target;
    /// For the 355 shaders that write a second color. The game never binds one, which Vulkan
    /// allows, but the validation layer warns about it.
    Com<IDirect3DSurface9>       m_second;
    Com<IDirect3DTexture9>       m_flat;
    Com<IDirect3DCubeTexture9>   m_cube;
    Com<IDirect3DVolumeTexture9> m_volume;

    [[nodiscard]] auto           textureOf(sm3::TextureType type) const -> IDirect3DBaseTexture9* {
      switch (type) {
        case sm3::TextureType::kTextureCube: return m_cube.ptr();
        case sm3::TextureType::kTexture3D  : return m_volume.ptr();
        default                            : return m_flat.ptr();
      }
    }

    /// @brief Fills all constants with the rows of identity matrices, so that vertices stay where
    ///        they are if a shader transforms them
    void setConstants() const {
      dakt::array<Vector, caps::kMaxFloatConstantsVs> constants = {};

      for (usize i = 0U; i < constants.size(); i++) {
        constants[i][i % 4U] = 1.0F;
      }

      constexpr dakt::array<BOOL, caps::kMaxOtherConstants> kBools = {TRUE, FALSE, TRUE, TRUE};

      m_canvas->SetVertexShaderConstantF(0U, constants.front().data(), caps::kMaxFloatConstantsVs);
      m_canvas->SetPixelShaderConstantF(
        0U, constants.front().data(), caps::kMaxSm3FloatConstantsPs);
      m_canvas->SetVertexShaderConstantB(0U, kBools.data(), caps::kMaxOtherConstants);
      m_canvas->SetPixelShaderConstantB(0U, kBools.data(), caps::kMaxOtherConstants);
    }

    /// @brief Draws a rectangle with a value for each input of a vertex shader
    [[nodiscard]] auto drawVertices(const Code& code) const -> HRESULT {
      constexpr float                 kInside = 0.75F;
      constexpr float                 kDepth  = 0.5F;
      const D3D9ShaderAnalysis        Analysis(dxbc_spv::util::ByteReader(code), false);
      const D3D9InputSignature&       inputs = Analysis.getInputSignature();

      dakt::vector<D3DVERTEXELEMENT9> elements;
      dakt::vector<Vector>            vertices;

      for (uint32t i = 0U; i < inputs.size(); i++) {
        const sm3::Semantic Input = inputs.get(i);
        elements.push_back({.Stream     = 0U,
                            .Offset     = static_cast<WORD>(i * sizeof(Vector)),
                            .Type       = D3DDECLTYPE_FLOAT4,
                            .Method     = D3DDECLMETHOD_DEFAULT,
                            .Usage      = static_cast<BYTE>(Input.usage),
                            .UsageIndex = static_cast<BYTE>(Input.index)});
      }

      for (uint32t corner = 0U; corner < 4U; corner++) {
        const float fX = (corner & 1U) != 0U ? kInside : -kInside;
        const float fY = (corner & 2U) != 0U ? -kInside : kInside;

        for (uint32t i = 0U; i < inputs.size(); i++) {
          const bool bPosition = inputs.get(i).usage == sm3::SemanticUsage::kPosition;
          vertices.push_back(bPosition ? Vector{fX, fY, kDepth, 1.0F} : Vector{fX, fY, 1.0F, 1.0F});
        }
      }

      elements.push_back(D3DDECL_END());
      const auto Declaration = m_canvas.createDeclaration(elements);
      m_canvas->SetVertexDeclaration(Declaration.ptr());
      m_canvas->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
      return m_canvas->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,
                                       2U,
                                       vertices.data(),
                                       static_cast<UINT>(inputs.size() * sizeof(Vector)));
    }
};

/// @brief Draws all passes
/// @param [in,out] images What the first device has drawn. Filled in by it.
void checkPasses(test::Checker&            checker,
                 RealDevice&               real,
                 dakt::span<const Shaders> passes,
                 dakt::vector<Image>&      images) {
  constexpr int     kRounded = 1;
  const DeviceSetup Setup(real.device());
  const Scene       Drawing(Setup);
  const bool        bFirst  = images.empty();
  usize             visible = 0U;
  usize             index   = 0U;

  const uint64t Before = real.device()->getStatCounters().getCtr(SwvkStatCounter::kCmdDrawCalls);

  for (const Shaders& pass : passes) {
    for (const bool bTextures : {true, false}) {
      const Image Result  = Drawing.draw(checker, pass, bTextures);
      visible            += Result == Image(Color::kBlack) ? 0U : 1U;

      if (bFirst) {
        images.push_back(Result);
      } else {
        checker.check(Result.isClose(images[index], kRounded), pass.pass.name());
      }

      index++;
    }
  }

  const uint64t Draws =
    real.device()->getStatCounters().getCtr(SwvkStatCounter::kCmdDrawCalls) - Before;
  checker.check(Draws >= index, "no draw is dropped");
  // Many shaders discard everything with constants like these
  checker.check(visible > index / 4U, "the shaders draw something");
  real.checkMessages("draws");

  dakt::cout
    << "  "
    << test::real::modelName(test::real::modelOf(*real.device()))
    << ": "
    << index
    << " draws, "
    << visible
    << " of them visible\n"
    << dakt::flush;
}

/// @returns The passes of a manifest that can be drawn
auto loadPasses(const fs::path& manifest, const fs::path& directory, bool drawnOnly)
  -> dakt::vector<Shaders> {
  dakt::vector<Shaders>    result;

  const dakt::vector<Pass> All = test::game::readPasses(manifest);

  for (const Pass& pass : drawnOnly ? All : test::game::selectPasses(All, 0U)) {
    // The debug materials need more constants than there are, so their shaders are not created
    const bool bCreated =
      pass.vs != "vs_7fc25dd931ce219e.vso" && pass.vs != "vs_904a1c001e83ff98.vso";

    if (bCreated && (!drawnOnly || pass.material.starts_with("trace_"))) {
      result.push_back({.pass = pass,
                        .vs   = pass.vs.empty() ? Code() : readFile(directory / pass.vs),
                        .ps   = readFile(directory / pass.ps)});
    }
  }

  return result;
}

void run(test::Checker& checker) {
  const fs::path        Corpus = test::game::findCorpus(SWVK_SHADER_CORPUS_DIR);
  dakt::vector<Shaders> passes = loadPasses(Corpus / "manifest.json", Corpus / "shaders", false);

  if (fs::exists(Corpus / "manifest_trace.json")) {
    dakt::ranges::move(loadPasses(Corpus / "manifest_trace.json", Corpus / "shaders_trace", true),
                       dakt::back_inserter(passes));
  }

  checker.check(!passes.empty(), "there are shaders");
  dakt::cout << passes.size() << " pairs of shaders\n" << dakt::flush;
  dakt::vector<Image> images;

  for (const auto Model :
       {test::real::Model::kHeap, test::real::Model::kBuffer, test::real::Model::kLegacy}) {
    // With descriptor sets the layer reports the comparison with depth that every shader has for
    // each 2D texture and that is turned off here. draw_real_test.cxx says more about it.
    RealDevice real(checker, {.model = Model, .validate = Model != test::real::Model::kLegacy});

    if (test::real::modelOf(*real.device()) == Model) {
      checkPasses(checker, real, passes, images);
    }

    real.finish();
  }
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
