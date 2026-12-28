/// @file game_passes.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds the shaders of the game, and which of them it uses together
/// @version 0.1
/// @date 2026-12-26
///
/// The shaders are not part of the repository. A test that needs them is skipped without them.

#ifndef SWVK_TESTS_D3D9_GAME_PASSES_HXX
#define SWVK_TESTS_D3D9_GAME_PASSES_HXX

#include <core/config>

#include <filesystem>
#include <fstream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <support/real_vulkan.hxx>
#include <util/env.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test::game {

namespace fs = dakt::filesystem;

/// @brief A pass of the game. The files without a vertex shader have an empty name for it.
struct Pass {
    dakt::string       material;
    dakt::string       vs;
    dakt::string       ps;

    [[nodiscard]] auto name() const -> dakt::string {
      return str::format(material, ": ", vs, " ", ps);
    }
};

/// @returns Folder of the dump
/// @param defaultPath The folder if the environment variable SWVK_SHADER_CORPUS is not set
/// @throws SkipError if there is none
inline auto findCorpus(const char* defaultPath) -> fs::path {
  const dakt::string Variable = env::getEnvVar("SWVK_SHADER_CORPUS");
  fs::path           path     = str::toPath(Variable.empty() ? defaultPath : Variable);

  if (!fs::exists(path / "manifest.json")) {
    throw real::SkipError("the shaders of the game are not there");
  }

  return path;
}

/// @returns The value if a line of the manifest has the key, or an empty string
inline auto findValue(const dakt::string& line, dakt::string_view key) -> dakt::string {
  const dakt::string Prefix = str::format('"', key, "\": \"");
  const usize        Start  = line.find(Prefix);

  if (Start == dakt::string::npos) {
    return {};
  }

  const usize First = Start + Prefix.size();
  return line.substr(First, line.find('"', First) - First);
}

/// @returns The different passes of the manifest, which has one value per line
inline auto readPasses(const fs::path& manifest) -> dakt::vector<Pass> {
  dakt::vector<Pass>                                result;
  dakt::set<dakt::pair<dakt::string, dakt::string>> known;
  dakt::string                                      material;
  Pass                                              pass;

  const auto                                        Finish = [&]() -> void {
    if (!pass.ps.empty() && known.emplace(pass.vs, pass.ps).second) {
      pass.material = material;
      result.push_back(pass);
    }

    pass = {};
  };

  dakt::ifstream file(manifest);

  for (dakt::string line; dakt::getline(file, line);) {
    if (dakt::string name = findValue(line, "material"); !name.empty()) {
      Finish();
      material = dakt::move(name);
    } else if (line.contains("\"technique\"")) {
      Finish();
    }

    if (dakt::string ps = findValue(line, "ps"); !ps.empty()) {
      pass.ps = dakt::move(ps);
    }

    if (dakt::string vs = findValue(line, "vs"); !vs.empty()) {
      pass.vs = dakt::move(vs);
    }
  }

  Finish();
  return result;
}

/// @returns The first pass of every material, all passes without a vertex shader, and every pass
///          whose number is a multiple of @p step, unless that is 0
inline auto selectPasses(dakt::span<const Pass> passes, usize step) -> dakt::vector<Pass> {
  dakt::set<dakt::string> materials;
  dakt::vector<Pass>      result;

  for (usize i = 0U; i < passes.size(); i++) {
    if (materials.insert(passes[i].material).second
        || passes[i].vs.empty()
        || (step != 0U && i % step == 0U)) {
      result.push_back(passes[i]);
    }
  }

  return result;
}

} // namespace test::game

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_D3D9_GAME_PASSES_HXX
