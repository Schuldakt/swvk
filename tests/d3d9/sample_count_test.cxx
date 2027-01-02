/// @file sample_count_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks that the option d3d9.dlaa creates images with a single sample, and that the
///        application does not notice, on the fake driver
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <array>
#include <cstdlib>
#include <string_view>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/include.hxx>
#include <d3d9/swapchain_setup.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::present9::World;
using test::present9::zeroed;

constexpr UINT kSize = 64U;

/// @brief A configuration, and the number of samples that images get if the application asks for 4
struct Mode {
    const char*           config  = "";
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_4_BIT;
};

// The driver is not NVIDIA's, so the option alone does not work here
constexpr auto kModes = dakt::to_array<Mode>({
 {                                           .config = "", .samples = VK_SAMPLE_COUNT_4_BIT},
 {                          .config = "d3d9.dlaa = False", .samples = VK_SAMPLE_COUNT_4_BIT},
 {                           .config = "d3d9.dlaa = True", .samples = VK_SAMPLE_COUNT_4_BIT},
 {.config = "d3d9.dlaa = True; d3d9.dlaaEvaluate = False", .samples = VK_SAMPLE_COUNT_1_BIT},
});

/// @brief Compares what a surface says about itself with what the application asked for, and its
///        image with what it should be
void checkSurface(test::Checker&                checker,
                  const Com<IDirect3DSurface9>& surface,
                  D3DMULTISAMPLE_TYPE           type,
                  DWORD                         quality,
                  VkSampleCountFlagBits         samples,
                  dakt::string_view             name) {
  if (surface == nullptr) {
    checker.check(false, name);
    return;
  }

  auto       desc    = zeroed<D3DSURFACE_DESC>();
  const bool bResult = surface->GetDesc(&desc) == D3D_OK;
  checker.check(bResult && desc.MultiSampleType == type && desc.MultiSampleQuality == quality,
                name);

  const D3D9CommonTexture& texture = *getSurface(surface.ptr())->getCommonTexture();
  checker.check(
    texture.getSampleCount() == samples && texture.getImage()->info().sampleCount == samples, name);
}

/// @brief The surfaces that belong to the device
void checkImplicit(test::Checker& checker, World& world, const Mode& mode) {
  auto                   parameters = zeroed<D3DPRESENT_PARAMETERS>();
  Com<IDirect3DSurface9> depth;
  world->GetDepthStencilSurface(&depth);

  checkSurface(
    checker, world.backBuffer(), D3DMULTISAMPLE_4_SAMPLES, 0U, mode.samples, "back buffer");
  checkSurface(checker, depth, D3DMULTISAMPLE_4_SAMPLES, 0U, mode.samples, "automatic depth");

  checker.check(world.swapChain()->GetPresentParameters(&parameters)
                  == D3D_OK
                  && parameters.MultiSampleType
                  == D3DMULTISAMPLE_4_SAMPLES
                  && parameters.MultiSampleQuality
                  == 0U,
                "parameters of the swap chain");
}

/// @brief The surfaces that the application creates
void checkCreated(test::Checker& checker, World& world, const Mode& mode) {
  /// @brief What the application asks for
  struct Request {
      D3DMULTISAMPLE_TYPE type;
      DWORD               quality;
      bool                isMultisampled;
  };

  constexpr auto kRequests = dakt::to_array<Request>({
   {       .type = D3DMULTISAMPLE_NONE, .quality = 0U, .isMultisampled = false},
   {  .type = D3DMULTISAMPLE_4_SAMPLES, .quality = 0U,  .isMultisampled = true},
   {.type = D3DMULTISAMPLE_NONMASKABLE, .quality = 2U,  .isMultisampled = true},
   {.type = D3DMULTISAMPLE_NONMASKABLE, .quality = 0U, .isMultisampled = false},
  });

  for (const Request& request : kRequests) {
    const VkSampleCountFlagBits Samples =
      request.isMultisampled ? mode.samples : VK_SAMPLE_COUNT_1_BIT;
    Com<IDirect3DSurface9> color;
    Com<IDirect3DSurface9> depth;
    world->CreateRenderTarget(
      kSize, kSize, D3DFMT_A8R8G8B8, request.type, request.quality, FALSE, &color, nullptr);
    world->CreateDepthStencilSurface(
      kSize, kSize, D3DFMT_D24S8, request.type, request.quality, FALSE, &depth, nullptr);

    checkSurface(checker, color, request.type, request.quality, Samples, "render target");
    checkSurface(checker, depth, request.type, request.quality, Samples, "depth buffer");
  }
}

/// @brief What the application may not do with multisampled surfaces, and cannot create
void checkErrors(test::Checker& checker, World& world) {
  D3DLOCKED_RECT locked = {};
  checker.check(world.backBuffer()->LockRect(&locked, nullptr, 0U) == D3DERR_INVALIDCALL,
                "a multisampled back buffer cannot be locked");

  Com<IDirect3DSurface9> target;
  Com<IDirect3DSurface9> memory;
  checker.check(
    world->CreateRenderTarget(
      kSize, kSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_4_SAMPLES, 0U, TRUE, &target, nullptr)
      == D3DERR_INVALIDCALL,
    "nor can a render target");

  world->CreateRenderTarget(
    kSize, kSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_4_SAMPLES, 0U, FALSE, &target, nullptr);
  world->CreateOffscreenPlainSurface(
    kSize, kSize, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &memory, nullptr);
  checker.check(world->GetRenderTargetData(target.ptr(), memory.ptr()) == D3DERR_INVALIDCALL,
                "nor read");
  checker.check(world->UpdateSurface(memory.ptr(), nullptr, target.ptr(), nullptr)
                  == D3DERR_INVALIDCALL,
                "nor updated");

  // The fake driver supports 1 and 4
  const auto IsAvailable = [&world](D3DMULTISAMPLE_TYPE type) -> bool {
    DWORD         levels = 0U;
    const HRESULT Result = world.interface9()->CheckDeviceMultiSampleType(
      D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_A8R8G8B8, TRUE, type, &levels);
    return Result == D3D_OK && levels == 1U;
  };

  checker.check(IsAvailable(D3DMULTISAMPLE_NONE) && IsAvailable(D3DMULTISAMPLE_4_SAMPLES),
                "supported counts");
  checker.check(!IsAvailable(D3DMULTISAMPLE_2_SAMPLES) && !IsAvailable(D3DMULTISAMPLE_8_SAMPLES),
                "other counts");

  Com<IDirect3DSurface9> other;
  checker.check(
    FAILED(world->CreateRenderTarget(
      kSize, kSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_8_SAMPLES, 0U, FALSE, &other, nullptr)),
    "a count that the driver does not have");
}

auto run() -> int {
  test::Checker checker;
  test::present9::install();

  for (const Mode& mode : kModes) {
    World                 world(mode.config);
    D3DPRESENT_PARAMETERS parameters = world.parameters();
    checker.check(world.create(&parameters) == D3D_OK, mode.config);
    checker.check(parameters.MultiSampleType == D3DMULTISAMPLE_4_SAMPLES, "given back");

    checkImplicit(checker, world, mode);
    checkCreated(checker, world, mode);
    checkErrors(checker, world);
    checker.check(world.present() == D3D_OK, "a frame");

    parameters = world.parameters();
    checker.check(world->Reset(&parameters) == D3D_OK, "reset");
    checkImplicit(checker, world, mode);

    // Without the depth buffer, the back buffer is all that can fail
    parameters                        = world.parameters();
    parameters.MultiSampleType        = D3DMULTISAMPLE_8_SAMPLES;
    parameters.EnableAutoDepthStencil = FALSE;
    checker.check(FAILED(world->Reset(&parameters)), "a count that the driver does not have");
  }

  checker.check(test::present9::isClean(), "nothing is left behind");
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
