/// @file shader_analysis.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds out which constants, samplers, inputs and render targets a shader uses
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include <d3d9/constant_copy.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/util.hxx>
#include <dxbc-spirv/sm3/io_map.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <log/log.hxx>
#include <util/bit.hxx>
#include <util/math.hxx>
#include <util/small_vector.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

namespace sm3                              = dxbc_spv::sm3;

/// Shader model of pixel shaders with declared inputs
constexpr uint32t kDeclaredInputsVersion   = 3U;
/// Dwords in a constant register
constexpr uint32t kDwordsPerConstant       = 4U;

/// Name of a constant that every version of FXAA 3.11 has
constexpr dakt::string_view kFxaaThreshold = "fxaaQualityEdgeThresholdMin";

/// @brief Bit mask that grows with the highest bit
class ConstantMask {

  public:
    void set(uint32t bit) {
      const usize Index = bit / bit::kBitsPerDword;

      if (Index >= m_dwords.size()) {
        m_dwords.resize(Index + 1U);
      }

      m_dwords[Index] |= 1U << (bit % bit::kBitsPerDword);
    }

    void clear(uint32t bit) noexcept {
      const usize Index = bit / bit::kBitsPerDword;

      if (Index < m_dwords.size()) {
        m_dwords[Index] &= ~(1U << (bit % bit::kBitsPerDword));
      }
    }

    [[nodiscard]] auto dwords() const noexcept -> dakt::span<const uint32t> {
      return {m_dwords.data(), m_dwords.size()};
    }

  private:
    /// Enough for all float constants without software vertex processing
    static constexpr usize                kEmbeddedDwords = 8U;

    SmallVector<uint32t, kEmbeddedDwords> m_dwords;
};

/// @returns Mask with one bit, or 0 for a register that no shader model has
constexpr auto registerBit(uint32t index) noexcept -> uint32t {
  return index < bit::kBitsPerDword ? 1U << index : 0U;
}

/// @returns Index of the sampler that a texture instruction uses, or nothing for other instructions
auto findSampler(const sm3::Instruction& op, const sm3::ShaderInfo& info)
  -> dakt::optional<uint32t> {
  switch (op.getOpCode()) {
    case sm3::OpCode::kTexLd:
      // Before 2.0, the sampler has the index of the destination
      return info.getVersion().major <= 1U ? op.getDst().getIndex() : op.getSrc(1U).getIndex();

    case sm3::OpCode::kTexLdl:
    case sm3::OpCode::kTexLdd      : return op.getSrc(1U).getIndex();

    case sm3::OpCode::kTexReg2Ar   :
    case sm3::OpCode::kTexReg2Gb   :
    case sm3::OpCode::kTexReg2Rgb  :
    case sm3::OpCode::kTexM3x2Tex  :
    case sm3::OpCode::kTexM3x3Tex  :
    case sm3::OpCode::kTexM3x3     :
    case sm3::OpCode::kTexM3x2Depth:
    case sm3::OpCode::kTexM3x3Spec :
    case sm3::OpCode::kTexM3x3VSpec:
    case sm3::OpCode::kTexDp3Tex   :
    case sm3::OpCode::kTexDp3      :
    case sm3::OpCode::kTexBem      :
    case sm3::OpCode::kTexBemL     : return op.getDst().getIndex();

    default                        : return dakt::nullopt;
  }
}

} // namespace

struct D3D9ShaderAnalysis::ConstantUsage {
    /// Number of definitions that need no memory allocation
    static constexpr usize                                  kEmbeddedCount = 16U;

    ConstantMask                                            floats;
    ConstantMask                                            ints;

    SmallVector<D3D9ImmediateFloatConstant, kEmbeddedCount> definedFloats;
    SmallVector<uint32t, kEmbeddedCount>                    definedInts;

    /// Highest float constant that an instruction names plus one, without what it adds to the index
    uint32t floatOperandEnd = 0U;
    /// Highest float constant of the variables in the constant table plus one, 0 without a table
    uint32t floatTableEnd   = 0U;

    /// Whether this is a vertex shader that can use software vertex processing
    bool swvp               = false;
};

D3D9ShaderAnalysis::D3D9ShaderAnalysis(const dxbc_spv::util::ByteReader& code, bool swvp) {
  if (!code) {
    Logger::error("No code chunk found in shader.");
    return;
  }

  sm3::Parser parser(code);
  m_shader_info = parser.getShaderInfo();

  if (!m_shader_info) {
    Logger::error("Failed to parse code chunk.");
    return;
  }

  // Before 2.0, the color is the value of a temporary register
  if (isPixelShader() && m_shader_info.getVersion().major == 1U) {
    m_used_render_targets = 1U;
  }

  ConstantUsage usage;
  usage.swvp = swvp && !isPixelShader();

  while (parser) {
    const sm3::Instruction Op = parser.parseInstruction();

    if (!Op) {
      return;
    }

    handleInstruction(Op, usage);
  }

  createConstantLayout(usage);

  // Shift up these sampler bits so we can just do an or per-draw in the device
  if (!isPixelShader()) {
    m_used_samplers         <<= kFirstVsSamplerSlot;
    m_explicit_lod_samplers <<= kFirstVsSamplerSlot;
  }

  m_length = parser.getByteOffset();
}

void D3D9ShaderAnalysis::handleInstruction(const sm3::Instruction& op, ConstantUsage& usage) {
  if (op.getOpCode() == sm3::OpCode::kComment) {
    const sm3::ConstantTable Table(dxbc_spv::util::ByteReader(op.getCommentData()));

    for (const sm3::ConstantInfo& info : Table.entries()) {
      if (info.registerSet == sm3::ConstantType::kFloat4) {
        usage.floatTableEnd = dakt::max(usage.floatTableEnd, info.index + info.count);

        if (isPixelShader() && info.name == kFxaaThreshold) {
          m_fxaa_threshold = info.index;
        }
      }
    }

    return;
  }

  const auto Matrix = sm3::getMatrixSize(op.getOpCode());

  for (uint32t i = 0U; i < op.getSrcCount(); i++) {
    // The rows of a matrix are in consecutive registers
    handleSource(op.getSrc(i), i != 0U && Matrix ? Matrix->rows : 1U, usage);
  }

  if (isPixelShader()
      && op.hasDst()
      && op.getDst().getRegisterType()
      == sm3::RegisterType::kColorOut) {
    m_used_render_targets |= static_cast<D3D9RenderTargetMask>(registerBit(op.getDst().getIndex()));
  }

  if (const auto Sampler = findSampler(op, m_shader_info); Sampler) {
    m_used_samplers |= registerBit(*Sampler);

    if (op.getOpCode() == sm3::OpCode::kTexLdl) {
      m_explicit_lod_samplers |= registerBit(*Sampler);
    }
  }

  if (op.hasImm()) {
    handleDefinition(op, usage);
  } else if (op.hasDcl()) {
    handleDeclaration(op);
  }
}

void D3D9ShaderAnalysis::handleSource(const sm3::Operand& operand,
                                      uint32t             count,
                                      ConstantUsage&      usage) {
  const uint32t Index = operand.getIndex();

  switch (operand.getRegisterType()) {
    case sm3::RegisterType::kConst: handleFloatConstant(operand, count, usage); break;

    case sm3::RegisterType::kConstInt:
      m_constants.intCount = dakt::max(m_constants.intCount, Index + count);

      for (uint32t i = 0U; i < count; i++) {
        usage.ints.set(Index + i);
      }
      break;

    case sm3::RegisterType::kConstBool:
      m_constants.boolCount = dakt::max(m_constants.boolCount, Index + count);

      // SWVP raises the constant limit too high to use bit mask
      if (!usage.swvp) {
        m_constants.boolMask |= registerBit(Index);
      }
      break;

    case sm3::RegisterType::kInput:
      if (isPixelShader() && m_shader_info.getVersion().major < kDeclaredInputsVersion) {
        addFlatShading({.usage = sm3::SemanticUsage::kColor, .index = Index});
      }
      break;

    default: break;
  }
}

void D3D9ShaderAnalysis::handleFloatConstant(const sm3::Operand& operand,
                                             uint32t             count,
                                             ConstantUsage&      usage) {
  const uint32t Index    = operand.getIndex();
  m_constants.floatCount = dakt::max(m_constants.floatCount, Index + count);
  usage.floatOperandEnd  = dakt::max(usage.floatOperandEnd, Index + count);

  // With dynamic indexing, the constants that the shader defines have to be in the constant buffer
  // as well
  if (operand.hasRelativeAddressing()) {
    const uint32t HardwareCount =
      isPixelShader() ? sm3::kMaxFloatConstantsPs : sm3::kMaxFloatConstantsVs;

    m_constants.floatCount = dakt::max(
      m_constants.floatCount, usage.swvp ? sm3::kMaxFloatConstantsSoftware : HardwareCount);
    m_constants.floatsAccessedDynamically = true;
    return;
  }

  // Gather indices of statically accessed constants
  for (uint32t i = 0U; i < count; i++) {
    usage.floats.set(Index + i);
  }
}

void D3D9ShaderAnalysis::handleDefinition(const sm3::Instruction& op, ConstantUsage& usage) {
  const uint32t Index = op.getDst().getIndex();

  switch (op.getOpCode()) {
    case sm3::OpCode::kDef:
      {
        const sm3::Operand& value        = op.getImm();
        m_immediate_constants.floatCount = dakt::max(m_immediate_constants.floatCount, Index + 1U);

        usage.definedFloats.push_back({
         .index = Index,
         .value = Vector4(value.getImmediate<float>(0U),
                          value.getImmediate<float>(1U),
                          value.getImmediate<float>(2U),
                          value.getImmediate<float>(3U)),
        });
        break;
      }

    case sm3::OpCode::kDefI:
      m_immediate_constants.intCount = dakt::max(m_immediate_constants.intCount, Index + 1U);
      usage.definedInts.push_back(Index);
      break;

    default:
      m_immediate_constants.boolCount = dakt::max(m_immediate_constants.boolCount, Index + 1U);
      break;
  }
}

void D3D9ShaderAnalysis::handleDeclaration(const sm3::Instruction& op) {
  const sm3::RegisterType Type     = op.getDst().getRegisterType();
  const sm3::Semantic     Semantic = op.getDcl().getSemantic();

  if (Type == sm3::RegisterType::kSampler) {
    m_used_samplers |= registerBit(op.getDst().getIndex());
  } else if (Type == sm3::RegisterType::kInput && !isPixelShader()) {
    m_input_signature.add(Semantic);
  } else if (isPixelShader()
             && m_shader_info.getVersion().major
             == kDeclaredInputsVersion
             && Semantic.usage
             == sm3::SemanticUsage::kColor) {
    addFlatShading(Semantic);
  }
}

void D3D9ShaderAnalysis::addFlatShading(const sm3::Semantic& semantic) noexcept {
  // Outputs of the fixed-function vertex shader and inputs of the fixed-function pixel shader have
  // reserved locations, to make sure that programmable shaders are compatible with them. The
  // compiler does the same thing when determining IO locations. Only the first two colors have one.
  if (const auto Location = sm3::IoMap::findFixedFunctionLocation(semantic); Location) {
    m_flat_shading_mask |= registerBit(*Location);
  }
}

void D3D9ShaderAnalysis::createConstantLayout(ConstantUsage& usage) {
  // Whatever an index is, it is within one of the variables that the compiler knew about. Without
  // a table, it could be anywhere.
  m_constants.floatLimit =
    m_constants.floatsAccessedDynamically && usage.floatTableEnd != 0U
      ? dakt::min(m_constants.floatCount, dakt::max(usage.floatTableEnd, usage.floatOperandEnd))
      : m_constants.floatCount;

  // The compiler will always constant-fold inline constants that are statically indexed, so there
  // is no need to keep them around
  for (const D3D9ImmediateFloatConstant& constant : usage.definedFloats) {
    usage.floats.clear(constant.index);
  }

  for (const uint32t Index : usage.definedInts) {
    usage.ints.clear(Index);
  }

  D3D9ConstantBufferLayout floats =
    m_constants.floatsAccessedDynamically
      ? D3D9ConstantBufferLayout(m_constants.floatCount,
                                 usage.floats.dwords(),
                                 {usage.definedFloats.data(), usage.definedFloats.size()})
      : D3D9ConstantBufferLayout(usage.floats.dwords());

  D3D9ConstantBufferLayout ints(usage.ints.dwords());
  D3D9ConstantBufferLayout bools;

  if (usage.swvp) {
    // Without software vertex processing, booleans are passed in a specialization constant, so
    // their layout is empty. Pad them to a multiple of 16 bytes so we can trivially keep all the
    // other constants aligned.
    const uint32t DwordCount =
      align(m_constants.boolCount, bit::kBitsPerDword) / bit::kBitsPerDword;
    bools = D3D9ConstantBufferLayout(align(DwordCount, kDwordsPerConstant));
  }

  m_constant_layout =
    D3D9ConstantBufferCopy::getOrCreate(dakt::move(floats), dakt::move(ints), dakt::move(bools));
}

DAKTLIB_END_NAMESPACE_SWVK
