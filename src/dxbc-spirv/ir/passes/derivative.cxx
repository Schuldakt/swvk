/// @file derivative.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Moves derivatives out of non-uniform control flow
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <map>
#include <span>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/divergence.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/derivative.hxx>
#include <dxbc-spirv/ir/utils.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

// Operands of image sample instructions
constexpr uint32t kSampleCoordOperand       = 3U;
constexpr uint32t kSampleLodExplicitOperand = 5U;
constexpr uint32t kSampleLodBiasOperand     = 6U;
constexpr uint32t kSampleDerivXOperand      = 8U;
constexpr uint32t kSampleDerivYOperand      = 9U;

/// @brief How an instruction that a derivative depends on can be moved
enum class OpClass : uint8t {
  kUnexpected,
  /// Cannot be moved
  kFixed,
  /// Has no operands, and is available everywhere
  kConstant,
  kFunctionCall,
  kDescriptorLoad,
  /// Can be moved if the resource is read-only
  kResourceLoad,
  kInterpolation,
  /// Load from a variable that is never written
  kVariableLoad,
  kArithmetic,
  /// Can trivially consume an input or constant, and may be added by other passes
  kConversion,
};

[[nodiscard]] auto classifyOp(OpCode opCode) noexcept -> OpClass {
  switch (opCode) {
    case OpCode::kConstant:
    case OpCode::kUndef                : return OpClass::kConstant;

    // Phis are only fine if they already dominate the target block. Specialization constants could
    // be used there, but upstream does not move instructions that depend on them.
    case OpCode::kPhi                  :
    case OpCode::kDclSpecConstant      :
    case OpCode::kOutputLoad           :
    case OpCode::kScratchLoad          :
    case OpCode::kLdsLoad              :
    case OpCode::kLdsAtomic            :
    case OpCode::kBufferAtomic         :
    case OpCode::kImageAtomic          :
    case OpCode::kCounterAtomic        :
    case OpCode::kMemoryLoad           :
    case OpCode::kMemoryAtomic         : return OpClass::kFixed;

    case OpCode::kFunctionCall         : return OpClass::kFunctionCall;
    case OpCode::kDescriptorLoad       : return OpClass::kDescriptorLoad;

    case OpCode::kBufferLoad           :
    case OpCode::kImageLoad            : return OpClass::kResourceLoad;

    case OpCode::kInterpolateAtCentroid:
    case OpCode::kInterpolateAtSample  :
    case OpCode::kInterpolateAtOffset  : return OpClass::kInterpolation;

    case OpCode::kParamLoad            :
    case OpCode::kPushDataLoad         :
    case OpCode::kConstantLoad         :
    case OpCode::kInputLoad            :
    case OpCode::kInputTargetLoad      : return OpClass::kVariableLoad;

    case OpCode::kCompositeExtract     :
    case OpCode::kCompositeConstruct   :
    case OpCode::kConvertFtoF          :
    case OpCode::kConsumeAs            :
    case OpCode::kCast                 :
    case OpCode::kDrain                : return OpClass::kConversion;

    case OpCode::kConvertFtoI          :
    case OpCode::kConvertItoF          :
    case OpCode::kConvertItoI          :
    case OpCode::kConvertF32toPackedF16:
    case OpCode::kConvertPackedF16toF32:
    case OpCode::kCheckSparseAccess    :
    case OpCode::kBufferQuerySize      :
    case OpCode::kImageQuerySize       :
    case OpCode::kImageQueryMips       :
    case OpCode::kImageQuerySamples    :
    case OpCode::kImageSample          :
    case OpCode::kImageGather          :
    case OpCode::kImageComputeLod      :
    case OpCode::kPointer              :
    case OpCode::kDerivX               :
    case OpCode::kDerivY               :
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
    case OpCode::kEvalIsSame           : return OpClass::kArithmetic;

    default                            : return OpClass::kUnexpected;
  }
}

/// @returns Whether the result depends on derivatives that the hardware computes implicitly, or on
///          the values that other pixels in the quad have
[[nodiscard]] auto opRequiresQuadUniformControlFlow(const Op& op) -> bool {
  switch (op.getOpCode()) {
    case OpCode::kDerivX:
    case OpCode::kDerivY:
    case OpCode::kImageComputeLod: return true;

    case OpCode::kImageSample:
      return !op.getOperand(kSampleLodExplicitOperand).as<SsaDef>()
             && (!op.getOperand(kSampleDerivXOperand).as<SsaDef>()
                 || !op.getOperand(kSampleDerivYOperand).as<SsaDef>());

    default: return false;
  }
}

} // namespace

DerivativePass::DerivativePass(Builder& builder, const Options& options)
    : m_builder(&builder)
    , m_options(options)
    , m_dominance(builder)
    , m_divergence(builder, m_dominance) {
}

auto DerivativePass::run() -> bool {
  bool  progress          = false;
  Scope currentBlockScope = Scope::kGlobal;

  // Gather instructions that can and need to be moved
  auto iter               = m_builder->getCode().first;

  while (iter != m_builder->end()) {
    const OpCode Code = iter->getOpCode();

    if ((Code == OpCode::kDerivX || Code == OpCode::kDerivY)
        && derivativeIsZeroForArg(m_builder->getOpForOperand(*iter, 0U))) {
      iter = m_builder->iter(
        m_builder->rewriteDef(iter->getDef(), m_builder->makeConstantZero(iter->getType())));
      progress = true;
      continue;
    }

    if (Code == OpCode::kLabel) {
      currentBlockScope = m_divergence.getUniformScopeForDef(iter->getDef());
    } else if (isBlockTerminator(Code)) {
      currentBlockScope = Scope::kGlobal;
    } else if (currentBlockScope < Scope::kQuad && opRequiresQuadUniformControlFlow(*iter)) {
      const SsaDef Dominator = findUniformDominator(iter->getDef());

      if (Dominator && canHoistDerivativeOp(*iter, Dominator)) {
        hoistInstruction(*iter, Dominator);
      }
    }

    ++iter;
  }

  if (m_op_blocks.empty()) {
    return progress;
  }

  relocateInstructions();
  return true;
}

auto DerivativePass::runPass(Builder& builder, const Options& options) -> bool {
  for (const Op& op : builder.getDeclarations()) {
    if (op.getOpCode() == OpCode::kEntryPoint) {
      return op.getOperand(op.getFirstLiteralOperandIndex()).as<ShaderStage>()
             == ShaderStage::kPixel
             && DerivativePass(builder, options).run();
    }
  }

  return false;
}

auto DerivativePass::getBlockForDef(SsaDef def) const -> SsaDef {
  const SsaDef Block = m_dominance.getBlockForDef(def);

  // There is no information about instructions that this pass added
  return Block ? Block : findContainingBlock(*m_builder, def);
}

auto DerivativePass::findUniformDominator(SsaDef def) const -> SsaDef {
  SsaDef block = m_dominance.getBlockForDef(def);

  while (block && m_divergence.getUniformScopeForDef(block) < Scope::kQuad) {
    block = m_dominance.getImmediateDominator(block);
  }

  return block;
}

void DerivativePass::hoistInstruction(const Op& op, SsaDef block) {
  if (op.getOpCode() == OpCode::kImageSample) {
    hoistImplicitLod(op, block);
  } else {
    m_op_blocks.emplace(op.getDef(), block);
  }
}

void DerivativePass::hoistImplicitLod(const Op& op, SsaDef block) {
  const Op& coord = m_builder->getOpForOperand(op, kSampleCoordOperand);
  assert(coord && coord.getType().isBasicType());

  Derivatives derivatives;

  if (m_divergence.getUniformScopeForDef(coord.getDef()) < Scope::kQuad) {
    derivatives = computeCoordDerivatives(op, coord, block);
  } else {
    // Derivatives of uniform values are zero
    derivatives.dx = m_builder->makeConstantZero(coord.getType());
    derivatives.dy = derivatives.dx;
  }

  Op newOp(op);
  newOp.setOperand(kSampleLodBiasOperand, SsaDef());
  newOp.setOperand(kSampleDerivXOperand, derivatives.dx);
  newOp.setOperand(kSampleDerivYOperand, derivatives.dy);
  m_builder->rewriteOp(op.getDef(), dakt::move(newOp));
}

auto DerivativePass::computeCoordDerivatives(const Op& sampleOp, const Op& coord, SsaDef block)
  -> Derivatives {
  assert(!m_builder->getOpForOperand(sampleOp, kSampleLodExplicitOperand));

  const SsaDef    Ref       = sampleOp.getDef();
  const BasicType CoordType = coord.getType().getBaseType(0U);
  const Type      Scalar(CoordType.getBaseType());

  // Scaling the derivatives has the same effect as a bias
  const Op& lodBias = m_builder->getOpForOperand(sampleOp, kSampleLodBiasOperand);
  SsaDef    scale;

  if (lodBias) {
    scale = m_builder->addBefore(Ref, Op::makeFExp2(lodBias.getType(), lodBias.getDef()));
  }

  Op dxComposite(OpCode::kCompositeConstruct, Type(CoordType));
  Op dyComposite(OpCode::kCompositeConstruct, Type(CoordType));

  for (uint32t i = 0U; i < CoordType.getVectorSize(); i++) {
    SsaDef component = coord.getDef();

    if (CoordType.isVector()) {
      component =
        coord.getOpCode() == OpCode::kCompositeConstruct
          ? coord.getOperand(i).as<SsaDef>()
          : m_builder->addBefore(
              Ref, Op::makeCompositeExtract(Scalar, component, m_builder->makeConstant(i)));
    }

    SsaDef dx =
      m_builder->addBefore(Ref, Op::makeDerivX(Scalar, component, DerivativeMode::kCoarse));
    SsaDef dy =
      m_builder->addBefore(Ref, Op::makeDerivY(Scalar, component, DerivativeMode::kCoarse));

    // Only move the derivatives, not the scaling
    m_op_blocks.emplace(dx, block);
    m_op_blocks.emplace(dy, block);

    if (scale) {
      dx = m_builder->addBefore(Ref, Op::makeFMul(Scalar, dx, scale));
      dy = m_builder->addBefore(Ref, Op::makeFMul(Scalar, dy, scale));
    }

    dxComposite.addOperand(dx);
    dyComposite.addOperand(dy);
  }

  if (!CoordType.isVector()) {
    return {.dx = dxComposite.getOperand(0U).as<SsaDef>(),
            .dy = dyComposite.getOperand(0U).as<SsaDef>()};
  }

  const SsaDef Dx = m_builder->addBefore(Ref, dakt::move(dxComposite));
  const SsaDef Dy = m_builder->addBefore(Ref, dakt::move(dyComposite));
  return {.dx = Dx, .dy = Dy};
}

void DerivativePass::relocateInstructions() {
  RelocationQueue queue;

  for (const auto& [def, block] : m_op_blocks) {
    queue.push_back({.def = def, .block = block});
  }

  queueOperands(queue);

  // Operands come after the instructions that use them, so start at the end
  dakt::map<Relocation, SsaDef> relocatedOps;

  while (!queue.empty()) {
    const Relocation Entry = queue.back();
    queue.pop_back();

    if (relocatedOps.contains(Entry)) {
      continue;
    }

    // Use operands that were moved to the same block
    Op op(m_builder->getOp(Entry.def));

    for (uint32t i = 0U; i < op.getFirstLiteralOperandIndex(); i++) {
      const auto Operand =
        relocatedOps.find({.def = op.getOperand(i).as<SsaDef>(), .block = Entry.block});

      if (Operand != relocatedOps.end()) {
        op.setOperand(i, Operand->second);
      }
    }

    relocatedOps.emplace(
      Entry, m_builder->addBefore(m_dominance.getBlockTerminator(Entry.block), dakt::move(op)));
  }

  for (const auto& [def, block] : m_op_blocks) {
    m_builder->rewriteDef(def, relocatedOps.at({.def = def, .block = block}));
  }
}

void DerivativePass::queueOperands(RelocationQueue& queue) const {
  // The queue grows while operands are added
  for (usize i = 0U; i < queue.size(); i++) {
    const Relocation Entry = queue[i];
    const Op&        op    = m_builder->getOp(Entry.def);

    for (uint32t j = 0U; j < op.getFirstLiteralOperandIndex(); j++) {
      const Op& arg = m_builder->getOpForOperand(op, j);

      if (!arg || arg.isDeclarative() || arg.getOpCode() == OpCode::kFunction) {
        continue;
      }

      if (m_dominance.dominates(getBlockForDef(arg.getDef()), Entry.block)) {
        continue;
      }

      assert(arg.getOpCode() != OpCode::kPhi);

      // Entries before the current one do not count, since operands have to be moved before the
      // instructions that use them
      const Relocation ArgEntry = {.def = arg.getDef(), .block = Entry.block};

      if (!dakt::ranges::contains(dakt::span(queue).subspan(i), ArgEntry)) {
        queue.push_back(ArgEntry);
      }
    }
  }
}

auto DerivativePass::canHoistDerivativeOp(const Op& derivOp, SsaDef dstBlock) const -> bool {
  // An instruction can be moved if all of its operands are available in the destination block, or
  // can be moved there as well
  DefQueue queue;
  bool     allowComplexInput = m_options.hoistNontrivialImplicitLodOps;

  if (derivOp.getOpCode() == OpCode::kImageSample) {
    // The instruction itself stays and gets explicit derivatives
    queue.push_back(derivOp.getOperand(kSampleCoordOperand).as<SsaDef>());
  } else {
    if (derivOp.getOpCode() != OpCode::kImageComputeLod) {
      allowComplexInput = m_options.hoistNontrivialDerivativeOps;
    }

    for (uint32t i = 0U; i < derivOp.getFirstLiteralOperandIndex(); i++) {
      queue.push_back(derivOp.getOperand(i).as<SsaDef>());
    }
  }

  for (usize i = 0U; i < queue.size(); i++) {
    const Op& arg = m_builder->getOp(queue[i]);

    // Operands can be null. Do not process the same one twice.
    if (!arg || dakt::ranges::contains(dakt::span(queue).first(i), arg.getDef())) {
      continue;
    }

    if (!arg.isDeclarative() && m_dominance.dominates(getBlockForDef(arg.getDef()), dstBlock)) {
      continue;
    }

    if (!queueMovableOperands(arg, allowComplexInput, queue)) {
      return false;
    }
  }

  return true;
}

auto DerivativePass::queueMovableOperands(const Op& op,
                                          bool      allowComplexInput,
                                          DefQueue& queue) const -> bool {
  uint32t firstOperand = 0U;

  switch (classifyOp(op.getOpCode())) {
    case OpClass::kUnexpected: assert(false); return false;

    case OpClass::kFixed     : return false;

    case OpClass::kConstant  : return true;

    case OpClass::kFunctionCall:
      // The function must not have side effects
      if (!allowComplexInput
          || !m_divergence.functionIsPure(m_builder->getOpForOperand(op, 0U).getDef())) {
        return false;
      }

      firstOperand = 1U;
      break;

    case OpClass::kDescriptorLoad:
      if (!m_options.hoistDescriptorLoads) {
        return false;
      }

      firstOperand = 1U;
      break;

    case OpClass::kResourceLoad:
      if (!allowComplexInput || !isReadOnlyResource(m_builder->getOpForOperand(op, 0U))) {
        return false;
      }

      break;

    case OpClass::kInterpolation:
      if (!allowComplexInput) {
        return false;
      }

      firstOperand = 1U;
      break;

    case OpClass::kVariableLoad: firstOperand = 1U; break;

    case OpClass::kArithmetic:
      if (!allowComplexInput) {
        return false;
      }

      break;

    case OpClass::kConversion: break;
  }

  for (uint32t i = firstOperand; i < op.getFirstLiteralOperandIndex(); i++) {
    queue.push_back(op.getOperand(i).as<SsaDef>());
  }

  return true;
}

auto DerivativePass::isReadOnlyResource(const Op& descriptor) const -> bool {
  constexpr uint32t kUavFlagsOperand = 5U;

  assert(descriptor.getOpCode() == OpCode::kDescriptorLoad);

  if (descriptor.getType() == ScalarType::kUavCounter) {
    return false;
  }

  if (descriptor.getType() != ScalarType::kUav) {
    return true;
  }

  const Op& resource = m_builder->getOpForOperand(descriptor, 0U);
  assert(resource.getOpCode() == OpCode::kDclUav);

  return resource.getOperand(kUavFlagsOperand).as<UavFlags>().test(UavFlag::kReadOnly);
}

auto DerivativePass::derivativeIsZeroForArg(const Op& op) const -> bool {
  if (m_divergence.getUniformScopeForDef(op.getDef()) < Scope::kQuad) {
    return false;
  }

  // The derivative of an infinity or NaN is not zero
  if (op.getFlags().all(OpFlag::kNoNan, OpFlag::kNoInf)) {
    return true;
  }

  if (!op.isConstant() || op.getType().getBaseType(0U).getBaseType() != ScalarType::kF32) {
    return false;
  }

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    if (!dakt::isfinite(op.getOperand(i).as<float>())) {
      return false;
    }
  }

  return true;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
