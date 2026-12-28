/// @file shader_lowering.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Gives the Direct3D 9 state that a translated shader reads a place in the binding model
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cassert>
#include <cstddef>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include <d3d9/caps.hxx>
#include <d3d9/constant_copy.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/shader_lowering.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/spec_data.hxx>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <swtor-vk/limits.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

namespace ir = dxbc_spv::ir;

using ir::BuiltIn;
using ir::Op;
using ir::OpCode;
using ir::ScalarType;
using ir::SsaDef;
using ir::Type;

/// Number of uses of an input that need no memory allocation
constexpr usize kEmbeddedUses   = 256U;

/// Size of a constant register in bytes
constexpr uint32t kConstantSize = 16U;

// Members of D3D9SharedPushData, as the shaders declare them

constexpr uint32t kFogColor     = 0U;
constexpr uint32t kAlphaRef     = 1U;
constexpr uint32t kFogScale     = 2U;
constexpr uint32t kFogEnd       = 3U;
constexpr uint32t kFogDensity   = 4U;

// Members of D3D9VsPushData

constexpr uint32t kFloatCount   = 0U;
constexpr uint32t kPointSize    = 1U;
constexpr uint32t kPointSizeMin = 2U;
constexpr uint32t kPointSizeMax = 3U;

/// Value of a color component that stands for 1
constexpr float kColorScale     = 255.0F;
/// Value of a fixed-point point size that stands for 1
constexpr float kPointSizeUnit  = 8.0F;

/// Sampler type that stands for a sampler without a texture
constexpr uint32t kNullTexture  = 3U;

/// @brief A value in @ref D3D9SpecData
struct SpecField {
    /// Name of the function that reads it
    dakt::string_view name;
    /// Position in @ref D3D9SpecData, in bytes
    usize offset        = 0U;
    /// First bit, relative to the offset
    uint32t    bitIndex = 0U;
    uint32t    bitCount = 0U;
    ScalarType type     = ScalarType::kU32;
};

constexpr SpecField kAlphaCompareOp = {
 .name     = "alphaCompareOp",
 .offset   = offsetof(D3D9SpecData, alphaTest),
 .bitCount = 3U,
};
constexpr SpecField kAlphaPrecision = {
 .name     = "alphaPrecisionBits",
 .offset   = offsetof(D3D9SpecData, alphaTest),
 .bitIndex = 4U,
 .bitCount = 4U,
};
constexpr SpecField kPointSprite = {
 .name     = "enablePointSprite",
 .offset   = offsetof(D3D9SpecData, enablePointSprite),
 .bitCount = 1U,
 .type     = ScalarType::kBool,
};
constexpr SpecField kClipPlaneCount = {
 .name     = "clipPlaneCount",
 .offset   = offsetof(D3D9SpecData, clipPlaneCount),
 .bitCount = 3U,
};
constexpr SpecField kDrefScale = {
 .name     = "samplerDrefScaleBits",
 .offset   = offsetof(D3D9SpecData, drefScale),
 .bitCount = 8U,
};
constexpr SpecField kFogEnable = {
 .name     = "fogEnable",
 .offset   = offsetof(D3D9SpecData, fogEnable),
 .bitCount = 1U,
 .type     = ScalarType::kBool,
};
constexpr SpecField kFogUseZ = {
 .name     = "fogUseZ",
 .offset   = offsetof(D3D9SpecData, fogUseZ),
 .bitCount = 1U,
 .type     = ScalarType::kBool,
};
constexpr SpecField kFogMode = {
 .name     = "fogMode",
 .offset   = offsetof(D3D9SpecData, fogModePixel),
 .bitCount = 2U,
};

// These have a value for each sampler or constant. The size is the one of a single value.

constexpr SpecField kSamplerProjection = {
 .name     = "samplerProjection",
 .offset   = offsetof(D3D9SpecData, samplerProjMask),
 .bitCount = 1U,
 .type     = ScalarType::kBool,
};
constexpr SpecField kSamplerTypeVs = {
 .name     = "samplerType",
 .offset   = offsetof(D3D9SpecData, vsSamplerTypes),
 .bitCount = 2U,
};
constexpr SpecField kSamplerTypePs = {
 .name     = "samplerType",
 .offset   = offsetof(D3D9SpecData, psSamplerTypes),
 .bitCount = 2U,
};
constexpr SpecField kSamplerModeVs = {
 .name     = "samplerMode",
 .offset   = offsetof(D3D9SpecData, vsSamplerModes),
 .bitCount = 2U,
};
constexpr SpecField kSamplerModePs = {
 .name     = "samplerMode",
 .offset   = offsetof(D3D9SpecData, psSamplerModes),
 .bitCount = 2U,
};
constexpr SpecField kBoolConstantsVs = {
 .name     = "loadBoolConstant",
 .offset   = offsetof(D3D9SpecData, vsBoolConstants),
 .bitCount = 1U,
 .type     = ScalarType::kBool,
};
constexpr SpecField kBoolConstantsPs = {
 .name     = "loadBoolConstant",
 .offset   = offsetof(D3D9SpecData, psBoolConstants),
 .bitCount = 1U,
 .type     = ScalarType::kBool,
};

/// Names of the specialization constants that programmable shaders use
constexpr auto kSpecConstantNames = dakt::to_array<dakt::string_view>({
 "commonState",
 "fogState",
 "samplerProjMask",
 "vsSamplerStateAndBoolConstants",
 "psSamplerTypes",
 "psSamplerModes",
 "psBoolConstants",
});

/// @brief The pass behind @ref lowerLegacyInputs
///
/// Clang with Microsoft's ABI evaluates arguments from the last to the first. Where the order in
/// which constants are created depends on that upstream, a comment says so.
class LegacyInputLowering {

  public:
    LegacyInputLowering(ir::Builder& builder, const D3D9ShaderAnalysis& analysis) noexcept
        : m_builder(&builder)
        , m_constants(analysis.getConstantLayout()) {}

    void run() {
      findEntryPoint();
      declareSharedPushData();

      if (isVertexShader()) {
        declareVsPushData();
      }

      declareStaticConstants();
      declareDynamicConstants();

      SmallVector<SsaDef, kEmbeddedInputs> inputs;

      for (const Op& op : m_builder->getDeclarations()) {
        if (op.getOpCode() == OpCode::kDclInputBuiltIn) {
          inputs.push_back(op.getDef());
        }
      }

      for (const SsaDef Input : inputs) {
        lowerInput(m_builder->getOp(Input));
      }
    }

  private:
    static constexpr usize kEmbeddedInputs = 32U;

    /// @brief A function that returns a value of a specialization constant
    struct SpecFunction {
        SpecField field;
        /// Whether the function has the index of the value as a parameter
        bool   isIndexed = false;
        SsaDef function;
    };

    ir::Builder*                  m_builder;
    const D3D9ConstantBufferCopy* m_constants;

    ir::ShaderStage               m_stage = ir::ShaderStage::kNone;
    SsaDef                        m_entry_point;

    /// Float constants that are not indexed dynamically, then integer constants
    SsaDef m_static_cbv;
    /// All float constants, if any is indexed dynamically
    SsaDef m_dynamic_cbv;
    SsaDef m_clip_plane_cbv;
    SsaDef m_texture_stage_cbv;

    /// Index of the first integer constant in the static buffer
    uint32t                                    m_first_int = 0U;

    SsaDef                                     m_shared_push_data;
    SsaDef                                     m_vs_push_data;

    dakt::array<SsaDef, kMaxNumSpecConstants>  m_spec_constants = {};
    SmallVector<SpecFunction, kEmbeddedInputs> m_spec_functions;

    [[nodiscard]] auto                         isVertexShader() const noexcept -> bool {
      return m_stage == ir::ShaderStage::kVertex;
    }

    [[nodiscard]] static auto getBuiltIn(const Op& decl) noexcept -> BuiltIn {
      return decl.getOperand(decl.getFirstLiteralOperandIndex()).as<BuiltIn>();
    }

    [[nodiscard]] static auto isLoad(const Op& op) noexcept -> bool {
      return op.getOpCode() == OpCode::kInputLoad;
    }

    void findEntryPoint() {
      for (const Op& op : m_builder->getDeclarations()) {
        if (op.getOpCode() == OpCode::kEntryPoint) {
          m_entry_point = op.getDef();
          m_stage       = op.getOperand(op.getFirstLiteralOperandIndex()).as<ir::ShaderStage>();
          return;
        }
      }

      throw SwvkError("D3D9: Shader has no entry point");
    }

    /// @returns The declaration of a built-in input, or an unknown instruction
    [[nodiscard]] auto findInput(BuiltIn builtIn) const -> const Op& {
      for (const Op& op : m_builder->getDeclarations()) {
        if (op.getOpCode() == OpCode::kDclInputBuiltIn && getBuiltIn(op) == builtIn) {
          return op;
        }
      }

      return m_builder->getOp(SsaDef());
    }

    void addName(SsaDef def, dakt::string_view name) {
      m_builder->add(Op::makeDebugName(def, name));
    }

    void addMemberName(SsaDef def, uint32t member, dakt::string_view name) {
      m_builder->add(Op::makeDebugMemberName(def, member, name));
    }

    // Declarations

    void declareSharedPushData() {
      Type type;
      type
        .addStructMember(ScalarType::kU8, 3U) // Fog color
        .addStructMember(ScalarType::kU8)     // Alpha ref
        .addStructMember(ScalarType::kF32)    // Fog scale
        .addStructMember(ScalarType::kF32)    // Fog end
        .addStructMember(ScalarType::kF32);   // Fog density

      // An empty mask stands for all stages
      static_assert(D3D9SharedPushData::kStages == VK_SHADER_STAGE_ALL_GRAPHICS);
      m_shared_push_data = m_builder->add(Op::makeDclPushData(
        type, m_entry_point, D3D9SharedPushData::kOffset, ir::ShaderStageMask()));

      addName(m_shared_push_data, "global");
      addMemberName(m_shared_push_data, kFogColor, "fogColor");
      addMemberName(m_shared_push_data, kAlphaRef, "alphaRef");
      addMemberName(m_shared_push_data, kFogScale, "fogDistanceScale");
      addMemberName(m_shared_push_data, kFogEnd, "fogDistanceEnd");
      addMemberName(m_shared_push_data, kFogDensity, "fogDensity");
    }

    void declareVsPushData() {
      Type type;
      type
        .addStructMember(ScalarType::kU16)  // Dynamic float count
        .addStructMember(ScalarType::kU16)  // Point size
        .addStructMember(ScalarType::kU16)  // Minimum point size
        .addStructMember(ScalarType::kU16); // Maximum point size

      static_assert(D3D9VsPushData::kStages == VK_SHADER_STAGE_VERTEX_BIT);
      m_vs_push_data = m_builder->add(Op::makeDclPushData(
        type, m_entry_point, D3D9VsPushData::kOffset, ir::ShaderStage::kVertex));

      addName(m_vs_push_data, "vs");
      addMemberName(m_vs_push_data, kFloatCount, "cFSize");
      addMemberName(m_vs_push_data, kPointSize, "pointSize");
      addMemberName(m_vs_push_data, kPointSizeMin, "pointSizeMin");
      addMemberName(m_vs_push_data, kPointSizeMax, "pointSizeMax");
    }

    /// @brief Declares a constant buffer. The frontend always binds all of it.
    auto declareCbv(const Type& type, D3D9ConstantBufferIndex index) -> SsaDef {
      return m_builder->add(
        dakt::move(Op::makeDclCbv(type, m_entry_point, 0U, dakt::to_underlying(index), 1U)
                     .setFlags(ir::OpFlag::kInBounds)));
    }

    /// @brief Declares the buffer with a structure of all constants that are not indexed
    /// dynamically
    void declareStaticConstants() {
      const D3D9ConstantBufferLayout& floats = m_constants->getLayout(D3D9ConstantType::kFloat);
      const D3D9ConstantBufferLayout& ints   = m_constants->getLayout(D3D9ConstantType::kInt);

      // Only software vertex processing has a buffer for them
      assert(m_constants->getLayout(D3D9ConstantType::kBool).computeConstantCount(0U) == 0U);

      m_first_int         = floats.isDynamicallyIndexed() ? 0U : floats.computeConstantCount(0U);

      const uint32t Count = m_first_int + ints.computeConstantCount(0U);

      if (Count == 0U) {
        return;
      }

      // More than twice the number of registers there are
      if (Count > Type::kMaxStructMembers) {
        throw SwvkError(str::format("D3D9: Shader uses ", Count, " constants"));
      }

      // Emit a dummy declaration first so we can accumulate type info and add debug names, then fix
      // it up later with the proper type
      Type type;
      m_static_cbv = declareCbv(type,
                                isVertexShader() ? D3D9ConstantBufferIndex::kVsStaticConstants
                                                 : D3D9ConstantBufferIndex::kPsStaticConstants);

      if (!floats.isDynamicallyIndexed()) {
        addConstantMembers(BuiltIn::kLegacyConstFloat, 'c', floats, type);
      }

      addConstantMembers(BuiltIn::kLegacyConstInt, 'i', ints, type);

      m_builder->setOpType(m_static_cbv, type);
      addName(m_static_cbv, "c");

      if (type.getStructMemberCount() == 1U) {
        renameSingleConstant();
      }
    }

    /// @brief Adds a member to the static constant buffer for each constant of a layout
    void addConstantMembers(BuiltIn                         builtIn,
                            char                            prefix,
                            const D3D9ConstantBufferLayout& layout,
                            Type&                           cbvType) {
      const Op& decl = findInput(builtIn);

      if (!decl) {
        return;
      }

      const ir::BasicType MemberType = decl.getType().getBaseType(0U);

      for (const D3D9ConstantRange& range : layout.getRanges()) {
        for (uint32t i = 0U; i < range.count; i++) {
          const uint32t Member   = cbvType.getStructMemberCount();
          const uint32t Register = uint32t{range.srcIndex} + i;
          cbvType.addStructMember(MemberType);

          dakt::string name = str::format(prefix, Register);

          if (const Op& debugName = findMemberName(decl, Register); debugName) {
            name += '_';
            name += debugName.getLiteralString(2U);
          }

          addMemberName(m_static_cbv, Member, name);
        }
      }
    }

    /// @returns The instruction that names a member of a declaration, or an unknown instruction
    [[nodiscard]] auto findMemberName(const Op& decl, uint32t member) const -> const Op& {
      for (const Op& use : m_builder->getUses(decl.getDef())) {
        if (use.getOpCode()
            == OpCode::kDebugMemberName
            && use.getOperand(1U).as<uint32t>()
            == member) {
          return use;
        }
      }

      return m_builder->getOp(SsaDef());
    }

    /// @brief Gives the static constant buffer the name of its only member
    ///
    /// Such a buffer is not a structure, and names of members do not apply properly.
    void renameSingleConstant() {
      dakt::string           name;
      SmallVector<SsaDef, 4> uses;
      m_builder->getUses(m_static_cbv, uses);

      for (const SsaDef Use : uses) {
        const Op& useOp = m_builder->getOp(Use);

        if (useOp.getOpCode() == OpCode::kDebugMemberName) {
          name = useOp.getLiteralString(2U);
        }

        // Nothing but names refers to the buffer yet
        m_builder->remove(Use);
      }

      addName(m_static_cbv, name);
    }

    /// @brief Declares the buffer with an array of all float constants, if any is indexed
    void declareDynamicConstants() {
      const D3D9ConstantBufferLayout& layout = m_constants->getLayout(D3D9ConstantType::kFloat);

      if (!layout.isDynamicallyIndexed()) {
        return;
      }

      // The buffer and the number of its constants only exist for vertex shaders
      if (!isVertexShader()) {
        throw SwvkError("D3D9: Pixel shader indexes float constants");
      }

      // Over-declare by one element so that we can index past the last actual constant in order to
      // read zero
      const uint32t Count = layout.computeConstantCount(~0U) + 1U;

      Type          type(ScalarType::kF32, 4U);
      type.addArrayDimension(Count);

      m_dynamic_cbv = declareCbv(type, D3D9ConstantBufferIndex::kVsDynamicConstants);
      addName(m_dynamic_cbv, "cF");
    }

    // Constants

    void lowerInput(const Op& decl) {
      const BuiltIn Kind = getBuiltIn(decl);

      switch (Kind) {
        case BuiltIn::kLegacyConstFloat:
        case BuiltIn::kLegacyConstInt    : lowerConstants(decl, Kind); break;

        case BuiltIn::kLegacyConstBool   : lowerBoolConstants(decl); break;

        case BuiltIn::kLegacyAlphaTest   :
        case BuiltIn::kLegacyFog         :
        case BuiltIn::kLegacyClipPlanes  :
        case BuiltIn::kLegacyPointArgs   :
        case BuiltIn::kLegacySamplerState:
        case BuiltIn::kLegacyTextureStage: lowerRenderState(decl, Kind); break;

        default                          : break;
      }
    }

    auto loadCbvDescriptor(SsaDef ref, SsaDef cbv) -> SsaDef {
      return m_builder->addBefore(
        ref, Op::makeDescriptorLoad(Type(ScalarType::kCbv), cbv, m_builder->makeConstant(0U)));
    }

    void lowerConstants(const Op& decl, BuiltIn builtIn) {
      const bool                      bFloat = builtIn == BuiltIn::kLegacyConstFloat;
      const D3D9ConstantBufferLayout& layout =
        m_constants->getLayout(bFloat ? D3D9ConstantType::kFloat : D3D9ConstantType::kInt);

      SmallVector<SsaDef, kEmbeddedUses> uses;
      m_builder->getUses(decl.getDef(), uses);

      for (const SsaDef Use : uses) {
        if (!isLoad(m_builder->getOp(Use))) {
          continue;
        }

        if (layout.isDynamicallyIndexed()) {
          lowerDynamicConstant(Use);
        } else {
          lowerStaticConstant(Use, layout, bFloat ? 0U : m_first_int);
        }
      }
    }

    /// @brief Forwards a load to the buffer with all float constants
    void lowerDynamicConstant(SsaDef load) {
      const Op&    loadOp     = m_builder->getOp(load);
      const Op&    addressOp  = m_builder->getOpForOperand(loadOp, 1U);
      const SsaDef Descriptor = loadCbvDescriptor(load, m_dynamic_cbv);

      SsaDef       address    = addressOp.getDef();

      // The frontend promises to bind at least all statically indexed constants. Only clamp dynamic
      // indices.
      if (!addressOp.isConstant()) {
        const Type   Uint(ScalarType::kU32);
        const SsaDef Cursor = m_builder->setCursor(m_builder->getPrev(load));

        SsaDef       count  = m_builder->add(Op::makePushDataLoad(
          Type(ScalarType::kU16), m_vs_push_data, m_builder->makeConstant(kFloatCount)));
        count               = m_builder->add(Op::makeConvertItoI(Uint, count));

        SsaDef index        = ir::extractFromVector(*m_builder, address, 0U);
        index               = m_builder->add(Op::makeUMin(Uint, index, count));
        address             = ir::insertIntoVector(*m_builder, address, 0U, index);

        m_builder->setCursor(Cursor);
      }

      m_builder->rewriteOp(
        load,
        dakt::move(
          Op::makeBufferLoad(loadOp.getType(), Descriptor, address, loadOp.getType().byteSize())
            .setFlags(ir::OpFlag::kInBounds)));
    }

    /// @brief Loads a constant from its member of the static constant buffer
    /// @param firstMember Member with the first constant of the layout
    void
    lowerStaticConstant(SsaDef load, const D3D9ConstantBufferLayout& layout, uint32t firstMember) {
      const Op& loadOp    = m_builder->getOp(load);
      const Op& addressOp = m_builder->getOpForOperand(loadOp, 1U);
      assert(addressOp.isConstant());

      const auto Register = addressOp.getOperand(0U).as<uint32t>();
      const auto Constant = layout.findConstant(Register);

      if (!Constant || !m_static_cbv) {
        throw SwvkError(str::format("D3D9: Constant ", Register, " is not in the constant layout"));
      }

      const SsaDef  Descriptor = loadCbvDescriptor(load, m_static_cbv);
      const Type&   cbvType    = m_builder->getOp(m_static_cbv).getType();
      const uint32t Member     = *Constant + firstMember;

      ir::BasicType memberType = cbvType.getBaseType(cbvType.isStructType() ? Member : 0U);

      // The address may select a component
      if (addressOp.getOperandCount() > 1U) {
        memberType = ir::BasicType(memberType.getBaseType());
      }

      Op address(addressOp);
      address.setOperand(0U, Member);

      const SsaDef Address = m_builder->add(dakt::move(address));
      const SsaDef Value   = m_builder->addBefore(
        load,
        dakt::move(
          Op::makeBufferLoad(Type(memberType), Descriptor, Address, loadOp.getType().byteSize())
            .setFlags(ir::OpFlag::kInBounds)));

      m_builder->rewriteOp(load, Op::makeConsumeAs(loadOp.getType(), Value));
    }

    /// @brief Loads boolean constants from the 16 bits of specialization data they are stored in
    void lowerBoolConstants(const Op& decl) {
      const SsaDef Function =
        getSpecFunction(isVertexShader() ? kBoolConstantsVs : kBoolConstantsPs, true);

      SmallVector<SsaDef, kEmbeddedUses> uses;
      m_builder->getUses(decl.getDef(), uses);

      for (const SsaDef Use : uses) {
        const Op& useOp = m_builder->getOp(Use);

        if (!isLoad(useOp)) {
          continue;
        }

        const Op& addressOp = m_builder->getOpForOperand(useOp, 1U);
        assert(addressOp.getType().isScalarType());

        const SsaDef Index =
          m_builder->addBefore(Use, Op::makeConsumeAs(Type(ScalarType::kU32), addressOp.getDef()));

        m_builder->rewriteOp(
          Use, dakt::move(Op::makeFunctionCall(useOp.getType(), Function).addOperand(Index)));
      }
    }

    // Specialization constants

    auto getSpecConstant(uint32t specId) -> SsaDef {
      SsaDef& constant = m_spec_constants.at(specId);

      if (!constant) {
        constant = m_builder->add(
          Op::makeDclSpecConstant(Type(ScalarType::kU32), m_entry_point, specId, 0U));
        addName(constant, kSpecConstantNames.at(specId));
      }

      return constant;
    }

    /// @returns The function that reads a value, or the value at an index
    auto getSpecFunction(const SpecField& field, bool isIndexed) -> SsaDef {
      // Names do not count
      for (const SpecFunction& entry : m_spec_functions) {
        if (entry.field.offset
            == field.offset
            && entry.field.bitIndex
            == field.bitIndex
            && entry.field.bitCount
            == field.bitCount
            && entry.field.type
            == field.type
            && entry.isIndexed
            == isIndexed) {
          return entry.function;
        }
      }

      const SsaDef Function = buildSpecFunction(field, isIndexed);
      m_spec_functions.push_back({.field = field, .isIndexed = isIndexed, .function = Function});
      return Function;
    }

    auto buildSpecFunction(const SpecField& field, bool isIndexed) -> SsaDef {
      const Type   Uint(ScalarType::kU32);
      const Type   ResultType(field.type);

      const SsaDef CodeStart  = m_builder->getCode().begin()->getDef();

      Op           functionOp = Op::makeFunction(ResultType);
      SsaDef       parameter;

      if (isIndexed) {
        parameter = m_builder->add(Op::makeDclParam(Uint));
        addName(parameter, "index");
        functionOp.addParam(parameter);
      }

      const SsaDef Function = m_builder->addBefore(CodeStart, dakt::move(functionOp));
      addName(Function, field.name);

      const SsaDef Cursor    = m_builder->setCursor(Function);

      const auto   DwordSize = uint32t{sizeof(uint32t)};
      const auto   Offset    = static_cast<uint32t>(field.offset);

      SsaDef       result    = getSpecConstant(Offset / DwordSize);
      SsaDef       bitIndex =
        m_builder->makeConstant(field.bitIndex + (bit::kBitsPerByte * (Offset % DwordSize)));
      const SsaDef BitCount = m_builder->makeConstant(field.bitCount);

      if (isIndexed) {
        SsaDef index = m_builder->add(Op::makeParamLoad(Uint, Function, parameter));
        index        = m_builder->add(Op::makeIMul(Uint, index, BitCount));
        bitIndex     = m_builder->add(Op::makeIAdd(Uint, bitIndex, index));
      }

      result = m_builder->add(Op::makeUBitExtract(Uint, result, bitIndex, BitCount));

      if (field.type == ScalarType::kBool) {
        result = m_builder->add(Op::makeINe(ResultType, result, m_builder->makeConstant(0U)));
      } else {
        result = m_builder->add(Op::makeConsumeAs(ResultType, result));
      }

      m_builder->add(Op::makeReturn(ResultType, result));
      m_builder->add(Op::makeFunctionEnd());
      m_builder->setCursor(Cursor);
      return Function;
    }

    /// @brief Reads a value of the specialization data
    /// @param index Index of the value, or null if there is only one
    auto loadSpecField(SsaDef ref, const SpecField& field, SsaDef index = SsaDef()) -> SsaDef {
      Op call =
        Op::makeFunctionCall(Type(field.type), getSpecFunction(field, static_cast<bool>(index)));

      if (index) {
        call.addOperand(index);
      }

      return m_builder->addBefore(ref, dakt::move(call));
    }

    // Render states. Each function creates the whole structure, and dead code elimination removes
    // what is not used. The members are created in the order in which the structure has them.

    void lowerRenderState(const Op& decl, BuiltIn builtIn) {
      const bool                         bArray = decl.getType().isArrayType();

      SmallVector<SsaDef, kEmbeddedUses> uses;
      m_builder->getUses(decl.getDef(), uses);

      for (const SsaDef Use : uses) {
        const Op& useOp = m_builder->getOp(Use);

        if (!isLoad(useOp)) {
          // A name
          m_builder->remove(Use);
          continue;
        }

        SsaDef index;
        SsaDef member = m_builder->getOpForOperand(useOp, 1U).getDef();

        if (bArray) {
          dakt::tie(index, member) = splitAddress(Use, member);
        }

        SsaDef result = loadRenderState(Use, builtIn, index);

        if (member) {
          result =
            m_builder->addBefore(Use, Op::makeCompositeExtract(useOp.getType(), result, member));
        }

        m_builder->rewriteDef(Use, result);
      }
    }

    /// @returns The first component of an address, which is the index into an array, and the rest
    /// of
    ///          the address, which is null if there is none
    auto splitAddress(SsaDef ref, SsaDef address) -> dakt::pair<SsaDef, SsaDef> {
      const ir::BasicType AddressType = m_builder->getOp(address).getType().getBaseType(0U);

      if (AddressType.isScalar()) {
        return {address, SsaDef()};
      }

      const Type ScalarAddress(AddressType.getBaseType());
      const auto Extract = [this, ref, address, &ScalarAddress](uint32t component) -> SsaDef {
        return m_builder->addBefore(
          ref,
          Op::makeCompositeExtract(ScalarAddress, address, m_builder->makeConstant(component)));
      };

      const SsaDef  Index = Extract(0U);
      const uint32t Count = AddressType.getVectorSize() - 1U;

      if (Count == 1U) {
        return {Index, Extract(1U)};
      }

      Op rest(OpCode::kCompositeConstruct, Type(AddressType.getBaseType(), Count));

      for (uint32t i = 0U; i < Count; i++) {
        rest.addOperand(Extract(i + 1U));
      }

      return {Index, m_builder->addBefore(ref, dakt::move(rest))};
    }

    auto loadRenderState(SsaDef ref, BuiltIn builtIn, SsaDef index) -> SsaDef {
      switch (builtIn) {
        case BuiltIn::kLegacyAlphaTest   : return loadAlphaTest(ref);
        case BuiltIn::kLegacyFog         : return loadFog(ref);
        case BuiltIn::kLegacyClipPlanes  : return loadClipPlanes(ref);
        case BuiltIn::kLegacyPointArgs   : return loadPointArgs(ref);
        case BuiltIn::kLegacySamplerState: return loadSamplerState(ref, index);
        default                          : return loadTextureStage(ref, index);
      }
    }

    auto loadPushData(SsaDef ref, SsaDef block, uint32t member, const Type& type) -> SsaDef {
      return m_builder->addBefore(
        ref, Op::makePushDataLoad(type, block, m_builder->makeConstant(member)));
    }

    auto loadAlphaTest(SsaDef ref) -> SsaDef {
      Op result(OpCode::kCompositeConstruct, ir::makeLegacyAlphaTestType());
      result.addOperand(loadSpecField(ref, kAlphaCompareOp));
      result.addOperand(loadSpecField(ref, kAlphaPrecision));

      const SsaDef Reference =
        loadPushData(ref, m_shared_push_data, kAlphaRef, Type(ScalarType::kU8));
      result.addOperand(
        m_builder->addBefore(ref, Op::makeConvertItoI(Type(ScalarType::kU32), Reference)));

      return m_builder->addBefore(ref, dakt::move(result));
    }

    /// @brief Loads the fog parameters. Only pixel shaders before 3.0 apply fog.
    auto loadFog(SsaDef ref) -> SsaDef {
      const Type Float(ScalarType::kF32);

      Op         result(OpCode::kCompositeConstruct, ir::makeLegacyFogType());
      result.addOperand(loadSpecField(ref, kFogEnable));
      result.addOperand(loadSpecField(ref, kFogUseZ));
      result.addOperand(loadSpecField(ref, kFogMode));
      result.addOperand(loadFogColor(ref));
      result.addOperand(loadPushData(ref, m_shared_push_data, kFogScale, Float));
      result.addOperand(loadPushData(ref, m_shared_push_data, kFogEnd, Float));
      result.addOperand(loadPushData(ref, m_shared_push_data, kFogDensity, Float));

      return m_builder->addBefore(ref, dakt::move(result));
    }

    /// @brief Loads the fog color. We store the raw @c D3DCOLOR in BGR order.
    auto loadFogColor(SsaDef ref) -> SsaDef {
      constexpr uint32t kComponents = 3U;

      const Type        Byte(ScalarType::kU8);
      const Type        Float(ScalarType::kF32);

      const SsaDef      Color =
        loadPushData(ref, m_shared_push_data, kFogColor, Type(ScalarType::kU8, kComponents));

      Op result(OpCode::kCompositeConstruct, Type(ScalarType::kF32, kComponents));

      for (uint32t i = 0U; i < kComponents; i++) {
        SsaDef scalar = m_builder->addBefore(
          ref,
          Op::makeCompositeExtract(Byte, Color, m_builder->makeConstant(kComponents - 1U - i)));
        scalar = m_builder->addBefore(ref, Op::makeConvertItoF(Float, scalar));
        scalar = m_builder->addBefore(
          ref, Op::makeFDiv(Float, scalar, m_builder->makeConstant(kColorScale)));
        result.addOperand(scalar);
      }

      return m_builder->addBefore(ref, dakt::move(result));
    }

    auto loadClipPlanes(SsaDef ref) -> SsaDef {
      const Type PlaneType(ScalarType::kF32, 4U);

      if (!m_clip_plane_cbv) {
        Type type(PlaneType);
        type.addArrayDimension(caps::kMaxClipPlanes);

        m_clip_plane_cbv = declareCbv(type, D3D9ConstantBufferIndex::kVsClipPlanes);
        addName(m_clip_plane_cbv, "clipPlanes");
      }

      Op result(OpCode::kCompositeConstruct, ir::makeLegacyClipPlaneType());
      result.addOperand(loadSpecField(ref, kClipPlaneCount));

      for (uint32t i = 0U; i < caps::kMaxClipPlanes; i++) {
        const SsaDef Descriptor = loadCbvDescriptor(ref, m_clip_plane_cbv);
        const SsaDef Index      = m_builder->makeConstant(i);

        result.addOperand(m_builder->addBefore(
          ref,
          dakt::move(Op::makeBufferLoad(PlaneType, Descriptor, Index, kConstantSize)
                       .setFlags(ir::OpFlag::kInBounds))));
      }

      return m_builder->addBefore(ref, dakt::move(result));
    }

    auto loadPointArgs(SsaDef ref) -> SsaDef {
      Op result(OpCode::kCompositeConstruct, ir::makeLegacyPointArgsType());
      result.addOperand(loadSpecField(ref, kPointSprite));

      for (const uint32t Member : {kPointSize, kPointSizeMin, kPointSizeMax}) {
        result.addOperand(loadPointSize(ref, Member));
      }

      return m_builder->addBefore(ref, dakt::move(result));
    }

    /// @brief Loads a point size and converts it from fixed-point
    auto loadPointSize(SsaDef ref, uint32t member) -> SsaDef {
      const Type   Float(ScalarType::kF32);

      const SsaDef Raw   = loadPushData(ref, m_vs_push_data, member, Type(ScalarType::kU16));
      const SsaDef Value = m_builder->addBefore(ref, Op::makeConvertItoF(Float, Raw));
      return m_builder->addBefore(
        ref, Op::makeFDiv(Float, Value, m_builder->makeConstant(kPointSizeUnit)));
    }

    auto loadSamplerState(SsaDef ref, SsaDef index) -> SsaDef {
      assert(index);

      const bool   bVertex = isVertexShader();
      const Type   Bool(ScalarType::kBool);

      const SsaDef Mode = loadSpecField(ref, bVertex ? kSamplerModeVs : kSamplerModePs, index);
      const SsaDef Kind = loadSpecField(ref, bVertex ? kSamplerTypeVs : kSamplerTypePs, index);

      const auto   ModeConstant = [this](D3D9SamplerMode mode) -> SsaDef {
        return m_builder->makeConstant(uint32t{dakt::to_underlying(mode)});
      };

      Op result(OpCode::kCompositeConstruct, ir::makeLegacySamplerStateType(0U));

      // Type of the texture
      result.addOperand(Kind);

      // Whether to compare depth
      result.addOperand(
        m_builder->addBefore(ref, Op::makeUGe(Bool, Mode, ModeConstant(D3D9SamplerMode::kDref))));

      // Whether to project coordinates. Not a thing in vertex shaders.
      result.addOperand(bVertex ? m_builder->makeConstant(false) : loadProjection(ref, index));

      // Whether there is no texture
      result.addOperand(
        m_builder->addBefore(ref, Op::makeIEq(Bool, Kind, m_builder->makeConstant(kNullTexture))));

      // Whether to gather. Not a thing in vertex shaders.
      result.addOperand(
        bVertex ? m_builder->makeConstant(false)
                : m_builder->addBefore(
                    ref, Op::makeIEq(Bool, Mode, ModeConstant(D3D9SamplerMode::kFetch4))));

      // Whether to clamp the depth reference
      result.addOperand(m_builder->addBefore(
        ref, Op::makeIEq(Bool, Mode, ModeConstant(D3D9SamplerMode::kDrefClamp))));

      result.addOperand(loadDrefScale(ref));

      return m_builder->addBefore(ref, dakt::move(result));
    }

    /// @brief Loads whether a pixel shader sampler projects its coordinates
    auto loadProjection(SsaDef ref, SsaDef index) -> SsaDef {
      const Type Bool(ScalarType::kBool);

      // The mask only has bits for the samplers of the fixed-function pipeline
      const SsaDef Projection = loadSpecField(ref, kSamplerProjection, index);
      const SsaDef InRange    = m_builder->addBefore(
        ref, Op::makeULt(Bool, index, m_builder->makeConstant(caps::kTextureStageCount)));
      return m_builder->addBefore(ref, Op::makeBAnd(Bool, InRange, Projection));
    }

    /// @brief Loads the number of bits of the depth reference, and computes the reciprocal of the
    ///        largest number with that many bits
    ///
    /// Only Direct3D 8 sets it. The scale is 1 otherwise.
    auto loadDrefScale(SsaDef ref) -> SsaDef {
      const Type Uint(ScalarType::kU32);
      const Type Float(ScalarType::kF32);

      SsaDef     bits = loadSpecField(ref, kDrefScale);
      bits = m_builder->addBefore(ref, Op::makeUMax(Uint, bits, m_builder->makeConstant(1U)));

      // Upstream creates these in the argument list, from the last to the first
      const SsaDef Zero    = m_builder->makeConstant(0U);
      const SsaDef AllBits = m_builder->makeConstant(~0U);

      SsaDef scale = m_builder->addBefore(ref, Op::makeIBitInsert(Uint, Zero, AllBits, Zero, bits));
      scale        = m_builder->addBefore(ref, Op::makeConvertItoF(Float, scale));
      return m_builder->addBefore(ref, Op::makeFRcp(Float, scale));
    }

    auto loadTextureStage(SsaDef ref, SsaDef index) -> SsaDef {
      assert(index);

      Type type;
      type
        .addStructMember(ScalarType::kU32)     // Constant color
        .addStructMember(ScalarType::kU32)     // Padding
        .addStructMember(ScalarType::kF32, 2U) // Matrix row 0
        .addStructMember(ScalarType::kF32, 2U) // Matrix row 1
        .addStructMember(ScalarType::kF32)     // Luminance scale
        .addStructMember(ScalarType::kF32)     // Luminance offset
        .addArrayDimension(caps::kTextureStageCount);

      if (!m_texture_stage_cbv) {
        m_texture_stage_cbv = declareCbv(type, D3D9ConstantBufferIndex::kPsShared);
        addName(m_texture_stage_cbv, "textureStages");

        uint32t member = 0U;

        for (const dakt::string_view Name :
             {"constant", "reserved", "bumpMat0", "bumpMat1", "bumpLScale", "bumpLOffset"}) {
          addMemberName(m_texture_stage_cbv, member, Name);
          member++;
        }
      }

      Op result(OpCode::kCompositeConstruct, ir::makeLegacyTextureStageType(0U));

      // The structure of the translator starts with the matrix
      for (uint32t member = 2U; member < type.getStructMemberCount(); member++) {
        const ir::BasicType MemberType = type.getBaseType(member);
        const SsaDef        Descriptor = loadCbvDescriptor(ref, m_texture_stage_cbv);
        const SsaDef        Address    = m_builder->addBefore(
          ref,
          Op::makeCompositeConstruct(
            Type(ScalarType::kU32, 2U), index, m_builder->makeConstant(member)));

        // Members in this struct are naturally aligned
        result.addOperand(m_builder->addBefore(
          ref,
          dakt::move(
            Op::makeBufferLoad(Type(MemberType), Descriptor, Address, MemberType.byteSize())
              .setFlags(ir::OpFlag::kInBounds))));
      }

      return m_builder->addBefore(ref, dakt::move(result));
    }
};

} // namespace

void lowerLegacyInputs(dxbc_spv::ir::Builder& builder, const D3D9ShaderAnalysis& analysis) {
  assert(analysis);
  LegacyInputLowering(builder, analysis).run();
}

DAKTLIB_END_NAMESPACE_SWVK
