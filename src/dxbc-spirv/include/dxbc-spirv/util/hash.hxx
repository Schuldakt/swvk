/// @file hash.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Hash combination
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_UTIL_HASH_HXX
#define SWVK_DXBC_SPIRV_UTIL_HASH_HXX

#include <core/config>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::util {

/// @brief Combines two hash values
[[nodiscard]] constexpr auto hashCombine(usize a, usize b) noexcept -> usize {
  constexpr usize   kGoldenRatio = 0x9E3779B9U;
  constexpr uint32t kLeftShift   = 6U;
  constexpr uint32t kRightShift  = 2U;

  return a ^ (b + kGoldenRatio + (a << kLeftShift) + (a >> kRightShift));
}

} // namespace dxbc_spv::util

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_UTIL_HASH_HXX
