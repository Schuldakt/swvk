/// @file arithmetic_functions.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Builds the functions that arithmetic instructions are lowered to
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cassert>
#include <limits>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_lowering.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/util/bit.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

// The order in which these functions add instructions is the one that upstream has when it is
// compiled for Windows, where arguments are evaluated from right to left.

/// Not the exact number, but the one that the approximation was made with, 3.14159265359
constexpr double kPi               = 314159265359.0 / 1.0e11;

// Layout of float types
constexpr uint32t kF16ExpBits      = 5U;
constexpr uint32t kF16MantissaBits = 10U;
constexpr uint32t kF32ExpBits      = 8U;
constexpr uint32t kF32MantissaBits = 23U;
constexpr uint32t kF64ExpBits      = 11U;
constexpr uint32t kF64MantissaBits = 52U;

/// @returns Factor for a power of x in the Taylor series of sin(x * pi / 4)
consteval auto sinCosTaylorFactor(uint32t power) -> float {
  constexpr double kScale = 0.25;
  double           result = 1.0;

  for (uint32t i = 1U; i <= power; i++) {
    result *= kPi * kScale / static_cast<double>(i);
  }

  return static_cast<float>(result);
}

/// @returns Bits of an integer that is converted to a float type, rounding towards zero
auto convertIntToFloat(ScalarType type, uint64t value, bool isSigned) -> uint64t {
  const auto Signed = static_cast<int64t>(value);

  switch (type) {
    case ScalarType::kF16:
      assert(isSigned);
      return util::convertSintToFloatRtz<uint16t, kF16ExpBits, kF16MantissaBits>(Signed);

    case ScalarType::kF32:
      return isSigned ? util::convertSintToFloatRtz<uint32t, kF32ExpBits, kF32MantissaBits>(Signed)
                      : util::convertUintToFloatRtz<uint32t, kF32ExpBits, kF32MantissaBits>(value);

    case ScalarType::kF64:
      return isSigned ? util::convertSintToFloatRtz<uint64t, kF64ExpBits, kF64MantissaBits>(Signed)
                      : util::convertUintToFloatRtz<uint64t, kF64ExpBits, kF64MantissaBits>(value);

    default: break;
  }

  assert(false);
  return 0U;
}

/// @brief Bits of the smallest and largest value of a type
struct ValueRange {
    uint64t min = 0U;
    uint64t max = 0U;
};

/// @returns Range of an integer type. Signed numbers are extended to 64 bits.
auto getIntRange(BasicType type) -> ValueRange {
  const uint32t Bits = bitWidth(type.getBaseType());
  assert(Bits != 0U);

  return type.isSignedIntType() ? ValueRange{.min = ~util::lowBits<uint64t>(Bits - 1U),
                                             .max = util::lowBits<uint64t>(Bits - 1U)}
                                : ValueRange{.min = 0U, .max = util::lowBits<uint64t>(Bits)};
}

/// @returns Range of the numbers of a float type that can be converted to an integer type
auto getFloatRange(ScalarType srcType, ScalarType dstType) -> ValueRange {
  const bool       bSigned = BasicType(dstType).isSignedIntType();
  const ValueRange Range   = getIntRange(BasicType(dstType));

  // F16 is special because it is the only floating point type with a lower dynamic range than
  // integer types
  if (srcType == ScalarType::kF16 && dstType != ScalarType::kI16) {
    return {.min = bSigned ? Float16::minValue().data : uint64t{0U},
            .max = Float16::maxValue().data};
  }

  return {.min = convertIntToFloat(srcType, Range.min, bSigned),
          .max = convertIntToFloat(srcType, Range.max, bSigned)};
}

/// @returns A string that starts with a prefix, followed by any number of values
template <typename... Args>
auto makeName(dakt::string_view prefix, const Args&... args) -> dakt::string {
  dakt::ostringstream stream;
  stream << prefix;
  (stream << ... << args);
  return stream.str();
}

} // namespace

auto ArithmeticLowering::buildUDiv(const FunctionKey& key) -> SsaDef {
  // Division by 0 is fully undefined behavior in our target IRs, and some drivers will optimize any
  // trivial checks for the divisor being zero if we don't wrap it in control flow or otherwise
  // ensure that the divisor itself cannot be 0.
  //
  // Go for the control flow approach here; NIR will deal with it on Mesa.
  const Type        ArgType(key.argType);
  const BasicType   VectorType(key.argType.getBaseType(), 2U);
  const Type        ResultType(VectorType);

  const dakt::array Declared = {
   Param{.name = "a", .type = key.argType},
   Param{.name = "b", .type = key.argType}
  };
  const Defs   Params    = declareParams(Declared);
  const SsaDef Function  = beginFunction(ResultType, makeName("udiv_", key.argType), Params);
  const SsaDef Header    = m_builder->getNext(Function);
  const Defs   Args      = loadParams(Function, Params);

  // If b is non-zero, compute a / b and a % b, otherwise return (-1, -1)
  const SsaDef Zero      = m_builder->makeConstantZero(ArgType);
  const SsaDef IsNonZero = m_builder->add(Op::makeINe(Type(ScalarType::kBool), Args[1U], Zero));

  const SsaDef IfValid   = m_builder->add(Op::makeLabel());
  const SsaDef Mod       = m_builder->add(Op::makeUMod(ArgType, Args[0U], Args[1U]));
  const SsaDef Div       = m_builder->add(Op::makeUDiv(ArgType, Args[0U], Args[1U]));
  const SsaDef Result    = m_builder->add(Op::makeCompositeConstruct(ResultType, Div, Mod));
  m_builder->add(Op::makeReturn(ResultType, Result));

  const SsaDef IfZero = m_builder->add(Op::makeLabel());
  m_builder->add(Op::makeReturn(ResultType, makeTypedConstant(*m_builder, VectorType, -1)));

  const SsaDef IfMerge = m_builder->add(Op::makeLabel());
  m_builder->addBefore(IfValid, Op::makeBranchConditional(IsNonZero, IfValid, IfZero));
  m_builder->rewriteOp(Header, Op::makeLabelSelection(IfMerge));

  m_builder->add(Op::makeUnreachable());
  m_builder->add(Op::makeFunctionEnd());
  return Function;
}

auto ArithmeticLowering::buildSinCos(const FunctionKey& /*key*/) -> SsaDef {
  const Type        Bool(ScalarType::kBool);
  const Type        Uint(ScalarType::kU32);
  const Type        Float(ScalarType::kF32);
  const Type        ResultType(ScalarType::kF32, 2U);

  const dakt::array Declared = {
   Param{.name = "x", .type = BasicType(ScalarType::kF32)}
  };
  const Defs   Params      = declareParams(Declared);
  const SsaDef Function    = beginFunction(ResultType, "sincos", Params);
  const SsaDef X           = loadParams(Function, Params).front();

  // Almost everything operates on values between 0 and 1 here, but may be NaN
  const OpFlags NoSz       = OpFlag::kNoSz;
  const OpFlags NoInf      = OpFlag::kNoInf;
  const OpFlags NoInfSz    = OpFlag::kNoInf | OpFlag::kNoSz;
  const OpFlags Common     = NoInfSz | OpFlag::kPrecise;

  // Normalize input to multiple of pi / 4
  constexpr auto kScale    = static_cast<float>(4.0 / kPi);
  const SsaDef   Scale     = m_builder->makeConstant(kScale);
  const SsaDef   Abs       = emit(OpCode::kFAbs, Float, NoSz, X);
  const SsaDef   Norm      = emit(OpCode::kFMul, Float, NoSz | OpFlag::kPrecise, Abs, Scale);

  const SsaDef   Fract     = emit(OpCode::kFFract, Float, NoSz, Norm);
  const SsaDef   Int       = emit(OpCode::kConvertFtoI, Uint, OpFlags(), Norm);

  // Mirror input along x axis as necessary
  const SsaDef UintZero    = m_builder->makeConstant(0U);
  const SsaDef UintOne     = m_builder->makeConstant(1U);
  const SsaDef Odd         = emit(OpCode::kIAnd, Uint, OpFlags(), Int, UintOne);
  const SsaDef Mirror      = emit(OpCode::kINe, Bool, OpFlags(), Odd, UintZero);
  const SsaDef One         = m_builder->makeConstant(1.0F);
  const SsaDef Mirrored    = emit(OpCode::kFSub, Float, Common, One, Fract);
  const SsaDef X1          = emit(OpCode::kSelect, Float, NoInfSz, Mirror, Mirrored, Fract);

  // Compute Taylor series for fractional part
  const SsaDef    X2       = emit(OpCode::kFMul, Float, Common, X1, X1);
  const SsaDef    X4       = emit(OpCode::kFMul, Float, Common, X2, X2);
  const SsaDef    X6       = emit(OpCode::kFMul, Float, Common, X4, X2);

  constexpr float kFactor1 = sinCosTaylorFactor(1U);
  constexpr float kFactor3 = -sinCosTaylorFactor(3U);
  constexpr float kFactor5 = sinCosTaylorFactor(5U);
  constexpr float kFactor7 = -sinCosTaylorFactor(7U);

  SsaDef taylor = emit(OpCode::kFMul, Float, Common, X6, m_builder->makeConstant(kFactor7));
  taylor        = emit(OpCode::kFMad, Float, Common, X4, m_builder->makeConstant(kFactor5), taylor);
  taylor        = emit(OpCode::kFMad, Float, Common, X2, m_builder->makeConstant(kFactor3), taylor);
  taylor        = emit(OpCode::kFAdd, Float, Common, m_builder->makeConstant(kFactor1), taylor);
  taylor        = emit(OpCode::kFMul, Float, Common, taylor, X1);

  // Compute co-function based on sin^2 + cos^2 = 1. This fma result is always greater than 0, so
  // the sqrt trick is safe.
  const SsaDef NegTaylor  = emit(OpCode::kFNeg, Float, NoInfSz, taylor);
  const SsaDef Square     = emit(OpCode::kFMad, Float, Common, NegTaylor, taylor, One);
  const SsaDef Rsq        = emit(OpCode::kFRsq, Float, Common, Square);
  const SsaDef CoFunc     = emit(OpCode::kFMul, Float, Common, Square, Rsq);

  // Determine whether the Taylor series was used for sine or cosine and assign the correct result
  const SsaDef UintTwo    = m_builder->makeConstant(2U);
  const SsaDef IntPlus1   = emit(OpCode::kIAdd, Uint, OpFlags(), Int, UintOne);
  const SsaDef CosBit     = emit(OpCode::kIAnd, Uint, OpFlags(), IntPlus1, UintTwo);
  const SsaDef IsSin      = emit(OpCode::kIEq, Bool, OpFlags(), CosBit, UintZero);
  const SsaDef AbsSin     = emit(OpCode::kSelect, Float, NoInfSz, IsSin, taylor, CoFunc);
  const SsaDef AbsCos     = emit(OpCode::kSelect, Float, NoInfSz, IsSin, CoFunc, taylor);

  // Determine whether sine is negative. Interpret the input as a signed integer in order to
  // propagate signed zeroes properly.
  const SsaDef IntZero    = m_builder->makeConstant(0);
  const SsaDef Bits       = emit(OpCode::kCast, Type(ScalarType::kI32), OpFlags(), X);
  const SsaDef IsInputNeg = emit(OpCode::kSLt, Bool, OpFlags(), Bits, IntZero);
  const SsaDef UintFour   = m_builder->makeConstant(4U);
  const SsaDef SinBit     = emit(OpCode::kIAnd, Uint, OpFlags(), Int, UintFour);
  const SsaDef IsLower    = emit(OpCode::kINe, Bool, OpFlags(), SinBit, UintZero);
  const SsaDef IsSinNeg   = emit(OpCode::kBNe, Bool, OpFlags(), IsLower, IsInputNeg);

  // Determine whether cosine is negative
  const SsaDef IntPlus2   = emit(OpCode::kIAdd, Uint, OpFlags(), Int, UintTwo);
  const SsaDef NegBit     = emit(OpCode::kIAnd, Uint, OpFlags(), IntPlus2, UintFour);
  const SsaDef IsCosNeg   = emit(OpCode::kINe, Bool, OpFlags(), NegBit, UintZero);

  const SsaDef NegSin     = emit(OpCode::kFNeg, Float, NoInf, AbsSin);
  const SsaDef Sin        = emit(OpCode::kSelect, Float, NoInf, IsSinNeg, NegSin, AbsSin);
  const SsaDef NegCos     = emit(OpCode::kFNeg, Float, NoInf, AbsCos);
  const SsaDef Cos        = emit(OpCode::kSelect, Float, NoInf, IsCosNeg, NegCos, AbsCos);

  endFunction(ResultType, m_builder->add(Op::makeCompositeConstruct(ResultType, Sin, Cos)));
  return Function;
}

auto ArithmeticLowering::buildDot(const FunctionKey& key) -> SsaDef {
  const bool bLegacy = key.opCode == OpCode::kFDotLegacy || key.opCode == OpCode::kFDotAddLegacy;
  const bool bDotAdd = key.opCode == OpCode::kFDotAdd || key.opCode == OpCode::kFDotAddLegacy;

  const Type ResultType(key.resultType);
  const auto ComponentType = key.argType.getBaseType();

  // dp4add_f32_f16_legacy
  dakt::string name =
    makeName("dp", key.argType.getVectorSize(), bDotAdd ? "add" : "", '_', key.resultType);

  if (key.resultType != ComponentType) {
    name += makeName("_", ComponentType);
  }

  if (bLegacy) {
    name += "_legacy";
  }

  // Upstream declares a third parameter that nothing uses. Without it, all definitions after the
  // function would have different numbers.
  const dakt::array Declared = {
   Param{.name = "a", .type = key.argType},
   Param{.name = "b", .type = key.argType},
   Param{ .name = "", .type = key.argType}
  };
  const dakt::array Accumulator = {
   Param{.name = "c", .type = BasicType(key.resultType)}
  };

  Defs params = declareParams(Declared);
  params.pop_back();

  if (bDotAdd) {
    params.push_back(declareParams(Accumulator).front());
  }

  const SsaDef  Function = beginFunction(ResultType, name, params);
  const Defs    Args     = loadParams(Function, params);
  const Factors Vectors  = {.a = Args[0U], .b = Args[1U]};

  SsaDef        result   = bDotAdd ? Args[2U] : SsaDef();

  for (uint32t i = 0U; i < key.argType.getVectorSize(); i++) {
    result = emitDotComponent(key, Vectors, i, result);
  }

  endFunction(ResultType, result);
  return Function;
}

auto ArithmeticLowering::emitDotComponent(const FunctionKey& key,
                                          Factors            vectors,
                                          uint32t            index,
                                          SsaDef             sum) -> SsaDef {
  const Type   ResultType(key.resultType);
  const Type   ComponentType(key.argType.getBaseType());

  const SsaDef Index   = m_builder->makeConstant(index);
  Factors      factors = {
   .a = m_builder->add(Op::makeCompositeExtract(ComponentType, vectors.a, Index)),
   .b = m_builder->add(Op::makeCompositeExtract(ComponentType, vectors.b, Index)),
  };

  OpCode mulOp = OpCode::kFMul;
  OpCode madOp = OpCode::kFMad;

  if (key.opCode == OpCode::kFDotLegacy || key.opCode == OpCode::kFDotAddLegacy) {
    if (m_options.lowerMulLegacy) {
      factors = emitLegacyFactors(BasicType(key.resultType), factors.a, factors.b);
    } else {
      mulOp = OpCode::kFMulLegacy;
      madOp = OpCode::kFMadLegacy;
    }
  }

  // Mark the multiply-add chain as precise so that compilers don't screw around with it, otherwise
  // we run into rendering issues in e.g. Trails through Daybreak.
  return sum ? emit(madOp, ResultType, OpFlag::kPrecise, factors.a, factors.b, sum)
             : emit(mulOp, ResultType, OpFlag::kPrecise, factors.a, factors.b);
}

auto ArithmeticLowering::emitLegacyFactors(BasicType type, SsaDef a, SsaDef b) -> Factors {
  const Type   Bool(ScalarType::kBool);
  const Type   Scalar(type.getBaseType());
  const SsaDef Zero = m_builder->makeConstantZero(Scalar);

  // Need to scalarize the zero check and select
  Op compositeA(OpCode::kCompositeConstruct, Type(type));
  Op compositeB(OpCode::kCompositeConstruct, Type(type));

  for (uint32t i = 0U; i < type.getVectorSize(); i++) {
    SsaDef scalarA = a;
    SsaDef scalarB = b;

    if (type.isVector()) {
      const SsaDef Index = m_builder->makeConstant(i);
      scalarA            = m_builder->add(Op::makeCompositeExtract(Scalar, a, Index));
      scalarB            = m_builder->add(Op::makeCompositeExtract(Scalar, b, Index));
    }

    const SsaDef IsZeroA = m_builder->add(Op::makeFEq(Bool, scalarA, Zero));
    const SsaDef IsZeroB = m_builder->add(Op::makeFEq(Bool, scalarB, Zero));

    compositeA.addOperand(m_builder->add(Op::makeSelect(Scalar, IsZeroB, Zero, scalarA)));
    compositeB.addOperand(m_builder->add(Op::makeSelect(Scalar, IsZeroA, Zero, scalarB)));
  }

  if (type.isScalar()) {
    return {.a = compositeA.getOperand(0U).as<SsaDef>(),
            .b = compositeB.getOperand(0U).as<SsaDef>()};
  }

  const SsaDef VectorA = m_builder->add(dakt::move(compositeA));
  const SsaDef VectorB = m_builder->add(dakt::move(compositeB));
  return {.a = VectorA, .b = VectorB};
}

auto ArithmeticLowering::buildMulLegacy(const FunctionKey& key) -> SsaDef {
  const Type        ResultType(key.argType);
  const bool        bMad     = key.opCode == OpCode::kFMadLegacy;

  const dakt::array Declared = {
   Param{.name = "a", .type = key.argType},
   Param{.name = "b", .type = key.argType}
  };
  const dakt::array Accumulator = {
   Param{.name = "c", .type = key.argType}
  };

  Defs params = declareParams(Declared);

  if (bMad) {
    params.push_back(declareParams(Accumulator).front());
  }

  const SsaDef Function =
    beginFunction(ResultType, makeName(bMad ? "mad_legacy_" : "mul_legacy_", key.argType), params);
  const Defs    Args   = loadParams(Function, params);
  const Factors Legacy = emitLegacyFactors(key.argType, Args[0U], Args[1U]);

  endFunction(ResultType,
              m_builder->add(bMad ? Op::makeFMad(ResultType, Legacy.a, Legacy.b, Args[2U])
                                  : Op::makeFMul(ResultType, Legacy.a, Legacy.b)));
  return Function;
}

auto ArithmeticLowering::buildPowLegacy(const FunctionKey& key) -> SsaDef {
  assert(key.argType.isScalar());

  const Type        ResultType(key.argType);
  const dakt::array Declared = {
   Param{.name = "a", .type = key.argType},
   Param{.name = "b", .type = key.argType}
  };
  const Defs    Params   = declareParams(Declared);
  const SsaDef  Function = beginFunction(ResultType, makeName("pow_legacy_", key.argType), Params);
  const Defs    Args     = loadParams(Function, Params);

  const SsaDef  Log      = m_builder->add(Op::makeFLog2(ResultType, Args[0U]));
  const Factors Legacy   = emitLegacyFactors(key.argType, Args[1U], Log);
  const SsaDef  Product  = m_builder->add(Op::makeFMul(ResultType, Legacy.a, Legacy.b));

  endFunction(ResultType, m_builder->add(Op::makeFExp2(ResultType, Product)));
  return Function;
}

auto ArithmeticLowering::buildLog2Legacy(const FunctionKey& key) -> SsaDef {
  assert(key.argType.isScalar());

  const Type        ResultType(key.argType);
  const dakt::array Declared = {
   Param{.name = "a", .type = key.argType}
  };
  const Defs   Params   = declareParams(Declared);
  const SsaDef Function = beginFunction(ResultType, makeName("log2_legacy_", key.argType), Params);

  // Apparently we're supposed to return -FLT_MAX in case the input is 0, but propagate NaN.
  SsaDef max;

  switch (key.argType.getBaseType()) {
    case ScalarType::kF16: max = m_builder->makeConstant(Float16::maxValue()); break;
    case ScalarType::kF32: max = m_builder->makeConstant(dakt::numeric_limits<float>::max()); break;
    case ScalarType::kF64:
      max = m_builder->makeConstant(dakt::numeric_limits<double>::max());
      break;
    default: assert(false); break;
  }

  const SsaDef Min  = m_builder->add(Op::makeFNeg(ResultType, max));
  const SsaDef Arg  = loadParams(Function, Params).front();
  const SsaDef Abs  = m_builder->add(Op::makeFAbs(ResultType, Arg));
  const SsaDef Zero = m_builder->makeConstantZero(ResultType);
  const SsaDef Cond = m_builder->add(Op::makeFNe(Type(ScalarType::kBool), Abs, Zero));
  const SsaDef Log  = m_builder->add(Op::makeFLog2(ResultType, Abs));

  endFunction(ResultType, m_builder->add(Op::makeSelect(ResultType, Cond, Log, Min)));
  return Function;
}

auto ArithmeticLowering::buildConvertFtoI(const FunctionKey& key) -> SsaDef {
  const ScalarType  SrcScalar = key.argType.getBaseType();
  const ScalarType  DstScalar = key.resultType;
  const Type        Bool(ScalarType::kBool);
  const Type        SrcType(SrcScalar);
  const Type        DstType(DstScalar);

  const dakt::array Declared = {
   Param{.name = "v", .type = key.argType}
  };
  const Defs   Params = declareParams(Declared);
  const SsaDef Function =
    beginFunction(DstType, makeName("cvt_", SrcScalar, '_', DstScalar), Params);

  // Determine integer range of values that the destination type supports, and the corresponding
  // bounds as floating point values
  const ValueRange IntRange   = getIntRange(BasicType(DstScalar));
  const ValueRange FloatRange = getFloatRange(SrcScalar, DstScalar);

  // Load parameter and perform basic range checking
  const SsaDef Value          = loadParams(Function, Params).front();
  const SsaDef IsAbove =
    m_builder->add(Op::makeFGt(Bool, Value, makeRawConstant(SrcScalar, FloatRange.max)));

  if (BasicType(DstScalar).isUnsignedIntType()) {
    // Max will implicitly flush NaN to 0
    const SsaDef Positive =
      m_builder->add(Op::makeFMax(SrcType, Value, makeRawConstant(SrcScalar, 0U)));
    const SsaDef Int    = m_builder->add(Op::makeConvertFtoI(DstType, Positive));
    const SsaDef Result = m_builder->add(
      Op::makeSelect(DstType, IsAbove, makeRawConstant(DstScalar, IntRange.max), Int));

    endFunction(DstType, Result);
    return Function;
  }

  // Need to handle every possible case separately
  const SsaDef IsBelow =
    m_builder->add(Op::makeFLt(Bool, Value, makeRawConstant(SrcScalar, FloatRange.min)));
  const SsaDef IsNan  = m_builder->add(Op::makeFIsNan(Bool, Value));

  SsaDef       result = m_builder->add(Op::makeConvertFtoI(DstType, Value));
  result              = m_builder->add(
    Op::makeSelect(DstType, IsAbove, makeRawConstant(DstScalar, IntRange.max), result));
  result = m_builder->add(
    Op::makeSelect(DstType, IsBelow, makeRawConstant(DstScalar, IntRange.min), result));
  result = m_builder->add(Op::makeSelect(DstType, IsNan, makeRawConstant(DstScalar, 0U), result));

  endFunction(DstType, result);
  return Function;
}

auto ArithmeticLowering::buildConvertItoF(const FunctionKey& key) -> SsaDef {
  const ScalarType  SrcScalar = key.argType.getBaseType();
  const Type        DstType(key.resultType);

  const dakt::array Declared = {
   Param{.name = "v", .type = key.argType}
  };
  const Defs   Params = declareParams(Declared);
  const SsaDef Function =
    beginFunction(DstType, makeName("cvt_", SrcScalar, '_', key.resultType), Params);

  // Nvidia is broken as of 580.76.05 and will treat unsigned inputs as signed with our code for
  // some reason. Cast to the next largest integer type to work around the issue.
  SsaDef value = loadParams(Function, Params).front();

  if (SrcScalar == ScalarType::kU32) {
    value = m_builder->add(Op::makeConvertItoI(Type(ScalarType::kU64), value));
  } else if (SrcScalar == ScalarType::kU16) {
    value = m_builder->add(Op::makeConvertItoI(Type(ScalarType::kU32), value));
  }

  endFunction(DstType, m_builder->add(Op::makeConvertItoF(DstType, value)));
  return Function;
}

auto ArithmeticLowering::buildF32ToF16(const FunctionKey& /*key*/) -> SsaDef {
  constexpr float   kF16Max = 65504.0F;

  const Type        Bool(ScalarType::kBool);
  const Type        Uint(ScalarType::kU32);
  const Type        Float(ScalarType::kF32);
  const BasicType   VectorType(ScalarType::kF32, 2U);

  const dakt::array Declared = {
   Param{.name = "v", .type = VectorType}
  };
  const Defs   Params   = declareParams(Declared);
  const SsaDef Function = beginFunction(Uint, "f32_to_f16", Params);

  // f32tof16 requires round-to-zero semantics, but we have no way to guarantee that. At least
  // ensure that only infinity inputs will result in infinity output.
  const SsaDef Vector   = loadParams(Function, Params).front();
  const SsaDef FloatMax = m_builder->makeConstant(dakt::numeric_limits<float>::max());
  Op           compositeOp(OpCode::kCompositeConstruct, Type(VectorType));

  for (uint32t i = 0U; i < 2U; i++) {
    const SsaDef Index    = m_builder->makeConstant(i);
    const SsaDef Scalar   = m_builder->add(Op::makeCompositeExtract(Float, Vector, Index));

    // This check implicitly fails for NaN inputs as well
    const SsaDef Abs      = m_builder->add(Op::makeFAbs(Float, Scalar));
    const SsaDef IsFinite = m_builder->add(Op::makeFLe(Bool, Abs, FloatMax));
    const SsaDef Hi       = m_builder->makeConstant(kF16Max);
    const SsaDef Lo       = m_builder->makeConstant(-kF16Max);
    const SsaDef Clamped  = m_builder->add(Op::makeFClamp(Float, Scalar, Lo, Hi));

    compositeOp.addOperand(m_builder->add(Op::makeSelect(Float, IsFinite, Clamped, Scalar)));
  }

  const SsaDef Input = m_builder->add(dakt::move(compositeOp));
  endFunction(Uint, m_builder->add(Op::makeConvertF32toPackedF16(Uint, Input)));
  return Function;
}

auto ArithmeticLowering::buildMsad(const FunctionKey& /*key*/) -> SsaDef {
  const Type        Bool(ScalarType::kBool);
  const Type        Uint(ScalarType::kU32);
  const BasicType   ArgType(ScalarType::kU32);

  const dakt::array Declared = {
   Param{  .name = "ref", .type = ArgType},
   Param{  .name = "src", .type = ArgType},
   Param{.name = "accum", .type = ArgType}
  };
  const Defs   Params   = declareParams(Declared);
  const SsaDef Function = beginFunction(Uint, "msad", Params);
  const Defs   Args     = loadParams(Function, Params);

  SsaDef       accum    = Args[2U];

  for (uint32t i = 0U; i < sizeof(uint32t); i++) {
    const SsaDef Count     = m_builder->makeConstant(bit::kBitsPerByte);
    const SsaDef Offset    = m_builder->makeConstant(bit::kBitsPerByte * i);
    const SsaDef RefByte   = m_builder->add(Op::makeUBitExtract(Uint, Args[0U], Offset, Count));
    const SsaDef SrcByte   = m_builder->add(Op::makeUBitExtract(Uint, Args[1U], Offset, Count));

    const SsaDef Min       = m_builder->add(Op::makeUMin(Uint, RefByte, SrcByte));
    const SsaDef Max       = m_builder->add(Op::makeUMax(Uint, RefByte, SrcByte));
    const SsaDef AbsDiff   = m_builder->add(Op::makeISub(Uint, Max, Min));

    // Bytes that are zero in the reference are ignored
    const SsaDef Zero      = m_builder->makeConstant(0U);
    const SsaDef IsNonZero = m_builder->add(Op::makeINe(Bool, RefByte, Zero));
    const SsaDef Diff      = m_builder->add(Op::makeSelect(Uint, IsNonZero, AbsDiff, Zero));

    accum                  = m_builder->add(Op::makeIAdd(Uint, accum, Diff));
  }

  endFunction(Uint, accum);
  return Function;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
