/// @file builder.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Translates the intermediate representation to a SPIR-V module: entry points, modes and
///        names
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cassert>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
#include <dxbc-spirv/spirv/types.hxx>
#include <dxbc-spirv/util/log.hxx>
#include <spirv/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::spirv {

namespace {

/// @returns Execution mode for the primitives that a geometry shader consumes
auto getGsInputMode(ir::PrimitiveType type) -> spv::ExecutionMode {
  switch (type) {
    case ir::PrimitiveType::kPoints      : return spv::ExecutionModeInputPoints;
    case ir::PrimitiveType::kLines       : return spv::ExecutionModeInputLines;
    case ir::PrimitiveType::kLinesAdj    : return spv::ExecutionModeInputLinesAdjacency;
    case ir::PrimitiveType::kTriangles   : return spv::ExecutionModeTriangles;
    case ir::PrimitiveType::kTrianglesAdj: return spv::ExecutionModeInputTrianglesAdjacency;
    // Patches are not supported here
    default                              : break;
  }

  assert(false);
  return spv::ExecutionModeInvocations;
}

/// @returns Execution mode for the primitives that a geometry shader emits
auto getGsOutputMode(ir::PrimitiveType type) -> spv::ExecutionMode {
  switch (type) {
    case ir::PrimitiveType::kPoints   : return spv::ExecutionModeOutputPoints;
    case ir::PrimitiveType::kLines    : return spv::ExecutionModeOutputLineStrip;
    case ir::PrimitiveType::kTriangles: return spv::ExecutionModeOutputTriangleStrip;
    default                           : break;
  }

  assert(false);
  return spv::ExecutionModeInvocations;
}

auto getTessDomainMode(ir::PrimitiveType domain) -> spv::ExecutionMode {
  switch (domain) {
    case ir::PrimitiveType::kLines    : return spv::ExecutionModeIsolines;
    case ir::PrimitiveType::kTriangles: return spv::ExecutionModeTriangles;
    case ir::PrimitiveType::kQuads    : return spv::ExecutionModeQuads;
    default                           : break;
  }

  assert(false);
  return spv::ExecutionModeInvocations;
}

auto getTessPartitioningMode(ir::TessPartitioning partitioning) -> spv::ExecutionMode {
  switch (partitioning) {
    case ir::TessPartitioning::kInteger  : return spv::ExecutionModeSpacingEqual;
    case ir::TessPartitioning::kFractOdd : return spv::ExecutionModeSpacingFractionalOdd;
    case ir::TessPartitioning::kFractEven: return spv::ExecutionModeSpacingFractionalEven;
  }

  assert(false);
  return spv::ExecutionModeInvocations;
}

/// @returns The extension that provides a capability, or an empty string
auto getExtension(spv::Capability capability) -> dakt::string_view {
  switch (capability) {
    case spv::CapabilityFloatControls2: return "SPV_KHR_float_controls2";
    case spv::CapabilityFragmentShaderSampleInterlockEXT:
    case spv::CapabilityFragmentShaderPixelInterlockEXT:
    case spv::CapabilityFragmentShaderShadingRateInterlockEXT:
      return "SPV_EXT_fragment_shader_interlock";
    case spv::CapabilityStencilExportEXT       : return "SPV_EXT_shader_stencil_export";
    case spv::CapabilityFragmentFullyCoveredEXT: return "SPV_EXT_fragment_fully_covered";
    case spv::CapabilityRawAccessChainsNV      : return "SPV_NV_raw_access_chains";
    default                                    : return {};
  }
}

} // namespace

SpirvBuilder::SpirvBuilder(const ir::Builder& builder,
                           ResourceMapping&   mapping,
                           const Options&     options)
    : m_builder(&builder)
    , m_mapping(&mapping)
    , m_options(options)
    , m_def_ids(builder.getDefCount()) {
  emitMemoryModel();
}

void SpirvBuilder::buildSpirvBinary() {
  if (m_options.includeDebugNames) {
    processDebugNames();
  }

  if (m_options.maxCbvSize != 0U || m_options.maxCbvCount >= 0) {
    demoteCbvs();
  }

  for (const ir::Op& op : *m_builder) {
    emitInstruction(op);
  }

  if (m_stage == ir::ShaderStage::kHull) {
    emitHullShaderEntryPoint();
  }
}

auto SpirvBuilder::getSpirvBinary() const -> dakt::vector<uint32t> {
  const dakt::array Header = {spv::MagicNumber, kSpirvVersion, 0U, m_bound_ids, 0U};

  const dakt::array Parts  = {
   &m_capabilities,
   &m_extensions,
   &m_imports,
   &m_memory_model,
   &m_entry_point,
   &m_execution_modes,
   &m_source,
   &m_debug,
   &m_decorations,
   &m_declarations,
   &m_code,
  };

  usize size = Header.size();

  for (const SpirvCode* pPart : Parts) {
    size += pPart->size();
  }

  dakt::vector<uint32t> binary;
  binary.reserve(size);
  binary.assign(Header.begin(), Header.end());

  for (const SpirvCode* pPart : Parts) {
    binary.insert(binary.end(), pPart->begin(), pPart->end());
  }

  return binary;
}

void SpirvBuilder::processDebugNames() {
  for (const ir::Op& op : m_builder->getDeclarations()) {
    // Prefer debug names, and use semantics for everything that does not have one
    if (op.getOpCode() == ir::OpCode::kDebugName) {
      m_debug_names.insert_or_assign(op.getOperand(0U).as<ir::SsaDef>(), op.getDef());
    } else if (op.getOpCode() == ir::OpCode::kSemantic) {
      m_debug_names.try_emplace(op.getOperand(0U).as<ir::SsaDef>(), op.getDef());
    }
  }
}

void SpirvBuilder::demoteCbvs() {
  dakt::vector<const ir::Op*> cbvs;

  for (const ir::Op& op : m_builder->getDeclarations()) {
    if (op.getOpCode() == ir::OpCode::kDclCbv) {
      cbvs.push_back(&op);
    }
  }

  // Order by register space, then by register index
  dakt::ranges::stable_sort(cbvs, {}, [](const ir::Op* op) -> dakt::pair<uint32t, uint32t> {
    const uint32t First = op->getFirstLiteralOperandIndex();
    return {op->getOperand(First).as<uint32t>(), op->getOperand(First + 1U).as<uint32t>()};
  });

  int64t cbvCount = 0;

  for (const ir::Op* pOp : cbvs) {
    const auto DescriptorCount =
      pOp->getOperand(pOp->getFirstLiteralOperandIndex() + 2U).as<uint32t>();

    const bool bTooLarge =
      m_options.maxCbvSize != 0U && pOp->getType().byteSize() > m_options.maxCbvSize;

    const bool bTooMany =
      m_options.maxCbvCount
      >= 0
      && (DescriptorCount == 0U || cbvCount + int64t{DescriptorCount} >= m_options.maxCbvCount);

    if (bTooLarge || bTooMany) {
      m_storage_buffer_cbvs.insert(pOp->getDef());
    } else {
      cbvCount += DescriptorCount;
    }
  }
}

auto SpirvBuilder::isStorageBufferCbv(const ir::Op& op) const -> bool {
  assert(op.getOpCode() == ir::OpCode::kDclCbv);
  return m_storage_buffer_cbvs.contains(op.getDef());
}

void SpirvBuilder::emitInstruction(const ir::Op& op) {
  switch (op.getOpCode()) {
    // Names are resolved early, and parameters when declaring a function
    case ir::OpCode::kSemantic:
    case ir::OpCode::kDebugName:
    case ir::OpCode::kDebugMemberName:
    case ir::OpCode::kDclParam              : break;

    case ir::OpCode::kEntryPoint            : emitEntryPoint(op); break;

    case ir::OpCode::kConstant              : emitConstant(op); break;

    case ir::OpCode::kUndef                 : emitUndef(op); break;

    case ir::OpCode::kSetFpMode             : emitSetFpMode(op); break;

    case ir::OpCode::kSetCsWorkgroupSize    : emitSetCsWorkgroupSize(op); break;

    case ir::OpCode::kSetGsInstances        : emitSetGsInstances(op); break;

    case ir::OpCode::kSetGsInputPrimitive   : emitSetGsInputPrimitive(op); break;

    case ir::OpCode::kSetGsOutputVertices   : emitSetGsOutputVertices(op); break;

    case ir::OpCode::kSetGsOutputPrimitive  : emitSetGsOutputPrimitive(op); break;

    case ir::OpCode::kSetTessPrimitive      : emitSetTessPrimitive(op); break;

    case ir::OpCode::kSetTessDomain         : emitSetTessDomain(op); break;

    case ir::OpCode::kSetTessControlPoints  : emitSetTessControlPoints(op); break;

    case ir::OpCode::kSetPsDepthGreaterEqual:
    case ir::OpCode::kSetPsDepthLessEqual   : emitSetPsDepthMode(op); break;

    case ir::OpCode::kSetPsEarlyFragmentTest: emitSetPsEarlyFragmentTest(); break;

    case ir::OpCode::kDclSpecConstant       : emitDclSpecConstant(op); break;

    case ir::OpCode::kDclPushData           : emitDclPushData(op); break;

    case ir::OpCode::kDclLds                : emitDclLds(op); break;

    case ir::OpCode::kDclScratch            : emitDclScratch(op); break;

    case ir::OpCode::kDclInput              :
    case ir::OpCode::kDclOutput             : emitDclIoVar(op); break;

    case ir::OpCode::kDclInputBuiltIn       :
    case ir::OpCode::kDclOutputBuiltIn      : emitDclBuiltInIoVar(op); break;

    case ir::OpCode::kDclSampler            : emitDclSampler(op); break;

    case ir::OpCode::kDclCbv                : emitDclCbv(op); break;

    case ir::OpCode::kDclSrv                :
    case ir::OpCode::kDclUav                : emitDclSrvUav(op); break;

    case ir::OpCode::kDclUavCounter         : emitDclUavCounter(op); break;

    case ir::OpCode::kDclInputTarget        : emitDclInputTarget(op); break;

    case ir::OpCode::kDclXfb                : emitDclXfb(op); break;

    case ir::OpCode::kPushDataLoad          : emitPushDataLoad(op); break;

    case ir::OpCode::kConstantLoad          : emitConstantLoad(op); break;

    case ir::OpCode::kDescriptorLoad        : emitDescriptorLoad(op); break;

    case ir::OpCode::kBufferLoad            : emitBufferLoad(op); break;

    case ir::OpCode::kBufferStore           : emitBufferStore(op); break;

    case ir::OpCode::kBufferQuerySize       : emitBufferQuery(op); break;

    case ir::OpCode::kBufferAtomic          : emitBufferAtomic(op); break;

    case ir::OpCode::kMemoryLoad            : emitMemoryLoad(op); break;

    case ir::OpCode::kMemoryStore           : emitMemoryStore(op); break;

    case ir::OpCode::kMemoryAtomic          : emitMemoryAtomic(op); break;

    case ir::OpCode::kCounterAtomic         : emitCounterAtomic(op); break;

    case ir::OpCode::kLdsAtomic             : emitLdsAtomic(op); break;

    case ir::OpCode::kFunction              : emitFunction(op); break;

    case ir::OpCode::kFunctionEnd           : emitFunctionEnd(); break;

    case ir::OpCode::kFunctionCall          : emitFunctionCall(op); break;

    case ir::OpCode::kParamLoad             : emitParamLoad(op); break;

    case ir::OpCode::kLabel                 : emitLabel(op); break;

    case ir::OpCode::kBranch                : emitBranch(op); break;

    case ir::OpCode::kBranchConditional     : emitBranchConditional(op); break;

    case ir::OpCode::kSwitch                : emitSwitch(op); break;

    case ir::OpCode::kUnreachable           : emitUnreachable(); break;

    case ir::OpCode::kReturn                : emitReturn(op); break;

    case ir::OpCode::kPhi                   : emitPhi(op); break;

    case ir::OpCode::kScratchLoad           :
    case ir::OpCode::kLdsLoad               :
    case ir::OpCode::kInputLoad             :
    case ir::OpCode::kOutputLoad            : emitLoadVariable(op); break;

    case ir::OpCode::kScratchStore          :
    case ir::OpCode::kLdsStore              :
    case ir::OpCode::kOutputStore           : emitStoreVariable(op); break;

    case ir::OpCode::kCompositeExtract      : emitCompositeExtract(op); break;

    case ir::OpCode::kCompositeConstruct    : emitCompositeConstruct(op); break;

    case ir::OpCode::kImageLoad             : emitImageLoad(op); break;

    case ir::OpCode::kImageStore            : emitImageStore(op); break;

    case ir::OpCode::kImageAtomic           : emitImageAtomic(op); break;

    case ir::OpCode::kImageSample           : emitImageSample(op); break;

    case ir::OpCode::kImageGather           : emitImageGather(op); break;

    case ir::OpCode::kImageComputeLod       : emitImageComputeLod(op); break;

    case ir::OpCode::kImageQuerySize        : emitImageQuerySize(op); break;

    case ir::OpCode::kImageQueryMips        : emitImageQueryMips(op); break;

    case ir::OpCode::kImageQuerySamples     : emitImageQuerySamples(op); break;

    case ir::OpCode::kInputTargetLoad       : emitInputTargetLoad(op); break;

    case ir::OpCode::kCheckSparseAccess     : emitCheckSparseAccess(op); break;

    case ir::OpCode::kConvertFtoF           :
    case ir::OpCode::kConvertFtoI           :
    case ir::OpCode::kConvertItoF           :
    case ir::OpCode::kConvertItoI           :
    case ir::OpCode::kCast                  : emitConvert(op); break;

    case ir::OpCode::kDerivX                :
    case ir::OpCode::kDerivY                : emitDerivative(op); break;

    case ir::OpCode::kFEq                   :
    case ir::OpCode::kFNe                   :
    case ir::OpCode::kFLt                   :
    case ir::OpCode::kFLe                   :
    case ir::OpCode::kFGt                   :
    case ir::OpCode::kFGe                   :
    case ir::OpCode::kFIsNan                :
    case ir::OpCode::kIEq                   :
    case ir::OpCode::kINe                   :
    case ir::OpCode::kSLt                   :
    case ir::OpCode::kSLe                   :
    case ir::OpCode::kSGt                   :
    case ir::OpCode::kSGe                   :
    case ir::OpCode::kULt                   :
    case ir::OpCode::kULe                   :
    case ir::OpCode::kUGt                   :
    case ir::OpCode::kUGe                   :
    case ir::OpCode::kBAnd                  :
    case ir::OpCode::kBOr                   :
    case ir::OpCode::kBEq                   :
    case ir::OpCode::kBNe                   :
    case ir::OpCode::kBNot                  :
    case ir::OpCode::kSelect                :
    case ir::OpCode::kFNeg                  :
    case ir::OpCode::kFAdd                  :
    case ir::OpCode::kFSub                  :
    case ir::OpCode::kFMul                  :
    case ir::OpCode::kFDiv                  :
    case ir::OpCode::kIAnd                  :
    case ir::OpCode::kIOr                   :
    case ir::OpCode::kIXor                  :
    case ir::OpCode::kINot                  :
    case ir::OpCode::kIBitInsert            :
    case ir::OpCode::kUBitExtract           :
    case ir::OpCode::kSBitExtract           :
    case ir::OpCode::kIBitCount             :
    case ir::OpCode::kIBitReverse           :
    case ir::OpCode::kIShl                  :
    case ir::OpCode::kSShr                  :
    case ir::OpCode::kUShr                  :
    case ir::OpCode::kIAdd                  :
    case ir::OpCode::kISub                  :
    case ir::OpCode::kINeg                  :
    case ir::OpCode::kIMul                  :
    case ir::OpCode::kUDiv                  :
    case ir::OpCode::kUMod                  : emitSimpleArithmetic(op); break;

    case ir::OpCode::kIAbs                  :
    case ir::OpCode::kFAbs                  :
    case ir::OpCode::kFMad                  :
    case ir::OpCode::kFFract                :
    case ir::OpCode::kFSin                  :
    case ir::OpCode::kFCos                  :
    case ir::OpCode::kFPow                  :
    case ir::OpCode::kFSgn                  :
    case ir::OpCode::kFExp2                 :
    case ir::OpCode::kFLog2                 :
    case ir::OpCode::kFSqrt                 :
    case ir::OpCode::kFRsq                  :
    case ir::OpCode::kFMin                  :
    case ir::OpCode::kSMin                  :
    case ir::OpCode::kUMin                  :
    case ir::OpCode::kFMax                  :
    case ir::OpCode::kSMax                  :
    case ir::OpCode::kUMax                  :
    case ir::OpCode::kFClamp                :
    case ir::OpCode::kSClamp                :
    case ir::OpCode::kUClamp                :
    case ir::OpCode::kIFindLsb              :
    case ir::OpCode::kSFindMsb              :
    case ir::OpCode::kUFindMsb              :
    case ir::OpCode::kConvertF32toPackedF16 :
    case ir::OpCode::kConvertPackedF16toF32 : emitExtendedGlslArithmetic(op); break;

    case ir::OpCode::kIAddCarry             :
    case ir::OpCode::kISubBorrow            :
    case ir::OpCode::kSMulExtended          :
    case ir::OpCode::kUMulExtended          : emitExtendedIntArithmetic(op); break;

    case ir::OpCode::kFRcp                  : emitFRcp(op); break;

    case ir::OpCode::kFRound                : emitFRound(op); break;

    case ir::OpCode::kInterpolateAtCentroid :
    case ir::OpCode::kInterpolateAtSample   :
    case ir::OpCode::kInterpolateAtOffset   : emitInterpolation(op); break;

    case ir::OpCode::kBarrier               : emitBarrier(op); break;

    case ir::OpCode::kEmitVertex            :
    case ir::OpCode::kEmitPrimitive         : emitGsEmit(op); break;

    case ir::OpCode::kDemote                : emitDemote(); break;

    case ir::OpCode::kRovScopedLockBegin    : emitRovLockBegin(op); break;

    case ir::OpCode::kRovScopedLockEnd      : emitRovLockEnd(op); break;

    case ir::OpCode::kPointer               : emitPointer(op); break;

    case ir::OpCode::kDrain                 : emitDrain(op); break;

    // Must have been lowered
    case ir::OpCode::kUnknown:
    case ir::OpCode::kLastDeclarative:
    case ir::OpCode::kDclTmp:
    case ir::OpCode::kTmpLoad:
    case ir::OpCode::kTmpStore:
    case ir::OpCode::kScopedIf:
    case ir::OpCode::kScopedElse:
    case ir::OpCode::kScopedEndIf:
    case ir::OpCode::kScopedLoop:
    case ir::OpCode::kScopedLoopBreak:
    case ir::OpCode::kScopedLoopContinue:
    case ir::OpCode::kScopedEndLoop:
    case ir::OpCode::kScopedSwitch:
    case ir::OpCode::kScopedSwitchCase:
    case ir::OpCode::kScopedSwitchDefault:
    case ir::OpCode::kScopedSwitchBreak:
    case ir::OpCode::kScopedEndSwitch:
    case ir::OpCode::kConsumeAs:
    case ir::OpCode::kFDot:
    case ir::OpCode::kFDotLegacy:
    case ir::OpCode::kFDotAdd:
    case ir::OpCode::kFDotAddLegacy:
    case ir::OpCode::kFMulLegacy:
    case ir::OpCode::kFMadLegacy:
    case ir::OpCode::kFPowLegacy:
    case ir::OpCode::kFLog2Legacy:
    case ir::OpCode::kUMSad:
    case ir::OpCode::kEvalIsSame:
    case ir::OpCode::kCount:
      util::logError("Invalid opcode ", op.getOpCode());
      assert(false);
      break;
  }
}

void SpirvBuilder::emitMemoryModel() {
  enableCapability(spv::CapabilityShader);
  enableCapability(spv::CapabilityPhysicalStorageBufferAddresses);
  enableCapability(spv::CapabilityVulkanMemoryModel);

  pushOp(m_memory_model,
         spv::OpMemoryModel,
         spv::AddressingModelPhysicalStorageBuffer64,
         spv::MemoryModelVulkan);
}

void SpirvBuilder::emitEntryPoint(const ir::Op& op) {
  constexpr dakt::string_view kName = "main";

  // Execution model and entry point ID come before the name
  constexpr usize kWordCount        = 3U;

  const auto      Stage     = op.getOperand(op.getFirstLiteralOperandIndex()).as<ir::ShaderStage>();
  m_entry_point_id          = getIdForOperand(op, 0U);

  spv::ExecutionModel model = spv::ExecutionModelVertex;

  switch (Stage) {
    case ir::ShaderStage::kVertex: model = spv::ExecutionModelVertex; break;

    case ir::ShaderStage::kPixel:
      addExecutionMode(spv::ExecutionModeOriginUpperLeft);
      model = spv::ExecutionModelFragment;
      break;

    case ir::ShaderStage::kGeometry:
      enableCapability(spv::CapabilityGeometry);
      model = spv::ExecutionModelGeometry;
      break;

    case ir::ShaderStage::kHull:
      enableCapability(spv::CapabilityTessellation);
      model                              = spv::ExecutionModelTessellationControl;

      // The actual entry point calls both functions, and is emitted at the end
      m_tess_control.controlPointFuncId  = getIdForOperand(op, 0U);
      m_tess_control.patchConstantFuncId = getIdForOperand(op, 1U);
      m_entry_point_id                   = allocId();
      break;

    case ir::ShaderStage::kDomain:
      enableCapability(spv::CapabilityTessellation);
      model = spv::ExecutionModelTessellationEvaluation;
      break;

    case ir::ShaderStage::kCompute: model = spv::ExecutionModelGLCompute; break;

    case ir::ShaderStage::kNone   : assert(false); break;
  }

  m_entry_point.push_back(
    makeOpcodeToken(spv::OpEntryPoint, kWordCount + getStringWordCount(kName)));
  m_entry_point.push_back(static_cast<uint32t>(model));
  m_entry_point.push_back(m_entry_point_id);
  pushString(m_entry_point, kName);

  emitSourceName(op);

  m_stage = Stage;
}

void SpirvBuilder::emitHullShaderEntryPoint() {
  // Declare invocation ID built-in as necessary
  const uint32t UintTypeId = getIdForType(ir::ScalarType::kU32);
  const uint32t BoolTypeId = getIdForType(ir::ScalarType::kBool);

  if (m_tess_control.invocationId == 0U) {
    m_tess_control.invocationId = allocId();

    const uint32t VarTypeId     = getIdForPtrType(UintTypeId, spv::StorageClassInput);

    pushOp(m_declarations,
           spv::OpVariable,
           VarTypeId,
           m_tess_control.invocationId,
           spv::StorageClassInput);
    pushOp(m_decorations,
           spv::OpDecorate,
           m_tess_control.invocationId,
           spv::DecorationBuiltIn,
           spv::BuiltInInvocationId);

    addEntryPointId(m_tess_control.invocationId);
  }

  // Emit actual shader entry point
  const uint32t VoidTypeId = getIdForType(ir::Type());

  pushOp(m_code,
         spv::OpFunction,
         VoidTypeId,
         m_entry_point_id,
         spv::FunctionControlMaskNone,
         getIdForFuncType(SpirvFunctionTypeKey()));
  pushOp(m_code, spv::OpLabel, allocId());

  // Call control point function
  pushOp(m_code, spv::OpFunctionCall, VoidTypeId, allocId(), m_tess_control.controlPointFuncId);

  // Emit I/O barrier if control point outputs are read back
  if (m_tess_control.needsIoBarrier) {
    pushOp(m_code,
           spv::OpControlBarrier,
           makeConstU32(spv::ScopeWorkgroup),
           makeConstU32(spv::ScopeWorkgroup),
           makeConstU32(maskOf(spv::MemorySemanticsOutputMemoryMask,
                               spv::MemorySemanticsAcquireReleaseMask,
                               spv::MemorySemanticsMakeAvailableMask,
                               spv::MemorySemanticsMakeVisibleMask)));
  }

  // Call patch constant function on one thread
  const uint32t InvocationId = allocId();
  pushOp(m_code, spv::OpLoad, UintTypeId, InvocationId, m_tess_control.invocationId);

  const uint32t ConditionId = allocId();
  pushOp(m_code, spv::OpIEqual, BoolTypeId, ConditionId, InvocationId, makeConstU32(0U));

  const uint32t IfBlockId    = allocId();
  const uint32t MergeBlockId = allocId();

  pushOp(m_code, spv::OpSelectionMerge, MergeBlockId, spv::SelectionControlMaskNone);
  pushOp(m_code, spv::OpBranchConditional, ConditionId, IfBlockId, MergeBlockId);

  pushOp(m_code, spv::OpLabel, IfBlockId);
  pushOp(m_code, spv::OpFunctionCall, VoidTypeId, allocId(), m_tess_control.patchConstantFuncId);
  pushOp(m_code, spv::OpBranch, MergeBlockId);

  pushOp(m_code, spv::OpLabel, MergeBlockId);
  pushOp(m_code, spv::OpReturn);
  pushOp(m_code, spv::OpFunctionEnd);
}

void SpirvBuilder::emitSourceName(const ir::Op& op) {
  for (const ir::Op& use : m_builder->getUses(op.getDef())) {
    if (use.getOpCode() != ir::OpCode::kDebugName) {
      continue;
    }

    const dakt::string Name       = use.getLiteralString(use.getFirstLiteralOperandIndex());
    const uint32t      FileNameId = allocId();

    m_source.clear();
    m_source.push_back(makeOpcodeToken(spv::OpString, 2U + getStringWordCount(Name)));
    m_source.push_back(FileNameId);
    pushString(m_source, Name);

    pushOp(m_source, spv::OpSource, spv::SourceLanguageUnknown, 0U, FileNameId);
  }
}

void SpirvBuilder::emitSetFpMode(const ir::Op& op) {
  assert(op.getType().isScalarType() && op.getType().getBaseType(0U).isFloatType());

  const ir::ScalarType Type = op.getType().getBaseType(0U).getBaseType();
  ir::RoundModes       roundModes;
  ir::DenormModes      denormModes;
  bool                 preservesZeroInfNan = false;

  // Write back default flags and get supported modes
  switch (Type) {
    case ir::ScalarType::kF16:
      m_fp_mode.f16       = op.getFlags();
      roundModes          = m_options.supportedRoundModesF16;
      denormModes         = m_options.supportedDenormModesF16;
      preservesZeroInfNan = m_options.supportsZeroInfNanPreserveF16;
      break;

    case ir::ScalarType::kF32:
      m_fp_mode.f32       = op.getFlags();
      roundModes          = m_options.supportedRoundModesF32;
      denormModes         = m_options.supportedDenormModesF32;
      preservesZeroInfNan = m_options.supportsZeroInfNanPreserveF32;
      break;

    case ir::ScalarType::kF64:
      m_fp_mode.f64       = op.getFlags();
      roundModes          = m_options.supportedRoundModesF64;
      denormModes         = m_options.supportedDenormModesF64;
      preservesZeroInfNan = m_options.supportsZeroInfNanPreserveF64;
      break;

    default: assert(false); break;
  }

  const auto RoundMode  = op.getOperand(1U).as<ir::RoundMode>();
  const auto DenormMode = op.getOperand(2U).as<ir::DenormMode>();

  if (roundModes.test(RoundMode)) {
    emitRoundMode(RoundMode, ir::bitWidth(Type));
  }

  if (denormModes.test(DenormMode)) {
    emitDenormMode(DenormMode, ir::bitWidth(Type));
  }

  if (m_options.floatControls2) {
    // Set up default float control mode for the given type
    enableCapability(spv::CapabilityFloatControls2);

    const uint32t Flags = getFpModeFlags(op.getFlags());

    pushOp(m_execution_modes,
           spv::OpExecutionModeId,
           m_entry_point_id,
           spv::ExecutionModeFPFastMathDefault,
           getIdForType(Type),
           makeConstU32(Flags));
  } else if (preservesZeroInfNan
             && !op.getFlags().all(ir::OpFlag::kNoNan, ir::OpFlag::kNoInf, ir::OpFlag::kNoSz)) {
    // Without float controls 2, check if signed zero, inf or nan values matter for the given type,
    // and enable the mode if possible
    enableCapability(spv::CapabilitySignedZeroInfNanPreserve);
    addExecutionMode(spv::ExecutionModeSignedZeroInfNanPreserve, ir::bitWidth(Type));
  }
}

void SpirvBuilder::emitRoundMode(ir::RoundMode mode, uint32t bitWidth) {
  assert(mode == ir::RoundMode::kZero || mode == ir::RoundMode::kNearestEven);

  if (mode == ir::RoundMode::kZero) {
    enableCapability(spv::CapabilityRoundingModeRTZ);
    addExecutionMode(spv::ExecutionModeRoundingModeRTZ, bitWidth);
  } else {
    enableCapability(spv::CapabilityRoundingModeRTE);
    addExecutionMode(spv::ExecutionModeRoundingModeRTE, bitWidth);
  }
}

void SpirvBuilder::emitDenormMode(ir::DenormMode mode, uint32t bitWidth) {
  if (mode == ir::DenormMode::kFlush) {
    enableCapability(spv::CapabilityDenormFlushToZero);
    addExecutionMode(spv::ExecutionModeDenormFlushToZero, bitWidth);
  } else {
    enableCapability(spv::CapabilityDenormPreserve);
    addExecutionMode(spv::ExecutionModeDenormPreserve, bitWidth);
  }
}

void SpirvBuilder::emitSetCsWorkgroupSize(const ir::Op& op) {
  const auto X = op.getOperand(1U).as<uint32t>();
  const auto Y = op.getOperand(2U).as<uint32t>();
  const auto Z = op.getOperand(3U).as<uint32t>();

  pushOp(m_execution_modes,
         spv::OpExecutionModeId,
         m_entry_point_id,
         spv::ExecutionModeLocalSizeId,
         makeConstU32(X),
         makeConstU32(Y),
         makeConstU32(Z));
}

void SpirvBuilder::emitSetGsInstances(const ir::Op& op) {
  addExecutionMode(spv::ExecutionModeInvocations, op.getOperand(1U).as<uint32t>());
}

void SpirvBuilder::emitSetGsInputPrimitive(const ir::Op& op) {
  const auto Type          = op.getOperand(1U).as<ir::PrimitiveType>();
  m_geometry.inputVertices = ir::primitiveVertexCount(Type);

  addExecutionMode(getGsInputMode(Type));
}

void SpirvBuilder::emitSetGsOutputVertices(const ir::Op& op) {
  addExecutionMode(spv::ExecutionModeOutputVertices, op.getOperand(1U).as<uint32t>());
}

void SpirvBuilder::emitSetGsOutputPrimitive(const ir::Op& op) {
  addExecutionMode(getGsOutputMode(op.getOperand(1U).as<ir::PrimitiveType>()));

  m_geometry.streamMask = op.getOperand(2U).as<uint32t>();

  if (m_geometry.streamMask != 1U) {
    enableCapability(spv::CapabilityGeometryStreams);
  }
}

void SpirvBuilder::emitSetPsDepthMode(const ir::Op& op) {
  assert(m_stage == ir::ShaderStage::kPixel);

  addExecutionMode(op.getOpCode() == ir::OpCode::kSetPsDepthLessEqual
                     ? spv::ExecutionModeDepthLess
                     : spv::ExecutionModeDepthGreater);
}

void SpirvBuilder::emitSetPsEarlyFragmentTest() {
  assert(m_stage == ir::ShaderStage::kPixel);

  addExecutionMode(spv::ExecutionModeEarlyFragmentTests);
}

void SpirvBuilder::emitSetTessPrimitive(const ir::Op& op) {
  assert(m_stage == ir::ShaderStage::kHull);

  // Mapping to SPIR-V execution modes is non-trivial
  const auto Type = op.getOperand(1U).as<ir::PrimitiveType>();

  if (Type == ir::PrimitiveType::kPoints) {
    addExecutionMode(spv::ExecutionModePointMode);
  }

  if (Type == ir::PrimitiveType::kTriangles) {
    addExecutionMode(op.getOperand(2U).as<ir::TessWindingOrder>() == ir::TessWindingOrder::kCw
                       ? spv::ExecutionModeVertexOrderCw
                       : spv::ExecutionModeVertexOrderCcw);
  }

  addExecutionMode(getTessPartitioningMode(op.getOperand(3U).as<ir::TessPartitioning>()));
}

void SpirvBuilder::emitSetTessDomain(const ir::Op& op) {
  assert(m_stage == ir::ShaderStage::kHull || m_stage == ir::ShaderStage::kDomain);

  addExecutionMode(getTessDomainMode(op.getOperand(1U).as<ir::PrimitiveType>()));
}

void SpirvBuilder::emitSetTessControlPoints(const ir::Op& op) {
  assert(m_stage == ir::ShaderStage::kHull);

  addExecutionMode(spv::ExecutionModeOutputVertices, op.getOperand(2U).as<uint32t>());
}

void SpirvBuilder::addEntryPointId(uint32t id) {
  assert(!m_entry_point.empty());

  m_entry_point.front() += 1U << spv::WordCountShift;
  m_entry_point.push_back(id);
}

auto SpirvBuilder::enableCapability(spv::Capability capability) -> bool {
  if (!m_enabled_caps.insert(capability).second) {
    return false;
  }

  pushOp(m_capabilities, spv::OpCapability, capability);

  const dakt::string_view Extension = getExtension(capability);

  if (!Extension.empty()) {
    enableExtension(Extension);
  }

  return true;
}

void SpirvBuilder::enableExtension(dakt::string_view name) {
  if (m_enabled_extensions.insert(name).second) {
    m_extensions.push_back(makeOpcodeToken(spv::OpExtension, 1U + getStringWordCount(name)));
    pushString(m_extensions, name);
  }
}

auto SpirvBuilder::importGlslExt() -> uint32t {
  constexpr dakt::string_view kName = "GLSL.std.450";

  if (m_glsl_ext_id == 0U) {
    m_glsl_ext_id = allocId();

    m_imports.push_back(makeOpcodeToken(spv::OpExtInstImport, 2U + getStringWordCount(kName)));
    m_imports.push_back(m_glsl_ext_id);
    pushString(m_imports, kName);
  }

  return m_glsl_ext_id;
}

void SpirvBuilder::emitDebugName(ir::SsaDef def, uint32t id) {
  const auto Entry = m_debug_names.find(def);

  if (Entry == m_debug_names.end()) {
    return;
  }

  const ir::Op& debugOp = m_builder->getOp(Entry->second);

  if (debugOp.getOpCode() == ir::OpCode::kDebugName) {
    setDebugName(id, debugOp.getLiteralString(1U));
    return;
  }

  // Semantic names have an index, which is left out if it is 0
  assert(debugOp.getOpCode() == ir::OpCode::kSemantic);

  const auto   Index = debugOp.getOperand(1U).as<uint32t>();
  dakt::string name  = debugOp.getLiteralString(2U);

  if (Index != 0U) {
    name += dakt::to_string(Index);
  }

  setDebugName(id, name);
}

void SpirvBuilder::emitDebugTypeName(ir::SsaDef def, uint32t id, dakt::string_view suffix) {
  const auto Entry = m_debug_names.find(def);

  if (Entry == m_debug_names.end()) {
    return;
  }

  const ir::Op& debugOp = m_builder->getOp(Entry->second);

  if (debugOp.getOpCode() == ir::OpCode::kDebugName) {
    setDebugName(id, debugOp.getLiteralString(1U).append(suffix));
  }
}

void SpirvBuilder::emitDebugMemberNames(ir::SsaDef def, uint32t structId) {
  for (const ir::Op& use : m_builder->getUses(def)) {
    if (use.getOpCode() == ir::OpCode::kDebugMemberName) {
      setDebugMemberName(structId, use.getOperand(1U).as<uint32t>(), use.getLiteralString(2U));
    }
  }
}

void SpirvBuilder::emitDebugPushDataName(const PushDataMember& member,
                                         uint32t               structId,
                                         uint32t               memberIdx) {
  const bool bIsStruct        = m_builder->getOp(member.def).getType().isStructType();

  // A variable that is not a struct has a name of its own
  const ir::OpCode NameOpCode = bIsStruct ? ir::OpCode::kDebugMemberName : ir::OpCode::kDebugName;

  for (const ir::Op& use : m_builder->getUses(member.def)) {
    if (use.getOpCode()
        == NameOpCode
        && (!bIsStruct || use.getOperand(1U).as<uint32t>() == member.member)) {
      setDebugMemberName(structId, memberIdx, use.getLiteralString(bIsStruct ? 2U : 1U));
      return;
    }
  }
}

void SpirvBuilder::setDebugName(uint32t id, dakt::string_view name) {
  m_debug.push_back(makeOpcodeToken(spv::OpName, 2U + getStringWordCount(name)));
  m_debug.push_back(id);
  pushString(m_debug, name);
}

void SpirvBuilder::setDebugMemberName(uint32t id, uint32t member, dakt::string_view name) {
  m_debug.push_back(makeOpcodeToken(spv::OpMemberName, 3U + getStringWordCount(name)));
  m_debug.push_back(id);
  m_debug.push_back(member);
  pushString(m_debug, name);
}

auto SpirvBuilder::isMultiStreamGs() const noexcept -> bool {
  return m_geometry.streamMask > 1U;
}

auto SpirvBuilder::declaresPlainBufferResource(const ir::Op& op) -> bool {
  switch (op.getOpCode()) {
    case ir::OpCode::kDclCbv:
    case ir::OpCode::kDclUavCounter: return true;

    case ir::OpCode::kDclSrv:
    case ir::OpCode::kDclUav:
      return ir::resourceIsBuffer(getResourceKind(op)) && !ir::resourceIsTyped(getResourceKind(op));

    default: return false;
  }
}

auto SpirvBuilder::getResourceKind(const ir::Op& op) -> ir::ResourceKind {
  assert(op.getOpCode()
         == ir::OpCode::kDclSrv
         || op.getOpCode()
         == ir::OpCode::kDclUav
         || op.getOpCode()
         == ir::OpCode::kDclInputTarget);

  return op.getOperand(4U).as<ir::ResourceKind>();
}

auto SpirvBuilder::getUavFlags(const ir::Op& op) -> ir::UavFlags {
  constexpr uint32t kFlagsOperand = 5U;

  assert(op.getOpCode() == ir::OpCode::kDclUav);
  return op.getOperand(kFlagsOperand).as<ir::UavFlags>();
}

auto SpirvBuilder::getFpModeFlags(ir::OpFlags flags) -> uint32t {
  uint32t result = 0U;

  if (!flags.test(ir::OpFlag::kPrecise)) {
    result |= maskOf(spv::FPFastMathModeAllowRecipMask,
                     spv::FPFastMathModeAllowContractMask,
                     spv::FPFastMathModeAllowReassocMask,
                     spv::FPFastMathModeAllowTransformMask);
  }

  if (flags.test(ir::OpFlag::kNoNan)) {
    result |= maskOf(spv::FPFastMathModeNotNaNMask);
  }

  if (flags.test(ir::OpFlag::kNoInf)) {
    result |= maskOf(spv::FPFastMathModeNotInfMask);
  }

  if (flags.test(ir::OpFlag::kNoSz)) {
    result |= maskOf(spv::FPFastMathModeNSZMask);
  }

  return result;
}

auto SpirvBuilder::getAccessChainOp(const ir::Op& op) -> spv::Op {
  return op.getFlags().test(ir::OpFlag::kInBounds) ? spv::OpInBoundsAccessChain
                                                   : spv::OpAccessChain;
}

} // namespace dxbc_spv::spirv

DAKTLIB_END_NAMESPACE_SWVK
