/// @file dlaa_log.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Counts what the DLAA analysis found, and writes it to a file on request
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <algorithm>
#include <array>
#include <format>
#include <ios>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_jitter.hxx>
#include <d3d9/dlaa_log.hxx>
#include <intrin.h>
#include <log/log.hxx>
#include <util/env.hxx>
#include <util/time.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr dakt::array<dakt::string_view, kDlaaFrameStateCount> kStateNames = {
 "ready", "no scene", "no point", "no camera"};

constexpr dakt::array<dakt::string_view, kDlaaResetCount> kResetNames = {
 "no history", "device", "size", "projection", "move", "turn"};

/// Indexed with @ref DlaaDrawClass
constexpr dakt::array<dakt::string_view, kDlaaDrawClassCount> kClassNames  = {"other",
                                                                              "fullscreen",
                                                                              "interface",
                                                                              "offscreen",
                                                                              "shadow",
                                                                              "prepass",
                                                                              "static",
                                                                              "skinned",
                                                                              "wind",
                                                                              "light",
                                                                              "blended"};

constexpr double                                              kUsPerSecond = 1e6;

/// The sums are logged once in this many frames
constexpr uint64t kTotalsInterval                                          = 4'096U;
/// The file is written to at least once in this many frames
constexpr uint64t kFlushInterval                                           = 32U;

auto              toIndex(double error) noexcept -> usize {
  return static_cast<usize>(dakt::ranges::lower_bound(kDlaaErrorLimits, error)
                            - kDlaaErrorLimits.begin());
}

/// @returns The time in nanoseconds, from any point in the past
auto getTime() noexcept -> int64t {
  return HighResolutionClock::now().time_since_epoch().count();
}

void appendCamera(dakt::string& text, const dakt::optional<DlaaSceneCamera>& camera) {
  if (!camera) {
    // As many columns as below
    text += "\t0\t0\t\t\t\t\t\t\t\t\t\t\t\t\t\t";
    return;
  }

  const DlaaCamera& data = camera->camera;
  text += dakt::format("\t{}\t{}\t{:.6f}\t{:.6f}\t{:.7f}\t{:.6f}\t{:.6f}\t{:.4f}\t{:.4f}\t{:.4f}"
                       "\t{:.6f}\t{:.6f}\t{:.6f}\t{:.6f}\t{:.7f}\t{:.7f}",
                       camera->draws,
                       camera->samples,
                       camera->medianError,
                       camera->largestError,
                       data.depth.scale,
                       data.depth.offset,
                       data.scaleX,
                       data.position[0U],
                       data.position[1U],
                       data.position[2U],
                       data.forward[0U],
                       data.forward[1U],
                       data.forward[2U],
                       data.scaleY,
                       camera->lowestScale,
                       camera->highestScale);
}

} // namespace

void DlaaTotals::add(const DlaaFrame& frame, const DlaaCost& cost) noexcept {
  frames                                  += 1U;
  states[static_cast<usize>(frame.state)] += 1U;
  lateFrames                              += frame.lateDraws != 0U ? 1U : 0U;
  earlyFrames                             += frame.earlyInterface != 0U ? 1U : 0U;

  if (frame.state != DlaaFrameState::kReady || !frame.world) {
    wastedFrames +=
      frame.state != DlaaFrameState::kNoScene && frame.jitter != DlaaOffset() ? 1U : 0U;
    return;
  }

  cycles                                     += cost.cycles;
  viewportUpdates                            += cost.viewportUpdates;
  movingObjects                              += cost.movingObjects;
  resetFrames                                += frame.reset.isClear() ? 0U : 1U;
  errors[toIndex(frame.world->largestError)] += 1U;

  for (usize i = 0U; i < resets.size(); i++) {
    resets[i] += (static_cast<uint32t>(frame.reset.raw()) >> i) & 1U;
  }
}

auto describeResets(DlaaResetFlags resets) -> dakt::string {
  dakt::string text;

  for (usize i = 0U; i < kResetNames.size(); i++) {
    if ((resets.raw() & (1U << i)) != 0U) {
      text += dakt::format("{}{}", text.empty() ? "" : ", ", kResetNames[i]);
    }
  }

  return text;
}

auto describeDlaaTotals(const DlaaTotals& totals, double cyclesPerSecond) -> dakt::string {
  dakt::string text = dakt::format("DLAA analysis: {} frames,", totals.frames);

  for (usize i = 0U; i < kStateNames.size(); i++) {
    text += dakt::format("{} {} {}", i != 0U ? "," : "", kStateNames[i], totals.states[i]);
  }

  text += dakt::format("; {} resets:", totals.resetFrames);

  for (usize i = 0U; i < kResetNames.size(); i++) {
    text += dakt::format("{} {} {}", i != 0U ? "," : "", kResetNames[i], totals.resets[i]);
  }

  text += "; largest camera error in pixels:";

  for (usize i = 0U; i < kDlaaErrorLimits.size(); i++) {
    text += dakt::format(" <={} {},", kDlaaErrorLimits[i], totals.errors[i]);
  }

  text += dakt::format(" more {}; frames with scene after the point {}, interface before it {}",
                       totals.errors.back(),
                       totals.lateFrames,
                       totals.earlyFrames);

  if (const uint64t Ready = totals.states[static_cast<usize>(DlaaFrameState::kReady)];
      Ready != 0U && cyclesPerSecond > 0.0) {
    text += dakt::format("; {:.1f} us per frame",
                         kUsPerSecond
                           * static_cast<double>(totals.cycles)
                           / static_cast<double>(Ready)
                           / cyclesPerSecond);
  }

  if (const uint64t Ready = totals.states[static_cast<usize>(DlaaFrameState::kReady)];
      Ready != 0U) {
    text += dakt::format("; {:.1f} viewport updates per frame for the jitter",
                         static_cast<double>(totals.viewportUpdates) / static_cast<double>(Ready));
    text += dakt::format("; {:.1f} moving objects per frame",
                         static_cast<double>(totals.movingObjects) / static_cast<double>(Ready));
  }

  text += dakt::format("; jitter without DLAA {}", totals.wastedFrames);
  return text;
}

DlaaLog::DlaaLog(bool logsTotals)
    : m_logs_totals(logsTotals)
    , m_start_cycles(__rdtsc())
    , m_start_time(getTime()) {
  const dakt::string Path = env::getEnvVar("SWVK_DLAA_LOG");

  if (Path.empty()) {
    return;
  }

  m_file.open(Path, dakt::ios::binary | dakt::ios::trunc);
  m_has_file = m_file.good();

  if (!m_has_file) {
    Logger::warn("DlaaLog: The file in SWVK_DLAA_LOG cannot be written");
    return;
  }

  m_file << "frame\tstate\treset\tcopied\twidth\theight\tcolor\tdepth\tlate\tearly\tmove\tturn\t"
            "cycles\tjitter_x\tjitter_y\tviewports\tobjects";

  for (const dakt::string_view Name : kClassNames) {
    m_file << "\tn_" << Name;
  }

  for (const dakt::string_view Name : {"world", "sky"}) {
    for (const dakt::string_view Column : {"draws",
                                           "samples",
                                           "median",
                                           "largest",
                                           "scale",
                                           "offset",
                                           "fx",
                                           "x",
                                           "y",
                                           "z",
                                           "dx",
                                           "dy",
                                           "dz",
                                           "fy",
                                           "lowest",
                                           "highest"}) {
      m_file << '\t' << Name << '_' << Column;
    }
  }

  m_file << "\tpasses\n";
}

DlaaLog::~DlaaLog() {
  try {
    logTotals();
  } catch (...) {
    // The numbers are not worth more than this
    m_has_file = false;
  }
}

void DlaaLog::logTotals() const {
  constexpr double kNsPerSecond = 1e9;

  if (!m_logs_totals) {
    return;
  }

  const double dSeconds = static_cast<double>(getTime() - m_start_time) / kNsPerSecond;
  const double dRate =
    dSeconds > 0.0 ? static_cast<double>(__rdtsc() - m_start_cycles) / dSeconds : 0.0;
  Logger::info(describeDlaaTotals(m_totals, dRate));
}

auto DlaaLog::nameOf(const DlaaSurface& surface) -> dakt::string {
  if (surface.id == nullptr) {
    return "-";
  }

  const auto Entry = dakt::ranges::find_if(
    m_surfaces, [&surface](const DlaaSurface& other) -> bool { return other == surface; });
  const auto Index = static_cast<usize>(Entry - m_surfaces.begin());

  if (Entry == m_surfaces.end()) {
    m_surfaces.push_back(surface);
  }

  return dakt::format("{}:{}x{}", Index, surface.width, surface.height);
}

void DlaaLog::addDraw(const DlaaDraw&               draw,
                      const DlaaDrawInfo&           info,
                      dakt::span<const DlaaSurface> sampled) {
  constexpr dakt::array<dakt::string_view, 3U> kCameras = {"", "/w", "/s"};

  dakt::string pass = dakt::format("{}{}{}{} {} {}",
                                   info.isPoint ? "POINT " : "",
                                   kClassNames[static_cast<usize>(info.drawClass)],
                                   kCameras[static_cast<usize>(info.camera)],
                                   draw.writesColor ? "" : "/nocolor",
                                   nameOf(draw.target),
                                   nameOf(draw.depth));

  for (const DlaaSurface& surface : sampled) {
    pass += " <" + nameOf(surface);
  }

  addToPass(dakt::move(pass));
}

void DlaaLog::addClear(const DlaaSurface& target, uint32t flags) {
  addToPass(dakt::format("clear{} {}", flags, nameOf(target)));
}

void DlaaLog::addCopy(const DlaaSurface& source, const DlaaSurface& destination, bool isDepth) {
  addToPass(
    dakt::format("copy{} {} >{}", isDepth ? "/depth" : "", nameOf(source), nameOf(destination)));
}

void DlaaLog::addToPass(dakt::string&& pass) {
  if (pass != m_pass) {
    flushPass();
    m_pass = dakt::move(pass);
  }

  m_pass_draws += 1U;
}

void DlaaLog::flushPass() {
  if (m_pass_draws != 0U) {
    m_passes += dakt::format("{}*{}|", m_pass, m_pass_draws);
  }

  m_pass.clear();
  m_pass_draws = 0U;
}

void DlaaLog::endFrame(const DlaaFrame& frame, const DlaaCost& cost) {
  const uint64t Index = m_totals.frames;
  m_totals.add(frame, cost);

  if (m_totals.frames % kTotalsInterval == 0U) {
    logTotals();
  }

  if (!m_has_file) {
    return;
  }

  flushPass();

  dakt::string line = dakt::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{:.5f}\t{:.5f}\t{}"
                                   "\t{:.6f}\t{:.6f}\t{}\t{}",
                                   Index,
                                   kStateNames[static_cast<usize>(frame.state)],
                                   static_cast<uint32t>(frame.reset.raw()),
                                   static_cast<uint32t>(frame.isCopied),
                                   frame.width,
                                   frame.height,
                                   nameOf(frame.color),
                                   nameOf(frame.depth),
                                   frame.lateDraws,
                                   frame.earlyInterface,
                                   frame.move,
                                   frame.turn,
                                   cost.cycles,
                                   frame.jitter.x,
                                   frame.jitter.y,
                                   cost.viewportUpdates,
                                   cost.movingObjects);

  for (const uint32t Count : frame.draws) {
    line += dakt::format("\t{}", Count);
  }

  appendCamera(line, frame.world);
  appendCamera(line, frame.sky);

  m_file << line << '\t' << m_passes << '\n';
  m_passes.clear();

  if (Index % kFlushInterval == 0U) {
    m_file.flush();
  }
}

DAKTLIB_END_NAMESPACE_SWVK
