/// @file env.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Environment and process queries
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

#include <com/include.hxx>
#include <util/env.hxx>
#include <util/library.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace env {

namespace {

/// @brief Size of the thread name buffer, with the terminating null character
constexpr usize kThreadNameSize = 16U;

} // namespace

auto isWineVulkan() noexcept -> bool {
  return ::GetModuleHandleA("winevulkan.dll") != nullptr;
}

auto getEnvVar(const char* name) -> dakt::string {
  const dakt::wstring WideName = str::toWs(name);

  // With no buffer this returns the size of the value, terminating null character included
  const DWORD dwSize           = ::GetEnvironmentVariableW(WideName.c_str(), nullptr, 0U);

  if (dwSize == 0U) {
    return {};
  }

  dakt::wstring value(dwSize, L'\0');
  const DWORD   dwLength = ::GetEnvironmentVariableW(WideName.c_str(), value.data(), dwSize);

  // The variable can change between the two calls
  if (dwLength == 0U || dwLength >= dwSize) {
    return {};
  }

  value.resize(dwLength);
  return str::fromWs(value);
}

auto matchFileExtension(dakt::string_view name, dakt::string_view ext) -> usize {
  const usize Pos = name.find_last_of('.');

  if (Pos == dakt::string_view::npos) {
    return Pos;
  }

  const auto SameLetter = [](char actual, char expected) -> bool {
    const char cLower =
      (actual >= 'A' && actual <= 'Z') ? static_cast<char>(actual + ('a' - 'A')) : actual;
    return cLower == expected;
  };

  return dakt::ranges::equal(name.substr(Pos + 1U), ext, SameLetter) ? Pos
                                                                     : dakt::string_view::npos;
}

auto getExeName() -> dakt::string {
  dakt::string fullPath = getExePath();
  const usize  Slash    = fullPath.find_last_of(kPlatformDirSlash);

  return Slash != dakt::string::npos ? fullPath.substr(Slash + 1U) : fullPath;
}

auto getExeBaseName() -> dakt::string {
  dakt::string exeName   = getExeName();

  const usize  Extension = matchFileExtension(exeName, "exe");

  if (Extension != dakt::string::npos) {
    exeName.erase(Extension);
  }

  return exeName;
}

auto getExePath() -> dakt::string {
  // Long paths are allowed to be about 32 KiB
  constexpr usize kMaxPathSize = usize{1U} << 15U;

  // GetModuleFileNameW truncates and returns the buffer size if the path does not fit
  for (dakt::wstring path(MAX_PATH, L'\0'); path.size() <= kMaxPathSize;
       path.resize(path.size() * 2U)) {
    const DWORD dwLength =
      ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));

    if (dwLength == 0U) {
      return {};
    }

    if (dwLength < path.size()) {
      path.resize(dwLength);
      return str::fromWs(path);
    }
  }

  return {};
}

void setThreadName(const dakt::string& name) {
  using SetThreadDescriptionFn            = HRESULT(WINAPI*)(HANDLE, PCWSTR);

  static const auto kSetThreadDescription = util::procAddress<SetThreadDescriptionFn>(
    ::GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription");

  if (kSetThreadDescription != nullptr) {
    dakt::array<wchar_t, kThreadNameSize> wideName = {};

    // The last element stays the terminating null character
    str::transcodeString(dakt::span(wideName).first(kThreadNameSize - 1U), dakt::string_view(name));

    kSetThreadDescription(::GetCurrentThread(), wideName.data());
  }
}

auto createDirectory(const dakt::string& path) -> bool {
  const dakt::filesystem::path Path = str::toPath(path);
  dakt::error_code             ec;

  return dakt::filesystem::is_directory(Path, ec) || dakt::filesystem::create_directories(Path, ec);
}

} // namespace env

DAKTLIB_END_NAMESPACE_SWVK
