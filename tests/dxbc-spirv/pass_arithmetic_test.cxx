/// @file pass_arithmetic_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks constant folding, and the simplification and lowering of arithmetic
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <limits>
#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

/// @brief A function to which a test adds one expression
class ArithmeticShader {
  public:
    ArithmeticShader() {
      const SsaDef Function = m_builder.add(Op::makeFunction(Type()));
      m_entry               = m_builder.add(Op::makeEntryPoint(Function, ShaderStage::kPixel));
      m_builder.add(Op::makeLabel());
    }

    [[nodiscard]] auto builder() -> Builder& { return m_builder; }

    /// @brief Adds a value that is not known at compile time
    auto input(const Type& type) -> SsaDef {
      const SsaDef Decl =
        m_builder.add(Op::makeDclInput(type, m_entry, m_inputs++, 0U, InterpolationMode::kFlat));
      return m_builder.add(Op::makeInputLoad(type, Decl, SsaDef()));
    }

    /// @brief Uses the expression and ends the function
    void finish(SsaDef value) {
      const Type ResultType = m_builder.getOp(value).getType();
      m_use                 = m_builder.add(Op::makeDrain(ResultType, value));
      m_builder.add(Op::makeReturn());
      m_builder.add(Op::makeFunctionEnd());
    }

    /// @brief Adds an instruction as the expression, and simplifies it
    /// @returns The result
    auto simplify(const Op& op) -> const Op& {
      finish(m_builder.add(op));
      ArithmeticPass::runPass(m_builder, {});
      return result();
    }

    /// @returns The expression after a pass
    [[nodiscard]] auto result() const -> const Op& { return m_builder.getOpForOperand(m_use, 0U); }

  private:
    Builder m_builder;
    SsaDef  m_entry;
    SsaDef  m_use;
    uint32t m_inputs = 0U;
};

/// @brief Checks the result of an instruction with constant operands
template <typename Result, typename... Args>
void checkFold(test::Checker& checker, OpCode opCode, Result expected, Args... args) {
  ArithmeticShader shader;
  Op               op(opCode, Type(BasicType::of<Result>()));
  (op.addOperand(shader.builder().makeConstant(args)), ...);

  checker.check(shader.simplify(op).isEquivalent(Op::makeConstant(expected)), "constant is folded");
}

void checkIntegers(test::Checker& checker) {
  constexpr uint32t kAllOnes    = 0xFFFFFFFFU;
  constexpr uint32t kLargeShift = 33U;
  constexpr int32t  kField      = 0xF0;
  constexpr int32t  kMin        = dakt::numeric_limits<int32t>::min();

  checkFold(checker, OpCode::kIAdd, 1U, kAllOnes, 2U);
  checkFold(checker, OpCode::kINeg, kMin, kMin);
  checkFold(checker, OpCode::kIAbs, kMin, kMin);
  checkFold(checker, OpCode::kIAbs, 3, -3);

  // Shifts only use the lowest five bits
  checkFold(checker, OpCode::kIShl, 2U, 1U, kLargeShift);
  checkFold(checker, OpCode::kSShr, -1, -4, 4);

  // Division by zero
  checkFold(checker, OpCode::kUDiv, kAllOnes, 1U, 0U);
  checkFold(checker, OpCode::kUMod, kAllOnes, 1U, 0U);

  checkFold(checker, OpCode::kSBitExtract, -1, kField, 4, 4);
  checkFold(checker, OpCode::kSClamp, 0, -4, 0, 4);
}

void checkFloats(test::Checker& checker) {
  constexpr float kNan      = dakt::numeric_limits<float>::quiet_NaN();
  constexpr float kInfinity = dakt::numeric_limits<float>::infinity();

  checkFold(checker, OpCode::kFNeg, -0.0F, 0.0F);
  checkFold(checker, OpCode::kFAbs, kNan, -kNan);

  checkFold(checker, OpCode::kFEq, true, 0.0F, -0.0F);
  checkFold(checker, OpCode::kFEq, false, kNan, kNan);
  checkFold(checker, OpCode::kFNe, true, kNan, kNan);
  checkFold(checker, OpCode::kFGe, false, kNan, 0.0F);
  checkFold(checker, OpCode::kFLt, true, 0.0F, kInfinity);
  checkFold(checker, OpCode::kFIsNan, true, kNan);
}

void checkSignedZero(test::Checker& checker) {
  const Type Float(ScalarType::kF32);

  {
    ArithmeticShader shader;
    const SsaDef     Value = shader.input(Float);
    const SsaDef     Zero  = shader.builder().makeConstant(-0.0F);
    checker.check(shader.simplify(Op::makeFAdd(Float, Value, Zero)).getDef() == Value,
                  "adding -0 has no effect");
  }

  {
    ArithmeticShader shader;
    const SsaDef     Value = shader.input(Float);
    const SsaDef     Zero  = shader.builder().makeConstant(0.0F);
    checker.check(shader.simplify(Op::makeFAdd(Float, Value, Zero)).getOpCode() == OpCode::kFAdd,
                  "adding 0 changes -0");
  }
}

void checkVectorAdd(test::Checker& checker) {
  const Type       Vector(ScalarType::kF32, 2U);
  ArithmeticShader shader;
  const SsaDef     Value    = shader.input(Vector);
  const SsaDef     Constant = shader.builder().makeConstant(1.0F, -0.0F);

  // Only the last component has no effect
  checker.check(shader.simplify(Op::makeFAdd(Vector, Value, Constant)).getOpCode() == OpCode::kFAdd,
                "a vector that is not zero is still added");
}

void checkSelect(test::Checker& checker) {
  const Type       Uint(ScalarType::kU32);
  ArithmeticShader shader;
  Builder&         builder   = shader.builder();

  const SsaDef     Condition = shader.input(Type(ScalarType::kBool));
  const SsaDef     One       = builder.makeConstant(1U);
  const SsaDef     Two       = builder.makeConstant(2U);
  const SsaDef     Select    = builder.add(Op::makeSelect(Uint, Condition, One, Two));

  const Op&        result    = shader.simplify(Op::makeIAdd(Uint, Select, One));
  checker.check(result.isEquivalent(Op::makeSelect(Uint, Condition, Two, builder.makeConstant(3U))),
                "constants are added to both operands of a select");
}

void checkTrunc(test::Checker& checker) {
  const Type       Bool(ScalarType::kBool);
  const Type       Float(ScalarType::kF32);
  ArithmeticShader shader;
  Builder&         builder = shader.builder();

  // select(fract(x) <= 0 || x >= 0, floor(x), floor(x) + 1)
  const SsaDef X           = shader.input(Float);
  const SsaDef Zero        = builder.makeConstant(0.0F);
  const SsaDef Floor       = builder.add(Op::makeFRound(Float, X, RoundMode::kNegativeInf));
  const SsaDef Next        = builder.add(Op::makeFAdd(Float, Floor, builder.makeConstant(1.0F)));
  const SsaDef Fract       = builder.add(Op::makeFFract(Float, X));
  const SsaDef IsInt       = builder.add(Op::makeFLe(Bool, Fract, Zero));
  const SsaDef IsPos       = builder.add(Op::makeFGe(Bool, X, Zero));
  const SsaDef Cond        = builder.add(Op::makeBOr(Bool, IsInt, IsPos));

  checker.check(shader.simplify(Op::makeSelect(Float, Cond, Floor, Next))
                  .isEquivalent(Op::makeFRound(Float, X, RoundMode::kZero)),
                "trunc is found");
}

void checkMultiplyAdd(test::Checker& checker) {
  const Type       Float(ScalarType::kF32);
  ArithmeticShader shader;
  Builder&         builder = shader.builder();

  const SsaDef     A       = shader.input(Float);
  const SsaDef     B       = shader.input(Float);
  const SsaDef     C       = shader.input(Float);
  shader.finish(builder.add(Op::makeFAdd(Float, C, builder.add(Op::makeFMul(Float, A, B)))));

  ArithmeticPass::runEarlyLoweringPasses(builder, {});
  checker.check(shader.result().isEquivalent(Op::makeFMad(Float, A, B, C)), "fused");
}

void checkInvariance(test::Checker& checker) {
  const Type   Float(ScalarType::kF32);
  Builder      builder;

  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  const SsaDef Entry    = builder.add(Op::makeEntryPoint(Function, ShaderStage::kVertex));
  const SsaDef Input    = builder.add(Op::makeDclInput(Float, Entry, 0U, 0U));
  const SsaDef Output =
    builder.add(Op::makeDclOutput(Float, Entry, 0U, 0U).setFlags(OpFlag::kInvariant));

  builder.add(Op::makeLabel());
  const SsaDef Load  = builder.add(Op::makeInputLoad(Float, Input, SsaDef()));
  const SsaDef Used  = builder.add(Op::makeFSqrt(Float, Load));
  const SsaDef Other = builder.add(Op::makeFRcp(Float, Load));
  builder.add(Op::makeOutputStore(Output, SsaDef(), Used));
  builder.add(Op::makeDrain(Float, Other));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  ArithmeticPass::runPropagateInvariancePass(builder);
  checker.check(builder.getOp(Used).getFlags().test(OpFlag::kInvariant), "used by the output");
  checker.check(!builder.getOp(Other).getFlags().test(OpFlag::kInvariant), "not used by it");
}

/// @brief Checks that late lowering replaces an instruction with a call of a named function
void checkCall(test::Checker& checker, const Op& op, ScalarType argType, dakt::string_view name) {
  ArithmeticShader shader;
  Builder&         builder = shader.builder();
  Op               lowered = op;

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    lowered.setOperand(i, shader.input(Type(argType)));
  }

  shader.finish(builder.add(lowered));
  ArithmeticPass::runLateLoweringPasses(builder, {});

  const Op& call  = shader.result();
  bool      found = false;

  for (const SsaDef Def : test::findAll(builder, OpCode::kDebugName)) {
    const Op& debugName = builder.getOp(Def);
    found               = found
                          || (debugName.getOperand(0U)
                              == call.getOperand(0U)
                              && debugName.getLiteralString(1U)
                              == name);
  }

  checker.check(call.getOpCode() == OpCode::kFunctionCall && found, name);
}

void checkLowering(test::Checker& checker) {
  const SsaDef None;
  const Type   Float(ScalarType::kF32);

  checkCall(checker, Op::makeFMulLegacy(Float, None, None), ScalarType::kF32, "mul_legacy_f32");
  checkCall(checker, Op::makeFPowLegacy(Float, None, None), ScalarType::kF32, "pow_legacy_f32");
  checkCall(
    checker, Op::makeConvertFtoI(Type(ScalarType::kI32), None), ScalarType::kF32, "cvt_f32_i32");
}

void run(test::Checker& checker) {
  checkIntegers(checker);
  checkFloats(checker);
  checkSignedZero(checker);
  checkVectorAdd(checker);
  checkSelect(checker);
  checkTrunc(checker);
  checkMultiplyAdd(checker);
  checkInvariance(checker);
  checkLowering(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
