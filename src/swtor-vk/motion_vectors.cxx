/// @file motion_vectors.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Motion vectors of what only moves because the camera does, from the depth buffer
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>

#include <swtor-vk/motion_vectors.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr double kHalf = 0.5;

using Row              = dakt::array<double, 4U>;

auto dot(const Row& a, const Row& b) noexcept -> double {
  return (a[0U] * b[0U]) + (a[1U] * b[1U]) + (a[2U] * b[2U]) + (a[3U] * b[3U]);
}

/// @returns <tt>a + b * factor</tt>
auto addScaled(const Row& a, const Row& b, double factor) noexcept -> Row {
  Row result = {};

  for (usize i = 0U; i < result.size(); i++) {
    result[i] = a[i] + (b[i] * factor);
  }

  return result;
}

auto scale(const Row& row, double factor) noexcept -> Row {
  return addScaled({}, row, factor);
}

auto transform(const SwvkMotionMatrix& matrix, const Row& vector) noexcept -> Row {
  return {dot(matrix[0U], vector),
          dot(matrix[1U], vector),
          dot(matrix[2U], vector),
          dot(matrix[3U], vector)};
}

auto multiply(const SwvkMotionMatrix& a, const SwvkMotionMatrix& b) noexcept -> SwvkMotionMatrix {
  SwvkMotionMatrix result = {};

  for (usize i = 0U; i < result.size(); i++) {
    for (usize j = 0U; j < b.size(); j++) {
      result[i] = addScaled(result[i], b[j], a[i][j]);
    }
  }

  return result;
}

/// @returns The inverse, or nothing if the matrix is singular
auto invert(const SwvkMotionMatrix& matrix) noexcept -> dakt::optional<SwvkMotionMatrix> {
  constexpr double kSmallest = 1e-12;

  // Gauss-Jordan elimination with the largest pivot of each column
  SwvkMotionMatrix left      = matrix;
  SwvkMotionMatrix right     = {};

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
    left[column]         = scale(left[column], dFactor);
    right[column]        = scale(right[column], dFactor);

    for (usize i = 0U; i < left.size(); i++) {
      if (i != column) {
        const double dOther = -left[i][column];
        left[i]             = addScaled(left[i], left[column], dOther);
        right[i]            = addScaled(right[i], right[column], dOther);
      }
    }
  }

  return right;
}

/// @returns The value in the depth buffer of what is infinitely far away, or 0 without perspective
auto getPivot(const SwvkMotionMatrix& viewProj, const SwvkMotionCameras& cameras) noexcept
  -> float {
  const Row    Depth    = {viewProj[2U][0U], viewProj[2U][1U], viewProj[2U][2U], 0.0};
  const Row    Distance = {viewProj[3U][0U], viewProj[3U][1U], viewProj[3U][2U], 0.0};

  const double dLength  = dot(Distance, Distance);

  if (!(dLength > 0.0)) {
    return 0.0F;
  }

  const double dDepth = dot(Depth, Distance) / dLength;
  return static_cast<float>(cameras.minDepth + (dDepth * (cameras.maxDepth - cameras.minDepth)));
}

auto toFloats(const Row& row) noexcept -> dakt::array<float, 4U> {
  return {static_cast<float>(row[0U]),
          static_cast<float>(row[1U]),
          static_cast<float>(row[2U]),
          static_cast<float>(row[3U])};
}

auto makeTransform(const SwvkMotionCamera&  camera,
                   const SwvkMotionCameras& cameras,
                   float                    pivot) noexcept -> SwvkMotionTransform {
  const auto Inverse = invert(camera.current);

  if (!Inverse) {
    return {};
  }

  // Exactly zero if the camera stands still, which a product with the inverse is not
  SwvkMotionMatrix difference = {};

  for (usize i = 0U; i < difference.size(); i++) {
    difference[i] = addScaled(camera.previous[i], camera.current[i], -1.0);
  }

  const double dHalfWidth       = static_cast<double>(cameras.extent.width) * kHalf;
  const double dHalfHeight      = static_cast<double>(cameras.extent.height) * kHalf;
  const double dDepthRange      = cameras.maxDepth - cameras.minDepth;

  // Clip space of the pixel at the center. What is there would be at another place without jitter.
  const double dCenterX         = -cameras.jitter[0U] / dHalfWidth;
  const double dCenterY         = cameras.jitter[1U] / dHalfHeight;

  // From (pixel - center, depth - pivot, 1) to clip space with a last coordinate of 1
  const SwvkMotionMatrix ToClip = {
   Row{1.0 / dHalfWidth,                0.0,               0.0,                                                      dCenterX},
   Row{             0.0, -1.0 / dHalfHeight,               0.0,                                                      dCenterY},
   Row{             0.0,                0.0, 1.0 / dDepthRange, (static_cast<double>(pivot) - cameras.minDepth) / dDepthRange},
   Row{             0.0,                0.0,               0.0,                                                           1.0}
  };

  // How far the position in clip space differs in the previous frame
  const SwvkMotionMatrix Delta = multiply(multiply(difference, *Inverse), ToClip);

  return {
   .x = toFloats(scale(addScaled(Delta[0U], Delta[3U], -dCenterX), dHalfWidth)),
   .y = toFloats(scale(addScaled(Delta[1U], Delta[3U], -dCenterY), -dHalfHeight)),
   .w = toFloats(Delta[3U]),
  };
}

} // namespace

auto makeMotionVectorInfo(const SwvkMotionCameras& cameras) -> SwvkMotionVectorInfo {
  SwvkMotionVectorInfo result;
  result.worldPivot = getPivot(cameras.world.current, cameras);
  result.skyPivot   = getPivot(cameras.sky.current, cameras);
  result.world      = makeTransform(cameras.world, cameras, result.worldPivot);
  result.sky        = makeTransform(cameras.sky, cameras, result.skyPivot);
  result.center     = {static_cast<float>(static_cast<double>(cameras.extent.width) * kHalf),
                       static_cast<float>(static_cast<double>(cameras.extent.height) * kHalf)};
  result.extent     = {cameras.extent.width, cameras.extent.height};
  result.skyDepth   = static_cast<float>(cameras.skyDepth);
  return result;
}

auto referenceMotion(const SwvkMotionCameras& cameras, double pixelX, double pixelY, double depth)
  -> dakt::array<double, 2U> {
  // As the shader compares them
  const bool              bSky = static_cast<float>(depth) >= static_cast<float>(cameras.skyDepth);
  const SwvkMotionCamera& camera  = bSky ? cameras.sky : cameras.world;
  const auto              Inverse = invert(camera.current);

  if (!Inverse) {
    return {};
  }

  const auto Width  = static_cast<double>(cameras.extent.width);
  const auto Height = static_cast<double>(cameras.extent.height);

  // Where the pixel would be without jitter
  const double dX   = pixelX - cameras.jitter[0U];
  const double dY   = pixelY - cameras.jitter[1U];

  const Row    Clip = {
   (2.0 * dX / Width) - 1.0,
   1.0 - (2.0 * dY / Height),
   (depth - cameras.minDepth) / (cameras.maxDepth - cameras.minDepth),
   1.0,
  };

  const Row Previous = transform(camera.previous, transform(*Inverse, Clip));

  if (Previous[3U] <= 0.0) {
    return {};
  }

  const double dPreviousX = ((Previous[0U] / Previous[3U]) + 1.0) * kHalf * Width;
  const double dPreviousY = (1.0 - (Previous[1U] / Previous[3U])) * kHalf * Height;

  return {dakt::clamp(dPreviousX - dX, -kMaxMotion, kMaxMotion),
          dakt::clamp(dPreviousY - dY, -kMaxMotion, kMaxMotion)};
}

DAKTLIB_END_NAMESPACE_SWVK
