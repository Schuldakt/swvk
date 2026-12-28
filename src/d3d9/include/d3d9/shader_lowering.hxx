/// @file shader_lowering.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Gives the Direct3D 9 state that a translated shader reads a place in the binding model
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_SHADER_LOWERING_HXX
#define SWVK_D3D9_SHADER_LOWERING_HXX

#include <core/config>

#include <d3d9/shader_analysis.hxx>
#include <dxbc-spirv/ir/builder.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Replaces the constants and render states that a shader reads as built-in inputs
///
/// The shader translator does not know where the frontend stores them, so it declares an input for
/// each kind (@c BuiltIn::kLegacy*). Afterwards the shader reads
/// - float and integer constants from constant buffers, laid out as the analysis says,
/// - boolean constants and most render states from specialization constants, see @ref D3D9SpecData,
/// - render states that change often from push data, see @ref D3D9SharedPushData and
///   @ref D3D9VsPushData,
/// - clip planes and texture stages from constant buffers of their own.
///
/// The inputs stay declared without a use, and are removed along with other dead code.
/// @param builder The shader, as the translator returns it
/// @param analysis Analysis of the same shader, without software vertex processing
/// @throws SwvkError if the shader reads constants in a way that Direct3D 9 does not allow
void lowerLegacyInputs(dxbc_spv::ir::Builder& builder, const D3D9ShaderAnalysis& analysis);

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_SHADER_LOWERING_HXX
