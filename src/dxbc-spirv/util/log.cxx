/// @file log.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Log messages of the shader translator
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <string_view>

#include <dxbc-spirv/util/log.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::util {

auto LogContext::current() noexcept -> dakt::string_view& {
  thread_local dakt::string_view name;
  return name;
}

} // namespace dxbc_spv::util

DAKTLIB_END_NAMESPACE_SWVK
