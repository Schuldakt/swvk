/// @file types.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Enumerations and limits of Direct3D 9 shader bytecode
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_SM3_TYPES_HXX
#define SWVK_DXBC_SPIRV_SM3_TYPES_HXX

#include <core/config>

#include <optional>
#include <ostream>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

// Register spaces of texture and sampler bindings
inline constexpr uint32t kTextureBindingsRegSpace   = 0U;
inline constexpr uint32t kSamplerBindingsRegSpace   = 1U;

// Number of constant registers. The software limits apply to software vertex processing.
inline constexpr uint32t kMaxFloatConstantsVs       = 256U;
inline constexpr uint32t kMaxFloatConstantsPs       = 224U;
inline constexpr uint32t kMaxOtherConstants         = 16U;
inline constexpr uint32t kMaxFloatConstantsSoftware = 8192U;
inline constexpr uint32t kMaxOtherConstantsSoftware = 2048U;

// Number of sampler registers
inline constexpr uint32t kMaxSamplerCountPs         = 16U;
inline constexpr uint32t kMaxSamplerCountVs         = 4U;

inline constexpr uint32t kMaxClipPlanes             = 6U;

/// Opcodes, as stored in the lower half of an instruction token
enum class OpCode : uint16t {
  kNop          = 0U,
  kMov          = 1U,
  kAdd          = 2U,
  kSub          = 3U,
  kMad          = 4U,
  kMul          = 5U,
  kRcp          = 6U,
  kRsq          = 7U,
  kDp3          = 8U,
  kDp4          = 9U,
  kMin          = 10U,
  kMax          = 11U,
  kSlt          = 12U,
  kSge          = 13U,
  kExp          = 14U,
  kLog          = 15U,
  kLit          = 16U,
  kDst          = 17U,
  kLrp          = 18U,
  kFrc          = 19U,
  kM4x4         = 20U,
  kM4x3         = 21U,
  kM3x4         = 22U,
  kM3x3         = 23U,
  kM3x2         = 24U,
  kCall         = 25U,
  kCallNz       = 26U,
  kLoop         = 27U,
  kRet          = 28U,
  kEndLoop      = 29U,
  kLabel        = 30U,
  kDcl          = 31U,
  kPow          = 32U,
  kCrs          = 33U,
  kSgn          = 34U,
  kAbs          = 35U,
  kNrm          = 36U,
  kSinCos       = 37U,
  kRep          = 38U,
  kEndRep       = 39U,
  kIf           = 40U,
  kIfC          = 41U,
  kElse         = 42U,
  kEndIf        = 43U,
  kBreak        = 44U,
  kBreakC       = 45U,
  kMova         = 46U,
  kDefB         = 47U,
  kDefI         = 48U,

  kTexCrd       = 64U,
  kTexKill      = 65U,
  kTexLd        = 66U,
  kTexBem       = 67U,
  kTexBemL      = 68U,
  kTexReg2Ar    = 69U,
  kTexReg2Gb    = 70U,
  kTexM3x2Pad   = 71U,
  kTexM3x2Tex   = 72U,
  kTexM3x3Pad   = 73U,
  kTexM3x3Tex   = 74U,
  kReserved0    = 75U,
  kTexM3x3Spec  = 76U,
  kTexM3x3VSpec = 77U,
  kExpP         = 78U,
  kLogP         = 79U,
  kCnd          = 80U,
  kDef          = 81U,
  kTexReg2Rgb   = 82U,
  kTexDp3Tex    = 83U,
  kTexM3x2Depth = 84U,
  kTexDp3       = 85U,
  kTexM3x3      = 86U,
  kTexDepth     = 87U,
  kCmp          = 88U,
  kBem          = 89U,
  kDp2Add       = 90U,
  kDsX          = 91U,
  kDsY          = 92U,
  kTexLdd       = 93U,
  kSetP         = 94U,
  kTexLdl       = 95U,
  kBreakP       = 96U,

  kPhase        = 0xFFFDU,
  kComment      = 0xFFFEU,
  kEnd          = 0xFFFFU,
};

/// Register files
enum class RegisterType : uint8t {
  kTemp          = 0U,
  kInput         = 1U,
  kConst         = 2U,
  kAddr          = 3U,  ///< Address register of a vertex shader
  kTexture       = 3U,  ///< Texture register of a pixel shader. Same value as @c kAddr.
  kRasterizerOut = 4U,  ///< See @ref RasterizerOutIndex
  kAttributeOut  = 5U,  ///< Color output of a vertex shader
  kTexCoordOut   = 6U,  ///< Texture coordinate output of a vertex shader
  kOutput        = 6U,  ///< Output of a vertex shader 3.0. Same value as @c kTexCoordOut.
  kConstInt      = 7U,
  kColorOut      = 8U,  ///< Color output of a pixel shader
  kDepthOut      = 9U,  ///< Depth output of a pixel shader
  kSampler       = 10U,
  kConst2        = 11U, ///< Constants 2048 to 4095
  kConst3        = 12U, ///< Constants 4096 to 6143
  kConst4        = 13U, ///< Constants 6144 to 8191
  kConstBool     = 14U,
  kLoop          = 15U, ///< Loop counter
  kTempFloat16   = 16U,
  kMiscType      = 17U, ///< See @ref MiscTypeIndex
  kLabel         = 18U,
  kPredicate     = 19U,
  kPixelTexCoord = 20U, ///< Not in the bytecode. Texture coordinate input of a pixel shader.
};

/// Usage of a shader input or output
enum class SemanticUsage : uint8t {
  kPosition     = 0U,
  kBlendWeight  = 1U,
  kBlendIndices = 2U,
  kNormal       = 3U,
  kPointSize    = 4U,
  kTexCoord     = 5U,
  kTangent      = 6U,
  kBinormal     = 7U,
  kTessFactor   = 8U,
  kPositionT    = 9U,
  kColor        = 10U,
  kFog          = 11U,
  kDepth        = 12U,
  kSample       = 13U,
};

/// @brief Semantic that links shader inputs and outputs
struct Semantic {
    SemanticUsage                usage = SemanticUsage::kPosition;
    uint32t                      index = 0U;

    [[nodiscard]] constexpr auto operator==(const Semantic& other) const noexcept -> bool = default;
};

/// Texture type of a sampler declaration
enum class TextureType : uint8t {
  kTexture2D   = 2U,
  kTextureCube = 3U,
  kTexture3D   = 4U,
};

/// Indices of @c RegisterType::kRasterizerOut registers
enum class RasterizerOutIndex : uint8t {
  kPosition  = 0U,
  kFog       = 1U,
  kPointSize = 2U,
};

/// Indices of @c RegisterType::kMiscType registers
enum class MiscTypeIndex : uint8t {
  kPosition = 0U,
  kFace     = 1U,
};

/// Comparison of the @c IfC, @c BreakC and @c SetP instructions
enum class ComparisonMode : uint8t {
  kNever        = 0U,
  kGreaterThan  = 1U,
  kEqual        = 2U,
  kGreaterEqual = 3U,
  kLessThan     = 4U,
  kNotEqual     = 5U,
  kLessEqual    = 6U,
  kAlways       = 7U,
};

/// Variants of the @c TexLd instruction
enum class TexLdMode : uint8t {
  kRegular = 0U,
  kProject = 1U,
  kBias    = 2U,
};

enum class ShaderType : uint8t {
  kVertex = 0U,
  kPixel  = 1U,
};

/// @brief Shader model version
struct ShaderVersion {
    uint32t                      major = 0U;
    uint32t                      minor = 0U;

    [[nodiscard]] constexpr auto operator==(const ShaderVersion& other) const noexcept
      -> bool = default;
};

/// @brief Register type with everything that is needed to tell what it means
///
/// Some register types have the same value but are different things depending on the shader.
struct UnambiguousRegisterType {
    RegisterType registerType       = RegisterType::kTemp;
    ShaderType   shaderType         = ShaderType::kVertex;
    uint32t      shaderVersionMajor = 0U;
};

/// Comparison of the alpha test. The values are the ones of @c VkCompareOp.
enum class AlphaTestComparisonMode : uint8t {
  kNever          = 0U,
  kLess           = 1U,
  kEqual          = 2U,
  kLessOrEqual    = 3U,
  kGreater        = 4U,
  kNotEqual       = 5U,
  kGreaterOrEqual = 6U,
  kAlways         = 7U,
};

enum class FogMode : uint8t {
  kNone   = 0U,
  kExp    = 1U,
  kExp2   = 2U,
  kLinear = 3U,
};

/// @brief Size of the matrix that a matrix instruction multiplies with
struct MatrixSize {
    uint32t                      columns = 0U; ///< Components that are read from each register
    uint32t                      rows    = 0U; ///< Registers that are read, and written components

    [[nodiscard]] constexpr auto operator==(const MatrixSize& other) const noexcept
      -> bool = default;
};

/// @returns Matrix size of a matrix instruction, or nothing for other instructions
[[nodiscard]] constexpr auto getMatrixSize(OpCode opCode) noexcept -> dakt::optional<MatrixSize> {
  switch (opCode) {
    case OpCode::kM3x2: return MatrixSize{.columns = 3U, .rows = 2U};
    case OpCode::kM3x3: return MatrixSize{.columns = 3U, .rows = 3U};
    case OpCode::kM3x4: return MatrixSize{.columns = 3U, .rows = 4U};
    case OpCode::kM4x3: return MatrixSize{.columns = 4U, .rows = 3U};
    case OpCode::kM4x4: return MatrixSize{.columns = 4U, .rows = 4U};
    default           : return dakt::nullopt;
  }
}

auto operator<<(dakt::ostream& os, ShaderType type) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, UnambiguousRegisterType type) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, OpCode opCode) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, SemanticUsage usage) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, TextureType type) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, RasterizerOutIndex index) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, MiscTypeIndex index) -> dakt::ostream&;

/// @brief Prints a register index, or the name of the register if the register type has names
auto printRegisterIndex(dakt::ostream& os, RegisterType type, uint32t index) -> dakt::ostream&;

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_SM3_TYPES_HXX
