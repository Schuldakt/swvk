/// @file ngx_api_none.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Stands in for ngx_api.cxx in a build without NVIDIA's SDK
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <memory>

#include <swtor-vk/ngx_api.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

auto hasNgxApi() noexcept -> bool {
  return false;
}

auto createNgxApi() -> dakt::unique_ptr<SwvkNgxApi> {
  return nullptr;
}

DAKTLIB_END_NAMESPACE_SWVK
