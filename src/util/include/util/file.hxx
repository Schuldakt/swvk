/// @file file.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief File interface with exclusive access and positional I/O
/// @version 0.1
/// @date 2026-12-23

#ifndef SWVK_UTIL_FILE_HXX
#define SWVK_UTIL_FILE_HXX

#include <core/config>
#include <core/flags>

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace util {

/// @brief File flags
enum class FileFlag : uint8t {
  /// Open for reading. The file has to exist.
  kAllowRead  = 1U << 0U,
  /// Open for writing. The file has to exist unless @c kTruncate is set as well.
  kAllowWrite = 1U << 1U,
  /// Create the file, or empty it if it exists. Needs @c kAllowWrite.
  kTruncate   = 1U << 2U,
  /// Keep other processes from opening the file.
  kExclusive  = 1U << 3U,
  /// Let others change, replace or delete the file while it is open.
  kShared     = 1U << 4U,
};

using FileFlags = dakt::Flags<FileFlag>;

/// @brief Platform-specific file. Defined by the implementation.
class FileIface;

/// @brief Generic file interface
///
/// Provides a basic API for exclusive file I/O, which is not (yet) available in the C++ standard
/// library. Note that this file API is not thread-safe.
class File {

  public:
    /// @brief Creates an object with no file. Every operation on it fails.
    File() noexcept;

    /// @brief Opens a file. Check the result with @c operator @c bool.
    File(const dakt::string& path, FileFlags flags);

    File(File&& other) noexcept;
    auto operator=(File&& other) noexcept -> File&;

    File(const File&)                    = delete;
    auto operator=(const File&) -> File& = delete;

    ~File();

    /// @brief Closes the current file, if any, and opens another one
    /// @returns Whether the file could be opened
    auto open(const dakt::string& path, FileFlags flags) -> bool;

    /// @brief Reads exactly @c data.size() bytes
    /// @param offset Position in the file to read from
    /// @param data Buffer to fill
    /// @returns Whether all of the bytes were read
    auto read(usize offset, dakt::span<dakt::byte> data) -> bool;

    /// @brief Writes bytes at a position in the file
    /// @param offset Position in the file to write to
    /// @param data Bytes to write
    /// @returns Whether all of the bytes were written
    auto write(usize offset, dakt::span<const dakt::byte> data) -> bool;

    /// @brief Writes bytes at the end of the file
    /// @returns Whether all of the bytes were written
    auto append(dakt::span<const dakt::byte> data) -> bool;

    /// @returns Size of the file in bytes, 0 if there is no open file
    [[nodiscard]] auto size() -> usize;

    /// @brief Hands buffered data to the operating system
    /// @returns Whether that succeeded
    auto flush() -> bool;

    /// @returns Whether a file is open and no operation on it has failed
    explicit operator bool() const;

  private:
    dakt::unique_ptr<FileIface> m_impl;
};

/// @brief Reads a whole file
///
/// Waits a moment and tries again if somebody else has the file, see @ref replaceFile.
/// @param path Path of the file
/// @param maxSize Files that are larger than this are not read
/// @returns The bytes, or nothing if the file cannot be read or is too large
[[nodiscard]] auto readFile(const dakt::string& path, usize maxSize)
  -> dakt::optional<dakt::vector<dakt::byte>>;

/// @brief Replaces the content of a file in one step
///
/// Writes a second file next to it, which then takes its name. If anything fails or the process
/// ends, the old file stays as it is. The folder has to exist. Several threads and processes can
/// replace the same file: one of them is the last, and the file is complete at any time.
///
/// Waits a moment and tries again if somebody else has the file, so this is not for threads that
/// draw.
/// @param path Path of the file, which may not exist yet
/// @param data The new content
/// @returns Whether the file has the new content
auto replaceFile(const dakt::string& path, dakt::span<const dakt::byte> data) -> bool;

/// @brief Deletes a file
/// @returns Whether there is no such file now
auto removeFile(const dakt::string& path) -> bool;

/// @brief Deletes what processes have left behind that ended during @ref replaceFile
///
/// Files younger than an hour stay, since somebody may still use them. Does not throw if there is
/// nothing to delete.
/// @param path Path of the file that was to be replaced
void removeTemporaryFiles(const dakt::string& path);

} // namespace util

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_FILE_HXX
