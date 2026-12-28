/// @file pass_descriptor_indexing_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks that resources selected with branches become indexed arrays
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/descriptor_indexing.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv {

namespace {

using namespace ir;

constexpr uint32t                         kFirstRegister = 4U;
constexpr uint32t                         kFirstCase     = 1U;

constexpr DescriptorIndexingPass::Options kOptions       = {.optimizeDescriptorIndexing = true};

struct Shader {
    SsaDef entry;
    SsaDef index;
    SsaDef fallback;
    SsaDef use;
};

/// @brief Loads the first component of a buffer element, as an integer
auto addAccess(Builder& builder, SsaDef entry, uint32t regIndex) -> SsaDef {
  const Type   Vector(ScalarType::kF32, 4U);
  const SsaDef Zero = builder.makeConstant(0U);
  const SsaDef Srv =
    builder.add(Op::makeDclSrv(Vector, entry, 0U, regIndex, 1U, ResourceKind::kBufferTyped));
  const SsaDef Descriptor = builder.add(Op::makeDescriptorLoad(Type(ScalarType::kSrv), Srv, Zero));
  const SsaDef Load       = builder.add(Op::makeBufferLoad(Vector, Descriptor, Zero, 4U));
  const SsaDef Component =
    builder.add(Op::makeCompositeExtract(Type(ScalarType::kF32), Load, Zero));
  return builder.add(Op::makeCast(Type(ScalarType::kU32), Component));
}

/// @brief A switch with two cases that load from consecutive resources
auto makeSwitchShader(Builder& builder) -> Shader {
  const Type   Uint(ScalarType::kU32);
  Shader       shader;
  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  shader.entry          = builder.add(Op::makeEntryPoint(Function, ShaderStage::kPixel));
  const SsaDef Input =
    builder.add(Op::makeDclInput(Uint, shader.entry, 0U, 0U, InterpolationMode::kFlat));

  const SsaDef Header = builder.add(Op::makeLabel());
  shader.index        = builder.add(Op::makeInputLoad(Uint, Input, SsaDef()));
  shader.fallback     = builder.add(Op::makeIAdd(Uint, shader.index, shader.index));
  const SsaDef Switch = builder.add(Op::makeSwitch(shader.index, SsaDef()));

  const SsaDef BlockA = builder.add(Op::makeLabel());
  const SsaDef A      = addAccess(builder, shader.entry, kFirstRegister);
  const SsaDef EndA   = builder.add(Op::makeBranch(SsaDef()));
  const SsaDef BlockB = builder.add(Op::makeLabel());
  const SsaDef B      = addAccess(builder, shader.entry, kFirstRegister + 1U);
  const SsaDef EndB   = builder.add(Op::makeBranch(SsaDef()));

  const SsaDef Merge  = builder.add(Op::makeLabel());
  const SsaDef Phi    = builder.add(
    Op::makePhi(Uint).addPhi(BlockA, A).addPhi(BlockB, B).addPhi(Header, shader.fallback));
  shader.use = builder.add(Op::makeDrain(Uint, Phi));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  builder.rewriteOp(Header, Op::makeLabelSelection(Merge));
  builder.rewriteOp(EndA, Op::makeBranch(Merge));
  builder.rewriteOp(EndB, Op::makeBranch(Merge));
  builder.rewriteOp(Switch,
                    Op::makeSwitch(shader.index, Merge)
                      .addCase(builder.makeConstant(kFirstCase), BlockA)
                      .addCase(builder.makeConstant(kFirstCase + 1U), BlockB));
  return shader;
}

void checkSwitch(test::Checker& checker) {
  Builder      builder;
  const Shader Shader = makeSwitchShader(builder);

  checker.check(!DescriptorIndexingPass::runPass(builder, {}), "disabled by default");
  checker.check(DescriptorIndexingPass::runPass(builder, kOptions), "switch replaced");

  // The result has the type of the phi, not the one of the resource
  const Op& select = builder.getOpForOperand(Shader.use, 0U);
  checker.check(select.getOpCode()
                  == OpCode::kSelect
                  && select.getType()
                  == ScalarType::kU32
                  && test::operandOf(select, 2U)
                  == Shader.fallback,
                "fallback for other indices");

  const Op& cast   = builder.getOpForOperand(select, 1U);
  const Op& access = builder.getOpForOperand(builder.getOpForOperand(cast, 0U), 0U);
  const Op& load   = builder.getOpForOperand(access, 0U);
  checker.check(access.getOpCode()
                  == OpCode::kBufferLoad
                  && load.getOpCode()
                  == OpCode::kDescriptorLoad
                  && load.getFlags().test(OpFlag::kNonUniform),
                "a single load with an index that is not uniform");

  const Op& resource = builder.getOpForOperand(load, 0U);
  checker.check(
    resource.getOperand(2U) == Operand(kFirstRegister) && resource.getOperand(3U) == Operand(2U),
    "array of both resources");
  checker.check(builder.getOpForOperand(select, 0U)
                  .isEquivalent(Op::makeULt(
                    Type(ScalarType::kBool),
                    builder.getOpForOperand(builder.getOpForOperand(load, 1U), 0U).getDef(),
                    builder.makeConstant(2U))),
                "range check");
}

void checkDeduplicate(test::Checker& checker) {
  Builder      builder;
  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  const SsaDef Entry    = builder.add(Op::makeEntryPoint(Function, ShaderStage::kPixel));
  builder.add(Op::makeLabel());

  const Type   Srv(ScalarType::kSrv);
  const SsaDef First  = builder.add(Op::makeDclSrv(
    Type(ScalarType::kF32), Entry, 0U, kFirstRegister, 3U, ResourceKind::kBufferTyped));
  const SsaDef Second = builder.add(Op::makeDclSrv(
    Type(ScalarType::kF32), Entry, 0U, kFirstRegister + 2U, 2U, ResourceKind::kBufferTyped));
  const SsaDef Other  = builder.add(Op::makeDclSrv(
    Type(ScalarType::kU32), Entry, 0U, kFirstRegister, 3U, ResourceKind::kBufferTyped));
  const SsaDef One    = builder.makeConstant(1U);
  const SsaDef LoadA  = builder.add(Op::makeDescriptorLoad(Srv, First, One));
  const SsaDef LoadB  = builder.add(Op::makeDescriptorLoad(Srv, Second, One));
  const SsaDef LoadC  = builder.add(Op::makeDescriptorLoad(Srv, Other, One));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  checker.check(DescriptorIndexingPass::runDeduplicateBindingPass(builder, {}), "bindings merged");
  checker.check(builder.getOp(First).getOperand(3U) == Operand(4U), "merged register range");
  checker.check(builder.getOp(LoadA).isEquivalent(Op::makeDescriptorLoad(Srv, First, One)),
                "first load stays");
  checker.check(test::operandOf(builder.getOp(LoadB), 0U)
                  == First
                  && builder.getOpForOperand(LoadB, 1U).isEquivalent(
                    Op::makeIAdd(Type(ScalarType::kU32), One, builder.makeConstant(2U))),
                "second load has an offset");
  checker.check(test::operandOf(builder.getOp(LoadC), 0U) == Other, "other type stays");
}

void run(test::Checker& checker) {
  checkSwitch(checker);
  checkDeduplicate(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
