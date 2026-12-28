/// @file fixed_function_state.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Lights, clip planes and the constant buffers of the fixed-function shaders
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <utility>

#include <d3d9/fixed_function_state.hxx>
#include <d3d9/include.hxx>
#include <util/matrix.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Size or offset, and what the shaders are compiled with
constexpr auto kLayout = dakt::to_array<dakt::pair<usize, usize>>({
 {sizeof(D3D9ViewportInfo), 32U},
 {sizeof(D3D9Light), 112U},
 {offsetof(D3D9Light, type), 80U},
 {offsetof(D3D9Light, phi), 108U},
 {sizeof(D3D9FixedFunctionVs), 1'884U},
 {offsetof(D3D9FixedFunctionVs, texcoordMatrices), 320U},
 {offsetof(D3D9FixedFunctionVs, viewportInfo), 832U},
 {offsetof(D3D9FixedFunctionVs, lights), 864U},
 {offsetof(D3D9FixedFunctionVs, material), 1'760U},
 {offsetof(D3D9FixedFunctionVs, globalAmbient), 1'828U},
 {offsetof(D3D9FixedFunctionVs, texcoordIndices), 1'836U},
 {offsetof(D3D9FixedFunctionVs, vertexTexcoordDeclMask), 1'860U},
 {offsetof(D3D9FixedFunctionVs, vertexHasPositionT), 1'864U},
 {offsetof(D3D9FixedFunctionVs, vertexBlendMode), 1'869U},
 {offsetof(D3D9FixedFunctionVs, vertexClipping), 1'872U},
 {offsetof(D3D9FixedFunctionVs, useLighting), 1'876U},
 {offsetof(D3D9FixedFunctionVs, emissiveSource), 1'881U},
 {sizeof(D3D9SharedPs::Stage), 32U},
 {sizeof(D3D9SharedPs), 256U},
});

static_assert(dakt::ranges::all_of(kLayout, [](const auto& entry) -> bool {
  return entry.first == entry.second;
}));

/// @returns The cosine of half an angle
auto halfAngleCosine(float angle) noexcept -> float {
  constexpr float kHalf = 0.5F;
  return dakt::cos(angle * kHalf);
}

constexpr auto toVector(const D3DCOLORVALUE& color) noexcept -> Vector4 {
  return {color.r, color.g, color.b, color.a};
}

constexpr auto toVector(const D3DVECTOR& vector, float w) noexcept -> Vector4 {
  return {vector.x, vector.y, vector.z, w};
}

} // namespace

auto D3D9ClipPlane::operator==(const D3D9ClipPlane& other) const noexcept -> bool {
  using Bits = dakt::array<uint32t, 4>;
  return dakt::bit_cast<Bits>(coeff) == dakt::bit_cast<Bits>(other.coeff);
}

D3D9Light::D3D9Light(const D3DLIGHT9& light, const Matrix4& viewMtx) noexcept
    : diffuse(toVector(light.Diffuse))
    , specular(toVector(light.Specular))
    , ambient(toVector(light.Ambient))
    , position(viewMtx * toVector(light.Position, 1.0F))
    , direction(normalize(viewMtx * toVector(light.Direction, 0.0F)))
    , type(light.Type)
    , range(light.Range)
    , falloff(light.Falloff)
    , attenuation0(light.Attenuation0)
    , attenuation1(light.Attenuation1)
    , attenuation2(light.Attenuation2)
    , theta(halfAngleCosine(light.Theta))
    , phi(halfAngleCosine(light.Phi)) {
}

DAKTLIB_END_NAMESPACE_SWVK
