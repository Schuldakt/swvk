/// @file stall_sampler_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks what is found out about a thread that is away, and that looking at it is harmless
/// @version 0.1
/// @date 2026-12-29

#include <core/config>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <com/include.hxx>
#include <intrin.h>
#include <log/log.hxx>
#include <support/check.hxx>
#include <swtor-vk/stall_sampler.hxx>
#include <util/env.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance("");

namespace {

constexpr uint32t kWaiting = 5U;

/// @brief Is away for some time
template <typename Work> void leave(SwvkStallSampler& sampler, uint64t frameId, const Work& work) {
  sampler.begin(SwvkStallPlace::kGame, frameId, __rdtsc());
  work();
  sampler.end(SwvkStallPlace::kGame);
}

/// @returns The reports, once there are as many or a second has passed
auto takeReports(SwvkStallSampler& sampler, usize count) -> dakt::vector<SwvkStallReport> {
  constexpr int                 kTries = 100;
  constexpr DWORD               kPause = 10U;
  dakt::vector<SwvkStallReport> result;

  for (int i = 0; i < kTries && result.size() < count; i++) {
    ::Sleep(kPause);
    dakt::ranges::move(sampler.take(), dakt::back_inserter(result));
  }

  return result;
}

/// @brief Checks the looks at a thread that is busy all the time
void checkWorkers(test::Checker& checker, const SwvkStallReport& report, uint32t busy) {
  constexpr usize kLeast = 5U;

  const auto      IsBusy = [busy](const SwvkStallWorker& worker) -> bool {
    return worker.thread == busy;
  };

  checker.check(dakt::ranges::count_if(report.workers, IsBusy) >= static_cast<ptrdifft>(kLeast),
                "many looks at the busy thread");

  for (const dakt::string_view Name : {"swvk-busy", "excluded", "swvk-stalls"}) {
    const auto Found = dakt::ranges::find(report.threads, Name, &SwvkStallThread::name);
    checker.check(Found
                    == report.threads.end()
                    || !dakt::ranges::contains(report.workers, Found->id, &SwvkStallWorker::thread),
                  Name);
  }

  // It is never in the system for long
  checker.check(dakt::ranges::any_of(report.workers,
                                     [&IsBusy](const SwvkStallWorker& worker) -> bool {
                                       return IsBusy(worker)
                                              && !worker.look.stack.empty()
                                              && worker.look.stack.front().starts_with(
                                                "core_stall_sampler_test.exe+0x");
                                     }),
                "where the busy thread is");
  checker.check(dakt::ranges::all_of(report.workers,
                                     [](const SwvkStallWorker& worker) -> bool {
                                       return worker.ran != 0U && worker.span != 0U;
                                     }),
                "how much it ran");
}

/// @brief The thread that watches has to sleep for most of the time
void checkCost(test::Checker& checker) {
  constexpr DWORD   kTime  = 300U;
  constexpr uint64t kLeast = 10U;

  SwvkStallSampler  sampler;
  leave(sampler, 1U, [] -> void { ::Sleep(kTime); });
  const auto Reports = takeReports(sampler, 1U);

  if (Reports.empty()) {
    checker.check(false, "a stall without anybody who works");
    return;
  }

  const SwvkStallReport& report = Reports.front();
  const auto Watcher = dakt::ranges::find(report.threads, "swvk-stalls", &SwvkStallThread::name);
  checker.check(Watcher == report.threads.end() || Watcher->cycles < report.seenTicks / kLeast,
                "below a tenth of a processor");
}

void checkSleep(test::Checker& checker) {
  constexpr DWORD    kTime  = 60U;
  constexpr uint64t  kFrame = 7U;

  SwvkStallSampler   sampler;
  dakt::atomic<bool> stopped = {false};
  // Ours are left alone, by name or because they ask for it
  dakt::thread ours([&stopped] -> void {
    env::setThreadName("swvk-busy");

    while (!stopped) {
      _mm_pause();
    }
  });
  dakt::thread excluded([&stopped, &sampler] -> void {
    sampler.exclude();
    env::setThreadName("excluded");

    while (!stopped) {
      _mm_pause();
    }
  });

  dakt::thread busy([&stopped] -> void {
    env::setThreadName("busy one");

    while (!stopped) {
      _mm_pause();
    }
  });

  leave(sampler, 1U, [] -> void {});
  leave(sampler, kFrame, [] -> void { ::Sleep(kTime); });
  const auto Reports = takeReports(sampler, 1U);
  stopped            = true;
  busy.join();
  ours.join();
  excluded.join();

  checker.check(Reports.size() == 1U, "only the time that was too long");

  if (Reports.empty()) {
    return;
  }

  const SwvkStallReport& report = Reports.front();
  checker.check(report.frameId == kFrame && report.place == SwvkStallPlace::kGame, "which it was");
  checker.check(report.ticks > report.seenTicks && report.seenTicks != 0U, "how long it was");
  checker.check(report.samples.size() > 1U, "more than one look");
  checker.check(report.samples.front().state == kWaiting, "the thread waits");

  const auto& Stack = report.samples.front().stack;
  checker.check(!Stack.empty() && Stack.front().starts_with("ntdll.dll+0x"), "in the system");
  checker.check(dakt::ranges::any_of(Stack,
                                     [](const dakt::string& address) -> bool {
                                       return address.starts_with("core_stall_sampler_test.exe+0x");
                                     }),
                "called from here");
  checker.check(!report.modules.empty() && report.modules.front().size != 0U, "modules");

  const auto Busy = dakt::ranges::find(report.threads, "busy one", &SwvkStallThread::name);
  checker.check(Busy != report.threads.end(), "who was busy");

  if (Busy == report.threads.end()) {
    return;
  }

  checker.check(report.processCycles >= Busy->cycles / 2U, "processor time of the process");
  checkWorkers(checker, report, Busy->id);
}

/// @brief Stops the thread again and again while it has locks that everybody needs
void checkLocks(test::Checker& checker) {
  constexpr usize                      kSize     = 4'096U;
  constexpr DWORD                      kLongWait = 10U;
  constexpr dakt::chrono::milliseconds kDuration(1'500);

  SwvkStallSampler                     sampler;
  uint64t                              frame = 0U;
  const auto                           Start = dakt::chrono::steady_clock::now();

  while (dakt::chrono::steady_clock::now() - Start < kDuration) {
    frame += 1U;
    leave(sampler, frame, [] -> void {
      const uint64t Begin = ::GetTickCount64();

      while (::GetTickCount64() - Begin < uint64t{kLongWait} * 3U) {
        const dakt::vector<dakt::string> Memory(3U, dakt::string(kSize, 'a'));
        HMODULE                          Module = ::LoadLibraryW(L"version.dll");

        if (Module != nullptr && !Memory.empty()) {
          ::FreeLibrary(Module);
        }
      }
    });
  }

  const auto Reports = takeReports(sampler, 1U);
  checker.check(!Reports.empty(), "a thread with locks was looked at");

  // Both watched places at once, and the end of the sampler while a thread is away
  dakt::thread other([&sampler] -> void {
    sampler.begin(SwvkStallPlace::kPresent, 1U, __rdtsc());
    ::Sleep(3U * kLongWait);
    sampler.end(SwvkStallPlace::kPresent);
  });
  leave(sampler, frame + 1U, [] -> void { ::Sleep(3U * kLongWait); });
  other.join();
  checker.check(takeReports(sampler, 2U).size() == 2U, "two threads at once");
  sampler.begin(SwvkStallPlace::kGame, 1U, __rdtsc());
  ::Sleep(2U * kLongWait);
}

auto run() -> int {
  test::Checker checker;

  checkSleep(checker);
  checkCost(checker);
  checkLocks(checker);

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
