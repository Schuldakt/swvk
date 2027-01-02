/// @file ngx_library.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds the DLL with NVIDIA's DLSS, which the user supplies
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <swtor-vk/ngx_library.hxx>
#include <util/env.hxx>
#include <util/string.hxx>
#include <util/version.hxx>

// Needs the types of <windows.h>
#include <psapi.h>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns The path of a module of this process, or nothing
auto getModulePath(HMODULE module) -> dakt::filesystem::path {
  constexpr usize kMaxPathSize = usize{1U} << 15U;

  dakt::wstring   path(kMaxPathSize, L'\0');
  path.resize(::GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size())));
  return path;
}

} // namespace

auto getNgxDirectories(dakt::string_view configured) -> dakt::vector<dakt::filesystem::path> {
  const dakt::filesystem::path         Program = str::toPath(env::getExePath()).parent_path();
  dakt::vector<dakt::filesystem::path> result;

  if (!configured.empty()) {
    // An absolute path replaces the one before it
    result.push_back((Program / str::toPath(configured)).lexically_normal().make_preferred());
  }

  result.push_back(Program);
  return result;
}

auto findNgxLibrary(dakt::span<const dakt::filesystem::path> directories)
  -> dakt::optional<SwvkNgxLibrary> {
  for (const dakt::filesystem::path& directory : directories) {
    const dakt::filesystem::path Path = directory / kNgxLibraryName;
    dakt::error_code             error;

    if (dakt::filesystem::is_regular_file(Path, error)) {
      return SwvkNgxLibrary{.directory = directory, .version = readFileVersion(Path)};
    }
  }

  return dakt::nullopt;
}

auto readFileVersion(const dakt::filesystem::path& path) -> Version {
  /// Offset of the numbers in the resource: they follow a header of three words, a name of 16
  /// characters, and are aligned to four bytes
  constexpr usize kFixedInfoOffset = 40U;
  constexpr DWORD kSignature       = 0xFEEF04BDU;
  constexpr WORD  kFirstResource   = 1U;
  constexpr WORD  kVersionType     = 16U;

  const HMODULE   Module           = ::LoadLibraryExW(
    path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);

  if (Module == nullptr) {
    return {};
  }

  Version     version;
  const HRSRC Resource =
    ::FindResourceW(Module, MAKEINTRESOURCEW(kFirstResource), MAKEINTRESOURCEW(kVersionType));

  if (Resource
      != nullptr
      && ::SizeofResource(Module, Resource)
      >= kFixedInfoOffset
      + sizeof(VS_FIXEDFILEINFO)) {
    const HGLOBAL Handle = ::LoadResource(Module, Resource);
    const void*   pData  = Handle != nullptr ? ::LockResource(Handle) : nullptr;

    if (pData != nullptr) {
      const dakt::span Bytes(static_cast<const dakt::byte*>(pData),
                             kFixedInfoOffset + sizeof(VS_FIXEDFILEINFO));
      VS_FIXEDFILEINFO info = {};
      dakt::memcpy(&info, Bytes.subspan(kFixedInfoOffset).data(), sizeof(info));

      if (info.dwSignature == kSignature) {
        version = Version(
          HIWORD(info.dwFileVersionMS), LOWORD(info.dwFileVersionMS), HIWORD(info.dwFileVersionLS));
      }
    }
  }

  ::FreeLibrary(Module);
  return version;
}

auto getLoadedNgxLibraries() -> dakt::vector<dakt::filesystem::path> {
  /// Where the runtime keeps what it has downloaded, whose files have other names
  constexpr dakt::string_view kDownloads  = R"(\nvidia\ngx\models\dlss)";
  constexpr usize             kMaxModules = 1'024U;

  dakt::vector<HMODULE>       modules(kMaxModules);
  DWORD                       size = 0U;

  if (::EnumProcessModules(::GetCurrentProcess(),
                           modules.data(),
                           static_cast<DWORD>(modules.size() * sizeof(HMODULE)),
                           &size)
      == FALSE) {
    return {};
  }

  modules.resize(dakt::min(modules.size(), usize{size} / sizeof(HMODULE)));

  dakt::vector<dakt::filesystem::path> result;

  for (const HMODULE Module : modules) {
    dakt::filesystem::path path = getModulePath(Module);
    const dakt::string     Text = str::toLower(str::fromWs(path.native()));

    if (Text.ends_with(kNgxLibraryName) || Text.contains(kDownloads)) {
      result.push_back(dakt::move(path));
    }
  }

  return result;
}

DAKTLIB_END_NAMESPACE_SWVK
