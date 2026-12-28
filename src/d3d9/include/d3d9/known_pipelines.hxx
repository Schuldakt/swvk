/// @file known_pipelines.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The pipelines that the game is known to use
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_KNOWN_PIPELINES_HXX
#define SWVK_D3D9_KNOWN_PIPELINES_HXX

#include <core/config>

#include <string_view>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Finds the list of pipelines that is built into the DLL
///
/// It lets the first session on a machine compile them before the game draws. The list is made by
/// @c tools/swtor/known_pipelines.py.
/// @returns The text for @ref SwvkPipelineDatabase::parseText, empty in programs without the list
[[nodiscard]] auto getKnownPipelines() noexcept -> dakt::string_view;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_KNOWN_PIPELINES_HXX
