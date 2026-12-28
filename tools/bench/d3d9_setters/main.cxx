/// @file main.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Measures how long the Direct3D 9 calls take that bind an object of the application
/// @version 0.1
/// @date 2026-12-26
///
/// Runs on the fake driver, so only the calling thread's own work is measured. Each call is measured
/// twice: with the object that is bound already, which returns early, and with two objects in turn.

#include <core/config>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <ios>
#include <iostream>
#include <limits>
#include <ratio>
#include <stdexcept>
#include <string_view>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/include.hxx>
#include <log/log.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <swtor-vk/cs.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this program: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;

using test::DeviceSetup;

/// @brief Measures one call
/// @param call Called with 0 and 1 in turn, or always with 0
/// @returns Nanoseconds per call in the fastest of many rounds
template <typename Call>
auto measure(const DeviceSetup& setup, bool alternate, const Call& call) -> double {
  constexpr uint32t kRounds = 400U;
  constexpr uint32t kCalls  = 4'000U;

  double            best    = dakt::numeric_limits<double>::max();

  for (uint32t round = 0U; round < kRounds; round++) {
    const auto Start = dakt::chrono::steady_clock::now();

    for (uint32t i = 0U; i < kCalls; i++) {
      call(alternate ? i % 2U : 0U);
    }

    const dakt::chrono::duration<double, dakt::nano> Time =
      dakt::chrono::steady_clock::now() - Start;
    best = dakt::min(best, Time.count() / kCalls);

    // The other thread is not part of the measurement, and must not fall behind
    setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  }

  return best;
}

template <typename Call>
void report(const DeviceSetup& setup, dakt::string_view name, const Call& call) {
  constexpr int    kNameWidth  = 24;
  constexpr int    kValueWidth = 8;
  constexpr double kNsPerUs    = 1000.0;

  call(0U);
  const double dSame    = measure(setup, false, call);
  const double dChanged = measure(setup, true, call);

  dakt::cout
    << dakt::left
    << dakt::setw(kNameWidth)
    << name
    << dakt::right
    << dakt::fixed
    << dakt::setprecision(1)
    << dakt::setw(kValueWidth)
    << dSame
    << " ns, "
    << dakt::setw(kValueWidth)
    << kNsPerUs / dSame
    << " million/s   "
    << dakt::setw(kValueWidth)
    << dChanged
    << " ns, "
    << dakt::setw(kValueWidth)
    << kNsPerUs / dChanged
    << " million/s\n";
}

/// @brief Two objects of a kind
template <typename T> using Pair = dakt::array<Com<T>, 2>;

template <typename T, typename Create> auto createPair(const Create& create) -> Pair<T> {
  Pair<T> objects;

  for (Com<T>& object : objects) {
    if (FAILED(create(&object))) {
      throw dakt::runtime_error("an object cannot be created");
    }
  }

  return objects;
}

void run() {
  constexpr UINT kSize   = 64U;
  constexpr UINT kStride = 16U;

  // vs_3_0 and ps_3_0 with nothing but the end token
  constexpr dakt::array<DWORD, 2> kVertexCode = {0xFFFE'0300U, 0x0000'FFFFU};
  constexpr dakt::array<DWORD, 2> kPixelCode  = {0xFFFF'0300U, 0x0000'FFFFU};

  constexpr auto                  kElements   = dakt::to_array<D3DVERTEXELEMENT9>({
   {.Stream     = 0U,
    .Offset     = 0U,
    .Type       = D3DDECLTYPE_FLOAT3,
    .Method     = D3DDECLMETHOD_DEFAULT,
    .Usage      = D3DDECLUSAGE_POSITION,
    .UsageIndex = 0U},
   D3DDECL_END(),
  });

  ::SetEnvironmentVariableA("SWVK_SHADER_CACHE", "0");
  fake::install();
  fake::reset();

  const DeviceSetup Setup(fake::createDevice({}));

  const auto        Textures = createPair<IDirect3DTexture9>([&](auto** object) -> HRESULT {
    return Setup->CreateTexture(
      kSize, kSize, 0U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, object, nullptr);
  });
  const auto Indices = createPair<IDirect3DIndexBuffer9>([&](auto** object) -> HRESULT {
    return Setup->CreateIndexBuffer(
      kSize, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, object, nullptr);
  });
  const auto Vertices = createPair<IDirect3DVertexBuffer9>([&](auto** object) -> HRESULT {
    return Setup->CreateVertexBuffer(
      kSize, D3DUSAGE_WRITEONLY, 0U, D3DPOOL_DEFAULT, object, nullptr);
  });
  const auto Declarations =
    createPair<IDirect3DVertexDeclaration9>([&](auto** object) -> HRESULT {
      return Setup->CreateVertexDeclaration(kElements.data(), object);
    });
  const auto VertexShaders = createPair<IDirect3DVertexShader9>([&](auto** object) -> HRESULT {
    return Setup->CreateVertexShader(kVertexCode.data(), object);
  });
  const auto PixelShaders = createPair<IDirect3DPixelShader9>([&](auto** object) -> HRESULT {
    return Setup->CreatePixelShader(kPixelCode.data(), object);
  });
  const auto Targets = createPair<IDirect3DSurface9>([&](auto** object) -> HRESULT {
    return Setup->CreateRenderTarget(
      kSize, kSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0U, FALSE, object, nullptr);
  });

  dakt::cout << "                             the same object                two objects in turn\n";

  report(Setup, "SetTexture", [&](uint32t i) -> void { Setup->SetTexture(0U, Textures[i].ptr()); });
  report(Setup, "SetIndices", [&](uint32t i) -> void { Setup->SetIndices(Indices[i].ptr()); });
  report(Setup, "SetStreamSource", [&](uint32t i) -> void {
    Setup->SetStreamSource(0U, Vertices[i].ptr(), 0U, kStride);
  });
  report(Setup, "SetVertexDeclaration", [&](uint32t i) -> void {
    Setup->SetVertexDeclaration(Declarations[i].ptr());
  });
  report(Setup, "SetVertexShader", [&](uint32t i) -> void {
    Setup->SetVertexShader(VertexShaders[i].ptr());
  });
  report(Setup, "SetPixelShader", [&](uint32t i) -> void {
    Setup->SetPixelShader(PixelShaders[i].ptr());
  });
  report(Setup, "SetRenderTarget", [&](uint32t i) -> void {
    Setup->SetRenderTarget(0U, Targets[i].ptr());
  });
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::run();
    return EXIT_SUCCESS;
  } catch (...) {
    return EXIT_FAILURE;
  }
}
