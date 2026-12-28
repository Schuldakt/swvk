/// @file file.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief File interface with exclusive access and positional I/O
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <com/include.hxx>
#include <errhandlingapi.h>
#include <util/file.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace util {

/// @brief Platform-specific file interface
class FileIface {

  public:
    FileIface()                                                                        = default;
    virtual ~FileIface()                                                               = default;

    FileIface(const FileIface&)                                                        = delete;
    FileIface(FileIface&&)                                                             = delete;
    auto                       operator=(const FileIface&) -> FileIface&               = delete;
    auto                       operator=(FileIface&&) -> FileIface&                    = delete;

    virtual auto               read(usize offset, dakt::span<dakt::byte> data) -> bool = 0;
    virtual auto               write(usize offset, dakt::span<const dakt::byte> data) -> bool = 0;
    virtual auto               append(dakt::span<const dakt::byte> data) -> bool              = 0;
    virtual auto               size() -> usize                                                = 0;
    [[nodiscard]] virtual auto status() const -> bool                                         = 0;
    virtual auto               flush() -> bool                                                = 0;
};

namespace {

class Win32File final : public FileIface {

  public:
    Win32File(const dakt::string& path, FileFlags flags) {
      DWORD desiredAccess = 0U;
      DWORD shareMode     = 0U;
      DWORD disposition   = 0U;

      if (flags.test(FileFlag::kAllowRead)) {
        desiredAccess |= GENERIC_READ;
        shareMode     |= FILE_SHARE_READ;
        disposition    = OPEN_EXISTING;
      }

      if (flags.test(FileFlag::kAllowWrite)) {
        desiredAccess |= GENERIC_WRITE;
        shareMode     |= FILE_SHARE_WRITE;
        disposition    = flags.test(FileFlag::kTruncate) ? CREATE_ALWAYS : OPEN_EXISTING;
      }

      if (flags.test(FileFlag::kExclusive)) {
        shareMode = 0U;
      } else if (flags.test(FileFlag::kShared)) {
        shareMode = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
      }

      m_file = ::CreateFileW(str::toWs(path).c_str(),
                             desiredAccess,
                             shareMode,
                             nullptr,
                             disposition,
                             FILE_ATTRIBUTE_NORMAL,
                             nullptr);
    }

    Win32File(const Win32File&)                    = delete;
    Win32File(Win32File&&)                         = delete;
    auto operator=(const Win32File&) -> Win32File& = delete;
    auto operator=(Win32File&&) -> Win32File&      = delete;

    ~Win32File() override {
      if (status()) {
        ::CloseHandle(m_file);
      }
    }

    auto read(usize offset, dakt::span<dakt::byte> data) -> bool override {
      if (!seek(offset, FILE_BEGIN)) {
        return false;
      }

      while (!data.empty()) {
        DWORD dwRead = 0U;

        if (::ReadFile(m_file, data.data(), chunkSize(data.size()), &dwRead, nullptr)
            == 0
            || dwRead
            == 0U) {
          return false;
        }

        data = data.subspan(dwRead);
      }

      return true;
    }

    auto write(usize offset, dakt::span<const dakt::byte> data) -> bool override {
      return seek(offset, FILE_BEGIN) && writeAll(data);
    }

    auto append(dakt::span<const dakt::byte> data) -> bool override {
      return seek(0U, FILE_END) && writeAll(data);
    }

    auto size() -> usize override {
      LARGE_INTEGER fileSize = {};

      if (!status() || ::GetFileSizeEx(m_file, &fileSize) == 0) {
        return 0U;
      }

      return static_cast<usize>(dakt::bit_cast<int64t>(fileSize));
    }

    [[nodiscard]] auto status() const -> bool override { return m_file != INVALID_HANDLE_VALUE; }

    auto flush() -> bool override { return status() && ::FlushFileBuffers(m_file) != 0; }

  private:
    HANDLE m_file = INVALID_HANDLE_VALUE;

    /// @returns The number of bytes to pass to one read or write call, which takes a 32-bit size
    [[nodiscard]] static auto chunkSize(usize size) noexcept -> DWORD {
      return static_cast<DWORD>(dakt::min<usize>(size, dakt::numeric_limits<DWORD>::max()));
    }

    auto seek(usize offset, DWORD method) -> bool {
      if (!status()) {
        return false;
      }

      const auto Address = dakt::bit_cast<LARGE_INTEGER>(static_cast<int64t>(offset));
      return ::SetFilePointerEx(m_file, Address, nullptr, method) != 0;
    }

    auto writeAll(dakt::span<const dakt::byte> data) -> bool {
      while (!data.empty()) {
        DWORD dwWritten = 0U;

        if (::WriteFile(m_file, data.data(), chunkSize(data.size()), &dwWritten, nullptr)
            == 0
            || dwWritten
            == 0U) {
          return false;
        }

        data = data.subspan(dwWritten);
      }

      return true;
    }
};

using FileImpl                         = Win32File;

/// End of the names of files that are to replace another one
constexpr const char* kTemporarySuffix = ".tmp";

/// Others who read or replace a file, and virus scanners, only have it for a moment. Try again
/// after so many milliseconds.
constexpr DWORD kDelay                 = 10U;

/// How often to try to replace a file. The caller can do it again later.
constexpr uint32t kReplaceAttempts     = 20U;

/// How often to try to read a file. A thread with a low priority may have it, which can take long
/// to get on with its work if other programs keep all processors busy.
constexpr uint32t kReadAttempts        = 200U;

/// @returns Whether there is no file with this name, and not only somebody else who uses it
auto isMissing(const dakt::wstring& path) -> bool {
  if (::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
    return false;
  }

  const DWORD dwError = ::GetLastError();
  return dwError == ERROR_FILE_NOT_FOUND || dwError == ERROR_PATH_NOT_FOUND;
}

/// @returns Whether an error only means that somebody else has the file at the moment
auto isBusy(DWORD error) noexcept -> bool {
  return error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION;
}

/// @brief Gives a file the name of another one in a single step
///
/// Works while others have the old file open, if they allow deleting it. With @c MoveFileEx, there
/// can be a moment without any file in that case.
/// @returns An error code of Windows
auto renameAtOnce(const dakt::wstring& source, const dakt::wstring& target) -> DWORD {
  constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

  HANDLE          hFile     = ::CreateFileW(
    source.c_str(), DELETE | SYNCHRONIZE, kShareAll, nullptr, OPEN_EXISTING, 0U, nullptr);

  if (hFile == INVALID_HANDLE_VALUE) {
    return ::GetLastError();
  }

  // The name follows the structure, whose last member is its first character
  constexpr usize        kNameOffset = offsetof(FILE_RENAME_INFO, FileName);
  const dakt::wstring    Name        = dakt::filesystem::absolute(target).wstring();
  const auto             NameBytes   = dakt::as_bytes(dakt::span(Name));

  const FILE_RENAME_INFO Info        = {
   .Flags          = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS,
   .RootDirectory  = nullptr,
   .FileNameLength = static_cast<DWORD>(NameBytes.size()),
   .FileName       = {},
  };

  dakt::vector<dakt::byte> data(kNameOffset + NameBytes.size() + sizeof(WCHAR));
  dakt::ranges::copy(dakt::as_bytes(dakt::span(&Info, 1U)).first(kNameOffset), data.begin());
  dakt::ranges::copy(NameBytes, dakt::span(data).subspan(kNameOffset).begin());

  const bool  bRenamed = ::SetFileInformationByHandle(
                           hFile, FileRenameInfoEx, data.data(), static_cast<DWORD>(data.size()))
                         != 0;
  const DWORD dwError  = bRenamed ? ERROR_SUCCESS : ::GetLastError();

  ::CloseHandle(hFile);
  return dwError;
}

/// @brief Gives a file the name of another one, which goes away
/// @returns Whether that worked
auto renameFile(const dakt::wstring& source, const dakt::wstring& target) -> bool {
  for (uint32t i = 0U; i < kReplaceAttempts; i++) {
    DWORD error = renameAtOnce(source, target);

    // Not every file system can do that
    if (error != ERROR_SUCCESS && !isBusy(error)) {
      error = ::MoveFileExW(source.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0
                ? ERROR_SUCCESS
                : ::GetLastError();
    }

    if (!isBusy(error)) {
      return error == ERROR_SUCCESS;
    }

    ::Sleep(kDelay);
  }

  return false;
}

} // namespace

File::File() noexcept = default;

File::File(const dakt::string& path, FileFlags flags)
    : m_impl(dakt::make_unique<FileImpl>(path, flags)) {
}

File::File(File&& other) noexcept                    = default;
auto File::operator=(File&& other) noexcept -> File& = default;

File::~File()                                        = default;

auto File::open(const dakt::string& path, FileFlags flags) -> bool {
  // Close the current file first: it may be the same one, opened exclusively
  m_impl.reset();
  m_impl = dakt::make_unique<FileImpl>(path, flags);
  return m_impl->status();
}

auto File::read(usize offset, dakt::span<dakt::byte> data) -> bool {
  return m_impl != nullptr && m_impl->read(offset, data);
}

auto File::write(usize offset, dakt::span<const dakt::byte> data) -> bool {
  return m_impl != nullptr && m_impl->write(offset, data);
}

auto File::append(dakt::span<const dakt::byte> data) -> bool {
  return m_impl != nullptr && m_impl->append(data);
}

auto File::size() -> usize {
  return m_impl != nullptr ? m_impl->size() : 0U;
}

auto File::flush() -> bool {
  return m_impl != nullptr && m_impl->flush();
}

File::operator bool() const {
  return m_impl != nullptr && m_impl->status();
}

auto readFile(const dakt::string& path, usize maxSize) -> dakt::optional<dakt::vector<dakt::byte>> {
  constexpr FileFlags kFlags = {FileFlag::kAllowRead, FileFlag::kShared};

  File                file(path, kFlags);

  // Whoever takes a file that somebody else has for a missing one would soon overwrite it
  for (uint32t i = 1U; !file && i < kReadAttempts && !isMissing(str::toWs(path)); i++) {
    ::Sleep(kDelay);
    file.open(path, kFlags);
  }

  if (!file || file.size() > maxSize) {
    return dakt::nullopt;
  }

  dakt::vector<dakt::byte> data(file.size());

  if (!file.read(0U, data)) {
    return dakt::nullopt;
  }

  return data;
}

auto replaceFile(const dakt::string& path, dakt::span<const dakt::byte> data) -> bool {
  // Others may write the same file, in this process or another one, which must not mix
  static dakt::atomic<uint32t> counter = {0U};

  const dakt::string           Temporary =
    str::format(path, ".", ::GetCurrentProcessId(), "-", counter.fetch_add(1U), kTemporarySuffix);
  const dakt::wstring Source  = str::toWs(Temporary);

  bool                written = false;

  {
    File file(Temporary, {FileFlag::kAllowWrite, FileFlag::kTruncate, FileFlag::kExclusive});
    written = file && file.append(data) && file.flush();
  }

  if (written && renameFile(Source, str::toWs(path))) {
    return true;
  }

  ::DeleteFileW(Source.c_str());
  return false;
}

auto removeFile(const dakt::string& path) -> bool {
  return ::DeleteFileW(str::toWs(path).c_str()) != 0 || ::GetLastError() == ERROR_FILE_NOT_FOUND;
}

void removeTemporaryFiles(const dakt::string& path) {
  // Never a file that somebody may still rename: if that happens while it is being deleted, the
  // file that it replaces is gone. The time is in units of 100 ns.
  constexpr uint64t   kMinAge = 3600ULL * 10'000'000ULL;

  const dakt::wstring Path    = str::toWs(path);
  const dakt::wstring Folder  = Path.substr(0U, Path.find_last_of(L"\\/") + 1U);
  const dakt::wstring Pattern = Path + L".*" + str::toWs(kTemporarySuffix);

  FILETIME            now     = {};
  ::GetSystemTimeAsFileTime(&now);

  WIN32_FIND_DATAW data    = {};
  HANDLE           hSearch = ::FindFirstFileW(Pattern.c_str(), &data);

  if (hSearch == INVALID_HANDLE_VALUE) {
    return;
  }

  for (bool more = true; more; more = ::FindNextFileW(hSearch, &data) != 0) {
    if (dakt::bit_cast<uint64t>(data.ftLastWriteTime) + kMinAge <= dakt::bit_cast<uint64t>(now)) {
      ::DeleteFileW((Folder + dakt::data(data.cFileName)).c_str());
    }
  }

  ::FindClose(hSearch);
}

} // namespace util

DAKTLIB_END_NAMESPACE_SWVK
