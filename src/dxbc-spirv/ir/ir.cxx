/// @file ir.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Types, operands and instructions of the shader intermediate representation
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <ios>
#include <ostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/util/bit.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// Number of characters that fit into one operand
constexpr uint32t kCharsPerOperand = sizeof(uint64t);

auto              nameOf(ScalarType value) -> dakt::string_view {
  switch (value) {
    case ScalarType::kVoid       : return "void";
    case ScalarType::kUnknown    : return "?";
    case ScalarType::kBool       : return "bool";
    case ScalarType::kI8         : return "i8";
    case ScalarType::kI16        : return "i16";
    case ScalarType::kI32        : return "i32";
    case ScalarType::kI64        : return "i64";
    case ScalarType::kU8         : return "u8";
    case ScalarType::kU16        : return "u16";
    case ScalarType::kU32        : return "u32";
    case ScalarType::kU64        : return "u64";
    case ScalarType::kF16        : return "f16";
    case ScalarType::kF32        : return "f32";
    case ScalarType::kF64        : return "f64";
    case ScalarType::kMinI16     : return "mini16";
    case ScalarType::kMinU16     : return "minu16";
    case ScalarType::kMinF16     : return "minf16";
    case ScalarType::kMinF10     : return "minf10";
    case ScalarType::kSampler    : return "sampler";
    case ScalarType::kCbv        : return "cbv";
    case ScalarType::kSrv        : return "srv";
    case ScalarType::kUav        : return "uav";
    case ScalarType::kUavCounter : return "uav_ctr";
    case ScalarType::kInputTarget: return "input_target";
    default                      : return {};
  }
}

auto nameOf(Construct value) -> dakt::string_view {
  switch (value) {
    case Construct::kNone               : return "None";
    case Construct::kStructuredSelection: return "StructuredSelection";
    case Construct::kStructuredLoop     : return "StructuredLoop";
    default                             : return {};
  }
}

auto nameOf(ResourceKind value) -> dakt::string_view {
  switch (value) {
    case ResourceKind::kBufferTyped     : return "BufferTyped";
    case ResourceKind::kBufferStructured: return "BufferStructured";
    case ResourceKind::kBufferRaw       : return "BufferRaw";
    case ResourceKind::kImage1D         : return "Image1D";
    case ResourceKind::kImage1DArray    : return "Image1DArray";
    case ResourceKind::kImage2D         : return "Image2D";
    case ResourceKind::kImage2DArray    : return "Image2DArray";
    case ResourceKind::kImage2DMS       : return "Image2DMS";
    case ResourceKind::kImage2DMSArray  : return "Image2DMSArray";
    case ResourceKind::kImageCube       : return "ImageCube";
    case ResourceKind::kImageCubeArray  : return "ImageCubeArray";
    case ResourceKind::kImage3D         : return "Image3D";
    default                             : return {};
  }
}

auto nameOf(PrimitiveType value) -> dakt::string_view {
  switch (value) {
    case PrimitiveType::kPoints      : return "Points";
    case PrimitiveType::kLines       : return "Lines";
    case PrimitiveType::kLinesAdj    : return "LinesAdj";
    case PrimitiveType::kTriangles   : return "Triangles";
    case PrimitiveType::kTrianglesAdj: return "TrianglesAdj";
    case PrimitiveType::kQuads       : return "Quads";
    default                          : return {};
  }
}

auto nameOf(TessWindingOrder value) -> dakt::string_view {
  switch (value) {
    case TessWindingOrder::kCcw: return "Ccw";
    case TessWindingOrder::kCw : return "Cw";
    default                    : return {};
  }
}

auto nameOf(TessPartitioning value) -> dakt::string_view {
  switch (value) {
    case TessPartitioning::kInteger  : return "Integer";
    case TessPartitioning::kFractOdd : return "FractOdd";
    case TessPartitioning::kFractEven: return "FractEven";
    default                          : return {};
  }
}

auto nameOf(BuiltIn value) -> dakt::string_view {
  switch (value) {
    case BuiltIn::kPosition               : return "Position";
    case BuiltIn::kClipDistance           : return "ClipDistance";
    case BuiltIn::kCullDistance           : return "CullDistance";
    case BuiltIn::kVertexId               : return "VertexId";
    case BuiltIn::kInstanceId             : return "InstanceId";
    case BuiltIn::kPrimitiveId            : return "PrimitiveId";
    case BuiltIn::kLayerIndex             : return "LayerIndex";
    case BuiltIn::kViewportIndex          : return "ViewportIndex";
    case BuiltIn::kGsVertexCountIn        : return "eGsVertexCountIn";
    case BuiltIn::kGsInstanceId           : return "GsInstanceId";
    case BuiltIn::kTessControlPointCountIn: return "TessControlPointCountIn";
    case BuiltIn::kTessControlPointId     : return "TessControlPointId";
    case BuiltIn::kTessCoord              : return "TessCoord";
    case BuiltIn::kTessFactorInner        : return "TessFactorInner";
    case BuiltIn::kTessFactorOuter        : return "TessFactorOuter";
    case BuiltIn::kSampleCount            : return "SampleCount";
    case BuiltIn::kSampleId               : return "SampleId";
    case BuiltIn::kSamplePosition         : return "SamplePosition";
    case BuiltIn::kSampleMask             : return "SampleMask";
    case BuiltIn::kIsFrontFace            : return "IsFrontFace";
    case BuiltIn::kDepth                  : return "Depth";
    case BuiltIn::kStencilRef             : return "StencilRef";
    case BuiltIn::kIsFullyCovered         : return "IsFullyCovered";
    case BuiltIn::kWorkgroupId            : return "WorkgroupId";
    case BuiltIn::kGlobalThreadId         : return "GlobalThreadId";
    case BuiltIn::kLocalThreadId          : return "LocalThreadId";
    case BuiltIn::kLocalThreadIndex       : return "LocalThreadIndex";
    case BuiltIn::kPointSize              : return "PointSize";
    case BuiltIn::kTessFactorLimit        : return "TessFactorLimit";
    case BuiltIn::kPointCoord             : return "PointCoord";
    case BuiltIn::kLegacyAlphaTest        : return "LegacyAlphaTest";
    case BuiltIn::kLegacyFog              : return "LegacyFog";
    case BuiltIn::kLegacyClipPlanes       : return "LegacyClipPlanes";
    case BuiltIn::kLegacyPointArgs        : return "LegacyPointArgs";
    case BuiltIn::kLegacySamplerState     : return "LegacySamplerState";
    case BuiltIn::kLegacyTextureStage     : return "LegacyTextureStage";
    case BuiltIn::kLegacyConstBool        : return "ConstBool";
    case BuiltIn::kLegacyConstInt         : return "ConstInt";
    case BuiltIn::kLegacyConstFloat       : return "ConstFloat";
    default                               : return {};
  }
}

auto nameOf(AtomicOp value) -> dakt::string_view {
  switch (value) {
    case AtomicOp::kLoad           : return "Load";
    case AtomicOp::kStore          : return "Store";
    case AtomicOp::kExchange       : return "Exchange";
    case AtomicOp::kCompareExchange: return "CompareExchange";
    case AtomicOp::kAdd            : return "Add";
    case AtomicOp::kSub            : return "Sub";
    case AtomicOp::kSMin           : return "SMin";
    case AtomicOp::kSMax           : return "SMax";
    case AtomicOp::kUMin           : return "UMin";
    case AtomicOp::kUMax           : return "UMax";
    case AtomicOp::kAnd            : return "And";
    case AtomicOp::kOr             : return "Or";
    case AtomicOp::kXor            : return "Xor";
    case AtomicOp::kInc            : return "Inc";
    case AtomicOp::kDec            : return "dec";
    default                        : return {};
  }
}

auto nameOf(UavFlag value) -> dakt::string_view {
  switch (value) {
    case UavFlag::kCoherent         : return "Coherent";
    case UavFlag::kReadOnly         : return "ReadOnly";
    case UavFlag::kWriteOnly        : return "WriteOnly";
    case UavFlag::kRasterizerOrdered: return "RasterizerOrdered";
    case UavFlag::kFixedFormat      : return "FixedFormat";
    default                         : return {};
  }
}

auto nameOf(InterpolationMode value) -> dakt::string_view {
  switch (value) {
    case InterpolationMode::kFlat         : return "Flat";
    case InterpolationMode::kCentroid     : return "Centroid";
    case InterpolationMode::kSample       : return "Sample";
    case InterpolationMode::kNoPerspective: return "NoPerspective";
    default                               : return {};
  }
}

auto nameOf(ShaderStage value) -> dakt::string_view {
  switch (value) {
    case ShaderStage::kPixel   : return "Pixel";
    case ShaderStage::kVertex  : return "Vertex";
    case ShaderStage::kGeometry: return "Geometry";
    case ShaderStage::kHull    : return "Hull";
    case ShaderStage::kDomain  : return "Domain";
    case ShaderStage::kCompute : return "Compute";
    default                    : return {};
  }
}

auto nameOf(Scope value) -> dakt::string_view {
  switch (value) {
    case Scope::kThread   : return "Thread";
    case Scope::kQuad     : return "Quad";
    case Scope::kSubgroup : return "Subgroup";
    case Scope::kWorkgroup: return "Workgroup";
    case Scope::kGlobal   : return "Global";
    default               : return {};
  }
}

auto nameOf(MemoryType value) -> dakt::string_view {
  switch (value) {
    case MemoryType::kLds: return "Lds";
    case MemoryType::kUav: return "Uav";
    default              : return {};
  }
}

auto nameOf(DerivativeMode value) -> dakt::string_view {
  switch (value) {
    case DerivativeMode::kDefault: return "Default";
    case DerivativeMode::kCoarse : return "Coarse";
    case DerivativeMode::kFine   : return "Fine";
    default                      : return {};
  }
}

auto nameOf(RovScope value) -> dakt::string_view {
  switch (value) {
    case RovScope::kSample  : return "Sample";
    case RovScope::kPixel   : return "Pixel";
    case RovScope::kVrsBlock: return "VrsBlock";
    default                 : return {};
  }
}

auto nameOf(RoundMode value) -> dakt::string_view {
  switch (value) {
    case RoundMode::kZero       : return "Zero";
    case RoundMode::kNearestEven: return "NearestEven";
    case RoundMode::kNegativeInf: return "NegativeInf";
    case RoundMode::kPositiveInf: return "PositiveInf";
    default                     : return {};
  }
}

auto nameOf(DenormMode value) -> dakt::string_view {
  switch (value) {
    case DenormMode::kFlush   : return "Flush";
    case DenormMode::kPreserve: return "Preserve";
    default                   : return {};
  }
}

auto nameOf(OpFlag value) -> dakt::string_view {
  switch (value) {
    case OpFlag::kPrecise       : return "precise";
    case OpFlag::kInvariant     : return "invariant";
    case OpFlag::kNonUniform    : return "nonuniform";
    case OpFlag::kSparseFeedback: return "sparsefeedback";
    case OpFlag::kNoNan         : return "nonan";
    case OpFlag::kNoInf         : return "noinf";
    case OpFlag::kNoSz          : return "nosz";
    case OpFlag::kInBounds      : return "inbounds";
    default                     : return {};
  }
}

auto nameOf(OpCode value) -> dakt::string_view {
  switch (value) {
    case OpCode::kEntryPoint            : return "EntryPoint";
    case OpCode::kSemantic              : return "Semantic";
    case OpCode::kDebugName             : return "DebugName";
    case OpCode::kDebugMemberName       : return "DebugMemberName";
    case OpCode::kConstant              : return "Constant";
    case OpCode::kUndef                 : return "Undef";
    case OpCode::kSetCsWorkgroupSize    : return "SetCsWorkgroupSize";
    case OpCode::kSetGsInstances        : return "SetGsInstances";
    case OpCode::kSetGsInputPrimitive   : return "SetGsInputPrimitive";
    case OpCode::kSetGsOutputVertices   : return "SetGsOutputVertices";
    case OpCode::kSetGsOutputPrimitive  : return "SetGsOutputPrimitive";
    case OpCode::kSetPsEarlyFragmentTest: return "SetPsEarlyFragmentTest";
    case OpCode::kSetPsDepthGreaterEqual: return "SetPsDepthGreaterEqual";
    case OpCode::kSetPsDepthLessEqual   : return "SetPsDepthLessEqual";
    case OpCode::kSetTessPrimitive      : return "SetTessPrimitive";
    case OpCode::kSetTessDomain         : return "SetTessDomain";
    case OpCode::kSetTessControlPoints  : return "SetTessControlPoints";
    case OpCode::kSetFpMode             : return "SetFpMode";
    case OpCode::kDclInput              : return "DclInput";
    case OpCode::kDclInputBuiltIn       : return "DclInputBuiltIn";
    case OpCode::kDclOutput             : return "DclOutput";
    case OpCode::kDclOutputBuiltIn      : return "DclOutputBuiltIn";
    case OpCode::kDclSpecConstant       : return "DclSpecConstant";
    case OpCode::kDclPushData           : return "DclPushData";
    case OpCode::kDclSampler            : return "DclSampler";
    case OpCode::kDclCbv                : return "DclCbv";
    case OpCode::kDclSrv                : return "DclSrv";
    case OpCode::kDclUav                : return "DclUav";
    case OpCode::kDclUavCounter         : return "DclUavCounter";
    case OpCode::kDclLds                : return "DclLds";
    case OpCode::kDclScratch            : return "DclScratch";
    case OpCode::kDclTmp                : return "DclTmp";
    case OpCode::kDclParam              : return "DclParam";
    case OpCode::kDclXfb                : return "DclXfb";
    case OpCode::kDclInputTarget        : return "DclInputTarget";
    case OpCode::kFunction              : return "Function";
    case OpCode::kFunctionEnd           : return "FunctionEnd";
    case OpCode::kFunctionCall          : return "FunctionCall";
    case OpCode::kLabel                 : return "Label";
    case OpCode::kBranch                : return "Branch";
    case OpCode::kBranchConditional     : return "BranchConditional";
    case OpCode::kSwitch                : return "Switch";
    case OpCode::kUnreachable           : return "Unreachable";
    case OpCode::kReturn                : return "Return";
    case OpCode::kPhi                   : return "Phi";
    case OpCode::kScopedIf              : return "ScopedIf";
    case OpCode::kScopedElse            : return "ScopedElse";
    case OpCode::kScopedEndIf           : return "ScopedEndIf";
    case OpCode::kScopedLoop            : return "ScopedLoop";
    case OpCode::kScopedLoopBreak       : return "ScopedLoopBreak";
    case OpCode::kScopedLoopContinue    : return "ScopedLoopContinue";
    case OpCode::kScopedEndLoop         : return "ScopedEndLoop";
    case OpCode::kScopedSwitch          : return "ScopedSwitch";
    case OpCode::kScopedSwitchCase      : return "ScopedSwitchCase";
    case OpCode::kScopedSwitchDefault   : return "ScopedSwitchDefault";
    case OpCode::kScopedSwitchBreak     : return "ScopedSwitchBreak";
    case OpCode::kScopedEndSwitch       : return "ScopedEndSwitch";
    case OpCode::kBarrier               : return "Barrier";
    case OpCode::kConvertFtoF           : return "ConvertFtoF";
    case OpCode::kConvertFtoI           : return "ConvertFtoI";
    case OpCode::kConvertItoF           : return "ConvertItoF";
    case OpCode::kConvertItoI           : return "ConvertItoI";
    case OpCode::kConvertF32toPackedF16 : return "ConvertF32toPackedF16";
    case OpCode::kConvertPackedF16toF32 : return "ConvertPackedF16toF32";
    case OpCode::kCast                  : return "Cast";
    case OpCode::kConsumeAs             : return "ConsumeAs";
    case OpCode::kCompositeExtract      : return "CompositeExtract";
    case OpCode::kCompositeConstruct    : return "CompositeConstruct";
    case OpCode::kCheckSparseAccess     : return "CheckSparseAccess";
    case OpCode::kParamLoad             : return "ParamLoad";
    case OpCode::kTmpLoad               : return "TmpLoad";
    case OpCode::kTmpStore              : return "TmpStore";
    case OpCode::kScratchLoad           : return "ScratchLoad";
    case OpCode::kScratchStore          : return "ScratchStore";
    case OpCode::kLdsLoad               : return "LdsLoad";
    case OpCode::kLdsStore              : return "LdsStore";
    case OpCode::kPushDataLoad          : return "PushDataLoad";
    case OpCode::kInputTargetLoad       : return "InputTargetLoad";
    case OpCode::kInputLoad             : return "InputLoad";
    case OpCode::kOutputLoad            : return "OutputLoad";
    case OpCode::kOutputStore           : return "OutputStore";
    case OpCode::kDescriptorLoad        : return "DescriptorLoad";
    case OpCode::kBufferLoad            : return "BufferLoad";
    case OpCode::kBufferStore           : return "BufferStore";
    case OpCode::kBufferQuerySize       : return "BufferQuerySize";
    case OpCode::kMemoryLoad            : return "MemoryLoad";
    case OpCode::kMemoryStore           : return "MemoryStore";
    case OpCode::kConstantLoad          : return "ConstantLoad";
    case OpCode::kLdsAtomic             : return "LdsAtomic";
    case OpCode::kBufferAtomic          : return "BufferAtomic";
    case OpCode::kImageAtomic           : return "ImageAtomic";
    case OpCode::kCounterAtomic         : return "CounterAtomic";
    case OpCode::kMemoryAtomic          : return "MemoryAtomic";
    case OpCode::kImageLoad             : return "ImageLoad";
    case OpCode::kImageStore            : return "ImageStore";
    case OpCode::kImageQuerySize        : return "ImageQuerySize";
    case OpCode::kImageQueryMips        : return "ImageQueryMips";
    case OpCode::kImageQuerySamples     : return "ImageQuerySamples";
    case OpCode::kImageSample           : return "ImageSample";
    case OpCode::kImageGather           : return "ImageGather";
    case OpCode::kImageComputeLod       : return "ImageComputeLod";
    case OpCode::kPointer               : return "Pointer";
    case OpCode::kEmitVertex            : return "EmitVertex";
    case OpCode::kEmitPrimitive         : return "EmitPrimitive";
    case OpCode::kDemote                : return "Demote";
    case OpCode::kInterpolateAtCentroid : return "InterpolateAtCentroid";
    case OpCode::kInterpolateAtSample   : return "InterpolateAtSample";
    case OpCode::kInterpolateAtOffset   : return "InterpolateAtOffset";
    case OpCode::kDerivX                : return "DerivX";
    case OpCode::kDerivY                : return "DerivY";
    case OpCode::kRovScopedLockBegin    : return "RovScopedLockBegin";
    case OpCode::kRovScopedLockEnd      : return "RovScopedLockEnd";
    case OpCode::kFEq                   : return "FEq";
    case OpCode::kFNe                   : return "FNe";
    case OpCode::kFLt                   : return "FLt";
    case OpCode::kFLe                   : return "FLe";
    case OpCode::kFGt                   : return "FGt";
    case OpCode::kFGe                   : return "FGe";
    case OpCode::kFIsNan                : return "FIsNan";
    case OpCode::kIEq                   : return "IEq";
    case OpCode::kINe                   : return "INe";
    case OpCode::kSLt                   : return "SLt";
    case OpCode::kSLe                   : return "SLe";
    case OpCode::kSGt                   : return "SGt";
    case OpCode::kSGe                   : return "SGe";
    case OpCode::kULt                   : return "ULt";
    case OpCode::kULe                   : return "ULe";
    case OpCode::kUGt                   : return "UGt";
    case OpCode::kUGe                   : return "UGe";
    case OpCode::kBAnd                  : return "BAnd";
    case OpCode::kBOr                   : return "BOr";
    case OpCode::kBEq                   : return "BEq";
    case OpCode::kBNe                   : return "BNe";
    case OpCode::kBNot                  : return "BNot";
    case OpCode::kSelect                : return "Select";
    case OpCode::kFAbs                  : return "FAbs";
    case OpCode::kFNeg                  : return "FNeg";
    case OpCode::kFAdd                  : return "FAdd";
    case OpCode::kFSub                  : return "FSub";
    case OpCode::kFMul                  : return "FMul";
    case OpCode::kFMulLegacy            : return "FMulLegacy";
    case OpCode::kFMad                  : return "FMad";
    case OpCode::kFMadLegacy            : return "FMadLegacy";
    case OpCode::kFDiv                  : return "FDiv";
    case OpCode::kFRcp                  : return "FRcp";
    case OpCode::kFSqrt                 : return "FSqrt";
    case OpCode::kFRsq                  : return "FRsq";
    case OpCode::kFExp2                 : return "FExp2";
    case OpCode::kFLog2                 : return "FLog2";
    case OpCode::kFSgn                  : return "FSgn";
    case OpCode::kFFract                : return "FFract";
    case OpCode::kFRound                : return "FRound";
    case OpCode::kFMin                  : return "FMin";
    case OpCode::kFMax                  : return "FMax";
    case OpCode::kFDot                  : return "FDot";
    case OpCode::kFDotLegacy            : return "FDotLegacy";
    case OpCode::kFDotAdd               : return "FDotAdd";
    case OpCode::kFDotAddLegacy         : return "FDotAddLegacy";
    case OpCode::kFLog2Legacy           : return "FLog2Legacy";
    case OpCode::kFClamp                : return "FClamp";
    case OpCode::kFSin                  : return "FSin";
    case OpCode::kFCos                  : return "FCos";
    case OpCode::kFPow                  : return "FPow";
    case OpCode::kFPowLegacy            : return "FPowLegacy";
    case OpCode::kIAnd                  : return "IAnd";
    case OpCode::kIOr                   : return "IOr";
    case OpCode::kIXor                  : return "IXor";
    case OpCode::kINot                  : return "INot";
    case OpCode::kIBitInsert            : return "IBitInsert";
    case OpCode::kUBitExtract           : return "UBitExtract";
    case OpCode::kSBitExtract           : return "SBitExtract";
    case OpCode::kIShl                  : return "IShl";
    case OpCode::kSShr                  : return "SShr";
    case OpCode::kUShr                  : return "UShr";
    case OpCode::kIBitCount             : return "IBitCount";
    case OpCode::kIBitReverse           : return "IBitReverse";
    case OpCode::kIFindLsb              : return "IFindLsb";
    case OpCode::kSFindMsb              : return "SFindMsb";
    case OpCode::kUFindMsb              : return "UFindMsb";
    case OpCode::kIAdd                  : return "IAdd";
    case OpCode::kIAddCarry             : return "IAddCarry";
    case OpCode::kISub                  : return "ISub";
    case OpCode::kISubBorrow            : return "ISubBorrow";
    case OpCode::kINeg                  : return "INeg";
    case OpCode::kIAbs                  : return "IAbs";
    case OpCode::kIMul                  : return "IMul";
    case OpCode::kUDiv                  : return "UDiv";
    case OpCode::kUMod                  : return "UMod";
    case OpCode::kSMin                  : return "SMin";
    case OpCode::kSMax                  : return "SMax";
    case OpCode::kSClamp                : return "SClamp";
    case OpCode::kUMin                  : return "UMin";
    case OpCode::kUMax                  : return "UMax";
    case OpCode::kUClamp                : return "UClamp";
    case OpCode::kUMSad                 : return "UMSad";
    case OpCode::kSMulExtended          : return "SMulExtended";
    case OpCode::kUMulExtended          : return "UMulExtended";
    case OpCode::kDrain                 : return "Drain";
    case OpCode::kEvalIsSame            : return "EvalIsSame";
    default                             : return {};
  }
}

/// @brief Prints the name of an enumerator, or the type and the number if it has none
template <typename Enum>
  requires dakt::is_enum_v<Enum>
auto printEnum(dakt::ostream& os, dakt::string_view typeName, Enum value) -> dakt::ostream& {
  const dakt::string_view Name = nameOf(value);

  if (!Name.empty()) {
    return os << Name;
  }

  return os << typeName << '(' << dakt::dec << uint32t{dakt::to_underlying(value)} << ')';
}

} // namespace

auto Type::addStructMember(BasicType type) -> Type& {
  assert(!type.isVoidType());

  m_members.push_back(type);
  return *this;
}

auto Type::addArrayDimension(uint32t size) -> Type& {
  m_sizes.at(m_dimensions) = static_cast<uint16t>(size);
  m_dimensions++;
  return *this;
}

auto Type::getSubType(uint32t index) const -> Type {
  if (isArrayType()) {
    Type result = *this;
    result.m_dimensions--;
    return result;
  }

  if (isStructType()) {
    return Type(getBaseType(index));
  }

  const BasicType Base = getBaseType(0U);
  return Base.isVector() ? Type(Base.getBaseType()) : Type();
}

auto Type::resolveFlattenedType(uint32t index) const noexcept -> ScalarType {
  uint32t componentCount = 0U;

  for (const BasicType Member : m_members) {
    componentCount += Member.getVectorSize();
  }

  if (componentCount == 0U) {
    return ScalarType::kVoid;
  }

  // Array elements all have the same type
  index %= componentCount;

  for (const BasicType Member : m_members) {
    if (index < Member.getVectorSize()) {
      return Member.getBaseType();
    }

    index -= Member.getVectorSize();
  }

  return ScalarType::kVoid;
}

auto Type::computeFlattenedScalarCount() const noexcept -> uint32t {
  uint32t count = 0U;

  for (const BasicType Member : m_members) {
    count += Member.getVectorSize();
  }

  for (uint32t i = 0U; i < m_dimensions; i++) {
    count *= getArraySize(i);
  }

  return count;
}

auto Type::computeTopLevelMemberCount() const noexcept -> uint32t {
  if (isArrayType()) {
    return getArraySize(m_dimensions - 1U);
  }

  return isStructType() ? getStructMemberCount() : getBaseType(0U).getVectorSize();
}

auto Type::computeScalarIndex(uint32t member) const -> uint32t {
  if (isArrayType()) {
    return member * getSubType(0U).computeFlattenedScalarCount();
  }

  if (isStructType()) {
    uint32t index = 0U;

    for (uint32t i = 0U; i < member; i++) {
      index += getBaseType(i).getVectorSize();
    }

    return index;
  }

  assert(isVectorType() || member == 0U);
  return isVectorType() ? member : 0U;
}

auto Type::byteSize() const noexcept -> uint32t {
  uint32t alignment = 0U;
  uint32t size      = 0U;

  for (const BasicType Member : m_members) {
    size      = util::align(size, Member.byteAlignment()) + Member.byteSize();
    alignment = dakt::max(alignment, Member.byteAlignment());
  }

  size = util::align(size, alignment);

  for (uint32t i = 0U; i < m_dimensions; i++) {
    // Only the outer-most dimension can be unbounded
    if (getArraySize(i) != 0U || i + 1U < m_dimensions) {
      size *= getArraySize(i);
    }
  }

  return size;
}

auto Type::byteAlignment() const noexcept -> uint32t {
  uint32t alignment = 0U;

  for (const BasicType Member : m_members) {
    alignment = dakt::max(alignment, Member.byteAlignment());
  }

  return alignment;
}

auto Type::byteOffset(uint32t member) const -> uint32t {
  if (isArrayType()) {
    return member * getSubType(0U).byteSize();
  }

  if (isStructType()) {
    assert(member < m_members.size());

    uint32t offset = 0U;

    for (uint32t i = 0U; i < member; i++) {
      offset = util::align(offset, getBaseType(i).byteAlignment()) + getBaseType(i).byteSize();
    }

    return util::align(offset, getBaseType(member).byteAlignment());
  }

  assert(member < dakt::max(getBaseType(0U).getVectorSize(), 1U));
  return isVectorType() ? member * getBaseType(0U).byteAlignment() : 0U;
}

auto Type::operator==(const Type& other) const noexcept -> bool {
  if (m_dimensions != other.m_dimensions || m_members.size() != other.m_members.size()) {
    return false;
  }

  for (uint32t i = 0U; i < m_dimensions; i++) {
    if (m_sizes[i] != other.m_sizes[i]) {
      return false;
    }
  }

  return dakt::ranges::equal(m_members, other.m_members);
}

auto makeLegacyAlphaTestType() -> Type {
  Type type;
  type
    .addStructMember(ScalarType::kU32)  // Compare op
    .addStructMember(ScalarType::kU32)  // Precision
    .addStructMember(ScalarType::kU32); // Alpha reference
  return type;
}

auto makeLegacyFogType() -> Type {
  Type type;
  type
    .addStructMember(ScalarType::kBool)    // Fog enable
    .addStructMember(ScalarType::kBool)    // Use Z for fog
    .addStructMember(ScalarType::kU32)     // Fog mode
    .addStructMember(ScalarType::kF32, 3U) // Color
    .addStructMember(ScalarType::kF32)     // Distance scale
    .addStructMember(ScalarType::kF32)     // Distance end
    .addStructMember(ScalarType::kF32);    // Density
  return type;
}

auto makeLegacyClipPlaneType() -> Type {
  constexpr uint32t kClipPlaneCount = 6U;

  Type              type(ScalarType::kU32); // Plane count

  for (uint32t i = 0U; i < kClipPlaneCount; i++) {
    type.addStructMember(ScalarType::kF32, 4U);
  }

  return type;
}

auto makeLegacyPointArgsType() -> Type {
  Type type;
  type
    .addStructMember(ScalarType::kBool) // Point sprite
    .addStructMember(ScalarType::kF32)  // Point size
    .addStructMember(ScalarType::kF32)  // Minimum size
    .addStructMember(ScalarType::kF32); // Maximum size
  return type;
}

auto makeLegacySamplerStateType(uint32t count) -> Type {
  Type type;
  type
    .addStructMember(ScalarType::kU32)  // Texture type
    .addStructMember(ScalarType::kBool) // Depth compare
    .addStructMember(ScalarType::kBool) // Projection
    .addStructMember(ScalarType::kBool) // Null
    .addStructMember(ScalarType::kBool) // Gather
    .addStructMember(ScalarType::kBool) // Clamp the depth reference
    .addStructMember(ScalarType::kF32); // Scale of the depth reference

  if (count != 0U) {
    type.addArrayDimension(count);
  }

  return type;
}

auto makeLegacyTextureStageType(uint32t count) -> Type {
  Type type;
  type
    .addStructMember(ScalarType::kF32, 2U) // Matrix row 0
    .addStructMember(ScalarType::kF32, 2U) // Matrix row 1
    .addStructMember(ScalarType::kF32)     // Scale
    .addStructMember(ScalarType::kF32);    // Offset

  if (count != 0U) {
    type.addArrayDimension(count);
  }

  return type;
}

auto Operand::getToString(dakt::string& str) const -> bool {
  constexpr uint32t kCharMask = 0xFFU;

  for (uint32t i = 0U; i < kCharsPerOperand; i++) {
    const auto Char = static_cast<char>((m_data >> (bit::kBitsPerByte * i)) & kCharMask);

    if (Char == '\0') {
      return false;
    }

    str += Char;
  }

  return true;
}

auto Op::addLiteralString(dakt::string_view string) -> Op& {
  // An empty string still needs one operand
  const usize OperandCount =
    dakt::max<usize>((string.size() + kCharsPerOperand - 1U) / kCharsPerOperand, 1U);

  for (usize i = 0U; i < OperandCount; i++) {
    uint64t literal = 0U;
    uint32t shift   = 0U;

    for (const char cChar : string.substr(i * kCharsPerOperand, kCharsPerOperand)) {
      literal |= uint64t{static_cast<uint8t>(cChar)} << shift;
      shift   += bit::kBitsPerByte;
    }

    addOperand(literal);
  }

  return *this;
}

auto Op::getLiteralString(uint32t index) const -> dakt::string {
  dakt::string str;

  for (uint32t i = index; i < getOperandCount(); i++) {
    getOperand(i).getToString(str);
  }

  return str;
}

auto Op::isEquivalent(const Op& other) const noexcept -> bool {
  return m_op_code
         == other.m_op_code
         && m_flags
         == other.m_flags
         && m_result_type
         == other.m_result_type
         && dakt::ranges::equal(m_operands, other.m_operands);
}

auto Op::getFirstLiteralOperandIndex() const noexcept -> uint32t {
  constexpr uint32t kImageGatherLiteral = 6U;

  switch (m_op_code) {
    case OpCode::kConstant:
    case OpCode::kBarrier:
    case OpCode::kEmitVertex:
    case OpCode::kEmitPrimitive:
    case OpCode::kRovScopedLockBegin:
    case OpCode::kRovScopedLockEnd    : return 0U;

    case OpCode::kSemantic            :
    case OpCode::kDebugName           :
    case OpCode::kDebugMemberName     :
    case OpCode::kSetCsWorkgroupSize  :
    case OpCode::kSetGsInstances      :
    case OpCode::kSetGsInputPrimitive :
    case OpCode::kSetGsOutputVertices :
    case OpCode::kSetGsOutputPrimitive:
    case OpCode::kSetTessPrimitive    :
    case OpCode::kSetTessDomain       :
    case OpCode::kSetTessControlPoints:
    case OpCode::kSetFpMode           :
    case OpCode::kDclInput            :
    case OpCode::kDclInputBuiltIn     :
    case OpCode::kDclOutput           :
    case OpCode::kDclOutputBuiltIn    :
    case OpCode::kDclSpecConstant     :
    case OpCode::kDclPushData         :
    case OpCode::kDclSampler          :
    case OpCode::kDclCbv              :
    case OpCode::kDclSrv              :
    case OpCode::kDclUav              :
    case OpCode::kDclXfb              :
    case OpCode::kDclInputTarget      :
    case OpCode::kDerivX              :
    case OpCode::kDerivY              :
    case OpCode::kFRound              :
    case OpCode::kPointer             :
    case OpCode::kScopedSwitchCase    : return 1U;

    case OpCode::kBufferLoad          :
    case OpCode::kMemoryLoad          : return 2U;

    case OpCode::kBufferStore         :
    case OpCode::kMemoryStore         : return 3U;

    case OpCode::kEntryPoint          :
    case OpCode::kLabel               :
    case OpCode::kLdsAtomic           :
    case OpCode::kBufferAtomic        :
    case OpCode::kImageAtomic         :
    case OpCode::kCounterAtomic       :
    case OpCode::kMemoryAtomic        : return getOperandCount() != 0U ? getOperandCount() - 1U : 0U;

    case OpCode::kImageGather         : return kImageGatherLiteral;

    default                           : return getOperandCount();
  }
}

auto operator<<(dakt::ostream& os, ScalarType value) -> dakt::ostream& {
  return printEnum(os, "ScalarType", value);
}

auto operator<<(dakt::ostream& os, Construct value) -> dakt::ostream& {
  return printEnum(os, "Construct", value);
}

auto operator<<(dakt::ostream& os, ResourceKind value) -> dakt::ostream& {
  return printEnum(os, "ResourceKind", value);
}

auto operator<<(dakt::ostream& os, TessWindingOrder value) -> dakt::ostream& {
  return printEnum(os, "TessWindingOrder", value);
}

auto operator<<(dakt::ostream& os, TessPartitioning value) -> dakt::ostream& {
  return printEnum(os, "TessPartitioning", value);
}

auto operator<<(dakt::ostream& os, BuiltIn value) -> dakt::ostream& {
  return printEnum(os, "BuiltIn", value);
}

auto operator<<(dakt::ostream& os, AtomicOp value) -> dakt::ostream& {
  return printEnum(os, "AtomicOp", value);
}

auto operator<<(dakt::ostream& os, UavFlag value) -> dakt::ostream& {
  return printEnum(os, "UavFlag", value);
}

auto operator<<(dakt::ostream& os, InterpolationMode value) -> dakt::ostream& {
  return printEnum(os, "InterpolationMode", value);
}

auto operator<<(dakt::ostream& os, ShaderStage value) -> dakt::ostream& {
  return printEnum(os, "ShaderStage", value);
}

auto operator<<(dakt::ostream& os, Scope value) -> dakt::ostream& {
  return printEnum(os, "Scope", value);
}

auto operator<<(dakt::ostream& os, MemoryType value) -> dakt::ostream& {
  return printEnum(os, "MemoryType", value);
}

auto operator<<(dakt::ostream& os, DerivativeMode value) -> dakt::ostream& {
  return printEnum(os, "DerivativeMode", value);
}

auto operator<<(dakt::ostream& os, RovScope value) -> dakt::ostream& {
  return printEnum(os, "RovScope", value);
}

auto operator<<(dakt::ostream& os, RoundMode value) -> dakt::ostream& {
  return printEnum(os, "RoundMode", value);
}

auto operator<<(dakt::ostream& os, DenormMode value) -> dakt::ostream& {
  return printEnum(os, "DenormMode", value);
}

auto operator<<(dakt::ostream& os, OpFlag value) -> dakt::ostream& {
  return printEnum(os, "OpFlag", value);
}

auto operator<<(dakt::ostream& os, OpCode value) -> dakt::ostream& {
  return printEnum(os, "OpCode", value);
}

auto operator<<(dakt::ostream& os, PrimitiveType value) -> dakt::ostream& {
  const uint32t VertexCount =
    uint32t{dakt::to_underlying(value)} - dakt::to_underlying(PrimitiveType::kPatch);

  if (VertexCount >= 1U && VertexCount <= kMaxPatchVertexCount) {
    return os << "Patch<" << VertexCount << ">";
  }

  return printEnum(os, "PrimitiveType", value);
}

auto operator<<(dakt::ostream& os, BasicType type) -> dakt::ostream& {
  os << type.getBaseType();
  return type.isVector() ? os << 'x' << type.getVectorSize() : os;
}

auto operator<<(dakt::ostream& os, const Type& type) -> dakt::ostream& {
  if (type.getStructMemberCount() > 1U) {
    os << '{' << type.getBaseType(0U);

    for (uint32t i = 1U; i < type.getStructMemberCount(); i++) {
      os << ',' << type.getBaseType(i);
    }

    os << '}';
  } else {
    os << type.getBaseType(0U);
  }

  for (uint32t i = 0U; i < type.getArrayDimensions(); i++) {
    const uint32t Size = type.getArraySize(i);

    if (Size != 0U || i + 1U < type.getArrayDimensions()) {
      os << '[' << Size << ']';
    } else {
      os << "[]";
    }
  }

  return os;
}

auto operator<<(dakt::ostream& os, SsaDef def) -> dakt::ostream& {
  return def ? os << '%' << def.getId() : os << "null";
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
