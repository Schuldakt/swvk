/// @file dlaa_scene.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Cameras and calls like those of the game, for tests of the DLAA analysis
/// @version 0.1
/// @date 2026-12-28

#ifndef SWVK_TESTS_D3D9_DLAA_SCENE_HXX
#define SWVK_TESTS_D3D9_DLAA_SCENE_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>

#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test::dlaa {

/// @brief A camera as the game describes it
struct View {
    DlaaVector position = {12.5, 1.75, -230.25};
    /// Turn around the vertical axis and then up, in radians
    double yaw          = 0.6;
    double pitch        = -0.2;
    double scaleX       = 0.89354;
    double scaleY       = 2.14451;
    double depth        = 0.8001637;
    double offset       = -0.018;
};

/// The sky camera only turns
inline constexpr DlaaVector kSkyPosition = {0.0, -400.0, 0.0};
inline constexpr double     kSkyDepth    = 1.000005;
inline constexpr double     kSkyOffset   = -0.002;

/// @returns The sky camera that goes with a camera of the world
[[nodiscard]] inline auto makeSky(View view) -> View {
  view.position = kSkyPosition;
  view.depth    = kSkyDepth;
  view.offset   = kSkyOffset;
  return view;
}

/// @returns The matrix from the world to clip space
[[nodiscard]] inline auto makeViewProj(const View& view) -> DlaaMatrix {
  const double dSinYaw     = dakt::sin(view.yaw);
  const double dCosYaw     = dakt::cos(view.yaw);
  const double dSinPitch   = dakt::sin(view.pitch);
  const double dCosPitch   = dakt::cos(view.pitch);

  // The world is right-handed, and up is y
  const DlaaVector Forward = {dSinYaw * dCosPitch, dSinPitch, -dCosYaw * dCosPitch};
  const DlaaVector Right   = {dCosYaw, 0.0, dSinYaw};
  const DlaaVector Up      = {-dSinYaw * dSinPitch, dCosPitch, dCosYaw * dSinPitch};

  const auto       MakeRow =
    [&view](const DlaaVector& axis, double scale, double offset) -> dakt::array<double, 4U> {
    const double dAlong = (axis[0U] * view.position[0U])
                          + (axis[1U] * view.position[1U])
                          + (axis[2U] * view.position[2U]);
    return dakt::array<double, 4U>{
     axis[0U] * scale, axis[1U] * scale, axis[2U] * scale, offset - (dAlong * scale)};
  };

  return {MakeRow(Right, view.scaleX, 0.0),
          MakeRow(Up, view.scaleY, 0.0),
          MakeRow(Forward, view.depth, view.offset),
          MakeRow(Forward, 1.0, 0.0)};
}

/// @returns Where an object is: turned by its number, scaled, and somewhere around the origin
[[nodiscard]] inline auto makeWorld(uint32t index) -> DlaaMatrix {
  constexpr double kTurn   = 0.7;
  constexpr double kSpread = 9.0;
  constexpr double kGrowth = 0.1;
  constexpr double kHeight = 0.3;
  constexpr double kStart  = -200.0;

  const auto       Number  = static_cast<double>(index);
  const double     dScale  = 1.0 + (Number * kGrowth);
  const double     dSin    = dakt::sin(Number * kTurn) * dScale;
  const double     dCos    = dakt::cos(Number * kTurn) * dScale;

  return {
   {{dCos, 0.0, dSin, Number * kSpread},
    {0.0, dScale, 0.0, Number * kHeight},
    {-dSin, 0.0, dCos, kStart - (Number * kSpread)},
    {0.0, 0.0, 0.0, 1.0}}
  };
}

/// Number of float constants of a vertex shader
inline constexpr usize kRegisterCount = 256U;

/// @brief Registers of a vertex shader, with matrices rounded to floats as the game uploads them
struct Registers {
    dakt::array<Vector4, kRegisterCount> values = {};

    void set(uint32t first, const DlaaMatrix& matrix, uint32t rows = 4U) {
      for (uint32t i = 0U; i < rows; i++) {
        const auto& row   = matrix[i];
        values[first + i] = Vector4(static_cast<float>(row[0U]),
                                    static_cast<float>(row[1U]),
                                    static_cast<float>(row[2U]),
                                    static_cast<float>(row[3U]));
      }
    }
};

/// Registers of the matrices in the shaders of these tests
inline constexpr uint16t        kClipRegister  = 4U;
inline constexpr uint16t        kWorldRegister = 200U;

inline constexpr DlaaShaderInfo kObjectShader  = {
 .worldViewProj = { .first = kClipRegister, .count = 4U},
 .world         = {.first = kWorldRegister, .count = 3U},
};

} // namespace test::dlaa

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_D3D9_DLAA_SCENE_HXX
