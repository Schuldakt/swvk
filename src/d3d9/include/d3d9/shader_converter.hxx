/// @file shader_converter.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Converts Direct3D 9 bytecode to the shaders of the backend
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_SHADER_CONVERTER_HXX
#define SWVK_D3D9_SHADER_CONVERTER_HXX

#include <core/config>

#include <span>
#include <string>
#include <vector>

#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <d3d9/shader_analysis.hxx>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <swtor-vk/shader_key.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Frontend options that change the code of a shader. The same for all shaders of a device.
struct D3D9ShaderOptions {
    /// How to emulate that anything times zero is zero
    D3D9FloatEmulation floatEmulation  = D3D9FloatEmulation::kStrict;

    /// Always use a spec constant to determine the sampler type, instead of just in pixel shaders
    /// 1.x. Works around games that bind textures of another type than the shader declares.
    bool forceSamplerTypeSpecConstants = false;
};

/// @brief Computes the key of a shader
///
/// It is the name of the shader in logs, tools and the shader cache, and what
/// @ref D3D9ShaderModuleSet tells shaders apart by.
/// @param type Type of the shader
/// @param bytecode The bytecode, without anything after the end token
/// @param options Options that the shader is converted with
[[nodiscard]] auto computeShaderKey(D3D9ShaderType           type,
                                    dakt::span<const uint8t> bytecode,
                                    const D3D9ShaderOptions& options) -> SwvkShaderHash;

/// @brief Source of a shader object of the backend
///
/// Holds a copy of the bytecode until the backend needs the shader, or a worker converts it.
class D3D9ShaderConverter final : public SwvkIrShaderConverter {

  public:
    /// @param key Key of the shader
    /// @param options Conversion options
    /// @param bytecode The bytecode, without anything after the end token
    /// @param analysis Analysis of the bytecode, without software vertex processing
    D3D9ShaderConverter(const SwvkShaderHash&     key,
                        const D3D9ShaderOptions&  options,
                        dakt::span<const uint8t>  bytecode,
                        const D3D9ShaderAnalysis& analysis);

    /// @brief Converts the bytecode, and replaces the state that it reads as built-in inputs
    /// @throws SwvkError if the bytecode is not valid
    void               convertShader(dxbc_spv::ir::Builder& builder) override;

    [[nodiscard]] auto determineResourceIndex(dxbc_spv::ir::ShaderStage stage,
                                              dxbc_spv::ir::ScalarType  type,
                                              uint32t                   regSpace,
                                              uint32t regIndex) const -> uint32t override;

    void               dumpSource(const dakt::string& path) const override;

    [[nodiscard]] auto getDebugName() const -> dakt::string override;

  private:
    dakt::vector<uint8t> m_bytecode;
    SwvkShaderHash       m_key;
    D3D9ShaderOptions    m_options;
    D3D9ShaderAnalysis   m_analysis;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_SHADER_CONVERTER_HXX
