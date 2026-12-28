/// @file state_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks how the state of the Direct3D 9 device is stored, and its initial values
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <memory>
#include <string_view>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/constant_copy.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/include.hxx>
#include <d3d9/state.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;

using test::DeviceSetup;

void checkItems(test::Checker& checker) {
  constexpr DWORD                         kValue = 7U;

  D3D9StaticItem<D3D9RenderStates>        fixed;
  const D3D9StaticItem<D3D9RenderStates>& constFixed = fixed;
  checker.check(static_cast<bool>(constFixed) && constFixed[0U] == 0U, "always there");
  fixed[1U] = kValue;
  checker.check((*constFixed)[1U] == kValue && constFixed->at(1U) == kValue, "one value");

  D3D9DynamicItem<D3D9RenderStates>        dynamic;
  const D3D9DynamicItem<D3D9RenderStates>& constDynamic = dynamic;
  checker.check(!constDynamic, "not allocated yet");
  checker.check(constDynamic[0U] == 0U && static_cast<bool>(constDynamic), "allocated on use");
  dynamic[1U] = kValue;
  checker.check((*constDynamic)[1U] == kValue && constDynamic->at(1U) == kValue, "one value");
  dynamic->front() = kValue;
  checker.check((*dynamic)[0U] == kValue, "through the pointer");
}

void checkInitialState(test::Checker& checker) {
  const auto State = dakt::make_unique<D3D9DeviceState>();

  checker.check(
    dakt::ranges::all_of(State->streamFreq, [](UINT value) -> bool { return value == 1U; }),
    "streams advance once per vertex");
  checker.check(State->clipStatus.ClipUnion == 0U && State->clipStatus.ClipIntersection == ~0U,
                "clip status");
  checker.check(State->textures[0U].get() == nullptr && State->lights.empty(), "nothing is bound");

  const D3D9CapturableState Captured;
  checker.check(!Captured.renderStates && !Captured.vsConsts && !Captured.textures,
                "a state block is small at first");
}

void checkConstants(test::Checker& checker) {
  using enum D3D9ShaderType;
  using enum D3D9ConstantType;

  constexpr uint32t              kStart  = 5U;
  constexpr dakt::array          kFloats = {1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 6.0F, 7.0F, 8.0F};
  constexpr Vector4              kSecond = {5.0F, 6.0F, 7.0F, 8.0F};
  constexpr dakt::array          kInts   = {1, 2, 3, 4};
  constexpr dakt::array<BOOL, 3> kBools  = {TRUE, FALSE, -1};

  D3D9CapturableState            state;

  checker.check(updateStateConstants<kVertexShader, kFloat>(state, kStart, kFloats.data(), 2U),
                "new values");
  checker.check(!updateStateConstants<kVertexShader, kFloat>(state, kStart, kFloats.data(), 2U),
                "the same values");
  checker.check(state.vsConsts->fConsts[kStart + 1U] == kSecond, "the second constant");
  checker.check(!state.psConsts, "the other stage is left alone");

  checker.check(updateStateConstants<kPixelShader, kInt>(state, 0U, kInts.data(), 1U), "integers");
  checker.check(state.psConsts->iConsts[0U] == Vector4i(1, 2, 3, 4), "an integer constant");

  constexpr uint32t kExpected = 0b101U << kStart;
  checker.check(updateStateConstants<kPixelShader, kBool>(state, kStart, kBools.data(), 3U),
                "booleans");
  checker.check(updateStateConstants<kPixelShader, kBool>(state, kStart, kBools.data(), 3U),
                "always count as new");
  checker.check(state.psConsts->bConsts[0U] == kExpected, "one bit for each");
}

void checkSamplerInfo(test::Checker& checker) {
  constexpr float  kBias       = -0.75F;
  constexpr DWORD  kAnisotropy = 16U;

  D3D9SamplerState state       = {};
  state[D3DSAMP_ADDRESSU]      = D3DTADDRESS_CLAMP;
  state[D3DSAMP_ADDRESSV]      = D3DTADDRESS_BORDER;
  state[D3DSAMP_ADDRESSW]      = D3DTADDRESS_MIRROR;
  state[D3DSAMP_BORDERCOLOR]   = 1U;
  state[D3DSAMP_MAGFILTER]     = D3DTEXF_LINEAR;
  state[D3DSAMP_MINFILTER]     = D3DTEXF_ANISOTROPIC;
  state[D3DSAMP_MIPFILTER]     = D3DTEXF_POINT;
  state[D3DSAMP_MIPMAPLODBIAS] = dakt::bit_cast<DWORD>(kBias);
  state[D3DSAMP_MAXMIPLEVEL]   = 2U;
  state[D3DSAMP_MAXANISOTROPY] = kAnisotropy;

  const D3D9SamplerInfo Info(state);
  checker.check(Info.addressU
                  == D3DTADDRESS_CLAMP
                  && Info.addressV
                  == D3DTADDRESS_BORDER
                  && Info.addressW
                  == D3DTADDRESS_MIRROR,
                "address modes");
  checker.check(Info.magFilter
                  == D3DTEXF_LINEAR
                  && Info.minFilter
                  == D3DTEXF_ANISOTROPIC
                  && Info.mipFilter
                  == D3DTEXF_POINT,
                "filters");
  checker.check(Info.borderColor
                  == 1U
                  && Info.mipLodBias
                  == kBias
                  && Info.maxMipLevel
                  == 2U
                  && Info.maxAnisotropy
                  == kAnisotropy,
                "the rest");
}

/// @brief Checks the defaults of the documentation. tools/port/d3d9/diff_state compares all.
void checkDefaults(test::Checker& checker) {
  constexpr float  kMaxPointSize = 64.0F;
  constexpr DWORD  kUntouched    = 0x7777U;

  D3D9RenderStates states        = {};
  states.back()                  = kUntouched;
  setDefaultRenderStates(states, true, kMaxPointSize);
  checker.check(states[D3DRS_ZENABLE] == D3DZB_TRUE && states[D3DRS_LIGHTING] == TRUE, "depth");
  checker.check(states[D3DRS_CULLMODE]
                  == D3DCULL_CCW
                  && states[D3DRS_ZFUNC]
                  == D3DCMP_LESSEQUAL
                  && states[D3DRS_BLENDOPALPHA]
                  == D3DBLENDOP_ADD,
                "enumerations");
  checker.check(states[D3DRS_POINTSIZE_MAX] == dakt::bit_cast<DWORD>(kMaxPointSize), "point size");
  checker.check(states.back() == kUntouched, "no state");
  setDefaultRenderStates(states, false, kMaxPointSize);
  checker.check(states[D3DRS_ZENABLE] == D3DZB_FALSE, "without a depth buffer");

  dakt::array<D3D9TextureStageState, caps::kTextureStageCount> stages = {};
  setDefaultTextureStages(stages);
  checker.check(stages[0U][0U] == D3DTOP_MODULATE && stages[1U][0U] == D3DTOP_DISABLE, "stages");

  constexpr usize kCoordinates = 10U;
  checker.check(stages.back()[kCoordinates] == caps::kTextureStageCount - 1U, "coordinates");

  dakt::array<D3D9SamplerState, kD3D9SamplerCount> samplers = {};
  setDefaultSamplerStates(samplers);
  checker.check(samplers.back()[D3DSAMP_ADDRESSU]
                  == D3DTADDRESS_WRAP
                  && samplers.back()[D3DSAMP_MAXANISOTROPY]
                  == 1U,
                "samplers");
}

/// @returns The public reference count of a texture
auto countOf(IDirect3DBaseTexture9* texture) -> ULONG {
  texture->AddRef();
  return texture->Release();
}

void checkTextureBinding(test::Checker& checker) {
  constexpr UINT             kSize = 4U;
  const DeviceSetup          Setup(fake::createDevice({}));

  Com<IDirect3DTexture9>     first;
  Com<IDirect3DCubeTexture9> second;
  checker.check(
    Setup->CreateTexture(kSize, kSize, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &first, nullptr)
      == D3D_OK
      && Setup->CreateCubeTexture(kSize, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &second, nullptr)
      == D3D_OK,
    "textures");
  checker.check(Setup->getLosableCounter() == 2U, "both are alive");

  D3D9TextureBinding binding;
  binding.set(first.ptr());
  checker.check(countOf(first.ptr()) == 1U, "the application does not see the reference");
  first = nullptr;
  checker.check(Setup->getLosableCounter() == 2U, "the binding keeps the texture");
  binding.set(binding.get());
  checker.check(Setup->getLosableCounter() == 2U, "also if it is set again");
  binding.set(second.ptr());
  checker.check(Setup->getLosableCounter() == 1U, "the first one is gone");
  binding.set(nullptr);
  checker.check(binding.get() == nullptr && countOf(second.ptr()) == 1U, "nothing is bound");
}

auto run() -> int {
  test::Checker checker;

  checkItems(checker);
  checkInitialState(checker);
  checkConstants(checker);
  checkSamplerInfo(checker);
  checkDefaults(checker);

  fake::install();
  fake::reset();
  checkTextureBinding(checker);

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
