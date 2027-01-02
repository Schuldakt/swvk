/// @file timed_device_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the device that measures its calls, and what a session leaves in the file
/// @version 0.1
/// @date 2026-12-29

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <string_view>
#include <tuple>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/include.hxx>
#include <d3d9/swapchain_setup.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/frame_diagnostics.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::present9::World;

auto readFile(const dakt::filesystem::path& path) -> dakt::string {
  dakt::ifstream file(path, dakt::ios::binary);
  return {dakt::istreambuf_iterator<char>(file), {}};
}

/// @brief Without the variable, the application gets the device itself
void checkOff(test::Checker& checker) {
  World world;
  checker.check(world.create() == D3D_OK, "a device");
  checker.check(world->getSwvkDevice()->diagnostics() == nullptr, "nobody has asked");
  checker.check(world->getInterface() == static_cast<IDirect3DDevice9Ex*>(world.device()),
                "nothing in front of the device");
}

/// @brief Everything that hands out the device hands out the one that measures
void checkIdentity(test::Checker& checker, const World& world) {
  IDirect3DDevice9Ex* pTimed = world->getInterface();
  checker.check(pTimed != static_cast<IDirect3DDevice9Ex*>(world.device()), "another object");

  Com<IUnknown>           unknown;
  Com<IUnknown>           ofDevice;
  Com<IDirect3DDevice9>   device;
  Com<IDirect3DDevice9>   ofChild;
  Com<IDirect3DDevice9Ex> extended;
  checker.check(
    pTimed->QueryInterface(__uuidof(IUnknown), static_cast<void**>(static_cast<void*>(&unknown)))
      == S_OK
      && world->QueryInterface(__uuidof(IUnknown),
                               static_cast<void**>(static_cast<void*>(&ofDevice)))
      == S_OK
      && unknown
      == ofDevice,
    "one identity");
  checker.check(pTimed->QueryInterface(__uuidof(IDirect3DDevice9),
                                       static_cast<void**>(static_cast<void*>(&device)))
                  == S_OK
                  && device
                  == static_cast<IDirect3DDevice9*>(pTimed),
                "the interface");
  checker.check(pTimed->QueryInterface(__uuidof(IDirect3DDevice9Ex),
                                       static_cast<void**>(static_cast<void*>(&extended)))
                  == E_NOINTERFACE,
                "not extended");
  checker.check(world.swapChain()->GetDevice(&ofChild) == D3D_OK && ofChild == device,
                "the device of a child");

  const ULONG ulReferences = world->AddRef();
  checker.check(pTimed->AddRef() == ulReferences + 1U && world->Release() == ulReferences,
                "one count of references");
  dakt::ignore = pTimed->Release();
}

/// @brief Calls some methods
///
/// The locks are of system memory: the driver for swap chains has no functions for uploads.
void playFrame(test::Checker& checker, IDirect3DDevice9Ex& device) {
  constexpr UINT              kSize = 64U;
  constexpr UINT              kHalf = 32U;

  Com<IDirect3DTexture9>      texture;
  Com<IDirect3DVertexBuffer9> buffer;
  Com<IDirect3DSurface9>      target;
  void*                       pData = nullptr;
  D3DLOCKED_RECT              rect  = {};

  checker.check(device.CreateTexture(
                  kSize, kHalf, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &texture, nullptr)
                  == D3D_OK,
                "a texture");
  checker.check(device.CreateVertexBuffer(kSize, 0U, 0U, D3DPOOL_SYSTEMMEM, &buffer, nullptr)
                  == D3D_OK,
                "a buffer");
  checker.check(device.CreateRenderTarget(
                  kSize, kSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0U, FALSE, &target, nullptr)
                  == D3D_OK,
                "a render target");
  checker.check(
    texture->LockRect(0U, &rect, nullptr, 0U) == D3D_OK && texture->UnlockRect(0U) == D3D_OK,
    "a lock of a texture");
  checker.check(buffer->Lock(0U, 0U, &pData, 0U) == D3D_OK && buffer->Unlock() == D3D_OK,
                "a lock of a buffer");
  checker.check(device.SetRenderState(D3DRS_ZENABLE, FALSE) == D3D_OK, "a state");
  checker.check(device.BeginScene() == D3D_OK && device.EndScene() == D3D_OK, "a scene");
}

void checkSession(test::Checker& checker, const dakt::filesystem::path& path) {
  {
    World world;
    checker.check(world.create() == D3D_OK, "a device that is measured");

    SwvkFrameDiagnostics* pDiagnostics = world->getSwvkDevice()->diagnostics();
    checker.check(pDiagnostics != nullptr, "somebody has asked");

    if (pDiagnostics == nullptr) {
      return;
    }

    checkIdentity(checker, world);

    IDirect3DDevice9Ex& device = *world->getInterface();
    checker.check(device.Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK, "the first frame");
    playFrame(checker, device);
    pDiagnostics->mark();
    checker.check(device.Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK, "a frame");

    D3DPRESENT_PARAMETERS parameters = world.parameters();
    checker.check(device.Reset(&parameters) == D3D_OK, "a reset");
    checker.check(device.Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK, "the last frame");
  }

  checker.check(test::present9::isClean(), "nothing is left behind");

  const dakt::string Text  = readFile(path);
  const auto         Begin = Text.find(R"({"type":"frame","frame":2)");
  const auto         End   = Text.find('\n', Begin);
  checker.check(Begin != dakt::string::npos && End != dakt::string::npos, "the frame is there");

  if (Begin == dakt::string::npos || End == dakt::string::npos) {
    return;
  }

  const dakt::string Frame = Text.substr(Begin, End - Begin);

  for (const dakt::string_view Call : {"CreateTexture",
                                       "CreateVertexBuffer",
                                       "CreateRenderTarget",
                                       "LockTexture",
                                       "UnlockTexture",
                                       "LockBuffer",
                                       "UnlockBuffer",
                                       "SetRenderState",
                                       "BeginScene",
                                       "EndScene"}) {
    checker.check(Frame.contains(dakt::format("\"{}\":[1,", Call)), Call);
  }

  checker.check(Frame.contains(R"("DestroyObject":[3,)"), "objects are destroyed");
  checker.check(!Frame.contains("PresentSwapChain") && Frame.contains(R"("Present":[1,)"),
                "a present is one call");
  checker.check(Frame.contains("64x32x1, 1 layers, 1 levels")
                  && Frame.contains("vertices, system memory"),
                "what was created");
  checker.check(Frame.contains(R"("target":[1,)"), "render targets are counted on their own");
  checker.check(Frame.contains(R"("completed":)"), "the GPU is done with it");

  const dakt::string Next = Text.substr(End);
  checker.check(Next.contains(R"("reset":[1,)") && Next.contains(R"("Reset":[1,)"), "the reset");
  checker.check(dakt::ranges::count(Text, '\n') >= 4, "a session, two frames, a marker, a summary");
}

auto run() -> int {
  test::Checker checker;

  test::present9::install();
  checkOff(checker);

  const dakt::filesystem::path Path =
    dakt::filesystem::temp_directory_path() / "swvk_timed_device_test.jsonl";
  dakt::filesystem::remove(Path);
  ::SetEnvironmentVariableW(L"SWVK_HITCH_LOG", Path.c_str());
  ::SetEnvironmentVariableA("SWVK_HITCH_KEY", "none");
  checkSession(checker, Path);
  ::SetEnvironmentVariableA("SWVK_HITCH_KEY", nullptr);
  ::SetEnvironmentVariableW(L"SWVK_HITCH_LOG", nullptr);
  dakt::filesystem::remove(Path);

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
