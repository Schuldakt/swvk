/// @file fake_vulkan_shader_ir.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Stands in for the shader converter of the Direct3D 9 frontend, and has shaders for tests
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_SHADER_IR_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_SHADER_IR_HXX

#include <core/config>

#include <algorithm>
#include <atomic>
#include <string>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <util/error.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test::shader_ir {

namespace ir                                 = dxbc_spv::ir;
namespace sm3                                = dxbc_spv::sm3;

/// Binding slot of the float constants. The ones of vertex shaders have one more.
inline constexpr uint32t kConstantSlot       = 3U;
/// Binding slot of the first texture of a vertex shader
inline constexpr uint32t kFirstVertexTexture = 17U;

/// @brief Replaces the render states and constants that the front end leaves as inputs
///
/// The frontend has a pass for this. This one is simpler, but uses the same means: constant
/// buffers, specialization constants, and a push data block with small members that is shared by
/// both stages.
class LowerLegacyInputs {

  public:
    explicit LowerLegacyInputs(ir::Builder& builder)
        : m_builder(&builder) {}

    void run() {
      dakt::vector<ir::SsaDef> inputs;

      for (const ir::Op& op : m_builder->getDeclarations()) {
        if (op.getOpCode() == ir::OpCode::kEntryPoint) {
          m_entry_point = op.getDef();
          m_is_vertex   = op.getOperand(1U).as<ir::ShaderStage>() == ir::ShaderStage::kVertex;
        } else if (op.getOpCode()
                   == ir::OpCode::kDclInputBuiltIn
                   && op.getOperand(1U).as<ir::BuiltIn>()
                   >= ir::BuiltIn::kLegacyAlphaTest) {
          inputs.push_back(op.getDef());
        }
      }

      ir::Type type;
      type.addStructMember(ir::ScalarType::kU8, 3U)
        .addStructMember(ir::ScalarType::kU8)
        .addStructMember(ir::ScalarType::kF32);
      m_push_data =
        m_builder->add(ir::Op::makeDclPushData(type, m_entry_point, 0U, ir::ShaderStageMask()));
      m_builder->add(ir::Op::makeDebugMemberName(m_push_data, 0U, "color"));
      m_builder->add(ir::Op::makeDebugMemberName(m_push_data, 1U, "ref"));

      for (const ir::SsaDef Input : inputs) {
        lowerInput(Input);
      }
    }

  private:
    ir::Builder* m_builder;
    ir::SsaDef   m_entry_point;
    ir::SsaDef   m_push_data;
    ir::SsaDef   m_spec_constant;
    bool         m_is_vertex = false;

    void         lowerInput(ir::SsaDef input) {
      const auto BuiltIn = m_builder->getOp(input).getOperand(1U).as<ir::BuiltIn>();
      const bool bBuffer =
        BuiltIn == ir::BuiltIn::kLegacyConstFloat || BuiltIn == ir::BuiltIn::kLegacyConstInt;

      dakt::vector<ir::SsaDef> uses;
      m_builder->getUses(input, uses);

      const bool bUsed = dakt::ranges::any_of(uses, [this](ir::SsaDef use) -> bool {
        return m_builder->getOp(use).getOpCode() == ir::OpCode::kInputLoad;
      });

      ir::SsaDef buffer;

      if (bBuffer && bUsed) {
        const uint32t Slot = kConstantSlot
                             + (m_is_vertex ? 1U : 0U)
                             + (BuiltIn == ir::BuiltIn::kLegacyConstInt ? 2U : 0U);
        buffer             = m_builder->add(dakt::move(
          ir::Op::makeDclCbv(m_builder->getOp(input).getType(), m_entry_point, 0U, Slot, 1U)
            .setFlags(ir::OpFlag::kInBounds)));
      }

      for (const ir::SsaDef Use : uses) {
        if (m_builder->getOp(Use).getOpCode() != ir::OpCode::kInputLoad) {
          m_builder->remove(Use);
        } else if (buffer) {
          loadConstant(Use, buffer);
        } else {
          loadState(Use);
        }
      }

      m_builder->remove(input);
    }

    void loadConstant(ir::SsaDef load, ir::SsaDef buffer) {
      constexpr uint32t kAlignment = 16U;

      const ir::Type    Type       = m_builder->getOp(load).getType();
      const auto        Address    = m_builder->getOp(load).getOperand(1U).as<ir::SsaDef>();
      const ir::SsaDef  Zero       = m_builder->makeConstant(0U);
      const ir::SsaDef  Descriptor = m_builder->addBefore(
        load, ir::Op::makeDescriptorLoad(ir::Type(ir::ScalarType::kCbv), buffer, Zero));

      m_builder->rewriteOp(load,
                           dakt::move(ir::Op::makeBufferLoad(Type, Descriptor, Address, kAlignment)
                                        .setFlags(ir::OpFlag::kInBounds)));
    }

    /// @brief Takes floats from push data, and everything else from a specialization constant
    void loadState(ir::SsaDef load) {
      const ir::BasicType Type = m_builder->getOp(load).getType().getBaseType(0U);
      ir::Op              vector(ir::OpCode::kCompositeConstruct, ir::Type(Type));
      ir::SsaDef          value;

      for (uint32t i = 0U; i < Type.getVectorSize(); i++) {
        value = Type.isFloatType() ? loadFloat(load, Type.getVectorSize(), i)
                                   : loadSpecConstant(load, Type);
        vector.addOperand(value);
      }

      if (Type.isVector()) {
        value = m_builder->addBefore(load, dakt::move(vector));
      }

      m_builder->rewriteDef(load, value);
    }

    [[nodiscard]] auto loadFloat(ir::SsaDef ref, uint32t size, uint32t index) const -> ir::SsaDef {
      constexpr uint32t kColorSize = 3U;

      const ir::Type    Float(ir::ScalarType::kF32);

      if (size != kColorSize) {
        const ir::SsaDef Member = m_builder->makeConstant(2U);
        return m_builder->addBefore(ref, ir::Op::makePushDataLoad(Float, m_push_data, Member));
      }

      const ir::SsaDef Member = m_builder->makeConstant(0U, index);
      const ir::SsaDef Value  = m_builder->addBefore(
        ref, ir::Op::makePushDataLoad(ir::Type(ir::ScalarType::kU8), m_push_data, Member));
      return m_builder->addBefore(ref, ir::Op::makeConvertItoF(Float, Value));
    }

    auto loadSpecConstant(ir::SsaDef ref, ir::BasicType type) -> ir::SsaDef {
      constexpr uint32t kStateBits = 3U;

      const ir::Type    Uint(ir::ScalarType::kU32);

      if (!m_spec_constant) {
        m_spec_constant = m_builder->add(ir::Op::makeDclSpecConstant(Uint, m_entry_point, 1U, 0U));
      }

      const ir::SsaDef First = m_builder->makeConstant(0U);
      const ir::SsaDef Count = m_builder->makeConstant(type.isBoolType() ? 1U : kStateBits);
      const ir::SsaDef Bits =
        m_builder->addBefore(ref, ir::Op::makeUBitExtract(Uint, m_spec_constant, First, Count));

      return type.isBoolType()
               ? m_builder->addBefore(ref, ir::Op::makeINe(ir::Type(type), Bits, First))
               : Bits;
    }
};

/// @brief Bytecode of a shader, assembled by a test or read from a file
class Bytecode {

  public:
    explicit Bytecode(dakt::vector<uint8t> bytes) noexcept
        : m_bytes(dakt::move(bytes)) {}

    // Assembled bytecode only gives out a reader
    explicit Bytecode(const sm3::test::Bytecode& code) {
      const auto Data = code.reader().getData();
      m_bytes.assign(Data.begin(), Data.end());
    }

    /// @returns Reader for the bytecode, which must outlive the reader
    [[nodiscard]] auto reader() const -> dxbc_spv::util::ByteReader {
      return dxbc_spv::util::ByteReader(m_bytes);
    }

  private:
    dakt::vector<uint8t> m_bytes;
};

/// @brief What a converter was asked to do
struct ConverterState {
    dakt::atomic<uint32t> conversions = {0U};
    dakt::atomic<uint32t> dumps       = {0U};
    /// Number of converters that exist
    dakt::atomic<uint32t> alive       = {0U};
    /// The next conversions throw
    dakt::atomic<uint32t> failures    = {0U};
};

/// @brief Converts Direct3D 9 bytecode
class Sm3Converter final : public SwvkIrShaderConverter {

  public:
    Sm3Converter(Bytecode code, dakt::string name, ConverterState* state = nullptr)
        : m_code(dakt::move(code))
        , m_name(dakt::move(name))
        , m_state(state) {
      if (m_state != nullptr) {
        m_state->alive.fetch_add(1U);
      }
    }

    ~Sm3Converter() override {
      if (m_state != nullptr) {
        m_state->alive.fetch_sub(1U);
      }
    }

    Sm3Converter(const Sm3Converter&)                    = delete;
    Sm3Converter(Sm3Converter&&)                         = delete;
    auto operator=(const Sm3Converter&) -> Sm3Converter& = delete;
    auto operator=(Sm3Converter&&) -> Sm3Converter&      = delete;

    void convertShader(ir::Builder& builder) override {
      if (m_state != nullptr) {
        m_state->conversions.fetch_add(1U);

        if (m_state->failures.load() != 0U) {
          m_state->failures.fetch_sub(1U);
          throw SwvkError("Failed to convert shader");
        }
      }

      sm3::ConverterOptions options;
      options.name              = m_name;
      options.includeDebugNames = true;

      if (!sm3::Converter(m_code.reader(), options).convertShader(builder)) {
        throw SwvkError("Failed to convert shader");
      }

      LowerLegacyInputs(builder).run();
    }

    [[nodiscard]] auto determineResourceIndex(ir::ShaderStage stage,
                                              ir::ScalarType  type,
                                              uint32t /*regSpace*/,
                                              uint32t regIndex) const -> uint32t override {
      const bool bConstants = type == ir::ScalarType::kCbv;
      return regIndex
             + (!bConstants && stage == ir::ShaderStage::kVertex ? kFirstVertexTexture : 0U);
    }

    void dumpSource(const dakt::string& /*path*/) const override {
      if (m_state != nullptr) {
        m_state->dumps.fetch_add(1U);
      }
    }

    [[nodiscard]] auto getDebugName() const -> dakt::string override { return m_name; }

  private:
    Bytecode        m_code;
    dakt::string    m_name;
    ConverterState* m_state;
};

/// @brief Vertex shader 3.0 that transforms the position, and copies a color and coordinates
///
/// Reads the inputs v0 (position), v1 (color) and v2 (coordinates), and the constants c0 to c3.
[[nodiscard]] inline auto makeVertexShader() -> Bytecode {
  using sm3::OpCode;
  using sm3::RegisterType;
  using sm3::SemanticUsage;
  using sm3::test::makeDst;
  using sm3::test::makeSemantic;
  using sm3::test::makeSrc;

  sm3::test::Bytecode code(sm3::ShaderType::kVertex, sm3::test::kVersionMajor3, 0U);

  uint32t             index = 0U;

  for (const SemanticUsage Usage :
       {SemanticUsage::kPosition, SemanticUsage::kColor, SemanticUsage::kTexCoord}) {
    code.add(OpCode::kDcl, {makeSemantic(Usage, 0U), makeDst(RegisterType::kInput, index)});
    code.add(OpCode::kDcl, {makeSemantic(Usage, 0U), makeDst(RegisterType::kOutput, index)});
    index++;
  }

  code
    .add(OpCode::kM4x4,
         {
          makeDst(RegisterType::kOutput, 0U),
          makeSrc(RegisterType::kInput, 0U),
          makeSrc(RegisterType::kConst, 0U),
         })
    .add(OpCode::kMov, {makeDst(RegisterType::kOutput, 1U), makeSrc(RegisterType::kInput, 1U)})
    .add(OpCode::kMov, {makeDst(RegisterType::kOutput, 2U), makeSrc(RegisterType::kInput, 2U)})
    .end();
  return Bytecode(code);
}

/// @brief Pixel shader 3.0 that multiplies a texture (s1), a color and a constant (c5)
[[nodiscard]] inline auto makePixelShader() -> Bytecode {
  using sm3::OpCode;
  using sm3::RegisterType;
  using sm3::SemanticUsage;
  using sm3::test::makeDst;
  using sm3::test::makeSemantic;
  using sm3::test::makeSrc;

  constexpr uint32t   kConstant = 5U;

  sm3::test::Bytecode code(sm3::ShaderType::kPixel, sm3::test::kVersionMajor3, 0U);
  code
    .add(OpCode::kDcl, {makeSemantic(SemanticUsage::kColor, 0U), makeDst(RegisterType::kInput, 0U)})
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kTexCoord, 0U), makeDst(RegisterType::kInput, 1U)})
    .add(OpCode::kDcl,
         {
          sm3::test::makeTextureType(sm3::TextureType::kTexture2D),
          makeDst(RegisterType::kSampler, 1U),
         })
    .add(OpCode::kTexLd,
         {
          makeDst(RegisterType::kTemp, 0U),
          makeSrc(RegisterType::kInput, 1U),
          makeSrc(RegisterType::kSampler, 1U),
         })
    .add(OpCode::kMul,
         {
          makeDst(RegisterType::kTemp, 0U),
          makeSrc(RegisterType::kTemp, 0U),
          makeSrc(RegisterType::kInput, 0U),
         })
    .add(OpCode::kMul,
         {
          makeDst(RegisterType::kColorOut, 0U),
          makeSrc(RegisterType::kTemp, 0U),
          makeSrc(RegisterType::kConst, kConstant),
         })
    .end();
  return Bytecode(code);
}

/// @brief Pixel shader 1.1 that multiplies a texture (t0) and a color
///
/// The type of the texture is not known, so there is a declaration for each type.
[[nodiscard]] inline auto makeOldPixelShader() -> Bytecode {
  using sm3::OpCode;
  using sm3::RegisterType;
  using sm3::test::makeDst;
  using sm3::test::makeSrc;

  sm3::test::Bytecode code(sm3::ShaderType::kPixel, 1U, 1U);
  code.add(OpCode::kTexLd, {makeDst(RegisterType::kTexture, 0U)})
    .add(OpCode::kMul,
         {
          makeDst(RegisterType::kTemp, 0U),
          makeSrc(RegisterType::kTexture, 0U),
          makeSrc(RegisterType::kInput, 0U),
         })
    .end();
  return Bytecode(code);
}

/// @returns Options of a device with common features and descriptor sets
[[nodiscard]] inline auto makeCreateInfo() -> SwvkIrShaderCreateInfo {
  SwvkIrShaderCreateInfo info;
  info.options.flags.set(SwvkShaderCompileFlag::kSupports16BitArithmetic,
                         SwvkShaderCompileFlag::kSupportsSubDwordPushData);
  info.options.maxUniformBufferSize      = static_cast<uint32t>(kMaxUniformBufferSize);
  info.options.minStorageBufferAlignment = 4U;
  return info;
}

/// @brief Creates a shader object for bytecode
[[nodiscard]] inline auto makeShader(Bytecode                      code,
                                     dakt::string                  name,
                                     const SwvkIrShaderCreateInfo& info = makeCreateInfo(),
                                     ConverterState* state = nullptr) -> Rc<SwvkIrShader> {
  return makeRc<SwvkIrShader>(info,
                              makeRc<Sm3Converter>(dakt::move(code), dakt::move(name), state));
}

} // namespace test::shader_ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_SHADER_IR_HXX
