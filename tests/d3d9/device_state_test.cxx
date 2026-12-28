/// @file device_state_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks every setter and getter of the Direct3D 9 device, and what they make dirty
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <bit>
#include <cstdlib>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/constant_set.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/fixed_function_state.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/spec_data.hxx>
#include <d3d9/state.hxx>
#include <d3d9/util.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <util/bit.hxx>
#include <util/matrix.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using enum D3D9DeviceDirtyFlag;

namespace fake = test::fake::cmd;
namespace sm3  = dxbc_spv::sm3;

using sm3::OpCode;
using sm3::RegisterType;
using sm3::SemanticUsage;
using sm3::test::Bytecode;
using sm3::test::makeDst;
using sm3::test::makeSemantic;
using sm3::test::makeSrc;
using test::DeviceSetup;
using test::d3d9::Access;
using Flags                = D3D9DeviceDirtyFlags;

constexpr Flags   kNothing = {};
constexpr uint32t kModel3  = 3U;
/// No value of any state, so a getter that leaves its output alone is noticed
constexpr DWORD kUnset     = 0xDEAD'BEEFU;

/// @brief Creates a device of the backend with frontend options
auto createDevice(const char* config) -> Rc<SwvkDevice> {
  // Describes the physical device, which the second instance finds as well
  const Rc<SwvkDevice> First = fake::createDevice({});
  ::SetEnvironmentVariableA("SWVK_CONFIG", config);

  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &fake::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

auto renderState(uint32t index) -> D3DRENDERSTATETYPE {
  return dakt::bit_cast<D3DRENDERSTATETYPE>(index);
}

auto samplerState(uint32t index) -> D3DSAMPLERSTATETYPE {
  return dakt::bit_cast<D3DSAMPLERSTATETYPE>(index);
}

auto stageState(uint32t index) -> D3DTEXTURESTAGESTATETYPE {
  return dakt::bit_cast<D3DTEXTURESTAGESTATETYPE>(index);
}

auto fromFloat(float value) -> DWORD {
  return dakt::bit_cast<DWORD>(value);
}

/// @returns What a render state makes dirty if it changes from 1 to 0 without anything bound
auto expectedFlags(D3DRENDERSTATETYPE state) -> Flags {
  switch (state) {
    case D3DRS_SEPARATEALPHABLENDENABLE:
    case D3DRS_ALPHABLENDENABLE:
    case D3DRS_BLENDOP:
    case D3DRS_BLENDOPALPHA:
    case D3DRS_DESTBLEND:
    case D3DRS_DESTBLENDALPHA:
    case D3DRS_SRCBLEND:
    case D3DRS_SRCBLENDALPHA:
    case D3DRS_COLORWRITEENABLE:
    case D3DRS_COLORWRITEENABLE1:
    case D3DRS_COLORWRITEENABLE2:
    case D3DRS_COLORWRITEENABLE3       : return kBlendState;
    case D3DRS_ALPHATESTENABLE         :
    case D3DRS_ALPHAFUNC               : return kAlphaTestState;
    case D3DRS_ZENABLE                 :
    case D3DRS_ZWRITEENABLE            :
    case D3DRS_ZFUNC                   :
    case D3DRS_STENCILENABLE           :
    case D3DRS_TWOSIDEDSTENCILMODE     :
    case D3DRS_STENCILFAIL             :
    case D3DRS_STENCILZFAIL            :
    case D3DRS_STENCILPASS             :
    case D3DRS_STENCILFUNC             :
    case D3DRS_CCW_STENCILFAIL         :
    case D3DRS_CCW_STENCILZFAIL        :
    case D3DRS_CCW_STENCILPASS         :
    case D3DRS_CCW_STENCILFUNC         :
    case D3DRS_STENCILMASK             :
    case D3DRS_STENCILWRITEMASK        : return kDepthStencilState;
    case D3DRS_STENCILREF              : return kStencilBits;
    case D3DRS_SCISSORTESTENABLE       : return kViewportScissor;
    case D3DRS_SRGBWRITEENABLE         : return kFramebuffer;
    case D3DRS_DEPTHBIAS               :
    case D3DRS_SLOPESCALEDEPTHBIAS     : return kDepthBias;
    case D3DRS_CULLMODE                :
    case D3DRS_FILLMODE                :
    case D3DRS_SHADEMODE               :
    case D3DRS_MULTISAMPLEANTIALIAS    : return kRasterizerState;
    case D3DRS_CLIPPLANEENABLE         : return {kClipPlanes, kFfVertexData};
    case D3DRS_ALPHAREF                : return kPushDataShared;
    case D3DRS_TEXTUREFACTOR           : return kPushDataFfps;
    case D3DRS_DIFFUSEMATERIALSOURCE   :
    case D3DRS_AMBIENTMATERIALSOURCE   :
    case D3DRS_SPECULARMATERIALSOURCE  :
    case D3DRS_EMISSIVEMATERIALSOURCE  :
    case D3DRS_COLORVERTEX             :
    case D3DRS_LIGHTING                :
    case D3DRS_NORMALIZENORMALS        :
    case D3DRS_LOCALVIEWER             :
    case D3DRS_AMBIENT                 :
    case D3DRS_RANGEFOGENABLE          :
    case D3DRS_TWEENFACTOR             :
    case D3DRS_VERTEXBLEND             :
    case D3DRS_INDEXEDVERTEXBLENDENABLE: return kFfVertexData;
    case D3DRS_SPECULARENABLE          : return kSpecializationEntries;
    case D3DRS_FOGENABLE               :
    case D3DRS_FOGVERTEXMODE           :
    case D3DRS_FOGTABLEMODE            :
    case D3DRS_FOGCOLOR                :
    case D3DRS_FOGSTART                :
    case D3DRS_FOGEND                  :
    case D3DRS_FOGDENSITY              : return kFog;
    case D3DRS_POINTSIZE               :
    case D3DRS_POINTSIZE_MIN           :
    case D3DRS_POINTSIZE_MAX           : return kPushDataVs;
    case D3DRS_POINTSCALE_A            :
    case D3DRS_POINTSCALE_B            :
    case D3DRS_POINTSCALE_C            : return kPointScale;
    default                            : return {};
  }
}

void checkRenderStates(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr uint32t kFirstInvalid = 1U;
  constexpr uint32t kLastInvalid  = 6U;
  constexpr uint32t kFirstPlain   = 210U;

  for (uint32t i = 0U; i < kD3D9RenderStateCount; i++) {
    const D3DRENDERSTATETYPE State  = renderState(i);
    const bool               bValid = i < kFirstInvalid || i > kLastInvalid;
    // They can be written, but always read as 0
    const bool bReads               = bValid && i != 0U && i < kFirstPlain;
    DWORD      value                = kUnset;

    // From any value to 1, and then to 0
    checker.check(setup->SetRenderState(State, 1U) == D3D_OK, "every render state can be set");
    checker.check(setup->GetRenderState(State, &value) == (bValid ? D3D_OK : D3DERR_INVALIDCALL),
                  "only valid ones can be read");
    checker.check(value == (bValid ? DWORD{bReads} : kUnset), "the value that was set");

    access.dirty().clrAll();
    checker.check(setup->SetRenderState(State, 1U) == D3D_OK && access.takeDirty() == kNothing,
                  "nothing is dirty after the same value");

    checker.check(setup->SetRenderState(State, 0U) == D3D_OK, "reset");
    checker.check(access.takeDirty() == expectedFlags(State), "what a render state makes dirty");
    checker.check(setup->GetRenderState(State, nullptr) == D3DERR_INVALIDCALL, "no output");
  }

  for (const uint32t Index : {uint32t{kD3D9RenderStateCount}, 0xFFFF'FFFFU}) {
    DWORD value = kUnset;
    checker.check(setup->SetRenderState(renderState(Index), 1U) == D3D_OK, "writes are ignored");
    checker.check(setup->GetRenderState(renderState(Index), &value) == D3DERR_INVALIDCALL,
                  "reads are not");
  }

  // Only a change between zero and anything else counts for these
  constexpr DWORD kTwo = 2U;

  for (const D3DRENDERSTATETYPE State : {D3DRS_STENCILENABLE, D3DRS_ZENABLE, D3DRS_ZWRITEENABLE}) {
    setup->SetRenderState(State, 1U);
    access.dirty().clrAll();
    setup->SetRenderState(State, kTwo);
    checker.check(access.takeDirty() == kNothing, "still turned on");
  }
}

void checkPushedStates(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr DWORD kReference = 0x1C0U;
  constexpr DWORD kFactor    = 0x1234'5678U;

  setup->SetRenderState(D3DRS_ALPHAREF, kReference);
  checker.check(access.pushData().shared.alphaRef == static_cast<uint8t>(kReference),
                "the lowest byte of the alpha reference");

  setup->SetRenderState(D3DRS_TEXTUREFACTOR, kFactor);
  checker.check(access.pushData().ffps.textureFactor == kFactor, "texture factor");

  struct Case {
      float   size;
      uint16t encoded;
  };

  constexpr float kQuietNan = dakt::numeric_limits<float>::quiet_NaN();

  for (const auto& [Size, Encoded] : dakt::to_array<Case>({
        {     .size = 1.0F,      .encoded = 8U},
        {     .size = 2.5F,     .encoded = 20U},
        {    .size = -1.0F,      .encoded = 0U},
        {.size = 8191.875F, .encoded = 65'535U},
        {   .size = 1.0e9F, .encoded = 65'535U},
  })) {
    setup->SetRenderState(D3DRS_POINTSIZE, fromFloat(Size));
    setup->SetRenderState(D3DRS_POINTSIZE_MIN, fromFloat(Size));
    setup->SetRenderState(D3DRS_POINTSIZE_MAX, fromFloat(Size));

    const D3D9VsPushData& data = access.pushData().vs;
    checker.check(
      data.pointSize == Encoded && data.pointSizeMin == Encoded && data.pointSizeMax == Encoded,
      "point sizes in eighths of a pixel");
  }

  checker.check(setup->SetRenderState(D3DRS_POINTSIZE_MIN, fromFloat(kQuietNan)) == D3D_OK,
                "not a number");
}

void checkSamplers(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr uint32t kSamplerLimit = D3DVERTEXTEXTURESAMPLER3 + 2U;

  access.dirty().clrAll();

  for (uint32t sampler = 0U; sampler < kSamplerLimit; sampler++) {
    const bool bValid = sampler
                        < caps::kMaxTexturesPs
                        || (sampler >= D3DDMAPSAMPLER && sampler <= D3DVERTEXTEXTURESAMPLER3);

    // The states from 1 on, and one more that does not exist
    for (uint32t type = 1U; type <= kD3D9SamplerStateCount; type++) {
      const D3DSAMPLERSTATETYPE State     = samplerState(type);
      const bool                bExists   = bValid && type < kD3D9SamplerStateCount;
      const DWORD               dwValue   = (sampler << bit::kBitsPerByte) + type;
      const uint32t             Bit       = bExists ? 1U << remapSamplerState(sampler) : 0U;
      DWORD                     value     = kUnset;

      access.textures().samplerStateDirty = 0U;
      checker.check(setup->SetSamplerState(sampler, State, dwValue) == D3D_OK, "never fails");
      checker.check(access.textures().samplerStateDirty == Bit, "only this sampler is dirty");
      checker.check(setup->GetSamplerState(sampler, State, &value) == D3D_OK, "nor does this");
      checker.check(value == (bExists ? dwValue : 0U), "invalid ones read as 0");

      access.textures().samplerStateDirty = 0U;
      setup->SetSamplerState(sampler, State, dwValue);
      checker.check(access.textures().samplerStateDirty == 0U, "the same value again");
    }
  }

  checker.check(setup->GetSamplerState(0U, D3DSAMP_ADDRESSU, nullptr) == D3DERR_INVALIDCALL,
                "no output");
  checker.check(access.takeDirty() == kNothing, "samplers have their own flags");
}

/// @returns What a texture stage state makes dirty
auto expectedFlags(D3DTEXTURESTAGESTATETYPE type) -> Flags {
  switch (type) {
    case D3DTSS_COLOROP:
    case D3DTSS_COLORARG0:
    case D3DTSS_COLORARG1:
    case D3DTSS_COLORARG2:
    case D3DTSS_ALPHAOP:
    case D3DTSS_ALPHAARG0:
    case D3DTSS_ALPHAARG1:
    case D3DTSS_ALPHAARG2:
    case D3DTSS_RESULTARG            : return kFfPixelShader;
    case D3DTSS_TEXCOORDINDEX        : return kFfVertexData;
    case D3DTSS_TEXTURETRANSFORMFLAGS: return {kFfVertexData, kFfPixelShader};
    case D3DTSS_BUMPENVMAT00         :
    case D3DTSS_BUMPENVMAT01         :
    case D3DTSS_BUMPENVMAT10         :
    case D3DTSS_BUMPENVMAT11         :
    case D3DTSS_BUMPENVLSCALE        :
    case D3DTSS_BUMPENVLOFFSET       :
    case D3DTSS_CONSTANT             : return kSharedPixelShaderData;
    default                          : return {};
  }
}

void checkTextureStages(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr DWORD   kBase       = 100U;
  constexpr uint32t kStateCount = kD3D9TextureStageStateCount;

  for (uint32t stage = 0U; stage < caps::kTextureStageCount; stage++) {
    for (uint32t type = 1U; type <= kStateCount; type++) {
      DWORD value = kUnset;

      access.dirty().clrAll();
      checker.check(setup->SetTextureStageState(stage, stageState(type), kBase + type) == D3D_OK,
                    "a state of a stage");
      checker.check(access.takeDirty() == expectedFlags(stageState(type)),
                    "what a stage makes dirty");
      setup->SetTextureStageState(stage, stageState(type), kBase + type);
      checker.check(access.takeDirty() == kNothing, "the same value again");
      checker.check(setup->GetTextureStageState(stage, stageState(type), &value)
                      == D3D_OK
                      && value
                      == kBase
                      + type,
                    "the value that was set");
    }
  }

  // Values above the last one stand for the last one
  constexpr DWORD   kValue    = 7U;
  constexpr uint32t kTooLarge = 257U;
  constexpr uint32t kLast     = caps::kTextureStageCount - 1U;
  DWORD             value     = kUnset;

  setup->SetTextureStageState(caps::kTextureStageCount, D3DTSS_COLOROP, kValue);
  setup->GetTextureStageState(kLast, D3DTSS_COLOROP, &value);
  checker.check(value == kValue, "a stage that does not exist");

  for (const uint32t Type : {0U, kStateCount + 1U, kTooLarge}) {
    setup->SetTextureStageState(0U, stageState(Type), kValue + Type);
    setup->GetTextureStageState(0U, D3DTSS_CONSTANT, &value);
    checker.check(value == kValue + Type, "a state that does not exist");
  }

  checker.check(setup->GetTextureStageState(0U, D3DTSS_COLOROP, nullptr) == D3DERR_INVALIDCALL,
                "no output");

  setup->SetTextureStageState(1U, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_PROJECTED);
  checker.check(access.textures().projected == 0b10U, "projection");
  setup->SetTextureStageState(1U, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2);
  checker.check(access.textures().projected == 0U, "no projection");
  access.dirty().clrAll();
}

void checkTransforms(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr uint32t kLastWorld = 255U;

  struct Case {
      D3DTRANSFORMSTATETYPE state;
      Flags                 set;
      Flags                 multiplied;
  };

  constexpr float kScale = 2.0F;
  const auto      Scale  = dakt::bit_cast<D3DMATRIX>(Matrix4(kScale));

  for (const Case& entry : dakt::to_array<Case>({
        {                  .state      = D3DTS_VIEW,
         .set        = {kFfVertexData, kFfVertexBlend},
         .multiplied = {kFfVertexData, kFfVertexBlend}                                                        },
        {                 .state = D3DTS_PROJECTION, .set = {kFfVertexData, kFog}, .multiplied = kFfVertexData},
        {                   .state = D3DTS_TEXTURE0,         .set = kFfVertexData, .multiplied = kFfVertexData},
        {                   .state = D3DTS_TEXTURE7,         .set = kFfVertexData, .multiplied = kFfVertexData},
        {        .state      = worldMatrixState(0U),
         .set        = {kFfVertexData, kFfVertexBlend},
         .multiplied = {kFfVertexData, kFfVertexBlend}                                                        },
        {.state      = worldMatrixState(kLastWorld),
         .set        = {kFfVertexData, kFfVertexBlend},
         .multiplied = {kFfVertexData, kFfVertexBlend}                                                        },
  })) {
    D3DMATRIX result = {};

    access.dirty().clrAll();
    checker.check(setup->SetTransform(entry.state, &Scale) == D3D_OK, "set");
    checker.check(access.takeDirty() == entry.set, "what a transform makes dirty");
    checker.check(setup->MultiplyTransform(entry.state, &Scale) == D3D_OK, "multiply");
    checker.check(access.takeDirty() == entry.multiplied, "what a product makes dirty");
    checker.check(setup->GetTransform(entry.state, &result) == D3D_OK, "get");
    checker.check(convertMatrix(&result) == Matrix4(kScale * kScale), "the product");

    checker.check(setup->SetTransform(entry.state, nullptr) == D3D_OK, "without a matrix");
    setup->GetTransform(entry.state, &result);
    checker.check(convertMatrix(&result) == Matrix4(), "the identity");
    checker.check(setup->GetTransform(entry.state, nullptr) == D3DERR_INVALIDCALL, "no output");
  }

  constexpr uint32t kBeforeTextures = 5U;
  constexpr uint32t kBehindWorld    = 512U;

  access.dirty().clrAll();

  for (const uint32t State : {0U, kBeforeTextures, kBehindWorld}) {
    const auto Type   = dakt::bit_cast<D3DTRANSFORMSTATETYPE>(State);
    D3DMATRIX  result = {};
    checker.check(setup->SetTransform(Type, &Scale)
                    == D3DERR_INVALIDCALL
                    && setup->MultiplyTransform(Type, &Scale)
                    == D3DERR_INVALIDCALL
                    && setup->GetTransform(Type, &result)
                    == D3DERR_INVALIDCALL,
                  "a transform that does not exist");
  }

  checker.check(access.takeDirty() == kNothing, "errors change nothing");
}

void checkViewport(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr Flags        kExpected = {kViewportScissor, kFfViewport, kPointScale};
  constexpr float        kMinRange = 0.001F;
  constexpr DWORD        kWidth    = 640U;
  constexpr DWORD        kHeight   = 480U;
  constexpr float        kHalf     = 0.5F;

  constexpr D3DVIEWPORT9 kNormal   = {
   .X = 1U, .Y = 2U, .Width = kWidth, .Height = kHeight, .MinZ = 0.0F, .MaxZ = 1.0F};

  D3DVIEWPORT9 result = {};
  checker.check(setup->SetViewport(&kNormal) == D3D_OK && access.takeDirty() == kExpected, "set");
  checker.check(setup->GetViewport(&result) == D3D_OK && result == kNormal, "get");
  checker.check(setup->SetViewport(&kNormal) == D3D_OK && access.takeDirty() == kNothing, "again");

  // The game does this for its interface
  D3DVIEWPORT9 empty = kNormal;
  empty.MinZ         = kHalf;
  empty.MaxZ         = kHalf;
  setup->SetViewport(&empty);
  setup->GetViewport(&result);
  checker.check(result.MinZ == kHalf && result.MaxZ == kHalf + kMinRange, "never an empty range");

  checker.check(setup->SetViewport(nullptr)
                  == D3DERR_INVALIDCALL
                  && setup->GetViewport(nullptr)
                  == D3DERR_INVALIDCALL,
                "no viewport");

  constexpr RECT kRect = {.left = 1, .top = 2, .right = 3, .bottom = 4};
  RECT           rect  = {};
  access.dirty().clrAll();
  checker.check(setup->SetScissorRect(&kRect) == D3D_OK && access.takeDirty() == kViewportScissor,
                "set the scissor");
  checker.check(setup->GetScissorRect(&rect) == D3D_OK && rect == kRect, "get the scissor");
  setup->SetScissorRect(&kRect);
  checker.check(access.takeDirty() == kNothing, "the same scissor again");
  checker.check(setup->SetScissorRect(nullptr)
                  == D3DERR_INVALIDCALL
                  && setup->GetScissorRect(nullptr)
                  == D3DERR_INVALIDCALL,
                "no scissor");
}

void checkLights(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr DWORD kIndex   = 5U;
  constexpr DWORD kOther   = 9U;
  constexpr BOOL  kEnabled = 128;
  constexpr float kRange   = 12.0F;

  D3DLIGHT9       light    = kDefaultLight;
  light.Range              = kRange;
  D3DLIGHT9 result         = kDefaultLight;
  BOOL      enabled        = TRUE;

  checker.check(setup->GetLight(kIndex, &result) == D3DERR_INVALIDCALL, "never set");
  checker.check(setup->SetLight(kIndex, &light) == D3D_OK && access.takeDirty() == kNothing,
                "a light that is off");
  checker.check(setup->GetLight(kIndex, &result) == D3D_OK && result.Range == kRange, "get");
  checker.check(setup->GetLight(kIndex - 1U, &result) == D3DERR_INVALIDCALL, "a gap");
  checker.check(setup->GetLightEnable(kIndex, &enabled) == D3D_OK && enabled == FALSE, "off");

  checker.check(setup->LightEnable(kIndex, TRUE) == D3D_OK && access.takeDirty() == kFfVertexData,
                "turn on");
  checker.check(setup->LightEnable(kIndex, TRUE) == D3D_OK && access.takeDirty() == kNothing,
                "again");
  checker.check(setup->GetLightEnable(kIndex, &enabled) == D3D_OK && enabled == kEnabled, "on");
  setup->SetLight(kIndex, &light);
  checker.check(access.takeDirty() == kFfVertexData, "a light that is on");

  checker.check(
    setup->LightEnable(kOther, TRUE) == D3D_OK && setup->GetLight(kOther, &result) == D3D_OK,
    "without setting it first");
  checker.check(result.Type == D3DLIGHT_DIRECTIONAL && result.Direction.z == 1.0F, "the default");

  checker.check(setup->SetLight(0U, nullptr)
                  == D3DERR_INVALIDCALL
                  && setup->GetLight(kIndex, nullptr)
                  == D3DERR_INVALIDCALL
                  && setup->GetLightEnable(kIndex, nullptr)
                  == D3DERR_INVALIDCALL
                  && setup->GetLightEnable(kOther + 1U, &enabled)
                  == D3DERR_INVALIDCALL,
                "invalid calls");

  D3DMATERIAL9 material = {};
  material.Power        = kRange;
  D3DMATERIAL9 current  = {};
  access.dirty().clrAll();
  checker.check(setup->SetMaterial(&material) == D3D_OK && access.takeDirty() == kFfVertexData,
                "material");
  checker.check(setup->GetMaterial(&current) == D3D_OK && current.Power == kRange, "get it");
  checker.check(setup->SetMaterial(nullptr)
                  == D3DERR_INVALIDCALL
                  && setup->GetMaterial(nullptr)
                  == D3DERR_INVALIDCALL,
                "no material");
}

void checkClipPlanes(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  using Plane              = dakt::array<float, 4>;
  constexpr Plane   kPlane = {1.0F, 2.0F, 3.0F, 4.0F};
  constexpr uint32t kLast  = caps::kMaxClipPlanes - 1U;
  constexpr uint32t kHuge  = 1'000U;
  constexpr DWORD   kThird = 0b100U;

  Plane             result = {};

  setup->SetRenderState(D3DRS_CLIPPLANEENABLE, kThird);
  access.dirty().clrAll();

  for (uint32t i = 0U; i < caps::kMaxClipPlanes; i++) {
    const Flags Expected = (kThird & (1U << i)) != 0U ? Flags(kClipPlanes) : kNothing;
    checker.check(setup->SetClipPlane(i, kPlane.data()) == D3D_OK, "set");
    checker.check(access.takeDirty() == Expected, "only if it is enabled");
    checker.check(setup->GetClipPlane(i, result.data()) == D3D_OK && result == kPlane, "get");
    setup->SetClipPlane(i, kPlane.data());
    checker.check(access.takeDirty() == kNothing, "the same plane again");
  }

  constexpr Plane kOther = {5.0F, 0.0F, 0.0F, 0.0F};
  setup->SetClipPlane(kHuge, kOther.data());
  setup->GetClipPlane(kLast, result.data());
  checker.check(result == kOther, "the last one stands for all above");
  checker.check(setup->SetClipPlane(0U, nullptr)
                  == D3DERR_INVALIDCALL
                  && setup->GetClipPlane(0U, nullptr)
                  == D3DERR_INVALIDCALL,
                "no plane");

  // As a draw does it
  setup->SetRenderState(D3DRS_CLIPPLANEENABLE, kThird | 1U);
  access.dirty().set(kClipPlanes);
  access.updateClipPlanes();
  checker.check(access.specData().clipPlaneCount == 2U, "two planes");
  checker.check(!access.dirty().test(kClipPlanes) && access.dirty().test(kSpecializationEntries),
                "the number is a specialization constant");
  setup->SetRenderState(D3DRS_CLIPPLANEENABLE, 0U);
  access.dirty().clrAll();
}

void checkOtherStates(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr float kSegments = 2.5F;
  constexpr UINT  kPalette  = 70'000U;

  access.dirty().clrAll();

  checker.check(setup->GetNPatchMode() == 0.0F, "no patches");
  checker.check(setup->SetNPatchMode(kSegments) == D3D_OK && setup->GetNPatchMode() == kSegments,
                "patches");

  checker.check(setup->SetSoftwareVertexProcessing(FALSE) == D3D_OK, "hardware only");
  checker.check(setup->SetSoftwareVertexProcessing(TRUE) == D3DERR_INVALIDCALL, "no software");
  checker.check(setup->GetSoftwareVertexProcessing() == FALSE, "still none");

  D3DCLIPSTATUS9 status = {};
  checker.check(setup->GetClipStatus(&status)
                  == D3D_OK
                  && status.ClipUnion
                  == 0U
                  && status.ClipIntersection
                  == ~0U,
                "initial clip status");
  status.ClipUnion      = D3DCS_LEFT;
  D3DCLIPSTATUS9 result = {};
  checker.check(setup->SetClipStatus(&status)
                  == D3D_OK
                  && setup->GetClipStatus(&result)
                  == D3D_OK
                  && result.ClipUnion
                  == D3DCS_LEFT,
                "clip status");
  checker.check(setup->SetClipStatus(nullptr)
                  == D3DERR_INVALIDCALL
                  && setup->GetClipStatus(nullptr)
                  == D3DERR_INVALIDCALL,
                "no clip status");

  D3D9Palette palette  = {};
  palette.back().peRed = 1U;
  D3D9Palette current  = {};
  checker.check(setup->GetPaletteEntries(kPalette, current.data()) == D3DERR_INVALIDCALL,
                "a palette that was never set");
  checker.check(setup->SetPaletteEntries(kPalette, palette.data())
                  == D3D_OK
                  && setup->GetPaletteEntries(kPalette, current.data())
                  == D3D_OK
                  && current.back().peRed
                  == 1U,
                "palette");
  checker.check(setup->SetPaletteEntries(0U, nullptr)
                  == D3DERR_INVALIDCALL
                  && setup->GetPaletteEntries(kPalette, nullptr)
                  == D3DERR_INVALIDCALL,
                "no palette");

  UINT number = 0U;
  checker.check(setup->SetCurrentTexturePalette(kPalette)
                  == D3D_OK
                  && setup->GetCurrentTexturePalette(&number)
                  == D3D_OK
                  && number
                  == kPalette
                  && setup->GetCurrentTexturePalette(nullptr)
                  == D3DERR_INVALIDCALL,
                "current palette");

  checker.check(access.takeDirty() == kNothing, "nothing of this reaches the backend");
}

void checkStreams(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr UINT              kSize   = 256U;
  constexpr UINT              kStride = 24U;
  constexpr UINT              kOffset = 48U;
  constexpr UINT              kStream = 3U;

  const Com<D3D9VertexBuffer> Buffer  = setup.createBuffer(kSize, D3DUSAGE_WRITEONLY);

  IDirect3DVertexBuffer9*     pResult = nullptr;
  UINT                        offset  = 0U;
  UINT                        stride  = 0U;

  checker.check(setup->SetStreamSource(kStream, Buffer.ptr(), kOffset, kStride) == D3D_OK, "set");
  checker.check(access.streams().bound == 1U << kStream, "bound");
  checker.check(setup->GetStreamSource(kStream, &pResult, &offset, &stride)
                  == D3D_OK
                  && pResult
                  == Buffer.ptr()
                  && offset
                  == kOffset
                  && stride
                  == kStride,
                "get");

  Com<IDirect3DVertexBuffer9> reference;
  *&reference = pResult;

  checker.check(setup->SetStreamSource(caps::kMaxStreams, nullptr, 0U, 0U) == D3DERR_INVALIDCALL,
                "a stream that does not exist");
  checker.check(setup->GetStreamSource(kStream, &pResult, nullptr, &stride)
                  == D3DERR_INVALIDCALL
                  && pResult
                  == nullptr
                  && stride
                  == 0U,
                "outputs are cleared after an error");

  checker.check(setup->SetStreamSource(kStream, nullptr, kOffset, kStride) == D3D_OK, "unbind");
  checker.check(setup->GetStreamSource(kStream, &pResult, &offset, &stride)
                  == D3D_OK
                  && pResult
                  == nullptr
                  && offset
                  == 0U
                  && access.streams().bound
                  == 0U,
                "nothing is bound");

  access.dirty().clrAll();

  struct Case {
      UINT    stream;
      UINT    setting;
      HRESULT result;
      Flags   dirty;
  };

  constexpr UINT kIndexed   = D3DSTREAMSOURCE_INDEXEDDATA;
  constexpr UINT kInstanced = D3DSTREAMSOURCE_INSTANCEDATA;

  for (const Case& entry : dakt::to_array<Case>({
        {               .stream = 0U,.setting = 0U,.result = D3DERR_INVALIDCALL,.dirty = {}                                                                                               },
        {               .stream = 0U, .setting = kInstanced | 1U, .result = D3DERR_INVALIDCALL,           .dirty = {}},
        {              .stream  = 1U,
         .setting = kInstanced | kIndexed | 1U,
         .result  = D3DERR_INVALIDCALL,
         .dirty   = {}                                                                                               },
        {.stream = caps::kMaxStreams,              .setting = 1U, .result = D3DERR_INVALIDCALL,           .dirty = {}},
        {               .stream = 0U,   .setting = kIndexed | 4U,             .result = D3D_OK,           .dirty = {}},
        {               .stream = 1U, .setting = kInstanced | 1U,             .result = D3D_OK, .dirty = kInputLayout},
        {               .stream = 1U, .setting = kInstanced | 1U,             .result = D3D_OK,           .dirty = {}},
        {               .stream = 1U,              .setting = 1U,             .result = D3D_OK, .dirty = kInputLayout},
        {               .stream = 0U,              .setting = 1U,             .result = D3D_OK,           .dirty = {}},
  })) {
    checker.check(setup->SetStreamSourceFreq(entry.stream, entry.setting) == entry.result,
                  "stream frequency");
    checker.check(access.takeDirty() == entry.dirty, "what it makes dirty");

    if (entry.result == D3D_OK) {
      UINT setting = 0U;
      checker.check(
        setup->GetStreamSourceFreq(entry.stream, &setting) == D3D_OK && setting == entry.setting,
        "get the frequency");
      checker.check((access.streams().instanced != 0U) == ((entry.setting & kInstanced) != 0U),
                    "instancing");
    }
  }

  checker.check(setup->GetStreamSourceFreq(0U, nullptr) == D3DERR_INVALIDCALL, "no output");

  const auto Indices = setup.createBuffer<D3D9IndexBuffer>({.type   = D3DRTYPE_INDEXBUFFER,
                                                            .size   = kSize,
                                                            .usage  = 0U,
                                                            .format = D3D9Format::kIndex16,
                                                            .pool   = D3DPOOL_DEFAULT});
  Com<IDirect3DIndexBuffer9> indices;
  checker.check(setup->SetIndices(Indices.ptr())
                  == D3D_OK
                  && setup->GetIndices(&indices)
                  == D3D_OK
                  && indices.ptr()
                  == Indices.ptr(),
                "indices");
  checker.check(setup->GetIndices(nullptr) == D3DERR_INVALIDCALL, "no output");
  setup->SetIndices(nullptr);
}

/// @returns A shader that copies a constant to its first output
/// @param defined Index of a constant that the shader defines, or -1
auto makeShader(sm3::ShaderType type, uint32t major, uint32t minor, int32t defined) -> Bytecode {
  constexpr uint32t kOutput = 0U;
  const bool        bVertex = type == sm3::ShaderType::kVertex;
  Bytecode          code(type, major, minor);

  if (defined >= 0) {
    code.add(OpCode::kDef,
             {makeDst(RegisterType::kConst, static_cast<uint32t>(defined)), 0U, 0U, 0U, 0U});
  }

  if (bVertex && major == kModel3) {
    code.add(OpCode::kDcl,
             {makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kOutput, 0U)});
  }

  const uint32t Target =
    bVertex ? makeDst(major == kModel3 ? RegisterType::kOutput : RegisterType::kRasterizerOut, 0U)
            : makeDst(RegisterType::kColorOut, kOutput);
  code.add(OpCode::kMov, {Target, makeSrc(RegisterType::kConst, 0U)});
  return code.end();
}

auto functionOf(const Bytecode& code) -> const DWORD* {
  return static_cast<const DWORD*>(static_cast<const void*>(code.reader().getData().data()));
}

/// @returns Whether the device creates a shader
auto accepts(const DeviceSetup& setup, sm3::ShaderType type, const Bytecode& code) -> bool {
  if (type == sm3::ShaderType::kVertex) {
    Com<IDirect3DVertexShader9> shader;
    return setup->CreateVertexShader(functionOf(code), &shader) == D3D_OK && shader != nullptr;
  }

  Com<IDirect3DPixelShader9> shader;
  return setup->CreatePixelShader(functionOf(code), &shader) == D3D_OK && shader != nullptr;
}

void checkShaderCreation(test::Checker& checker, const DeviceSetup& setup) {
  using enum sm3::ShaderType;

  struct Case {
      sm3::ShaderType type;
      uint32t         major;
      uint32t         minor;
      int32t          defined;
      bool            valid;
  };

  // The last one is what the wireframe shaders of the game define
  for (const Case& entry : dakt::to_array<Case>({
        {.type = kVertex, .major = 3U, .minor = 0U,  .defined = -1,  .valid = true},
        {.type = kVertex, .major = 2U, .minor = 0U,  .defined = -1,  .valid = true},
        { .type = kPixel, .major = 3U, .minor = 0U,  .defined = -1,  .valid = true},
        { .type = kPixel, .major = 2U, .minor = 0U,  .defined = -1,  .valid = true},
        {.type = kVertex, .major = 3U, .minor = 0U, .defined = 255,  .valid = true},
        {.type = kVertex, .major = 3U, .minor = 0U, .defined = 256, .valid = false},
        { .type = kPixel, .major = 3U, .minor = 0U, .defined = 223,  .valid = true},
        { .type = kPixel, .major = 3U, .minor = 0U, .defined = 224, .valid = false},
        { .type = kPixel, .major = 2U, .minor = 0U,  .defined = 31,  .valid = true},
        { .type = kPixel, .major = 2U, .minor = 0U,  .defined = 32, .valid = false},
        {.type = kVertex, .major = 3U, .minor = 0U, .defined = 304, .valid = false},
  })) {
    checker.check(
      accepts(setup, entry.type, makeShader(entry.type, entry.major, entry.minor, entry.defined))
        == entry.valid,
      "limits of the shader models");
  }

  const Bytecode Vertex = makeShader(kVertex, kModel3, 0U, -1);
  const Bytecode Pixel  = makeShader(kPixel, kModel3, 0U, -1);
  checker.check(!accepts(setup, kPixel, Vertex) && !accepts(setup, kVertex, Pixel),
                "the wrong type");

  // An error only clears the output for pixel shaders
  auto* pVertexOutput = dakt::bit_cast<IDirect3DVertexShader9*>(uintptrt{kUnset});
  auto* pPixelOutput  = dakt::bit_cast<IDirect3DPixelShader9*>(uintptrt{kUnset});
  checker.check(setup->CreateVertexShader(nullptr, &pVertexOutput)
                  == D3DERR_INVALIDCALL
                  && pVertexOutput
                  != nullptr,
                "no vertex shader");
  checker.check(setup->CreatePixelShader(nullptr, &pPixelOutput)
                  == D3DERR_INVALIDCALL
                  && pPixelOutput
                  == nullptr,
                "no pixel shader");
  checker.check(setup->CreateVertexShader(functionOf(Vertex), nullptr)
                  == D3DERR_INVALIDCALL
                  && setup->CreatePixelShader(functionOf(Pixel), nullptr)
                  == D3DERR_INVALIDCALL,
                "no output");
}

void checkShaders(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr dakt::array<D3DVERTEXELEMENT9, 2> kElements = {
   {
    {.Stream     = 0U,
     .Offset     = 0U,
     .Type       = D3DDECLTYPE_FLOAT4,
     .Method     = 0U,
     .Usage      = D3DDECLUSAGE_POSITION,
     .UsageIndex = 0U},
    D3DDECL_END(),
    }
  };
  constexpr DWORD                  kTransformed = D3DFVF_XYZRHW | D3DFVF_TEX1;

  Com<IDirect3DVertexDeclaration9> decl;
  Com<IDirect3DVertexShader9>      vertex;
  Com<IDirect3DVertexShader9>      same;
  Com<IDirect3DPixelShader9>       pixel;

  // The definition does not change which constants of the application are used
  const Bytecode First  = makeShader(sm3::ShaderType::kVertex, kModel3, 0U, -1);
  const Bytecode Second = makeShader(sm3::ShaderType::kVertex, kModel3, 0U, 1);
  const Bytecode Pixel  = makeShader(sm3::ShaderType::kPixel, kModel3, 0U, -1);
  checker.check(setup->CreateVertexDeclaration(kElements.data(), &decl)
                  == D3D_OK
                  && setup->CreateVertexShader(functionOf(First), &vertex)
                  == D3D_OK
                  && setup->CreateVertexShader(functionOf(Second), &same)
                  == D3D_OK
                  && setup->CreatePixelShader(functionOf(Pixel), &pixel)
                  == D3D_OK,
                "create");

  D3D9ConstantSets& constants = access.constants(D3D9ShaderType::kVertexShader);
  constants.dirty             = false;
  access.dirty().clrAll();

  checker.check(setup->SetVertexDeclaration(decl.ptr())
                  == D3D_OK
                  && access.takeDirty()
                  == Flags(kFfVertexData, kInputLayout, kFog),
                "declaration");
  setup->SetVertexDeclaration(decl.ptr());
  checker.check(access.takeDirty() == kNothing, "the same declaration again");

  checker.check(setup->SetVertexShader(vertex.ptr())
                  == D3D_OK
                  && access.takeDirty()
                  == Flags(kInputLayout, kFog)
                  && constants.dirty,
                "a vertex shader with other constants");
  constants.dirty = false;
  setup->SetVertexShader(same.ptr());
  checker.check(!constants.dirty, "a vertex shader with the same constants");

  Com<IDirect3DVertexShader9> current;
  checker.check(setup->GetVertexShader(&current) == D3D_OK && current == same, "get");
  checker.check(setup->GetVertexShader(nullptr) == D3DERR_INVALIDCALL, "no output");

  // As the full-screen passes of the game
  access.dirty().clrAll();
  DWORD fvf = 0U;
  checker.check(setup->SetFVF(kTransformed)
                  == D3D_OK
                  && access.takeDirty()
                  == Flags(kFfVertexData, kInputLayout, kFog)
                  && setup->GetFVF(&fvf)
                  == D3D_OK
                  && fvf
                  == kTransformed,
                "transformed vertices");
  checker.check(setup->SetFVF(0U) == D3D_OK && access.takeDirty() == kNothing, "FVF 0");
  checker.check(setup->GetFVF(nullptr) == D3DERR_INVALIDCALL, "no output");

  checker.check(setup->SetPixelShader(pixel.ptr())
                  == D3D_OK
                  && access.takeDirty()
                  == kSpecializationEntries
                  && access.specData().psIsShaderModel3,
                "pixel shader");
  setup->SetPixelShader(nullptr);
  checker.check(access.takeDirty()
                  == Flags(kFfPixelShader, kSpecializationEntries)
                  && !access.specData().psIsShaderModel3,
                "fixed function");

  setup->SetVertexShader(nullptr);
  setup->SetVertexDeclaration(nullptr);
  Com<IDirect3DVertexDeclaration9> none;
  checker.check(setup->GetVertexDeclaration(&none) == D3D_OK && none == nullptr, "nothing is set");
  checker.check(setup->GetVertexDeclaration(nullptr) == D3DERR_INVALIDCALL, "no output");
  checker.check(setup->CreateVertexDeclaration(nullptr, &none)
                  == D3DERR_INVALIDCALL
                  && setup->CreateVertexDeclaration(kElements.data(), nullptr)
                  == D3DERR_INVALIDCALL,
                "invalid declarations");
}

/// @brief Checks ranges of one kind of constants
/// @param set Sets a range
/// @param get Gets a range
/// @param width Number of values for each constant
/// @param accepted Number of constants that can be set without an error
/// @param stored Number of constants that are stored
template <typename T, typename Set, typename Get>
void checkConstantRange(test::Checker& checker,
                        const Set&     set,
                        const Get&     get,
                        uint32t        width,
                        uint32t        accepted,
                        uint32t        stored) {
  constexpr T     kGuard = T{7};
  const usize     Count  = usize{width} * (stored + 1U);
  dakt::vector<T> values(Count, T{1});
  dakt::vector<T> result(Count, kGuard);

  checker.check(set(0U, values.data(), stored) == D3D_OK, "all constants");
  checker.check(get(0U, result.data(), stored) == D3D_OK, "get all constants");
  checker.check(result.front() == T{1} && result[(usize{width} * stored) - 1U] == T{1}, "values");
  checker.check(result.back() == kGuard, "nothing behind the last one is written");

  checker.check(set(accepted, values.data(), 0U) == D3D_OK, "nothing at the end");
  checker.check(set(accepted, values.data(), 1U) == D3DERR_INVALIDCALL, "behind the end");
  checker.check(set(0U, values.data(), accepted + 1U) == D3DERR_INVALIDCALL, "too many");
  checker.check(set(~0U, values.data(), 2U) == D3DERR_INVALIDCALL, "a range that overflows");
  checker.check(get(~0U, result.data(), 2U) == D3DERR_INVALIDCALL, "the same for the getter");
  checker.check(set(0U, nullptr, 1U) == D3DERR_INVALIDCALL, "no values");
  checker.check(get(0U, nullptr, 1U) == D3DERR_INVALIDCALL, "no output");
  checker.check(set(0U, nullptr, 0U) == D3D_OK, "no values are needed for nothing");

  // Only as many as shaders can access are stored
  values.assign(Count, T{});
  checker.check(set(stored - 1U, values.data(), accepted > stored ? 2U : 1U) == D3D_OK, "clamped");
  checker.check(set(accepted > stored ? stored : 0U, nullptr, accepted > stored ? 1U : 0U)
                  == D3D_OK,
                "above the last one, nothing is looked at");
  result.assign(Count, kGuard);
  get(stored - 1U, result.data(), 1U);
  checker.check(result.front() == T{} && result[width] == kGuard, "the last constant");
}

void checkConstants(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr uint32t kVectorSize = 4U;
  D3D9DeviceEx&     device      = *setup.device();

  checkConstantRange<float>(
    checker,
    [&device](UINT start, const float* data, UINT count) -> HRESULT {
      return device.SetVertexShaderConstantF(start, data, count);
    },
    [&device](UINT start, float* data, UINT count) -> HRESULT {
      return device.GetVertexShaderConstantF(start, data, count);
    },
    kVectorSize,
    caps::kMaxFloatConstantsSoftware,
    caps::kMaxFloatConstantsVs);
  checkConstantRange<int>(
    checker,
    [&device](UINT start, const int* data, UINT count) -> HRESULT {
      return device.SetVertexShaderConstantI(start, data, count);
    },
    [&device](UINT start, int* data, UINT count) -> HRESULT {
      return device.GetVertexShaderConstantI(start, data, count);
    },
    kVectorSize,
    caps::kMaxOtherConstantsSoftware,
    caps::kMaxOtherConstants);
  checkConstantRange<BOOL>(
    checker,
    [&device](UINT start, const BOOL* data, UINT count) -> HRESULT {
      return device.SetVertexShaderConstantB(start, data, count);
    },
    [&device](UINT start, BOOL* data, UINT count) -> HRESULT {
      return device.GetVertexShaderConstantB(start, data, count);
    },
    1U,
    caps::kMaxOtherConstantsSoftware,
    caps::kMaxOtherConstants);
  checkConstantRange<float>(
    checker,
    [&device](UINT start, const float* data, UINT count) -> HRESULT {
      return device.SetPixelShaderConstantF(start, data, count);
    },
    [&device](UINT start, float* data, UINT count) -> HRESULT {
      return device.GetPixelShaderConstantF(start, data, count);
    },
    kVectorSize,
    caps::kMaxSm3FloatConstantsPs,
    caps::kMaxSm3FloatConstantsPs);
  checkConstantRange<int>(
    checker,
    [&device](UINT start, const int* data, UINT count) -> HRESULT {
      return device.SetPixelShaderConstantI(start, data, count);
    },
    [&device](UINT start, int* data, UINT count) -> HRESULT {
      return device.GetPixelShaderConstantI(start, data, count);
    },
    kVectorSize,
    caps::kMaxOtherConstants,
    caps::kMaxOtherConstants);
  checkConstantRange<BOOL>(
    checker,
    [&device](UINT start, const BOOL* data, UINT count) -> HRESULT {
      return device.SetPixelShaderConstantB(start, data, count);
    },
    [&device](UINT start, BOOL* data, UINT count) -> HRESULT {
      return device.GetPixelShaderConstantB(start, data, count);
    },
    1U,
    caps::kMaxOtherConstants,
    caps::kMaxOtherConstants);

  // Only what the shader reads is dirty. This one reads c0.
  const Bytecode              Code = makeShader(sm3::ShaderType::kVertex, kModel3, 0U, -1);
  Com<IDirect3DVertexShader9> shader;
  setup->CreateVertexShader(functionOf(Code), &shader);
  setup->SetVertexShader(shader.ptr());

  constexpr dakt::array<float, 4> kValue    = {9.0F, 8.0F, 7.0F, 6.0F};
  D3D9ConstantSets&               constants = access.constants(D3D9ShaderType::kVertexShader);

  constants.dirty                           = false;
  setup->SetVertexShaderConstantF(1U, kValue.data(), 1U);
  checker.check(!constants.dirty, "a constant that the shader does not read");
  setup->SetVertexShaderConstantF(0U, kValue.data(), 1U);
  checker.check(constants.dirty, "one that it reads");
  constants.dirty = false;
  setup->SetVertexShaderConstantF(0U, kValue.data(), 1U);
  checker.check(!constants.dirty, "the same value again");
  setup->SetVertexShader(nullptr);
}

/// @brief Checks the render states that some drivers give a second meaning
void checkHacks(test::Checker& checker, const char* config, bool amd) {
  const DeviceSetup Setup(createDevice(config));
  const Access      State(Setup.device());

  constexpr auto    kOn     = static_cast<DWORD>(D3D9Format::kATOC);
  constexpr auto    kAmdOn  = static_cast<DWORD>(D3D9Format::kA2M1);
  constexpr auto    kAmdOff = static_cast<DWORD>(D3D9Format::kA2M0);
  constexpr UINT    kSize   = 16U;

  // Only a multisampled render target can use it
  Com<IDirect3DSurface9> target;
  checker.check(
    Setup->CreateRenderTarget(
      kSize, kSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_4_SAMPLES, 0U, FALSE, &target, nullptr)
      == D3D_OK
      && Setup->SetRenderTarget(0U, target.ptr())
      == D3D_OK,
    "multisampled render target");

  const D3DRENDERSTATETYPE Where = amd ? D3DRS_POINTSIZE : D3DRS_ADAPTIVETESS_Y;
  Setup->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
  State.dirty().clrAll();

  Setup->SetRenderState(Where, amd ? kAmdOn : kOn);
  checker.check(State.takeDirty() == Flags(kMultiSampleState, kAlphaTestState),
                "alpha to coverage replaces the alpha test");
  Setup->SetRenderState(Where, amd ? kAmdOff : 0U);
  checker.check(State.takeDirty() == Flags(kMultiSampleState, kAlphaTestState), "and back");

  // The other vendor's way is an ordinary value
  Setup->SetRenderState(amd ? D3DRS_ADAPTIVETESS_Y : D3DRS_POINTSIZE, amd ? kOn : kAmdOn);
  checker.check(State.takeDirty() == (amd ? kNothing : Flags(kPushDataVs)), "the wrong vendor");

  Setup->SetRenderState(D3DRS_ADAPTIVETESS_X, static_cast<DWORD>(D3D9Format::kNVDB));
  checker.check(State.takeDirty() == (amd ? kNothing : Flags(kDepthBounds)), "depth bounds");
  Setup->SetRenderState(D3DRS_ADAPTIVETESS_Z, fromFloat(1.0F));
  checker.check(State.takeDirty() == (amd ? kNothing : Flags(kDepthBounds)), "their minimum");
  Setup->SetRenderState(D3DRS_ADAPTIVETESS_X, 0U);
  checker.check(State.takeDirty() == (amd ? kNothing : Flags(kDepthBounds)), "off");
  Setup->SetRenderState(D3DRS_ADAPTIVETESS_W, fromFloat(1.0F));
  checker.check(State.takeDirty() == kNothing, "without the test");

  Setup->SetRenderState(D3DRS_POINTSIZE, static_cast<DWORD>(D3D9Format::kCENT));
  checker.check(State.takeDirty() == kNothing, "no point size");

  // RESZ without a depth buffer or a texture does nothing
  constexpr DWORD kResolve = 0x7FA0'5000U;
  Setup->SetRenderState(D3DRS_POINTSIZE, kResolve);
  checker.check(State.takeDirty() == (amd ? kNothing : Flags(kPushDataVs)), "nothing to resolve");

  Com<IDirect3DTexture9> memory;
  Com<IDirect3DSurface9> depth;
  checker.check(
    Setup->CreateTexture(kSize, kSize, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &memory, nullptr)
      == D3D_OK
      && Setup->CreateDepthStencilSurface(
        kSize, kSize, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0U, FALSE, &depth, nullptr)
      == D3D_OK,
    "a texture that the GPU cannot write to");
  Setup->SetTexture(0U, memory.ptr());
  Setup->SetDepthStencilSurface(depth.ptr());
  Setup->SetRenderState(D3DRS_POINTSIZE, 0U);
  Setup->SetRenderState(D3DRS_POINTSIZE, kResolve);
  Setup->flush();
}

/// @brief Binds a texture for reading and writing at once, as the depth of field of the game does
void checkHazards(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr UINT             kSize = 16U;

  Com<IDirect3DTexture9>     color;
  Com<IDirect3DTexture9>     depth;
  Com<IDirect3DSurface9>     colorLevel;
  Com<IDirect3DSurface9>     depthLevel;
  Com<IDirect3DPixelShader9> pixel;

  Bytecode                   code(sm3::ShaderType::kPixel, kModel3, 0U);
  code
    .add(OpCode::kDcl,
         {sm3::test::makeTextureType(sm3::TextureType::kTexture2D),
          makeDst(RegisterType::kSampler, 0U)})
    .add(OpCode::kTexLdl,
         {makeDst(RegisterType::kColorOut, 0U),
          makeSrc(RegisterType::kConst, 0U),
          makeSrc(RegisterType::kSampler, 0U)})
    .end();

  checker.check(
    setup->CreateTexture(
      kSize, kSize, 1U, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &color, nullptr)
      == D3D_OK
      && setup->CreateTexture(
        kSize, kSize, 1U, D3DUSAGE_DEPTHSTENCIL, D3DFMT_D24S8, D3DPOOL_DEFAULT, &depth, nullptr)
      == D3D_OK
      && color->GetSurfaceLevel(0U, &colorLevel)
      == D3D_OK
      && depth->GetSurfaceLevel(0U, &depthLevel)
      == D3D_OK
      && setup->CreatePixelShader(functionOf(code), &pixel)
      == D3D_OK,
    "create");

  setup->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED);
  setup->SetRenderState(D3DRS_ZENABLE, TRUE);
  setup->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
  setup->SetPixelShader(pixel.ptr());

  D3D9TextureSlotTracking& tracking = access.textures();
  D3DVIEWPORT9             viewport = {};

  checker.check(setup->SetRenderTarget(0U, colorLevel.ptr()) == D3D_OK, "render target");
  setup->GetViewport(&viewport);
  checker.check(viewport.Width == kSize && viewport.MaxZ == 1.0F, "resets the viewport");
  checker.check(access.targets().canBeSampled == 1U && tracking.hazardRt == 0U, "no hazard yet");

  setup->SetTexture(0U, color.ptr());
  checker.check(tracking.bound == 1U && tracking.rtUsage == 1U, "bound");
  checker.check(tracking.hazardRt == 1U && tracking.unresolvableHazardRt == 1U, "feedback loop");

  access.dirty().clrAll();
  setup->SetRenderState(D3DRS_COLORWRITEENABLE, 0U);
  checker.check(tracking.hazardRt == 1U && tracking.unresolvableHazardRt == 0U, "not written to");
  checker.check(access.takeDirty() == Flags(kBlendState, kFramebuffer), "bind it another way");
  setup->SetTexture(0U, nullptr);
  checker.check(tracking.hazardRt == 0U && tracking.bound == 0U, "gone");

  setup->SetTexture(0U, depth.ptr());
  checker.check(setup->SetDepthStencilSurface(depthLevel.ptr()) == D3D_OK, "depth buffer");
  checker.check(tracking.hazardDs == 1U && tracking.unresolvableHazardDs == 1U, "feedback loop");
  setup->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
  checker.check(tracking.hazardDs == 1U && tracking.unresolvableHazardDs == 0U, "read only");

  checker.check(setup->SetRenderTarget(0U, nullptr) == D3DERR_INVALIDCALL, "always needs one");
  checker.check(setup->SetRenderTarget(1U, nullptr) == D3D_OK, "the others do not");
  checker.check(setup->SetRenderTarget(1U, depthLevel.ptr()) == D3DERR_INVALIDCALL, "wrong usage");
  checker.check(setup->SetDepthStencilSurface(colorLevel.ptr()) == D3DERR_INVALIDCALL, "as well");
  checker.check(setup->SetRenderTarget(caps::kMaxSimultaneousRenderTargets, colorLevel.ptr())
                  == D3DERR_INVALIDCALL,
                "a target that does not exist");

  Com<IDirect3DSurface9> current;
  checker.check(setup->GetRenderTarget(0U, &current) == D3D_OK && current == colorLevel, "get");
  Com<IDirect3DSurface9> none;
  checker.check(setup->GetRenderTarget(1U, &none) == D3DERR_NOTFOUND, "not set");
  checker.check(setup->GetRenderTarget(caps::kMaxSimultaneousRenderTargets, &none)
                  == D3DERR_INVALIDCALL
                  && setup->GetRenderTarget(0U, nullptr)
                  == D3DERR_INVALIDCALL,
                "invalid calls");
  checker.check(setup->GetDepthStencilSurface(&none) == D3D_OK && none == depthLevel, "depth");

  setup->SetDepthStencilSurface(nullptr);
  Com<IDirect3DSurface9> gone;
  checker.check(setup->GetDepthStencilSurface(&gone) == D3DERR_NOTFOUND, "no depth");

  Com<IDirect3DBaseTexture9> texture;
  checker.check(setup->GetTexture(0U, &texture) == D3D_OK && texture.ptr() == depth.ptr(), "get");
  checker.check(setup->GetTexture(0U, nullptr) == D3DERR_INVALIDCALL, "no output");
  checker.check(setup->SetTexture(caps::kMaxTexturesPs, depth.ptr()) == D3D_OK, "no such sampler");

  // The displacement map does not disturb the first sampler, whose type is in the same bits
  Com<IDirect3DCubeTexture9> cube;
  setup->CreateCubeTexture(kSize, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &cube, nullptr);
  setup->SetTexture(0U, cube.ptr());
  constexpr uint32t kCube = 2U;
  checker.check(tracking.textureType == kCube, "a cube map");
  setup->SetTexture(D3DDMAPSAMPLER, depth.ptr());
  checker.check(tracking.textureType == kCube, "still a cube map");
}

/// @brief Checks the parts of a draw that only depend on the state
void checkDrawState(test::Checker& checker, const DeviceSetup& setup, const Access& access) {
  constexpr DWORD kColor = 0x0012'3456U;
  constexpr float kEnd   = 3.0F;

  setup->SetRenderState(D3DRS_FOGENABLE, TRUE);
  setup->SetRenderState(D3DRS_FOGCOLOR, kColor);
  setup->SetRenderState(D3DRS_FOGSTART, fromFloat(1.0F));
  setup->SetRenderState(D3DRS_FOGEND, fromFloat(kEnd));
  setup->SetRenderState(D3DRS_FOGTABLEMODE, D3DFOG_LINEAR);
  setup->SetTransform(D3DTS_PROJECTION, nullptr);
  access.dirty() = kFog;
  access.updateFog();

  constexpr dakt::array<uint8t, 3> kBytes = {0x56U, 0x34U, 0x12U};
  const D3D9SharedPushData&        data   = access.pushData().shared;
  checker.check(data.fogColor == kBytes && data.fogDistanceScale == 1.0F / (kEnd - 1.0F),
                "fog parameters");
  checker.check(access.specData().fogUseZ, "an orthographic projection uses z");
  checker.check(access.takeDirty() == Flags(kPushDataShared, kSpecializationEntries), "fog");
  setup->SetRenderState(D3DRS_FOGENABLE, FALSE);

  setup->SetRenderState(D3DRS_POINTSCALEENABLE, TRUE);
  setup->SetRenderState(D3DRS_POINTSPRITEENABLE, TRUE);
  access.dirty() = kPointScale;
  access.updatePointMode(true);
  checker.check(access.specData().enablePointScale && access.specData().enablePointSprite,
                "points");
  checker.check(access.takeDirty() == Flags(kPushDataFfvs, kSpecializationEntries), "for points");
  access.updatePointMode(false);
  checker.check(!access.specData().enablePointScale && !access.specData().enablePointSprite,
                "anything else");
  checker.check(access.takeDirty() == Flags(kPointScale, kSpecializationEntries), "for the rest");
}

auto run() -> int {
  test::Checker checker;

  fake::install();
  fake::reset();

  {
    // Not one of the vendors with hacks
    const DeviceSetup Setup(createDevice("d3d9.customVendorId = 1234"));
    const Access      State(Setup.device());

    constexpr Flags   kInitial = {kFramebuffer,
                                  kClipPlanes,
                                  kDepthStencilState,
                                  kBlendState,
                                  kRasterizerState,
                                  kDepthBias,
                                  kAlphaTestState,
                                  kInputLayout,
                                  kViewportScissor,
                                  kMultiSampleState,
                                  kFog,
                                  kFfVertexData,
                                  kFfVertexBlend,
                                  kFfPixelShader,
                                  kFfViewport,
                                  kSharedPixelShaderData,
                                  kDepthBounds,
                                  kPointScale,
                                  kSpecializationEntries};
    checker.check(State.takeDirty() == kInitial, "the first draw binds everything");

    checkRenderStates(checker, Setup, State);
    checkPushedStates(checker, Setup, State);
    checkSamplers(checker, Setup, State);
    checkTextureStages(checker, Setup, State);
    checkTransforms(checker, Setup, State);
    checkViewport(checker, Setup, State);
    checkLights(checker, Setup, State);
    checkClipPlanes(checker, Setup, State);
    checkOtherStates(checker, Setup, State);
    checkStreams(checker, Setup, State);
    checkShaderCreation(checker, Setup);
    checkShaders(checker, Setup, State);
    checkConstants(checker, Setup, State);
    checkDrawState(checker, Setup, State);
    checkHazards(checker, Setup, State);
  }

  checkHacks(checker, "d3d9.customVendorId = 1002", true);
  checkHacks(checker, "d3d9.customVendorId = 10de", false);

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
