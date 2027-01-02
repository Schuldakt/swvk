/// @file dlaa_jitter.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The offset below a pixel that every frame of the scene is drawn with, for DLAA
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_D3D9_DLAA_JITTER_HXX
#define SWVK_D3D9_DLAA_JITTER_HXX

#include <core/config>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief An offset of the picture in pixels, x to the right and y down
///
/// What is at (x, y) without an offset is drawn at (x + offset.x, y + offset.y) with it. NGX takes
/// the same numbers, and motion vectors have the same axes.
struct DlaaOffset {
    float                        x                                                    = 0.0F;
    float                        y                                                    = 0.0F;

    [[nodiscard]] constexpr auto operator==(const DlaaOffset&) const noexcept -> bool = default;
};

/// @brief Calculates a position of the Halton sequence with the bases 2 and 3
/// @param index Number of the position. The first is 1, because 0 is a corner.
/// @returns The position as an offset, from -0.5 up to but not including 0.5
[[nodiscard]] auto getHaltonOffset(uint32t index) noexcept -> DlaaOffset;

/// @brief Goes through the positions, one for each frame that DLAA gets
///
/// Whether a frame is ready for DLAA is only known when its scene has been drawn. So a frame gets
/// an offset if the one before was ready. The first frame of a history has none.
class DlaaJitter {

  public:
    /// @brief Sets the number of positions before the sequence starts again, 0 for no jitter
    ///
    /// There is no offset until the sequence goes on.
    void setPhases(uint32t phases) noexcept;

    /// @returns The offset of the current position, (0, 0) if there is none
    [[nodiscard]] auto offset() const noexcept -> DlaaOffset;

    /// @brief Goes to the next position
    void advance() noexcept { m_index = m_phases != 0U ? (m_index % m_phases) + 1U : 0U; }

    /// @brief Goes to the first position
    void restart() noexcept { m_index = m_phases != 0U ? 1U : 0U; }

    /// @brief Has no offset until the sequence goes on
    void stop() noexcept { m_index = 0U; }

  private:
    uint32t m_phases = 0U;
    /// 0 if there is no offset
    uint32t m_index  = 0U;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DLAA_JITTER_HXX
