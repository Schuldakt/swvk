/// @file frame_log_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the log of the frames: who is counted, the sums, the lines and the file
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <thread>

#include <com/include.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <swtor-vk/frame_log.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance("");

namespace {

constexpr auto   kResource = static_cast<usize>(SwvkFrameWait::kResource);
constexpr auto   kUpload   = static_cast<usize>(SwvkFrameWait::kUpload);
constexpr auto   kEndScene = static_cast<usize>(SwvkFrameFlush::kEndScene);

constexpr int64t kNsPerMs  = 1'000'000;

void             checkRecords(test::Checker& checker) {
  constexpr uint64t kBacklog = 7U;
  SwvkFrameLog      log;

  // Nobody has presented yet, so nobody knows which thread counts
  log.addWait(SwvkFrameWait::kResource, SwvkFrameLog::now());
  const SwvkFrameRecord First = log.endFrame(1U, 0U);
  checker.check(First.waitCount[kResource] == 0U && First.begin == First.end && First.cycles == 0U,
                "the first frame has no beginning");

  log.addWait(SwvkFrameWait::kResource, SwvkFrameLog::now() - kNsPerMs);
  log.addWait(SwvkFrameWait::kResource, SwvkFrameLog::now() - kNsPerMs);
  log.addFlush(SwvkFrameFlush::kEndScene);
  dakt::thread([&log] -> void {
    log.addWait(SwvkFrameWait::kUpload, SwvkFrameLog::now() - kNsPerMs);
  }).join();

  const SwvkFrameRecord Second = log.endFrame(2U, kBacklog);
  checker.check(Second.waitCount[kResource] == 2U && Second.waitTime[kResource] >= 2 * kNsPerMs,
                "waits are added up");
  checker.check(Second.waitCount[kUpload] == 0U, "waits of other threads do not count");
  checker.check(Second.flushes[kEndScene] == 1U && Second.backlog == kBacklog, "flushes, backlog");
  checker.check(Second.begin == First.end && Second.end >= Second.begin && Second.cycles != 0U,
                "a frame begins where the last one ended");

  const SwvkFrameRecord Third = log.endFrame(3U, 0U);
  checker.check(Third.waitCount[kResource] == 0U && Third.flushes[kEndScene] == 0U,
                "every frame starts from zero");
  checker.check(!log.timesDraws() && Third.clockProbe == 0, "no details without a file");
}

void checkLines(test::Checker& checker) {
  constexpr int64t kLong = 120;
  SwvkFrameRecord  record;
  record.frameId    = 2U;
  record.end        = kLong * kNsPerMs;
  record.cycles     = 1U;
  record.wallCycles = 4U;

  checker.check(describeFrame(record)
                  == "Frame 2 took 120.0 ms, busy 25 %, CS thread 0 chunks behind, waits: none",
                "a frame without waits");

  record.waitTime[kResource]  = 3 * kNsPerMs;
  record.waitCount[kResource] = 2U;
  checker.check(describeFrame(record).ends_with("waits: resource 3.0 ms (2)"), "with a wait");

  SwvkFrameTotals totals;
  checker.check(describeFrames(totals) == "Frames: none", "no frames");

  totals.add(record);
  record.frameId             = 3U;
  record.end                 = 0;
  record.waitTime[kResource] = kNsPerMs;
  totals.add(record);

  const dakt::string Line = describeFrames(totals);
  checker.check(totals.longestId == 2U && totals.waitMax[kResource] == 3 * kNsPerMs, "the longest");
  checker.check(Line.starts_with("Frames: 2, mean 60.00 ms, longest 120.0 ms (frame 2), busy 25 %")
                  && Line.contains(" resource 2.000 3.0"),
                "the sums");
}

void checkFile(test::Checker& checker) {
  constexpr uint64t            kFrames = 20U;
  const dakt::filesystem::path Path =
    dakt::filesystem::temp_directory_path() / "swvk_frame_log_test.tsv";

  ::SetEnvironmentVariableW(L"SWVK_FRAME_LOG", Path.c_str());
  uint32t detailCount = 0U;

  {
    SwvkFrameLog log;

    for (uint64t i = 1U; i <= kFrames; i++) {
      SwvkFrameRecord record = log.endFrame(i, 0U);
      SwvkFrameLog::setExecuted(record);
      detailCount += record.clockProbe != 0 && record.cacheProbe != 0 ? 1U : 0U;
      log.finishFrame(record);
    }
  }

  ::SetEnvironmentVariableW(L"SWVK_FRAME_LOG", nullptr);

  {
    dakt::ifstream     file(Path, dakt::ios::binary);
    const dakt::string Text{dakt::istreambuf_iterator<char>(file), {}};
    const auto         Lines = static_cast<uint64t>(dakt::ranges::count(Text, '\n'));
    const auto         Tabs  = static_cast<uint64t>(dakt::ranges::count(Text, '\t'));
    checker.check(Lines == kFrames + 1U && Tabs % Lines == 0U, "a line of equal width per frame");
  }

  checker.check(detailCount == 2U, "some frames have details");
  dakt::filesystem::remove(Path);
}

auto run() -> int {
  test::Checker checker;

  checkRecords(checker);
  checkLines(checker);
  checkFile(checker);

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
