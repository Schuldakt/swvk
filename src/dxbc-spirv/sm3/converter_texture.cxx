/// @file converter_texture.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Conversion of Direct3D 9 texture instructions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cassert>
#include <span>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/sm3/control_flow.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/resources.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

using ir::BasicType;
using ir::Op;
using ir::ScalarType;
using ir::SsaDef;
using ir::Type;
using util::ComponentBit;
using util::Swizzle;
using util::WriteMask;

namespace {

using Components = SmallVector<SsaDef, util::kMaxComponents>;

/// @brief Reads a component with an instruction of its own, also if the vector was just built
auto emitExtract(ir::Builder& builder, ScalarType type, SsaDef vector, uint32t component)
  -> SsaDef {
  return builder.add(Op::makeCompositeExtract(Type(type), vector, builder.makeConstant(component)));
}

auto makeConstant(ir::Builder& builder, ScalarType type, float value) -> SsaDef {
  return ir::makeTypedConstant(builder, BasicType(type), value);
}

} // namespace

auto Converter::loadTextureStage(ir::Builder&                 builder,
                                 uint32t                      stage,
                                 ir::LegacyTextureStageLayout first,
                                 ir::LegacyTextureStageLayout second,
                                 ScalarType scalarType) const -> dakt::pair<SsaDef, SsaDef> {
  const auto Load = [&builder, this, stage](ir::LegacyTextureStageLayout member) -> SsaDef {
    const uint32t Member = dakt::to_underlying(member);
    const Type    MemberType(builder.getOp(m_texture_stages).getType().getBaseType(Member));
    return builder.add(
      Op::makeInputLoad(MemberType, m_texture_stages, builder.makeConstant(stage, Member)));
  };

  SsaDef a = Load(first);
  SsaDef b = Load(second);

  if (scalarType != ScalarType::kF32) {
    const Type ResultType(scalarType, builder.getOp(a).getType().getBaseType(0U).getVectorSize());
    a = builder.add(Op::makeConsumeAs(ResultType, a));
    b = builder.add(Op::makeConsumeAs(ResultType, b));
  }

  return {a, b};
}

auto Converter::emitBump(ir::Builder& builder, uint32t stage, SsaDef coord, SsaDef offset) const
  -> SsaDef {
  using Layout             = ir::LegacyTextureStageLayout;

  const ScalarType Element = builder.getOp(coord).getType().getBaseType(0U).getBaseType();
  const Type       ScalarResult(Element);
  const auto [Row0, Row1] =
    loadTextureStage(builder, stage, Layout::kBumpMat0, Layout::kBumpMat1, Element);

  dakt::array<SsaDef, 2U> components = {};

  // coord + offset.x * row 0 + offset.y * row 1
  for (uint32t i = 0U; i < components.size(); i++) {
    const SsaDef OffsetX = ir::extractFromVector(builder, offset, 0U);
    const SsaDef Factor0 = ir::extractFromVector(builder, Row0, i);
    const SsaDef Bump0   = builder.add(makeFMul(ScalarResult, Factor0, OffsetX));

    const SsaDef OffsetY = ir::extractFromVector(builder, offset, 1U);
    const SsaDef Factor1 = ir::extractFromVector(builder, Row1, i);
    const SsaDef Bump1   = builder.add(makeFMul(ScalarResult, Factor1, OffsetY));

    SsaDef       sum     = ir::extractFromVector(builder, coord, i);
    sum                  = builder.add(Op::makeFAdd(ScalarResult, sum, Bump0));
    components[i]        = builder.add(Op::makeFAdd(ScalarResult, sum, Bump1));
  }

  return ir::buildVector(builder, Element, components);
}

auto Converter::handleBem(ir::Builder& builder, const Instruction& op) -> bool {
  const WriteMask  Mask    = getWriteMask(op);
  const ScalarType Element = getResultType(op);

  assert(Mask == util::makeWriteMaskForComponents(2U));

  const SsaDef Coord  = loadSrc(builder, op, op.getSrc(0U), Mask, Element);
  const SsaDef Offset = loadSrc(builder, op, op.getSrc(1U), Mask, Element);
  return storeDst(builder, op, emitBump(builder, op.getDst().getIndex(), Coord, Offset));
}

auto Converter::handleTexCoord(ir::Builder& builder, const Instruction& op) -> bool {
  const WriteMask     Mask    = getWriteMask(op);
  const ScalarType    Element = getResultType(op);
  const ShaderVersion Version = m_context.info.getVersion();

  if (Version.major >= 2U || Version.minor >= 4U) {
    return storeDst(builder, op, loadSrc(builder, op, op.getSrc(0U), Mask, Element));
  }

  if (!Mask) {
    return m_context.logOpError(op, "Instruction does not write any component.");
  }

  // The destination register selects the texture coordinate. The result is clamped and W is 1.
  const BasicType VectorType = ir::makeVectorType(Element, Mask);
  SsaDef result = m_io_map.emitTexCoordLoad(builder, op.getDst().getIndex(), Mask, Element);
  // The order of the nested calls sets the order of the instructions, see the handoff
  result        = builder.add(Op::makeFClamp(Type(VectorType),
                                             result,
                                             ir::makeTypedConstant(builder, VectorType, 0.0F),
                                             ir::makeTypedConstant(builder, VectorType, 1.0F)));

  if (Mask.test(ComponentBit::kW)) {
    result = ir::insertIntoVector(builder, result, 3U, makeConstant(builder, Element, 1.0F));
  }

  return storeDst(builder, op, result);
}

auto Converter::emitTexMatrix(ir::Builder& builder, const Instruction& op) -> SsaDef {
  const OpCode     Code    = op.getOpCode();
  const bool       bTwo    = Code == OpCode::kTexM3x2Tex || Code == OpCode::kTexM3x2Depth;
  const uint32t    Rows    = bTwo ? 2U : 3U;
  const uint32t    First   = op.getDst().getIndex() + 1U - Rows;
  const ScalarType Element = getResultType(op);
  const WriteMask  Xyz     = util::makeWriteMaskForComponents(3U);
  const SsaDef     Vector  = loadSrc(builder, op, op.getSrc(0U), Xyz, Element);
  Components       components;

  // The instructions for the other rows do nothing on their own
  for (uint32t i = 0U; i < Rows; i++) {
    const SsaDef Row = m_io_map.emitTexCoordLoad(builder, First + i, Xyz, Element);
    components.push_back(builder.add(makeFDot(Type(Element), Row, Vector)));
  }

  return ir::buildVector(builder, Element, components);
}

auto Converter::handleTexture(ir::Builder& builder, const Instruction& op) -> bool {
  const uint32t    Index   = op.getDst().getIndex();
  const ScalarType Element = getResultType(op);
  Swizzle          swizzle = Swizzle::identity();
  SsaDef           result;

  switch (op.getOpCode()) {
    case OpCode::kTexLd     : result = emitTexLd(builder, op); break;
    case OpCode::kTexLdl    : result = emitTexLdl(builder, op); break;
    case OpCode::kTexLdd    : result = emitTexLdd(builder, op); break;

    case OpCode::kTexReg2Ar :
    case OpCode::kTexReg2Gb :
    case OpCode::kTexReg2Rgb: result = emitTexReg2(builder, op); break;

    case OpCode::kTexM3x2Tex:
    case OpCode::kTexM3x3Tex:
      result = m_resources.emitSample(builder, Index, emitTexMatrix(builder, op), Element);
      break;

    case OpCode::kTexM3x3     : result = emitTexM3x3(builder, op); break;

    case OpCode::kTexM3x3Spec :
    case OpCode::kTexM3x3VSpec: result = emitTexM3x3Spec(builder, op); break;

    case OpCode::kTexDp3      :
    case OpCode::kTexDp3Tex   : result = emitTexDp3(builder, op); break;

    case OpCode::kTexBem      :
    case OpCode::kTexBemL     : result = emitTexBem(builder, op); break;

    default                   : assert(false); return false;
  }

  // The sampler operand has a swizzle since shader model 3. Only the instructions that still exist
  // there have such an operand.
  if (m_context.info.getVersion().major > 2U && op.getSrcCount() >= 2U) {
    swizzle = op.getSrc(1U).getSwizzle(m_context.info);
  }

  return storeDst(builder, op, ir::swizzleVector(builder, result, swizzle, getWriteMask(op)));
}

auto Converter::emitTexLd(ir::Builder& builder, const Instruction& op) -> SsaDef {
  if (m_context.info.getVersion().major < 2U) {
    return emitOldTexLd(builder, op);
  }

  const uint32t    Sampler = op.getSrc(1U).getIndex();
  const ScalarType Element = getResultType(op);
  SampleArgs       args;

  // Vertex shaders have no derivatives
  if (!m_context.isPixelShader()) {
    args.lod = builder.makeConstant(0U);
  }

  args.texCoord = loadSrc(builder, op, op.getSrc(0U), ComponentBit::kAll, Element);

  switch (op.getTexLdMode()) {
    case TexLdMode::kProject:
      args.texCoord = m_resources.projectTexCoord(builder, Sampler, args.texCoord, false);
      break;

    case TexLdMode::kBias: args.lodBias = emitExtract(builder, Element, args.texCoord, 3U); break;
    default              : break;
  }

  return m_resources.emitSample(builder, Sampler, args, Element);
}

auto Converter::emitOldTexLd(ir::Builder& builder, const Instruction& op) -> SsaDef {
  // The destination register selects the sampler. Before 1.4, also the texture coordinate.
  const uint32t    Index   = op.getDst().getIndex();
  const ScalarType Element = getResultType(op);
  SsaDef           coord;

  assert(m_context.isPixelShader());

  if (m_context.info.getVersion().minor >= 4U) {
    coord = loadSrc(builder, op, op.getSrc(0U), ComponentBit::kAll, Element);
  } else {
    coord = m_io_map.emitTexCoordLoad(builder, Index, ComponentBit::kAll, Element);
    coord = m_resources.projectTexCoord(builder, Index, coord, true);
  }

  return m_resources.emitSample(builder, Index, coord, Element);
}

auto Converter::emitTexLdl(ir::Builder& builder, const Instruction& op) -> SsaDef {
  const ScalarType Element = getResultType(op);
  SampleArgs       args;
  args.texCoord = loadSrc(builder, op, op.getSrc(0U), ComponentBit::kAll, Element);
  args.lod      = emitExtract(builder, Element, args.texCoord, 3U);

  return m_resources.emitSample(builder, op.getSrc(1U).getIndex(), args, Element);
}

auto Converter::emitTexLdd(ir::Builder& builder, const Instruction& op) -> SsaDef {
  const ScalarType Element = getResultType(op);
  SampleArgs       args;
  args.texCoord = loadSrc(builder, op, op.getSrc(0U), ComponentBit::kAll, Element);
  args.dx       = loadSrc(builder, op, op.getSrc(2U), ComponentBit::kAll, Element);
  args.dy       = loadSrc(builder, op, op.getSrc(3U), ComponentBit::kAll, Element);

  return m_resources.emitSample(builder, op.getSrc(1U).getIndex(), args, Element);
}

auto Converter::emitTexReg2(ir::Builder& builder, const Instruction& op) -> SsaDef {
  using util::Component;

  const ScalarType Element    = getResultType(op);
  const SsaDef     Src        = loadSrc(builder, op, op.getSrc(0U), ComponentBit::kAll, Element);
  Swizzle          components = {Component::kX, Component::kY, Component::kZ, Component::kZ};

  if (op.getOpCode() == OpCode::kTexReg2Ar) {
    components = {Component::kW, Component::kX, Component::kX, Component::kX};
  } else if (op.getOpCode() == OpCode::kTexReg2Gb) {
    components = {Component::kY, Component::kZ, Component::kZ, Component::kZ};
  }

  const SsaDef Coord = ir::swizzleVector(builder, Src, components, ComponentBit::kAll);
  return m_resources.emitSample(builder, op.getDst().getIndex(), Coord, Element);
}

auto Converter::emitTexM3x3(ir::Builder& builder, const Instruction& op) -> SsaDef {
  // Only does the multiplication. W is 1.
  const ScalarType                                Element = getResultType(op);
  const SsaDef                                    Product = emitTexMatrix(builder, op);
  const dakt::array<SsaDef, util::kMaxComponents> Vector  = {
   ir::extractFromVector(builder, Product, 0U),
   ir::extractFromVector(builder, Product, 1U),
   ir::extractFromVector(builder, Product, 2U),
   makeConstant(builder, Element, 1.0F),
  };

  return ir::buildVector(builder, Element, Vector);
}

auto Converter::emitTexM3x3Spec(ir::Builder& builder, const Instruction& op) -> SsaDef {
  constexpr float  kTwo    = 2.0F;

  const uint32t    Index   = op.getDst().getIndex();
  const ScalarType Element = getResultType(op);
  const Type       ScalarResult(Element);
  const Type       VectorResult(Element, 3U);
  const WriteMask  Xyz    = util::makeWriteMaskForComponents(3U);
  SsaDef           normal = emitTexMatrix(builder, op);
  SsaDef           eyeRay;

  if (op.getOpCode() == OpCode::kTexM3x3VSpec) {
    // The W components of the texture coordinates that hold the matrix
    Components components;

    for (uint32t i = 0U; i < 3U; i++) {
      components.push_back(
        m_io_map.emitTexCoordLoad(builder, Index - 2U + i, ComponentBit::kW, Element));
    }

    eyeRay = ir::buildVector(builder, Element, components);
  } else {
    eyeRay = loadSrc(builder, op, op.getSrc(1U), Xyz, Element);
  }

  eyeRay             = emitNormalize(builder, eyeRay);
  normal             = emitNormalize(builder, normal);

  // The reflection vector: 2 * (n * e) / (n * n) * n - e
  const SsaDef NDotE = builder.add(makeFDot(ScalarResult, normal, eyeRay));
  const SsaDef NDotN = builder.add(makeFDot(ScalarResult, normal, normal));
  const SsaDef Ratio = builder.add(Op::makeFDiv(ScalarResult, NDotE, NDotN));
  const SsaDef Scale =
    builder.add(makeFMul(ScalarResult, makeConstant(builder, Element, kTwo), Ratio));
  const SsaDef Scaled =
    builder.add(makeFMul(VectorResult, normal, ir::broadcastScalar(builder, Scale, Xyz)));
  const SsaDef Reflection = builder.add(Op::makeFSub(VectorResult, Scaled, eyeRay));

  const dakt::array<SsaDef, util::kMaxComponents> Coord = {
   emitExtract(builder, Element, Reflection, 0U),
   emitExtract(builder, Element, Reflection, 1U),
   emitExtract(builder, Element, Reflection, 2U),
   makeConstant(builder, Element, 0.0F),
  };

  return m_resources.emitSample(builder, Index, ir::buildVector(builder, Element, Coord), Element);
}

auto Converter::emitTexDp3(ir::Builder& builder, const Instruction& op) -> SsaDef {
  const uint32t    Index   = op.getDst().getIndex();
  const ScalarType Element = getResultType(op);
  const WriteMask  Xyz     = util::makeWriteMaskForComponents(3U);
  const SsaDef     A       = m_io_map.emitTexCoordLoad(builder, Index, Xyz, Element);
  const SsaDef     B       = loadSrc(builder, op, op.getSrc(0U), Xyz, Element);
  const SsaDef     Product = builder.add(makeFDot(Type(Element), A, B));

  if (op.getOpCode() == OpCode::kTexDp3) {
    return ir::broadcastScalar(builder, Product, ComponentBit::kAll);
  }

  // Sample a texture that is used as a one-dimensional one
  const SsaDef                                    Zero  = makeConstant(builder, Element, 0.0F);
  const dakt::array<SsaDef, util::kMaxComponents> Coord = {Product, Zero, Zero, Zero};
  return m_resources.emitSample(builder, Index, ir::buildVector(builder, Element, Coord), Element);
}

auto Converter::emitTexBem(ir::Builder& builder, const Instruction& op) -> SsaDef {
  using Layout                = ir::LegacyTextureStageLayout;

  const bool       bLuminance = op.getOpCode() == OpCode::kTexBemL;
  const uint32t    Index      = op.getDst().getIndex();
  const ScalarType Element    = getResultType(op);
  const Type       ScalarResult(Element);

  SsaDef           coord  = m_io_map.emitTexCoordLoad(builder, Index, ComponentBit::kAll, Element);
  const SsaDef     Offset = loadSrc(
    builder, op, op.getSrc(0U), util::makeWriteMaskForComponents(bLuminance ? 3U : 2U), Element);

  // The projection comes before the offset
  coord               = m_resources.projectTexCoord(builder, Index, coord, true);
  const SsaDef Bumped = emitBump(builder, Index, coord, Offset);

  // Keep Z and W of the texture coordinate, which some texture types need
  const dakt::array<SsaDef, util::kMaxComponents> Vector = {
   ir::extractFromVector(builder, Bumped, 0U),
   ir::extractFromVector(builder, Bumped, 1U),
   ir::extractFromVector(builder, coord, 2U),
   ir::extractFromVector(builder, coord, 3U),
  };

  const SsaDef Color =
    m_resources.emitSample(builder, Index, ir::buildVector(builder, Element, Vector), Element);

  if (!bLuminance) {
    return Color;
  }

  // color * saturate(offset.z * scale + bias)
  const auto [Scale, Bias] =
    loadTextureStage(builder, Index, Layout::kBumpScale, Layout::kBumpOffset, Element);
  SsaDef luminance = emitExtract(builder, Element, Offset, 2U);
  luminance        = builder.add(makeFMad(ScalarResult, luminance, Scale, Bias));
  // The order of the nested calls sets the order of the instructions, see the handoff
  luminance        = builder.add(Op::makeFClamp(ScalarResult,
                                                luminance,
                                                makeConstant(builder, Element, 0.0F),
                                                makeConstant(builder, Element, 1.0F)));

  Components components;

  for (uint32t i = 0U; i < util::kMaxComponents; i++) {
    const SsaDef Component = emitExtract(builder, Element, Color, i);
    components.push_back(builder.add(makeFMul(ScalarResult, Component, luminance)));
  }

  return ir::buildVector(builder, Element, components);
}

void Converter::handleTexM3x2Depth(ir::Builder& builder, const Instruction& op) {
  // Writes z / w to the depth output instead of the destination register, or 1 if W is zero
  const ScalarType Element = getResultType(op);
  const Type       ScalarResult(Element);
  const SsaDef     Product = emitTexMatrix(builder, op);
  const SsaDef     Z       = ir::extractFromVector(builder, Product, 0U);
  const SsaDef     W       = ir::extractFromVector(builder, Product, 1U);
  const SsaDef     IsZero =
    builder.add(Op::makeFEq(Type(ScalarType::kBool), W, builder.makeConstantZero(ScalarResult)));

  // The order of the nested calls sets the order of the instructions, see the handoff
  m_io_map.emitDepthStore(
    builder,
    builder.add(Op::makeSelect(ScalarResult,
                               IsZero,
                               makeConstant(builder, Element, 1.0F),
                               builder.add(Op::makeFDiv(ScalarResult, Z, W)))));
}

void Converter::handleTexDepth(ir::Builder& builder, const Instruction& op) {
  // Writes r / g to the depth output. The register is encoded as a destination operand.
  const Type   Float(ScalarType::kF32);
  const SsaDef Src = loadRegister(builder,
                                  op,
                                  op.getDst(),
                                  Swizzle::identity(),
                                  util::makeWriteMaskForComponents(2U),
                                  ScalarType::kF32);
  const SsaDef R   = emitExtract(builder, ScalarType::kF32, Src, 0U);
  const SsaDef G   = emitExtract(builder, ScalarType::kF32, Src, 1U);

  m_io_map.emitDepthStore(builder, builder.add(Op::makeFDiv(Float, R, G)));
}

auto Converter::handleTexKill(ir::Builder& builder, const Instruction& op) -> bool {
  const Operand&      dst     = op.getDst();
  const ShaderVersion Version = m_context.info.getVersion();
  WriteMask           mask    = getWriteMask(op);
  SsaDef              value;

  // Shader model 1 always tests the first three components
  if (Version.major <= 1U) {
    mask &= util::makeWriteMaskForComponents(3U);
  }

  if (!mask) {
    return m_context.logOpError(op, "Instruction does not test any component.");
  }

  if (Version.major <= 1U && Version.minor < 4U) {
    value = m_io_map.emitTexCoordLoad(builder, dst.getIndex(), mask, ScalarType::kF32);
  } else {
    // This reads the destination operand
    value = loadRegister(builder, op, dst, Swizzle::identity(), mask, ScalarType::kF32);
  }

  const SsaDef Predicate = loadPredicate(builder, dst, mask);

  // Discard the pixel if the smallest component is negative
  SsaDef min;

  for (uint32t i = 0U; i < util::componentCount(mask); i++) {
    SsaDef scalar = ir::extractFromVector(builder, value, i);

    if (Predicate) {
      // A component does not count if its predicate is false. DXVK ignores the predicate.
      const SsaDef Condition = ir::extractFromVector(builder, Predicate, i);
      scalar                 = builder.add(
        Op::makeSelect(Type(ScalarType::kF32), Condition, scalar, builder.makeConstant(0.0F)));
    }

    min =
      min ? builder.add(Op::makeFMin(Type(builder.getOp(scalar).getType()), scalar, min)) : scalar;
  }

  const SsaDef IsNegative =
    builder.add(Op::makeFLt(Type(ScalarType::kBool), min, builder.makeConstant(0.0F)));
  const SsaDef If = builder.add(Op::makeScopedIf(SsaDef(), IsNegative));
  builder.add(Op::makeDemote());
  endScopedIf(builder, If);
  return true;
}

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK
