/// @file session_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the second captured session of the game does and no other test: two render targets
///        with different write masks, textures of another type than the sampler's, and resets after
///        which thousands of resources are created again
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <d3d9/interface.hxx>
#include <d3d9/present_scene.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/hidden_window.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/device.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using dxbc_spv::sm3::TextureType;
using test::DeviceSetup;
using test::draw::Canvas;
using test::draw::Color;
using test::draw::Image;
using test::draw::kEverything;
using test::draw::kModel3;
using test::draw::kSize;
using test::real::RealDevice;

using Vector               = dakt::array<float, 4>;

constexpr RECT kInner      = {.left = 10, .top = 14, .right = 41, .bottom = 53};
constexpr RECT kOther      = {.left = 30, .top = 5, .right = 60, .bottom = 40};

/// The sampler of the water shader that gets a texture of the wrong type
constexpr uint32t kSampler = 8U;

/// @returns A pixel shader with the colors c0 and c1 for two targets
auto makeTwoColorShader() -> dxbc_spv::sm3::test::Bytecode {
  using namespace dxbc_spv::sm3;
  using namespace dxbc_spv::sm3::test;

  Bytecode code(ShaderType::kPixel, kModel3, 0U);
  code.add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 0U), makeSrc(RegisterType::kConst, 0U)})
    .add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 1U), makeSrc(RegisterType::kConst, 1U)});
  return code.end();
}

/// @returns A pixel shader that samples s8 with a type at c0
auto makeSamplingShader(TextureType type) -> dxbc_spv::sm3::test::Bytecode {
  using namespace dxbc_spv::sm3;
  using namespace dxbc_spv::sm3::test;

  Bytecode code(ShaderType::kPixel, kModel3, 0U);
  code.add(OpCode::kDcl, {makeTextureType(type), makeDst(RegisterType::kSampler, kSampler)})
    .add(OpCode::kTexLd,
         {makeDst(RegisterType::kTemp, 0U),
          makeSrc(RegisterType::kConst, 0U),
          makeSrc(RegisterType::kSampler, kSampler)})
    .add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 0U), makeSrc(RegisterType::kTemp, 0U)});
  return code.end();
}

/// @brief Bloom: the glow goes to a second target, and the first one is sometimes masked out
void checkTwoTargets(test::Checker& checker, const Canvas& canvas) {
  constexpr DWORD    kColorOnly    = 7U;
  constexpr D3DCOLOR kFirst        = 0x1020'3040U;
  constexpr D3DCOLOR kSecond       = 0x5040'3020U;

  // Half of these is added, because alpha is one half. 1/255 is what rounding can change.
  constexpr Vector       kColor    = {0.5F, 0.25F, 0.0F, 0.5F};
  constexpr Vector       kGlow     = {0.0F, 0.25F, 0.75F, 0.5F};
  constexpr D3DCOLOR     kColorSum = 0x1060'5040U;
  constexpr D3DCOLOR     kGlowSum  = 0x5040'5080U;
  constexpr int          kRounded  = 1;

  const auto             Texture   = canvas.createTexture(D3DUSAGE_RENDERTARGET);
  const auto             Glow      = canvas.createTexture(D3DUSAGE_RENDERTARGET);
  const auto             Shader    = canvas.createPixelShader(makeTwoColorShader());

  Com<IDirect3DSurface9> target;
  Com<IDirect3DSurface9> second;
  Texture->GetSurfaceLevel(0U, &target);
  Glow->GetSurfaceLevel(0U, &second);

  canvas.bind(second.ptr(), kSecond);
  canvas.bind(target.ptr(), kFirst);
  checker.check(canvas->SetRenderTarget(1U, second.ptr()) == D3D_OK, "a second target");

  canvas->SetPixelShader(Shader.ptr());
  canvas->SetPixelShaderConstantF(0U, kColor.data(), 1U);
  canvas->SetPixelShaderConstantF(1U, kGlow.data(), 1U);
  canvas->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
  canvas->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
  canvas->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
  canvas->SetRenderState(D3DRS_COLORWRITEENABLE, kColorOnly);
  canvas->SetRenderState(D3DRS_COLORWRITEENABLE1, kColorOnly);
  canvas.drawQuad(kInner, Color::kWhite);

  Image expected(kFirst);
  Image expectedGlow(kSecond);
  expected.fill(kInner, kColorSum);
  expectedGlow.fill(kInner, kGlowSum);
  checker.check(canvas.read(target.ptr()).isClose(expected, kRounded), "both masks: target 0");
  checker.check(canvas.read(second.ptr()).isClose(expectedGlow, kRounded), "both masks: target 1");

  // Only the glow, in the whole picture, with what is there already
  canvas->SetRenderTarget(0U, target.ptr());
  canvas->SetRenderTarget(1U, second.ptr());
  canvas->Clear(0U, nullptr, D3DCLEAR_TARGET, Color::kNone, 1.0F, 0U);
  canvas->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
  canvas->SetRenderState(D3DRS_COLORWRITEENABLE, 0U);
  canvas.drawQuad(kOther, Color::kWhite);

  constexpr D3DCOLOR kGlowOnly = 0x0000'40BFU;
  expected.fill(kEverything, Color::kNone);
  expectedGlow.fill(kEverything, Color::kNone).fill(kOther, kGlowOnly);
  checker.check(canvas.read(target.ptr()) == expected, "mask 0: nothing in target 0");
  checker.check(canvas.read(second.ptr()).isClose(expectedGlow, kRounded), "mask 0: target 1");

  // The blur passes sample it right after that
  const auto Blurred = canvas.createTarget();
  canvas.reset();
  canvas.bind(Blurred.ptr());
  canvas.showTexture(Glow.ptr());
  canvas.drawQuad(kEverything, Color::kWhite);
  checker.check(canvas.read(Blurred.ptr()).isClose(expectedGlow, kRounded),
                "target 1 as a texture");
  canvas.reset();
}

/// @brief A texture for each type of sampler, all of them white
struct WhiteTextures {
    Com<IDirect3DTexture9>       plane;
    Com<IDirect3DCubeTexture9>   cube;
    Com<IDirect3DVolumeTexture9> volume;
};

auto createWhiteTextures(const Canvas& canvas) -> WhiteTextures {
  constexpr UINT kEdge = 4U;

  WhiteTextures  result;
  result.plane = canvas.createTexture(0U, D3DPOOL_MANAGED);
  Image white(Color::kWhite);
  Canvas::write(*result.plane.ptr(), white);

  canvas->CreateCubeTexture(1U, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &result.cube, nullptr);

  for (const D3DCUBEMAP_FACES Face : {D3DCUBEMAP_FACE_POSITIVE_X,
                                      D3DCUBEMAP_FACE_NEGATIVE_X,
                                      D3DCUBEMAP_FACE_POSITIVE_Y,
                                      D3DCUBEMAP_FACE_NEGATIVE_Y,
                                      D3DCUBEMAP_FACE_POSITIVE_Z,
                                      D3DCUBEMAP_FACE_NEGATIVE_Z}) {
    D3DLOCKED_RECT locked = {};

    if (result.cube->LockRect(Face, 0U, &locked, nullptr, 0U) == D3D_OK) {
      *static_cast<D3DCOLOR*>(locked.pBits) = Color::kWhite;
      result.cube->UnlockRect(Face, 0U);
    }
  }

  canvas->CreateVolumeTexture(
    1U, 1U, kEdge, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &result.volume, nullptr);

  for (UINT slice = 0U; slice < kEdge; slice++) {
    const D3DBOX Slice = {
     .Left = 0U, .Top = 0U, .Right = 1U, .Bottom = 1U, .Front = slice, .Back = slice + 1U};
    D3DLOCKED_BOX locked = {};

    if (result.volume->LockBox(0U, &locked, &Slice, 0U) == D3D_OK) {
      *static_cast<D3DCOLOR*>(locked.pBits) = Color::kWhite;
      result.volume->UnlockBox(0U);
    }
  }

  return result;
}

/// @brief The game leaves 2D textures bound where a water shader has a 3D sampler and a garment
///        shader a cube sampler. Microsoft's Direct3D 9 reads 0 in all channels then, alpha too,
///        but an alpha of 1 without any texture. Measured with NVIDIA's driver 621.47 on an RTX
///        4080.
void checkOtherTextureTypes(test::Checker& checker, const Canvas& canvas) {
  constexpr Vector    kSomewhere = {0.3F, 0.6F, 0.2F, 0.0F};

  const WhiteTextures Textures   = createWhiteTextures(canvas);
  const auto          Target     = canvas.createTarget();

  struct Case {
      TextureType            type;
      IDirect3DBaseTexture9* texture;
  };

  const auto Cases = dakt::to_array<Case>({
   {  .type = TextureType::kTexture2D,  .texture = Textures.plane.ptr()},
   {.type = TextureType::kTextureCube,   .texture = Textures.cube.ptr()},
   {  .type = TextureType::kTexture3D, .texture = Textures.volume.ptr()},
  });

  for (const Case& sampler : Cases) {
    const auto Shader = canvas.createPixelShader(makeSamplingShader(sampler.type));
    const auto Sample = [&](IDirect3DBaseTexture9* texture) -> Image {
      canvas.bind(Target.ptr(), Color::kRed);
      canvas->SetPixelShader(Shader.ptr());
      canvas->SetPixelShaderConstantF(0U, kSomewhere.data(), 1U);
      canvas->SetTexture(kSampler, texture);
      canvas.drawQuad(kEverything, Color::kWhite);
      return canvas.read(Target.ptr());
    };

    for (const Case& bound : Cases) {
      const bool bFits = bound.type == sampler.type;
      checker.check(Sample(bound.texture) == Image(bFits ? Color::kWhite : Color::kNone),
                    bFits ? "a texture of the sampler's type"
                          : "a texture of another type reads 0");
    }

    checker.check(Sample(nullptr) == Image(Color::kBlack), "no texture reads 0 with an alpha of 1");
  }

  canvas.reset();
}

/// @returns Device memory that resources use, in all heaps
auto getUsedMemory(SwvkDevice& device) -> VkDeviceSize {
  VkDeviceSize result = 0U;

  for (uint32t i = 0U; i < device.adapter()->memoryProperties().memoryHeapCount; i++) {
    result += device.getMemoryStats(i).memoryUsed;
  }

  return result;
}

/// @brief Creates and uses textures and buffers as the game does after a reset, and releases them
void useManyResources(test::Checker& checker, IDirect3DDevice9& device) {
  constexpr usize                           kCount      = 1'500U;
  constexpr UINT                            kBufferSize = 4'096U;
  constexpr UINT                            kEdge       = 64U;

  dakt::vector<Com<IDirect3DTexture9>>      textures(kCount);
  dakt::vector<Com<IDirect3DVertexBuffer9>> buffers(kCount);
  Com<IDirect3DTexture9>                    source;
  usize                                     failed = 0U;

  device.CreateTexture(kEdge, kEdge, 0U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &source, nullptr);
  device.SetFVF(test::draw::WindowVertex::kFvf);
  device.BeginScene();

  for (usize i = 0U; i < kCount; i++) {
    const auto Results  = dakt::to_array<HRESULT>({
     device.CreateTexture(
       kEdge, kEdge, 0U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &textures[i], nullptr),
     device.CreateVertexBuffer(
       kBufferSize, D3DUSAGE_WRITEONLY, 0U, D3DPOOL_DEFAULT, &buffers[i], nullptr),
     device.UpdateTexture(source.ptr(), textures[i].ptr()),
     device.SetTexture(0U, textures[i].ptr()),
    });

    const auto Vertices = test::draw::makeQuad(kInner, Color::kWhite);
    Canvas::fill(*buffers[i].ptr(), dakt::as_bytes(dakt::span(Vertices)), 0U);
    device.SetStreamSource(0U, buffers[i].ptr(), 0U, sizeof(test::draw::WindowVertex));

    failed += dakt::ranges::count_if(Results, [](HRESULT value) -> bool { return FAILED(value); });
    failed += FAILED(device.DrawPrimitive(D3DPT_TRIANGLESTRIP, 0U, 2U)) ? 1U : 0U;
  }

  device.EndScene();
  checker.check(failed == 0U, "thousands of resources in one frame");
  checker.check(device.Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK, "present");
}

/// @brief The options of the game: every change is a reset, right after everything was released
void checkManyResets(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent2D       kLarge  = {.width = 1'280U, .height = 720U};
  constexpr VkExtent2D       kSmall  = {.width = 640U, .height = 360U};
  constexpr uint32t          kRounds = 14U;
  constexpr uint32t          kWaits  = 1'000U;
  constexpr VkDeviceSize     kKib    = 1'024U;

  const test::HiddenWindow   Window(kLarge);
  const Com<D3D9InterfaceEx> Interface  = makeCom<D3D9InterfaceEx>(false, real.instance());
  D3DPRESENT_PARAMETERS      parameters = test::present9::gameParameters(Window.handle(), kLarge);
  Com<IDirect3DDevice9>      device;

  if (Interface->CreateDevice(0U,
                              D3DDEVTYPE_HAL,
                              Window.handle(),
                              D3DCREATE_HARDWARE_VERTEXPROCESSING,
                              &parameters,
                              &device)
      != D3D_OK) {
    checker.check(false, "the device is created");
    return;
  }

  SwvkDevice&                backend = *dynamic_cast<D3D9DeviceEx&>(*device.ptr()).getSwvkDevice();
  dakt::vector<VkDeviceSize> used;

  for (uint32t i = 0U; i < kRounds; i++) {
    test::HiddenWindow::processMessages();
    useManyResources(checker, *device.ptr());

    // Two sizes and sample counts in turn
    const bool bLarge = i % 2U != 0U;
    parameters =
      test::present9::gameParameters(Window.handle(),
                                     bLarge ? kLarge : kSmall,
                                     bLarge ? D3DMULTISAMPLE_4_SAMPLES : D3DMULTISAMPLE_NONE);
    Window.resize(bLarge ? kLarge : kSmall);
    checker.check(device->TestCooperativeLevel() == D3D_OK, "the device is not lost");
    checker.check(device->Reset(&parameters) == D3D_OK, "reset with nothing left");
    backend.waitForIdle();

    // The first round of each mode may leave something that is kept for the next ones. What the GPU
    // is done with is released on another thread, a little later.
    const VkDeviceSize Limit = used.size() < 4U ? ~VkDeviceSize{0U} : used[used.size() - 2U];

    for (uint32t j = 0U; j < kWaits && getUsedMemory(backend) > Limit; j++) {
      ::Sleep(1U);
    }

    used.push_back(getUsedMemory(backend));
    checker.check(used.back() <= Limit, "a reset releases what was created before it");
  }

  dakt::cout
    << "  used after the resets: "
    << used.front()
    / kKib
    << " KiB, at last "
    << used.back()
    / kKib
    << " KiB\n";
}

void run(test::Checker& checker) {
  test::real::forEachModel(checker, [&checker](RealDevice& real) -> void {
    const DeviceSetup Setup(real.device());
    const Canvas      Target(Setup);

    // With descriptor sets the layer has false reports for samplers that can compare depth, see
    // draw_real_test.cxx
    if (test::real::modelOf(*real.device()) != test::real::Model::kLegacy || !real.isValidated()) {
      checkTwoTargets(checker, Target);
      real.checkMessages("two targets");
      checkOtherTextureTypes(checker, Target);
      real.checkMessages("other texture types");
      checkManyResets(checker, real);
      test::checkPresentMessages(checker, real);
    }

    Setup->flush();
  });

  RealDevice real(checker, {.model = test::real::Model::kLegacy, .validate = false});

  if (test::real::modelOf(*real.device()) == test::real::Model::kLegacy) {
    const DeviceSetup Setup(real.device());
    const Canvas      Target(Setup);
    checkTwoTargets(checker, Target);
    checkOtherTextureTypes(checker, Target);
    checkManyResets(checker, real);
    Setup->flush();
  }

  real.finish();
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
