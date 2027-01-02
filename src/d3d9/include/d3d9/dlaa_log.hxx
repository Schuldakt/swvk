/// @file dlaa_log.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Counts what the DLAA analysis found, and writes it to a file on request
/// @version 0.1
/// @date 2026-12-28

#ifndef SWVK_D3D9_DLAA_LOG_HXX
#define SWVK_D3D9_DLAA_LOG_HXX

#include <core/config>

#include <array>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include <d3d9/dlaa_frame.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Upper limits in pixels for the error of single matrices, the last class has none
inline constexpr dakt::array<double, 6U> kDlaaErrorLimits = {0.001, 0.01, 0.05, 0.1, 0.5, 1.0};

/// @brief What a frame cost on the thread of the game
struct DlaaCost {
    /// Processor time of the analysis, in clock cycles
    uint64t cycles          = 0U;
    /// How often the viewport was set only because of the jitter
    uint32t viewportUpdates = 0U;
    /// Objects that were drawn once more for their motion
    uint32t movingObjects   = 0U;
};

/// @brief Sums of the frames so far
struct DlaaTotals {
    uint64t frames                                                 = 0U;
    /// Indexed with @ref DlaaFrameState
    dakt::array<uint64t, kDlaaFrameStateCount> states              = {};
    uint64t                                    resetFrames         = 0U;
    /// One for each bit of @ref DlaaReset. A frame can have several.
    dakt::array<uint64t, kDlaaResetCount> resets                   = {};
    /// Ready frames by the largest error of the world camera, see @ref kDlaaErrorLimits
    dakt::array<uint64t, kDlaaErrorLimits.size() + 1U> errors      = {};
    uint64t                                            lateFrames  = 0U;
    uint64t                                            earlyFrames = 0U;
    /// Processor time of the analysis in ready frames, in clock cycles
    uint64t cycles                                                 = 0U;
    /// How often the viewport was set in ready frames only because of the jitter
    uint64t viewportUpdates                                        = 0U;
    /// Objects that were drawn once more in ready frames
    uint64t movingObjects                                          = 0U;
    /// Frames with a scene that was drawn with an offset, but that cannot get DLAA
    uint64t wastedFrames                                           = 0U;

    /// @brief Adds a frame
    void add(const DlaaFrame& frame, const DlaaCost& cost) noexcept;
};

/// @returns Why DLAA forgot the frames before
[[nodiscard]] auto describeResets(DlaaResetFlags resets) -> dakt::string;

/// @brief Describes the frames so far in a line for the log
/// @param cyclesPerSecond Rate of the clock, 0 if it is not known
[[nodiscard]] auto describeDlaaTotals(const DlaaTotals& totals, double cyclesPerSecond)
  -> dakt::string;

/// @brief Collects the frames
///
/// If somebody asks for them, the log gets a line with the sums at the end and every few thousand
/// frames, because programs that replay a trace do not destroy the device. With the path of a file
/// in the environment variable @c SWVK_DLAA_LOG, all frames are written there, with a list of their
/// passes.
class DlaaLog {

  public:
    /// @brief Opens the file if there is a path in the environment
    /// @param logsTotals Whether the log gets the sums
    explicit DlaaLog(bool logsTotals);
    /// @brief Logs the sums
    ~DlaaLog();

    DlaaLog(const DlaaLog&)                    = delete;
    DlaaLog(DlaaLog&&)                         = delete;
    auto operator=(const DlaaLog&) -> DlaaLog& = delete;
    auto operator=(DlaaLog&&) -> DlaaLog&      = delete;

    /// @returns Whether there is a file, so that somebody wants the passes
    [[nodiscard]] auto hasFile() const noexcept -> bool { return m_has_file; }

    /// @brief Adds a draw to the passes of the frame
    /// @param sampled The render targets that the pixel shader reads
    void
    addDraw(const DlaaDraw& draw, const DlaaDrawInfo& info, dakt::span<const DlaaSurface> sampled);

    void addClear(const DlaaSurface& target, uint32t flags);

    void addCopy(const DlaaSurface& source, const DlaaSurface& destination, bool isDepth);

    void endFrame(const DlaaFrame& frame, const DlaaCost& cost);

    [[nodiscard]] auto totals() const noexcept -> const DlaaTotals& { return m_totals; }

  private:
    DlaaTotals     m_totals;
    dakt::ofstream m_file;
    bool           m_has_file = false;
    bool           m_logs_totals;

    /// To find out the rate of the clock
    uint64t m_start_cycles;
    int64t  m_start_time;

    /// The surfaces so far. The index is the name in the file.
    dakt::vector<DlaaSurface> m_surfaces;
    /// The passes of the frame, and the last one with its number of draws
    dakt::string m_passes;
    dakt::string m_pass;
    uint32t      m_pass_draws = 0U;

    /// @brief Logs the sums if somebody asked for them
    void               logTotals() const;

    [[nodiscard]] auto nameOf(const DlaaSurface& surface) -> dakt::string;

    /// @brief Counts a draw in the last pass, or begins another one
    void addToPass(dakt::string&& pass);
    void flushPass();
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DLAA_LOG_HXX
