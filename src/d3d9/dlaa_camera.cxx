/// @file dlaa_camera.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Recovers cameras from the matrices that the game gives to its vertex shaders
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <span>
#include <utility>

#include <d3d9/dlaa_camera.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr usize kDimensions = 3U;

using Row                   = dakt::array<double, 4U>;

auto toRow(const Vector4& vector) noexcept -> Row {
  return {vector.x(), vector.y(), vector.z(), vector.w()};
}

/// @returns The first three components
auto toVector(const Row& row) noexcept -> DlaaVector {
  return {row[0U], row[1U], row[2U]};
}

auto dot(const DlaaVector& a, const DlaaVector& b) noexcept -> double {
  return (a[0U] * b[0U]) + (a[1U] * b[1U]) + (a[2U] * b[2U]);
}

auto scale(const DlaaVector& vector, double factor) noexcept -> DlaaVector {
  return {vector[0U] * factor, vector[1U] * factor, vector[2U] * factor};
}

auto add(const DlaaVector& a, const DlaaVector& b) noexcept -> DlaaVector {
  return {a[0U] + b[0U], a[1U] + b[1U], a[2U] + b[2U]};
}

auto transform(const Row& row, const DlaaVector& position) noexcept -> double {
  return dot(toVector(row), position) + row[3U];
}

/// @returns The index of the element with the largest absolute value among the first three
auto findLargest(const Row& row) noexcept -> usize {
  usize result = 0U;

  for (usize i = 1U; i < kDimensions; i++) {
    if (dakt::abs(row[i]) > dakt::abs(row[result])) {
      result = i;
    }
  }

  return result;
}

auto getDepthMapping(const Row& depthRow, const Row& distanceRow) noexcept
  -> dakt::optional<DlaaDepthMapping> {
  /// Far below what any size of an object gives
  constexpr double kSmallest = 1e-12;

  const usize      Index     = findLargest(distanceRow);

  if (!(dakt::abs(distanceRow[Index]) > kSmallest)) {
    return dakt::nullopt;
  }

  // depth = scale * distance + offset, for every position. So it is true for the rows as well, and
  // the last row of an affine world matrix leaves the offset alone.
  const double dScale = depthRow[Index] / distanceRow[Index];
  return DlaaDepthMapping{.scale = dScale, .offset = depthRow[3U] - (dScale * distanceRow[3U])};
}

} // namespace

auto toDlaaMatrix(dakt::span<const Vector4> rows) noexcept -> DlaaMatrix {
  DlaaMatrix result = {};
  result[3U]        = {0.0, 0.0, 0.0, 1.0};

  for (usize i = 0U; i < dakt::min(rows.size(), result.size()); i++) {
    result[i] = toRow(rows[i]);
  }

  return result;
}

auto multiply(const DlaaMatrix& a, const DlaaMatrix& b) noexcept -> DlaaMatrix {
  DlaaMatrix result = {};

  for (usize i = 0U; i < result.size(); i++) {
    for (usize j = 0U; j < result.size(); j++) {
      result[i][j] = (a[i][0U] * b[0U][j])
                     + (a[i][1U] * b[1U][j])
                     + (a[i][2U] * b[2U][j])
                     + (a[i][3U] * b[3U][j]);
    }
  }

  return result;
}

auto invert(const DlaaMatrix& matrix) noexcept -> dakt::optional<DlaaMatrix> {
  constexpr double kSmallest = 1e-12;

  // Gauss-Jordan elimination with the largest pivot of each column
  DlaaMatrix left            = matrix;
  DlaaMatrix right           = {};

  for (usize i = 0U; i < right.size(); i++) {
    right[i][i] = 1.0;
  }

  for (usize column = 0U; column < left.size(); column++) {
    usize pivot = column;

    for (usize i = column + 1U; i < left.size(); i++) {
      if (dakt::abs(left[i][column]) > dakt::abs(left[pivot][column])) {
        pivot = i;
      }
    }

    // Also true for numbers that are not numbers
    if (!(dakt::abs(left[pivot][column]) > kSmallest)) {
      return dakt::nullopt;
    }

    dakt::swap(left[pivot], left[column]);
    dakt::swap(right[pivot], right[column]);

    const double dFactor = 1.0 / left[column][column];

    for (usize j = 0U; j < left.size(); j++) {
      left[column][j]  *= dFactor;
      right[column][j] *= dFactor;
    }

    for (usize i = 0U; i < left.size(); i++) {
      const double dOther = left[i][column];

      if (i == column || dOther == 0.0) {
        continue;
      }

      for (usize j = 0U; j < left.size(); j++) {
        left[i][j]  -= dOther * left[column][j];
        right[i][j] -= dOther * right[column][j];
      }
    }
  }

  return right;
}

auto getDepthMapping(const Vector4& depthRow, const Vector4& distanceRow) noexcept
  -> dakt::optional<DlaaDepthMapping> {
  return getDepthMapping(toRow(depthRow), toRow(distanceRow));
}

auto makeDlaaCamera(const DlaaMatrix& viewProj) noexcept -> dakt::optional<DlaaCamera> {
  const auto Mapping = getDepthMapping(viewProj[2U], viewProj[3U]);

  if (!Mapping) {
    return dakt::nullopt;
  }

  // The rows of x, y and distance are the axes of the camera, times the scale of the projection
  const DlaaVector X       = toVector(viewProj[0U]);
  const DlaaVector Y       = toVector(viewProj[1U]);
  const DlaaVector W       = toVector(viewProj[3U]);

  const double     dLength = dakt::sqrt(dot(W, W));
  const double     dX      = dakt::sqrt(dot(X, X));
  const double     dY      = dakt::sqrt(dot(Y, Y));

  if (!(dX > 0.0) || !(dY > 0.0)) {
    return dakt::nullopt;
  }

  DlaaCamera result;
  result.viewProj       = viewProj;
  result.depth          = *Mapping;
  result.scaleX         = dX / dLength;
  result.scaleY         = dY / dLength;
  result.right          = scale(X, 1.0 / dX);
  result.up             = scale(Y, 1.0 / dY);
  result.forward        = scale(W, 1.0 / dLength);

  // The position is where x, y and distance are 0
  const DlaaMatrix Axes = {
   viewProj[0U], viewProj[1U], viewProj[3U], Row{0.0, 0.0, 0.0, 1.0}
  };
  const auto Inverse = invert(Axes);

  if (!Inverse) {
    return dakt::nullopt;
  }

  result.position = {(*Inverse)[0U][3U], (*Inverse)[1U][3U], (*Inverse)[2U][3U]};
  return result;
}

auto combineMatrices(dakt::span<const DlaaMatrix> matrices) noexcept -> DlaaMatrix {
  constexpr usize                kMaxCount = 64U;

  const auto                     Used      = matrices.first(dakt::min(matrices.size(), kMaxCount));
  dakt::array<double, kMaxCount> storage   = {};
  const auto                     Values    = dakt::span(storage).first(Used.size());
  DlaaMatrix                     result    = {};

  for (usize i = 0U; i < result.size(); i++) {
    for (usize j = 0U; j < result.size(); j++) {
      dakt::ranges::transform(
        Used, Values.begin(), [i, j](const DlaaMatrix& matrix) -> double { return matrix[i][j]; });

      const auto Middle = Values.begin() + static_cast<ptrdifft>(Values.size() / 2U);
      dakt::ranges::nth_element(Values, Middle);
      result[i][j] = *Middle;
    }
  }

  return result;
}

auto measureDifference(const DlaaCamera& camera,
                       const DlaaMatrix& other,
                       uint32t           width,
                       uint32t           height) noexcept -> double {
  constexpr double kEdge       = 0.8;
  constexpr auto   kDistances  = dakt::to_array<double>({1.0, 10.0, 100.0});
  constexpr auto   kCorners    = dakt::to_array<dakt::array<double, 2U>>({
   {-kEdge, -kEdge},
   { kEdge, -kEdge},
   { kEdge,  kEdge},
   {-kEdge,  kEdge}
  });

  const double     dHalfWidth  = static_cast<double>(width) / 2.0;
  const double     dHalfHeight = static_cast<double>(height) / 2.0;
  double           result      = 0.0;

  for (const auto& corner : kCorners) {
    const DlaaVector Direction = add(camera.forward,
                                     add(scale(camera.right, corner[0U] / camera.scaleX),
                                         scale(camera.up, corner[1U] / camera.scaleY)));

    for (const double dDistance : kDistances) {
      const DlaaVector Point = add(camera.position, scale(Direction, dDistance));

      const double     dW    = transform(other[3U], Point);
      const double     dOwnW = transform(camera.viewProj[3U], Point);
      const double     dX =
        (transform(other[0U], Point) / dW) - (transform(camera.viewProj[0U], Point) / dOwnW);
      const double dY =
        (transform(other[1U], Point) / dW) - (transform(camera.viewProj[1U], Point) / dOwnW);

      result = dakt::max(result, dakt::hypot(dX * dHalfWidth, dY * dHalfHeight));
    }
  }

  return result;
}

auto measureMove(const DlaaCamera& a, const DlaaCamera& b) noexcept -> double {
  const DlaaVector Difference = add(a.position, scale(b.position, -1.0));
  return dakt::sqrt(dot(Difference, Difference));
}

auto measureTurn(const DlaaCamera& a, const DlaaCamera& b) noexcept -> double {
  constexpr double kDegrees = 180.0 / dakt::numbers::pi;
  constexpr double kHalf    = 0.5;

  // The trace of the rotation from one to the other
  const double dTrace       = dot(a.right, b.right) + dot(a.up, b.up) + dot(a.forward, b.forward);
  return dakt::acos(dakt::clamp((dTrace - 1.0) * kHalf, -1.0, 1.0)) * kDegrees;
}

DAKTLIB_END_NAMESPACE_SWVK
