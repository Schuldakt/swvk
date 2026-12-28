/// @file env_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the environment and process queries
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include <support/check.hxx>
#include <util/env.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

void checkFileExtension(test::Checker& checker) {
  constexpr usize kNone = dakt::string_view::npos;
  constexpr usize kDot  = 5U;

  checker.check(env::matchFileExtension("swtor.exe", "exe") == kDot, "matching extension");
  checker.check(env::matchFileExtension("SWTOR.EXE", "exe") == kDot, "upper case extension");
  checker.check(env::matchFileExtension("a.b.Exe", "exe") == 3U, "last dot counts");
  checker.check(env::matchFileExtension("swtor.dll", "exe") == kNone, "other extension");
  checker.check(env::matchFileExtension("swtor", "exe") == kNone, "no extension");
  checker.check(env::matchFileExtension("swtor.exe2", "exe") == kNone, "longer extension");

  // Upstream accepted any prefix of the extension here
  checker.check(env::matchFileExtension("swtor.ex", "exe") == kNone, "shorter extension");
  checker.check(env::matchFileExtension("swtor.", "exe") == kNone, "empty extension");
}

void checkProcess(test::Checker& checker) {
  const dakt::string Path = env::getExePath();
  const dakt::string Name = env::getExeName();
  const dakt::string Base = env::getExeBaseName();

  checker.check(!Path.empty() && dakt::filesystem::exists(Path), "executable path exists");
  checker.check(Path.ends_with(Name) && !Name.contains(env::kPlatformDirSlash),
                "executable name is the last path component");
  checker.check(Name.starts_with("util_env_test"), "executable name");
  checker.check(Base == "util_env_test", "executable base name has no extension");

  checker.check(env::getEnvVar("SWVK_TEST_SURELY_NOT_DEFINED").empty(), "undefined variable");
  checker.check(!env::getEnvVar("PATH").empty(), "defined variable");

  env::setThreadName("swvk-test-thread-with-a-long-name");
  env::setThreadName("");
}

void checkCreateDirectory(test::Checker& checker) {
  dakt::error_code             ec;
  const dakt::filesystem::path Root   = dakt::filesystem::temp_directory_path(ec) / "swvk_env_test";
  const dakt::filesystem::path Nested = Root / "a" / "b";

  dakt::filesystem::remove_all(Root, ec);

  checker.check(env::createDirectory(Nested.string()), "creates nested directories");
  checker.check(dakt::filesystem::is_directory(Nested, ec), "directory exists");
  checker.check(env::createDirectory(Nested.string()), "existing directory is a success");

  dakt::filesystem::remove_all(Root, ec);
}

auto run() -> int {
  test::Checker checker;

  checkFileExtension(checker);
  checkProcess(checker);
  checkCreateDirectory(checker);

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
