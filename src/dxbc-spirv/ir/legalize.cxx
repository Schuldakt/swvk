/// @file legalize.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Runs all passes that turn the output of a front end into input for the SPIR-V back end
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/legalize.hxx>
#include <dxbc-spirv/ir/passes/arithmetic.hxx>
#include <dxbc-spirv/ir/passes/buffer_indexing.hxx>
#include <dxbc-spirv/ir/passes/buffer_kind.hxx>
#include <dxbc-spirv/ir/passes/cfg_cleanup.hxx>
#include <dxbc-spirv/ir/passes/cfg_convert.hxx>
#include <dxbc-spirv/ir/passes/conditions.hxx>
#include <dxbc-spirv/ir/passes/cse.hxx>
#include <dxbc-spirv/ir/passes/derivative.hxx>
#include <dxbc-spirv/ir/passes/descriptor_indexing.hxx>
#include <dxbc-spirv/ir/passes/eval.hxx>
#include <dxbc-spirv/ir/passes/function.hxx>
#include <dxbc-spirv/ir/passes/lower_consume.hxx>
#include <dxbc-spirv/ir/passes/lower_min16.hxx>
#include <dxbc-spirv/ir/passes/propagate_resource_types.hxx>
#include <dxbc-spirv/ir/passes/propagate_types.hxx>
#include <dxbc-spirv/ir/passes/remove_unused.hxx>
#include <dxbc-spirv/ir/passes/scalarize.hxx>
#include <dxbc-spirv/ir/passes/scratch.hxx>
#include <dxbc-spirv/ir/passes/ssa.hxx>
#include <dxbc-spirv/ir/passes/sync.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

// Results are combined with |= everywhere, so that a pass also runs if one before it made progress

/// @brief Structures the control flow, and removes variables, minimum precision types and vectors
void lowerStructure(Builder& builder, const CompileOptions& options) {
  ConvertControlFlowPass::runPass(builder);
  CleanupControlFlowPass::runPass(builder);

  FunctionCleanupPass::runResolveSharedTempPass(builder);
  SsaConstructionPass::runPass(builder);

  LowerMin16Pass::runPass(builder, options.min16Options);
  ScalarizePass::runPass(builder, options.scalarizeOptions);

  // Eliminate redundant composites and casts
  bool progress = true;

  while (progress) {
    progress  = LowerConsumePass::runResolveCastChainsPass(builder);
    progress |= ScalarizePass::runResolveRedundantCompositesPass(builder);
  }

  // Optimize scratch array patterns that drivers tend to have issues with. CSE has not run yet, but
  // in practice this detects the problematic ones. This has to come before casts are lowered, and
  // before the types of constant buffers are inferred, to not disrupt the optimization of arrays.
  progress = CleanupScratchPass::runPass(builder, options.scratchOptions);

  while (progress) {
    progress  = ScalarizePass::runResolveRedundantCompositesPass(builder);
    progress |= LowerConsumePass::runResolveCastChainsPass(builder);
  }
}

/// @brief Finds the types of expressions and resources, and lowers casts to them
void lowerTypes(Builder& builder, const CompileOptions& options) {
  PropagateTypesPass::runPass(builder);

  PropagateResourceTypesPass::runPass(builder, options.resourceOptions);
  ConvertBufferKindPass::runPass(builder, options.bufferOptions);

  // The passes before may have left unused code behind
  RemoveUnusedPass::runPass(builder);

  LowerConsumePass::runLowerConsumePass(builder);
}

/// @brief Runs the code transforms that can enable each other once
/// @returns Whether anything changed
auto transformCode(Builder& builder, const CompileOptions& options) -> bool {
  bool progress  = EvalCompileTimePass::runPass(builder, true);
  progress      |= ArithmeticPass::runPass(builder, options.arithmeticOptions);
  progress      |= ConditionPass::runPass(builder);
  progress      |= CsePass::runPass(builder, options.cseOptions);
  progress      |= CleanupControlFlowPass::runPass(builder);
  progress      |= SsaConstructionPass::runResolveTrivialPhiPass(builder);
  return progress;
}

/// @brief Resolves the remaining compile-time instructions, indexes arrays and moves derivatives
/// @returns Whether anything changed that may feed into the other code transforms
auto moveCode(Builder& builder, const CompileOptions& options) -> bool {
  SsaConstructionPass::runInsertExitPhiPass(builder);

  bool progress  = EvalCompileTimePass::runPass(builder, false);
  progress      |= DescriptorIndexingPass::runPass(builder, options.descriptorIndexing);
  progress      |= BufferIndexingPass::runPass(builder, options.bufferIndexing);

  // In rare cases, moving derivatives and CSE feed into each other. Resolve this right away, so
  // that this only has to run once.
  while (DerivativePass::runPass(builder, options.derivativeOptions)) {
    progress = true;

    if (!CsePass::runPass(builder, options.cseOptions)) {
      break;
    }
  }

  SsaConstructionPass::runResolveTrivialPhiPass(builder);
  return progress;
}

} // namespace

void legalizeIr(Builder& builder, const CompileOptions& options) {
  lowerStructure(builder, options);
  lowerTypes(builder, options);

  // Lower instructions that the back end does not understand
  ArithmeticPass::runPropagateInvariancePass(builder);
  ArithmeticPass::runEarlyLoweringPasses(builder, options.arithmeticOptions);

  bool codeMoved = false;

  while (transformCode(builder, options)
         || (!dakt::exchange(codeMoved, true) && moveCode(builder, options))) {
    RemoveUnusedPass::runPass(builder);
  }

  ArithmeticPass::runLateLoweringPasses(builder, options.arithmeticOptions);
  RemoveUnusedPass::runPass(builder);

  // Remove unused function parameters and return values
  bool progress = true;

  while (progress) {
    progress = FunctionCleanupPass::runRemoveParameterPass(builder);
  }

  // Remove dead code for the last time, and the modes of float types that are not used, since the
  // device may not support those types
  RemoveUnusedPass::runPass(builder);
  RemoveUnusedPass::runRemoveUnusedFloatModePass(builder);

  // Synchronization comes last, because it relies on CSE to some extent
  SyncPass::runPass(builder, options.syncOptions);
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
