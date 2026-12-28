/// @file io_map.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Inputs and outputs of a Direct3D 9 shader
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cassert>
#include <optional>
#include <string>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/sm3/control_flow.hxx>
#include <dxbc-spirv/sm3/io_map.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/flags.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

using ir::BasicType;
using ir::BuiltIn;
using ir::LegacyPointArgsLayout;
using ir::Op;
using ir::ScalarType;
using ir::SsaDef;
using ir::Type;
using util::kMaxComponents;

namespace {

using Vector4                             = dakt::array<SsaDef, kMaxComponents>;

/// First shader model with declarations for all inputs and outputs
constexpr uint32t kGenericIoVersion       = 3U;

// Number of registers that relative addressing can reach in shader model 3
constexpr uint32t kVertexInputCount       = 16U;
constexpr uint32t kVertexOutputCount      = 12U;
constexpr uint32t kPixelInputCount        = 10U;

// Number of registers for each semantic before shader model 3
constexpr uint32t kTexCoordCount          = 8U;
constexpr uint32t kColorCount             = 2U;

/// Index past the last input register of a pixel shader. Stands for the fog factor, which the
/// shader cannot access.
constexpr uint32t kFogInputIndex          = kPixelInputCount;

/// Index past the last output register of a vertex shader. Stands for the normal, which only the
/// fixed-function pipeline has a use for.
constexpr uint32t   kNormalOutputIndex    = kVertexOutputCount;

constexpr uint32t   kFogOutputIndex       = dakt::to_underlying(RasterizerOutIndex::kFog);
constexpr uint32t   kPositionOutputIndex  = dakt::to_underlying(RasterizerOutIndex::kPosition);
constexpr uint32t   kPointSizeOutputIndex = dakt::to_underlying(RasterizerOutIndex::kPointSize);
constexpr uint32t   kPositionInputIndex   = dakt::to_underlying(MiscTypeIndex::kPosition);
constexpr uint32t   kFaceInputIndex       = dakt::to_underlying(MiscTypeIndex::kFace);

constexpr BasicType kFloat4(ScalarType::kF32, kMaxComponents);

constexpr Semantic  kPositionSemantic{.usage = SemanticUsage::kPosition, .index = 0U};
constexpr Semantic  kPointSizeSemantic{.usage = SemanticUsage::kPointSize, .index = 0U};
constexpr Semantic  kFogSemantic{.usage = SemanticUsage::kFog, .index = 0U};
constexpr Semantic  kColorSemantic{.usage = SemanticUsage::kColor, .index = 0U};

/// @returns Semantic of a register before shader model 3, or nothing if it has none
auto determineSemantic(RegisterType type, uint32t index) -> dakt::optional<Semantic> {
  switch (type) {
    case RegisterType::kInput:
      return index == kFogInputIndex ? kFogSemantic
                                     : Semantic{.usage = SemanticUsage::kColor, .index = index};

    case RegisterType::kColorOut:
    case RegisterType::kAttributeOut:
      return Semantic{.usage = SemanticUsage::kColor, .index = index};

    case RegisterType::kTexture:
    case RegisterType::kTexCoordOut:
    case RegisterType::kPixelTexCoord:
      return Semantic{.usage = SemanticUsage::kTexCoord, .index = index};

    case RegisterType::kDepthOut: return Semantic{.usage = SemanticUsage::kDepth, .index = index};

    case RegisterType::kRasterizerOut:
      switch (index) {
        case kFogOutputIndex      : return kFogSemantic;
        case kPointSizeOutputIndex: return kPointSizeSemantic;
        case kPositionOutputIndex : return kPositionSemantic;
        default                   : return dakt::nullopt;
      }

    case RegisterType::kMiscType:
      // There is no semantic for the front face
      return index == kPositionInputIndex ? dakt::optional(kPositionSemantic) : dakt::nullopt;

    default: return dakt::nullopt;
  }
}

/// @brief Reinterprets a scalar, unless it has the right type
auto convertScalar(ir::Builder& builder, ScalarType type, SsaDef scalar) -> SsaDef {
  const Type& scalarType = builder.getOp(scalar).getType();
  assert(scalarType.isScalarType());

  return scalarType == type ? scalar : builder.add(Op::makeConsumeAs(Type(type), scalar));
}

/// @brief Reads a component of a value that is about to be stored
auto extractStoredScalar(ir::Builder& builder, SsaDef value, uint32t component) -> SsaDef {
  const Type ValueType = builder.getOp(value).getType();

  if (ValueType.isVectorType()) {
    value = builder.add(Op::makeCompositeExtract(
      Type(ValueType.getBaseType(0U).getBaseType()), value, builder.makeConstant(component)));
  }

  return convertScalar(builder, ScalarType::kF32, value);
}

/// @returns Name of a semantic for debugging
auto getSemanticName(const Semantic& semantic) -> dakt::string {
  switch (semantic.usage) {
    case SemanticUsage::kColor:
      return semantic.index == 0U ? "color" : str::format("specular", semantic.index - 1U);

    case SemanticUsage::kPosition:
    case SemanticUsage::kNormal:
    case SemanticUsage::kTexCoord: return str::format(semantic.usage, semantic.index);

    default                      : return str::format(semantic.usage);
  }
}

} // namespace

auto IoMap::isInput(RegisterType type) const noexcept -> bool {
  return type
         == RegisterType::kInput
         || (type == RegisterType::kTexture && m_context->isPixelShader())
         || type
         == RegisterType::kMiscType
         || type
         == RegisterType::kPixelTexCoord;
}

void IoMap::initialize(ir::Builder& builder) {
  const bool    bPixel       = m_context->isPixelShader();
  const uint32t MajorVersion = m_context->info.getVersion().major;

  // Shaders and the fixed-function pipeline can be combined, so they have to agree on locations
  if (bPixel) {
    m_next_input_location = getFixedFunctionLocationCount();
  } else {
    m_next_output_location = getFixedFunctionLocationCount();
  }

  m_point_args = emitPointArgs(builder);

  if (MajorVersion >= kGenericIoVersion) {
    // Which registers the functions for relative addressing can access is known at the end. Only
    // vertex shaders can index outputs.
    m_load_function = builder.add(Op::makeFunction(Type(kFloat4)));

    if (!bPixel) {
      m_store_function = builder.add(Op::makeFunction(Type()));
    }
  } else if (MajorVersion < 2U || !bPixel) {
    dclImplicitIoVars(builder);
  }

  if (bPixel) {
    dclPointCoord(builder);
  } else {
    dclClipPlanes(builder);
  }
}

void IoMap::dclImplicitIoVars(ir::Builder& builder) {
  const bool         bPixel = m_context->isPixelShader();
  const RegisterType TexCoordType =
    bPixel ? RegisterType::kPixelTexCoord : RegisterType::kTexCoordOut;
  const RegisterType ColorType = bPixel ? RegisterType::kInput : RegisterType::kAttributeOut;

  if (!bPixel) {
    dclIoVar(builder,
             RegisterType::kOutput,
             kNormalOutputIndex,
             {.usage = SemanticUsage::kNormal, .index = 0U});
  }

  for (uint32t i = 0U; i < kTexCoordCount; i++) {
    dclIoVar(builder, TexCoordType, i, {.usage = SemanticUsage::kTexCoord, .index = i});
  }

  for (uint32t i = 0U; i < kColorCount; i++) {
    dclIoVar(builder, ColorType, i, {.usage = SemanticUsage::kColor, .index = i});
  }

  if (bPixel) {
    dclIoVar(builder, RegisterType::kInput, kFogInputIndex, kFogSemantic);
    dclIoVar(builder, RegisterType::kColorOut, 0U, kColorSemantic);
  } else {
    dclIoVar(builder, RegisterType::kRasterizerOut, kFogOutputIndex, kFogSemantic);
  }
}

void IoMap::finalize(ir::Builder& builder) {
  if (m_load_function) {
    const SsaDef Cursor   = builder.setCursor(m_load_function);
    const SsaDef Function = emitDynamicLoadFunction(builder);
    builder.rewriteDef(m_load_function, Function);
    m_load_function = Function;
    builder.setCursor(Cursor);
  }

  if (m_store_function) {
    const SsaDef Cursor   = builder.setCursor(m_store_function);
    const SsaDef Function = emitDynamicStoreFunction(builder);
    builder.rewriteDef(m_store_function, Function);
    m_store_function = Function;
    builder.setCursor(Cursor);
  }

  flushOutputs(builder);
}

auto IoMap::handleDclIoVar(ir::Builder& builder, const Instruction& op) -> bool {
  const Operand&     dst            = op.getDst();
  const RegisterType RegisterKind   = dst.getRegisterType();
  const uint32t      MajorVersion   = m_context->info.getVersion().major;

  // Before shader model 3, the register implies the semantic of everything that the two stages
  // exchange. Inputs of a vertex shader always have one.
  const bool               bVarying = isInput(RegisterKind) == m_context->isPixelShader();
  dakt::optional<Semantic> semantic = op.getDcl().getSemantic();

  if (bVarying && MajorVersion < kGenericIoVersion) {
    semantic = determineSemantic(RegisterKind, dst.getIndex());
  }

  if (!semantic) {
    return m_context->logOpError(op, "Declaration of a register without a semantic.");
  }

  emitIoVarDefault(
    builder,
    dclIoVar(
      builder, RegisterKind, dst.getIndex(), *semantic, MajorVersion >= 2U && dst.isCentroid()));
  return true;
}

auto IoMap::determineBuiltIn(RegisterType type, uint32t index, const Semantic& semantic) const
  -> dakt::optional<BuiltIn> {
  if (type == RegisterType::kMiscType) {
    switch (index) {
      case kFaceInputIndex    : return BuiltIn::kIsFrontFace;
      case kPositionInputIndex: return BuiltIn::kPosition;
      default                 : assert(false); return dakt::nullopt;
    }
  }

  if (isInput(type)) {
    return dakt::nullopt;
  }

  if (type == RegisterType::kDepthOut) {
    return BuiltIn::kDepth;
  }

  // Shader model 3 declares generic outputs with these semantics. The registers that older vertex
  // shaders have for the purpose get the same ones.
  if (semantic == kPositionSemantic) {
    return BuiltIn::kPosition;
  }

  if (semantic == kPointSizeSemantic) {
    return BuiltIn::kPointSize;
  }

  return dakt::nullopt;
}

auto IoMap::determineType(RegisterType type, uint32t index, dakt::optional<BuiltIn> builtIn) const
  -> BasicType {
  if (builtIn == BuiltIn::kIsFrontFace) {
    return BasicType(ScalarType::kBool);
  }

  const bool bFogOutput = type == RegisterType::kRasterizerOut && index == kFogOutputIndex;
  const bool bFogInput =
    m_context->isPixelShader() && type == RegisterType::kInput && index == kFogInputIndex;

  if (bFogOutput || bFogInput || builtIn == BuiltIn::kDepth || builtIn == BuiltIn::kPointSize) {
    return BasicType(ScalarType::kF32);
  }

  return kFloat4;
}

auto IoMap::assignLocation(RegisterType type, uint32t index, const Semantic& semantic) -> uint32t {
  const bool bInput = isInput(type);
  const bool bPixel = m_context->isPixelShader();

  // The location of a color output selects the render target
  if (bPixel && !bInput) {
    return index;
  }

  if (bPixel == bInput) {
    if (const auto Location = findFixedFunctionLocation(semantic); Location) {
      return *Location;
    }
  }

  return bInput ? m_next_input_location++ : m_next_output_location++;
}

auto IoMap::makeDeclaration(RegisterType    type,
                            uint32t         index,
                            const Semantic& semantic,
                            BasicType       varType,
                            bool            centroid) -> Op {
  const uint32t Location = assignLocation(type, index, semantic);

  if (!isInput(type)) {
    return Op::makeDclOutput(Type(varType), m_context->entryPoint, Location, 0U);
  }

  Op declaration = Op::makeDclInput(Type(varType), m_context->entryPoint, Location, 0U);

  if (m_context->isPixelShader()) {
    declaration.addOperand(centroid || semantic.usage == SemanticUsage::kColor
                             ? ir::InterpolationModes(ir::InterpolationMode::kCentroid)
                             : ir::InterpolationModes());
  }

  return declaration;
}

auto IoMap::makeBuiltInDeclaration(RegisterType    type,
                                   const Semantic& semantic,
                                   BasicType       varType,
                                   BuiltIn         builtIn) const -> Op {
  if (isInput(type)) {
    Op declaration = Op::makeDclInputBuiltIn(Type(varType), m_context->entryPoint, builtIn);

    if (m_context->isPixelShader()) {
      declaration.addOperand(ir::InterpolationModes());
    }

    return declaration;
  }

  Op declaration = Op::makeDclOutputBuiltIn(Type(varType), m_context->entryPoint, builtIn);

  if (!m_context->isPixelShader() && semantic.usage == SemanticUsage::kPosition) {
    declaration.setFlags(ir::OpFlag::kInvariant);
  }

  return declaration;
}

auto IoMap::isDeclared(RegisterType type, uint32t index, const Semantic& semantic) const -> bool {
  // Other registers can share a semantic
  const bool bGeneric = type == RegisterType::kInput || type == RegisterType::kOutput;

  return dakt::ranges::any_of(m_variables, [&, this](const IoVar& ioVar) -> bool {
    return isInput(type)
           == isInput(ioVar.registerType)
           && ((bGeneric && ioVar.semantic == semantic)
               || (ioVar.registerType == type && ioVar.registerIndex == index));
  });
}

auto IoMap::dclIoVar(ir::Builder&    builder,
                     RegisterType    type,
                     uint32t         index,
                     const Semantic& semantic,
                     bool            centroid) -> const IoVar& {
  assert(!isDeclared(type, index, semantic));

  const auto      BuiltInType = determineBuiltIn(type, index, semantic);
  const BasicType VarType     = determineType(type, index, BuiltInType);

  Op declaration = BuiltInType ? makeBuiltInDeclaration(type, semantic, VarType, *BuiltInType)
                               : makeDeclaration(type, index, semantic, VarType, centroid);
  const SsaDef Def =
    builder.addBefore(builder.getCode().begin()->getDef(), dakt::move(declaration));
  const SsaDef Cursor = builder.setCursor(Def);

  if (!BuiltInType) {
    builder.add(Op::makeSemantic(Def, semantic.index, str::format(semantic.usage)));
  }

  IoVar ioVar{
   .semantic      = semantic,
   .registerType  = type,
   .registerIndex = index,
   .type          = VarType,
   .def           = Def,
  };

  if (!isInput(type)) {
    // The shader can write all components of the point size, although only one is used
    const uint32t Count =
      BuiltInType == BuiltIn::kPointSize ? kMaxComponents : VarType.getVectorSize();

    for (uint32t i = 0U; i < Count; i++) {
      ioVar.temps[i] = builder.add(Op::makeDclTmp(Type(ScalarType::kF32), m_context->entryPoint));
    }
  }

  emitDebugNames(builder, ioVar);
  builder.setCursor(Cursor);

  m_variables.push_back(ioVar);
  return m_variables.back();
}

void IoMap::dclPointCoord(ir::Builder& builder) {
  m_point_coord = builder.add(Op::makeDclInputBuiltIn(Type(ScalarType::kF32, 2U),
                                                      m_context->entryPoint,
                                                      BuiltIn::kPointCoord,
                                                      ir::InterpolationModes()));
}

void IoMap::dclClipPlanes(ir::Builder& builder) {
  Op declaration =
    Op::makeDclOutputBuiltIn(Type(ScalarType::kF32).addArrayDimension(kMaxClipPlanes),
                             m_context->entryPoint,
                             BuiltIn::kClipDistance);
  declaration.setFlags(ir::OpFlag::kInvariant);
  m_clip_distances = builder.add(dakt::move(declaration));
}

void IoMap::emitIoVarDefaults(ir::Builder& builder) const {
  for (const IoVar& ioVar : m_variables) {
    emitIoVarDefault(builder, ioVar);
  }
}

void IoMap::emitIoVarDefault(ir::Builder& builder, const IoVar& ioVar) const {
  if (isInput(ioVar.registerType)) {
    return;
  }

  if (ioVar.semantic.usage == SemanticUsage::kPointSize) {
    builder.add(Op::makeTmpStore(ioVar.temps[0U], emitDefaultPointSize(builder)));
    return;
  }

  // Everything is zero except the first color, the fog factor and the alpha of other colors. With
  // a pixel shader 3.0, the alpha of the second color should be zero as well.
  const bool    bFog   = ioVar.semantic == kFogSemantic;
  const bool    bOnes  = ioVar.semantic == kColorSemantic || bFog;
  const bool    bColor = ioVar.semantic.usage == SemanticUsage::kColor;
  const uint32t Count  = bFog ? 1U : ioVar.type.getVectorSize();

  for (uint32t i = 0U; i < Count; i++) {
    const bool bOne = bOnes || (bColor && i == 3U);
    builder.add(Op::makeTmpStore(ioVar.temps[i], builder.makeConstant(bOne ? 1.0F : 0.0F)));
  }
}

auto IoMap::findIoVar(RegisterType type, uint32t index) const -> const IoVar* {
  for (const IoVar& ioVar : m_variables) {
    if (ioVar.registerType == type && ioVar.registerIndex == index) {
      return &ioVar;
    }
  }

  return nullptr;
}

auto IoMap::findIoVar(const Semantic& semantic, bool input) const -> const IoVar* {
  for (const IoVar& ioVar : m_variables) {
    if (ioVar.semantic == semantic && isInput(ioVar.registerType) == input) {
      return &ioVar;
    }
  }

  return nullptr;
}

auto IoMap::findOrDeclare(ir::Builder& builder, RegisterType type, uint32t index) -> const IoVar* {
  if (const IoVar* pExisting = findIoVar(type, index); pExisting != nullptr) {
    return pExisting;
  }

  const auto ImpliedSemantic = determineSemantic(type, index);

  if (!ImpliedSemantic) {
    return nullptr;
  }

  const IoVar& ioVar = dclIoVar(builder, type, index, *ImpliedSemantic);
  emitIoVarDefault(builder, ioVar);
  return &ioVar;
}

auto IoMap::emitComponentLoad(ir::Builder& builder, const IoVar& ioVar, uint32t component) const
  -> SsaDef {
  const Type LoadType(ioVar.type.getBaseType());

  if (ioVar.registerType == RegisterType::kMiscType && ioVar.registerIndex == kFaceInputIndex) {
    const SsaDef IsFront = builder.add(Op::makeInputLoad(LoadType, ioVar.def, SsaDef()));
    const SsaDef Front   = builder.makeConstant(1.0F);
    const SsaDef Back    = builder.makeConstant(-1.0F);
    return builder.add(Op::makeSelect(Type(ScalarType::kF32), IsFront, Front, Back));
  }

  const SsaDef Address = ioVar.type.isScalar() ? SsaDef() : builder.makeConstant(component);
  const SsaDef Value   = builder.add(Op::makeInputLoad(LoadType, ioVar.def, Address));

  // Direct3D 9 has pixel centers at integers. With sample rate shading, rounding down might be
  // more appropriate.
  if (m_context->isPixelShader()
      && ioVar.registerType
      == RegisterType::kMiscType
      && ioVar.registerIndex
      == kPositionInputIndex
      && component
      < 2U) {
    constexpr float kPixelCenter = 0.5F;
    return builder.add(Op::makeFSub(LoadType, Value, builder.makeConstant(kPixelCenter)));
  }

  return emitPointSprite(builder, ioVar, Value, component);
}

auto IoMap::emitLoad(ir::Builder&       builder,
                     const Instruction& op,
                     const Operand&     operand,
                     util::Swizzle      swizzle,
                     util::WriteMask    mask,
                     ScalarType         type) -> SsaDef {
  const util::WriteMask ReadMask   = swizzle.getReadMask(mask);
  Vector4               components = {};

  if (operand.hasRelativeAddressing()) {
    assert(operand.getRegisterType() == RegisterType::kInput);
    assert(m_load_function);

    const SsaDef Index = m_registers->emitRelativeIndex(builder, operand);
    const SsaDef Value =
      builder.add(dakt::move(Op::makeFunctionCall(Type(kFloat4), m_load_function).addParam(Index)));

    for (const util::ComponentBit Bit : util::eachFlag(ReadMask)) {
      const uint32t Component = dakt::to_underlying(util::componentFromBit(Bit));
      const SsaDef  Scalar    = builder.add(
        Op::makeCompositeExtract(Type(ScalarType::kF32), Value, builder.makeConstant(Component)));
      components[Component] = convertScalar(builder, type, Scalar);
    }
  } else {
    const IoVar* pIoVar = findOrDeclare(builder, operand.getRegisterType(), operand.getIndex());

    if (pIoVar == nullptr) {
      m_context->logOp(op, "Failed to process I/O load.");
    }

    for (const util::ComponentBit Bit : util::eachFlag(ReadMask)) {
      const uint32t Component = dakt::to_underlying(util::componentFromBit(Bit));
      components[Component] =
        pIoVar != nullptr
          ? convertScalar(builder, type, emitComponentLoad(builder, *pIoVar, Component))
          : builder.add(Op::makeUndef(Type(type)));
    }
  }

  return ir::composite(builder, ir::makeVectorType(type, mask), components, swizzle, mask);
}

auto IoMap::emitTexCoordLoad(ir::Builder&    builder,
                             uint32t         index,
                             util::WriteMask mask,
                             ScalarType      type) -> SsaDef {
  // Every texture coordinate has a semantic
  const IoVar* pIoVar = findOrDeclare(builder, RegisterType::kPixelTexCoord, index);
  assert(pIoVar != nullptr);

  Vector4 components = {};

  for (const util::ComponentBit Bit : util::eachFlag(mask)) {
    const uint32t Component = dakt::to_underlying(util::componentFromBit(Bit));
    components[Component] =
      convertScalar(builder, type, emitComponentLoad(builder, *pIoVar, Component));
  }

  return ir::composite(
    builder, ir::makeVectorType(type, mask), components, util::Swizzle::identity(), mask);
}

auto IoMap::emitPointSprite(ir::Builder& builder,
                            const IoVar& ioVar,
                            SsaDef       scalar,
                            uint32t      component) const -> SsaDef {
  if (!m_context->isPixelShader()
      || (ioVar.registerType
          != RegisterType::kInput
          && ioVar.registerType
          != RegisterType::kPixelTexCoord)
      || ioVar.semantic.usage
      != SemanticUsage::kTexCoord) {
    return scalar;
  }

  // The point coordinate only has two components
  SsaDef pointCoord = component < 2U
                        ? builder.add(Op::makeInputLoad(
                            Type(ScalarType::kF32), m_point_coord, builder.makeConstant(component)))
                        : builder.makeConstant(0.0F);
  const SsaDef Enabled       = loadPointArg(builder, LegacyPointArgsLayout::kIsPointSprite);
  const Type   ComponentType = builder.getOp(scalar).getType();

  pointCoord                 = builder.add(Op::makeConsumeAs(ComponentType, pointCoord));
  return builder.add(Op::makeSelect(ComponentType, Enabled, pointCoord, scalar));
}

auto IoMap::emitStore(ir::Builder&       builder,
                      const Instruction& op,
                      const Operand&     operand,
                      util::WriteMask    writeMask,
                      SsaDef             predicate,
                      SsaDef             value) -> bool {
  if (operand.hasRelativeAddressing()) {
    emitDynamicStore(builder, operand, writeMask, predicate, value);
    return true;
  }

  const IoVar* pIoVar = findOrDeclare(builder, operand.getRegisterType(), operand.getIndex());

  if (pIoVar == nullptr) {
    return m_context->logOpError(op, "Failed to process I/O store.");
  }

  emitStaticStore(builder, *pIoVar, writeMask, predicate, value);
  return true;
}

auto IoMap::emitOutputClamp(ir::Builder& builder, const IoVar& ioVar, SsaDef scalar) const
  -> SsaDef {
  const Type Float(ScalarType::kF32);

  // Color registers of old vertex shaders. They cannot be indexed, so there is no need to handle
  // them in the function for relative addressing.
  if (!m_context->isPixelShader()
      && m_context->info.getVersion().major
      < kGenericIoVersion
      && ioVar.semantic.usage
      == SemanticUsage::kColor
      && ioVar.semantic.index
      < kColorCount) {
    // The order of the nested calls sets the order of the instructions, see the handoff
    return builder.add(
      Op::makeFClamp(Float, scalar, builder.makeConstant(0.0F), builder.makeConstant(1.0F)));
  }

  if (ioVar.semantic.usage == SemanticUsage::kPointSize) {
    const SsaDef Min = loadPointArg(builder, LegacyPointArgsLayout::kPointSizeMin);
    const SsaDef Max = loadPointArg(builder, LegacyPointArgsLayout::kPointSizeMax);
    return builder.add(Op::makeFClamp(Float, scalar, Min, Max));
  }

  return scalar;
}

void IoMap::emitStaticStore(ir::Builder&    builder,
                            const IoVar&    ioVar,
                            util::WriteMask writeMask,
                            SsaDef          predicate,
                            SsaDef          value) const {
  assert(!isInput(ioVar.registerType));

  const Type Float(ScalarType::kF32);
  uint32t    componentIndex = 0U;

  for (const util::ComponentBit Bit : util::eachFlag(writeMask)) {
    const SsaDef Target = ioVar.temps[dakt::to_underlying(util::componentFromBit(Bit))];
    SsaDef       scalar =
      emitOutputClamp(builder, ioVar, extractStoredScalar(builder, value, componentIndex));

    if (predicate) {
      // Keep the old value if the predicate is false
      const SsaDef Condition = ir::extractFromVector(builder, predicate, componentIndex);
      const SsaDef OldValue  = builder.add(Op::makeTmpLoad(Float, Target));
      scalar                 = builder.add(Op::makeSelect(Float, Condition, scalar, OldValue));
    }

    builder.add(Op::makeTmpStore(Target, scalar));
    componentIndex++;
  }
}

void IoMap::emitDynamicStore(ir::Builder&    builder,
                             const Operand&  operand,
                             util::WriteMask writeMask,
                             SsaDef          predicate,
                             SsaDef          value) const {
  assert(operand.getRegisterType() == RegisterType::kOutput);
  assert(m_store_function);

  const Type   Uint(ScalarType::kU32);
  const SsaDef Index          = m_registers->emitRelativeIndex(builder, operand);
  uint32t      componentIndex = 0U;

  for (const util::ComponentBit Bit : util::eachFlag(writeMask)) {
    const SsaDef Scalar = extractStoredScalar(builder, value, componentIndex);
    SsaDef       predicateIf;

    if (predicate) {
      const SsaDef Condition = ir::extractFromVector(builder, predicate, componentIndex);
      predicateIf            = builder.add(Op::makeScopedIf(SsaDef(), Condition));
    }

    const uint32t Component    = dakt::to_underlying(util::componentFromBit(Bit));
    const SsaDef  ComponentDef = builder.makeConstant(Component);
    const SsaDef  RegisterStart =
      builder.add(Op::makeIMul(Uint, Index, builder.makeConstant(kMaxComponents)));
    const SsaDef FlatIndex = builder.add(Op::makeIAdd(Uint, RegisterStart, ComponentDef));

    builder.add(dakt::move(
      Op::makeFunctionCall(Type(), m_store_function).addParam(FlatIndex).addParam(Scalar)));

    if (predicateIf) {
      endScopedIf(builder, predicateIf);
    }

    componentIndex++;
  }
}

void IoMap::emitDepthStore(ir::Builder& builder, SsaDef value) {
  const IoVar* pIoVar = findIoVar(RegisterType::kDepthOut, 0U);

  if (pIoVar == nullptr) {
    // There is no need for a default value, since it is about to be written
    pIoVar = &dclIoVar(
      builder, RegisterType::kDepthOut, 0U, {.usage = SemanticUsage::kDepth, .index = 0U});
  }

  builder.add(Op::makeTmpStore(pIoVar->temps[0U], value));
}

void IoMap::emitColorStore(ir::Builder& builder, SsaDef value) {
  assert(m_context->isPixelShader());

  const IoVar* pIoVar = findIoVar(RegisterType::kColorOut, 0U);

  if (pIoVar == nullptr) {
    pIoVar = &dclIoVar(builder, RegisterType::kColorOut, 0U, kColorSemantic);
  }

  for (uint32t i = 0U; i < kMaxComponents; i++) {
    builder.add(Op::makeTmpStore(pIoVar->temps[i], ir::extractFromVector(builder, value, i)));
  }
}

auto IoMap::getColorValue(ir::Builder& builder) const -> SsaDef {
  assert(m_context->isPixelShader());

  const IoVar* pIoVar = findIoVar(RegisterType::kColorOut, 0U);

  if (pIoVar == nullptr) {
    return {};
  }

  Vector4 components = {};

  for (uint32t i = 0U; i < components.size(); i++) {
    components[i] = builder.add(Op::makeTmpLoad(Type(ScalarType::kF32), pIoVar->temps[i]));
  }

  return ir::buildVector(builder, ScalarType::kF32, components);
}

auto IoMap::getFogValue(ir::Builder& builder) -> SsaDef {
  assert(m_context->isPixelShader());

  const IoVar* pIoVar = findIoVar(kFogSemantic, true);

  if (pIoVar == nullptr) {
    pIoVar = &dclIoVar(builder, RegisterType::kInput, kFogInputIndex, kFogSemantic);
  }

  return builder.add(Op::makeInputLoad(Type(pIoVar->type), pIoVar->def, SsaDef()));
}

auto IoMap::getPositionValue(ir::Builder& builder) -> SsaDef {
  if (m_context->isPixelShader()) {
    const IoVar* pIoVar = findIoVar(kPositionSemantic, true);

    if (pIoVar == nullptr) {
      pIoVar = &dclIoVar(builder, RegisterType::kMiscType, kPositionInputIndex, kPositionSemantic);
    }

    return builder.add(Op::makeInputLoad(Type(pIoVar->type), pIoVar->def, SsaDef()));
  }

  // This cannot be declared here, since a generic output that is free is not known
  const IoVar* pIoVar = findIoVar(kPositionSemantic, false);

  if (pIoVar == nullptr) {
    return {};
  }

  Vector4 components = {};

  for (uint32t i = 0U; i < components.size(); i++) {
    components[i] = builder.add(Op::makeTmpLoad(Type(ScalarType::kF32), pIoVar->temps[i]));
  }

  return ir::buildVector(builder, ScalarType::kF32, components);
}

void IoMap::emitClipPlaneStore(ir::Builder& builder, uint32t index, SsaDef value) const {
  assert(m_clip_distances && index < kMaxClipPlanes);
  builder.add(Op::makeOutputStore(m_clip_distances, builder.makeConstant(index), value));
}

auto IoMap::emitDynamicLoadFunction(ir::Builder& builder) const -> SsaDef {
  const Type   Uint(ScalarType::kU32);
  const Type   Float4(kFloat4);

  const SsaDef IndexParam = builder.add(Op::makeDclParam(Uint));
  m_context->addDebugName(builder, IndexParam, "reg");

  const SsaDef Function = builder.add(dakt::move(Op::makeFunction(Float4).addOperand(IndexParam)));
  m_context->addDebugName(builder, Function, "loadInputDynamic");

  const SsaDef Index  = builder.add(Op::makeParamLoad(Uint, Function, IndexParam));
  const SsaDef Switch = builder.add(Op::makeScopedSwitch(SsaDef(), Index));

  for (uint32t i = 0U; i < (m_context->isPixelShader() ? kPixelInputCount : kVertexInputCount);
       i++) {
    const IoVar* pIoVar = findIoVar(RegisterType::kInput, i);

    if (pIoVar == nullptr) {
      continue;
    }

    // All generic inputs of shader model 3 are vectors
    assert(pIoVar->type == kFloat4);

    builder.add(Op::makeScopedSwitchCase(Switch, i));
    const SsaDef Input = builder.add(Op::makeInputLoad(Float4, pIoVar->def, SsaDef()));
    builder.add(Op::makeReturn(Float4, Input));
    builder.add(Op::makeScopedSwitchBreak(Switch));
  }

  builder.add(Op::makeScopedSwitchDefault(Switch));
  builder.add(Op::makeReturn(Float4, builder.makeConstant(0.0F, 0.0F, 0.0F, 0.0F)));
  builder.add(Op::makeScopedSwitchBreak(Switch));
  endScopedSwitch(builder, Switch);

  builder.add(Op::makeFunctionEnd());
  return Function;
}

auto IoMap::emitDynamicStoreFunction(ir::Builder& builder) const -> SsaDef {
  const Type Uint(ScalarType::kU32);
  const Type Float(ScalarType::kF32);

  // Four times the register index, plus the component
  const SsaDef IndexParam = builder.add(Op::makeDclParam(Uint));
  m_context->addDebugName(builder, IndexParam, "reg");

  const SsaDef ValueParam = builder.add(Op::makeDclParam(Float));
  m_context->addDebugName(builder, ValueParam, "value");

  const SsaDef Function =
    builder.add(dakt::move(Op::makeFunction(Type()).addOperands(IndexParam, ValueParam)));
  m_context->addDebugName(builder, Function, "storeOutputDynamic");

  const SsaDef Index  = builder.add(Op::makeParamLoad(Uint, Function, IndexParam));
  const SsaDef Value  = builder.add(Op::makeParamLoad(Float, Function, ValueParam));
  const SsaDef Switch = builder.add(Op::makeScopedSwitch(SsaDef(), Index));

  for (uint32t i = 0U; i < kVertexOutputCount; i++) {
    const IoVar* pIoVar = findIoVar(RegisterType::kOutput, i);

    if (pIoVar == nullptr) {
      continue;
    }

    for (uint32t j = 0U; j < pIoVar->type.getVectorSize(); j++) {
      builder.add(Op::makeScopedSwitchCase(Switch, (i * kMaxComponents) + j));
      builder.add(Op::makeTmpStore(pIoVar->temps[j], Value));
      builder.add(Op::makeScopedSwitchBreak(Switch));
    }
  }

  builder.add(Op::makeScopedSwitchDefault(Switch));
  builder.add(Op::makeScopedSwitchBreak(Switch));
  endScopedSwitch(builder, Switch);

  builder.add(Op::makeFunctionEnd());
  return Function;
}

void IoMap::flushOutputs(ir::Builder& builder) const {
  bool needsPointSize = !m_context->isPixelShader();

  for (const IoVar& ioVar : m_variables) {
    if (isInput(ioVar.registerType)) {
      continue;
    }

    if (ioVar.semantic == kPointSizeSemantic) {
      needsPointSize = false;
    }

    for (uint32t i = 0U; i < ioVar.type.getVectorSize(); i++) {
      // As in DXVK, the load has the type of the whole output, although the variable is a scalar
      const SsaDef Value   = builder.add(Op::makeTmpLoad(Type(ioVar.type), ioVar.temps[i]));
      const SsaDef Address = ioVar.type.isVector() ? builder.makeConstant(i) : SsaDef();
      builder.add(Op::makeOutputStore(ioVar.def, Address, Value));
    }
  }

  if (needsPointSize) {
    const SsaDef PointSize = builder.add(
      Op::makeDclOutputBuiltIn(Type(ScalarType::kF32), m_context->entryPoint, BuiltIn::kPointSize));
    builder.add(Op::makeOutputStore(PointSize, SsaDef(), emitDefaultPointSize(builder)));
  }
}

auto IoMap::emitPointArgs(ir::Builder& builder) const -> SsaDef {
  const SsaDef Input = builder.add(Op::makeDclInputBuiltIn(
    ir::makeLegacyPointArgsType(), m_context->entryPoint, BuiltIn::kLegacyPointArgs));

  m_context->addStructDebugNames(
    builder, Input, "pointArgs", {"isPointSprite", "pointSize", "pointSizeMin", "pointSizeMax"});
  return Input;
}

auto IoMap::loadPointArg(ir::Builder& builder, LegacyPointArgsLayout member) const -> SsaDef {
  const uint32t Member = dakt::to_underlying(member);
  const Type    MemberType(builder.getOp(m_point_args).getType().getBaseType(Member));

  return builder.add(Op::makeInputLoad(MemberType, m_point_args, builder.makeConstant(Member)));
}

auto IoMap::emitDefaultPointSize(ir::Builder& builder) const -> SsaDef {
  const SsaDef Size = loadPointArg(builder, LegacyPointArgsLayout::kPointSize);
  const SsaDef Min  = loadPointArg(builder, LegacyPointArgsLayout::kPointSizeMin);
  const SsaDef Max  = loadPointArg(builder, LegacyPointArgsLayout::kPointSizeMax);
  return builder.add(Op::makeFClamp(Type(ScalarType::kF32), Size, Min, Max));
}

void IoMap::emitDebugNames(ir::Builder& builder, const IoVar& ioVar) const {
  if (!m_context->options.includeDebugNames) {
    return;
  }

  const dakt::string Suffix   = getSemanticName(ioVar.semantic);
  const auto         MakeName = [this, &ioVar, &Suffix](util::WriteMask mask) -> dakt::string {
    return str::format(
      m_context->makeRegisterDebugName(ioVar.registerType, ioVar.registerIndex, mask), '_', Suffix);
  };

  builder.add(Op::makeDebugName(ioVar.def, MakeName(util::ComponentBit::kAll)));

  if (isInput(ioVar.registerType)) {
    return;
  }

  // The components of the point size that are not used have no name
  for (uint32t i = 0U; i < ioVar.type.getVectorSize(); i++) {
    const auto Component = static_cast<util::Component>(i);
    builder.add(Op::makeDebugName(ioVar.temps[i],
                                  str::format(MakeName(util::componentBit(Component)), "_temp")));
  }
}

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK
