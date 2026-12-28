/// @file arithmetic.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Simplifies and lowers arithmetic instructions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <optional>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_context.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_lowering.hxx>
#include <dxbc-spirv/ir/passes/remove_unused.hxx>
#include <dxbc-spirv/ir/passes/scalarize.hxx>
#include <dxbc-spirv/ir/utils.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

auto isMul(const Op& op) -> bool {
  return op.getOpCode() == OpCode::kFMul || op.getOpCode() == OpCode::kFMulLegacy;
}

/// @brief Splits a multiply-add
///
/// Keep precise multiply-add fused at all times to benefit from improved accuracy whenever
/// possible. Elite Dangerous relies on this.
void splitMad(ArithmeticContext& ctx, const Op& op) {
  if (ctx.isPrecise(op)) {
    return;
  }

  const OpCode MulOp = op.getOpCode() == OpCode::kFMadLegacy ? OpCode::kFMulLegacy : OpCode::kFMul;

  const SsaDef Mul   = ctx.insert(op,
                                  makeOp(MulOp,
                                         op.getType(),
                                         op.getFlags(),
                                         op.getOperand(0U).as<SsaDef>(),
                                         op.getOperand(1U).as<SsaDef>()));

  ctx.rewrite(
    op, makeOp(OpCode::kFAdd, op.getType(), op.getFlags(), Mul, op.getOperand(2U).as<SsaDef>()));
}

/// @returns Index of the operand that is a multiplication which can be fused with the instruction
auto findFusedMul(const ArithmeticContext& ctx, const Op& op) -> dakt::optional<uint32t> {
  if (ctx.isPrecise(op)) {
    return dakt::nullopt;
  }

  for (uint32t i = 0U; i < 2U; i++) {
    const Op& arg = ctx.operand(op, i);

    if (!isMul(arg)) {
      continue;
    }

    if (ctx.isPrecise(arg)) {
      return dakt::nullopt;
    }

    // If the fused instruction is invariant, we cannot look at any other uses of the multiplication
    // since they may differ between shaders.
    if (ctx.hasFpFlag(op, OpFlag::kInvariant) || ctx.isOnlyUse(arg, op)) {
      return i;
    }
  }

  return dakt::nullopt;
}

auto addNeg(ArithmeticContext& ctx, const Op& ref, SsaDef def) -> SsaDef {
  return ctx.insert(ref, Op::makeFNeg(ctx.getOp(def).getType(), def));
}

/// @brief Fuses an addition or subtraction with a multiplication
void fuseMad(ArithmeticContext& ctx, const Op& op) {
  const auto Index = findFusedMul(ctx, op);

  if (!Index) {
    return;
  }

  // c + a * b -> mad(a, b, c)
  // a * b + c -> mad(a, b, c)
  const Op& mul = ctx.operand(op, *Index);

  auto      a   = mul.getOperand(0U).as<SsaDef>();
  auto      b   = mul.getOperand(1U).as<SsaDef>();
  auto      c   = op.getOperand(1U - *Index).as<SsaDef>();

  if (op.getOpCode() == OpCode::kFSub) {
    if (*Index == 0U) {
      // a * b - c -> a * b + (-c)
      c = addNeg(ctx, op, c);
    } else if (ctx.getOp(a).getOpCode() == OpCode::kFNeg) {
      // c - a * b -> -a * b + c. Try to eliminate any existing negations.
      a = ctx.getOp(a).getOperand(0U).as<SsaDef>();
    } else if (ctx.getOp(b).getOpCode() == OpCode::kFNeg) {
      b = ctx.getOp(b).getOperand(0U).as<SsaDef>();
    } else {
      a = addNeg(ctx, op, a);
    }
  }

  const OpCode MadOp = mul.getOpCode() == OpCode::kFMulLegacy ? OpCode::kFMadLegacy : OpCode::kFMad;
  ctx.rewrite(op, makeOp(MadOp, op.getType(), op.getFlags(), a, b, c));

  // Constant-fold negations where possible
  for (const SsaDef Def : {a, b, c}) {
    foldConstants(ctx, ctx.getOp(Def));
  }
}

/// @brief Adds all users of a definition that have a certain opcode to a list
void addUsers(const Builder& builder, SsaDef def, OpCode opCode, dakt::vector<SsaDef>& list) {
  for (const Op& use : builder.getUses(def)) {
    if (use.getOpCode() == opCode) {
      list.push_back(use.getDef());
    }
  }
}

/// @brief Adds all conditions that decide where a block branches to to a list
void addBranchConditions(const Builder& builder, SsaDef block, dakt::vector<SsaDef>& list) {
  for (const Op& use : builder.getUses(block)) {
    if (use.getOpCode() == OpCode::kBranchConditional || use.getOpCode() == OpCode::kSwitch) {
      list.push_back(use.getOperand(0U).as<SsaDef>());
    }
  }
}

/// @brief Adds everything that the result of an instruction depends on to a list
void addDependencies(const Builder& builder, const Op& op, dakt::vector<SsaDef>& list) {
  for (uint32t i = 0U; i < op.getFirstLiteralOperandIndex(); i++) {
    const Op& arg = builder.getOpForOperand(op, i);

    if (!arg.isDeclarative() && !arg.getType().isVoidType()) {
      list.push_back(arg.getDef());
    }
  }

  if (op.getOpCode() == OpCode::kScratchLoad) {
    // All stores to the same scratch memory
    addUsers(builder, op.getOperand(0U).as<SsaDef>(), OpCode::kScratchStore, list);
  } else if (op.getOpCode() == OpCode::kPhi) {
    // Branch conditions must be invariant too
    forEachPhiOperand(op, [&builder, &list](SsaDef block, SsaDef /*value*/) -> void {
      addBranchConditions(builder, block, list);
    });
  }
}

} // namespace

auto ArithmeticPass::run() -> bool {
  using Transform = ArithmeticProgress (*)(ArithmeticContext&, const Op&);

  constexpr auto                       kTransforms = dakt::to_array<Transform>({
   foldConstants,
   reorderOperands,
   resolveIdentity,
   resolveBuiltInCompare,
   foldIntoSelect,
   mergeSelects,
   resolveIntSign,
   vectorizeF32ToF16,
  });

  Builder&                             builder     = m_context.builder();
  bool                                 progress    = false;
  auto                                 iter        = builder.getCode().first;

  while (iter != builder.end()) {
    if (iter->getOpCode() == OpCode::kLabel) {
      m_context.markVisited(iter->getDef());
    }

    ArithmeticProgress next;

    for (const Transform& transform : kTransforms) {
      next = transform(m_context, *iter);

      if (next) {
        break;
      }
    }

    if (next) {
      iter     = builder.iter(*next);
      progress = true;
    } else {
      ++iter;
    }
  }

  if (progress) {
    RemoveUnusedPass::runPass(builder);
  }

  return progress;
}

void ArithmeticPass::runEarlyLowering() {
  normalizeMultiplyAdd();

  ArithmeticLowering(m_context, m_options).runEarly();
}

void ArithmeticPass::runLateLowering() {
  ArithmeticLowering(m_context, m_options).runLate();

  // Some instructions operate on composites but then get scalarized, fix that up immediately.
  ScalarizePass::runResolveRedundantCompositesPass(m_context.builder());

  RemoveUnusedPass::runPass(m_context.builder());
}

void ArithmeticPass::propagateInvariance() {
  Builder& builder  = m_context.builder();
  bool     feedback = false;

  for (const Op& decl : builder.getDeclarations()) {
    if ((decl.getOpCode() != OpCode::kDclOutput && decl.getOpCode() != OpCode::kDclOutputBuiltIn)
        || !decl.getFlags().test(OpFlag::kInvariant)) {
      continue;
    }

    for (const Op& use : builder.getUses(decl.getDef())) {
      if (use.getOpCode() == OpCode::kOutputStore) {
        propagateInvariance(use.getDef());
        feedback = true;
      }
    }
  }

  if (!feedback) {
    return;
  }

  // Remove flag from non-float ops
  for (const Op& op : builder.getCode()) {
    if (!op.getType().isBasicType() || !op.getType().getBaseType(0U).isFloatType()) {
      builder.setOpFlags(op.getDef(), op.getFlags() & ~OpFlag::kInvariant);
    }
  }
}

auto ArithmeticPass::runPass(Builder& builder, const Options& options) -> bool {
  return ArithmeticPass(builder, options).run();
}

void ArithmeticPass::runEarlyLoweringPasses(Builder& builder, const Options& options) {
  ArithmeticPass(builder, options).runEarlyLowering();
}

void ArithmeticPass::runLateLoweringPasses(Builder& builder, const Options& options) {
  ArithmeticPass(builder, options).runLateLowering();
}

void ArithmeticPass::runPropagateInvariancePass(Builder& builder) {
  ArithmeticPass(builder, Options()).propagateInvariance();
}

void ArithmeticPass::normalizeMultiplyAdd() {
  for (const Op& op : m_context.builder().getCode()) {
    if (op.getOpCode() == OpCode::kFMad || op.getOpCode() == OpCode::kFMadLegacy) {
      splitMad(m_context, op);
    }
  }

  for (const Op& op : m_context.builder().getCode()) {
    if (op.getOpCode() == OpCode::kFAdd || op.getOpCode() == OpCode::kFSub) {
      fuseMad(m_context, op);
    }
  }
}

void ArithmeticPass::propagateInvariance(SsaDef base) {
  Builder&             builder = m_context.builder();
  dakt::vector<SsaDef> queue   = {base};

  while (!queue.empty()) {
    const Op& next = builder.getOp(queue.back());
    queue.pop_back();

    if (!next.getFlags().test(OpFlag::kInvariant)) {
      builder.setOpFlags(next.getDef(), next.getFlags() | OpFlag::kInvariant);
      addDependencies(builder, next, queue);
    }
  }
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
