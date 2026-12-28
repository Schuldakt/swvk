/// @file version.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Decoded driver version
/// @version 0.1
/// @date 2026-12-21

#ifndef SWVK_UTIL_VERSION_HXX
#define SWVK_UTIL_VERSION_HXX

#include <core/config>

#include <format>
#include <string>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Decoded driver version
///
/// Packs major, minor and patch into one 64-bit value so versions compare as integers. Minor and
/// patch keep their low 24 bits.
class Version {
  public:
    constexpr Version() noexcept = default;

    constexpr Version(uint32t major, uint32t minor, uint32t patch) noexcept
        : m_raw(
            (uint64t{major} << kMajorShift) | (uint64t{minor} << kMinorShift) | uint64t{patch}) {}

    [[nodiscard]] constexpr auto major() const noexcept -> uint32t {
      return static_cast<uint32t>(m_raw >> kMajorShift);
    }

    [[nodiscard]] constexpr auto minor() const noexcept -> uint32t {
      return static_cast<uint32t>(m_raw >> kMinorShift) & kFieldMask;
    }

    [[nodiscard]] constexpr auto patch() const noexcept -> uint32t {
      return static_cast<uint32t>(m_raw) & kFieldMask;
    }

    [[nodiscard]] constexpr auto operator<=>(const Version&) const noexcept = default;

    /// @returns The version as "major.minor.patch"
    [[nodiscard]] auto toString() const -> dakt::string {
      return dakt::format("{}.{}.{}", major(), minor(), patch());
    }

    constexpr explicit operator bool() const noexcept { return m_raw != 0U; }

  private:
    static constexpr uint32t kMajorShift = 48U;
    static constexpr uint32t kMinorShift = 24U;
    static constexpr uint32t kFieldMask  = 0xFFFFFFU;

    uint64t                  m_raw       = 0U;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_VERSION_HXX
