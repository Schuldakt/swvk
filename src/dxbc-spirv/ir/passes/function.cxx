/// @file function.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Turns shared temporaries into parameters, and removes unused parameters
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <functional>
#include <ranges>
#include <set>
#include <span>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/function.hxx>
#include <dxbc-spirv/ir/passes/propagate_types.hxx>
#include <dxbc-spirv/ir/passes/remove_unused.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

void FunctionCleanupPass::resolveSharedTemps() {
  gatherSharedTempUses();
  propagateSharedTempUses();
  determineFunctionCallDepth();
  orderFunctionsByCallDepth();

  // Order functions by call depth in decending order. This is necessary
  // since processing function calls will insert new temp load/store ops,
  // so we need to process most deeply nested functions first.
  SmallVector<FunctionDepth, kMaxEmbeddedFunctions> functions;

  for (const auto& [function, depth] : m_call_depth) {
    if (!isEntryPointFunction(function)) {
      functions.emplace_back(function, depth);
    }
  }

  dakt::ranges::sort(functions, dakt::ranges::greater(), &FunctionDepth::second);

  for (const auto& [function, depth] : functions) {
    resolveSharedTempsForFunction(function);
  }
}

void FunctionCleanupPass::runResolveSharedTempPass(Builder& builder) {
  FunctionCleanupPass(builder).resolveSharedTemps();
}

auto FunctionCleanupPass::removeUnusedParameters() -> bool {
  bool              progress = false;

  ParamSet          usedParams;
  dakt::set<SsaDef> functions;

  for (const Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() != OpCode::kDclParam) {
      continue;
    }

    for (const Op& use : m_builder->getUses(op.getDef())) {
      if (use.getOpCode() == OpCode::kParamLoad) {
        usedParams.emplace(use.getOperand(0U).as<SsaDef>(), op.getDef());
      } else if (use.getOpCode() == OpCode::kFunction) {
        functions.insert(use.getDef());
      }
    }
  }

  for (const SsaDef Function : functions) {
    const Op OldFunction = m_builder->getOp(Function);
    Op       newFunction = Op::makeFunction(Type());

    // Remove unused parameters from the declaration
    for (uint32t i = 0U; i < OldFunction.getFirstLiteralOperandIndex(); i++) {
      const auto Param = OldFunction.getOperand(i).as<SsaDef>();

      if (usedParams.contains({Function, Param})) {
        newFunction.addParam(Param);
      }
    }

    // Remove return values if the function result is never used
    if (usesReturnValue(OldFunction)) {
      newFunction.setType(OldFunction.getType());
    } else {
      removeReturnValue(Function);
    }

    // Skip expensive stuff below if the function doesn't change
    if (newFunction.isEquivalent(OldFunction)) {
      continue;
    }

    for (const SsaDef Call : getFunctionCalls(Function)) {
      removeParametersFromCall(Call, OldFunction, newFunction.getType(), usedParams);
    }

    m_builder->rewriteOp(Function, dakt::move(newFunction));
    progress = true;
  }

  if (progress) {
    RemoveUnusedPass::runPass(*m_builder);
  }

  return progress;
}

auto FunctionCleanupPass::runRemoveParameterPass(Builder& builder) -> bool {
  return FunctionCleanupPass(builder).removeUnusedParameters();
}

void FunctionCleanupPass::gatherSharedTempUses() {
  SsaDef function;
  bool   entryPoint = false;

  for (const Op& op : m_builder->getCode()) {
    switch (op.getOpCode()) {
      case OpCode::kFunction:
        function   = op.getDef();
        entryPoint = isEntryPointFunction(function);
        m_call_depth.emplace(function, 0U);
        break;

      case OpCode::kFunctionEnd:
        m_function_ends.emplace(function, op.getDef());
        function   = SsaDef();
        entryPoint = false;
        break;

      case OpCode::kTmpLoad:
      case OpCode::kTmpStore:
        if (!entryPoint) {
          insertUnique(m_function_temps, function, op.getOperand(0U).as<SsaDef>());
        }
        break;

      case OpCode::kFunctionCall:
        insertUnique(m_function_calls, function, op.getOperand(0U).as<SsaDef>());
        break;
      default: break;
    }
  }
}

void FunctionCleanupPass::propagateSharedTempUses() {
  // A function also uses the temporaries of all functions that it calls
  bool progress = true;

  while (progress) {
    progress = false;

    for (const auto& [caller, callee] : m_function_calls) {
      const auto [First, Last] = m_function_temps.equal_range(callee);

      for (const auto& [function, temp] : dakt::ranges::subrange(First, Last)) {
        progress |= insertUnique(m_function_temps, caller, temp);
      }
    }
  }
}

void FunctionCleanupPass::resolveSharedTempsForFunction(SsaDef function) {
  // Create a local variable for each temporary used
  SmallVector<TmpParamInfo, kMaxEmbeddedFunctions> temps;

  const auto [First, Last] = m_function_temps.equal_range(function);

  for (const auto& [key, temp] : dakt::ranges::subrange(First, Last)) {
    const Op& decl = m_builder->getOp(temp);
    assert(decl.getType().isBasicType());

    const SsaDef Local =
      m_builder->add(Op::makeDclTmp(decl.getType(), decl.getOperand(0U).as<SsaDef>()));
    temps.push_back({.type = BasicType(), .sharedTemp = temp, .localTemp = Local});
  }

  if (temps.empty()) {
    return;
  }

  // Rewrite all uses of shared temporaries within the function
  rewriteSharedTempUses(function, temps);
  resolveLocalTempTypes(temps);

  adjustFunctionCallsForSharedTemps(function, temps);
  adjustFunctionForSharedTemps(function, temps);
}

auto FunctionCleanupPass::isEntryPointFunction(SsaDef function) const -> bool {
  assert(m_builder->getOp(function).getOpCode() == OpCode::kFunction);

  return dakt::ranges::any_of(m_builder->getUses(function), [](const Op& use) -> bool {
    return use.getOpCode() == OpCode::kEntryPoint;
  });
}

void FunctionCleanupPass::rewriteSharedTempUses(SsaDef function, dakt::span<TmpParamInfo> temps) {
  for (auto iter = findFunctionStart(function); iter->getOpCode() != OpCode::kFunctionEnd; ++iter) {
    if (iter->getOpCode() != OpCode::kTmpLoad && iter->getOpCode() != OpCode::kTmpStore) {
      continue;
    }

    const auto Temp = iter->getOperand(0U).as<SsaDef>();

    for (TmpParamInfo& param : temps) {
      if (param.sharedTemp == Temp) {
        Op op = *iter;
        op.setOperand(0U, param.localTemp);
        m_builder->rewriteOp(iter->getDef(), dakt::move(op));

        param.type = determineLocalTempType(param.type, *iter);
        break;
      }
    }
  }
}

void FunctionCleanupPass::resolveLocalTempTypes(dakt::span<TmpParamInfo> temps) const {
  for (TmpParamInfo& param : temps) {
    if (param.type.isVoidType()) {
      param.type = m_builder->getOp(param.sharedTemp).getType().getBaseType(0U);
    }

    if (param.type.isUnknownType()) {
      param.type = BasicType(ScalarType::kU32, param.type.getVectorSize());
    }
  }
}

void FunctionCleanupPass::adjustFunctionCallsForSharedTemps(SsaDef                         function,
                                                            dakt::span<const TmpParamInfo> temps) {
  // The function itself still uses the old declaration etc
  const Type OldReturnType = m_builder->getOp(function).getType();
  Type       newReturnType = OldReturnType;

  for (const TmpParamInfo& param : temps) {
    newReturnType.addStructMember(param.type);
  }

  for (const SsaDef Call : getFunctionCalls(function)) {
    adjustFunctionCall(Call, OldReturnType, newReturnType, temps);
  }
}

void FunctionCleanupPass::adjustFunctionCall(SsaDef                         call,
                                             const Type&                    oldReturnType,
                                             const Type&                    newReturnType,
                                             dakt::span<const TmpParamInfo> temps) {
  Op callOp = m_builder->getOp(call);

  // Load temporaries and pass them in as parameters
  for (const TmpParamInfo& param : temps) {
    const Type&  tempType = m_builder->getOp(param.sharedTemp).getType();
    const SsaDef Value    = m_builder->addBefore(call, Op::makeTmpLoad(tempType, param.sharedTemp));
    callOp.addOperand(m_builder->addBefore(call, Op::makeConsumeAs(Type(param.type), Value)));
  }

  callOp.setType(newReturnType);
  const SsaDef Result = m_builder->addBefore(call, dakt::move(callOp));

  // Write back shared temporaries
  uint32t returnIndex = oldReturnType.getStructMemberCount();

  for (const TmpParamInfo& param : temps) {
    SsaDef value = Result;

    if (newReturnType.isStructType()) {
      const SsaDef Index = m_builder->makeConstant(returnIndex++);
      value = m_builder->addBefore(call, Op::makeCompositeExtract(Type(param.type), value, Index));
    }

    value = m_builder->addBefore(
      call, Op::makeConsumeAs(m_builder->getOp(param.sharedTemp).getType(), value));
    m_builder->addBefore(call, Op::makeTmpStore(param.sharedTemp, value));
  }

  // For the return struct, there are different scenarios:
  // - The function returned void previously, in which case we can simply ignore
  //   the previous return value, but the return type may not be a struct.
  // - The function returned a basic value before, in which case we need to extract
  //   it from the returned struct.
  // - The function returned a struct before, in which case we need to re-assemble
  //   it by extracting the individual constituents.
  if (oldReturnType.isVoidType()) {
    m_builder->remove(call);
  } else if (oldReturnType.isBasicType()) {
    m_builder->rewriteOp(
      call, Op::makeCompositeExtract(oldReturnType, Result, m_builder->makeConstant(0U)));
  } else {
    assert(oldReturnType.isStructType());

    Op composite(OpCode::kCompositeConstruct, oldReturnType);
    extractMembers(composite, call, oldReturnType, Result);
    m_builder->rewriteOp(call, dakt::move(composite));
  }
}

void FunctionCleanupPass::extractMembers(Op& op, SsaDef ref, const Type& structType, SsaDef value) {
  for (uint32t i = 0U; i < structType.getStructMemberCount(); i++) {
    const SsaDef Index = m_builder->makeConstant(i);
    op.addOperand(m_builder->addBefore(
      ref, Op::makeCompositeExtract(Type(structType.getBaseType(i)), value, Index)));
  }
}

void FunctionCleanupPass::adjustFunctionForSharedTemps(SsaDef                         function,
                                                       dakt::span<const TmpParamInfo> temps) {
  const Type OldReturnType = m_builder->getOp(function).getType();
  Type       newReturnType = OldReturnType;

  for (const TmpParamInfo& param : temps) {
    newReturnType.addStructMember(param.type);
  }

  // Rewrite function op to use the new types
  Op functionOp = m_builder->getOp(function);
  functionOp.setType(newReturnType);

  // Copy parameter values to local temps
  auto iter = findFunctionStart(function);

  for (const TmpParamInfo& param : temps) {
    const SsaDef Param = m_builder->add(Op::makeDclParam(Type(param.type)));
    functionOp.addParam(Param);

    SsaDef value =
      m_builder->addBefore(iter->getDef(), Op::makeParamLoad(Type(param.type), function, Param));
    value = m_builder->addBefore(
      iter->getDef(), Op::makeConsumeAs(m_builder->getOp(param.localTemp).getType(), value));

    m_builder->addBefore(iter->getDef(), Op::makeTmpStore(param.localTemp, value));
  }

  for (; iter->getOpCode() != OpCode::kFunctionEnd; ++iter) {
    if (iter->getOpCode() == OpCode::kReturn) {
      adjustReturn(iter->getDef(), OldReturnType, newReturnType, temps);
    }
  }

  m_builder->rewriteOp(function, dakt::move(functionOp));
}

void FunctionCleanupPass::adjustReturn(SsaDef                         ref,
                                       const Type&                    oldReturnType,
                                       const Type&                    newReturnType,
                                       dakt::span<const TmpParamInfo> temps) {
  Op composite(OpCode::kCompositeConstruct, newReturnType);

  // Add previous return value to the return struct
  const auto OldValue = m_builder->getOp(ref).getOperand(0U).as<SsaDef>();

  if (oldReturnType.isStructType()) {
    extractMembers(composite, ref, oldReturnType, OldValue);
  } else if (!oldReturnType.isVoidType()) {
    composite.addOperand(OldValue);
  }

  // Add local temps to return struct
  for (const TmpParamInfo& param : temps) {
    const Type&  tempType = m_builder->getOp(param.localTemp).getType();
    const SsaDef Value    = m_builder->addBefore(ref, Op::makeTmpLoad(tempType, param.localTemp));
    composite.addOperand(m_builder->addBefore(ref, Op::makeConsumeAs(Type(param.type), Value)));
  }

  // Rewrite return op itself
  auto value = composite.getOperand(0U).as<SsaDef>();

  if (composite.getOperandCount() > 1U) {
    value = m_builder->addBefore(ref, dakt::move(composite));
  }

  m_builder->rewriteOp(ref, Op::makeReturn(newReturnType, value));
}

void FunctionCleanupPass::determineFunctionCallDepth() {
  bool progress = true;

  while (progress) {
    progress = false;

    for (const auto& [caller, callee] : m_function_calls) {
      const uint32t CallerDepth = m_call_depth.at(caller);
      uint32t&      calleeDepth = m_call_depth.at(callee);

      if (calleeDepth <= CallerDepth) {
        calleeDepth = CallerDepth + 1U;
        progress    = true;
      }
    }
  }
}

void FunctionCleanupPass::orderFunctionsByCallDepth() {
  SmallVector<FunctionDepth, kMaxEmbeddedFunctions> functions;

  for (const auto& entry : m_call_depth) {
    functions.push_back(entry);
  }

  dakt::ranges::sort(functions, [](const FunctionDepth& a, const FunctionDepth& b) -> bool {
    return a.second < b.second || (a.second == b.second && a.first > b.first);
  });

  for (const auto& [function, depth] : functions) {
    const SsaDef Code = m_builder->getCode().first->getDef();

    if (Code != function) {
      m_builder->reorderBefore(Code, function, m_function_ends.at(function));
    }
  }
}

void FunctionCleanupPass::removeParametersFromCall(SsaDef          call,
                                                   const Op&       oldFunction,
                                                   const Type&     returnType,
                                                   const ParamSet& usedParams) {
  const Op& oldCall = m_builder->getOp(call);
  assert(oldCall.getOperand(0U).as<SsaDef>() == oldFunction.getDef());

  Op newCall = Op::makeFunctionCall(returnType, oldFunction.getDef());

  for (uint32t i = 0U; i < oldFunction.getFirstLiteralOperandIndex(); i++) {
    if (usedParams.contains({oldFunction.getDef(), oldFunction.getOperand(i).as<SsaDef>()})) {
      newCall.addOperand(oldCall.getOperand(i + 1U));
    }
  }

  m_builder->rewriteOp(call, dakt::move(newCall));
}

void FunctionCleanupPass::removeReturnValue(SsaDef function) {
  for (auto iter = findFunctionStart(function); iter->getOpCode() != OpCode::kFunctionEnd; ++iter) {
    if (iter->getOpCode() == OpCode::kReturn) {
      m_builder->rewriteOp(iter->getDef(), Op::makeReturn());
    }
  }
}

auto FunctionCleanupPass::usesReturnValue(const Op& function) const -> bool {
  // Void returns aren't technically 'used', but we can't actually eliminate anything either
  return function.getType().isVoidType()
         || dakt::ranges::any_of(getFunctionCalls(function.getDef()), [this](SsaDef call) -> bool {
              return m_builder->getUseCount(call) != 0U;
            });
}

auto FunctionCleanupPass::getFunctionCalls(SsaDef function) const
  -> SmallVector<SsaDef, kMaxEmbeddedFunctions> {
  SmallVector<SsaDef, kMaxEmbeddedFunctions> calls;

  for (const Op& use : m_builder->getUses(function)) {
    if (use.getOpCode() == OpCode::kFunctionCall) {
      calls.push_back(use.getDef());
    }
  }

  return calls;
}

auto FunctionCleanupPass::findFunctionStart(SsaDef function) const -> Builder::Iterator {
  auto iter = m_builder->iter(function);
  ++iter;

  if (iter->getOpCode() == OpCode::kLabel) {
    ++iter;
  }

  return iter;
}

auto FunctionCleanupPass::determineLocalTempType(BasicType type, const Op& op) const -> BasicType {
  // This runs before regular type propagation, so try to determine
  // the local type for this temp based on consume uses
  if (op.getOpCode() == OpCode::kTmpLoad) {
    for (const Op& use : m_builder->getUses(op.getDef())) {
      if (use.getOpCode() == OpCode::kConsumeAs) {
        type = PropagateTypesPass::resolveTypeForUnknownOp(type, use.getType().getBaseType(0U));
      }
    }

    return type;
  }

  assert(op.getOpCode() == OpCode::kTmpStore);

  const Op& value = m_builder->getOpForOperand(op, 1U);
  const Op& source =
    value.getOpCode() == OpCode::kConsumeAs ? m_builder->getOpForOperand(value, 0U) : value;

  return PropagateTypesPass::resolveTypeForUnknownOp(type, source.getType().getBaseType(0U));
}

auto FunctionCleanupPass::insertUnique(FunctionMap& map, SsaDef function, SsaDef value) -> bool {
  const auto [First, Last] = map.equal_range(function);

  if (dakt::ranges::contains(First, Last, value, &FunctionMap::value_type::second)) {
    return false;
  }

  map.emplace(function, value);
  return true;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
