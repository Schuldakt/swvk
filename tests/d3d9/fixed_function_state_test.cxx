/// @file fixed_function_state_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks clip planes and the conversion of lights
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cmath>
#include <cstdlib>
#include <limits>
#include <numbers>

#include <d3d9/fixed_function_state.hxx>
#include <d3d9/include.hxx>
#include <support/check.hxx>
#include <util/matrix.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

auto isClose(float a, float b) -> bool {
  constexpr float kTolerance = 1.0e-6F;
  return dakt::abs(a - b) <= kTolerance;
}

void checkClipPlane(test::Checker& checker) {
  constexpr float     kNan = dakt::numeric_limits<float>::quiet_NaN();

  const D3D9ClipPlane Zero;
  const D3D9ClipPlane Negative = {
   .coeff = {-0.0F, 0.0F, 0.0F, 0.0F}
  };
  const D3D9ClipPlane NotANumber = {
   .coeff = {kNan, 0.0F, 0.0F, 0.0F}
  };
  const D3D9ClipPlane Same = NotANumber;

  checker.check(Zero == D3D9ClipPlane() && Zero != Negative && NotANumber == Same,
                "clip planes are compared bit by bit");
}

void checkLight(test::Checker& checker) {
  constexpr float kOffset = 10.0F;
  constexpr float kFive   = 5.0F;

  // Moves by 10 along x and mirrors z
  const Matrix4 View(Vector4(1.0F, 0.0F, 0.0F, 0.0F),
                     Vector4(0.0F, 1.0F, 0.0F, 0.0F),
                     Vector4(0.0F, 0.0F, -1.0F, 0.0F),
                     Vector4(kOffset, 0.0F, 0.0F, 1.0F));

  D3DLIGHT9     source = kDefaultLight;
  source.Type          = D3DLIGHT_SPOT;
  source.Diffuse       = {.r = 1.0F, .g = 0.0F, .b = 1.0F, .a = 0.0F};
  source.Specular      = {.r = 0.0F, .g = 1.0F, .b = 0.0F, .a = 1.0F};
  source.Ambient       = {.r = 1.0F, .g = 1.0F, .b = 0.0F, .a = 0.0F};
  source.Position      = {.x = 1.0F, .y = 1.0F, .z = 1.0F};
  source.Direction     = {.x = 0.0F, .y = 0.0F, .z = kFive};
  source.Range         = kOffset;
  source.Falloff       = kFive;
  source.Attenuation1  = 1.0F;
  source.Theta         = 0.0F;
  source.Phi           = dakt::numbers::pi_v<float>;

  const D3D9Light Light(source, View);

  checker.check(Light.diffuse
                  == Vector4(1.0F, 0.0F, 1.0F, 0.0F)
                  && Light.specular
                  == Vector4(0.0F, 1.0F, 0.0F, 1.0F)
                  && Light.ambient
                  == Vector4(1.0F, 1.0F, 0.0F, 0.0F),
                "colors");
  checker.check(Light.position == Vector4(kOffset + 1.0F, 1.0F, -1.0F, 1.0F),
                "the position is in view space");
  checker.check(Light.direction == Vector4(0.0F, 0.0F, -1.0F, 0.0F),
                "the direction is in view space and has unit length");
  checker.check(Light.type
                  == D3DLIGHT_SPOT
                  && Light.range
                  == kOffset
                  && Light.falloff
                  == kFive
                  && Light.attenuation0
                  == 0.0F
                  && Light.attenuation1
                  == 1.0F
                  && Light.attenuation2
                  == 0.0F,
                "parameters");
  checker.check(isClose(Light.theta, 1.0F) && isClose(Light.phi, 0.0F), "cone");

  const D3D9LightState State;
  checker.check(!State.isValid
                  && !State.isEnabled
                  && State.light.Type
                  == D3DLIGHT_DIRECTIONAL
                  && State.light.Direction.z
                  == 1.0F
                  && State.light.Diffuse.r
                  == 1.0F
                  && State.light.Diffuse.a
                  == 0.0F,
                "default light");
}

void checkBuffers(test::Checker& checker) {
  const D3D9FixedFunctionVs Vertex;
  const D3D9SharedPs        Pixel;

  checker.check(Vertex.worldView
                  == Matrix4()
                  && Vertex.lights.back().range
                  == 0.0F
                  && !Vertex.useLighting
                  && Vertex.lightCount
                  == 0U,
                "vertex shader constants");
  checker.check(Pixel.stages.back().constant == 0U && Pixel.stages.back().bumpEnvMat[1][1] == 0.0F,
                "pixel shader constants");
}

auto run() -> int {
  test::Checker checker;

  checkClipPlane(checker);
  checkLight(checker);
  checkBuffers(checker);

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
