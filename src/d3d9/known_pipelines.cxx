/// @file known_pipelines.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The pipelines that the game is known to use
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <string_view>

#include <com/include.hxx>
#include <d3d9/known_pipelines.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// An address in the module that this file is linked into
constexpr char kAnchor = 0;

} // namespace

auto getKnownPipelines() noexcept -> dakt::string_view {
  HMODULE Module = nullptr;

  if (::GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                             | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           &kAnchor,
                           &Module)
      == 0) {
    return {};
  }

  // Number of the type RCDATA. The macro RT_RCDATA has a cast in it.
  HRSRC Resource = ::FindResourceA(Module, "KNOWN_PIPELINES", "#10");

  if (Resource == nullptr) {
    return {};
  }

  // Resources are part of the mapped module, so nothing has to be released
  const void* pData = ::LockResource(::LoadResource(Module, Resource));

  if (pData == nullptr) {
    return {};
  }

  return {static_cast<const char*>(pData), ::SizeofResource(Module, Resource)};
}

DAKTLIB_END_NAMESPACE_SWVK
