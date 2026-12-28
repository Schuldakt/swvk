/// @file types.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Names of the enumerators of Direct3D 9 shader bytecode
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <limits>
#include <ostream>
#include <string_view>
#include <utility>

#include <dxbc-spirv/sm3/types.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

namespace {

// Each function returns an empty string for an unknown value

auto getName(ShaderType type) -> dakt::string_view {
  switch (type) {
    case ShaderType::kVertex: return "vs";
    case ShaderType::kPixel : return "ps";
  }

  return {};
}

auto getName(OpCode opCode) -> dakt::string_view {
  switch (opCode) {
    case OpCode::kNop         : return "nop";
    case OpCode::kMov         : return "mov";
    case OpCode::kAdd         : return "add";
    case OpCode::kSub         : return "sub";
    case OpCode::kMad         : return "mad";
    case OpCode::kMul         : return "mul";
    case OpCode::kRcp         : return "rcp";
    case OpCode::kRsq         : return "rsq";
    case OpCode::kDp3         : return "dp3";
    case OpCode::kDp4         : return "dp4";
    case OpCode::kMin         : return "min";
    case OpCode::kMax         : return "max";
    case OpCode::kSlt         : return "slt";
    case OpCode::kSge         : return "sge";
    case OpCode::kExp         : return "exp";
    case OpCode::kLog         : return "log";
    case OpCode::kLit         : return "lit";
    case OpCode::kDst         : return "dst";
    case OpCode::kLrp         : return "lrp";
    case OpCode::kFrc         : return "frc";
    case OpCode::kM4x4        : return "m4x4";
    case OpCode::kM4x3        : return "m4x3";
    case OpCode::kM3x4        : return "m3x4";
    case OpCode::kM3x3        : return "m3x3";
    case OpCode::kM3x2        : return "m3x2";
    case OpCode::kCall        : return "call";
    case OpCode::kCallNz      : return "call_nz";
    case OpCode::kLoop        : return "loop";
    case OpCode::kRet         : return "ret";
    case OpCode::kEndLoop     : return "endLoop";
    case OpCode::kLabel       : return "label";
    case OpCode::kDcl         : return "dcl";
    case OpCode::kPow         : return "pow";
    case OpCode::kCrs         : return "crs";
    case OpCode::kSgn         : return "sgn";
    case OpCode::kAbs         : return "abs";
    case OpCode::kNrm         : return "nrm";
    case OpCode::kSinCos      : return "sincos";
    case OpCode::kRep         : return "rep";
    case OpCode::kEndRep      : return "endrep";
    case OpCode::kIf          :
    case OpCode::kIfC         : return "if";
    case OpCode::kElse        : return "else";
    case OpCode::kEndIf       : return "endif";
    case OpCode::kBreak       :
    case OpCode::kBreakC      : return "break";
    case OpCode::kMova        : return "mova";
    case OpCode::kDefB        : return "defb";
    case OpCode::kDefI        : return "defi";
    case OpCode::kTexCrd      : return "texcoord";
    case OpCode::kTexKill     : return "texkill";
    case OpCode::kTexLd       : return "texld";
    case OpCode::kTexBem      : return "texbem";
    case OpCode::kTexBemL     : return "texbeml";
    case OpCode::kTexReg2Ar   : return "texreg2ar";
    case OpCode::kTexReg2Gb   : return "texreg2gb";
    case OpCode::kTexM3x2Pad  : return "texm3x2pad";
    case OpCode::kTexM3x2Tex  : return "texm3x2tex";
    case OpCode::kTexM3x3Pad  : return "texm3x3pad";
    case OpCode::kTexM3x3Tex  : return "texm3x3tex";
    case OpCode::kReserved0   : return "reserved0";
    case OpCode::kTexM3x3Spec : return "texm3x3spec";
    case OpCode::kTexM3x3VSpec: return "texm3x3vspec";
    case OpCode::kExpP        : return "expp";
    case OpCode::kLogP        : return "logp";
    case OpCode::kCnd         : return "cnd";
    case OpCode::kDef         : return "def";
    case OpCode::kTexReg2Rgb  : return "texreg2rgb";
    case OpCode::kTexDp3Tex   : return "texdp3tex";
    case OpCode::kTexM3x2Depth: return "texm3x2depth";
    case OpCode::kTexDp3      : return "texdp3";
    case OpCode::kTexM3x3     : return "texm3x3";
    case OpCode::kTexDepth    : return "texdepth";
    case OpCode::kCmp         : return "cmp";
    case OpCode::kBem         : return "bem";
    case OpCode::kDp2Add      : return "dp2add";
    case OpCode::kDsX         : return "dsX";
    case OpCode::kDsY         : return "dsY";
    case OpCode::kTexLdd      : return "texldd";
    case OpCode::kSetP        : return "setp";
    case OpCode::kTexLdl      : return "texldl";
    case OpCode::kBreakP      : return "break";
    case OpCode::kPhase       : return "phase";
    case OpCode::kComment     : return "comment";
    case OpCode::kEnd         : return "end";
  }

  return {};
}

auto getName(SemanticUsage usage) -> dakt::string_view {
  switch (usage) {
    case SemanticUsage::kPosition    : return "position";
    case SemanticUsage::kBlendWeight : return "weight";
    case SemanticUsage::kBlendIndices: return "blend";
    case SemanticUsage::kNormal      : return "normal";
    case SemanticUsage::kPointSize   : return "psize";
    case SemanticUsage::kTexCoord    : return "texcoord";
    case SemanticUsage::kTangent     : return "tangent";
    case SemanticUsage::kBinormal    : return "binormal";
    case SemanticUsage::kTessFactor  : return "tessfactor";
    case SemanticUsage::kPositionT   : return "position_t";
    case SemanticUsage::kColor       : return "color";
    case SemanticUsage::kFog         : return "fog";
    case SemanticUsage::kDepth       : return "depth";
    case SemanticUsage::kSample      : return "sample";
  }

  return {};
}

auto getName(TextureType type) -> dakt::string_view {
  switch (type) {
    case TextureType::kTexture2D  : return "2d";
    case TextureType::kTextureCube: return "cube";
    case TextureType::kTexture3D  : return "3d";
  }

  return {};
}

auto getName(RasterizerOutIndex index) -> dakt::string_view {
  switch (index) {
    case RasterizerOutIndex::kPosition : return "Pos";
    case RasterizerOutIndex::kFog      : return "Fog";
    case RasterizerOutIndex::kPointSize: return "PointSize";
  }

  return {};
}

auto getName(MiscTypeIndex index) -> dakt::string_view {
  switch (index) {
    case MiscTypeIndex::kPosition: return "Pos";
    case MiscTypeIndex::kFace    : return "Face";
  }

  return {};
}

auto getName(UnambiguousRegisterType type) -> dakt::string_view {
  constexpr uint32t kGenericOutputVersion = 3U;

  switch (type.registerType) {
    case RegisterType::kTemp         : return "r";
    case RegisterType::kMiscType     :
    case RegisterType::kInput        : return "v";
    case RegisterType::kConst        :
    case RegisterType::kConst2       :
    case RegisterType::kConst3       :
    case RegisterType::kConst4       : return "c";
    // Also kTexture
    case RegisterType::kAddr         : return type.shaderType == ShaderType::kVertex ? "a" : "t";
    case RegisterType::kRasterizerOut: return "o";
    case RegisterType::kAttributeOut : return "oD";
    // Also kOutput
    case RegisterType::kTexCoordOut:
      return type.shaderVersionMajor == kGenericOutputVersion ? "o" : "oT";
    case RegisterType::kConstBool    : return "b";
    case RegisterType::kLoop         : return "aL";
    case RegisterType::kPredicate    : return "p";
    case RegisterType::kPixelTexCoord: return "t";
    case RegisterType::kConstInt     : return "i";
    case RegisterType::kColorOut     : return "oC";
    case RegisterType::kDepthOut     : return "oDepth";
    case RegisterType::kSampler      : return "s";
    case RegisterType::kTempFloat16  : return "half";
    case RegisterType::kLabel        : return "l";
  }

  return {};
}

/// @returns Name of an index that has the given enum type
template <typename Index> auto getIndexName(uint32t index) -> dakt::string_view {
  // Register indices have more bits than the enum
  return index <= dakt::numeric_limits<uint8t>::max() ? getName(static_cast<Index>(index))
                                                      : dakt::string_view();
}

/// @brief Prints a name, or the type and number if there is no name
auto printName(dakt::ostream& os, dakt::string_view name, dakt::string_view type, uint32t value)
  -> dakt::ostream& {
  if (name.empty()) {
    return os << type << '(' << value << ')';
  }

  return os << name;
}

} // namespace

auto operator<<(dakt::ostream& os, ShaderType type) -> dakt::ostream& {
  return printName(os, getName(type), "ShaderType", dakt::to_underlying(type));
}

auto operator<<(dakt::ostream& os, OpCode opCode) -> dakt::ostream& {
  return printName(os, getName(opCode), "Opcode", dakt::to_underlying(opCode));
}

auto operator<<(dakt::ostream& os, SemanticUsage usage) -> dakt::ostream& {
  return printName(os, getName(usage), "SemanticUsage", dakt::to_underlying(usage));
}

auto operator<<(dakt::ostream& os, TextureType type) -> dakt::ostream& {
  return printName(os, getName(type), "TextureType", dakt::to_underlying(type));
}

auto operator<<(dakt::ostream& os, RasterizerOutIndex index) -> dakt::ostream& {
  return printName(os, getName(index), "RasterizerOutValue", dakt::to_underlying(index));
}

auto operator<<(dakt::ostream& os, MiscTypeIndex index) -> dakt::ostream& {
  return printName(os, getName(index), "MiscTypeIndex", dakt::to_underlying(index));
}

auto operator<<(dakt::ostream& os, UnambiguousRegisterType type) -> dakt::ostream& {
  return printName(os, getName(type), "Register", dakt::to_underlying(type.registerType));
}

auto printRegisterIndex(dakt::ostream& os, RegisterType type, uint32t index) -> dakt::ostream& {
  switch (type) {
    case RegisterType::kMiscType:
      return printName(os, getIndexName<MiscTypeIndex>(index), "MiscTypeIndex", index);
    case RegisterType::kRasterizerOut:
      return printName(os, getIndexName<RasterizerOutIndex>(index), "RasterizerOutValue", index);
    default: return os << index;
  }
}

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK
