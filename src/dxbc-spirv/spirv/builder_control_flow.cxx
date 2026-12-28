/// @file builder_control_flow.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Translates the intermediate representation to a SPIR-V module: functions, control flow
/// and synchronization
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/types.hxx>
#include <spirv/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::spirv {

namespace {

auto translateScope(ir::Scope scope) -> spv::Scope {
  switch (scope) {
    case ir::Scope::kThread   : return spv::ScopeInvocation;

    case ir::Scope::kQuad     :
    case ir::Scope::kSubgroup : return spv::ScopeSubgroup;

    case ir::Scope::kWorkgroup: return spv::ScopeWorkgroup;
    case ir::Scope::kGlobal   : return spv::ScopeQueueFamily;
  }

  assert(false);
  return spv::ScopeInvocation;
}

/// @returns Memory semantics for the given memory types
/// @param base Acquire, release, or both
auto translateMemoryTypes(ir::MemoryTypeFlags types, spv::MemorySemanticsMask base) -> uint32t {
  if (types.isClear()) {
    return 0U;
  }

  uint32t result = maskOf(base);

  if (types.test(ir::MemoryType::kLds)) {
    result |= maskOf(spv::MemorySemanticsWorkgroupMemoryMask);
  }

  if (types.test(ir::MemoryType::kUav)) {
    result |= maskOf(spv::MemorySemanticsUniformMemoryMask, spv::MemorySemanticsImageMemoryMask);
  }

  if (base != spv::MemorySemanticsReleaseMask) {
    result |= maskOf(spv::MemorySemanticsMakeVisibleMask);
  }

  if (base != spv::MemorySemanticsAcquireMask) {
    result |= maskOf(spv::MemorySemanticsMakeAvailableMask);
  }

  return result;
}

/// @returns Capability and execution mode for a lock scope
auto getInterlockMode(ir::RovScope scope) -> dakt::pair<spv::Capability, spv::ExecutionMode> {
  switch (scope) {
    case ir::RovScope::kSample:
      return {spv::CapabilityFragmentShaderSampleInterlockEXT,
              spv::ExecutionModeSampleInterlockOrderedEXT};

    case ir::RovScope::kPixel:
      return {spv::CapabilityFragmentShaderPixelInterlockEXT,
              spv::ExecutionModePixelInterlockOrderedEXT};

    case ir::RovScope::kVrsBlock:
      return {spv::CapabilityFragmentShaderShadingRateInterlockEXT,
              spv::ExecutionModeShadingRateInterlockOrderedEXT};

    case ir::RovScope::kNone: break;
  }

  assert(false);
  return {spv::CapabilityShader, spv::ExecutionModeInvocations};
}

} // namespace

void SpirvBuilder::emitFunction(const ir::Op& op) {
  const uint32t FunctionId = getIdForDef(op.getDef());
  emitDebugName(op.getDef(), FunctionId);

  // Look up unique function type
  SpirvFunctionTypeKey typeKey;
  typeKey.returnType = op.getType();

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    const ir::Op& paramOp = m_builder->getOpForOperand(op, i);
    assert(paramOp.getOpCode() == ir::OpCode::kDclParam);

    typeKey.paramTypes.push_back(paramOp.getType());
  }

  // Emit function declaration
  pushOp(m_code,
         spv::OpFunction,
         getIdForType(typeKey.returnType),
         FunctionId,
         spv::FunctionControlMaskNone,
         getIdForFuncType(typeKey));

  // Emit function parameters
  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    const auto    ParamDef = op.getOperand(i).as<ir::SsaDef>();
    const uint32t ParamId  = allocId();

    emitDebugName(ParamDef, ParamId);

    pushOp(m_code, spv::OpFunctionParameter, getIdForType(typeKey.paramTypes[i]), ParamId);

    m_func_param_ids.try_emplace({.funcDef = op.getDef(), .paramDef = ParamDef}, ParamId);
  }
}

void SpirvBuilder::emitFunctionEnd() {
  pushOp(m_code, spv::OpFunctionEnd);
}

void SpirvBuilder::emitFunctionCall(const ir::Op& op) {
  const uint32t Id = getIdForDef(op.getDef());

  // The first operand is the function
  m_code.push_back(makeOpcodeToken(spv::OpFunctionCall, 3U + op.getOperandCount()));
  m_code.push_back(getIdForType(op.getType()));
  m_code.push_back(Id);
  pushOperandIds(op);

  emitDebugName(op.getDef(), Id);
}

void SpirvBuilder::emitParamLoad(const ir::Op& op) {
  const uint32t TypeId  = getIdForType(op.getType());
  const uint32t ParamId = m_func_param_ids.at({.funcDef  = op.getOperand(0U).as<ir::SsaDef>(),
                                               .paramDef = op.getOperand(1U).as<ir::SsaDef>()});

  // Use the parameter directly unless there already is an ID for the result
  if (hasIdForDef(op.getDef())) {
    pushOp(m_code, spv::OpCopyObject, TypeId, getIdForDef(op.getDef()), ParamId);
  } else {
    setIdForDef(op.getDef(), ParamId);
  }

  emitDebugName(op.getDef(), getIdForDef(op.getDef()));
}

void SpirvBuilder::emitLabel(const ir::Op& op) {
  m_block_label = op.getDef();

  pushOp(m_code, spv::OpLabel, getIdForDef(op.getDef()));
}

void SpirvBuilder::emitBranch(const ir::Op& op) {
  emitStructuredInfo();

  pushOp(m_code, spv::OpBranch, getIdForOperand(op, 0U));
}

void SpirvBuilder::emitBranchConditional(const ir::Op& op) {
  emitStructuredInfo();

  pushOp(m_code,
         spv::OpBranchConditional,
         getIdForOperand(op, 0U),
         getIdForOperand(op, 1U),
         getIdForOperand(op, 2U));
}

void SpirvBuilder::emitSwitch(const ir::Op& op) {
  emitStructuredInfo();

  m_code.push_back(makeOpcodeToken(spv::OpSwitch, 1U + op.getOperandCount()));
  m_code.push_back(getIdForOperand(op, 0U));
  m_code.push_back(getIdForOperand(op, 1U));

  // Pairs of literal and block
  for (uint32t i = 2U; i < op.getOperandCount(); i += 2U) {
    const ir::Op& constantOp = m_builder->getOpForOperand(op, i);
    assert(constantOp.isConstant());

    m_code.push_back(constantOp.getOperand(0U).as<uint32t>());
    m_code.push_back(getIdForOperand(op, i + 1U));
  }
}

void SpirvBuilder::emitUnreachable() {
  m_block_label = ir::SsaDef();

  pushOp(m_code, spv::OpUnreachable);
}

void SpirvBuilder::emitReturn(const ir::Op& op) {
  m_block_label = ir::SsaDef();

  if (op.getType().isVoidType()) {
    pushOp(m_code, spv::OpReturn);
  } else {
    pushOp(m_code, spv::OpReturnValue, getIdForOperand(op, 0U));
  }
}

void SpirvBuilder::emitPhi(const ir::Op& op) {
  m_code.push_back(makeOpcodeToken(spv::OpPhi, 3U + op.getOperandCount()));
  m_code.push_back(getIdForType(op.getType()));
  m_code.push_back(getIdForDef(op.getDef()));

  // Phi operands are the other way around
  ir::forEachPhiOperand(op, [this](ir::SsaDef block, ir::SsaDef value) -> void {
    m_code.push_back(getIdForDef(value));
    m_code.push_back(getIdForDef(block));
  });
}

void SpirvBuilder::emitStructuredInfo() {
  const ir::Op& labelOp = m_builder->getOp(dakt::exchange(m_block_label, ir::SsaDef()));

  switch (labelOp.getOperand(labelOp.getFirstLiteralOperandIndex()).as<ir::Construct>()) {
    case ir::Construct::kNone: break;

    case ir::Construct::kStructuredSelection:
      pushOp(
        m_code, spv::OpSelectionMerge, getIdForOperand(labelOp, 0U), spv::SelectionControlMaskNone);
      break;

    case ir::Construct::kStructuredLoop:
      pushOp(m_code,
             spv::OpLoopMerge,
             getIdForOperand(labelOp, 0U),
             getIdForOperand(labelOp, 1U),
             spv::LoopControlMaskNone);
      break;
  }
}

void SpirvBuilder::emitBarrier(const ir::Op& op) {
  const auto    ExecScope   = op.getOperand(0U).as<ir::Scope>();
  const auto    MemoryScope = op.getOperand(1U).as<ir::Scope>();
  const uint32t Semantics   = translateMemoryTypes(op.getOperand(2U).as<ir::MemoryTypeFlags>(),
                                                   spv::MemorySemanticsAcquireReleaseMask);

  if (ExecScope == ir::Scope::kThread) {
    pushOp(m_code,
           spv::OpMemoryBarrier,
           makeConstU32(translateScope(MemoryScope)),
           makeConstU32(Semantics));
  } else {
    pushOp(m_code,
           spv::OpControlBarrier,
           makeConstU32(translateScope(ExecScope)),
           makeConstU32(translateScope(MemoryScope)),
           makeConstU32(Semantics));
  }
}

void SpirvBuilder::emitGsEmit(const ir::Op& op) {
  const bool bIsVertex = op.getOpCode() == ir::OpCode::kEmitVertex;

  if (isMultiStreamGs()) {
    pushOp(m_code,
           bIsVertex ? spv::OpEmitStreamVertex : spv::OpEndStreamPrimitive,
           makeConstU32(op.getOperand(0U).as<uint32t>()));
  } else {
    pushOp(m_code, bIsVertex ? spv::OpEmitVertex : spv::OpEndPrimitive);
  }
}

void SpirvBuilder::emitDemote() {
  enableCapability(spv::CapabilityDemoteToHelperInvocation);

  pushOp(m_code, spv::OpDemoteToHelperInvocation);
}

void SpirvBuilder::emitRovLockBegin(const ir::Op& op) {
  assert(m_stage == ir::ShaderStage::kPixel);

  // Enable capability and execution mode for lock scope
  const auto [Capability, Mode] = getInterlockMode(op.getOperand(1U).as<ir::RovScope>());

  enableCapability(Capability);
  addExecutionMode(Mode);

  pushOp(m_code, spv::OpBeginInvocationInterlockEXT);

  // Emit memory barrier to make prior writes visible
  const auto MemoryTypes = op.getOperand(0U).as<ir::MemoryTypeFlags>();
  assert(!MemoryTypes.isClear());

  pushOp(m_code,
         spv::OpMemoryBarrier,
         makeConstU32(spv::ScopeQueueFamily),
         makeConstU32(translateMemoryTypes(MemoryTypes, spv::MemorySemanticsAcquireMask)));
}

void SpirvBuilder::emitRovLockEnd(const ir::Op& op) {
  assert(m_stage == ir::ShaderStage::kPixel);

  // Emit memory barrier to make prior writes available
  const auto MemoryTypes = op.getOperand(0U).as<ir::MemoryTypeFlags>();
  assert(!MemoryTypes.isClear());

  pushOp(m_code,
         spv::OpMemoryBarrier,
         makeConstU32(spv::ScopeQueueFamily),
         makeConstU32(translateMemoryTypes(MemoryTypes, spv::MemorySemanticsReleaseMask)));

  pushOp(m_code, spv::OpEndInvocationInterlockEXT);
}

void SpirvBuilder::emitDrain(const ir::Op& op) {
  if (!op.getType().isVoidType()) {
    pushOp(m_code,
           spv::OpCopyObject,
           getIdForType(op.getType()),
           getIdForDef(op.getDef()),
           getIdForOperand(op, 0U));
  }
}

} // namespace dxbc_spv::spirv

DAKTLIB_END_NAMESPACE_SWVK
