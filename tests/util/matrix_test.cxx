/// @file matrix_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks Matrix4 on matrices whose results are exact in float
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cmath>
#include <cstdlib>
#include <optional>
#include <sstream>

#include <support/check.hxx>
#include <util/matrix.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr float kHalf    = 0.5F;
constexpr float kTwo     = 2.0F;
constexpr float kThree   = 3.0F;
constexpr float kFour    = 4.0F;
constexpr float kFive    = 5.0F;
constexpr float kNine    = 9.0F;
constexpr float kTen     = 10.0F;
constexpr float kSixteen = 16.0F;
constexpr float kTwenty  = 20.0F;

/// @returns A matrix with small integer elements and determinant 22
auto sample() -> Matrix4 {
  return {
   Vector4(kTwo, 0.0F, 0.0F, 1.0F),
   Vector4(1.0F, kThree, 0.0F, 0.0F),
   Vector4(0.0F, 1.0F, kFour, 0.0F),
   Vector4(0.0F, 0.0F, kTwo, 1.0F),
  };
}

/// @returns Whether every element of @p a is within @p tolerance of @p b
auto isNear(const Matrix4& a, const Matrix4& b, float tolerance) -> bool {
  for (usize i = 0U; i < Matrix4::kSize; i++) {
    for (usize j = 0U; j < Matrix4::kSize; j++) {
      if (dakt::abs(a[i][j] - b[i][j]) > tolerance) {
        return false;
      }
    }
  }

  return true;
}

void checkBasics(test::Checker& checker) {
  const Matrix4 Identity;
  const Matrix4 M = sample();

  checker.check(Identity == Matrix4(1.0F) && Identity[0] == Vector4(1.0F, 0.0F, 0.0F, 0.0F),
                "default is the identity");
  checker.check(Matrix4(kFive)[2] == Vector4(0.0F, 0.0F, kFive, 0.0F), "scalar matrix");
  checker.check(M != Identity && M == sample(), "comparison");

  checker.check(M * Identity == M && Identity * M == M, "identity is neutral");
  checker.check((M + M) == M * kTwo && (kTwo * M) == M * kTwo, "addition and scaling");
  checker.check((M + M) - M == M && (M * kTwo) / kTwo == M, "subtraction and division");

  Matrix4 accumulated  = M;
  accumulated         += M;
  checker.check(accumulated == M * kTwo, "+=");
  accumulated -= M;
  checker.check(accumulated == M, "-=");
  accumulated *= Matrix4(kTwo);
  checker.check(accumulated == M * kTwo, "*=");

  // The vector at index i is multiplied by component i of the argument:
  // (2,0,0,1)*1 + (1,3,0,0)*2 + (0,1,4,0)*3 + (0,0,2,1)*4
  const Vector4 V(1.0F, kTwo, kThree, kFour);
  checker.check(M * V == Vector4(kFour, kNine, kTwenty, kFive), "matrix * vector");

  // Vector i of the product is m * (vector i of the right-hand side)
  const Matrix4 Product = M * transpose(M);
  checker.check(Product[0] == Vector4(kFive, kThree, 0.0F, kTwo), "matrix * matrix, first vector");
  checker.check(Product[1] == Vector4(kThree, kTen, kFour, 0.0F), "matrix * matrix, second vector");

  checker.check(transpose(M)[0] == Vector4(kTwo, 1.0F, 0.0F, 0.0F), "transpose, first vector");
  checker.check(transpose(M)[3] == Vector4(1.0F, 0.0F, 0.0F, 1.0F), "transpose, last vector");
  checker.check(transpose(transpose(M)) == M, "transpose twice");

  checker.check(hadamardProduct(M, M)[2] == Vector4(0.0F, 1.0F, kSixteen, 0.0F), "hadamardProduct");

  dakt::ostringstream stream;
  stream << Matrix4(kTwo);
  checker.check(stream.str()
                  == "Matrix4(\n\tVector4(2, 0, 0, 0), \n\tVector4(0, 2, 0, 0), "
                     "\n\tVector4(0, 0, 2, 0), \n\tVector4(0, 0, 0, 2)\n)",
                "stream output");
}

void checkInverse(test::Checker& checker) {
  constexpr float kDeterminant = 22.0F;
  constexpr float kTolerance   = 1.0e-6F;

  const Matrix4   M            = sample();

  checker.check(determinant(Matrix4()) == 1.0F, "determinant of the identity");
  checker.check(determinant(Matrix4(kTwo)) == kSixteen, "determinant of a scalar matrix");
  checker.check(determinant(M) == kDeterminant, "determinant");
  checker.check(determinant(transpose(M)) == kDeterminant, "determinant of the transpose");

  const dakt::optional<Matrix4> Inverse = tryInverse(M);
  checker.check(Inverse.has_value(), "regular matrix has an inverse");

  if (Inverse.has_value()) {
    checker.check(isNear(*Inverse * M, Matrix4(), kTolerance), "inverse * m is the identity");
    checker.check(isNear(M * *Inverse, Matrix4(), kTolerance), "m * inverse is the identity");
    checker.check(inverse(M) == *Inverse, "inverse agrees with tryInverse");
  }

  checker.check(tryInverse(Matrix4(kTwo)) == Matrix4(kHalf), "inverse of a scalar matrix");

  Matrix4 singular = M;
  singular[3]      = singular[2];
  checker.check(determinant(singular) == 0.0F && !tryInverse(singular).has_value(),
                "singular matrix has no inverse");
  checker.check(inverse(singular) == singular, "inverse of a singular matrix is the matrix");
}

auto run() -> int {
  test::Checker checker;

  checkBasics(checker);
  checkInverse(checker);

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
