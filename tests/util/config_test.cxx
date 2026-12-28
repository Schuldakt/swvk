/// @file config_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks configuration parsing against the DXVK config file rules
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <string_view>

#include <config/config.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

constexpr dakt::string_view kExe = "swtor.exe";

/// @brief Parses lines the way getUserConfig feeds them, starting outside any section
auto parse(dakt::string_view text) -> Config {
  Config config;
  bool   active = true;

  for (usize start = 0U; start <= text.size();) {
    const usize End = dakt::min(text.find('\n', start), text.size());
    config.parseLine(text.substr(start, End - start), kExe, active);
    start = End + 1U;
  }

  return config;
}

void checkLines(test::Checker& checker) {
  const Config       Parsed  = parse("d3d9.maxFrameRate = 60\n"
                                     "  spaced.key\t=\t value trailing words\r\n"
                                     "quoted = \"two words\" more\n"
                                     "partial = pre\"in side\"post\n"
                                     "# a comment = not an option\n"
                                     "novalue\n"
                                     "empty =\n"
                                     "bad key = 1\n"
                                     "[other.exe]\n"
                                     "hidden = 1\n"
                                     "[swtor.exe]\n"
                                     "shown = 1\n"
                                     "[broken\n"
                                     "afterBroken = 1\n");

  const dakt::string Missing = "<missing>";

  const auto         Get     = [&Parsed, &Missing](const dakt::string& key) -> dakt::string {
    return Parsed.getOption<dakt::string>(key, Missing);
  };

  checker.check(Get("d3d9.maxFrameRate") == "60", "plain option");
  checker.check(Get("spaced.key") == "value", "value ends at whitespace");
  checker.check(Get("quoted") == "two words", "quotes keep whitespace and are dropped");
  checker.check(Get("partial") == "prein sidepost", "quotes can start mid-value");
  checker.check(Get("novalue") == Missing, "a key without '=' is ignored");
  checker.check(Get("empty").empty(), "an empty value is stored");
  checker.check(Get("bad") == Missing && Get("key") == Missing, "a key cannot contain a space");
  checker.check(Get("hidden") == Missing, "another executable's section is skipped");
  checker.check(Get("shown") == "1", "this executable's section applies");
  checker.check(Get("afterBroken") == Missing, "a header without ']' names no executable");
}

void checkTypes(test::Checker& checker) {
  constexpr int32t kFallback  = -7;
  constexpr float  kFFallback = 9.5F;
  constexpr float  kQuarter   = 0.25F;
  constexpr float  kThree     = 3.0F;
  constexpr float  kNegative  = -12.5F;
  constexpr int32t kPositive  = 120;
  constexpr int32t kNegInt    = -45;

  const Config     Parsed = parse("i1 = 120\ni2 = -45\ni3 = +3\ni4 = 12a\ni5 = 99999999999\ni6 =\n"
                                  "f1 = 0.25\nf2 = -12.5\nf3 = 3\nf4 = .5\nf5 = 5.\nf6 = 1e3\n"
                                  "f7 = nan\nf8 = -\nf9 = 1.2.3\n"
                                  "b1 = True\nb2 = FALSE\nb3 = 1\n"
                                  "t1 = auto\nt2 = TRUE\nt3 = False\nt4 = maybe\n");

  const auto       Int    = [&Parsed](const dakt::string& key) -> int32t {
    return Parsed.getOption<int32t>(key, kFallback);
  };

  const auto Float = [&Parsed](const dakt::string& key) -> float {
    return Parsed.getOption<float>(key, kFFallback);
  };

  checker.check(Int("i1") == kPositive && Int("i2") == kNegInt, "integers");
  checker.check(Int("i3") == kFallback, "a plus sign is not allowed");
  checker.check(Int("i4") == kFallback && Int("i6") == kFallback, "malformed integers");
  checker.check(Int("i5") == kFallback, "an integer that does not fit gives the fallback");
  checker.check(Int("undefined") == kFallback, "undefined option gives the fallback");

  checker.check(Float("f1") == kQuarter && Float("f2") == kNegative && Float("f3") == kThree,
                "floats");
  checker.check(Float("f4") == kFFallback && Float("f5") == kFFallback,
                "a digit is required on both sides of the point");
  checker.check(Float("f6") == kFFallback && Float("f7") == kFFallback,
                "exponents and nan are not allowed");
  checker.check(Float("f8") == kFFallback && Float("f9") == kFFallback, "malformed floats");

  checker.check(Parsed.getOption<bool>("b1", false) && !Parsed.getOption<bool>("b2", true),
                "booleans ignore case");
  checker.check(Parsed.getOption<bool>("b3", true) && !Parsed.getOption<bool>("b3", false),
                "a number is not a boolean");

  checker.check(Parsed.getOption<Tristate>("t1", Tristate::kTrue)
                  == Tristate::kAuto
                  && Parsed.getOption<Tristate>("t2", Tristate::kAuto)
                  == Tristate::kTrue
                  && Parsed.getOption<Tristate>("t3", Tristate::kAuto)
                  == Tristate::kFalse,
                "tristates");
  checker.check(Parsed.getOption<Tristate>("t4", Tristate::kFalse) == Tristate::kFalse,
                "unknown tristate gives the fallback");
}

void checkMerge(test::Checker& checker) {
  Config       user  = parse("a = user\nb = user\n");
  const Config Other = parse("b = other\nc = other\n");

  user.merge(Other);
  checker.check(user.getOption<dakt::string>("a")
                  == "user"
                  && user.getOption<dakt::string>("b")
                  == "user"
                  && user.getOption<dakt::string>("c")
                  == "other",
                "merge keeps existing options");

  user.setOption("b", "set");
  checker.check(user.getOption<dakt::string>("b") == "set", "setOption replaces");

  const Config Copy = user;
  checker.check(Copy.getOption<dakt::string>("c") == "other", "Config is copyable");

  const auto Apply = [](bool option, Tristate state) -> bool {
    applyTristate(option, state);
    return option;
  };

  checker.check(Apply(true, Tristate::kAuto) && !Apply(false, Tristate::kAuto), "auto keeps");
  checker.check(Apply(false, Tristate::kTrue) && !Apply(true, Tristate::kFalse), "true and false");
}

auto run() -> int {
  test::Checker checker;

  checkLines(checker);
  checkTypes(checker);
  checkMerge(checker);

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
