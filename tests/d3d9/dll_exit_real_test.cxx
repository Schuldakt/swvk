/// @file dll_exit_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Processes that have used the built d3d9.dll must be able to unload it and to end
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

#include <com/include.hxx>
#include <d3d9/include.hxx>
#include <d3d9/present_scene.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/hidden_window.hxx>
#include <support/real_vulkan.hxx>
#include <support/run_again.hxx>
#include <util/env.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

/// Tells this program to use the DLL, and how to end:
/// - "unload" releases everything and unloads the DLL, twice
/// - "release" releases everything, as the game does
/// - "leave" just ends, with a device that still exists
constexpr const char* kEnding = "SWVK_TEST_ENDING";

/// Long enough for threads of the driver that would run into something that is gone
constexpr DWORD kDriverTimeMs = 200U;

/// @brief Creates an interface and a device, and ends as asked
/// @returns Whether everything worked
auto useDll(HMODULE library, dakt::string_view ending) -> bool {
  using Create           = IDirect3D9*(WINAPI*)(UINT);
  auto*       pfnCreate  = util::procAddress<Create>(library, "Direct3DCreate9");
  IDirect3D9* pInterface = pfnCreate != nullptr ? pfnCreate(D3D_SDK_VERSION) : nullptr;

  if (pInterface == nullptr) {
    return false;
  }

  const test::HiddenWindow Window(test::present9::kGameExtent);
  D3DPRESENT_PARAMETERS    parameters = test::present9::gameParameters(Window.handle());
  IDirect3DDevice9*        pDevice    = nullptr;

  if (pInterface->CreateDevice(0U,
                               D3DDEVTYPE_HAL,
                               Window.handle(),
                               D3DCREATE_HARDWARE_VERTEXPROCESSING,
                               &parameters,
                               &pDevice)
      != D3D_OK) {
    return false;
  }

  const bool bPresented = pDevice->Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK;

  if (ending == "leave") {
    dakt::cout << "leaving\n";
    ::ExitProcess(bPresented ? EXIT_SUCCESS : EXIT_FAILURE);
  }

  return bPresented && pDevice->Release() == 0U && pInterface->Release() == 0U;
}

auto runChild(dakt::string_view ending) -> int {
  test::Checker checker;
  const int     iRounds = ending == "unload" ? 2 : 1;

  for (int i = 0; i < iRounds; i++) {
    const HMODULE Library = util::loadLibrary(SWVK_TESTS_D3D9_DLL);
    checker.check(useDll(Library, ending), "the DLL works, and nothing is left");

    if (ending == "unload") {
      util::freeLibrary(Library);
      checker.check(::GetModuleHandleA(SWVK_TESTS_D3D9_DLL) == nullptr, "the DLL is unloaded");
      ::Sleep(kDriverTimeMs);
    }
  }

  return checker.exitCode();
}

/// @brief Ends the process in every way
/// @param config Value of @c SWVK_CONFIG
/// @param expected What the log has to contain
void checkEndings(test::Checker& checker, const char* config, dakt::string_view expected) {
  ::SetEnvironmentVariableA("SWVK_CONFIG", config);

  const dakt::filesystem::path Log =
    dakt::filesystem::path(SWVK_TESTS_LOG_DIR) / "real_d3d9_dll_exit_test_d3d9.log";

  for (const char* szEnding : {"unload", "release", "leave"}) {
    test::Checker::phase(szEnding);
    dakt::filesystem::remove(Log);

    // Not with a device that still exists: version 1.4.350 of the layer then often ends the process
    // itself. Its static destructors destroy what it knows about the device, and throw.
    const bool bValidated = dakt::string_view(szEnding) != "leave";
    ::SetEnvironmentVariableA("SWVK_DEBUG", bValidated ? "validation" : "");

    const test::Outcome Result = test::runAgain(kEnding, szEnding);
    checker.check(Result.ended, "the process does not hang");
    checker.check(Result.exitCode == EXIT_SUCCESS, "the process ends without an error");

    if (Result.exitCode != EXIT_SUCCESS) {
      dakt::cerr << Result.output;
    }

    // The backend writes the messages of the validation layer to the log
    dakt::ifstream stream(Log);
    bool           found = expected.empty();
    checker.check(stream.is_open(), "there is a log");

    for (dakt::string line; dakt::getline(stream, line);) {
      found = found || line.contains(expected);

      if (line.starts_with("error:")) {
        test::real::totals().messages += 1U;
        checker.check(false, line);
      }
    }

    checker.check(found, "the log says that it was used");
  }
}

void run(test::Checker& checker) {
  ::SetEnvironmentVariableA("VK_LOADER_LAYERS_DISABLE", "~implicit~");
  test::real::detail::requireDriver(makeRc<vk::LibraryFn>());

  ::SetEnvironmentVariableA("SWVK_LOG_PATH", SWVK_TESTS_LOG_DIR);
  ::SetEnvironmentVariableA("SWVK_LOG_LEVEL", "info");
  ::SetEnvironmentVariableA("SWVK_SHADER_CACHE", "0");

  checkEndings(checker, "", "");

  constexpr dakt::string_view kLibraryDirectory = SWVK_TESTS_NGX_DLL_DIR;

  // Each start of NVIDIA's runtime also starts their updater
  if (env::getEnvVar("SWVK_TEST_NGX") == "1" && !kLibraryDirectory.empty()) {
    test::Checker::phase("with DLAA");
    checkEndings(checker,
                 dakt::format("d3d9.dlaa = True;swvk.ngxPath = \"{}\"", kLibraryDirectory).c_str(),
                 "DLAA: On, ");
  }
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    const dakt::string Ending = dakt::swvk::env::getEnvVar(dakt::swvk::kEnding);
    return Ending.empty() ? dakt::swvk::test::real::runTest(dakt::swvk::run)
                          : dakt::swvk::runChild(Ending);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
