/// @file remove_unused.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Removes instructions whose result is not used
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cassert>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/remove_unused.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// @returns Whether an instruction only describes another one, and can be removed with it
auto isDebugInstruction(const Op& op) -> bool {
  return op.getOpCode()
         == OpCode::kDebugName
         || op.getOpCode()
         == OpCode::kDebugMemberName
         || op.getOpCode()
         == OpCode::kSemantic;
}

/// @returns Whether an instruction is control flow. It cannot be optimized away, but it also does
///          not strictly have side effects for functions.
auto isControlFlow(OpCode opCode) -> bool {
  switch (opCode) {
    case OpCode::kLabel:
    case OpCode::kBranch:
    case OpCode::kBranchConditional:
    case OpCode::kSwitch:
    case OpCode::kUnreachable:
    case OpCode::kReturn:
    case OpCode::kScopedIf:
    case OpCode::kScopedElse:
    case OpCode::kScopedEndIf:
    case OpCode::kScopedLoop:
    case OpCode::kScopedLoopBreak:
    case OpCode::kScopedLoopContinue:
    case OpCode::kScopedEndLoop:
    case OpCode::kScopedSwitch:
    case OpCode::kScopedSwitchCase:
    case OpCode::kScopedSwitchDefault:
    case OpCode::kScopedSwitchBreak:
    case OpCode::kScopedEndSwitch    : return true;
    default                          : return false;
  }
}

/// @brief Mode of a floating point type, and whether any instruction returns the type
struct FloatMode {
    ScalarType type = ScalarType::kUnknown;
    SsaDef     mode;
    bool       used = false;
};

} // namespace

void RemoveUnusedPass::run() {
  // Gather ops that are unused as-is
  dakt::vector<SsaDef> ops;

  SsaDef               function;
  bool                 sideEffects = false;

  for (const Op& op : *m_builder) {
    if (isControlFlow(op.getOpCode())) {
      continue;
    }

    switch (op.getOpCode()) {
      case OpCode::kFunction:
        sideEffects = false;
        function    = op.getDef();
        break;

      case OpCode::kFunctionEnd:
        m_functions_with_side_effects.emplace_back(function, sideEffects);
        function = SsaDef();
        break;

      // We can safely remove LDS/Scratch variables if they are only
      // written, because those writes have no observable effect
      case OpCode::kDclLds:
      case OpCode::kDclScratch:
        if (canRemoveVariable(op)) {
          m_builder->getUses(op.getDef(), ops);
        }
        break;

      default:
        sideEffects = sideEffects || hasSideEffect(op);

        if (canRemoveOp(op)) {
          ops.push_back(op.getDef());
        }
    }
  }

  // Recursively remove unused operations and any of their
  // operands that may become unused as a result
  while (!ops.empty()) {
    const Op Current = m_builder->getOp(ops.back());
    ops.pop_back();

    // We might enqueue some ops redundantly if they are used in an instruction multiple times.
    // Since this pass does not change the definitions of existing ops, this is safe.
    if (!Current) {
      continue;
    }

    removeOp(Current.getDef());

    for (uint32t i = 0U; i < Current.getFirstLiteralOperandIndex(); i++) {
      const auto Operand = Current.getOperand(i).as<SsaDef>();

      if (canRemoveOp(m_builder->getOp(Operand))) {
        ops.push_back(Operand);
      }
    }
  }
}

void RemoveUnusedPass::removeUnusedFloatModes() {
  dakt::array<FloatMode, 3U> modes = {
   {
    {.type = ScalarType::kF16, .mode = {}, .used = false},
    {.type = ScalarType::kF32, .mode = {}, .used = false},
    {.type = ScalarType::kF64, .mode = {}, .used = false},
    }
  };

  for (const Op& op : *m_builder) {
    for (FloatMode& mode : modes) {
      if (op.getOpCode() != OpCode::kSetFpMode) {
        // Scan return type of each instruction
        for (uint32t i = 0U; i < op.getType().getStructMemberCount(); i++) {
          mode.used = mode.used || op.getType().getBaseType(i).getBaseType() == mode.type;
        }
      } else if (op.getType() == mode.type) {
        mode.mode = op.getDef();
      }
    }

    // If we finished scanning declarations, exit early once we
    // know that all declared float modes are actively used
    if (!op.isDeclarative() && dakt::ranges::all_of(modes, [](const FloatMode& mode) -> bool {
          return mode.used || !mode.mode;
        })) {
      return;
    }
  }

  for (const FloatMode& mode : modes) {
    if (mode.mode && !mode.used) {
      m_builder->remove(mode.mode);
    }
  }
}

void RemoveUnusedPass::runPass(Builder& builder) {
  RemoveUnusedPass(builder).run();
}

void RemoveUnusedPass::runRemoveUnusedFloatModePass(Builder& builder) {
  RemoveUnusedPass(builder).removeUnusedFloatModes();
}

auto RemoveUnusedPass::canRemoveVariable(const Op& op) const -> bool {
  return dakt::ranges::all_of(m_builder->getUses(op.getDef()),
                              [](const Op& use) -> bool { return use.getType().isVoidType(); });
}

auto RemoveUnusedPass::canRemoveOp(const Op& op) const -> bool {
  return op
         && dakt::ranges::all_of(m_builder->getUses(op.getDef()), isDebugInstruction)
         && !hasSideEffect(op);
}

void RemoveUnusedPass::removeOp(SsaDef def) {
  constexpr usize                       kMaxEmbeddedUses = 16U;
  SmallVector<SsaDef, kMaxEmbeddedUses> uses;
  m_builder->getUses(def, uses);

  for (const SsaDef Use : uses) {
    assert(isDebugInstruction(m_builder->getOp(Use)));
    m_builder->remove(Use);
  }

  m_builder->remove(def);
}

auto RemoveUnusedPass::functionHasSideEffects(const Op& op) const -> bool {
  for (const auto& [function, sideEffects] : m_functions_with_side_effects) {
    if (function == op.getDef()) {
      return sideEffects;
    }
  }

  // Be conservative and assume that any function we
  // haven't encountered yet cannot be optimized away
  return true;
}

auto RemoveUnusedPass::hasSideEffect(const Op& op) const -> bool {
  if (isControlFlow(op.getOpCode())) {
    return true;
  }

  switch (op.getOpCode()) {
    case OpCode::kUnknown:
    case OpCode::kLastDeclarative:
    case OpCode::kCount                 : assert(false); return true;

    // Keep calls if they may have side effects
    case OpCode::kFunctionCall          : return functionHasSideEffects(m_builder->getOpForOperand(op, 0U));

    // Debug instructions for instructions that may be in use. We remove these
    // explicitly when removing instructions that are actually not in use.
    case OpCode::kDebugName             :
    case OpCode::kDebugMemberName       :

    // Declarations that we need in the final binary
    case OpCode::kEntryPoint            :
    case OpCode::kSemantic              :
    case OpCode::kSetCsWorkgroupSize    :
    case OpCode::kSetGsInstances        :
    case OpCode::kSetGsInputPrimitive   :
    case OpCode::kSetGsOutputVertices   :
    case OpCode::kSetGsOutputPrimitive  :
    case OpCode::kSetPsEarlyFragmentTest:
    case OpCode::kSetPsDepthGreaterEqual:
    case OpCode::kSetPsDepthLessEqual   :
    case OpCode::kSetTessPrimitive      :
    case OpCode::kSetTessDomain         :
    case OpCode::kSetTessControlPoints  :
    case OpCode::kSetFpMode             :
    case OpCode::kDclOutput             :
    case OpCode::kDclOutputBuiltIn      :
    case OpCode::kDclXfb                :
    case OpCode::kFunction              :
    case OpCode::kFunctionEnd           :

    // Synchronization
    case OpCode::kBarrier               :
    case OpCode::kRovScopedLockBegin    :
    case OpCode::kRovScopedLockEnd      :

    // Stores
    case OpCode::kTmpStore              :
    case OpCode::kScratchStore          :
    case OpCode::kLdsStore              :
    case OpCode::kOutputStore           :
    case OpCode::kBufferStore           :
    case OpCode::kMemoryStore           :
    case OpCode::kImageStore            :

    // Atomics
    case OpCode::kLdsAtomic             :
    case OpCode::kBufferAtomic          :
    case OpCode::kImageAtomic           :
    case OpCode::kCounterAtomic         :
    case OpCode::kMemoryAtomic          :

    // Vertex and primitive export, and demotion of pixels
    case OpCode::kEmitVertex            :
    case OpCode::kEmitPrimitive         :
    case OpCode::kDemote                :

    // Debug drain
    case OpCode::kDrain                 : return true;

    // Other declarations, loads and arithmetic
    default                             : return false;
  }
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
