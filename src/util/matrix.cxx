/// @file matrix.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief 4x4 float matrix used for fixed-function transforms
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cmath>
#include <limits>
#include <optional>
#include <ostream>

#include <util/matrix.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Adjugate-based inverse before it is divided by the determinant
struct Cofactors {
    /// The inverse multiplied by the determinant
    Matrix4 unscaledInverse;
    float   determinant = 0.0F;
};

auto computeCofactors(const Matrix4& m) noexcept -> Cofactors {
  const float   fCoef00 = (m[2][2] * m[3][3]) - (m[3][2] * m[2][3]);
  const float   fCoef02 = (m[1][2] * m[3][3]) - (m[3][2] * m[1][3]);
  const float   fCoef03 = (m[1][2] * m[2][3]) - (m[2][2] * m[1][3]);

  const float   fCoef04 = (m[2][1] * m[3][3]) - (m[3][1] * m[2][3]);
  const float   fCoef06 = (m[1][1] * m[3][3]) - (m[3][1] * m[1][3]);
  const float   fCoef07 = (m[1][1] * m[2][3]) - (m[2][1] * m[1][3]);

  const float   fCoef08 = (m[2][1] * m[3][2]) - (m[3][1] * m[2][2]);
  const float   fCoef10 = (m[1][1] * m[3][2]) - (m[3][1] * m[1][2]);
  const float   fCoef11 = (m[1][1] * m[2][2]) - (m[2][1] * m[1][2]);

  const float   fCoef12 = (m[2][0] * m[3][3]) - (m[3][0] * m[2][3]);
  const float   fCoef14 = (m[1][0] * m[3][3]) - (m[3][0] * m[1][3]);
  const float   fCoef15 = (m[1][0] * m[2][3]) - (m[2][0] * m[1][3]);

  const float   fCoef16 = (m[2][0] * m[3][2]) - (m[3][0] * m[2][2]);
  const float   fCoef18 = (m[1][0] * m[3][2]) - (m[3][0] * m[1][2]);
  const float   fCoef19 = (m[1][0] * m[2][2]) - (m[2][0] * m[1][2]);

  const float   fCoef20 = (m[2][0] * m[3][1]) - (m[3][0] * m[2][1]);
  const float   fCoef22 = (m[1][0] * m[3][1]) - (m[3][0] * m[1][1]);
  const float   fCoef23 = (m[1][0] * m[2][1]) - (m[2][0] * m[1][1]);

  const Vector4 Fac0    = {fCoef00, fCoef00, fCoef02, fCoef03};
  const Vector4 Fac1    = {fCoef04, fCoef04, fCoef06, fCoef07};
  const Vector4 Fac2    = {fCoef08, fCoef08, fCoef10, fCoef11};
  const Vector4 Fac3    = {fCoef12, fCoef12, fCoef14, fCoef15};
  const Vector4 Fac4    = {fCoef16, fCoef16, fCoef18, fCoef19};
  const Vector4 Fac5    = {fCoef20, fCoef20, fCoef22, fCoef23};

  const Vector4 Vec0    = {m[1][0], m[0][0], m[0][0], m[0][0]};
  const Vector4 Vec1    = {m[1][1], m[0][1], m[0][1], m[0][1]};
  const Vector4 Vec2    = {m[1][2], m[0][2], m[0][2], m[0][2]};
  const Vector4 Vec3    = {m[1][3], m[0][3], m[0][3], m[0][3]};

  const Vector4 Inv0    = (Vec1 * Fac0) - (Vec2 * Fac1) + (Vec3 * Fac2);
  const Vector4 Inv1    = (Vec0 * Fac0) - (Vec2 * Fac3) + (Vec3 * Fac4);
  const Vector4 Inv2    = (Vec0 * Fac1) - (Vec1 * Fac3) + (Vec3 * Fac5);
  const Vector4 Inv3    = (Vec0 * Fac2) - (Vec1 * Fac4) + (Vec2 * Fac5);

  const Vector4 SignA   = {+1.0F, -1.0F, +1.0F, -1.0F};
  const Vector4 SignB   = {-1.0F, +1.0F, -1.0F, +1.0F};
  const Matrix4 Inverse(Inv0 * SignA, Inv1 * SignB, Inv2 * SignA, Inv3 * SignB);

  const Vector4 Row0 = {Inverse[0][0], Inverse[1][0], Inverse[2][0], Inverse[3][0]};
  const Vector4 Dot0 = m[0] * Row0;

  return {.unscaledInverse = Inverse, .determinant = (Dot0.x() + Dot0.y()) + (Dot0.z() + Dot0.w())};
}

} // namespace

auto Matrix4::operator+(const Matrix4& other) const noexcept -> Matrix4 {
  return {data[0] + other.data[0],
          data[1] + other.data[1],
          data[2] + other.data[2],
          data[3] + other.data[3]};
}

auto Matrix4::operator-(const Matrix4& other) const noexcept -> Matrix4 {
  return {data[0] - other.data[0],
          data[1] - other.data[1],
          data[2] - other.data[2],
          data[3] - other.data[3]};
}

auto Matrix4::operator*(const Matrix4& m2) const noexcept -> Matrix4 {
  const auto Column = [this](const Vector4& b) noexcept -> Vector4 {
    return (data[0] * b[0]) + (data[1] * b[1]) + (data[2] * b[2]) + (data[3] * b[3]);
  };

  return {Column(m2[0]), Column(m2[1]), Column(m2[2]), Column(m2[3])};
}

auto Matrix4::operator*(const Vector4& v) const noexcept -> Vector4 {
  const Vector4 Mul0 = data[0] * v[0];
  const Vector4 Mul1 = data[1] * v[1];
  const Vector4 Mul2 = data[2] * v[2];
  const Vector4 Mul3 = data[3] * v[3];

  const Vector4 Add0 = Mul0 + Mul1;
  const Vector4 Add1 = Mul2 + Mul3;

  return Add0 + Add1;
}

auto Matrix4::operator*(float scalar) const noexcept -> Matrix4 {
  return {data[0] * scalar, data[1] * scalar, data[2] * scalar, data[3] * scalar};
}

auto Matrix4::operator/(float scalar) const noexcept -> Matrix4 {
  return {data[0] / scalar, data[1] / scalar, data[2] / scalar, data[3] / scalar};
}

auto Matrix4::operator+=(const Matrix4& other) noexcept -> Matrix4& {
  for (usize i = 0U; i < kSize; i++) {
    (*this)[i] += other[i];
  }

  return *this;
}

auto Matrix4::operator-=(const Matrix4& other) noexcept -> Matrix4& {
  for (usize i = 0U; i < kSize; i++) {
    (*this)[i] -= other[i];
  }

  return *this;
}

auto Matrix4::operator*=(const Matrix4& other) noexcept -> Matrix4& {
  return *this = (*this) * other;
}

auto transpose(const Matrix4& m) noexcept -> Matrix4 {
  Matrix4 result;

  for (usize i = 0U; i < Matrix4::kSize; i++) {
    for (usize j = 0U; j < Matrix4::kSize; j++) {
      result[i][j] = m[j][i];
    }
  }

  return result;
}

auto determinant(const Matrix4& m) noexcept -> float {
  return computeCofactors(m).determinant;
}

auto tryInverse(const Matrix4& m) noexcept -> dakt::optional<Matrix4> {
  // Determinants this close to zero are treated as singular
  constexpr float kSingularFactor = 10.0F;
  constexpr float kSingularLimit  = dakt::numeric_limits<float>::min() * kSingularFactor;

  const Cofactors Result          = computeCofactors(m);

  if (dakt::abs(Result.determinant) <= kSingularLimit) [[unlikely]] {
    return dakt::nullopt;
  }

  return Result.unscaledInverse * (1.0F / Result.determinant);
}

auto inverse(const Matrix4& m) noexcept -> Matrix4 {
  return tryInverse(m).value_or(m);
}

auto hadamardProduct(const Matrix4& a, const Matrix4& b) noexcept -> Matrix4 {
  return {a[0] * b[0], a[1] * b[1], a[2] * b[2], a[3] * b[3]};
}

auto operator<<(dakt::ostream& os, const Matrix4& m) -> dakt::ostream& {
  os << "Matrix4(";

  for (usize i = 0U; i < Matrix4::kSize; i++) {
    os << "\n\t" << m[i];

    if (i + 1U < Matrix4::kSize) {
      os << ", ";
    }
  }

  os << "\n)";
  return os;
}

DAKTLIB_END_NAMESPACE_SWVK
