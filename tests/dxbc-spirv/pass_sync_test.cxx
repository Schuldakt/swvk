/// @file pass_sync_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the synchronization of resources and shared memory
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <string_view>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/sync.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv {

namespace {

using namespace ir;

struct Shader {
    SsaDef entry;
    SsaDef lds;
    SsaDef label;
};

/// @brief Starts a shader with a shared variable
auto beginShader(Builder& builder) -> Shader {
  Shader       shader;
  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  shader.entry          = builder.add(Op::makeEntryPoint(Function, ShaderStage::kCompute));
  shader.lds            = builder.add(Op::makeDclLds(Type(ScalarType::kU32), shader.entry));
  shader.label          = builder.add(Op::makeLabel());
  return shader;
}

void endShader(Builder& builder) {
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());
}

void checkAtomics(test::Checker& checker) {
  const Type   Uint(ScalarType::kU32);
  Builder      builder;
  const Shader Shader = beginShader(builder);
  const SsaDef Zero   = builder.makeConstant(0U);
  const SsaDef One    = builder.makeConstant(1U);
  const auto   Atomic = [&](AtomicOp op, SsaDef value, bool isUsed) -> SsaDef {
    const SsaDef Def = builder.add(Op::makeLdsAtomic(op, Uint, Shader.lds, SsaDef(), value));

    if (isUsed) {
      builder.add(Op::makeDrain(Uint, Def));
    }

    return Def;
  };

  const SsaDef Load       = Atomic(AtomicOp::kAdd, Zero, true);
  const SsaDef UnusedLoad = Atomic(AtomicOp::kOr, Zero, false);
  const SsaDef Store      = Atomic(AtomicOp::kExchange, One, false);
  const SsaDef Clear      = Atomic(AtomicOp::kAnd, Zero, true);
  const SsaDef Add        = Atomic(AtomicOp::kAdd, One, false);
  const SsaDef Compare =
    Atomic(AtomicOp::kCompareExchange,
           builder.add(Op::makeCompositeConstruct(Type(ScalarType::kU32, 2U), One, One)),
           true);
  endShader(builder);

  SyncPass::runPass(builder, {});

  const auto IsAtomic = [&](SsaDef def, AtomicOp op, const Type& type, SsaDef value) -> bool {
    return builder.getOp(def).isEquivalent(
      Op::makeLdsAtomic(op, type, Shader.lds, SsaDef(), value));
  };

  checker.check(IsAtomic(Load, AtomicOp::kLoad, Uint, SsaDef()), "adding zero is a load");
  checker.check(
    builder.getOp(UnusedLoad)
      .isEquivalent(Op::makeBarrier(Scope::kThread, Scope::kWorkgroup, MemoryType::kLds)),
    "a load without users is a barrier");
  checker.check(IsAtomic(Store, AtomicOp::kStore, Type(), One), "exchange without users");
  checker.check(IsAtomic(Clear, AtomicOp::kExchange, Uint, Zero), "and with zero is an exchange");
  checker.check(IsAtomic(Add, AtomicOp::kAdd, Type(), One), "result type of unused atomics");
  checker.check(IsAtomic(Compare, AtomicOp::kLoad, Uint, SsaDef()), "exchange of equal values");
}

void checkBarrierScopes(test::Checker& checker) {
  Builder      builder;
  const Shader Shader = beginShader(builder);
  const SsaDef Uav    = builder.add(Op::makeDclUav(
    Type(ScalarType::kU32), Shader.entry, 0U, 0U, 1U, ResourceKind::kBufferTyped, {}));
  const SsaDef Barrier =
    builder.add(Op::makeBarrier(Scope::kWorkgroup, Scope::kWorkgroup, MemoryType::kUav));
  const SsaDef Empty = builder.add(Op::makeBarrier(Scope::kWorkgroup, Scope::kGlobal, {}));
  endShader(builder);

  const auto MemoryScope = [&builder](SsaDef def) -> Scope {
    return builder.getOp(def).getOperand(1U).as<Scope>();
  };

  SyncPass::runPass(builder, {});
  checker.check(MemoryScope(Barrier) == Scope::kGlobal, "resources are globally coherent");
  checker.check(MemoryScope(Empty) == Scope::kThread, "no memory");

  SyncPass::runPass(builder, {.allowWorkgroupCoherence = true});
  checker.check(MemoryScope(Barrier) == Scope::kWorkgroup, "workgroup coherence");

  Op coherent(builder.getOp(Uav));
  coherent.setOperand(coherent.getOperandCount() - 1U, UavFlag::kCoherent);
  builder.rewriteOp(Uav, coherent);
  SyncPass::runPass(builder, {.allowWorkgroupCoherence = true});
  checker.check(MemoryScope(Barrier) == Scope::kGlobal, "globally coherent resource");
}

void checkBarriersInBlock(test::Checker& checker) {
  Builder      builder;
  const Shader Shader = beginShader(builder);
  const SsaDef One    = builder.makeConstant(1U);
  builder.add(Op::makeLdsStore(Shader.lds, SsaDef(), One));
  const SsaDef Load = builder.add(Op::makeLdsLoad(Type(ScalarType::kU32), Shader.lds, SsaDef()));
  builder.add(Op::makeDrain(Type(ScalarType::kU32), Load));
  endShader(builder);

  SyncPass::runPass(builder, {.insertUavBarriers = true});
  checker.check(test::findAll(builder, OpCode::kBarrier).empty(), "wrong type of memory");

  SyncPass::runPass(builder, {.insertLdsBarriers = true});
  checker.check(
    builder.getOp(builder.getPrev(Load))
      .isEquivalent(Op::makeBarrier(Scope::kWorkgroup, Scope::kWorkgroup, MemoryType::kLds)),
    "barrier between store and load");

  SyncPass::runPass(builder, {.insertLdsBarriers = true});
  checker.check(test::findAll(builder, OpCode::kBarrier).size() == 1U, "no second barrier");
}

void checkBarriersInLoop(test::Checker& checker) {
  // The store is in another block, which the block of the load dominates
  Builder      builder;
  const Shader Shader = beginShader(builder);
  const SsaDef Start  = builder.add(Op::makeBranch(SsaDef()));
  const SsaDef Header = builder.add(Op::makeLabel());
  const SsaDef Load   = builder.add(Op::makeLdsLoad(Type(ScalarType::kU32), Shader.lds, SsaDef()));
  const SsaDef Condition =
    builder.add(Op::makeIEq(Type(ScalarType::kBool), Load, builder.makeConstant(1U)));
  const SsaDef Exit = builder.add(Op::makeBranchConditional(Condition, SsaDef(), SsaDef()));
  const SsaDef Body = builder.add(Op::makeLabel());
  builder.add(Op::makeLdsStore(Shader.lds, SsaDef(), Load));
  builder.add(Op::makeBranch(Header));
  const SsaDef Merge = builder.add(Op::makeLabel());
  endShader(builder);
  builder.rewriteOp(Start, Op::makeBranch(Header));
  builder.rewriteOp(Header, Op::makeLabelLoop(Merge, Body));
  builder.rewriteOp(Exit, Op::makeBranchConditional(Condition, Merge, Body));

  SyncPass::runPass(builder, {.insertLdsBarriers = true});
  const auto Barriers = test::findAll(builder, OpCode::kBarrier);
  checker.check(Barriers.size() == 1U && builder.getNext(Barriers.front()) == Exit,
                "barrier at the end of the block with the load");
}

void checkRovLocks(test::Checker& checker) {
  Builder      builder;
  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  const SsaDef Entry    = builder.add(Op::makeEntryPoint(Function, ShaderStage::kPixel));
  builder.add(Op::makeDclUav(Type(ScalarType::kU32),
                             Entry,
                             0U,
                             0U,
                             1U,
                             ResourceKind::kImage2D,
                             UavFlag::kRasterizerOrdered));
  builder.add(Op::makeLabel());
  endShader(builder);

  SyncPass::runPass(builder, {.insertRovLocks = false});
  checker.check(test::findAll(builder, OpCode::kFunction).size() == 1U, "locks are disabled");

  SyncPass::runPass(builder, {});

  const dakt::vector<OpCode> Expected = {
   OpCode::kFunction,
   OpCode::kLabel,
   OpCode::kReturn,
   OpCode::kFunctionEnd,
   OpCode::kFunction,
   OpCode::kLabel,
   OpCode::kRovScopedLockBegin,
   OpCode::kFunctionCall,
   OpCode::kRovScopedLockEnd,
   OpCode::kReturn,
   OpCode::kFunctionEnd,
  };
  checker.check(test::codeOf(builder) == Expected, "the entry point calls the shader in a lock");
  checker.check(test::findAll(builder, OpCode::kFunction).back() == Function,
                "entry point is last");
}

void run(test::Checker& checker) {
  checkAtomics(checker);
  checkBarrierScopes(checker);
  checkBarriersInBlock(checker);
  checkBarriersInLoop(checker);
  checkRovLocks(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
