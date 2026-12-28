/// @file access_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the object tracker and the backend options
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string_view>
#include <utility>

#include <config/config.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/options.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

/// @brief Reference-counted object that reports its destruction
class Counted {
  public:
    explicit Counted(int& alive) noexcept
        : m_alive(&alive) {
      ++*m_alive;
    }

    Counted(const Counted&)                    = delete;
    Counted(Counted&&)                         = delete;
    auto operator=(const Counted&) -> Counted& = delete;
    auto operator=(Counted&&) -> Counted&      = delete;
    ~Counted() { --*m_alive; }

    auto incRef() noexcept -> uint32t { return ++m_refs; }
    auto decRef() noexcept -> uint32t { return --m_refs; }

  private:
    int*    m_alive;
    uint32t m_refs = 0U;
};

void checkTracker(test::Checker& checker) {
  // More than two chunks, so that tracking crosses chunk boundaries
  constexpr usize kObjects = 2'500U;

  int             alive    = 0;
  int             released = 0;

  {
    SwvkObjectTracker tracker;

    for (usize i = 0U; i < kObjects; i++) {
      tracker.track(makeRc<Counted>(alive));
    }

    checker.check(tracker.size() == kObjects && dakt::cmp_equal(alive, kObjects),
                  "tracked objects stay alive");

    tracker.clear();
    checker.check(tracker.size() == 0U && alive == 0, "clear releases every object");

    // A cleared tracker is reused from the start
    Rc<Counted> kept = makeRc<Counted>(alive);
    tracker.track(Rc<Counted>(kept));
    tracker.clear();
    checker.check(alive == 1, "an object with another reference survives");
    kept = nullptr;

    tracker.track(&released, [](void* counter) noexcept -> void { ++*static_cast<int*>(counter); });
    tracker.track(makeRc<Counted>(alive));
    checker.check(released == 0 && alive == 1, "nothing is released before clear");
  }

  checker.check(released == 1 && alive == 0, "the destructor releases what is still tracked");

  checker.check(toFlag(SwvkAccess::kRead)
                  == SwvkAccessFlag::kRead
                  && toFlag(SwvkAccess::kMove)
                  == SwvkAccessFlag::kMove,
                "access kinds map to their flags");

  const SwvkAccessFlags Flags = SwvkAccessFlag::kRead | SwvkAccessFlag::kWrite;
  checker.check(Flags.test(toFlag(SwvkAccess::kWrite)) && !Flags.test(toFlag(SwvkAccess::kNone)),
                "access flags");
}

void checkOptions(test::Checker& checker) {
  constexpr VkDeviceSize kBudget  = VkDeviceSize{512U} << 20U;
  constexpr int32t       kThreads = 6;

  const SwvkOptions      Defaults;
  const SwvkOptions      FromEmpty{Config()};

  checker.check(FromEmpty.enableDebugUtils
                  == Defaults.enableDebugUtils
                  && FromEmpty.enableUnifiedImageLayout
                  == Defaults.enableUnifiedImageLayout
                  && FromEmpty.enableImplicitResolves
                  == Defaults.enableImplicitResolves
                  && FromEmpty.enablePresentTiming
                  == Defaults.enablePresentTiming
                  && FromEmpty.tearFree
                  == Defaults.tearFree
                  && FromEmpty.numCompilerThreads
                  == Defaults.numCompilerThreads
                  && FromEmpty.maxMemoryBudget
                  == Defaults.maxMemoryBudget
                  && FromEmpty.hud
                  == Defaults.hud,
                "an empty configuration gives the defaults");

  Config config;
  config.setOption("swvk.numCompilerThreads", "6");
  config.setOption("swvk.tearFree", "true");
  config.setOption("swvk.hud", "fps,frametimes");
  config.setOption("swvk.maxMemoryBudget", "512");
  config.setOption("swvk.enablePresentTiming", "false");

  const SwvkOptions Options(config);
  checker.check(Options.numCompilerThreads
                  == kThreads
                  && Options.tearFree
                  == Tristate::kTrue
                  && Options.hud
                  == "fps,frametimes"
                  && !Options.enablePresentTiming,
                "options are read from the configuration");
  checker.check(Options.maxMemoryBudget == kBudget, "the memory budget is given in MiB");

  config.setOption("swvk.maxMemoryBudget", "-5");
  checker.check(SwvkOptions(config).maxMemoryBudget == 0U, "a negative budget means none");
}

auto run() -> int {
  test::Checker checker;

  checkTracker(checker);
  checkOptions(checker);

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
