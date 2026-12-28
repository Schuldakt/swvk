/// @file vector.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Four-component vector used for shader constants and fixed-function state
/// @version 0.1
/// @date 2026-12-24

#ifndef SWVK_UTIL_VECTOR_HXX
#define SWVK_UTIL_VECTOR_HXX

#include <core/config>

#include <array>
#include <cmath>
#include <ostream>
#include <span>
#include <utility>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Four-component vector
///
/// The components are stored in @c data, in x, y, z, w order, so a vector can be copied or loaded
/// into SIMD registers directly. @c x() ... @c w() name the components.
/// @tparam T Component type
template <typename T> struct Vector4Base {
    /// @brief Number of components
    static constexpr usize kSize = 4;

    /// @brief Components, in x, y, z, w order
    dakt::array<T, kSize> data{};

    /// @brief Creates a vector with every component value-initialized
    constexpr Vector4Base() noexcept = default;

    /// @brief Creates a vector with every component set to @p splat
    /// @param splat Value of every component
    constexpr explicit Vector4Base(T splat) noexcept
        : data{splat, splat, splat, splat} {}

    /// @brief Creates a vector from its components
    constexpr Vector4Base(T x, T y, T z, T w) noexcept
        : data{x, y, z, w} {}

    /// @brief Creates a vector from an array of components
    /// @param xyzw Components, in x, y, z, w order
    constexpr explicit Vector4Base(const dakt::array<T, kSize>& xyzw) noexcept
        : data(xyzw) {}

    /// @brief Returns the component at @p index
    /// @param index Component index, less than @c kSize
    [[nodiscard]] constexpr auto operator[](usize index) noexcept -> T& {
      // Through a span: indexing the array directly is reserved for constant indices
      return dakt::span(data)[index];
    }

    /// @copydoc operator[](usize)
    [[nodiscard]] constexpr auto operator[](usize index) const noexcept -> const T& {
      return dakt::span(data)[index];
    }

    /// @brief Returns the x component
    template <typename Self> [[nodiscard]] constexpr auto x(this Self&& self) noexcept -> auto&& {
      return dakt::forward<Self>(self).data[0];
    }

    /// @brief Returns the y component
    template <typename Self> [[nodiscard]] constexpr auto y(this Self&& self) noexcept -> auto&& {
      return dakt::forward<Self>(self).data[1];
    }

    /// @brief Returns the z component
    template <typename Self> [[nodiscard]] constexpr auto z(this Self&& self) noexcept -> auto&& {
      return dakt::forward<Self>(self).data[2];
    }

    /// @brief Returns the w component
    template <typename Self> [[nodiscard]] constexpr auto w(this Self&& self) noexcept -> auto&& {
      return dakt::forward<Self>(self).data[3];
    }

    /// @brief Compares every component. @c != is synthesized from this.
    [[nodiscard]] constexpr auto operator==(const Vector4Base& other) const noexcept
      -> bool = default;

    [[nodiscard]] constexpr auto operator-() const noexcept -> Vector4Base {
      return {-x(), -y(), -z(), -w()};
    }

    [[nodiscard]] constexpr auto operator+(const Vector4Base& other) const noexcept -> Vector4Base {
      return {x() + other.x(), y() + other.y(), z() + other.z(), w() + other.w()};
    }

    [[nodiscard]] constexpr auto operator-(const Vector4Base& other) const noexcept -> Vector4Base {
      return {x() - other.x(), y() - other.y(), z() - other.z(), w() - other.w()};
    }

    [[nodiscard]] constexpr auto operator*(T scalar) const noexcept -> Vector4Base {
      return {scalar * x(), scalar * y(), scalar * z(), scalar * w()};
    }

    [[nodiscard]] constexpr auto operator*(const Vector4Base& other) const noexcept -> Vector4Base {
      return {x() * other.x(), y() * other.y(), z() * other.z(), w() * other.w()};
    }

    [[nodiscard]] constexpr auto operator/(const Vector4Base& other) const noexcept -> Vector4Base {
      return {x() / other.x(), y() / other.y(), z() / other.z(), w() / other.w()};
    }

    [[nodiscard]] constexpr auto operator/(T scalar) const noexcept -> Vector4Base {
      return {x() / scalar, y() / scalar, z() / scalar, w() / scalar};
    }

    constexpr auto operator+=(const Vector4Base& other) noexcept -> Vector4Base& {
      x() += other.x();
      y() += other.y();
      z() += other.z();
      w() += other.w();
      return *this;
    }

    constexpr auto operator-=(const Vector4Base& other) noexcept -> Vector4Base& {
      x() -= other.x();
      y() -= other.y();
      z() -= other.z();
      w() -= other.w();
      return *this;
    }

    constexpr auto operator*=(T scalar) noexcept -> Vector4Base& {
      x() *= scalar;
      y() *= scalar;
      z() *= scalar;
      w() *= scalar;
      return *this;
    }

    constexpr auto operator/=(T scalar) noexcept -> Vector4Base& {
      x() /= scalar;
      y() /= scalar;
      z() /= scalar;
      w() /= scalar;
      return *this;
    }
};

/// @brief Multiplies every component of @p vector by @p scalar
template <typename T>
[[nodiscard]] constexpr auto operator*(T scalar, const Vector4Base<T>& vector) noexcept
  -> Vector4Base<T> {
  return vector * scalar;
}

/// @brief Returns the dot product of @p a and @p b
template <typename T>
[[nodiscard]] constexpr auto dot(const Vector4Base<T>& a, const Vector4Base<T>& b) noexcept
  -> float {
  return static_cast<float>(a.x() * b.x() + a.y() * b.y() + a.z() * b.z() + a.w() * b.w());
}

/// @brief Returns the squared length of @p a
template <typename T>
[[nodiscard]] constexpr auto lengthSqr(const Vector4Base<T>& a) noexcept -> T {
  return static_cast<T>(dot(a, a));
}

/// @brief Returns the length of @p a
template <typename T> [[nodiscard]] auto length(const Vector4Base<T>& a) noexcept -> float {
  return dakt::sqrt(static_cast<float>(lengthSqr(a)));
}

/// @brief Returns @p a scaled to unit length
template <typename T>
[[nodiscard]] auto normalize(const Vector4Base<T>& a) noexcept -> Vector4Base<T> {
  return a * static_cast<T>(1.0F / length(a));
}

template <typename T>
auto operator<<(dakt::ostream& os, const Vector4Base<T>& v) -> dakt::ostream& {
  return os << "Vector4(" << v.x() << ", " << v.y() << ", " << v.z() << ", " << v.w() << ")";
}

using Vector4  = Vector4Base<float>;
using Vector4i = Vector4Base<int>;

static_assert(sizeof(Vector4) == sizeof(float) * Vector4::kSize);
static_assert(sizeof(Vector4i) == sizeof(int) * Vector4i::kSize);

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_VECTOR_HXX
