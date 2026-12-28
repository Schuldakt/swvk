/// @file vector_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares Vector4Base with the arithmetic of the DXVK Vector4Base
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cmath>
#include <cstdlib>
#include <sstream>

#include <support/check.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Applies @p op to each pair of components, the way upstream writes every operator out
template <typename T, typename Op>
auto perComponent(const Vector4Base<T>& a, const Vector4Base<T>& b, Op op) -> dakt::array<T, 4> {
  return {op(a.x(), b.x()), op(a.y(), b.y()), op(a.z(), b.z()), op(a.w(), b.w())};
}

template <typename T>
void checkArithmetic(test::Checker& checker, T two, T three, T five, T seven) {
  using Vec = Vector4Base<T>;

  const Vec A(two, three, five, seven);
  const Vec B(seven, five, three, two);

  checker.check(Vec().data == dakt::array<T, 4>{}, "default is zero");
  checker.check(Vec(three) == Vec(three, three, three, three), "splat");
  checker.check(Vec(dakt::array<T, 4>{two, three, five, seven}) == A, "from array");
  checker.check(A != B && A == A, "comparison");

  checker.check(A.x() == two && A.y() == three && A.z() == five && A.w() == seven, "accessors");
  checker.check(A[0] == two && A[1] == three && A[2] == five && A[3] == seven, "index");

  const auto Add = [](T l, T r) -> T { return l + r; };
  const auto Sub = [](T l, T r) -> T { return l - r; };
  const auto Mul = [](T l, T r) -> T { return l * r; };
  const auto Div = [](T l, T r) -> T { return l / r; };

  checker.check((A + B).data == perComponent(A, B, Add), "+");
  checker.check((A - B).data == perComponent(A, B, Sub), "-");
  checker.check((A * B).data == perComponent(A, B, Mul), "* vector");
  checker.check((A / B).data == perComponent(A, B, Div), "/ vector");
  checker.check((A * three).data == perComponent(A, Vec(three), Mul), "* scalar");
  checker.check((three * A) == (A * three), "scalar *");
  checker.check((A / two).data == perComponent(A, Vec(two), Div), "/ scalar");
  checker.check((-A).data == perComponent(Vec(), A, Sub), "negate");

  Vec c  = A;
  c     += B;
  checker.check(c == A + B, "+=");
  c -= B;
  checker.check(c == A, "-=");
  c *= three;
  checker.check(c == A * three, "*=");
  c /= three;
  checker.check(c == A, "/=");

  c[2]  = seven;
  c.w() = two;
  checker.check(c == Vec(two, three, seven, two), "writes through index and accessor");

  // dot and length use the upstream formulas: the sum is formed in T and returned as float
  const auto Dot =
    static_cast<float>((A.x() * B.x()) + (A.y() * B.y()) + (A.z() * B.z()) + (A.w() * B.w()));
  checker.check(dot(A, B) == Dot, "dot");

  const auto Squared = static_cast<T>(dot(A, A));
  checker.check(lengthSqr(A) == Squared, "lengthSqr");
  checker.check(length(A) == dakt::sqrt(static_cast<float>(Squared)), "length");
  checker.check(normalize(A) == A * static_cast<T>(1.0F / length(A)), "normalize");

  dakt::ostringstream expected;
  expected << "Vector4(" << two << ", " << three << ", " << five << ", " << seven << ")";
  dakt::ostringstream actual;
  actual << A;
  checker.check(actual.str() == expected.str(), "stream output");
}

auto run() -> int {
  constexpr float kTwo      = 2.0F;
  constexpr float kThree    = 3.0F;
  constexpr float kFive     = 5.5F;
  constexpr float kSeven    = 7.25F;

  constexpr int   kIntFive  = 5;
  constexpr int   kIntSeven = 7;

  test::Checker   checker;

  checkArithmetic<float>(checker, kTwo, kThree, kFive, kSeven);
  checkArithmetic<int>(checker, 2, 3, kIntFive, kIntSeven);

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
