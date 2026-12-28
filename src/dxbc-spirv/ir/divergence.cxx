/// @file divergence.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds out which values are the same for multiple threads
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/divergence.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/util/log.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

DivergenceAnalysis::DivergenceAnalysis(const Builder& builder, const DominanceGraph& dominance)
    : m_builder(&builder)
    , m_dominance(&dominance) {
  m_node_scopes.ensure(builder.getMaxValidDef());

  gatherMetadata();

  bool progress = true;

  while (progress) {
    progress = runAnalysisPass();
  }
}

void DivergenceAnalysis::gatherMetadata() {
  for (const Op& op : m_builder->getDeclarations()) {
    const uint32t FirstLiteral = op.getFirstLiteralOperandIndex();

    if (op.getOpCode() == OpCode::kEntryPoint) {
      m_stage = op.getOperand(FirstLiteral).as<ShaderStage>();

      if (m_stage == ShaderStage::kHull) {
        m_patch_constant_function = op.getOperand(1U).as<SsaDef>();
      }
    } else if (op.getOpCode() == OpCode::kSetCsWorkgroupSize) {
      for (uint32t i = 0U; i < m_workgroup_size.size(); i++) {
        m_workgroup_size[i] = op.getOperand(FirstLiteral + i).as<uint32t>();
      }
    }
  }
}

auto DivergenceAnalysis::runAnalysisPass() -> bool {
  bool progress = false;

  for (const Op& op : *m_builder) {
    if (adjustScopeForDef(op.getDef(), determineScope(op))) {
      progress = true;
    }
  }

  return progress;
}

auto DivergenceAnalysis::determineScope(const Op& op) -> Scope {
  switch (op.getOpCode()) {
    // For pure functions, the scope is adjusted based on what they return. For now, assume that a
    // function that returns something has the same level of divergence as its inputs.
    case OpCode::kFunction   : m_current_function = op.getDef(); return Scope::kGlobal;
    case OpCode::kFunctionEnd: m_current_function = SsaDef(); return Scope::kGlobal;

    // Take both the input and the execution scope into account, and feed the resulting scope back
    // into the function definition
    case OpCode::kReturn:
      {
        const Scope Result = determineScopeForArgsAndBlock(op);
        adjustScopeForDef(m_current_function, Result);

        m_current_block = op.getDef();
        return Result;
      }

    // Blocks depend on overall control flow properties
    case OpCode::kLabel            : m_current_block = op.getDef(); return determineScopeForBlock(op);

    case OpCode::kBranch           :
    case OpCode::kUnreachable      :
    case OpCode::kSwitch           :
    case OpCode::kBranchConditional: return determineScopeForBranch(op);

    case OpCode::kDemote:
    case OpCode::kEmitPrimitive:
    case OpCode::kEmitVertex:
    case OpCode::kRovScopedLockBegin:
    case OpCode::kRovScopedLockEnd:
      taintCurrentFunction();
      return getUniformScopeForDef(m_current_block);

    case OpCode::kBarrier              : return determineScopeForBarrier(op);

    // Consider all atomics divergent
    case OpCode::kLdsAtomic            :
    case OpCode::kBufferAtomic         :
    case OpCode::kImageAtomic          :
    case OpCode::kCounterAtomic        :
    case OpCode::kMemoryAtomic         : taintCurrentFunction(); return Scope::kThread;

    // Interpolating flat inputs would be uniform, but should never happen to begin with. Input
    // target loads return data for each pixel.
    case OpCode::kInterpolateAtCentroid:
    case OpCode::kInterpolateAtSample  :
    case OpCode::kInterpolateAtOffset  :
    case OpCode::kInputTargetLoad      : return Scope::kThread;

    case OpCode::kBufferLoad           :
    case OpCode::kImageLoad            : return determineScopeForResourceLoad(op);

    case OpCode::kMemoryLoad:
      taintCurrentFunction();
      return dakt::min(Scope::kSubgroup, determineScopeForArgs(op));

    case OpCode::kDerivX:
    case OpCode::kDerivY               : return determineScopeForDerivative(op);

    case OpCode::kFunctionCall         : return determineScopeForCall(op);

    // For most instructions, the scope in which results are uniform is the smallest scope of any
    // of the inputs. This includes phi instructions, where the scope of each value and its block
    // matters.
    case OpCode::kPhi                  :
    case OpCode::kConvertFtoF          :
    case OpCode::kConvertFtoI          :
    case OpCode::kConvertItoF          :
    case OpCode::kConvertItoI          :
    case OpCode::kConvertF32toPackedF16:
    case OpCode::kConvertPackedF16toF32:
    case OpCode::kCast                 :
    case OpCode::kConsumeAs            :
    case OpCode::kCompositeExtract     :
    case OpCode::kCompositeConstruct   :
    case OpCode::kCheckSparseAccess    :
    case OpCode::kParamLoad            :
    case OpCode::kConstantLoad         :
    case OpCode::kPushDataLoad         :
    case OpCode::kDescriptorLoad       :
    case OpCode::kBufferQuerySize      :
    case OpCode::kImageQuerySize       :
    case OpCode::kImageQueryMips       :
    case OpCode::kImageQuerySamples    :
    case OpCode::kImageSample          :
    case OpCode::kImageGather          :
    case OpCode::kImageComputeLod      :
    case OpCode::kPointer              :
    case OpCode::kFEq                  :
    case OpCode::kFNe                  :
    case OpCode::kFLt                  :
    case OpCode::kFLe                  :
    case OpCode::kFGt                  :
    case OpCode::kFGe                  :
    case OpCode::kFIsNan               :
    case OpCode::kIEq                  :
    case OpCode::kINe                  :
    case OpCode::kSLt                  :
    case OpCode::kSLe                  :
    case OpCode::kSGt                  :
    case OpCode::kSGe                  :
    case OpCode::kULt                  :
    case OpCode::kULe                  :
    case OpCode::kUGt                  :
    case OpCode::kUGe                  :
    case OpCode::kBAnd                 :
    case OpCode::kBOr                  :
    case OpCode::kBEq                  :
    case OpCode::kBNe                  :
    case OpCode::kBNot                 :
    case OpCode::kSelect               :
    case OpCode::kFAbs                 :
    case OpCode::kFNeg                 :
    case OpCode::kFAdd                 :
    case OpCode::kFSub                 :
    case OpCode::kFMul                 :
    case OpCode::kFMulLegacy           :
    case OpCode::kFMad                 :
    case OpCode::kFMadLegacy           :
    case OpCode::kFDiv                 :
    case OpCode::kFRcp                 :
    case OpCode::kFSqrt                :
    case OpCode::kFRsq                 :
    case OpCode::kFExp2                :
    case OpCode::kFLog2                :
    case OpCode::kFLog2Legacy          :
    case OpCode::kFFract               :
    case OpCode::kFRound               :
    case OpCode::kFMin                 :
    case OpCode::kFMax                 :
    case OpCode::kFDot                 :
    case OpCode::kFDotLegacy           :
    case OpCode::kFDotAdd              :
    case OpCode::kFDotAddLegacy        :
    case OpCode::kFClamp               :
    case OpCode::kFSin                 :
    case OpCode::kFCos                 :
    case OpCode::kFPow                 :
    case OpCode::kFPowLegacy           :
    case OpCode::kFSgn                 :
    case OpCode::kIAnd                 :
    case OpCode::kIOr                  :
    case OpCode::kIXor                 :
    case OpCode::kINot                 :
    case OpCode::kIBitInsert           :
    case OpCode::kUBitExtract          :
    case OpCode::kSBitExtract          :
    case OpCode::kIShl                 :
    case OpCode::kSShr                 :
    case OpCode::kUShr                 :
    case OpCode::kIBitCount            :
    case OpCode::kIBitReverse          :
    case OpCode::kIFindLsb             :
    case OpCode::kSFindMsb             :
    case OpCode::kUFindMsb             :
    case OpCode::kIAdd                 :
    case OpCode::kIAddCarry            :
    case OpCode::kISub                 :
    case OpCode::kISubBorrow           :
    case OpCode::kIAbs                 :
    case OpCode::kINeg                 :
    case OpCode::kIMul                 :
    case OpCode::kSMulExtended         :
    case OpCode::kUMulExtended         :
    case OpCode::kUDiv                 :
    case OpCode::kUMod                 :
    case OpCode::kSMin                 :
    case OpCode::kSMax                 :
    case OpCode::kSClamp               :
    case OpCode::kUMin                 :
    case OpCode::kUMax                 :
    case OpCode::kUClamp               :
    case OpCode::kUMSad                :
    case OpCode::kDrain                : return determineScopeForArgs(op);

    // Loads that observe side effects from other functions still need to take callers into account
    case OpCode::kLdsLoad              :
    case OpCode::kScratchLoad          :
    case OpCode::kOutputLoad           : taintCurrentFunction(); return determineScopeForArgs(op);

    // Stores additionally need to take the scope of the current block into account
    case OpCode::kLdsStore             :
    case OpCode::kBufferStore          :
    case OpCode::kImageStore           :
    case OpCode::kMemoryStore          : taintCurrentFunction(); return determineScopeForArgsAndBlock(op);

    // Feed the resulting scope back into the variable so that loads can be adjusted
    case OpCode::kOutputStore:
    case OpCode::kScratchStore:
      {
        taintCurrentFunction();

        const Scope Result = determineScopeForArgsAndBlock(op);
        adjustScopeForDef(op.getOperand(0U).as<SsaDef>(), Result);
        return Result;
      }

    // Inputs depend on their interpolation mode
    case OpCode::kDclInput       : return determineScopeForInput(op);
    case OpCode::kDclInputBuiltIn: return determineScopeForBuiltIn(op);

    // Input loads can be more uniform than the declaration in some cases
    case OpCode::kInputLoad      : return determineScopeForInputLoad(op);

    // LDS is uniform within a workgroup by definition
    case OpCode::kDclLds         : return Scope::kWorkgroup;

    // For geometry shaders, it would take a proof that outputs receive the same value every time,
    // so just give up and mark them as divergent
    case OpCode::kDclOutput:
    case OpCode::kDclOutputBuiltIn:
      return m_stage == ShaderStage::kGeometry ? Scope::kThread : Scope::kGlobal;

    // Constants, compile-time evaluations, and declarations that have no real meaning for
    // uniformity purposes
    case OpCode::kConstant:
    case OpCode::kUndef:
    case OpCode::kEvalIsSame:
    case OpCode::kEntryPoint:
    case OpCode::kSemantic:
    case OpCode::kDebugName:
    case OpCode::kDebugMemberName:
    case OpCode::kSetCsWorkgroupSize:
    case OpCode::kSetGsInstances:
    case OpCode::kSetGsInputPrimitive:
    case OpCode::kSetGsOutputVertices:
    case OpCode::kSetGsOutputPrimitive:
    case OpCode::kSetPsEarlyFragmentTest:
    case OpCode::kSetPsDepthGreaterEqual:
    case OpCode::kSetPsDepthLessEqual:
    case OpCode::kSetTessPrimitive:
    case OpCode::kSetTessDomain:
    case OpCode::kSetTessControlPoints:
    case OpCode::kSetFpMode:
    case OpCode::kDclSpecConstant:
    case OpCode::kDclPushData:
    case OpCode::kDclSampler:
    case OpCode::kDclCbv:
    case OpCode::kDclSrv:
    case OpCode::kDclUav:
    case OpCode::kDclUavCounter:
    case OpCode::kDclScratch:
    case OpCode::kDclTmp:
    case OpCode::kDclParam:
    case OpCode::kDclXfb:
    case OpCode::kDclInputTarget        : return Scope::kGlobal;

    // Invalid at this point
    case OpCode::kUnknown               :
    case OpCode::kLastDeclarative       :
    case OpCode::kScopedIf              :
    case OpCode::kScopedElse            :
    case OpCode::kScopedEndIf           :
    case OpCode::kScopedLoop            :
    case OpCode::kScopedLoopBreak       :
    case OpCode::kScopedLoopContinue    :
    case OpCode::kScopedEndLoop         :
    case OpCode::kScopedSwitch          :
    case OpCode::kScopedSwitchCase      :
    case OpCode::kScopedSwitchDefault   :
    case OpCode::kScopedSwitchBreak     :
    case OpCode::kScopedEndSwitch       :
    case OpCode::kTmpLoad               :
    case OpCode::kTmpStore              :
    case OpCode::kCount                 : break;
  }

  assert(false);
  return Scope::kThread;
}

auto DivergenceAnalysis::determineScopeForArgs(const Op& op) const -> Scope {
  const uint32t RefCount = op.getFirstLiteralOperandIndex();
  Scope         result   = Scope::kGlobal;

  for (uint32t i = 0U; i < RefCount; i++) {
    result = dakt::min(result, getUniformScopeForDef(op.getOperand(i).as<SsaDef>()));
  }

  return result;
}

auto DivergenceAnalysis::determineScopeForArgsAndBlock(const Op& op) const -> Scope {
  return dakt::min(getUniformScopeForDef(m_current_block), determineScopeForArgs(op));
}

auto DivergenceAnalysis::determineScopeForInputLoad(const Op& op) const -> Scope {
  const Op& input   = m_builder->getOpForOperand(op, 0U);
  const Op& address = m_builder->getOpForOperand(op, 1U);

  if (input.getOpCode() == OpCode::kDclInputBuiltIn && address) {
    const auto Which = input.getOperand(1U).as<BuiltIn>();

    // Thread IDs are uniform in any dimension where the workgroup size is 1
    if (Which == BuiltIn::kGlobalThreadId || Which == BuiltIn::kLocalThreadId) {
      assert(address.isConstant());

      const auto Index = address.getOperand(0U).as<uint32t>();

      if (Index < m_workgroup_size.size() && m_workgroup_size[Index] == 1U) {
        return Scope::kWorkgroup;
      }
    }
  }

  return determineScopeForArgs(op);
}

auto DivergenceAnalysis::determineScopeForInput(const Op& op) const -> Scope {
  switch (m_stage) {
    // Inputs that are not interpolated are the same for all pixels of a quad
    case ShaderStage::kPixel:
      {
        const auto Modes =
          op.getOperand(op.getFirstLiteralOperandIndex() + 2U).as<InterpolationModes>();
        return Modes == InterpolationMode::kFlat ? Scope::kQuad : Scope::kThread;
      }

    // Tessellation and geometry shader inputs are the same for the entire input primitive
    case ShaderStage::kHull:
    case ShaderStage::kDomain:
    case ShaderStage::kGeometry: return Scope::kQuad;

    default                    : return Scope::kThread;
  }
}

auto DivergenceAnalysis::determineScopeForBuiltIn(const Op& op) const -> Scope {
  const bool bIsPrimitiveInput = m_stage == ShaderStage::kHull || m_stage == ShaderStage::kGeometry;

  switch (op.getOperand(1U).as<BuiltIn>()) {
    // Treat position as a regular input, but ignore interpolation. Point size cannot be read in
    // pixel shaders anyway.
    case BuiltIn::kPosition:
    case BuiltIn::kPointSize: return bIsPrimitiveInput ? Scope::kQuad : Scope::kThread;

    // Treat clip and cull distances as regular inputs
    case BuiltIn::kClipDistance:
    case BuiltIn::kCullDistance:
      {
        const bool bIsFlat =
          m_stage
          == ShaderStage::kPixel
          && op.getOperand(op.getFirstLiteralOperandIndex() + 1U).as<InterpolationModes>()
          == InterpolationMode::kFlat;
        return bIsFlat || bIsPrimitiveInput ? Scope::kQuad : Scope::kThread;
      }

    // Inputs that are divergent in nature
    case BuiltIn::kVertexId:
    case BuiltIn::kTessControlPointId:
    case BuiltIn::kTessCoord:
    case BuiltIn::kSampleMask:
    case BuiltIn::kIsFullyCovered:
    case BuiltIn::kPointCoord             : return Scope::kThread;

    // Inputs that are the same for a primitive, including in geometry stages. Quad scope denotes
    // this, even if it has nothing to do with quads outside of pixel shaders. For sample inputs,
    // all pixels of a quad compute the same sample.
    case BuiltIn::kPrimitiveId            :
    case BuiltIn::kInstanceId             :
    case BuiltIn::kGsInstanceId           :
    case BuiltIn::kTessFactorInner        :
    case BuiltIn::kTessFactorOuter        :
    case BuiltIn::kLayerIndex             :
    case BuiltIn::kViewportIndex          :
    case BuiltIn::kIsFrontFace            :
    case BuiltIn::kSampleId               :
    case BuiltIn::kSamplePosition         : return Scope::kQuad;

    // Globally uniform inputs
    case BuiltIn::kGsVertexCountIn        :
    case BuiltIn::kTessControlPointCountIn:
    case BuiltIn::kSampleCount            :
    case BuiltIn::kTessFactorLimit        :
    case BuiltIn::kLegacyAlphaTest        :
    case BuiltIn::kLegacyFog              :
    case BuiltIn::kLegacyClipPlanes       :
    case BuiltIn::kLegacyPointArgs        :
    case BuiltIn::kLegacySamplerState     :
    case BuiltIn::kLegacyTextureStage     :
    case BuiltIn::kLegacyConstBool        :
    case BuiltIn::kLegacyConstInt         :
    case BuiltIn::kLegacyConstFloat       : return Scope::kGlobal;

    case BuiltIn::kWorkgroupId            : return Scope::kWorkgroup;

    // Uniform in a workgroup of a single thread
    case BuiltIn::kGlobalThreadId:
    case BuiltIn::kLocalThreadId:
    case BuiltIn::kLocalThreadIndex:
      return dakt::ranges::all_of(m_workgroup_size, [](uint32t n) -> bool { return n == 1U; })
               ? Scope::kWorkgroup
               : Scope::kThread;

    // Not valid as inputs
    case BuiltIn::kDepth:
    case BuiltIn::kStencilRef: break;
  }

  assert(false);
  return Scope::kThread;
}

auto DivergenceAnalysis::determineScopeForBranch(const Op& op) -> Scope {
  // Only consider the scope of the condition, if any, and of the block
  const Scope BlockScope = getUniformScopeForDef(dakt::exchange(m_current_block, SsaDef()));

  if (op.getOpCode() == OpCode::kBranch || op.getOpCode() == OpCode::kUnreachable) {
    return BlockScope;
  }

  return dakt::min(BlockScope, getUniformScopeForDef(op.getOperand(0U).as<SsaDef>()));
}

auto DivergenceAnalysis::determineScopeForBarrier(const Op& op) -> Scope {
  taintCurrentFunction();

  const Scope ExecScope = getUniformScopeForDef(m_current_block);
  const auto  SyncScope = op.getOperand(0U).as<Scope>();

  if (SyncScope
      > ExecScope
      && SyncScope
      >= Scope::kWorkgroup
      && !dakt::exchange(m_has_non_uniform_barrier, true)) {
    util::logWarn(
      "Barrier ", op.getDef(), " with scope ", SyncScope, " found in block with scope ", ExecScope);
  }

  return ExecScope;
}

auto DivergenceAnalysis::determineScopeForResourceLoad(const Op& op) -> Scope {
  constexpr uint32t kUavFlagsLiteral = 4U;

  const Op&         descriptor       = m_builder->getOpForOperand(op, 0U);
  const Scope       ArgScope         = determineScopeForArgs(op);

  if (descriptor.getType() != ScalarType::kUav) {
    return ArgScope;
  }

  const Op&  uav = m_builder->getOpForOperand(descriptor, 0U);
  const auto Flags =
    uav.getOperand(uav.getFirstLiteralOperandIndex() + kUavFlagsLiteral).as<UavFlags>();

  if (Flags.test(UavFlag::kReadOnly)) {
    return ArgScope;
  }

  // Never consider loads from writable UAVs more than uniform in a subgroup. They could be uniform
  // in a workgroup, but it would take an analysis of barriers to know.
  taintCurrentFunction();
  return dakt::min(ArgScope, Scope::kSubgroup);
}

auto DivergenceAnalysis::determineScopeForDerivative(const Op& op) -> Scope {
  // Coarse derivatives are always uniform in a quad, and derivatives of inputs that are uniform in
  // a quad are zero
  if (determineScope(m_builder->getOpForOperand(op, 0U)) >= Scope::kQuad) {
    return Scope::kGlobal;
  }

  return op.getOperand(1U).as<DerivativeMode>() == DerivativeMode::kCoarse ? Scope::kQuad
                                                                           : Scope::kThread;
}

auto DivergenceAnalysis::determineScopeForCall(const Op& op) -> Scope {
  const Op& function     = m_builder->getOpForOperand(op, 0U);
  NodeInfo& functionInfo = m_node_scopes.at(function.getDef());

  // Taint the caller if the function is not pure
  if (functionInfo.tainted) {
    taintCurrentFunction();

    functionInfo.callScope =
      dakt::min(functionInfo.callScope, getUniformScopeForDef(m_current_block));
  }

  // The function could return divergent results even for uniform inputs
  const uint32t RefCount = op.getFirstLiteralOperandIndex();
  Scope         result   = getUniformScopeForDef(function.getDef());

  for (uint32t i = 1U; i < RefCount; i++) {
    const Scope ParamScope = getUniformScopeForDef(op.getOperand(i).as<SsaDef>());

    if (functionInfo.tainted) {
      adjustScopeForDef(function.getOperand(i - 1U).as<SsaDef>(), ParamScope);
    }

    result = dakt::min(result, ParamScope);
  }

  return result;
}

auto DivergenceAnalysis::determineScopeForBlock(const Op& op) const -> Scope {
  // For merge blocks, if the block immediately post-dominates its header, i.e. if none of the
  // conditional branches of a structure return, then assume that the block inherits the divergence
  // properties of its header.
  //
  // This is not entirely correct for control flow that is uniform in a subgroup, however barriers
  // can be inserted or maximum reconvergence can be enabled when lowering to SPIR-V if that ever
  // becomes an issue.
  Scope functionScope = m_node_scopes.at(m_current_function).callScope;

  if (m_patch_constant_function == m_current_function) {
    functionScope = dakt::min(functionScope, Scope::kQuad);
  }

  Scope blockScope = functionScope;

  for (const Op& use : m_builder->getUses(op.getDef())) {
    if (isBranchInstruction(use.getOpCode())) {
      // Inherit the scope from all branches that target the block
      blockScope = dakt::min(blockScope, getUniformScopeForDef(use.getDef()));
    }

    if (use.getOpCode() != OpCode::kLabel) {
      continue;
    }

    const auto Kind    = use.getOperand(use.getFirstLiteralOperandIndex()).as<Construct>();
    const bool bIsLoop = Kind == Construct::kStructuredLoop;

    if (op.getDef()
        == use.getOperand(0U).as<SsaDef>()
        && m_dominance->postDominates(op.getDef(), use.getDef())) {
      return bIsLoop ? determineScopeForLoopMerge(use, functionScope)
                     : getUniformScopeForDef(use.getDef());
    }

    // A loop iteration will either continue or leave the loop, thus the condition to leave the
    // loop has the same scope as the one to continue
    if (bIsLoop && op.getDef() == use.getOperand(1U).as<SsaDef>()) {
      return getLoopExitScope(use);
    }
  }

  return blockScope;
}

auto DivergenceAnalysis::determineScopeForLoopMerge(const Op& loopHeader, Scope functionScope) const
  -> Scope {
  // The continue condition may not be uniform, but the merge block may be uniform regardless. Look
  // at the branches to the loop header that are not from the continue block.
  const auto ContinueBlock = loopHeader.getOperand(1U).as<SsaDef>();
  Scope      result        = functionScope;

  for (const Op& use : m_builder->getUses(loopHeader.getDef())) {
    if (m_dominance->getBlockForDef(use.getDef()) != ContinueBlock) {
      result = dakt::min(result, getUniformScopeForDef(use.getDef()));
    }
  }

  return result;
}

auto DivergenceAnalysis::getLoopExitScope(const Op& loopHeader) const -> Scope {
  // Check the divergence of all branches to the merge block
  const auto MergeBlock = loopHeader.getOperand(0U).as<SsaDef>();
  Scope      result     = getUniformScopeForDef(MergeBlock);

  for (const Op& use : m_builder->getUses(MergeBlock)) {
    if (isBranchInstruction(use.getOpCode())) {
      result = dakt::min(result, getUniformScopeForDef(use.getDef()));
    }
  }

  return result;
}

void DivergenceAnalysis::taintCurrentFunction() {
  m_node_scopes.at(m_current_function).tainted = true;
}

auto DivergenceAnalysis::adjustScopeForDef(SsaDef def, Scope scope) -> bool {
  Scope& uniformScope = m_node_scopes.at(def).uniformScope;

  if (uniformScope <= scope) {
    return false;
  }

  uniformScope = scope;
  return true;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
