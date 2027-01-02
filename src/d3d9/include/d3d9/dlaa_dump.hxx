/// @file dlaa_dump.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Writes what goes into DLAA and what comes out to files, for tools that look at it
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_D3D9_DLAA_DUMP_HXX
#define SWVK_D3D9_DLAA_DUMP_HXX

#include <core/config>

#include <string>
#include <string_view>
#include <vector>

#include <swtor-vk/motion_vectors.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Frames from @ref first to @ref last, both included
struct DlaaFrameRange {
    uint64t                      first                                                    = 0U;
    uint64t                      last                                                     = 0U;

    [[nodiscard]] constexpr auto operator==(const DlaaFrameRange&) const noexcept -> bool = default;
};

/// @brief Reads numbers and ranges like <tt>12,800-815</tt>. Leaves out what is neither.
[[nodiscard]] auto parseDlaaFrames(dakt::string_view text) -> dakt::vector<DlaaFrameRange>;

/// @brief The line in @c frames.txt, with numbers that can be read back without a loss
///
/// Separated by spaces: the frame, both parts of the jitter, whether the history was dropped, and
/// the matrices from the world to clip space, row by row: world, world before, sky, sky before.
[[nodiscard]] auto
describeDlaaDump(uint64t frame, const SwvkMotionCameras& cameras, bool reset) -> dakt::string;

/// @brief Knows which frames are wanted, and where they go
///
/// The folder is in the environment variable @c SWVK_DLAA_DUMP, and the frames are in
/// @c SWVK_DLAA_DUMP_FRAMES. Their numbers are those of @c SWVK_DLAA_LOG.
class DlaaDump {

  public:
    /// @brief Reads the environment
    DlaaDump();

    /// @returns Whether somebody wants files at all
    [[nodiscard]] static auto isRequested() -> bool;

    [[nodiscard]] auto        wants(uint64t frame) const noexcept -> bool;

    /// @brief Adds a frame to @c frames.txt
    void addFrame(uint64t frame, const SwvkMotionCameras& cameras, bool reset) const;

    /// @returns The start of the names of a frame's files, <tt>folder/f000123_</tt>
    [[nodiscard]] auto pathOf(uint64t frame) const -> dakt::string;

  private:
    dakt::string                 m_folder;
    dakt::vector<DlaaFrameRange> m_ranges;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DLAA_DUMP_HXX
