/// @file dlaa_dump.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Writes what goes into DLAA and what comes out to files, for tools that look at it
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <d3d9/dlaa_dump.hxx>
#include <log/log.hxx>
#include <swtor-vk/motion_vectors.hxx>
#include <util/env.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr const char* kFolderVariable = "SWVK_DLAA_DUMP";
constexpr const char* kFramesVariable = "SWVK_DLAA_DUMP_FRAMES";

auto                  parseFrame(dakt::string_view text) noexcept -> dakt::optional<uint64t> {
  uint64t     value  = 0U;
  const char* szEnd  = dakt::to_address(text.end());
  const auto  Result = dakt::from_chars(dakt::to_address(text.begin()), szEnd, value);
  return Result.ec == dakt::errc() && Result.ptr == szEnd ? dakt::optional(value) : dakt::nullopt;
}

} // namespace

auto parseDlaaFrames(dakt::string_view text) -> dakt::vector<DlaaFrameRange> {
  dakt::vector<DlaaFrameRange> result;

  for (const auto Part : dakt::views::split(text, ',')) {
    const dakt::string_view Item(Part);
    const usize             Dash  = Item.find('-');
    const auto              First = parseFrame(Item.substr(0U, Dash));
    const auto Last = Dash != dakt::string_view::npos ? parseFrame(Item.substr(Dash + 1U)) : First;

    if (First && Last) {
      result.push_back({.first = *First, .last = *Last});
    }
  }

  return result;
}

auto describeDlaaDump(uint64t frame, const SwvkMotionCameras& cameras, bool reset) -> dakt::string {
  dakt::string text =
    dakt::format("{} {} {} {}", frame, cameras.jitter[0U], cameras.jitter[1U], reset ? 1 : 0);

  for (const SwvkMotionMatrix* pMatrix : {&cameras.world.current,
                                          &cameras.world.previous,
                                          &cameras.sky.current,
                                          &cameras.sky.previous}) {
    for (const double dValue : *pMatrix | dakt::views::join) {
      text += dakt::format(" {}", dValue);
    }
  }

  return text;
}

DlaaDump::DlaaDump()
    : m_folder(env::getEnvVar(kFolderVariable)) {
  if (m_folder.empty()) {
    return;
  }

  m_ranges = parseDlaaFrames(env::getEnvVar(kFramesVariable));

  dakt::error_code error;
  dakt::filesystem::create_directories(str::toPath(m_folder), error);

  if (error || m_ranges.empty()) {
    Logger::warn(str::format("DlaaDump: No frames, or no folder: ", m_folder));
    m_ranges.clear();
  }
}

auto DlaaDump::isRequested() -> bool {
  return !env::getEnvVar(kFolderVariable).empty();
}

auto DlaaDump::wants(uint64t frame) const noexcept -> bool {
  return dakt::ranges::any_of(m_ranges, [frame](const DlaaFrameRange& range) -> bool {
    return frame >= range.first && frame <= range.last;
  });
}

void DlaaDump::addFrame(uint64t frame, const SwvkMotionCameras& cameras, bool reset) const {
  dakt::ofstream file(str::toPath(m_folder) / "frames.txt",
                      dakt::ios::binary | dakt::ios::app);
  file << describeDlaaDump(frame, cameras, reset) << '\n';

  if (!file.good()) {
    Logger::warn("DlaaDump: frames.txt cannot be written");
  }
}

auto DlaaDump::pathOf(uint64t frame) const -> dakt::string {
  return dakt::format("{}/f{:06}_", m_folder, frame);
}

DAKTLIB_END_NAMESPACE_SWVK
