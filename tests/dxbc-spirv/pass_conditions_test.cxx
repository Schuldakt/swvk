/// @file pass_conditions_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the optimization of boolean conditions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/conditions.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

/// @brief A function with an opaque integer, to which a test adds a condition
class ConditionShader {
  public:
    ConditionShader() {
      const Type   Uint(ScalarType::kU32);

      const SsaDef Function = m_builder.add(Op::makeFunction(Type()));
      const SsaDef Entry    = m_builder.add(Op::makeEntryPoint(Function, ShaderStage::kPixel));
      const SsaDef Input =
        m_builder.add(Op::makeDclInput(Uint, Entry, 0U, 0U, InterpolationMode::kFlat));

      m_builder.add(Op::makeLabel());
      m_value = m_builder.add(Op::makeInputLoad(Uint, Input, SsaDef()));
    }

    [[nodiscard]] auto builder() -> Builder& { return m_builder; }
    [[nodiscard]] auto value() const -> SsaDef { return m_value; }

    /// @brief Adds a comparison of the integer with a constant
    auto compare(OpCode opCode, uint32t constant) -> SsaDef {
      return m_builder.add(
        Op(opCode, Type(ScalarType::kBool)).addOperands(m_value, m_builder.makeConstant(constant)));
    }

    /// @brief Adds a boolean and, or an or
    auto combine(OpCode opCode, SsaDef a, SsaDef b) -> SsaDef {
      return m_builder.add(Op(opCode, Type(ScalarType::kBool)).addOperands(a, b));
    }

    /// @brief Uses a value and runs the pass
    /// @returns Whether the pass made progress
    auto run(SsaDef result) -> bool {
      const Type ResultType = m_builder.getOp(result).getType();
      m_use                 = m_builder.add(Op::makeDrain(ResultType, result));
      m_builder.add(Op::makeReturn());
      m_builder.add(Op::makeFunctionEnd());
      return ConditionPass::runPass(m_builder);
    }

    /// @returns The value after the pass
    [[nodiscard]] auto result() const -> const Op& { return m_builder.getOpForOperand(m_use, 0U); }

  private:
    Builder m_builder;
    SsaDef  m_value;
    SsaDef  m_use;
};

void checkContradiction(test::Checker& checker) {
  ConditionShader shader;
  Builder&        builder  = shader.builder();

  const Op&       isOne    = builder.getOp(shader.compare(OpCode::kIEq, 1U));
  const Op&       isTwo    = builder.getOp(shader.compare(OpCode::kIEq, 2U));
  const Op&       isNotOne = builder.getOp(shader.compare(OpCode::kINe, 1U));

  checker.check(!ConditionPass::evaluateBooleanAnd(builder, isOne, isTwo),
                "a value cannot equal two constants");
  checker.check(!ConditionPass::evaluateBooleanAnd(builder, isOne, isNotOne),
                "a value cannot be equal and not equal");
  checker.check(ConditionPass::evaluateBooleanAnd(builder, isTwo, isNotOne),
                "other conditions can be true at the same time");
}

void checkSelect(test::Checker& checker) {
  ConditionShader shader;
  Builder&        builder = shader.builder();
  const Type      Uint    = Type(ScalarType::kU32);

  // x == 1 ? (x == 2 ? 3 : 4) : 0
  const SsaDef Condition  = shader.compare(OpCode::kIEq, 1U);
  const SsaDef Inner      = builder.add(Op::makeSelect(
    Uint, shader.compare(OpCode::kIEq, 2U), builder.makeConstant(3U), builder.makeConstant(4U)));
  const SsaDef Zero       = builder.makeConstant(0U);

  checker.check(shader.run(builder.add(Op::makeSelect(Uint, Condition, Inner, Zero))),
                "nested select is simplified");
  checker.check(
    shader.result().isEquivalent(Op::makeSelect(Uint, Condition, builder.makeConstant(4U), Zero)),
    "inner condition is false if the outer one is true");
}

void checkDuplicateOperands(test::Checker& checker) {
  ConditionShader shader;

  // Only one of the two may be replaced
  const SsaDef A = shader.compare(OpCode::kINe, 0U);
  const SsaDef B = shader.compare(OpCode::kINe, 0U);
  checker.check(!shader.run(shader.combine(OpCode::kBAnd, A, B)) || !shader.result().isConstant(),
                "a condition does not disappear with its duplicate");
}

void checkRanges(test::Checker& checker) {
  constexpr uint32t kLast = 5U;

  ConditionShader   shader;
  Builder&          builder = shader.builder();
  const Type        Bool(ScalarType::kBool);

  SsaDef            condition = shader.compare(OpCode::kIEq, 1U);

  for (uint32t i = 2U; i <= kLast; i++) {
    condition = shader.combine(OpCode::kBOr, condition, shader.compare(OpCode::kIEq, i));
  }

  checker.check(shader.run(condition), "chain of comparisons is merged");

  const Op& range = shader.result();
  checker.check(range.getOpCode() == OpCode::kBAnd, "a range has two bounds");
  checker.check(builder.getOpForOperand(range, 0U).isEquivalent(
                  Op::makeUGe(Bool, shader.value(), builder.makeConstant(1U))),
                "lower bound");
  checker.check(builder.getOpForOperand(range, 1U).isEquivalent(
                  Op::makeULt(Bool, shader.value(), builder.makeConstant(kLast + 1U))),
                "upper bound");
}

void checkEmptyRange(test::Checker& checker) {
  ConditionShader shader;

  // x < 0 is never true and must not turn into a range of all numbers
  const SsaDef Condition = shader.combine(OpCode::kBOr,
                                          shader.combine(OpCode::kBOr,
                                                         shader.compare(OpCode::kULt, 0U),
                                                         shader.compare(OpCode::kIEq, 1U)),
                                          shader.compare(OpCode::kIEq, 2U));

  shader.run(Condition);

  bool found = false;

  for (const SsaDef Def : test::findAll(shader.builder(), OpCode::kULt)) {
    found = found || shader.builder().getOpForOperand(Def, 1U).getOperand(0U).as<uint32t>() == 3U;
  }

  checker.check(found, "the upper bound of the other comparisons remains");
}

void run(test::Checker& checker) {
  checkContradiction(checker);
  checkSelect(checker);
  checkDuplicateOperands(checker);
  checkRanges(checker);
  checkEmptyRange(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
