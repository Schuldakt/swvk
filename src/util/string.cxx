/// @file string.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Unicode transcoding and small string helpers
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <filesystem>
#include <string>
#include <string_view>

#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace str {

auto fromWs(dakt::wstring_view ws) -> dakt::string {
  return transcode<char>(ws);
}

auto toWs(dakt::string_view mbs) -> dakt::wstring {
  return transcode<wchar_t>(mbs);
}

auto toPath(dakt::string_view mbs) -> dakt::filesystem::path {
  return {toWs(mbs)};
}

} // namespace str

DAKTLIB_END_NAMESPACE_SWVK
