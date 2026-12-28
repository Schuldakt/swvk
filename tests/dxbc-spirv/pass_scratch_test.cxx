/// @file pass_scratch_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the optimization and bound checks of scratch arrays
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/scratch.hxx>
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

constexpr uint32t kArraySize                           = 16U;

/// @brief Options that disable everything but bound checks
constexpr CleanupScratchPass::Options kOnlyBoundChecks = {
 .enableBoundChecking         = true,
 .resolveCbvCopy              = false,
 .resolveLdsCopy              = false,
 .unpackConstantIndexedArrays = false,
 .unpackSmallArrays           = false,
};

auto addArray(Builder& builder, SsaDef entry, uint32t size) -> SsaDef {
  return builder.add(Op::makeDclScratch(Type(ScalarType::kF32).addArrayDimension(size), entry));
}

/// @brief Adds an integer that is not known at compile time
auto addIndex(Builder& builder, SsaDef entry) -> SsaDef {
  const Type   Uint(ScalarType::kU32);
  const SsaDef Input = builder.add(Op::makeDclInput(Uint, entry, 0U, 0U));
  return builder.add(Op::makeInputLoad(Uint, Input, SsaDef()));
}

void checkConstantArray(test::Checker& checker) {
  Builder      builder;
  const Type   Float(ScalarType::kF32);
  const SsaDef Entry = beginShader(builder);
  const SsaDef Index = addIndex(builder, Entry);
  const SsaDef Array = addArray(builder, Entry, kArraySize);

  for (uint32t i = 0U; i < kArraySize; i++) {
    builder.add(Op::makeScratchStore(
      Array, builder.makeConstant(i), builder.makeConstant(static_cast<float>(i))));
  }

  const SsaDef Load = builder.add(Op::makeScratchLoad(Float, Array, Index));
  builder.add(Op::makeDrain(Type(), Load));
  endShader(builder);

  checker.check(CleanupScratchPass::runPass(builder, {}), "a constant array is found");
  checker.check(test::findAll(builder, OpCode::kScratchStore).empty()
                  && test::findAll(builder, OpCode::kScratchLoad).empty(),
                "no accesses to scratch are left");

  // One element is added for indices that are out of bounds
  const Op& load     = builder.getOp(Load);
  const Op& constant = builder.getOpForOperand(load, 0U);
  checker.check(load.getOpCode()
                  == OpCode::kConstantLoad
                  && constant.isConstant()
                  && constant.getOperandCount()
                  == kArraySize
                  + 1U,
                "the values are in a constant");
  checker.check(constant.getOperand(kArraySize - 1U).as<float>()
                  == static_cast<float>(kArraySize - 1U)
                  && constant.getOperand(kArraySize)
                  == Operand(),
                "values of the constant");
  checker.check(builder.getOpForOperand(load, 1U).isEquivalent(
                  Op::makeUMin(Type(ScalarType::kU32), Index, builder.makeConstant(kArraySize))),
                "the index is clamped");
}

void checkConstantIndices(test::Checker& checker) {
  Builder      builder;
  const SsaDef Entry = beginShader(builder);
  const SsaDef Value = addIndex(builder, Entry);
  const SsaDef Array =
    builder.add(Op::makeDclScratch(Type(ScalarType::kU32).addArrayDimension(kArraySize), Entry));
  const SsaDef Two = builder.makeConstant(2U);

  builder.add(Op::makeScratchStore(Array, Two, Value));
  const SsaDef Load  = builder.add(Op::makeScratchLoad(Type(ScalarType::kU32), Array, Two));
  const SsaDef Drain = builder.add(Op::makeDrain(Type(), Load));
  endShader(builder);

  checker.check(CleanupScratchPass::runPass(builder, {}), "constant indices are found");
  checker.check(test::operandOf(builder.getOp(Drain), 0U) == Value,
                "the stored value is used directly");
}

/// Loads that are flagged as being in bounds do not need a value for other indices
void checkUnpackedInBounds(test::Checker& checker) {
  Builder      builder;
  const Type   Uint(ScalarType::kU32);
  const SsaDef Entry = beginShader(builder);
  const SsaDef Index = addIndex(builder, Entry);
  const SsaDef Zero  = builder.makeConstant(0U);
  const SsaDef One   = builder.makeConstant(1U);
  const SsaDef Array = builder.add(Op::makeDclScratch(Type(Uint).addArrayDimension(2U), Entry));

  builder.add(Op::makeScratchStore(Array, Zero, Index));
  builder.add(Op::makeScratchStore(Array, One, One));

  Op load = Op::makeScratchLoad(Uint, Array, Index);
  load.setFlags(OpFlag::kInBounds);
  const SsaDef Drain = builder.add(Op::makeDrain(Type(), builder.add(load)));
  endShader(builder);

  checker.check(CleanupScratchPass::runPass(builder, {}), "a small array is unpacked");

  const Op& select = builder.getOpForOperand(Drain, 0U);
  checker.check(select.getOpCode()
                  == OpCode::kSelect
                  && test::operandOf(select, 1U)
                  == One
                  && test::operandOf(select, 2U)
                  == Index,
                "one select for two elements");
}

void checkBoundChecks(test::Checker& checker) {
  Builder      builder;
  const Type   Float(ScalarType::kF32);
  const SsaDef Entry = beginShader(builder);
  const SsaDef Block = test::findFirst(builder, OpCode::kLabel).getDef();
  const SsaDef Index = addIndex(builder, Entry);
  const SsaDef Array = addArray(builder, Entry, kArraySize);
  const SsaDef One   = builder.makeConstant(1.0F);
  const SsaDef Last  = builder.makeConstant(kArraySize - 1U);

  const SsaDef Safe  = builder.add(Op::makeScratchLoad(Float, Array, Last));
  const SsaDef Store = builder.add(Op::makeScratchStore(Array, Index, One));
  const SsaDef Load  = builder.add(Op::makeScratchLoad(Float, Array, Index));
  builder.add(Op::makeDrain(Type(), Safe, Load));
  endShader(builder);

  checker.check(CleanupScratchPass::runPass(builder, kOnlyBoundChecks), "checks are added");
  checker.check(builder.getOp(Safe).isEquivalent(Op::makeScratchLoad(Float, Array, Last)),
                "a constant index needs no check");

  // Clamped load, or zero if the index changed
  const Op& select = builder.getOp(Load);
  const Op& load   = builder.getOpForOperand(select, 1U);
  checker.check(select.getOpCode()
                  == OpCode::kSelect
                  && load.getFlags().test(OpFlag::kInBounds)
                  && builder.getOpForOperand(load, 1U).isEquivalent(
                    Op::makeUMin(Type(ScalarType::kU32), Index, Last))
                  && builder.getOpForOperand(select, 2U).isEquivalent(Op::makeConstant(0.0F)),
                "a load is clamped");

  // The store has its own block
  const Op& branch = test::findFirst(builder, OpCode::kBranchConditional);
  checker.check(test::operandOf(branch, 1U)
                  == builder.getPrev(Store)
                  && test::operandOf(builder.getOp(Block), 0U)
                  == test::operandOf(branch, 2U),
                "a store is skipped");

  checker.check(!CleanupScratchPass::runPass(builder,
                                             {.enableBoundChecking         = false,
                                              .resolveCbvCopy              = false,
                                              .resolveLdsCopy              = false,
                                              .unpackConstantIndexedArrays = false,
                                              .unpackSmallArrays           = false}),
                "everything is disabled");
}

void checkConstantBufferCopy(test::Checker& checker) {
  constexpr uint32t kFirst = 4U;

  Builder           builder;
  const Type        Float(ScalarType::kF32);
  const SsaDef      Entry = beginShader(builder);
  const SsaDef      Index = addIndex(builder, Entry);
  const SsaDef      Array = addArray(builder, Entry, kArraySize);
  builder.add(Op::makeDebugName(Array, "x0"));

  const SsaDef Buffer =
    builder.add(Op::makeDclCbv(Type(Float).addArrayDimension(kArraySize * 2U), Entry, 0U, 0U, 1U));
  const SsaDef Descriptor =
    builder.add(Op::makeDescriptorLoad(Type(ScalarType::kCbv), Buffer, builder.makeConstant(0U)));

  for (uint32t i = 0U; i < kArraySize; i++) {
    const SsaDef Value = builder.add(
      Op::makeBufferLoad(Float, Descriptor, builder.makeConstant(kFirst + i), sizeof(float)));
    builder.add(Op::makeScratchStore(Array, builder.makeConstant(i), Value));
  }

  const SsaDef Load = builder.add(Op::makeScratchLoad(Float, Array, Index));
  builder.add(Op::makeDrain(Type(), Load));
  endShader(builder);

  checker.check(CleanupScratchPass::runPass(builder, {}), "the copy is found");
  checker.check(test::findAll(builder, OpCode::kScratchStore).empty()
                  && test::findAll(builder, OpCode::kScratchLoad).empty(),
                "the array is no longer used");

  const Op& call = test::findFirst(builder, OpCode::kFunctionCall);
  checker.check(builder.getOpForOperand(call, 1U).isEquivalent(Op::makeConstant(kFirst))
                  && test::operandOf(call, 2U)
                  == Index,
                "the constant buffer is read with an offset");

  bool named = false;

  for (const Op& use : builder.getUses(test::operandOf(call, 0U))) {
    named = named
            || (use.getOpCode()
                == OpCode::kDebugName
                && use.getLiteralString(use.getFirstLiteralOperandIndex())
                == "load_x0_cbv");
  }

  checker.check(named, "the function has the name of the array");
}

void run(test::Checker& checker) {
  checkConstantArray(checker);
  checkConstantIndices(checker);
  checkUnpackedInBounds(checker);
  checkBoundChecks(checker);
  checkConstantBufferCopy(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
