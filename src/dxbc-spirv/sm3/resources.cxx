/// @file resources.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Constants, textures and samplers of a Direct3D 9 shader
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cassert>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/sm3/control_flow.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/resources.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

using ir::BasicType;
using ir::BuiltIn;
using ir::LegacySamplerStateLayout;
using ir::Op;
using ir::ScalarType;
using ir::SsaDef;
using ir::Type;
using util::kMaxComponents;

namespace {

using Vector4 = dakt::array<SsaDef, kMaxComponents>;

/// @returns Number of texture coordinate components, not counting the reference value
constexpr auto getCoordCount(SamplerStateType type) -> uint32t {
  return type == SamplerStateType::kTexture2D ? 2U : 3U;
}

auto makeFloat4() -> Type {
  return Type(ScalarType::kF32, kMaxComponents);
}

/// @brief Reinterprets an argument of a sampling function as a float vector
auto emitFloatArg(ir::Builder& builder, SsaDef value) -> SsaDef {
  const uint32t Size = builder.getOp(value).getType().getBaseType(0U).getVectorSize();
  return builder.add(Op::makeConsumeAs(Type(ScalarType::kF32, Size), value));
}

} // namespace

auto ResourceMap::clampsConstants() const noexcept -> bool {
  return m_context->isPixelShader() && m_context->info.getVersion().major == 1U;
}

void ResourceMap::initialize(ir::Builder& builder) {
  const bool    bSwvp = m_context->options.isSwvp;
  const uint32t HardwareFloats =
    m_context->isPixelShader() ? kMaxFloatConstantsPs : kMaxFloatConstantsVs;
  const uint32t FloatCount       = bSwvp ? kMaxFloatConstantsSoftware : HardwareFloats;
  const uint32t OtherCount       = bSwvp ? kMaxOtherConstantsSoftware : kMaxOtherConstants;

  const auto    DeclareConstants = [this, &builder](ConstantType      constantType,
                                                    const Type&       type,
                                                    BuiltIn           builtIn,
                                                    dakt::string_view name) -> void {
    const SsaDef Input = builder.add(Op::makeDclInputBuiltIn(type, m_context->entryPoint, builtIn));
    builder.add(Op::makeDebugName(Input, name));
    m_constants[dakt::to_underlying(constantType)].inputDef = Input;
  };

  DeclareConstants(ConstantType::kFloat4,
                   makeFloat4().addArrayDimension(FloatCount),
                   BuiltIn::kLegacyConstFloat,
                   "cF");
  DeclareConstants(ConstantType::kInt4,
                   Type(ScalarType::kI32, kMaxComponents).addArrayDimension(OtherCount),
                   BuiltIn::kLegacyConstInt,
                   "cI");
  DeclareConstants(ConstantType::kBool,
                   Type(ScalarType::kBool).addArrayDimension(OtherCount),
                   BuiltIn::kLegacyConstBool,
                   "cB");

  m_sampler_state = emitSamplerState(builder);
}

auto ResourceMap::emitConstantLoad(ir::Builder&    builder,
                                   const Operand&  operand,
                                   util::WriteMask mask,
                                   ScalarType      scalarType) const -> SsaDef {
  const uint32t Index        = operand.getIndex();
  const auto    ConstantKind = constantTypeFromRegisterType(operand.getRegisterType());

  assert(ConstantKind && *ConstantKind != ConstantType::kSampler);
  // Only float constants can be indexed
  assert(ConstantKind == ConstantType::kFloat4 || !operand.hasRelativeAddressing());

  const Constants& constants = m_constants.at(dakt::to_underlying(*ConstantKind));
  const BasicType  LoadType  = builder.getOp(constants.inputDef).getType().getBaseType(0U);
  SsaDef           value;

  if (!operand.hasRelativeAddressing()) {
    // Use the value directly if the shader defines the constant
    for (const ImmediateConstant& constant : constants.immediateConstants) {
      if (constant.index == Index) {
        value = constant.def;
        break;
      }
    }
  }

  if (!value) {
    SsaDef address = builder.makeConstant(Index);

    if (operand.hasRelativeAddressing()) {
      address = m_registers->emitRelativeIndex(builder, operand);
    }

    value = builder.add(Op::makeInputLoad(Type(LoadType), constants.inputDef, address));
  }

  Vector4 components = {};

  for (uint32t i = 0U; i < components.size(); i++) {
    SsaDef scalar = value;

    if (!LoadType.isScalar()) {
      scalar = builder.add(
        Op::makeCompositeExtract(Type(LoadType.getBaseType()), scalar, builder.makeConstant(i)));
    }

    if (clampsConstants() && ConstantKind == ConstantType::kFloat4) {
      // The order of the nested calls sets the order of the instructions, see the handoff
      scalar = builder.add(Op::makeFClamp(
        Type(ScalarType::kF32), scalar, builder.makeConstant(-1.0F), builder.makeConstant(1.0F)));
    }

    if (LoadType != ScalarType::kBool) {
      scalar = builder.add(Op::makeConsumeAs(Type(scalarType), scalar));
    }

    components[i] = scalar;
  }

  return ir::composite(builder,
                       ir::makeVectorType(scalarType, mask),
                       components,
                       operand.getSwizzle(m_context->info),
                       mask);
}

auto ResourceMap::emitImmediateConstant(ir::Builder&   builder,
                                        RegisterType   registerType,
                                        uint32t        index,
                                        const Operand& immediate) -> bool {
  const auto AddVector =
    [this, &builder, index, &immediate]<typename T>(ConstantType type) -> void {
    dakt::array<T, kMaxComponents> values = {};

    for (uint32t i = 0U; i < values.size(); i++) {
      values[i] = immediate.getImmediate<T>(i);

      if (type == ConstantType::kFloat4 && clampsConstants()) {
        values[i] = dakt::clamp(values[i], T{-1}, T{1});
      }
    }

    const SsaDef Def = builder.makeConstant(values[0U], values[1U], values[2U], values[3U]);
    m_constants[dakt::to_underlying(type)].immediateConstants.push_back(
      {.index = index, .def = Def});
  };

  switch (registerType) {
    case RegisterType::kConst   : AddVector.template operator()<float>(ConstantType::kFloat4); break;
    case RegisterType::kConstInt: AddVector.template operator()<int32t>(ConstantType::kInt4); break;

    case RegisterType::kConstBool:
      {
        const SsaDef Def = builder.makeConstant(immediate.getImmediate<uint32t>(0U) != 0U);
        m_constants[dakt::to_underlying(ConstantType::kBool)].immediateConstants.push_back(
          {.index = index, .def = Def});
        break;
      }

    default: return false;
  }

  return true;
}

void ResourceMap::emitConstantNames(ir::Builder& builder) const {
  for (const ConstantInfo& info : m_context->constants.entries()) {
    const uint32t Set = dakt::to_underlying(info.registerSet);

    // The names of samplers are used when they are declared
    if (Set >= m_constants.size() || info.count == 0U || info.name.empty()) {
      continue;
    }

    const SsaDef Input = m_constants[Set].inputDef;

    if (info.index + info.count > builder.getOp(Input).getType().getArraySize(0U)) {
      continue;
    }

    if (info.count == 1U) {
      builder.add(Op::makeDebugMemberName(Input, info.index, info.name));
      continue;
    }

    // Number the rows of a matrix or the elements of an array
    for (uint32t i = 0U; i < info.count; i++) {
      builder.add(Op::makeDebugMemberName(Input, info.index + i, str::format(info.name, i)));
    }
  }
}

auto ResourceMap::emitFullTexCoord(ir::Builder& builder, SsaDef texCoord) -> SsaDef {
  const BasicType CoordType = builder.getOp(texCoord).getType().getBaseType(0U);

  if (CoordType == BasicType(ScalarType::kF32, kMaxComponents)) {
    return texCoord;
  }

  Vector4 components = {};

  for (uint32t i = 0U; i < components.size(); i++) {
    if (i >= CoordType.getVectorSize()) {
      components[i] = builder.makeConstant(0.0F);
      continue;
    }

    components[i] = ir::extractFromVector(builder, texCoord, i);

    if (CoordType.getBaseType() != ScalarType::kF32) {
      components[i] = builder.add(Op::makeConsumeAs(Type(ScalarType::kF32), components[i]));
    }
  }

  return ir::buildVector(builder, ScalarType::kF32, components);
}

auto ResourceMap::emitSample(ir::Builder&      builder,
                             uint32t           samplerIndex,
                             const SampleArgs& args,
                             ScalarType        scalarType) -> SsaDef {
  SamplerRegister& sampler = m_samplers.at(samplerIndex);

  if (!sampler.samplerDef) {
    assert(m_context->info.getVersion().major < 2U);
    dclSamplerAndAllTextureTypes(builder, samplerIndex);
  }

  assert(static_cast<bool>(args.dx) == static_cast<bool>(args.dy));

  SamplingFlags flags;

  if (args.lod) {
    flags.set(SamplingFlag::kExplicitLod);
  }

  if (args.lodBias) {
    flags.set(SamplingFlag::kLodBias);
  }

  if (args.dx) {
    flags.set(SamplingFlag::kExplicitDerivatives);
  }

  SsaDef& function = sampler.samplingFunctions.at(flags.raw());

  if (!function) {
    function = emitSamplingFunction(builder, samplerIndex, flags);
  }

  Op call = Op::makeFunctionCall(makeFloat4(), function);
  call.addParam(emitFullTexCoord(builder, args.texCoord));

  for (const SsaDef Arg : {args.lod, args.lodBias, args.dx, args.dy}) {
    if (Arg) {
      call.addParam(emitFloatArg(builder, Arg));
    }
  }

  const SsaDef Result = builder.add(dakt::move(call));
  return builder.add(Op::makeConsumeAs(Type(scalarType, kMaxComponents), Result));
}

auto ResourceMap::projectTexCoord(ir::Builder& builder,
                                  uint32t      samplerIndex,
                                  SsaDef       texCoord,
                                  bool         dynamic) const -> SsaDef {
  const Type   CoordType(builder.getOp(texCoord).getType().getBaseType(0U));
  const SsaDef W         = ir::extractFromVector(builder, texCoord, 3U);
  const SsaDef Projected = builder.add(
    Op::makeFDiv(CoordType, texCoord, ir::broadcastScalar(builder, W, util::ComponentBit::kAll)));

  if (!dynamic) {
    return Projected;
  }

  const SsaDef IsProjected =
    loadSamplerState(builder, samplerIndex, LegacySamplerStateLayout::kUseProjection);

  return builder.add(
    Op::makeSelect(CoordType,
                   ir::broadcastScalar(builder, IsProjected, util::ComponentBit::kAll),
                   Projected,
                   texCoord));
}

void ResourceMap::handleDclSampler(ir::Builder& builder, const Instruction& op) {
  assert(op.getDst().getRegisterType() == RegisterType::kSampler);

  const uint32t SamplerIndex = op.getDst().getIndex();

  if (m_context->options.forceDynamicTextureType) {
    dclSamplerAndAllTextureTypes(builder, SamplerIndex);
    return;
  }

  const SamplerStateType TextureKind =
    samplerStateTypeFromTextureType(op.getDcl().getTextureType());

  SamplerRegister& sampler = m_samplers.at(SamplerIndex);
  sampler.samplerDef       = dclSampler(builder, SamplerIndex);
  sampler.textureDefs[dakt::to_underlying(TextureKind)] =
    dclTexture(builder, TextureKind, SamplerIndex);
  sampler.textureType = TextureKind;
}

void ResourceMap::dclSamplerAndAllTextureTypes(ir::Builder& builder, uint32t samplerIndex) {
  SamplerRegister& sampler = m_samplers.at(samplerIndex);
  sampler.samplerDef       = dclSampler(builder, samplerIndex);

  for (uint32t i = 0U; i < sampler.textureDefs.size(); i++) {
    sampler.textureDefs[i] = dclTexture(builder, static_cast<SamplerStateType>(i), samplerIndex);
  }
}

auto ResourceMap::makeSamplerName(dakt::string_view prefix, uint32t samplerIndex) const
  -> dakt::string {
  const ConstantInfo* pInfo =
    m_context->constants.findConstantInfo(ConstantType::kSampler, samplerIndex);

  return pInfo != nullptr ? str::format(prefix, samplerIndex, '_', pInfo->name)
                          : str::format(prefix, samplerIndex);
}

auto ResourceMap::dclSampler(ir::Builder& builder, uint32t samplerIndex) const -> SsaDef {
  const SsaDef Def = builder.add(
    Op::makeDclSampler(m_context->entryPoint, kSamplerBindingsRegSpace, samplerIndex, 1U));

  m_context->addDebugName(builder, Def, makeSamplerName("s", samplerIndex));
  return Def;
}

auto ResourceMap::dclTexture(ir::Builder&     builder,
                             SamplerStateType type,
                             uint32t          samplerIndex) const -> SsaDef {
  const TextureType TextureKind = textureTypeFromSamplerStateType(type);
  const SsaDef      Def = builder.add(Op::makeDclSrv(Type(ScalarType::kF32),
                                                     m_context->entryPoint,
                                                     kTextureBindingsRegSpace,
                                                     samplerIndex,
                                                     1U,
                                                     resourceKindFromTextureType(TextureKind)));

  m_context->addDebugName(
    builder, Def, str::format(makeSamplerName("s", samplerIndex), '_', TextureKind));
  return Def;
}

auto ResourceMap::emitSamplingFunction(ir::Builder&  builder,
                                       uint32t       samplerIndex,
                                       SamplingFlags flags) const -> SsaDef {
  const Type Float(ScalarType::kF32);
  const Type Float4     = makeFloat4();
  Op         functionOp = Op::makeFunction(Float4);

  const auto AddParam   = [this, &builder, &functionOp](const Type&       type,
                                                        dakt::string_view name) -> SsaDef {
    const SsaDef Param = builder.add(Op::makeDclParam(type));
    functionOp.addOperand(Param);
    m_context->addDebugName(builder, Param, name);
    return Param;
  };

  SampleArgs params;
  params.texCoord = AddParam(Float4, "texCoord");

  if (flags.test(SamplingFlag::kExplicitLod)) {
    params.lod = AddParam(Float, "lod");
  }

  if (flags.test(SamplingFlag::kLodBias)) {
    params.lodBias = AddParam(Float, "lodBias");
  }

  if (flags.test(SamplingFlag::kExplicitDerivatives)) {
    // Both are declared before they are named
    params.dx = builder.add(Op::makeDclParam(Float4));
    params.dy = builder.add(Op::makeDclParam(Float4));
    functionOp.addOperands(params.dx, params.dy);
    m_context->addDebugName(builder, params.dx, "dxParam");
    m_context->addDebugName(builder, params.dy, "dyParam");
  }

  const SsaDef Function =
    builder.addBefore(builder.getCode().begin()->getDef(), dakt::move(functionOp));
  const SsaDef Cursor = builder.setCursor(Function);

  // An unbound sampler returns 1 in alpha, which null descriptors do not do
  const SsaDef IsNull = loadSamplerState(builder, samplerIndex, LegacySamplerStateLayout::kIsNull);
  const SsaDef IfNull = builder.add(Op::makeScopedIf(SsaDef(), IsNull));
  builder.add(Op::makeReturn(Float4, builder.makeConstant(0.0F, 0.0F, 0.0F, 1.0F)));
  endScopedIf(builder, IfNull);

  const auto LoadParam = [&builder, Function](const Type& type, SsaDef param) -> SsaDef {
    return param ? builder.add(Op::makeParamLoad(type, Function, param)) : SsaDef();
  };

  SampleSource source;
  source.samplerIndex            = samplerIndex;
  source.args.texCoord           = LoadParam(Float4, params.texCoord);
  source.args.lod                = LoadParam(Float, params.lod);
  source.args.lodBias            = LoadParam(Float, params.lodBias);
  source.args.dx                 = LoadParam(Float4, params.dx);
  source.args.dy                 = LoadParam(Float4, params.dy);

  const SamplerRegister& sampler = m_samplers.at(samplerIndex);
  source.sampler                 = builder.add(Op::makeDescriptorLoad(
    Type(ScalarType::kSampler), sampler.samplerDef, builder.makeConstant(0U)));

  const auto EmitForType = [this, &builder, &source, &sampler](SamplerStateType type) -> void {
    source.textureType = type;
    source.descriptor =
      builder.add(Op::makeDescriptorLoad(Type(ScalarType::kSrv),
                                         sampler.textureDefs[dakt::to_underlying(type)],
                                         builder.makeConstant(0U)));
    emitSampleColorOrDref(builder, source);
  };

  if (sampler.textureType) {
    EmitForType(*sampler.textureType);
  } else {
    // The type depends on the texture that is bound
    assert(m_context->isPixelShader());

    const SsaDef TypeState =
      loadSamplerState(builder, samplerIndex, LegacySamplerStateLayout::kTextureType);
    const SsaDef TypeSwitch = builder.add(Op::makeScopedSwitch(SsaDef(), TypeState));

    for (uint32t i = 0U; i < kTextureTypeCount; i++) {
      builder.add(Op::makeScopedSwitchCase(TypeSwitch, i));
      EmitForType(static_cast<SamplerStateType>(i));
      builder.add(Op::makeScopedSwitchBreak(TypeSwitch));
    }

    endScopedSwitch(builder, TypeSwitch);
  }

  builder.add(Op::makeFunctionEnd());

  m_context->addDebugName(
    builder,
    Function,
    str::format(makeSamplerName("sampleTexture_", samplerIndex),
                flags.test(SamplingFlag::kExplicitLod) ? "_explicit" : "",
                flags.test(SamplingFlag::kLodBias) ? "_bias" : "",
                flags.test(SamplingFlag::kExplicitDerivatives) ? "_grad" : ""));

  builder.setCursor(Cursor);
  return Function;
}

void ResourceMap::emitSampleColorOrDref(ir::Builder& builder, const SampleSource& source) const {
  if (source.textureType != SamplerStateType::kTexture3D) {
    const SsaDef IsDepth =
      loadSamplerState(builder, source.samplerIndex, LegacySamplerStateLayout::kUseDepthCompare);
    const SsaDef IfDepth = builder.add(Op::makeScopedIf(SsaDef(), IsDepth));
    emitSampleDref(builder, source);
    endScopedIf(builder, IfDepth);
  }

  emitSampleColor(builder, source);
}

auto ResourceMap::emitSizedCoords(ir::Builder& builder, const SampleSource& source) -> SizedCoords {
  const uint32t                       Count = getCoordCount(source.textureType);
  const SampleArgs&                   args  = source.args;
  SizedCoords                         result;

  SmallVector<SsaDef, kMaxComponents> coord;

  for (uint32t i = 0U; i < Count; i++) {
    coord.push_back(ir::extractFromVector(builder, args.texCoord, i));
  }

  result.coord = ir::buildVector(builder, ScalarType::kF32, coord);

  if (args.dx && args.dy) {
    SmallVector<SsaDef, kMaxComponents> dx;
    SmallVector<SsaDef, kMaxComponents> dy;

    for (uint32t i = 0U; i < Count; i++) {
      dx.push_back(ir::extractFromVector(builder, args.dx, i));
      dy.push_back(ir::extractFromVector(builder, args.dy, i));
    }

    result.dx = ir::buildVector(builder, ScalarType::kF32, dx);
    result.dy = ir::buildVector(builder, ScalarType::kF32, dy);
  }

  return result;
}

void ResourceMap::emitSampleColor(ir::Builder& builder, const SampleSource& source) const {
  const SizedCoords Coords = emitSizedCoords(builder, source);

  // Vertex shaders do not have this feature
  if (m_context->isPixelShader() && source.textureType != SamplerStateType::kTexture3D) {
    emitGather(builder, source, Coords.coord);
  }

  const SsaDef Color = builder.add(Op::makeImageSample(makeFloat4(),
                                                       source.descriptor,
                                                       source.sampler,
                                                       SsaDef(),
                                                       Coords.coord,
                                                       SsaDef(),
                                                       source.args.lod,
                                                       source.args.lodBias,
                                                       SsaDef(),
                                                       Coords.dx,
                                                       Coords.dy,
                                                       SsaDef()));
  builder.add(Op::makeReturn(makeFloat4(), Color));
}

void ResourceMap::emitGather(ir::Builder& builder, const SampleSource& source, SsaDef coord) const {
  using util::Component;

  const SsaDef Enabled =
    loadSamplerState(builder, source.samplerIndex, LegacySamplerStateLayout::kUseGather);
  const SsaDef IfEnabled = builder.add(Op::makeScopedIf(SsaDef(), Enabled));

  // Offset the coordinate by half a texel. Cube maps are not handled, and it is unlikely that
  // anything relies on it.
  if (source.textureType == SamplerStateType::kTexture2D) {
    // A bit more than the half that is left after rounding, to avoid a grid pattern. It would only
    // be necessary for texture sizes that are not a power of two.
    constexpr float kHalfTexel = 256.0F / 512.0F;

    const uint32t   Dims       = ir::resourceDimensions(ir::ResourceKind::kImage2D);
    const Type      SizeType(ScalarType::kF32, Dims);

    Type            queryType;
    queryType.addStructMember(ScalarType::kU32, Dims); // Size
    queryType.addStructMember(ScalarType::kU32);       // Layers

    const SsaDef Query =
      builder.add(Op::makeImageQuerySize(queryType, source.descriptor, builder.makeConstant(0U)));
    const SsaDef IntSize   = ir::extractFromVector(builder, Query, 0U);
    const SsaDef FloatSize = builder.add(Op::makeConvertItoF(SizeType, IntSize));
    const SsaDef Numerator = ir::broadcastScalar(
      builder, builder.makeConstant(kHalfTexel), util::makeWriteMaskForComponents(Dims));
    const SsaDef Offset = builder.add(Op::makeFDiv(SizeType, Numerator, FloatSize));

    coord               = builder.add(Op::makeFAdd(SizeType, coord, Offset));
  }

  const SsaDef Texels = builder.add(Op::makeImageGather(
    makeFloat4(), source.descriptor, source.sampler, SsaDef(), coord, SsaDef(), SsaDef(), 0U));

  // The order of the texels is not the one of Vulkan
  const SsaDef Swizzled =
    ir::swizzleVector(builder,
                      Texels,
                      util::Swizzle(Component::kZ, Component::kX, Component::kY, Component::kW),
                      util::ComponentBit::kAll);
  builder.add(Op::makeReturn(makeFloat4(), Swizzled));
  endScopedIf(builder, IfEnabled);
}

void ResourceMap::emitSampleDref(ir::Builder& builder, const SampleSource& source) const {
  const Type Float(ScalarType::kF32);

  // The reference value follows the texture coordinate. There is no need to check for unbound
  // textures, which are never sampled with depth comparison.
  SsaDef reference =
    ir::extractFromVector(builder, source.args.texCoord, getCoordCount(source.textureType));

  // Direct3D 8 can have a reference value in the integer range of the depth format
  if (m_context->info.getVersion().major == 1U) {
    const SsaDef Scale =
      loadSamplerState(builder, source.samplerIndex, LegacySamplerStateLayout::kDrefScale);
    reference = builder.add(Op::makeFMul(Float, reference, Scale));
  }

  // Clamp the reference value for float formats that stand in for normalized ones
  const SsaDef Clamp =
    loadSamplerState(builder, source.samplerIndex, LegacySamplerStateLayout::kDrefClamp);
  // The order of the nested calls sets the order of the instructions, see the handoff
  const SsaDef Clamped = builder.add(
    Op::makeFClamp(Float, reference, builder.makeConstant(0.0F), builder.makeConstant(1.0F)));
  reference                 = builder.add(Op::makeSelect(Float, Clamp, Clamped, reference));

  const SizedCoords Coords  = emitSizedCoords(builder, source);
  const SsaDef      Sampled = builder.add(Op::makeImageSample(Float,
                                                              source.descriptor,
                                                              source.sampler,
                                                              SsaDef(),
                                                              Coords.coord,
                                                              SsaDef(),
                                                              source.args.lod,
                                                              source.args.lodBias,
                                                              SsaDef(),
                                                              Coords.dx,
                                                              Coords.dy,
                                                              reference));
  const SsaDef      Result  = ir::broadcastScalar(builder, Sampled, util::ComponentBit::kAll);
  builder.add(Op::makeReturn(makeFloat4(), Result));
}

auto ResourceMap::emitSamplerState(ir::Builder& builder) const -> SsaDef {
  // One entry for each sampler that the shader stage can have. Later passes turn this into
  // something else anyway.
  const bool bPixel      = m_context->isPixelShader();
  Op         declaration = Op::makeDclInputBuiltIn(
    ir::makeLegacySamplerStateType(bPixel ? kMaxSamplerCountPs : kMaxSamplerCountVs),
    m_context->entryPoint,
    BuiltIn::kLegacySamplerState);

  if (bPixel) {
    declaration.addOperand(ir::InterpolationMode::kFlat);
  }

  const SsaDef Input = builder.add(dakt::move(declaration));
  m_context->addStructDebugNames(builder,
                                 Input,
                                 "sampler_state",
                                 {
                                  "texture_type",
                                  "use_dref",
                                  "use_proj",
                                  "is_null",
                                  "use_gather",
                                  "dref_clamp",
                                  "dref_scale",
                                 });
  return Input;
}

auto ResourceMap::loadSamplerState(ir::Builder&             builder,
                                   uint32t                  samplerIndex,
                                   LegacySamplerStateLayout member) const -> SsaDef {
  const uint32t Member = dakt::to_underlying(member);
  const Type    MemberType(builder.getOp(m_sampler_state).getType().getBaseType(Member));

  return builder.add(
    Op::makeInputLoad(MemberType, m_sampler_state, builder.makeConstant(samplerIndex, Member)));
}

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK
