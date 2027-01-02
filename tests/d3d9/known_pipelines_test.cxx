/// @file known_pipelines_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the list of pipelines that is built into the DLL
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <ios>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <d3d9/known_pipelines.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/pipeline_database.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

auto readFile(const char* path) -> dakt::string {
  dakt::ifstream file(path, dakt::ios_base::binary);
  return {dakt::istreambuf_iterator<char>(file), dakt::istreambuf_iterator<char>()};
}

/// @returns Whether a name is that of a fixed-function shader or a hash, so nothing of the game
auto isShaderName(dakt::string_view name, dakt::string_view prefix, dakt::string_view fixed)
  -> bool {
  constexpr usize kHashDigits = 32U;

  return name
         == fixed
         || (name.starts_with(prefix)
             && name.size()
             == prefix.size()
             + kHashDigits
             && name.find_first_not_of("0123456789abcdef", prefix.size())
             == dakt::string_view::npos);
}

void checkList(test::Checker& checker, dakt::string_view text) {
  const auto Pipelines = SwvkPipelineDatabase::parseText(text);
  checker.check(!Pipelines.empty() && Pipelines.size() <= SwvkPipelineDatabase::kDefaultCapacity,
                "the list can be read, and fits into the database");

  dakt::unordered_set<SwvkKnownPipeline, SwvkHash, SwvkEq> unique;

  for (const SwvkKnownPipeline& pipeline : Pipelines) {
    checker.check(unique.insert(pipeline).second, "every pipeline is there once");
    checker.check(isShaderName(pipeline.vs, "vs.", "FF VS"), "name of a vertex shader");
    checker.check(pipeline.fs.empty() || isShaderName(pipeline.fs, "fs.", "FF FS"),
                  "name of a pixel shader");
  }
}

/// @brief Takes everything that is compiled if the game creates all shaders
auto takeAll(SwvkPipelineDatabase& database, const dakt::vector<SwvkKnownPipeline>& pipelines)
  -> dakt::vector<SwvkKnownPipeline> {
  for (const SwvkKnownPipeline& pipeline : pipelines) {
    static_cast<void>(database.addShader(pipeline.vs));

    if (!pipeline.fs.empty()) {
      static_cast<void>(database.addShader(pipeline.fs));
    }
  }

  dakt::vector<SwvkKnownPipeline> result;

  while (auto next = database.takeNext()) {
    result.push_back(dakt::move(*next));
  }

  return result;
}

/// @brief What becomes of the list if multisampled targets really have one sample
void checkSingleSampled(test::Checker& checker, dakt::string_view text) {
  // These numbers change with the list
  constexpr ptrdifft kMultisampled = 323;
  constexpr usize    kAll          = 580U;
  constexpr usize    kDistinct     = 475U;

  const auto         Pipelines     = SwvkPipelineDatabase::parseText(text);
  const auto         IsSingle      = [](const SwvkKnownPipeline& pipeline) -> bool {
    return pipeline.state.ms.sampleCount() <= VK_SAMPLE_COUNT_1_BIT;
  };
  const auto IsEqual = [](const SwvkKnownPipeline& a, const SwvkKnownPipeline& b) -> bool {
    return a.eq(b);
  };

  checker.check(Pipelines.size()
                  == kAll
                  && dakt::ranges::count_if(Pipelines, dakt::not_fn(IsSingle))
                  == kMultisampled,
                "the list");

  SwvkPipelineDatabase usual{dakt::string()};
  usual.addSeed(Pipelines);
  checker.check(dakt::ranges::equal(takeAll(usual, Pipelines), Pipelines, IsEqual),
                "otherwise it is compiled as it is, in its order");

  SwvkPipelineDatabase single{dakt::string()};
  static_cast<void>(single.setSingleSampled(true));
  single.addSeed(Pipelines);
  const auto                                               Taken = takeAll(single, Pipelines);
  dakt::unordered_set<SwvkKnownPipeline, SwvkHash, SwvkEq> unique(Taken.begin(), Taken.end());

  checker.check(Taken.size() == kDistinct && unique.size() == kDistinct, "each one once");
  checker.check(dakt::ranges::all_of(Taken, IsSingle), "all with one sample");
  checker.check(dakt::ranges::all_of(Pipelines,
                                     [&](const SwvkKnownPipeline& pipeline) -> bool {
                                       return !IsSingle(pipeline) || unique.contains(pipeline);
                                     }),
                "those that had one sample are still there");
}

/// The DLL contains the same list as the source folder
void checkDll(test::Checker& checker, dakt::string_view text) {
  constexpr DWORD kFlags = LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE;
  HMODULE         Module = ::LoadLibraryExA(SWVK_D3D9_DLL, nullptr, kFlags);
  checker.check(Module != nullptr, "the DLL is there");

  if (Module == nullptr) {
    return;
  }

  HRSRC Resource = ::FindResourceA(Module, "KNOWN_PIPELINES", "#10");
  checker.check(Resource != nullptr, "it has the resource");

  if (Resource != nullptr) {
    const void* pData = ::LockResource(::LoadResource(Module, Resource));
    checker.check(
      dakt::string_view(static_cast<const char*>(pData), ::SizeofResource(Module, Resource))
        == text,
      "with the list");
  }

  ::FreeLibrary(Module);
}

auto run() -> int {
  test::Checker      checker;
  const dakt::string Text = readFile(SWVK_KNOWN_PIPELINES);

  checkList(checker, Text);
  checkSingleSampled(checker, Text);
  checkDll(checker, Text);
  checker.check(getKnownPipelines().empty(), "other programs have no list");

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
