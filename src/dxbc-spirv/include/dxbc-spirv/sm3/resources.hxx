/// @file resources.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Constants, textures and samplers of a Direct3D 9 shader
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_SM3_RESOURCES_HXX
#define SWVK_DXBC_SPIRV_SM3_RESOURCES_HXX

#include <core/config>
#include <core/flags>

#include <array>
#include <optional>
#include <string>
#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/context.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/registers.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

/// Texture type as the sampler state stores it. Also an index into arrays with one entry per type.
enum class SamplerStateType : uint8t {
  kTexture2D   = 0U,
  kTexture3D   = 1U,
  kTextureCube = 2U,

  kCount       = 3U,
};

/// @returns Kind of the resource that is declared for a texture type
[[nodiscard]] constexpr auto resourceKindFromTextureType(TextureType type) noexcept
  -> ir::ResourceKind {
  switch (type) {
    case TextureType::kTexture2D  : return ir::ResourceKind::kImage2D;
    case TextureType::kTextureCube: return ir::ResourceKind::kImageCube;
    case TextureType::kTexture3D  : return ir::ResourceKind::kImage3D;
  }

  return ir::ResourceKind::kBufferRaw;
}

/// @returns Texture type for the sampler state. An unknown type counts as 2D.
[[nodiscard]] constexpr auto samplerStateTypeFromTextureType(TextureType type) noexcept
  -> SamplerStateType {
  switch (type) {
    case TextureType::kTexture3D  : return SamplerStateType::kTexture3D;
    case TextureType::kTextureCube: return SamplerStateType::kTextureCube;
    default                       : return SamplerStateType::kTexture2D;
  }
}

[[nodiscard]] constexpr auto textureTypeFromSamplerStateType(SamplerStateType type) noexcept
  -> TextureType {
  switch (type) {
    case SamplerStateType::kTexture3D  : return TextureType::kTexture3D;
    case SamplerStateType::kTextureCube: return TextureType::kTextureCube;
    default                            : return TextureType::kTexture2D;
  }
}

/// @brief Values that a texture is sampled with
struct SampleArgs {
    ir::SsaDef texCoord;
    ir::SsaDef lod;     ///< Explicit level of detail, or null
    ir::SsaDef lodBias; ///< Level of detail bias, or null
    ir::SsaDef dx;      ///< Explicit derivative along X, or null
    ir::SsaDef dy;      ///< Explicit derivative along Y, null if @c dx is
};

/// @brief Declares and accesses constants, textures and samplers
///
/// Before shader model 2, textures are not declared in the shader, so their type is not known.
class ResourceMap {
  public:
    /// @param context State of the converter. Must outlive the object, like @p registers.
    explicit ResourceMap(const ShaderContext& context  DAKTLIB_LIFETIMEBOUND,
                         const RegisterFile& registers DAKTLIB_LIFETIMEBOUND) noexcept
        : m_context(&context)
        , m_registers(&registers) {}

    /// @brief Declares the constants and the sampler state
    void initialize(ir::Builder& builder);

    /// @brief Handles the declaration of a sampler
    void handleDclSampler(ir::Builder& builder, const Instruction& op);

    /// @brief Divides a texture coordinate by its W component
    /// @param dynamic Whether to only do so if the sampler state says so
    [[nodiscard]] auto projectTexCoord(ir::Builder& builder,
                                       uint32t      samplerIndex,
                                       ir::SsaDef   texCoord,
                                       bool         dynamic) const -> ir::SsaDef;

    /// @brief Samples a texture
    /// @param scalarType Component type of the result
    /// @returns Vector with four components
    [[nodiscard]] auto emitSample(ir::Builder&      builder,
                                  uint32t           samplerIndex,
                                  const SampleArgs& args,
                                  ir::ScalarType    scalarType) -> ir::SsaDef;

    /// @brief Samples a texture without an explicit level of detail or derivatives
    [[nodiscard]] auto emitSample(ir::Builder&   builder,
                                  uint32t        samplerIndex,
                                  ir::SsaDef     texCoord,
                                  ir::ScalarType scalarType) -> ir::SsaDef {
      SampleArgs args;
      args.texCoord = texCoord;
      return emitSample(builder, samplerIndex, args, scalarType);
    }

    /// @brief Loads components of a constant register
    /// @param mask Components of the operand's swizzle that the result has
    [[nodiscard]] auto emitConstantLoad(ir::Builder&    builder,
                                        const Operand&  operand,
                                        util::WriteMask mask,
                                        ir::ScalarType  scalarType) const -> ir::SsaDef;

    /// @brief Defines a constant that has its value in the shader
    /// @returns Whether the register is a constant register
    auto emitImmediateConstant(ir::Builder&   builder,
                               RegisterType   registerType,
                               uint32t        index,
                               const Operand& immediate) -> bool;

    /// @brief Names all constants that are in the constant table of the shader
    void emitConstantNames(ir::Builder& builder) const;

  private:
    /// Arguments that a sampling function has
    enum class SamplingFlag : uint8t {
      kNone                = 0U,

      kExplicitLod         = 1U << 0,
      kLodBias             = 1U << 1,
      kExplicitDerivatives = 1U << 2,
    };

    using SamplingFlags                                = dakt::Flags<SamplingFlag>;

    static constexpr usize kSamplingFunctionCount      = 8U;
    static constexpr usize kSamplerRegisterCount       = 32U;
    static constexpr usize kConstantTypeCount          = 3U;
    static constexpr usize kEmbeddedImmediateConstants = 16U;
    static constexpr usize kTextureTypeCount           = 3U;

    struct SamplerRegister {
        ir::SsaDef samplerDef;
        /// Textures by @ref SamplerStateType. Only one of them exists if the type is declared.
        dakt::array<ir::SsaDef, kTextureTypeCount> textureDefs = {};
        /// Type of the texture, if it is declared
        dakt::optional<SamplerStateType> textureType;
        /// Functions by @ref SamplingFlags, which are created when they are first used
        dakt::array<ir::SsaDef, kSamplingFunctionCount> samplingFunctions = {};
    };

    struct ImmediateConstant {
        uint32t    index = 0U;
        ir::SsaDef def;
    };

    struct Constants {
        ir::SsaDef                                                  inputDef;
        SmallVector<ImmediateConstant, kEmbeddedImmediateConstants> immediateConstants;
    };

    /// @brief A texture, a sampler, and the parameters of a sampling function
    struct SampleSource {
        uint32t          samplerIndex = 0U;
        SamplerStateType textureType  = SamplerStateType::kTexture2D;
        ir::SsaDef       descriptor;
        ir::SsaDef       sampler;
        SampleArgs       args;
    };

    /// @brief Texture coordinate and derivatives with the components that a texture type has
    struct SizedCoords {
        ir::SsaDef coord;
        ir::SsaDef dx;
        ir::SsaDef dy;
    };

    const ShaderContext*                                m_context;
    const RegisterFile*                                 m_registers;

    ir::SsaDef                                          m_sampler_state;
    dakt::array<SamplerRegister, kSamplerRegisterCount> m_samplers;
    /// Constants by @ref ConstantType
    dakt::array<Constants, kConstantTypeCount> m_constants;

    /// @returns Whether float constants are clamped to the range from -1 to 1
    [[nodiscard]] auto clampsConstants() const noexcept -> bool;

    /// @returns Prefix and sampler index, followed by the name of the sampler if it has one
    [[nodiscard]] auto makeSamplerName(dakt::string_view prefix, uint32t samplerIndex) const
      -> dakt::string;

    /// @brief Declares a sampler with a texture of every type
    void               dclSamplerAndAllTextureTypes(ir::Builder& builder, uint32t samplerIndex);
    [[nodiscard]] auto dclSampler(ir::Builder& builder, uint32t samplerIndex) const -> ir::SsaDef;
    [[nodiscard]] auto dclTexture(ir::Builder&     builder,
                                  SamplerStateType type,
                                  uint32t          samplerIndex) const -> ir::SsaDef;

    /// @brief Converts a texture coordinate to a float vector with four components
    static auto        emitFullTexCoord(ir::Builder& builder, ir::SsaDef texCoord) -> ir::SsaDef;

    [[nodiscard]] auto emitSamplingFunction(ir::Builder&  builder,
                                            uint32t       samplerIndex,
                                            SamplingFlags flags) const -> ir::SsaDef;

    void emitSampleColorOrDref(ir::Builder& builder, const SampleSource& source) const;
    void emitSampleColor(ir::Builder& builder, const SampleSource& source) const;
    void emitSampleDref(ir::Builder& builder, const SampleSource& source) const;

    /// @brief Emits the four-texel fetch that some drivers offered as a hidden feature
    void emitGather(ir::Builder& builder, const SampleSource& source, ir::SsaDef coord) const;

    static auto emitSizedCoords(ir::Builder& builder, const SampleSource& source) -> SizedCoords;

    [[nodiscard]] auto emitSamplerState(ir::Builder& builder) const -> ir::SsaDef;
    [[nodiscard]] auto loadSamplerState(ir::Builder&                 builder,
                                        uint32t                      samplerIndex,
                                        ir::LegacySamplerStateLayout member) const -> ir::SsaDef;
};

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_SM3_RESOURCES_HXX
