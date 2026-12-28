/// @file file_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks positional file I/O
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <support/check.hxx>
#include <util/file.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns The bytes of a string
auto bytes(dakt::string_view text) -> dakt::span<const dakt::byte> {
  return dakt::as_bytes(dakt::span(text));
}

/// @brief Reads @p size bytes at @p offset as text, or returns "<failed>"
auto readText(util::File& file, usize offset, usize size) -> dakt::string {
  dakt::string text(size, '\0');

  if (!file.read(offset, dakt::as_writable_bytes(dakt::span(text)))) {
    return "<failed>";
  }

  return text;
}

/// Reading a file at once, and replacing it
void checkWholeFiles(test::Checker& checker, const dakt::filesystem::path& directory) {
  constexpr usize    kLimit = 100U;
  const dakt::string Path   = (directory / "whole.bin").string();

  const auto         Read   = [&Path](usize limit) -> dakt::string {
    const auto   Data = util::readFile(Path, limit);
    dakt::string text;

    for (const dakt::byte Byte : Data.value_or(dakt::vector<dakt::byte>())) {
      text += static_cast<char>(Byte);
    }

    return Data ? text : "<failed>";
  };

  checker.check(Read(kLimit) == "<failed>", "there is no file yet");
  checker.check(util::replaceFile(Path, bytes("first")) && Read(kLimit) == "first", "new file");
  checker.check(util::replaceFile(Path, bytes("next")) && Read(kLimit) == "next", "replaced");
  checker.check(Read(4U) == "next" && Read(3U) == "<failed>", "size limit");

  {
    // Somebody else has the file, so it stays as it is
    const util::File File(Path, util::FileFlag::kAllowRead | util::FileFlag::kExclusive);
    checker.check(!util::replaceFile(Path, bytes("other")), "a file that is in use");
  }

  checker.check(Read(kLimit) == "next", "the old content is still there");

  {
    // Somebody replaces it at the moment. It does not matter when exactly that ends.
    constexpr DWORD kDelay = 30U;
    util::File      file(Path, util::FileFlag::kAllowRead | util::FileFlag::kExclusive);
    Thread          other([&file]() -> void {
      ::Sleep(kDelay);
      file = util::File();
    });
    checker.check(Read(kLimit) == "next", "a file that is in use is not taken for a missing one");
    other.join();
  }

  {
    // As readFile() opens it, for example in another process that starts
    util::File file(Path, util::FileFlag::kAllowRead | util::FileFlag::kShared);
    checker.check(util::replaceFile(Path, bytes("more")), "a file that somebody reads");
    checker.check(readText(file, 0U, 4U) == "next" && Read(kLimit) == "more",
                  "the reader still has the old content, all others the new one");
  }

  checker.check(!util::replaceFile((directory / "missing" / "x").string(), bytes("x")),
                "there is no such folder");

  dakt::error_code error;
  const auto       Count = dakt::distance(dakt::filesystem::directory_iterator(directory, error),
                                          dakt::filesystem::directory_iterator());
  checker.check(Count == 2, "no temporary file is left");
}

/// Files of processes that ended while they replaced another one
void checkTemporaryFiles(test::Checker& checker, const dakt::filesystem::path& directory) {
  const auto Exists = [&directory](const char* name) -> bool {
    return dakt::filesystem::exists(directory / name);
  };

  for (const char* szName : {"x", "x.1-0.tmp", "x.23.tmp", "x.tmp", "xy.1-0.tmp"}) {
    checker.check(util::replaceFile((directory / szName).string(), bytes("data")), "new file");
  }

  util::removeTemporaryFiles((directory / "x").string());
  checker.check(Exists("x.1-0.tmp") && Exists("x.23.tmp"), "somebody may still use new ones");

  for (const char* szName : {"x", "x.1-0.tmp", "x.23.tmp", "xy.1-0.tmp"}) {
    dakt::filesystem::last_write_time(
      directory / szName, dakt::filesystem::file_time_type::clock::now() - dakt::chrono::hours(2));
  }

  util::removeTemporaryFiles((directory / "x").string());
  checker.check(!Exists("x.1-0.tmp") && !Exists("x.23.tmp"), "old ones are deleted");
  checker.check(Exists("x") && Exists("xy.1-0.tmp"), "but no other files");

  util::removeTemporaryFiles((directory / "missing" / "x").string());
  checker.check(util::removeFile((directory / "x").string())
                  && util::removeFile((directory / "x").string())
                  && !Exists("x"),
                "removing a file, whether there is one or not");
}

auto run() -> int {
  using util::FileFlag;

  constexpr usize              kHelloSize = 5U;
  constexpr usize              kTotalSize = 11U;

  test::Checker                checker;

  dakt::error_code             ec;
  const dakt::filesystem::path Directory =
    dakt::filesystem::temp_directory_path(ec) / "swvk_file_test";
  dakt::filesystem::create_directories(Directory, ec);

  const dakt::string Path = (Directory / "data.bin").string();
  dakt::filesystem::remove(Path, ec);

  util::File closed;
  checker.check(!closed && closed.size() == 0U && !closed.flush() && !closed.append(bytes("x")),
                "a file object without a file fails every operation");

  checker.check(!util::File(Path, FileFlag::kAllowRead), "opening a missing file for reading");
  checker.check(!util::File(Path, FileFlag::kAllowWrite),
                "opening a missing file for writing without truncate");

  {
    util::File file(Path, FileFlag::kAllowWrite | FileFlag::kTruncate);
    checker.check(static_cast<bool>(file) && file.size() == 0U, "truncate creates the file");

    checker.check(file.append(bytes("hello")) && file.append(bytes(" world")), "append");
    checker.check(file.size() == kTotalSize, "size after appending");
    checker.check(file.write(0U, bytes("J")) && file.flush(), "write at an offset");
  }

  {
    util::File file(Path, FileFlag::kAllowRead);
    checker.check(static_cast<bool>(file) && file.size() == kTotalSize, "reopen for reading");
    checker.check(readText(file, 0U, kTotalSize) == "Jello world", "read everything");
    checker.check(readText(file, kHelloSize + 1U, kHelloSize) == "world", "read at an offset");

    util::File moved = dakt::move(file);
    checker.check(static_cast<bool>(moved) && readText(moved, 0U, 1U) == "J",
                  "move keeps the file");

    checker.check(readText(moved, kHelloSize, kTotalSize) == "<failed>", "reading past the end");
  }

  {
    util::File file;
    checker.check(file.open(Path, FileFlag::kAllowRead | FileFlag::kAllowWrite),
                  "open for reading and writing");
    checker.check(
      file.write(kHelloSize, bytes("_")) && readText(file, 0U, kTotalSize) == "Jello_world",
      "write then read through the same file");

    checker.check(file.open(Path, FileFlag::kAllowWrite | FileFlag::kTruncate) && file.size() == 0U,
                  "open again with truncate empties the file");
    checker.check(!file.open((Directory / "missing.bin").string(), FileFlag::kAllowRead) && !file,
                  "a failed open leaves no usable file");
  }

  checkWholeFiles(checker, Directory);
  checkTemporaryFiles(checker, Directory);

  dakt::filesystem::remove_all(Directory, ec);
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
