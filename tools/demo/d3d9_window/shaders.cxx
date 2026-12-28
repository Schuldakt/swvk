/// @file shaders.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The shaders of the demo, compiled when it starts
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <cstddef>
#include <iostream>
#include <string_view>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9_window/mesh.hxx>
#include <d3d9_window/report.hxx>
#include <d3d9_window/shaders.hxx>
#include <util/library.hxx>

// After <com/include.hxx>, whose Windows types they need
#include <d3dcommon.h>
#include <d3dcompiler.h>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

namespace {

constexpr dakt::string_view kSource = R"(
float4 viewProjection[4] : register(vs, c0);
float4 world[4]          : register(vs, c4);

struct VertexInput {
  float3 position : POSITION;
  float3 normal   : NORMAL;
  float2 uv       : TEXCOORD0;
};

struct VertexOutput {
  float4 clip     : POSITION;
  float2 uv       : TEXCOORD0;
  float3 normal   : TEXCOORD1;
  float3 position : TEXCOORD2;
};

float4 transform(float4 columns[4], float4 v) {
  return columns[0] * v.x + columns[1] * v.y + columns[2] * v.z + columns[3] * v.w;
}

VertexOutput vertexMain(VertexInput input) {
  VertexOutput output;
  float4 position = transform(world, float4(input.position, 1.0));
  output.clip     = transform(viewProjection, position);
  output.uv       = input.uv;
  output.normal   = transform(world, float4(input.normal, 0.0)).xyz;
  output.position = position.xyz;
  return output;
}

sampler2D colorMap : register(s0);
float4    light    : register(ps, c0);
float4    tint     : register(ps, c1);
float4    eye      : register(ps, c2);

float4 litMain(VertexOutput input) : COLOR {
  float4 color    = tex2D(colorMap, input.uv) * tint;
  float3 normal   = normalize(input.normal);
  float3 halfway  = normalize(normalize(eye.xyz - input.position) + light.xyz);
  float  diffuse  = saturate(dot(normal, light.xyz));
  float  specular = pow(saturate(dot(normal, halfway)), 40.0) * 0.6;
  return float4(color.rgb * (0.25 + 0.75 * diffuse) + specular, color.a);
}

float4 cutOutMain(float2 uv : TEXCOORD0) : COLOR {
  float4 color = tex2D(colorMap, uv) * tint;
  clip(color.a - 0.5);
  return color;
}

float4 flatMain(float2 uv : TEXCOORD0) : COLOR {
  return tex2D(colorMap, uv) * tint;
}
)";

/// @returns The byte code, or nothing if there is no compiler or it reports an error
[[nodiscard]] auto
compile(Report& report, pD3DCompile compiler, const char* entry, const char* target)
  -> Com<ID3DBlob> {
  Com<ID3DBlob> code;
  Com<ID3DBlob> messages;

  const HRESULT Result = compiler(kSource.data(),
                                  kSource.size(),
                                  "d3d9_window",
                                  nullptr,
                                  nullptr,
                                  entry,
                                  target,
                                  D3DCOMPILE_OPTIMIZATION_LEVEL3,
                                  0U,
                                  &code,
                                  &messages);

  if (!report.check(Result, "D3DCompile")) {
    if (messages != nullptr) {
      dakt::cerr << static_cast<const char*>(messages->GetBufferPointer()) << '\n';
    }

    return nullptr;
  }

  return code;
}

/// @returns An element of the vertices in stream 0
[[nodiscard]] constexpr auto
makeElement(usize offset, D3DDECLTYPE type, D3DDECLUSAGE usage) noexcept -> D3DVERTEXELEMENT9 {
  return {.Stream     = 0U,
          .Offset     = static_cast<WORD>(offset),
          .Type       = static_cast<BYTE>(type),
          .Method     = D3DDECLMETHOD_DEFAULT,
          .Usage      = static_cast<BYTE>(usage),
          .UsageIndex = 0U};
}

constexpr auto kLayout = dakt::to_array<D3DVERTEXELEMENT9>({
 makeElement(offsetof(MeshVertex, position), D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION),
 makeElement(offsetof(MeshVertex, normal), D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_NORMAL),
 makeElement(offsetof(MeshVertex, uv), D3DDECLTYPE_FLOAT2, D3DDECLUSAGE_TEXCOORD),
 D3DDECL_END(),
});

/// @returns The byte code as the interface of Direct3D 9 takes it
[[nodiscard]] auto getCode(ID3DBlob& blob) -> const DWORD* {
  return static_cast<const DWORD*>(blob.GetBufferPointer());
}

} // namespace

auto createShaders(Report& report, IDirect3DDevice9& device, Shaders& shaders) -> bool {
  // It stays loaded until the demo ends
  HMODULE Library = ::LoadLibraryExW(L"D3DCompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  auto*   pfnCompile = util::procAddress<pD3DCompile>(Library, "D3DCompile");

  if (!report.require(pfnCompile != nullptr, "load D3DCompiler_47.dll")) {
    return false;
  }

  const auto CreatePixelShader = [&](const char*                 entry,
                                     Com<IDirect3DPixelShader9>& shader) -> bool {
    const Com<ID3DBlob> Code = compile(report, pfnCompile, entry, "ps_3_0");
    return Code
           != nullptr
           && report.check(device.CreatePixelShader(getCode(*Code.ptr()), &shader),
                           "CreatePixelShader");
  };

  const Com<ID3DBlob> VertexCode = compile(report, pfnCompile, "vertexMain", "vs_3_0");

  return report.check(device.CreateVertexDeclaration(kLayout.data(), &shaders.layout),
                      "CreateVertexDeclaration")
         && VertexCode
         != nullptr
         && report.check(device.CreateVertexShader(getCode(*VertexCode.ptr()), &shaders.vertex),
                         "CreateVertexShader")
         && CreatePixelShader("litMain", shaders.lit)
         && CreatePixelShader("cutOutMain", shaders.cutOut)
         && CreatePixelShader("flatMain", shaders.flat);
}

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK
