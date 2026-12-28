/// @file d3d9_shader_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Creates pipelines from the shaders of the game on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25
///
/// Goes the way of the frontend: analysis, module set, registration, and a request to compile on
/// the first use. The shaders are not part of the repository, so the test is skipped if they are
/// missing. Their folder is swtor_shader_dump, or what SWVK_SHADER_CORPUS says.
///
/// Takes one pass of every material. With a number N as the argument, also every Nth of all pairs
/// of shaders, so 1 stands for all of them, which takes 10 minutes or more.
///
/// Then takes the shaders that the game has in its program, from shaders_trace and
/// manifest_trace.json, if they are there: all pairs that the game draws, and for the shaders that
/// it does not draw, a partner with the same registers. With the argument "trace", only these.

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <d3d9/caps.hxx>
#include <d3d9/fixed_function.hxx>
#include <d3d9/game_passes.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/shader_converter.hxx>
#include <d3d9/spec_data.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/shader.hxx>
#include <util/bit.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fs = dakt::filesystem;

using test::game::findCorpus;
using test::game::Pass;
using test::game::readPasses;
using test::game::selectPasses;
using test::real::RealDevice;
using State = SwvkGraphicsPipelineStateInfo;

/// @brief The shaders of a device, which is as much of the frontend's device as this test needs
class ShaderFactory {

  public:
    ShaderFactory(SwvkDevice& device, fs::path directory)
        : m_device(&device)
        , m_directory(dakt::move(directory)) {
      m_info.irCreateInfo.options = device.getShaderCompileOptions();
      m_info.irCreateInfo.options.flags.set(SwvkShaderCompileFlag::kSemanticIo);
    }

    /// @returns The shader in a file, or nothing if it is not valid
    [[nodiscard]] auto create(const dakt::string& name) -> dakt::optional<D3D9CommonShader> {
      const dakt::vector<uint8t> Data = readFile(name);
      const D3D9ShaderAnalysis   Analysis(dxbc_spv::util::ByteReader(Data), false);

      if (!Analysis) {
        return dakt::nullopt;
      }

      const D3D9ShaderType Type =
        name.starts_with("ps_") ? D3D9ShaderType::kPixelShader : D3D9ShaderType::kVertexShader;
      const auto           Code           = dakt::span(Data).first(Analysis.getLength());

      D3D9ShaderCreateInfo info           = m_info;
      info.irCreateInfo.flatShadingInputs = Analysis.getFlatShadingMask();

      D3D9CommonShader shader             = m_modules.getShaderModule(
        *m_device, computeShaderKey(Type, Code, info.shaderOptions), Analysis, info, Code);

      // As on the first bind
      if (shader.getShader()->needsCompile()) {
        m_device->requestCompileShader(shader.getShader());
      }

      return shader;
    }

  private:
    SwvkDevice*          m_device;
    fs::path             m_directory;
    D3D9ShaderCreateInfo m_info;
    D3D9ShaderModuleSet  m_modules;

    [[nodiscard]] auto   readFile(const dakt::string& name) const -> dakt::vector<uint8t> {
      dakt::ifstream           file(m_directory / name, dakt::ios_base::binary);
      const dakt::vector<char> Data{dakt::istreambuf_iterator<char>(file),
                                    dakt::istreambuf_iterator<char>()};
      dakt::vector<uint8t>     bytes(Data.size());
      dakt::ranges::transform(
        Data, bytes.begin(), [](char value) -> uint8t { return static_cast<uint8t>(value); });
      return bytes;
    }
};

auto makeRasterizer(VkBool32 flatShading) -> SwvkRsInfo {
  return {VK_TRUE,
          VK_POLYGON_MODE_FILL,
          0U,
          VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
          flatShading,
          VK_LINE_RASTERIZATION_MODE_DEFAULT};
}

/// @returns A state with an attribute for each input and a target for each output
auto makeState(uint32t inputs, uint32t outputs) -> State {
  constexpr uint32t  kElementSize = 16U;
  constexpr uint32t  kSampleMask  = 0xFFFFU;
  constexpr VkFormat kColor       = VK_FORMAT_B8G8R8A8_UNORM;

  State              state;
  state.ia      = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE, 0U);
  state.rs      = makeRasterizer(VK_FALSE);
  state.ms      = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, kSampleMask, VK_FALSE);

  uint32t count = 0U;

  for (const uint32t Location : bit::BitMask(inputs)) {
    state.ilAttributes[count] =
      SwvkIlAttribute(Location, 0U, VK_FORMAT_R32G32B32A32_SFLOAT, count * kElementSize);
    count++;
  }

  state.il             = SwvkIlInfo(count, count != 0U ? 1U : 0U);
  state.ilBindings[0U] = SwvkIlBinding(0U, count * kElementSize, VK_VERTEX_INPUT_RATE_VERTEX, 0U);

  dakt::array<VkFormat, kMaxNumRenderTargets> formats = {};

  for (const uint32t Location : bit::BitMask(outputs)) {
    formats.at(Location) = kColor;
  }

  state.rt = SwvkRtInfo(formats, VK_FORMAT_D32_SFLOAT_S8_UINT, 0U);
  state.omSwizzle.fill(SwvkOmAttachmentSwizzle({.r = VK_COMPONENT_SWIZZLE_R,
                                                .g = VK_COMPONENT_SWIZZLE_G,
                                                .b = VK_COMPONENT_SWIZZLE_B,
                                                .a = VK_COMPONENT_SWIZZLE_A}));
  state.omBlend.fill(SwvkOmAttachmentBlend(VK_FALSE,
                                           VK_BLEND_FACTOR_ZERO,
                                           VK_BLEND_FACTOR_ZERO,
                                           VK_BLEND_OP_ADD,
                                           VK_BLEND_FACTOR_ZERO,
                                           VK_BLEND_FACTOR_ZERO,
                                           VK_BLEND_OP_ADD,
                                           VK_COLOR_COMPONENT_R_BIT
                                             | VK_COLOR_COMPONENT_G_BIT
                                             | VK_COLOR_COMPONENT_B_BIT
                                             | VK_COLOR_COMPONENT_A_BIT));
  return state;
}

/// @brief Turns on what the shaders support: flat shading, alpha test, clip planes, and depth
///        comparison for some samplers
auto makeFullState(State state) -> State {
  constexpr uint32t kBoolConstants = 0x5555U;
  constexpr uint32t kDrefSamplers  = 0x00F0U;

  D3D9SpecData      data;
  data.setAlphaCompareOp(VK_COMPARE_OP_GREATER_OR_EQUAL);
  data.setClipPlaneCount(caps::kMaxClipPlanes);
  data.setPsShaderModel(3U);
  data.setVsBoolConstants(kBoolConstants);
  data.setPsBoolConstants(kBoolConstants);
  data.setPsSamplers(0U, 0U, 0U, kDrefSamplers, 0U);

  state.sc.specConstants = dakt::bit_cast<dakt::array<uint32t, kMaxNumSpecConstants>>(data);
  state.rs               = makeRasterizer(VK_TRUE);
  return state;
}

/// @brief Waits until the workers have done everything
/// @returns Whether that happened in time
auto waitForWorkers(const SwvkPipelineManager& manager) -> bool {
  const auto Deadline = dakt::chrono::steady_clock::now() + dakt::chrono::minutes(30);

  while (dakt::chrono::steady_clock::now() < Deadline) {
    const SwvkPipelineWorkerStats Stats = manager.getWorkerStats();

    if (Stats.tasksCompleted == Stats.tasksTotal) {
      return true;
    }

    this_thread::yield();
  }

  return false;
}

/// @brief Creates the libraries and the optimized pipelines of all passes
void checkPasses(test::Checker&         checker,
                 RealDevice&            real,
                 const fs::path&        directory,
                 dakt::span<const Pass> passes) {
  struct Entry {
      SwvkGraphicsPipeline* pipeline = nullptr;
      State                 state;
  };

  const auto                  Start   = dakt::chrono::steady_clock::now();
  SwvkPipelineManager&        manager = real.device()->objects().pipelineManager();
  ShaderFactory               factory(*real.device(), directory);
  const D3D9FfShaderModuleSet FixedFunction(false);
  dakt::vector<Entry>         entries;

  for (const Pass& pass : passes) {
    const auto Ps = factory.create(pass.ps);
    const auto Vs = pass.vs.empty() ? dakt::nullopt : factory.create(pass.vs);

    checker.check(Ps && (Vs || pass.vs.empty()), pass.name());

    if (!Ps || (!Vs && !pass.vs.empty())) {
      continue;
    }

    const Rc<SwvkShader> VertexShader =
      Vs ? Vs->getShader() : FixedFunction.getShader(D3D9ShaderType::kVertexShader);
    SwvkGraphicsPipeline* pPipeline =
      manager.createGraphicsPipeline({.vs = VertexShader, .fs = Ps->getShader()});
    checker.check(pPipeline != nullptr, pass.name());

    if (pPipeline == nullptr) {
      continue;
    }

    const State Default = makeState(VertexShader->metadata().inputs.computeMask(),
                                    Ps->getShader()->metadata().outputs.computeMask());
    entries.push_back({.pipeline = pPipeline, .state = Default});
    entries.push_back({.pipeline = pPipeline, .state = makeFullState(Default)});
  }

  for (const Entry& entry : entries) {
    checker.check(entry.pipeline->getPipelineHandle(entry.state).handle != VK_NULL_HANDLE,
                  "a pipeline is created at once");
    // The workers do the same if the pipeline is linked from libraries
    entry.pipeline->compilePipeline(entry.state);
  }

  checker.check(waitForWorkers(manager), "the workers finish");

  for (const Entry& entry : entries) {
    const SwvkGraphicsPipelineHandle Handle = entry.pipeline->getPipelineHandle(entry.state);
    checker.check(
      Handle.handle != VK_NULL_HANDLE && Handle.type == SwvkGraphicsPipelineType::kFastPipeline,
      "an optimized pipeline is created");
  }

  real.checkMessages("pipelines");

  const auto Time =
    dakt::chrono::duration_cast<dakt::chrono::seconds>(dakt::chrono::steady_clock::now() - Start);
  dakt::cout
    << "  "
    << test::real::modelName(test::real::modelOf(*real.device()))
    << ": "
    << entries.size()
    << " pipelines in "
    << Time.count()
    << " s\n"
    << dakt::flush;
}

void runPasses(test::Checker& checker, usize step) {
  const fs::path           Corpus = findCorpus(SWVK_SHADER_CORPUS_DIR);
  const dakt::vector<Pass> All    = readPasses(Corpus / "manifest.json");
  const dakt::vector<Pass> Passes = selectPasses(All, step);

  checker.check(!Passes.empty(), "there are shaders");
  dakt::cout << Passes.size() << " of " << All.size() << " pairs of shaders\n" << dakt::flush;

  test::real::forEachModel(checker, [&](RealDevice& real) -> void {
    checkPasses(checker, real, Corpus / "shaders", Passes);
  });
}

/// @brief Takes the shaders that are only in the API trace
/// @param isRequired Whether the test counts as skipped without them
void runTracePasses(test::Checker& checker, bool isRequired) {
  const fs::path Corpus   = findCorpus(SWVK_SHADER_CORPUS_DIR);
  const fs::path Manifest = Corpus / "manifest_trace.json";

  if (!fs::exists(Manifest)) {
    if (isRequired) {
      throw test::real::SkipError("the shaders of the API trace are not there");
    }

    dakt::cout << "no shaders from an API trace\n" << dakt::flush;
    return;
  }

  const dakt::vector<Pass> Passes = readPasses(Manifest);
  const auto               Drawn  = dakt::ranges::count_if(
    Passes, [](const Pass& pass) -> bool { return pass.material.starts_with("trace_"); });

  checker.check(!Passes.empty(), "there are shaders in the trace");
  dakt::cout
    << Passes.size()
    << " pairs of shaders of the API trace, "
    << Drawn
    << " of them drawn by the game\n"
    << dakt::flush;

  test::real::forEachModel(checker, [&](RealDevice& real) -> void {
    checkPasses(checker, real, Corpus / "shaders_trace", Passes);
  });
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main(int argc, char** argv) -> int {
  try {
    const dakt::span<char*> Arguments(argv, static_cast<usize>(argc));
    const dakt::string_view Argument = Arguments.size() > 1U ? Arguments[1U] : "";
    const bool              bAll     = Argument != "trace";
    const usize             Step     = bAll && !Argument.empty() ? dakt::stoul(Arguments[1U]) : 0U;

    return dakt::swvk::test::real::runTest(
      [bAll, Step](dakt::swvk::test::Checker& checker) -> void {
        if (bAll) {
          dakt::swvk::runPasses(checker, Step);
        }

        dakt::swvk::runTracePasses(checker, !bAll);
      });
  } catch (...) {
    return EXIT_FAILURE;
  }
}
