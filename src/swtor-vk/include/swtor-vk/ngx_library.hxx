/// @file ngx_library.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds the DLL with NVIDIA's DLSS, which the user supplies
/// @version 0.1
/// @date 2026-12-28

#ifndef SWVK_SWTOR_VK_NGX_LIBRARY_HXX
#define SWVK_SWTOR_VK_NGX_LIBRARY_HXX

#include <core/config>

#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <util/version.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Name of the DLL, which has to be the original one: its signature is checked by NVIDIA
inline constexpr dakt::string_view kNgxLibraryName = "nvngx_dlss.dll";

/// @brief A DLL with NVIDIA's DLSS
struct SwvkNgxLibrary {
    /// Folder of the DLL
    dakt::filesystem::path directory;
    /// Version of the file, without the fourth number. Zero if the file has none.
    Version version;
};

/// @brief Lists the folders to look for the DLL in
/// @param configured Value of the option @c swvk.ngxPath: a folder, relative to that of the
///                   executable unless it is absolute. May be empty.
/// @returns The configured folder, if any, and that of the executable
[[nodiscard]] auto getNgxDirectories(dakt::string_view configured)
  -> dakt::vector<dakt::filesystem::path>;

/// @brief Looks for the DLL without loading it
/// @param directories Folders to look in, in this order
/// @returns The first one, or nothing
[[nodiscard]] auto findNgxLibrary(dakt::span<const dakt::filesystem::path> directories)
  -> dakt::optional<SwvkNgxLibrary>;

/// @brief Reads the version of a DLL or program without loading it as such
/// @returns The version, or zero if there is none
[[nodiscard]] auto readFileVersion(const dakt::filesystem::path& path) -> Version;

/// @brief Lists what NVIDIA's runtime has loaded for DLSS
///
/// It may prefer a version that it has downloaded to the one that was found.
/// @returns Paths of the DLLs in this process
[[nodiscard]] auto getLoadedNgxLibraries() -> dakt::vector<dakt::filesystem::path>;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_NGX_LIBRARY_HXX
