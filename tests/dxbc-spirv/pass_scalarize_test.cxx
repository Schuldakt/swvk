/// @file pass_scalarize_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the scalarization of vector instructions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/scalarize.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

/// @brief Starts the function of a compute shader
/// @returns The entry point
auto beginShader(Builder& builder) -> SsaDef {
  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  const SsaDef Entry    = builder.add(Op::makeEntryPoint(Function, ShaderStage::kCompute));
  builder.add(Op::makeLabel());
  return Entry;
}

void endShader(Builder& builder) {
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());
}

/// @brief Adds a value of a type that is not known at compile time
auto addInput(Builder& builder, SsaDef entry, const Type& type) -> SsaDef {
  const SsaDef Input = builder.add(Op::makeDclInput(type, entry, 0U, 0U));
  return builder.add(Op::makeInputLoad(type, Input, SsaDef()));
}

void checkVectors(test::Checker& checker) {
  Builder      builder;
  const Type   Vector(ScalarType::kF32, 3U);
  const SsaDef Entry = beginShader(builder);
  const SsaDef Value = addInput(builder, Entry, Vector);
  const SsaDef Ones  = builder.makeConstant(1.0F, 1.0F, 1.0F);

  Op           add   = Op::makeFAdd(Vector, Value, Ones);
  add.setFlags(OpFlag::kPrecise);
  const SsaDef Drain = builder.add(Op::makeDrain(Type(), builder.add(add)));
  endShader(builder);

  ScalarizePass::runPass(builder, {});

  const auto Adds = test::findAll(builder, OpCode::kFAdd);
  checker.check(Adds.size() == 3U, "one instruction for each component");

  Op expected = Op::makeCompositeConstruct(Vector);

  for (uint32t i = 0U; i < Adds.size(); i++) {
    const Op& component = builder.getOp(Adds[i]);
    checker.check(component.getType()
                    == ScalarType::kF32
                    && component.getFlags().test(OpFlag::kPrecise)
                    && builder.getOpForOperand(component, 1U).isEquivalent(Op::makeConstant(1.0F))
                    && builder.getOpForOperand(component, 0U)
                         .isEquivalent(Op::makeCompositeExtract(
                           Type(ScalarType::kF32), Value, builder.makeConstant(i))),
                  "operands of a component");
    expected.addOperand(Adds[i]);
  }

  checker.check(builder.getOpForOperand(Drain, 0U).isEquivalent(expected),
                "the results are put together again");
}

void checkSmallVectors(test::Checker& checker) {
  const auto CountAdds = [](uint32t size, bool vectors, bool compare) -> usize {
    Builder      builder;
    const Type   Vector(ScalarType::kF16, size);
    const SsaDef Entry = beginShader(builder);
    const SsaDef Value = addInput(builder, Entry, Vector);
    const Op     Code  = compare ? Op::makeFEq(Type(ScalarType::kBool, size), Value, Value)
                                 : Op::makeFAdd(Vector, Value, Value);
    builder.add(Op::makeDrain(Type(), builder.add(Code)));
    endShader(builder);

    ScalarizePass::runPass(builder, {.subDwordVectors = vectors});
    return test::findAll(builder, Code.getOpCode()).size();
  };

  checker.check(CountAdds(2U, true, false) == 1U, "two 16-bit components stay together");
  checker.check(CountAdds(4U, true, false) == 2U, "four of them are split in half");
  checker.check(CountAdds(3U, true, false) == 2U, "three of them give a vector and a scalar");
  checker.check(CountAdds(2U, false, false) == 2U, "vectors are disabled");
  checker.check(CountAdds(2U, true, true) == 2U, "comparisons are always scalar");
}

void checkPhi(test::Checker& checker) {
  Builder      builder;
  const Type   Vector(ScalarType::kF32, 2U);
  const SsaDef Entry = beginShader(builder);
  const SsaDef Block = test::findFirst(builder, OpCode::kLabel).getDef();
  const SsaDef Value = addInput(builder, Entry, Vector);
  const SsaDef Next  = builder.add(Op::makeLabel());
  builder.addBefore(Next, Op::makeBranch(Next));

  const SsaDef Phi   = builder.add(Op::makePhi(Vector).addPhi(Block, Value));
  const SsaDef Drain = builder.add(Op::makeDrain(Type(), Phi));
  endShader(builder);

  ScalarizePass::runPass(builder, {});

  const auto Phis = test::findAll(builder, OpCode::kPhi);
  checker.check(Phis.size() == 2U && builder.getOp(Phis.front()).getType() == ScalarType::kF32,
                "one phi for each component");
  checker.check(builder.getOpForOperand(Drain, 0U).isEquivalent(
                  Op::makeCompositeConstruct(Vector, Phis.front(), Phis.back())),
                "the vector is built after the phis");
  checker.check(builder.getNext(Value) == test::operandOf(builder.getOp(Phis.back()), 1U),
                "components are read where the value is defined");
}

void checkComposites(test::Checker& checker) {
  Builder      builder;
  const Type   Float(ScalarType::kF32);
  const Type   Vector(ScalarType::kF32, 2U);
  const SsaDef Entry   = beginShader(builder);
  const SsaDef Value   = addInput(builder, Entry, Vector);
  const auto   Extract = [&](SsaDef vector, uint32t i) -> SsaDef {
    return builder.add(Op::makeCompositeExtract(Float, vector, builder.makeConstant(i)));
  };

  const SsaDef X       = Extract(Value, 0U);
  const SsaDef Y       = Extract(Value, 1U);
  const SsaDef Same    = builder.add(Op::makeCompositeConstruct(Vector, X, Y));
  const SsaDef Swapped = builder.add(Op::makeCompositeConstruct(Vector, Y, X));
  const SsaDef First   = Extract(Swapped, 0U);
  const SsaDef Drain   = builder.add(Op::makeDrain(Type(), Same, First));
  endShader(builder);

  checker.check(ScalarizePass::runResolveRedundantCompositesPass(builder), "composites are found");
  checker.check(test::operandOf(builder.getOp(Drain), 0U) == Value, "the same vector is reused");
  checker.check(test::operandOf(builder.getOp(Drain), 1U) == Y, "a component is forwarded");
  checker.check(!builder.getOp(Swapped), "the swapped vector is unused");
}

void run(test::Checker& checker) {
  checkVectors(checker);
  checkSmallVectors(checker);
  checkPhi(checker);
  checkComposites(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
