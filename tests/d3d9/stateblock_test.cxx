/// @file stateblock_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks which states each type of state block captures and applies
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/fixed_function_state.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/state.hxx>
#include <d3d9/util.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <util/matrix.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;
namespace sm3  = dxbc_spv::sm3;

using sm3::test::Bytecode;
using test::DeviceSetup;

/// @brief The kinds of states, in the order of the enumeration in the port
enum class Group : uint8t {
  kRenderState,
  kSamplerState,
  kStageState,
  kStream,
  kStreamOffset,
  kStreamFreq,
  kIndices,
  kTexture,
  kDeclaration,
  kVertexShader,
  kPixelShader,
  kVertexConstantF,
  kVertexConstantI,
  kVertexConstantB,
  kPixelConstantF,
  kPixelConstantI,
  kPixelConstantB,
  kViewport,
  kScissor,
  kClipPlane,
  kTransform,
  kMaterial,
  kLight,
  kLightEnable,
};

/// @brief One value of the state
struct Entry {
    Group group                                                        = Group::kRenderState;
    /// Sampler, stage or index of an array
    uint32t index                                                      = 0U;
    /// State of the sampler or stage
    uint32t            type                                            = 0U;
    uint64t            value                                           = 0U;

    [[nodiscard]] auto operator==(const Entry&) const noexcept -> bool = default;
};

using Entries                   = dakt::vector<Entry>;

/// Lights that the test uses
constexpr uint32t kLightCount   = 3U;

/// Render states that have a value: all that can be read
constexpr uint32t kFirstState   = D3DRS_ZENABLE;
constexpr uint32t kLastState    = D3DRS_BLENDOPALPHA;

/// Numbers between the states that are no state
constexpr dakt::array kNoStates = {
 10U,  11U,  12U,  13U,  17U,  18U,  21U,  30U,  31U,  32U,  33U,  39U,  40U,  41U,  42U,
 43U,  44U,  45U,  46U,  47U,  49U,  50U,  51U,  61U,  62U,  63U,  64U,  65U,  66U,  67U,
 68U,  69U,  70U,  71U,  72U,  73U,  74U,  75U,  76U,  77U,  78U,  79U,  80U,  81U,  82U,
 83U,  84U,  85U,  86U,  87U,  88U,  89U,  90U,  91U,  92U,  93U,  94U,  95U,  96U,  97U,
 98U,  99U,  100U, 101U, 102U, 103U, 104U, 105U, 106U, 107U, 108U, 109U, 110U, 111U, 112U,
 113U, 114U, 115U, 116U, 117U, 118U, 119U, 120U, 121U, 122U, 123U, 124U, 125U, 126U, 127U,
 138U, 144U, 149U, 150U, 153U, 164U, 169U, 177U, 196U, 197U,
};

auto isRenderState(uint32t index) -> bool {
  return !dakt::ranges::contains(kNoStates, index);
}

/// @brief The objects that are bound for one set of values
struct Objects {
    Com<D3D9VertexBuffer>            vertices;
    Com<D3D9IndexBuffer>             indices;
    Com<IDirect3DTexture9>           texture;
    Com<IDirect3DVertexDeclaration9> declaration;
    Com<IDirect3DVertexShader9>      vertexShader;
    Com<IDirect3DPixelShader9>       pixelShader;
};

auto functionOf(const Bytecode& code) -> const DWORD* {
  return static_cast<const DWORD*>(static_cast<const void*>(code.reader().getData().data()));
}

auto createObjects(const DeviceSetup& setup) -> Objects {
  constexpr UINT                              kSize     = 4'096U;
  constexpr UINT                              kExtent   = 4U;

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

  const auto Vertex = Bytecode(sm3::ShaderType::kVertex, sm3::test::kVersionMajor3, 0U).end();
  const auto Pixel  = Bytecode(sm3::ShaderType::kPixel, sm3::test::kVersionMajor3, 0U).end();

  Objects    objects;
  objects.vertices = setup.createBuffer(kSize, 0U);
  objects.indices  = setup.createBuffer<D3D9IndexBuffer>({.type   = D3DRTYPE_INDEXBUFFER,
                                                          .size   = kSize,
                                                          .usage  = 0U,
                                                          .format = D3D9Format::kIndex16,
                                                          .pool   = D3DPOOL_DEFAULT});
  setup->CreateTexture(
    kExtent, kExtent, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &objects.texture, nullptr);
  setup->CreateVertexDeclaration(kElements.data(), &objects.declaration);
  setup->CreateVertexShader(functionOf(Vertex), &objects.vertexShader);
  setup->CreatePixelShader(functionOf(Pixel), &objects.pixelShader);
  return objects;
}

auto addressOf(const void* pointer) -> uint64t {
  return dakt::bit_cast<uintptrt>(pointer);
}

/// @returns Samplers as the application numbers them
auto samplerOf(uint32t index) -> DWORD {
  return index < caps::kMaxTexturesPs ? index : D3DDMAPSAMPLER + index - caps::kMaxTexturesPs;
}

/// @brief Sets everything
/// @param objects Objects to bind
/// @param seed Added to all numbers, so that two calls with different ones have no value in common
void setEverything(const DeviceSetup& setup, const Objects& objects, uint32t seed) {
  for (uint32t i = kFirstState; i <= kLastState; i++) {
    if (isRenderState(i)) {
      setup->SetRenderState(dakt::bit_cast<D3DRENDERSTATETYPE>(i), seed + i);
    }
  }

  for (uint32t i = 0U; i < kD3D9SamplerCount; i++) {
    for (uint32t type = 1U; type < kD3D9SamplerStateCount; type++) {
      setup->SetSamplerState(samplerOf(i), dakt::bit_cast<D3DSAMPLERSTATETYPE>(type), seed + type);
    }

    setup->SetTexture(samplerOf(i), objects.texture.ptr());
  }

  for (uint32t stage = 0U; stage < caps::kTextureStageCount; stage++) {
    for (uint32t type = 1U; type <= kD3D9TextureStageStateCount; type++) {
      setup->SetTextureStageState(
        stage, dakt::bit_cast<D3DTEXTURESTAGESTATETYPE>(type), seed + type);
    }
  }

  const bool bOdd = (seed & 1U) != 0U;

  for (uint32t i = 0U; i < caps::kMaxStreams; i++) {
    setup->SetStreamSource(i, objects.vertices.ptr(), seed, seed);
    setup->SetStreamSourceFreq(i, bOdd ? 3U : 2U);
  }

  setup->SetIndices(objects.indices.ptr());
  setup->SetVertexDeclaration(objects.declaration.ptr());
  setup->SetVertexShader(objects.vertexShader.ptr());
  setup->SetPixelShader(objects.pixelShader.ptr());

  const auto               Float = static_cast<float>(seed);
  dakt::vector<float>      floats(usize{caps::kMaxFloatConstantsVs} * 4U, Float);
  dakt::vector<int>        ints(usize{caps::kMaxOtherConstants} * 4U, static_cast<int>(seed));
  const dakt::vector<BOOL> Bools(caps::kMaxOtherConstants, BOOL{bOdd});

  setup->SetVertexShaderConstantF(0U, floats.data(), caps::kMaxFloatConstantsVs);
  setup->SetVertexShaderConstantI(0U, ints.data(), caps::kMaxOtherConstants);
  setup->SetVertexShaderConstantB(0U, Bools.data(), caps::kMaxOtherConstants);
  setup->SetPixelShaderConstantF(0U, floats.data(), caps::kMaxSm3FloatConstantsPs);
  setup->SetPixelShaderConstantI(0U, ints.data(), caps::kMaxOtherConstants);
  setup->SetPixelShaderConstantB(0U, Bools.data(), caps::kMaxOtherConstants);

  const D3DVIEWPORT9 Viewport = {
   .X = seed, .Y = 0U, .Width = 1U, .Height = 1U, .MinZ = 0.0F, .MaxZ = 1.0F};
  const RECT ScissorRect = {.left = static_cast<LONG>(seed), .top = 0, .right = 1, .bottom = 1};
  setup->SetViewport(&Viewport);
  setup->SetScissorRect(&ScissorRect);

  for (uint32t i = 0U; i < caps::kMaxClipPlanes; i++) {
    setup->SetClipPlane(i, floats.data());
  }

  const auto        Matrix      = dakt::bit_cast<D3DMATRIX>(Matrix4(Float));
  constexpr uint32t kWorldCount = 256U;

  for (const D3DTRANSFORMSTATETYPE State : {D3DTS_VIEW, D3DTS_PROJECTION, D3DTS_TEXTURE7}) {
    setup->SetTransform(State, &Matrix);
  }

  for (uint32t i = 0U; i < kWorldCount; i++) {
    setup->SetTransform(worldMatrixState(i), &Matrix);
  }

  D3DMATERIAL9 material = {};
  material.Power        = Float;
  setup->SetMaterial(&material);

  D3DLIGHT9 light = kDefaultLight;
  light.Range     = Float;

  for (uint32t i = 0U; i < kLightCount; i++) {
    setup->SetLight(i, &light);
    setup->LightEnable(i, BOOL{bOdd});
  }
}

/// @brief Reads what depends on a sampler or stage
void readArrays(const DeviceSetup& setup, Entries& entries) {
  DWORD value = 0U;

  for (uint32t i = kFirstState; i <= kLastState; i++) {
    if (isRenderState(i)) {
      setup->GetRenderState(dakt::bit_cast<D3DRENDERSTATETYPE>(i), &value);
      entries.push_back({.group = Group::kRenderState, .index = i, .type = 0U, .value = value});
    }
  }

  for (uint32t i = 0U; i < kD3D9SamplerCount; i++) {
    for (uint32t type = 1U; type < kD3D9SamplerStateCount; type++) {
      setup->GetSamplerState(samplerOf(i), dakt::bit_cast<D3DSAMPLERSTATETYPE>(type), &value);
      entries.push_back({.group = Group::kSamplerState, .index = i, .type = type, .value = value});
    }

    Com<IDirect3DBaseTexture9> texture;
    setup->GetTexture(samplerOf(i), &texture);
    entries.push_back(
      {.group = Group::kTexture, .index = i, .type = 0U, .value = addressOf(texture.ptr())});
  }

  for (uint32t stage = 0U; stage < caps::kTextureStageCount; stage++) {
    for (uint32t type = 1U; type <= kD3D9TextureStageStateCount; type++) {
      setup->GetTextureStageState(stage, dakt::bit_cast<D3DTEXTURESTAGESTATETYPE>(type), &value);
      entries.push_back(
        {.group = Group::kStageState, .index = stage, .type = type, .value = value});
    }
  }

  for (uint32t i = 0U; i < caps::kMaxStreams; i++) {
    Com<IDirect3DVertexBuffer9> buffer;
    UINT                        offset  = 0U;
    UINT                        stride  = 0U;
    UINT                        setting = 0U;
    setup->GetStreamSource(i, &buffer, &offset, &stride);
    setup->GetStreamSourceFreq(i, &setting);
    entries.push_back(
      {.group = Group::kStream, .index = i, .type = 0U, .value = addressOf(buffer.ptr())});
    entries.push_back({.group = Group::kStream, .index = i, .type = 1U, .value = stride});
    entries.push_back({.group = Group::kStreamOffset, .index = i, .type = 0U, .value = offset});
    entries.push_back({.group = Group::kStreamFreq, .index = i, .type = 0U, .value = setting});
  }
}

/// @brief Reads the constants of both shaders. All components of one are the same.
void readConstants(const DeviceSetup& setup, Entries& entries) {
  dakt::array<float, 4> floats = {};
  dakt::array<int, 4>   ints   = {};
  BOOL                  value  = FALSE;

  const auto            Add    = [&entries](Group group, uint32t index, auto constant) -> void {
    entries.push_back(
      {.group = group, .index = index, .type = 0U, .value = dakt::bit_cast<uint32t>(constant)});
  };

  for (uint32t i = 0U; i < caps::kMaxFloatConstantsVs; i++) {
    setup->GetVertexShaderConstantF(i, floats.data(), 1U);
    Add(Group::kVertexConstantF, i, floats.back());
  }

  for (uint32t i = 0U; i < caps::kMaxSm3FloatConstantsPs; i++) {
    setup->GetPixelShaderConstantF(i, floats.data(), 1U);
    Add(Group::kPixelConstantF, i, floats.back());
  }

  for (uint32t i = 0U; i < caps::kMaxOtherConstants; i++) {
    setup->GetVertexShaderConstantI(i, ints.data(), 1U);
    Add(Group::kVertexConstantI, i, ints.back());
    setup->GetPixelShaderConstantI(i, ints.data(), 1U);
    Add(Group::kPixelConstantI, i, ints.back());
    setup->GetVertexShaderConstantB(i, &value, 1U);
    Add(Group::kVertexConstantB, i, value);
    setup->GetPixelShaderConstantB(i, &value, 1U);
    Add(Group::kPixelConstantB, i, value);
  }
}

/// @brief Reads everything that there is only one of, or few
void readOthers(const DeviceSetup& setup, Entries& entries) {
  const auto Add = [&entries](Group group, uint32t index, uint64t value) -> void {
    entries.push_back({.group = group, .index = index, .type = 0U, .value = value});
  };

  Com<IDirect3DIndexBuffer9>       indices;
  Com<IDirect3DVertexDeclaration9> declaration;
  Com<IDirect3DVertexShader9>      vertexShader;
  Com<IDirect3DPixelShader9>       pixelShader;
  D3DVIEWPORT9                     viewport    = {};
  RECT                             scissorRect = {};
  D3DMATERIAL9                     material    = {};

  setup->GetIndices(&indices);
  setup->GetVertexDeclaration(&declaration);
  setup->GetVertexShader(&vertexShader);
  setup->GetPixelShader(&pixelShader);
  setup->GetViewport(&viewport);
  setup->GetScissorRect(&scissorRect);
  setup->GetMaterial(&material);

  Add(Group::kIndices, 0U, addressOf(indices.ptr()));
  Add(Group::kDeclaration, 0U, addressOf(declaration.ptr()));
  Add(Group::kVertexShader, 0U, addressOf(vertexShader.ptr()));
  Add(Group::kPixelShader, 0U, addressOf(pixelShader.ptr()));
  Add(Group::kViewport, 0U, viewport.X);
  Add(Group::kScissor, 0U, static_cast<uint32t>(scissorRect.left));
  Add(Group::kMaterial, 0U, dakt::bit_cast<uint32t>(material.Power));

  for (uint32t i = 0U; i < caps::kMaxClipPlanes; i++) {
    dakt::array<float, 4> plane = {};
    setup->GetClipPlane(i, plane.data());
    Add(Group::kClipPlane, i, dakt::bit_cast<uint32t>(plane.front()));
  }

  const auto AddTransform = [&setup, &Add](D3DTRANSFORMSTATETYPE state) -> void {
    D3DMATRIX matrix = {};
    setup->GetTransform(state, &matrix);
    Add(Group::kTransform,
        static_cast<uint32t>(state),
        dakt::bit_cast<uint32t>(convertMatrix(&matrix)[0].x()));
  };

  constexpr uint32t kWorldCount = 256U;

  for (const D3DTRANSFORMSTATETYPE State : {D3DTS_VIEW, D3DTS_PROJECTION, D3DTS_TEXTURE7}) {
    AddTransform(State);
  }

  for (uint32t i = 0U; i < kWorldCount; i++) {
    AddTransform(worldMatrixState(i));
  }

  for (uint32t i = 0U; i < kLightCount; i++) {
    D3DLIGHT9 light   = kDefaultLight;
    BOOL      enabled = FALSE;
    setup->GetLight(i, &light);
    setup->GetLightEnable(i, &enabled);
    Add(Group::kLight, i, dakt::bit_cast<uint32t>(light.Range));
    Add(Group::kLightEnable, i, enabled != FALSE ? 1U : 0U);
  }
}

auto readEverything(const DeviceSetup& setup) -> Entries {
  Entries entries;
  readArrays(setup, entries);
  readConstants(setup, entries);
  readOthers(setup, entries);
  return entries;
}

/// @returns Whether the documentation lists a render state under D3DSBT_VERTEXSTATE
auto isVertexState(uint32t state) -> bool {
  constexpr dakt::array kStates = dakt::to_array<uint32t>({
   D3DRS_CULLMODE,
   D3DRS_FOGENABLE,
   D3DRS_FOGCOLOR,
   D3DRS_FOGTABLEMODE,
   D3DRS_FOGSTART,
   D3DRS_FOGEND,
   D3DRS_FOGDENSITY,
   D3DRS_RANGEFOGENABLE,
   D3DRS_AMBIENT,
   D3DRS_COLORVERTEX,
   D3DRS_FOGVERTEXMODE,
   D3DRS_CLIPPING,
   D3DRS_LIGHTING,
   D3DRS_LOCALVIEWER,
   D3DRS_EMISSIVEMATERIALSOURCE,
   D3DRS_AMBIENTMATERIALSOURCE,
   D3DRS_DIFFUSEMATERIALSOURCE,
   D3DRS_SPECULARMATERIALSOURCE,
   D3DRS_VERTEXBLEND,
   D3DRS_CLIPPLANEENABLE,
   D3DRS_POINTSIZE,
   D3DRS_POINTSIZE_MIN,
   D3DRS_POINTSPRITEENABLE,
   D3DRS_POINTSCALEENABLE,
   D3DRS_POINTSCALE_A,
   D3DRS_POINTSCALE_B,
   D3DRS_POINTSCALE_C,
   D3DRS_MULTISAMPLEANTIALIAS,
   D3DRS_MULTISAMPLEMASK,
   D3DRS_PATCHEDGESTYLE,
   D3DRS_POINTSIZE_MAX,
   D3DRS_INDEXEDVERTEXBLENDENABLE,
   D3DRS_TWEENFACTOR,
   D3DRS_POSITIONDEGREE,
   D3DRS_NORMALDEGREE,
   D3DRS_MINTESSELLATIONLEVEL,
   D3DRS_MAXTESSELLATIONLEVEL,
   D3DRS_ADAPTIVETESS_X,
   D3DRS_ADAPTIVETESS_Y,
   D3DRS_ADAPTIVETESS_Z,
   D3DRS_ADAPTIVETESS_W,
   D3DRS_ENABLEADAPTIVETESSELLATION,
   D3DRS_NORMALIZENORMALS,
   D3DRS_SPECULARENABLE,
   D3DRS_SHADEMODE,
  });

  return dakt::ranges::contains(kStates, state);
}

/// @returns Whether a render state is in blocks with the pixel states. Three are in both kinds.
auto isPixelState(uint32t state) -> bool {
  return state
         != D3DRS_DEBUGMONITORTOKEN
         && (!isVertexState(state)
             || state
             == D3DRS_FOGSTART
             || state
             == D3DRS_FOGEND
             || state
             == D3DRS_FOGDENSITY
             || state
             == D3DRS_SHADEMODE);
}

/// @returns Whether a block of a type has a value
auto isCaptured(D3DSTATEBLOCKTYPE type, const Entry& entry) -> bool {
  const bool bPixel  = type != D3DSBT_VERTEXSTATE;
  const bool bVertex = type != D3DSBT_PIXELSTATE;

  switch (entry.group) {
    case Group::kRenderState:
      return (bPixel && isPixelState(entry.index)) || (bVertex && isVertexState(entry.index));
    case Group::kSamplerState:
      // The offset of displacement maps is the only state of samplers for vertices
      return isVsSampler(entry.index) ? bVertex && entry.type == D3DSAMP_DMAPOFFSET
                                      : bPixel && entry.type != D3DSAMP_DMAPOFFSET;
    case Group::kStageState:
    case Group::kPixelShader:
    case Group::kPixelConstantF:
    case Group::kPixelConstantI:
    case Group::kPixelConstantB : return bPixel;
    case Group::kStreamFreq     :
    case Group::kDeclaration    :
    case Group::kVertexShader   :
    case Group::kVertexConstantF:
    case Group::kVertexConstantI:
    case Group::kVertexConstantB:
    case Group::kLight          :
    case Group::kLightEnable    : return bVertex;
    default                     : return type == D3DSBT_ALL;
  }
}

/// @returns The state after a block was applied
auto combine(D3DSTATEBLOCKTYPE type, const Entries& captured, const Entries& current) -> Entries {
  Entries result = current;

  for (usize i = 0U; i < result.size(); i++) {
    if (isCaptured(type, captured[i])) {
      result[i] = captured[i];
    }
  }

  return result;
}

void checkTypes(test::Checker& checker, const DeviceSetup& setup) {
  // Even and odd, for everything that is only on or off
  constexpr uint32t kFirstSeed  = 1'000U;
  constexpr uint32t kSecondSeed = 2'001U;
  constexpr uint32t kThirdSeed  = 3'000U;

  const Objects     First       = createObjects(setup);
  const Objects     Second      = createObjects(setup);

  for (const D3DSTATEBLOCKTYPE Type : {D3DSBT_ALL, D3DSBT_PIXELSTATE, D3DSBT_VERTEXSTATE}) {
    setEverything(setup, First, kFirstSeed);
    const Entries             Before = readEverything(setup);

    Com<IDirect3DStateBlock9> block;
    checker.check(setup->CreateStateBlock(Type, &block) == D3D_OK, "create");
    checker.check(readEverything(setup) == Before, "creating a block changes nothing");

    setEverything(setup, Second, kSecondSeed);
    const Entries After = readEverything(setup);

    // If two values were the same, the comparison below could not tell them apart
    bool different      = true;

    for (usize i = 0U; i < Before.size(); i++) {
      different = different && Before[i].value != After[i].value;
    }

    checker.check(different, "the two states have nothing in common");

    checker.check(block->Apply() == D3D_OK, "apply");
    checker.check(readEverything(setup) == combine(Type, Before, After), "what the type has");

    setEverything(setup, Second, kSecondSeed);
    checker.check(block->Capture() == D3D_OK, "capture");
    setEverything(setup, First, kThirdSeed);
    const Entries Third = readEverything(setup);
    checker.check(block->Apply() == D3D_OK, "apply what was captured");

    // For whatever reason, D3D9 doesn't capture the stream offset
    Entries expected = combine(Type, After, Third);

    for (usize i = 0U; i < expected.size(); i++) {
      if (expected[i].group == Group::kStreamOffset && Type == D3DSBT_ALL) {
        expected[i].value = Before[i].value;
      }
    }

    checker.check(readEverything(setup) == expected, "the offsets are still the old ones");
  }

  // Leaves nothing bound
  setEverything(setup, {}, 0U);
}

void checkRecording(test::Checker& checker, const DeviceSetup& setup) {
  constexpr DWORD           kOld   = 1U;
  constexpr DWORD           kNew   = 2U;
  constexpr DWORD           kLight = 40U;

  Com<IDirect3DStateBlock9> existing;
  setup->CreateStateBlock(D3DSBT_ALL, &existing);

  Com<IDirect3DStateBlock9> block;
  DWORD                     value = 0U;

  checker.check(setup->EndStateBlock(&block) == D3DERR_INVALIDCALL, "nothing is recorded");
  setup->SetRenderState(D3DRS_ZFUNC, kOld);
  setup->SetRenderState(D3DRS_CULLMODE, kOld);

  checker.check(setup->BeginStateBlock() == D3D_OK, "begin");
  checker.check(setup->BeginStateBlock() == D3DERR_INVALIDCALL, "only one at a time");
  checker.check(
    existing->Apply() == D3DERR_INVALIDCALL && existing->Capture() == D3DERR_INVALIDCALL,
    "no other block can be used");
  auto* pOutput = existing.ptr();
  checker.check(setup->CreateStateBlock(D3DSBT_ALL, &pOutput)
                  == D3DERR_INVALIDCALL
                  && pOutput
                  == existing.ptr(),
                "or created");

  setup->SetRenderState(D3DRS_ZFUNC, kNew);
  setup->LightEnable(kLight, TRUE);
  setup->SetSamplerState(0U, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
  setup->GetRenderState(D3DRS_ZFUNC, &value);
  checker.check(value == kOld, "the device keeps its state");

  // Neither products of matrices nor states without a meaning for blocks are recorded
  const auto Matrix = dakt::bit_cast<D3DMATRIX>(Matrix4(2.0F));
  D3DMATRIX  result = {};
  setup->SetTransform(D3DTS_VIEW, nullptr);
  setup->MultiplyTransform(D3DTS_VIEW, &Matrix);

  checker.check(setup->EndStateBlock(nullptr) == D3DERR_INVALIDCALL, "no output");
  checker.check(setup->EndStateBlock(&block) == D3D_OK && block != nullptr, "end");

  setup->SetRenderState(D3DRS_CULLMODE, kNew);
  checker.check(block->Apply() == D3D_OK, "apply");
  setup->GetRenderState(D3DRS_ZFUNC, &value);
  checker.check(value == kNew, "what was recorded");
  setup->GetRenderState(D3DRS_CULLMODE, &value);
  checker.check(value == kNew, "and nothing else");
  setup->GetSamplerState(0U, D3DSAMP_ADDRESSU, &value);
  checker.check(value == D3DTADDRESS_BORDER, "a sampler state");
  BOOL enabled = FALSE;
  checker.check(setup->GetLightEnable(kLight, &enabled) == D3D_OK && enabled != FALSE, "a light");
  setup->GetTransform(D3DTS_VIEW, &result);
  checker.check(convertMatrix(&result) == Matrix4(), "a transform");

  setup->SetRenderState(D3DRS_ZFUNC, kOld);
  setup->SetRenderState(D3DRS_CULLMODE, kOld);
  block->Capture();
  setup->SetRenderState(D3DRS_ZFUNC, kNew);
  setup->SetRenderState(D3DRS_CULLMODE, kNew);
  block->Apply();
  setup->GetRenderState(D3DRS_ZFUNC, &value);
  checker.check(value == kOld, "captured again");
  setup->GetRenderState(D3DRS_CULLMODE, &value);
  checker.check(value == kNew, "with the same states");
}

void checkObject(test::Checker& checker, const DeviceSetup& setup) {
  const uint32t Count = setup->getLosableCounter();

  {
    Com<IDirect3DStateBlock9> block;
    checker.check(setup->CreateStateBlock(D3DSBT_PIXELSTATE, &block) == D3D_OK, "create");
    checker.check(setup->getLosableCounter() == Count + 1U, "blocks a reset");

    Com<IDirect3DStateBlock9> same;
    void*                     pResult = nullptr;
    checker.check(block->QueryInterface(__uuidof(IDirect3DStateBlock9), &pResult) == S_OK, "query");
    *&same = static_cast<IDirect3DStateBlock9*>(pResult);
    checker.check(same == block, "the same object");
    checker.check(block->QueryInterface(__uuidof(IDirect3DQuery9), &pResult)
                    == E_NOINTERFACE
                    && pResult
                    == nullptr
                    && block->QueryInterface(__uuidof(IUnknown), nullptr)
                    == E_POINTER,
                  "other interfaces");
  }

  checker.check(setup->getLosableCounter() == Count, "gone");

  auto*         pOutput = dakt::bit_cast<IDirect3DStateBlock9*>(uintptrt{1U});
  constexpr int kNoType = 4;
  checker.check(setup->CreateStateBlock(dakt::bit_cast<D3DSTATEBLOCKTYPE>(kNoType), &pOutput)
                  == D3DERR_INVALIDCALL
                  && pOutput
                  == nullptr,
                "a type that does not exist");
  checker.check(setup->CreateStateBlock(D3DSBT_ALL, nullptr) == D3DERR_INVALIDCALL, "no output");
}

auto run() -> int {
  test::Checker checker;

  fake::install();
  fake::reset();

  {
    const DeviceSetup Setup(fake::createDevice({}));
    checkTypes(checker, Setup);
    checkRecording(checker, Setup);
    checkObject(checker, Setup);

    // Released with the device
    Setup->BeginStateBlock();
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
