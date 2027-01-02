/// @file dlaa_camera.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Recovers cameras from the matrices that the game gives to its vertex shaders
/// @version 0.1
/// @date 2026-12-28

#ifndef SWVK_D3D9_DLAA_CAMERA_HXX
#define SWVK_D3D9_DLAA_CAMERA_HXX

#include <core/config>

#include <array>
#include <optional>
#include <span>

#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Rows of a matrix for column vectors: <tt>clip[i] = dot(matrix[i], position)</tt>
///
/// The game uploads one row per register. Doubles, because its world coordinates are large.
using DlaaMatrix = dakt::array<dakt::array<double, 4U>, 4U>;

using DlaaVector = dakt::array<double, 3U>;

/// @brief Reads a matrix from constant registers
/// @param rows Three or four registers. A fourth row that is missing is that of an affine matrix.
[[nodiscard]] auto toDlaaMatrix(dakt::span<const Vector4> rows) noexcept -> DlaaMatrix;

[[nodiscard]] auto multiply(const DlaaMatrix& a, const DlaaMatrix& b) noexcept -> DlaaMatrix;

/// @returns The inverse, or nothing if the matrix is singular
[[nodiscard]] auto invert(const DlaaMatrix& matrix) noexcept -> dakt::optional<DlaaMatrix>;

/// @brief How a perspective projection computes the depth buffer's value
///
/// <tt>depth = scale + offset / distance</tt>, with the distance in front of the camera in units of
/// the game. An object at any distance has less than @ref scale, as @ref offset is negative.
struct DlaaDepthMapping {
    double scale  = 0.0;
    double offset = 0.0;

    /// @returns The distance in front of the camera of a value in the depth buffer
    [[nodiscard]] constexpr auto toDistance(double depth) const noexcept -> double {
      return offset / (depth - scale);
    }

    /// @returns The distance with a depth of 0
    [[nodiscard]] constexpr auto nearPlane() const noexcept -> double { return -offset / scale; }
};

/// @brief Reads the mapping of depth from a matrix that ends in clip space
///
/// Works with a world matrix in it, whatever that is, as long as it is affine.
/// @param depthRow Third row
/// @param distanceRow Fourth row
/// @returns The mapping, or nothing if the projection has no perspective
[[nodiscard]] auto getDepthMapping(const Vector4& depthRow, const Vector4& distanceRow) noexcept
  -> dakt::optional<DlaaDepthMapping>;

/// @brief A camera, as far as its matrix tells
struct DlaaCamera {
    /// From the world to clip space, without jitter
    DlaaMatrix       viewProj = {};
    DlaaDepthMapping depth;
    /// Scale of the projection: 1 / tan(half the field of view), horizontal and vertical
    double scaleX       = 0.0;
    double scaleY       = 0.0;
    /// In the world
    DlaaVector position = {};
    /// Of length 1, to the right, up, and in the direction of view
    DlaaVector right    = {};
    DlaaVector up       = {};
    DlaaVector forward  = {};
};

/// @returns The camera of a matrix, or nothing if it is not a perspective one
[[nodiscard]] auto makeDlaaCamera(const DlaaMatrix& viewProj) noexcept
  -> dakt::optional<DlaaCamera>;

/// @brief Combines matrices of one camera that differ by rounding
///
/// Takes the median of each element, so a few matrices of something else do no harm.
/// @param matrices At least one matrix
[[nodiscard]] auto combineMatrices(dakt::span<const DlaaMatrix> matrices) noexcept -> DlaaMatrix;

/// @brief Measures how far apart two matrices place the same points
/// @param camera The camera whose view the points are in, 1, 10 and 100 units away
/// @param other The matrix to compare its own with
/// @param width Width of the picture in pixels
/// @param height Height of the picture in pixels
/// @returns The largest distance in pixels
[[nodiscard]] auto measureDifference(const DlaaCamera& camera,
                                     const DlaaMatrix& other,
                                     uint32t           width,
                                     uint32t           height) noexcept -> double;

/// @returns The distance between two cameras, in units of the game
[[nodiscard]] auto measureMove(const DlaaCamera& a, const DlaaCamera& b) noexcept -> double;

/// @returns The angle between two cameras, around any axis, in degrees
[[nodiscard]] auto measureTurn(const DlaaCamera& a, const DlaaCamera& b) noexcept -> double;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DLAA_CAMERA_HXX
