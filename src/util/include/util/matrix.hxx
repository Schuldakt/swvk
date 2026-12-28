/// @file matrix.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief 4x4 float matrix used for fixed-function transforms
/// @version 0.1
/// @date 2026-12-24

#ifndef SWVK_UTIL_MATRIX_HXX
#define SWVK_UTIL_MATRIX_HXX

#include <core/config>

#include <array>
#include <optional>
#include <ostream>
#include <span>

#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief 4x4 matrix of floats
///
/// Stored as four vectors, so the 16 floats are contiguous. The vector at index @c i holds the
/// elements D3D names @c _i1 to @c _i4.
class Matrix4 {

  public:
    /// @brief Number of vectors, and of components per vector
    static constexpr usize kSize = 4U;

    /// @brief Creates the identity matrix
    constexpr Matrix4() noexcept
        : Matrix4(1.0F) {}

    /// @brief Creates a scalar matrix, @p x times the identity
    constexpr explicit Matrix4(float x) noexcept
        : Matrix4(Vector4(x, 0.0F, 0.0F, 0.0F),
                  Vector4(0.0F, x, 0.0F, 0.0F),
                  Vector4(0.0F, 0.0F, x, 0.0F),
                  Vector4(0.0F, 0.0F, 0.0F, x)) {}

    constexpr Matrix4(const Vector4& v0,
                      const Vector4& v1,
                      const Vector4& v2,
                      const Vector4& v3) noexcept
        : data{v0, v1, v2, v3} {}

    [[nodiscard]] constexpr auto operator[](usize index) noexcept -> Vector4& {
      // Through a span: indexing the array directly is reserved for constant indices
      return dakt::span(data)[index];
    }

    [[nodiscard]] constexpr auto operator[](usize index) const noexcept -> const Vector4& {
      return dakt::span(data)[index];
    }

    [[nodiscard]] constexpr auto operator==(const Matrix4&) const noexcept -> bool = default;

    [[nodiscard]] auto           operator+(const Matrix4& other) const noexcept -> Matrix4;
    [[nodiscard]] auto           operator-(const Matrix4& other) const noexcept -> Matrix4;

    [[nodiscard]] auto           operator*(const Matrix4& m2) const noexcept -> Matrix4;
    [[nodiscard]] auto           operator*(const Vector4& v) const noexcept -> Vector4;
    [[nodiscard]] auto           operator*(float scalar) const noexcept -> Matrix4;

    [[nodiscard]] auto           operator/(float scalar) const noexcept -> Matrix4;

    auto                         operator+=(const Matrix4& other) noexcept -> Matrix4&;
    auto                         operator-=(const Matrix4& other) noexcept -> Matrix4&;
    auto                         operator*=(const Matrix4& other) noexcept -> Matrix4&;

    dakt::array<Vector4, kSize>  data;
};

static_assert(sizeof(Matrix4) == sizeof(Vector4) * Matrix4::kSize);

[[nodiscard]] inline auto operator*(float scalar, const Matrix4& m) noexcept -> Matrix4 {
  return m * scalar;
}

[[nodiscard]] auto transpose(const Matrix4& m) noexcept -> Matrix4;

[[nodiscard]] auto determinant(const Matrix4& m) noexcept -> float;

/// @returns The inverse of @p m, or nothing if the matrix is singular
[[nodiscard]] auto tryInverse(const Matrix4& m) noexcept -> dakt::optional<Matrix4>;

/// @returns The inverse of @p m, or @p m itself if the matrix is singular
[[nodiscard]] auto inverse(const Matrix4& m) noexcept -> Matrix4;

/// @returns The component-wise product of @p a and @p b
[[nodiscard]] auto hadamardProduct(const Matrix4& a, const Matrix4& b) noexcept -> Matrix4;

auto               operator<<(dakt::ostream& os, const Matrix4& m) -> dakt::ostream&;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_MATRIX_HXX
