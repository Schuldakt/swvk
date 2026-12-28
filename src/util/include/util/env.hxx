/// @file env.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Environment and process queries
/// @version 0.1
/// @date 2026-12-23

#ifndef SWVK_UTIL_ENV_HXX
#define SWVK_UTIL_ENV_HXX

#include <core/config>

#include <string>
#include <string_view>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace env {

inline constexpr char kPlatformDirSlash = '\\';

/// @brief Checks whether the host platform is 32-bit
[[nodiscard]] constexpr auto is32BitHostPlatform() noexcept -> bool {
  return sizeof(void*) == 4U;
}

/// @brief Checks whether winevulkan is loaded
[[nodiscard]] auto isWineVulkan() noexcept -> bool;

/// @brief Gets environment variable
///
/// If the variable is not defined, this will return an empty string. Note that environment
/// variables may be defined with an empty value.
/// @param name Name of the variable
/// @returns Value of the variable
[[nodiscard]] auto getEnvVar(const char* name) -> dakt::string;

/// @brief Checks whether a file name has a given extension
/// @param name File name
/// @param ext Extension to match, in lowercase letters and without the dot
/// @returns Position of the dot before the extension within the file name, or
///          @c dakt::string::npos if the file has a different extension
[[nodiscard]] auto matchFileExtension(dakt::string_view name, dakt::string_view ext) -> usize;

/// @brief Gets the executable name
///
/// Returns the base name (not the full path) of the program executable, including the file
/// extension. This function should be used to identify programs.
/// @returns Executable name
[[nodiscard]] auto getExeName() -> dakt::string;

/// @brief Gets the executable name without extension
///
/// Same as @ref getExeName but without the file extension.
/// @returns Executable name
[[nodiscard]] auto getExeBaseName() -> dakt::string;

/// @brief Gets full path to executable
/// @returns Path to executable, or an empty string if it cannot be determined
[[nodiscard]] auto getExePath() -> dakt::string;

/// @brief Sets name of the calling thread
/// @param name Thread name. Only the first 15 characters are kept.
void setThreadName(const dakt::string& name);

/// @brief Creates a directory and any missing parent directories
/// @param path Path to directory
/// @returns @c true if the directory exists afterwards
auto createDirectory(const dakt::string& path) -> bool;

} // namespace env

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_ENV_HXX