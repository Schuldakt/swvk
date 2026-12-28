/// @file shader_ir_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Creates pipelines from translated Direct3D 9 shaders on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25
///
/// With the argument "corpus", takes shaders of the game instead of the ones in the repository.
/// They are not part of it, so that run is skipped if they are missing. Their folder is
/// swtor_shader_dump, or what SWVK_SHADER_CORPUS says.

#include <core/config>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_shader_ir.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <util/bit.hxx>
#include <util/env.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fs = dakt::filesystem;

using test::real::RealDevice;
using test::shader_ir::Bytecode;
using State = SwvkGraphicsPipelineStateInfo;

/// @brief A vertex and a pixel shader that are used together
struct Program {
    dakt::string name;
    Bytecode     vs;
    Bytecode     ps;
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

/// @brief Waits until the workers have done everything
/// @returns Whether that happened in time
auto waitForWorkers(const SwvkPipelineManager& manager) -> bool {
  const auto Deadline = dakt::chrono::steady_clock::now() + dakt::chrono::minutes(4);

  while (dakt::chrono::steady_clock::now() < Deadline) {
    const SwvkPipelineWorkerStats Stats = manager.getWorkerStats();

    if (Stats.tasksCompleted == Stats.tasksTotal) {
      return true;
    }

    this_thread::yield();
  }

  return false;
}

/// @returns Options of the device, as the frontend changes them
auto makeCreateInfo(const SwvkDevice& device) -> SwvkIrShaderCreateInfo {
  SwvkIrShaderCreateInfo info;
  info.options = device.getShaderCompileOptions();
  info.options.flags.set(SwvkShaderCompileFlag::kSemanticIo);
  info.flatShadingInputs = ~0U;
  return info;
}

/// @brief Creates the libraries and the optimized pipelines of all programs
void checkPrograms(test::Checker& checker, RealDevice& real, dakt::span<const Program> programs) {
  struct Entry {
      SwvkGraphicsPipeline* pipeline = nullptr;
      State                 state;
  };

  const SwvkIrShaderCreateInfo Info = makeCreateInfo(*real.device());
  SwvkPipelineManager          manager(real.device().ptr());
  dakt::vector<Entry>          entries;

  for (const Program& program : programs) {
    const Rc<SwvkShader> Vs = test::shader_ir::makeShader(program.vs, program.name + " vs", Info);
    const Rc<SwvkShader> Ps = test::shader_ir::makeShader(program.ps, program.name + " ps", Info);

    // As the frontend does when a shader is created
    manager.registerShader(Vs);
    manager.registerShader(Ps);

    SwvkGraphicsPipeline* pPipeline = manager.createGraphicsPipeline({.vs = Vs, .fs = Ps});
    checker.check(pPipeline != nullptr, program.name);

    if (pPipeline == nullptr) {
      continue;
    }

    State state =
      makeState(Vs->metadata().inputs.computeMask(), Ps->metadata().outputs.computeMask());
    entries.push_back({.pipeline = pPipeline, .state = state});

    // Flat shading changes the code of the pixel shader
    state.rs = makeRasterizer(VK_TRUE);
    entries.push_back({.pipeline = pPipeline, .state = state});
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

  manager.stopWorkerThreads();
  real.checkMessages("pipelines");
}

/// @returns The shaders that the other tests use as well
auto makePrograms() -> dakt::vector<Program> {
  dakt::vector<Program> programs;
  programs.push_back({.name = "model 3",
                      .vs   = test::shader_ir::makeVertexShader(),
                      .ps   = test::shader_ir::makePixelShader()});
  programs.push_back({.name = "model 1",
                      .vs   = test::shader_ir::makeVertexShader(),
                      .ps   = test::shader_ir::makeOldPixelShader()});
  return programs;
}

/// @returns Folder with the shaders of the game
/// @throws SkipError if there is none
auto findCorpus() -> fs::path {
  const dakt::string Variable = env::getEnvVar("SWVK_SHADER_CORPUS");
  fs::path           path     = str::toPath(Variable.empty() ? SWVK_SHADER_CORPUS_DIR : Variable);

  if (!fs::exists(path / "manifest.json")) {
    throw test::real::SkipError("the shaders of the game are not there");
  }

  return path;
}

auto readShader(const fs::path& path) -> Bytecode {
  dakt::ifstream           file(path, dakt::ios_base::binary);
  const dakt::vector<char> Data{dakt::istreambuf_iterator<char>(file),
                                dakt::istreambuf_iterator<char>()};
  dakt::vector<uint8t>     bytes(Data.size());
  dakt::ranges::transform(
    Data, bytes.begin(), [](char value) -> uint8t { return static_cast<uint8t>(value); });
  return Bytecode(dakt::move(bytes));
}

/// @returns The value if a line of the manifest has the key, or an empty string
auto findValue(const dakt::string& line, dakt::string_view key) -> dakt::string {
  const dakt::string Prefix = str::format('"', key, "\": \"");
  const usize        Start  = line.find(Prefix);

  if (Start == dakt::string::npos) {
    return {};
  }

  const usize First = Start + Prefix.size();
  return line.substr(First, line.find('"', First) - First);
}

/// @brief Takes the first complete pass of different materials
///
/// The manifest has one value per line, with the pixel shader of a pass before the vertex shader.
auto readPrograms(const fs::path& corpus) -> dakt::vector<Program> {
  constexpr usize       kMaxPrograms = 48U;

  dakt::vector<Program> programs;

  struct Pass {
      dakt::string material;
      dakt::string vs;
      dakt::string ps;
  };

  dakt::vector<Pass>      passes;
  dakt::set<dakt::string> known;
  Pass                    pass;
  dakt::ifstream          file(corpus / "manifest.json");

  for (dakt::string line; dakt::getline(file, line);) {
    if (dakt::string material = findValue(line, "material"); !material.empty()) {
      pass = {.material = dakt::move(material), .vs = {}, .ps = {}};
    } else if (line.contains("\"technique\"")) {
      pass.ps.clear();
    } else if (dakt::string ps = findValue(line, "ps"); !ps.empty()) {
      pass.ps = dakt::move(ps);
    } else if (dakt::string vs = findValue(line, "vs"); !vs.empty() && !pass.ps.empty()) {
      pass.vs = dakt::move(vs);

      // Neither the material nor the pixel shader may be there already
      if (!known.contains(pass.material) && known.insert(pass.ps).second) {
        known.insert(pass.material);
        passes.push_back(pass);
      }
    }
  }

  // From the whole list, since similar materials are next to each other
  const usize Count = dakt::min(passes.size(), kMaxPrograms);

  for (usize i = 0U; i < Count; i++) {
    const Pass& entry = passes[(i * passes.size()) / Count];
    programs.push_back({.name = entry.material,
                        .vs   = readShader(corpus / "shaders" / entry.vs),
                        .ps   = readShader(corpus / "shaders" / entry.ps)});
  }

  return programs;
}

void runPrograms(test::Checker& checker, dakt::span<const Program> programs) {
  checker.check(!programs.empty(), "there are shaders");
  dakt::cout << programs.size() << " pairs of shaders\n";

  test::real::forEachModel(checker, [&checker, programs](RealDevice& real) -> void {
    checkPrograms(checker, real, programs);
  });
}

void runOwn(test::Checker& checker) {
  runPrograms(checker, makePrograms());
}

void runCorpus(test::Checker& checker) {
  runPrograms(checker, readPrograms(findCorpus()));
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main(int argc, char** argv) -> int {
  try {
    const dakt::span<char*> Arguments(argv, static_cast<usize>(argc));
    const bool bCorpus = Arguments.size() > 1U && dakt::string_view(Arguments[1U]) == "corpus";
    return dakt::swvk::test::real::runTest(bCorpus ? dakt::swvk::runCorpus : dakt::swvk::runOwn);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
