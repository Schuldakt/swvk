/// @file dlaa_jitter.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The offset below a pixel that every frame of the scene is drawn with, for DLAA
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <d3d9/dlaa_jitter.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns The digits of a number behind the point, in reverse order
auto invertDigits(uint32t index, uint32t base) noexcept -> double {
  const double dStep  = 1.0 / static_cast<double>(base);
  double       weight = dStep;
  double       result = 0.0;

  while (index != 0U) {
    result += static_cast<double>(index % base) * weight;
    weight *= dStep;
    index  /= base;
  }

  return result;
}

} // namespace

auto getHaltonOffset(uint32t index) noexcept -> DlaaOffset {
  constexpr double kCenter = 0.5;

  return {.x = static_cast<float>(invertDigits(index, 2U) - kCenter),
          .y = static_cast<float>(invertDigits(index, 3U) - kCenter)};
}

void DlaaJitter::setPhases(uint32t phases) noexcept {
  m_phases = phases;
  stop();
}

auto DlaaJitter::offset() const noexcept -> DlaaOffset {
  return m_index != 0U ? getHaltonOffset(m_index) : DlaaOffset();
}

DAKTLIB_END_NAMESPACE_SWVK
