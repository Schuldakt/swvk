/// @file converter_output.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Fixed-function steps that a converted Direct3D 9 shader has to do itself
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <numbers>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/sm3/control_flow.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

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

constexpr float   kAlphaRefMax    = 255.0F;
constexpr uint32t kAlphaRefBits   = 8U;
constexpr uint32t kAlphaRefValues = 1U << kAlphaRefBits;

/// @brief Loads a member of a built-in structure
template <typename Member>
auto loadMember(ir::Builder& builder, SsaDef input, Member member) -> SsaDef {
  const uint32t Index = dakt::to_underlying(member);
  const Type    MemberType(builder.getOp(input).getType().getBaseType(Index));
  return builder.add(Op::makeInputLoad(MemberType, input, builder.makeConstant(Index)));
}

} // namespace

void Converter::wrapMainFunction(ir::Builder& builder) {
  builder.add(Op::makeDebugName(m_main_function, "main_wrapped"));
  builder.setCursor(SsaDef());

  const SsaDef Wrapper = builder.add(Op::makeFunction(Type()));
  const SsaDef Call    = builder.add(Op::makeFunctionCall(Type(), m_main_function));
  builder.add(Op::makeFunctionEnd());

  Op entryPoint = builder.getOp(m_context.entryPoint);
  entryPoint.setOperand(0U, Wrapper);
  builder.rewriteOp(m_context.entryPoint, dakt::move(entryPoint));

  m_main_function = Wrapper;
  builder.setCursor(Call);
}

void Converter::emitFloatModes(ir::Builder& builder) const {
  builder.add(Op::makeSetFpMode(m_context.entryPoint,
                                ScalarType::kF32,
                                ir::OpFlag::kNoSz,
                                ir::RoundMode::kNearestEven,
                                ir::DenormMode::kFlush));
  builder.add(Op::makeSetFpMode(m_context.entryPoint,
                                ScalarType::kF16,
                                ir::OpFlag::kNoSz,
                                ir::RoundMode::kNearestEven,
                                ir::DenormMode::kPreserve));
}

auto Converter::emitTextureStages(ir::Builder& builder) const -> SsaDef {
  const SsaDef Input =
    builder.add(Op::makeDclInputBuiltIn(ir::makeLegacyTextureStageType(kMaxSamplerCountPs),
                                        m_context.entryPoint,
                                        ir::BuiltIn::kLegacyTextureStage,
                                        ir::InterpolationMode::kFlat));

  m_context.addStructDebugNames(
    builder, Input, "texture_stages", {"bump_mat0", "bump_mat1", "bump_lscale", "bump_loffset"});
  return Input;
}

auto Converter::emitAlphaTestInput(ir::Builder& builder) const -> SsaDef {
  const SsaDef Input = builder.add(Op::makeDclInputBuiltIn(ir::makeLegacyAlphaTestType(),
                                                           m_context.entryPoint,
                                                           ir::BuiltIn::kLegacyAlphaTest,
                                                           ir::InterpolationMode::kFlat));

  m_context.addStructDebugNames(
    builder, Input, "alphaTest", {"compareOp", "precisionBits", "alphaRef"});
  return Input;
}

void Converter::emitAlphaTestFunction(ir::Builder& builder) {
  using Layout = ir::LegacyAlphaTestLayout;

  const Type Bool(ScalarType::kBool);
  const Type Uint(ScalarType::kU32);
  const Type Float(ScalarType::kF32);

  // The function returns whether the test passes
  const SsaDef AlphaParam = builder.add(Op::makeDclParam(Float));
  m_alpha_test_function   = builder.add(dakt::move(Op::makeFunction(Bool).addOperand(AlphaParam)));

  m_context.addDebugName(builder, AlphaParam, "alpha");
  m_context.addDebugName(builder, m_alpha_test_function, "alphaTest");

  const SsaDef Input = emitAlphaTestInput(builder);
  const SsaDef Alpha = builder.add(Op::makeParamLoad(Float, m_alpha_test_function, AlphaParam));
  const SsaDef Mode  = loadMember(builder, Input, Layout::kAlphaCompareOp);

  const SsaDef NeedsCompare =
    builder.add(Op::makeULt(Bool,
                            Mode,
                            builder.makeConstant(static_cast<uint32t>(
                              dakt::to_underlying(AlphaTestComparisonMode::kAlways)))));
  const SsaDef IfCompare         = builder.add(Op::makeScopedIf(SsaDef(), NeedsCompare));

  // Number of bits that the format of the render target has on top of 8. More than 8 of them
  // stand for a float format.
  const SsaDef Precision         = loadMember(builder, Input, Layout::kAlphaPrecision);
  const SsaDef Reference         = loadMember(builder, Input, Layout::kAlphaRef);

  // The order of the nested calls sets the order of the instructions, see the handoff
  // Integer formats: extend the 8-bit reference value by repeating its upper bits, and round alpha
  // to the precision of the render target
  const SsaDef ExtendedReference = builder.add(Op::makeIOr(
    Uint,
    builder.add(Op::makeIShl(Uint, Reference, Precision)),
    builder.add(Op::makeUShr(
      Uint,
      Reference,
      builder.add(Op::makeISub(Uint, builder.makeConstant(kAlphaRefBits), Precision))))));
  const SsaDef IntReference      = builder.add(Op::makeConvertItoF(Float, ExtendedReference));

  // The order of the nested calls sets the order of the instructions, see the handoff
  const SsaDef MaxAlpha          = builder.add(
    Op::makeISub(Uint,
                 builder.add(Op::makeIShl(Uint, builder.makeConstant(kAlphaRefValues), Precision)),
                 builder.makeConstant(1U)));
  const SsaDef AlphaFactor    = builder.add(Op::makeConvertItoF(Float, MaxAlpha));
  const SsaDef IntAlpha       = builder.add(Op::makeFRound(
    Float, builder.add(Op::makeFMul(Float, Alpha, AlphaFactor)), ir::RoundMode::kNearestEven));

  // The order of the nested calls sets the order of the instructions, see the handoff
  // Float formats
  const SsaDef FloatReference = builder.add(Op::makeFDiv(
    Float, builder.add(Op::makeConvertItoF(Float, Reference)), builder.makeConstant(kAlphaRefMax)));

  const SsaDef IsInt =
    builder.add(Op::makeULe(Bool, Precision, builder.makeConstant(kAlphaRefBits)));
  const SsaDef TestAlpha = builder.add(Op::makeSelect(Float, IsInt, IntAlpha, Alpha));
  const SsaDef TestReference =
    builder.add(Op::makeSelect(Float, IsInt, IntReference, FloatReference));

  constexpr auto kComparisons = dakt::to_array<dakt::pair<AlphaTestComparisonMode, ir::OpCode>>({
   {          AlphaTestComparisonMode::kLess, ir::OpCode::kFLt},
   {         AlphaTestComparisonMode::kEqual, ir::OpCode::kFEq},
   {   AlphaTestComparisonMode::kLessOrEqual, ir::OpCode::kFLe},
   {       AlphaTestComparisonMode::kGreater, ir::OpCode::kFGt},
   {      AlphaTestComparisonMode::kNotEqual, ir::OpCode::kFNe},
   {AlphaTestComparisonMode::kGreaterOrEqual, ir::OpCode::kFGe},
  });

  const SsaDef   Switch       = builder.add(Op::makeScopedSwitch(SsaDef(), Mode));

  for (const auto& [comparison, opCode] : kComparisons) {
    builder.add(
      Op::makeScopedSwitchCase(Switch, static_cast<uint32t>(dakt::to_underlying(comparison))));
    const SsaDef Passes =
      builder.add(dakt::move(Op(opCode, Bool).addOperands(TestAlpha, TestReference)));
    builder.add(Op::makeReturn(Bool, Passes));
  }

  // The only mode that is left is the one that never passes
  builder.add(Op::makeScopedSwitchDefault(Switch));
  builder.add(Op::makeReturn(Bool, builder.makeConstant(false)));
  endScopedSwitch(builder, Switch);

  endScopedIf(builder, IfCompare);
  builder.add(Op::makeReturn(Bool, builder.makeConstant(true)));
  builder.add(Op::makeFunctionEnd());
}

void Converter::emitAlphaTest(ir::Builder& builder, SsaDef alpha) const {
  const Type   Bool(ScalarType::kBool);
  const SsaDef Passes =
    builder.add(dakt::move(Op::makeFunctionCall(Bool, m_alpha_test_function).addParam(alpha)));
  const SsaDef If =
    builder.add(Op::makeScopedIf(SsaDef(), builder.add(Op::makeBNot(Bool, Passes))));

  builder.add(Op::makeDemote());
  endScopedIf(builder, If);
}

auto Converter::emitFogInput(ir::Builder& builder) const -> SsaDef {
  const SsaDef Input = builder.add(Op::makeDclInputBuiltIn(ir::makeLegacyFogType(),
                                                           m_context.entryPoint,
                                                           ir::BuiltIn::kLegacyFog,
                                                           ir::InterpolationMode::kFlat));

  m_context.addStructDebugNames(
    builder, Input, "fog", {"enable", "useZ", "mode", "color", "distScale", "distEnd", "density"});
  return Input;
}

void Converter::emitFogFunction(ir::Builder& builder) {
  using Layout = ir::LegacyFogLayout;

  const Type   Float(ScalarType::kF32);
  const Type   Float3(ScalarType::kF32, 3U);

  const SsaDef ColorParam = builder.add(Op::makeDclParam(Float3));
  m_fog_function = builder.add(dakt::move(Op::makeFunction(Float3).addOperand(ColorParam)));

  m_context.addDebugName(builder, m_fog_function, "calculateFog");
  m_context.addDebugName(builder, ColorParam, "oColor");

  const SsaDef Position = m_io_map.getPositionValue(builder);
  const SsaDef Color    = builder.add(Op::makeParamLoad(Float3, m_fog_function, ColorParam));

  const SsaDef UseZ     = loadMember(builder, m_fog_input, Layout::kFogUseZ);
  const SsaDef Mode     = loadMember(builder, m_fog_input, Layout::kFogMode);
  const SsaDef FogColor = loadMember(builder, m_fog_input, Layout::kFogColor);
  const SsaDef Scale    = loadMember(builder, m_fog_input, Layout::kFogScale);
  const SsaDef End      = loadMember(builder, m_fog_input, Layout::kFogEnd);
  const SsaDef Density  = loadMember(builder, m_fog_input, Layout::kFogDensity);

  const SsaDef Z = builder.add(Op::makeCompositeExtract(Float, Position, builder.makeConstant(2U)));
  const SsaDef InverseW =
    builder.add(Op::makeCompositeExtract(Float, Position, builder.makeConstant(3U)));
  const SsaDef W          = builder.add(Op::makeFRcp(Float, InverseW));
  const SsaDef Depth      = builder.add(Op::makeSelect(Float, UseZ, Z, W));

  const auto   EmitFactor = [&](FogMode mode) -> SsaDef {
    switch (mode) {
      case FogMode::kLinear:
        {
          // (end - depth) / (end - start)
          const SsaDef Distance = builder.add(Op::makeFSub(Float, End, Depth));
          return builder.add(Op::makeFMulLegacy(Float, Distance, Scale));
        }

      case FogMode::kExp:
      case FogMode::kExp2:
        {
          // e^-x, or 2^(-x / ln(2)), where x is depth * density or the square of it
          constexpr float kNegInverseLn2 = -dakt::numbers::log2e_v<float>;

          SsaDef          exponent       = builder.add(Op::makeFMulLegacy(Float, Depth, Density));

          if (mode == FogMode::kExp2) {
            exponent = builder.add(Op::makeFMulLegacy(Float, exponent, exponent));
          }

          exponent =
            builder.add(Op::makeFMul(Float, exponent, builder.makeConstant(kNegInverseLn2)));
          return builder.add(Op::makeFExp2(Float, exponent));
        }

      // The vertex shader computed the factor
      default: return m_io_map.getFogValue(builder);
    }
  };

  const SsaDef Factor = builder.add(Op::makeDclTmp(Float, m_context.entryPoint));
  const SsaDef Switch = builder.add(Op::makeScopedSwitch(SsaDef(), Mode));

  for (const FogMode Case : {FogMode::kNone, FogMode::kExp, FogMode::kExp2, FogMode::kLinear}) {
    builder.add(
      Case == FogMode::kNone
        ? Op::makeScopedSwitchDefault(Switch)
        : Op::makeScopedSwitchCase(Switch, static_cast<uint32t>(dakt::to_underlying(Case))));
    builder.add(Op::makeTmpStore(Factor, EmitFactor(Case)));
    builder.add(Op::makeScopedSwitchBreak(Switch));
  }

  endScopedSwitch(builder, Switch);

  // 0 is nothing but fog, 1 is no fog at all. This order of the operations turns NaN into 1.
  SsaDef visibility = builder.add(Op::makeTmpLoad(Float, Factor));
  visibility        = builder.add(Op::makeFMin(Float, visibility, builder.makeConstant(1.0F)));
  visibility        = builder.add(Op::makeFMax(Float, visibility, builder.makeConstant(0.0F)));

  const SsaDef Visibility3 =
    ir::broadcastScalar(builder, visibility, util::makeWriteMaskForComponents(3U));
  const SsaDef Difference = builder.add(Op::makeFSub(Float3, Color, FogColor));
  const SsaDef Scaled     = builder.add(Op::makeFMul(Float3, Difference, Visibility3));
  const SsaDef Result     = builder.add(Op::makeFAdd(Float3, FogColor, Scaled));

  builder.add(Op::makeReturn(Float3, Result));
  builder.add(Op::makeFunctionEnd());
}

void Converter::emitFog(ir::Builder& builder, SsaDef color, SsaDef alpha) {
  const Type Float(ScalarType::kF32);
  const Type Float3(ScalarType::kF32, 3U);

  const auto Extract = [&builder, &Float](SsaDef vector, uint32t component) -> SsaDef {
    return builder.add(Op::makeCompositeExtract(Float, vector, builder.makeConstant(component)));
  };

  const SsaDef Enabled = loadMember(builder, m_fog_input, ir::LegacyFogLayout::kFogEnable);
  const SsaDef If      = builder.add(Op::makeScopedIf(SsaDef(), Enabled));

  // The order of the nested calls sets the order of the instructions, see the handoff
  const SsaDef Rgb     = builder.add(
    Op::makeCompositeConstruct(Float3, Extract(color, 0U), Extract(color, 1U), Extract(color, 2U)));
  const SsaDef FoggedRgb =
    builder.add(dakt::move(Op::makeFunctionCall(Float3, m_fog_function).addParam(Rgb)));
  // The order of the nested calls sets the order of the instructions, see the handoff
  const SsaDef Fogged =
    builder.add(Op::makeCompositeConstruct(Type(ScalarType::kF32, util::kMaxComponents),
                                           Extract(FoggedRgb, 0U),
                                           Extract(FoggedRgb, 1U),
                                           Extract(FoggedRgb, 2U),
                                           alpha));

  m_io_map.emitColorStore(builder, Fogged);
  endScopedIf(builder, If);
}

void Converter::emitClippingFunction(ir::Builder& builder) {
  using Layout                  = ir::LegacyClipPlaneLayout;

  constexpr uint32t kFirstPlane = dakt::to_underlying(Layout::kClipPlane0);

  const Type        Float(ScalarType::kF32);
  const Type        Float4(ScalarType::kF32, util::kMaxComponents);

  const SsaDef      Input = builder.add(Op::makeDclInputBuiltIn(
    ir::makeLegacyClipPlaneType(), m_context.entryPoint, ir::BuiltIn::kLegacyClipPlanes));

  m_context.addStructDebugNames(
    builder,
    Input,
    "clipPlanes",
    {"count", "plane0", "plane1", "plane2", "plane3", "plane4", "plane5"});

  const SsaDef PositionParam = builder.add(Op::makeDclParam(Float4));

  // As in DXVK, the function has a return type but returns nothing
  m_clipping_function = builder.add(dakt::move(Op::makeFunction(Float4).addOperand(PositionParam)));

  m_context.addDebugName(builder, m_clipping_function, "clipping");
  m_context.addDebugName(builder, PositionParam, "position");

  const SsaDef Count = loadMember(builder, Input, Layout::kClipPlaneCount);
  const SsaDef Position =
    builder.add(Op::makeParamLoad(Float4, m_clipping_function, PositionParam));

  for (uint32t i = 0U; i < kMaxClipPlanes; i++) {
    const SsaDef Plane =
      builder.add(Op::makeInputLoad(Float4, Input, builder.makeConstant(kFirstPlane + i)));
    const SsaDef Distance = builder.add(makeFDot(Float, Position, Plane));
    const SsaDef Enabled =
      builder.add(Op::makeULt(Type(ScalarType::kBool), builder.makeConstant(i), Count));

    m_io_map.emitClipPlaneStore(
      builder,
      i,
      builder.add(Op::makeSelect(Float, Enabled, Distance, builder.makeConstant(0.0F))));
  }

  builder.add(Op::makeFunctionEnd());
}

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK
