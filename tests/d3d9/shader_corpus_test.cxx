/// @file shader_corpus_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Validates and analyzes the shaders of the game, if they are on this machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/shader_validator.hxx>
#include <d3d9/util.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <util/env.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace sm3          = dxbc_spv::sm3;

/// Exit code that CTest counts as skipped
constexpr int kSkipped = 77;

/// @returns Folder with the shaders. They are game data, which is not part of the repository.
auto getCorpusPath() -> dakt::filesystem::path {
  const dakt::string Path = env::getEnvVar("SWVK_SHADER_CORPUS");
  return Path.empty() ? dakt::filesystem::path(SWVK_TESTS_SHADER_CORPUS)
                      : dakt::filesystem::path(Path);
}

auto readFile(const dakt::filesystem::path& path) -> dakt::vector<char> {
  dakt::ifstream stream(path, dakt::ios::binary);
  return {dakt::istreambuf_iterator<char>(stream), dakt::istreambuf_iterator<char>()};
}

/// @returns Reader for a shader, which must outlive the reader
auto makeReader(const dakt::vector<char>& code) -> dxbc_spv::util::ByteReader {
  const void* pData = code.data();
  return dxbc_spv::util::ByteReader({static_cast<const uint8t*>(pData), code.size()});
}

/// @returns Whether the validator accepts every instruction of a shader
auto isAccepted(const dakt::vector<char>& code) -> bool {
  const Com<D3D9ShaderValidator> Validator = makeCom<D3D9ShaderValidator>();
  dxbc_spv::util::ByteReader     reader    = makeReader(code);
  const sm3::ShaderInfo          Info(reader);

  dakt::vector<DWORD>            tokens(code.size() / sizeof(DWORD));
  dakt::ranges::copy(dakt::as_bytes(dakt::span(code)).first(tokens.size() * sizeof(DWORD)),
                     dakt::as_writable_bytes(dakt::span(tokens)).begin());

  const auto Add = [&Validator, &tokens](usize begin, usize end) -> bool {
    const auto Part =
      dakt::span(tokens).subspan(begin / sizeof(DWORD), (end - begin) / sizeof(DWORD));
    return Validator->instruction(nullptr, 0U, Part.data(), static_cast<DWORD>(Part.size()))
           == D3D_OK;
  };

  if (Validator->begin(nullptr, nullptr, 0U) != D3D_OK || !Add(0U, reader.getOffset())) {
    return false;
  }

  while (reader.getRemaining() != 0U) {
    const usize            Begin = reader.getOffset();
    const sm3::Instruction Op(reader, Info);

    if (!Op || !Add(Begin, reader.getOffset())) {
      return false;
    }
  }

  return Validator->end() == D3D_OK;
}

void checkShader(test::Checker& checker, const dakt::filesystem::path& path) {
  const dakt::vector<char> Code = readFile(path);
  const dakt::string       Name = path.filename().string();
  const D3D9ShaderAnalysis Analysis(makeReader(Code), false);

  checker.check(isAccepted(Code), "validator: " + Name);
  checker.check(Analysis && Analysis.getLength() == Code.size(), "length: " + Name);

  const bool bPixel = Analysis.getShaderInfo().getType() == sm3::ShaderType::kPixel;
  checker.check(bPixel == Name.starts_with("ps_"), "shader type: " + Name);

  if (!Analysis) {
    return;
  }

  const D3D9ShaderConstantsInfo& constants = Analysis.getConstantsInfo();
  checker.check((!bPixel || constants.floatCount <= caps::kMaxSm3FloatConstantsPs)
                  && constants.intCount
                  <= caps::kMaxOtherConstants
                  && constants.boolCount
                  <= caps::kMaxOtherConstants,
                "constant registers: " + Name);

  // Known for the vertex shaders of two debug materials. The device rejects them unless it can use
  // software vertex processing.
  if (!bPixel && constants.floatCount > caps::kMaxFloatConstantsVs) {
    dakt::cout << Name << " has " << constants.floatCount << " float constants\n";
  }

  const uint32t PixelSamplers = (1U << caps::kMaxTexturesPs) - 1U;
  checker.check(bPixel ? (Analysis.getSamplerMask() & ~PixelSamplers) == 0U
                       : (Analysis.getSamplerMask() & ((1U << kFirstVsSamplerSlot) - 1U)) == 0U,
                "samplers of the stage: " + Name);
  checker.check(
    bPixel ? Analysis.getRenderTargetMask() != 0U && Analysis.getInputSignature().size() == 0U
           : Analysis.getRenderTargetMask() == 0U && Analysis.getInputSignature().size() != 0U,
    "outputs of pixel shaders, inputs of vertex shaders: " + Name);
}

/// @returns Number of shaders in a folder, which are all checked
auto checkFolder(test::Checker& checker, const dakt::filesystem::path& folder) -> uint32t {
  uint32t count = 0U;

  for (const auto& entry : dakt::filesystem::directory_iterator(folder)) {
    const auto Extension = entry.path().extension();

    if (Extension == ".vso" || Extension == ".pso") {
      checkShader(checker, entry.path());
      count += 1U;
    }
  }

  checker.check(count != 0U, "the folder has shaders");
  return count;
}

auto run() -> int {
  test::Checker                checker;

  const dakt::filesystem::path Path = getCorpusPath();
  dakt::error_code             error;

  if (!dakt::filesystem::is_directory(Path, error)) {
    dakt::cout << "Skipped: there are no shaders in " << Path.string() << '\n';
    return kSkipped;
  }

  dakt::cout << checkFolder(checker, Path) << " shaders\n";

  // Next to them are the ones that the game has in its program, which come from an API trace
  const dakt::filesystem::path TracePath = Path.parent_path() / "shaders_trace";

  if (dakt::filesystem::is_directory(TracePath, error)) {
    dakt::cout << checkFolder(checker, TracePath) << " shaders of the API trace\n";
  }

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
