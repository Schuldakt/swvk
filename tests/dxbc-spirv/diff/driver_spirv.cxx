/// @file driver_spirv.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares the SPIR-V that the port emits with upstream. Built by run_spirv.sh only, and
///        not linted.
/// @version 0.1
/// @date 2026-12-25

#include <core/config>
#include <csetjmp>
#include <csignal>
#include <crtdbg.h>
#include <cstdlib>
#include <cstring>
#include <dxbc-spirv/dxbc/dxbc_api.h>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir_legalize.h>
#include <dxbc-spirv/ir/ir_serialize.h>
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/sm3/sm3_converter.h>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
#include <dxbc-spirv/spirv/spirv_builder.h>
#include <dxbc-spirv/tests/api/test_api.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <log/log.hxx>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

/// Upstream's legalizeIr without the first step, for the shaders that already have structured control
/// flow. Converting those would drop their branches.
namespace dxbc_spv::ir {
struct NoConversion {
  static void runPass(Builder&) {}
};
}
#define legalizeIr             legalizeStructuredIr
#define ConvertControlFlowPass NoConversion
#include <dxbc-spirv/ir/ir_legalize.cpp>
#undef legalizeIr
#undef ConvertControlFlowPass

namespace u  = ::dxbc_spv;
namespace ui = ::dxbc_spv::ir;
namespace us = ::dxbc_spv::spirv;
namespace pi = dakt::swvk::dxbc_spv::ir;
namespace ps = dakt::swvk::dxbc_spv::spirv;

namespace dakt::swvk {
Logger Logger::instance(std::string_view{});
}

using Bytes = std::vector<uint8_t>;
using Words = std::vector<uint32_t>;

static std::mt19937_64 G(1);
static uint64_t        checks = 0, mismatches = 0, words = 0, skipped = 0;
static std::string     current, output;
static std::map<uint32_t, uint64_t> opcodes;

static jmp_buf                      recover;
static const char*                  upstreamPhase = nullptr;
static std::map<std::string, int>   rejected;

/// Upstream asserts on some of its own test shaders, which are not in the form that legalizeIr
/// expects. Those are left out and counted. An assert of the port ends the program.
static void crash(int signal) {
  if (signal == SIGABRT && upstreamPhase) {
    rejected[upstreamPhase]++;
    std::signal(SIGABRT, crash);
    std::longjmp(recover, 1);
  }
  std::cerr << "CRASH (signal " << signal << ") in " << current << std::endl;
  std::_Exit(3);
}

static Bytes ser(const ui::Builder& b) {
  ui::Serializer s(b);
  Bytes          d(s.computeSerializedSize());
  if (!s.serialize(d.data(), d.size())) {
    abort();
  }
  return d;
}

/// Mappings that depend on all arguments
static uint32_t pushOffset(uint32_t stages) { return stages * 256u; }

struct UMapping : us::ResourceMapping {
  us::DescriptorBinding mapDescriptor(ui::ScalarType t, uint32_t s, uint32_t i) override {
    us::DescriptorBinding b;
    b.set     = uint32_t(t) - 22u;
    b.binding = i + s * 1000u;
    return b;
  }
  uint32_t mapPushData(ui::ShaderStageMask m) override { return pushOffset(uint32_t(m)); }
};
struct PMapping : ps::ResourceMapping {
  ps::DescriptorBinding mapDescriptor(pi::ScalarType t, uint32_t s, uint32_t i) override {
    return {.set = uint32_t(t) - 22u, .binding = i + s * 1000u};
  }
  uint32_t mapPushData(pi::ShaderStageMask m) override { return pushOffset(m.raw()); }
};

template <class T> static typename T::Options options(uint64_t r) {
  typename T::Options o;
  using RM = decltype(o.supportedRoundModesF16);
  using DM = decltype(o.supportedDenormModesF16);
  o.includeDebugNames             = r & 1;
  o.nvRawAccessChains             = r >> 1 & 1;
  o.dualSourceBlending            = r >> 2 & 1;
  o.floatControls2                = r >> 3 & 1;
  o.supportedRoundModesF16        = RM(uint8_t(r >> 4 & 3));
  o.supportedRoundModesF32        = RM(uint8_t(r >> 6 & 3));
  o.supportedRoundModesF64        = RM(uint8_t(r >> 8 & 3));
  o.supportedDenormModesF16       = DM(uint8_t(r >> 10 & 3));
  o.supportedDenormModesF32       = DM(uint8_t(r >> 12 & 3));
  o.supportedDenormModesF64       = DM(uint8_t(r >> 14 & 3));
  o.supportsZeroInfNanPreserveF16 = r >> 16 & 1;
  o.supportsZeroInfNanPreserveF32 = r >> 17 & 1;
  o.supportsZeroInfNanPreserveF64 = r >> 18 & 1;
  o.zeroInitializeScratch         = r >> 19 & 1;
  const uint32_t sizes[]          = {0, 0, 16, 256, 4096, 65536, 65537, 1u << 20};
  o.maxCbvSize                    = sizes[r >> 20 & 7];
  const int counts[]              = {-1, -1, -1, 0, 1, 2, 4, 14};
  o.maxCbvCount                   = counts[r >> 23 & 7];
  o.maxTessFactor                 = float(r >> 26 & 63);
  return o;
}

/// Opcodes that no pass leaves behind, and that both back ends reject
static bool isLowered(const ui::Builder& b) {
  for (const auto& op : b) {
    switch (op.getOpCode()) {
      case ui::OpCode::eDclTmp:
      case ui::OpCode::eTmpLoad:
      case ui::OpCode::eTmpStore:
      case ui::OpCode::eConsumeAs:
      case ui::OpCode::eFDot:
      case ui::OpCode::eFDotLegacy:
      case ui::OpCode::eFDotAdd:
      case ui::OpCode::eFDotAddLegacy:
      case ui::OpCode::eFMulLegacy:
      case ui::OpCode::eFMadLegacy:
      case ui::OpCode::eFPowLegacy:
      case ui::OpCode::eFLog2Legacy:
      case ui::OpCode::eUMSad:
      case ui::OpCode::eEvalIsSame: return false;
      default:
        if (op.getOpCode() >= ui::OpCode::eScopedIf && op.getOpCode() <= ui::OpCode::eScopedEndSwitch) {
          return false;
        }
        if (op.getType().isBasicType() && (op.getType().getBaseType(0).isMinPrecisionType() || op.getType().getBaseType(0).isUnknownType())) {
          return false;
        }
    }
    if (op.getOpCode() == ui::OpCode::eDclInputBuiltIn) {
      auto i = ui::BuiltIn(op.getOperand(1));
      if (i == ui::BuiltIn::eSampleCount || i >= ui::BuiltIn::eLegacyAlphaTest) {
        return false;
      }
    }
  }
  return true;
}

/// @returns Whether upstream accepts the shader
static bool buildUpstream(us::SpirvBuilder& b) {
  if (setjmp(recover)) {
    upstreamPhase = nullptr;
    return false;
  }
  upstreamPhase = "the back end";
  b.buildSpirvBinary();
  upstreamPhase = nullptr;
  return true;
}

static void compare(const std::string& name, const ui::Builder& src, uint32_t sets) {
  current = name;
  if (!isLowered(src)) {
    skipped++;
    return;
  }
  const Bytes      B = ser(src);
  ui::Builder      ub;
  pi::Builder      pb;
  ui::Deserializer ud(B.data(), B.size());
  if (!ud.deserialize(ub) || !pi::Deserializer(B).deserialize(pb)) {
    std::cerr << "cannot deserialize " << name << "\n";
    abort();
  }
  for (uint32_t i = 0; i < sets; i++) {
    // The first two sets are the defaults, and everything that the driver of upstream enables
    const uint64_t r = i == 0 ? 1 : i == 1 ? 0x100007fff9ull : G();
    current          = name + " options " + std::to_string(r);
    UMapping                 um;
    PMapping                 pm;
    us::BasicResourceMapping ubm;
    ps::BasicResourceMapping pbm;
    const bool               basic = i % 4 == 1;
    us::SpirvBuilder us_(ub, basic ? (us::ResourceMapping&)ubm : um, options<us::SpirvBuilder>(r));
    ps::SpirvBuilder ps_(pb, basic ? (ps::ResourceMapping&)pbm : pm, options<ps::SpirvBuilder>(r));
    if (!buildUpstream(us_)) {
      std::cerr << "upstream asserts on " << current << "\n";
      return;
    }
    ps_.buildSpirvBinary();
    const Words a = us_.getSpirvBinary(), b = ps_.getSpirvBinary();
    checks++;
    words += a.size();
    if (a != b) {
      if (mismatches++ < 10) {
        size_t at = 0;
        while (at < std::min(a.size(), b.size()) && a[at] == b[at]) {
          at++;
        }
        std::cerr << "MISMATCH " << current << " sizes " << a.size() << " " << b.size() << " at " << at << "\n";
      }
    }
    for (size_t k = 5; k < b.size(); k += std::max(1u, b[k] >> 16)) {
      opcodes[b[k] & 0xffff]++;
    }
    // Raw access chains and the like need no special treatment by the validator
    if (!output.empty() && i < 3) {
      auto file = name;
      for (auto& c : file) {
        if (!isalnum((unsigned char)c)) {
          c = '_';
        }
      }
      std::ofstream(output + "/" + file + "_" + std::to_string(i) + ".spv", std::ios::binary)
        .write((const char*)b.data(), b.size() * 4);
    }
  }
}

/// Stands in for the passes of DXVK that replace built-ins which do not exist in Vulkan: they become
/// push data if possible, and constant buffers otherwise
static void lowerBuiltIns(ui::Builder& b) {
  std::vector<ui::SsaDef> decls;
  for (auto i = b.getDeclarations().first; i != b.getDeclarations().second; i++) {
    if (i->getOpCode() == ui::OpCode::eDclInputBuiltIn) {
      auto w = ui::BuiltIn(i->getOperand(1));
      if (w == ui::BuiltIn::eSampleCount || w >= ui::BuiltIn::eLegacyAlphaTest) {
        decls.push_back(i->getDef());
      }
    }
  }
  // Blocks for the pixel shader and for all stages, which BasicResourceMapping keeps apart
  uint32_t offsets[] = {0, 0}, reg = 0;
  for (auto d : decls) {
    const ui::Op decl = b.getOp(d);
    ui::Type     type;
    for (uint32_t i = 0; i < decl.getType().getStructMemberCount(); i++) {
      auto m = decl.getType().getBaseType(i);
      type.addStructMember(m.isBoolType() ? ui::BasicType(ui::ScalarType::eU32, m.getVectorSize()) : m);
    }
    bool constant = !decl.getType().isArrayType();
    for (uint32_t i = 0; i < decl.getType().getArrayDimensions(); i++) {
      type.addArrayDimension(decl.getType().getArraySize(i));
    }
    std::vector<ui::SsaDef> uses;
    b.getUses(d, uses);
    for (auto x : uses) {
      if (b.getOp(x).getOpCode() == ui::OpCode::eInputLoad) {
        const auto& a = b.getOpForOperand(x, 1);
        constant      = constant && (!a || a.isConstant());
      }
    }
    const ui::SsaDef ep(decl.getOperand(0));
    const bool     shared = G() % 2 == 0;
    uint32_t&      offset = offsets[shared];
    const uint32_t start  = (offset + 7) & ~7u;
    constant              = constant && start + type.byteSize() <= (shared ? 64u : 32u);
    if (constant) {
      auto stage = !shared ? ui::ShaderStageMask(ui::ShaderStage::ePixel) : ui::ShaderStageMask(ui::ShaderStage::ePixel) | ui::ShaderStage::eVertex;
      b.rewriteOp(d, ui::Op::DclPushData(type, ep, start, stage));
      offset = start + type.byteSize();
    } else {
      b.rewriteOp(d, ui::Op::DclCbv(type, ep, 0, reg++, 1));
    }
    for (auto x : uses) {
      const ui::Op use = b.getOp(x);
      if (use.getOpCode() != ui::OpCode::eInputLoad) {
        continue;
      }
      const auto       old  = use.getType().getBaseType(0);
      const auto       t    = old.isBoolType() ? ui::BasicType(ui::ScalarType::eU32, old.getVectorSize()) : old;
      const ui::SsaDef addr(use.getOperand(1));
      ui::Op           load;
      if (constant) {
        load = ui::Op::PushDataLoad(t, d, addr);
      } else {
        auto desc = b.addBefore(x, ui::Op::DescriptorLoad(ui::ScalarType::eCbv, d, b.makeConstant(0u)));
        load      = ui::Op::BufferLoad(t, desc, addr, 4);
      }
      if (old.isBoolType()) {
        auto l = b.addBefore(x, load);
        b.rewriteOp(x, ui::Op::INe(old, l, b.makeConstantZero(t)));
      } else {
        b.rewriteOp(x, load);
      }
    }
  }
}

static ui::CompileOptions compileOptions(uint64_t r);

/// @returns Whether upstream could legalize the shader
static bool legalize(ui::Builder& b, uint64_t r) {
  if (setjmp(recover)) {
    upstreamPhase = nullptr;
    return false;
  }
  upstreamPhase = "legalizeIr";
  lowerBuiltIns(b);
  bool structured = false;
  for (const auto& op : b) {
    structured |= op.getOpCode() == ui::OpCode::eLabel;
  }
  structured ? ui::legalizeStructuredIr(b, compileOptions(r)) : ui::legalizeIr(b, compileOptions(r));
  upstreamPhase = nullptr;
  return true;
}

static ui::CompileOptions compileOptions(uint64_t r) {
  ui::CompileOptions o;
  auto               bit = [&r] { bool b = r & 1; r >>= 1; return b; };
  o.arithmeticOptions.lowerDot    = true;
  o.arithmeticOptions.lowerMsad   = true;
  o.arithmeticOptions.lowerSinCos = bit();
  o.arithmeticOptions.lowerUdiv = bit();
  o.arithmeticOptions.lowerF32toF16 = bit();
  o.arithmeticOptions.lowerConvertFtoI = bit();
  o.arithmeticOptions.lowerGsVertexCountIn = bit();
  o.arithmeticOptions.hasNvUnsignedItoFBug = bit();
  o.min16Options.enableFloat16 = bit();
  o.min16Options.enableInt16 = bit();
  o.resourceOptions.allowSubDwordScratchAndLds = bit();
  o.resourceOptions.flattenLds = bit();
  o.resourceOptions.flattenScratch = bit();
  o.resourceOptions.structuredCbv = bit();
  o.resourceOptions.structuredSrvUav = bit();
  o.bufferOptions.useTypedForRaw = bit();
  o.bufferOptions.useTypedForStructured = bit();
  o.bufferOptions.useTypedForSparseFeedback = bit();
  o.bufferOptions.useRawForTypedAtomic = bit();
  o.bufferOptions.forceFormatForTypedUavRead = bit();
  o.scalarizeOptions.subDwordVectors = bit();
  o.syncOptions.insertRovLocks = bit();
  o.syncOptions.insertLdsBarriers = bit();
  o.syncOptions.insertUavBarriers = bit();
  o.derivativeOptions.hoistNontrivialImplicitLodOps = bit();
  o.cseOptions.relocateDescriptorLoad = bit();
  o.cseOptions.resolveOverlappingLoads = bit();
  o.bufferIndexing.allowDynamicIndexing = bit();
  o.descriptorIndexing.optimizeDescriptorIndexing = bit();
  o.scratchOptions.unpackSmallArrays = bit();
  o.scratchOptions.unpackConstantIndexedArrays = bit();
  return o;
}

static std::optional<ui::Builder> frontEnd(const std::string& name, const Bytes& code) {
  if (code.size() > 4 && !std::memcmp(code.data(), "DXBC", 4)) {
    u::dxbc::Converter::Options o;
    o.includeDebugNames = code.size() & 4;
    o.lowerIcb          = code.size() & 8;
    o.name              = "shader";
    return u::dxbc::compileShaderToIr(code.data(), code.size(), o);
  }
  u::sm3::Converter::Options o;
  o.includeDebugNames       = code.size() & 4;
  o.fastFloatEmulation      = code.size() & 8;
  o.forceDynamicTextureType = (code.size() & 16) && name.starts_with("ps");
  o.name                    = "shader";
  u::sm3::Converter converter(u::util::ByteReader(code.data(), code.size()), o);
  ui::Builder       b;
  if (!converter.convertShader(b)) {
    return std::nullopt;
  }
  return b;
}

/// Shader with a single function, or with two if it is a hull shader. The code goes into the first.
struct Manual : ui::Builder {
  using Op = ui::Op;
  using S  = ui::ScalarType;
  using T  = ui::Type;
  using V  = ui::BasicType;
  ui::SsaDef ep, function, label;

  explicit Manual(ui::ShaderStage stage) {
    function = add(Op::Function(T()));
    add(Op::FunctionEnd());
    if (stage == ui::ShaderStage::eHull) {
      auto patch = add(Op::Function(T()));
      auto end   = add(Op::FunctionEnd());
      ep         = add(Op::EntryPoint(function, patch, stage));
      addBefore(end, Op::Label());
      addBefore(end, Op::Return());
    } else {
      ep = add(Op::EntryPoint(function, stage));
    }
    setCursor(function);
    if (stage == ui::ShaderStage::eCompute) {
      add(Op::SetCsWorkgroupSize(ep, 4u, 2u, 1u));
    }
    label = add(Op::Label());
  }
  ui::SsaDef load(T t, ui::SsaDef decl, uint32_t index = 0) {
    return add(Op::DescriptorLoad(t, decl, makeConstant(index)));
  }
  void run(const std::string& name, uint32_t sets) {
    add(Op::Return());
    compare("manual/" + name, *this, sets);
  }
};

static ui::UavFlags uavFlags(uint32_t bits) {
  ui::UavFlags f = {};
  for (uint32_t i = 0; i < 5; i++) {
    if (bits >> i & 1) {
      f |= ui::UavFlag(1u << i);
    }
  }
  return f;
}

/// Shaders for everything in the back end that the front ends and the passes never produce
static void manual(uint32_t sets) {
  using Op = ui::Op;
  using S  = ui::ScalarType;
  using T  = ui::Type;
  using V  = ui::BasicType;
  using ui::ShaderStage;
  using ui::SsaDef;
  const S scalars[] = {S::eI8, S::eU8, S::eI16, S::eU16, S::eI32, S::eU32, S::eI64, S::eU64, S::eF16, S::eF32, S::eF64};

  // Hull shader that does not declare the invocation ID
  Manual(ShaderStage::eHull).run("hull", sets);

  {
    Manual b(ShaderStage::ePixel);
    b.add(Op::DclSpecConstant(S::eBool, b.ep, 0u, true));
    b.add(Op::DclSpecConstant(S::eBool, b.ep, 1u, false));
    uint32_t id = 2;
    auto spec = [&](S t, auto v) { b.add(Op::DebugName(b.add(Op::DclSpecConstant(t, b.ep, id++, v)), "spec")); };
    for (int64_t v : {int64_t(-3), int64_t(5), int64_t(0x123456789abcdef0)}) {
      spec(S::eI8, int8_t(v));
      spec(S::eU8, uint8_t(v));
      spec(S::eI16, int16_t(v));
      spec(S::eU16, uint16_t(v));
      spec(S::eI32, int32_t(v));
      spec(S::eU32, uint32_t(v));
      spec(S::eF32, float(v));
      spec(S::eI64, int64_t(v));
      spec(S::eU64, uint64_t(v));
      spec(S::eF64, double(v));
    }
    b.run("spec constants", sets);
  }
  // Constants of every type, as scalars, vectors, arrays and structs
  {
    Manual b(ShaderStage::eCompute);
    for (S t : scalars) {
      for (uint32_t n = 1; n <= 4; n++) {
        for (uint32_t k = 0; k < 3; k++) {
          Op c(ui::OpCode::eConstant, T(V(t, n)));
          T  array = T(t, n).addArrayDimension(2);
          Op a(ui::OpCode::eConstant, array);
          Op s(ui::OpCode::eConstant, T().addStructMember(t, n).addStructMember(S::eBool).addStructMember(S::eU32));
          for (uint32_t i = 0; i < 2 * n; i++) {
            const uint64_t v = k ? G() : 0xffffffffffffffffull;
            ui::Operand    o;
            switch (ui::byteSize(t)) {
              case 1 : o = t == S::eI8 ? ui::Operand(int8_t(v)) : ui::Operand(uint8_t(v)); break;
              case 2 : o = t == S::eI16 ? ui::Operand(int16_t(v)) : ui::Operand(uint16_t(v)); break;
              case 4 : o = t == S::eI32 ? ui::Operand(int32_t(v)) : ui::Operand(uint32_t(v)); break;
              default: o = ui::Operand(uint64_t(v)); break;
            }
            if (i < n) {
              c.addOperand(o);
              s.addOperand(o);
            }
            a.addOperand(o);
          }
          s.addOperand(bool(k & 1)).addOperand(k);
          b.add(c);
          b.add(a);
          b.add(s);
        }
        b.add(Op::Undef(V(t, n)));
      }
    }
    b.add(Op::Undef(T(S::eF32, 2).addArrayDimension(3)));
    b.run("constants", sets);
  }
  // Built-ins that only the passes read, before and after a phi refers to the load
  for (uint32_t forward = 0; forward < 2; forward++) {
    for (uint32_t k = 0; k < 6; k++) {
      Manual     b(k == 1 ? ShaderStage::eHull : k == 2 ? ShaderStage::eGeometry : ShaderStage::ePixel);
      SsaDef     decl, address;
      T          type = k == 2 ? S::eU32 : S::eF32;
      if (k == 1) {
        decl = b.add(Op::DclInputBuiltIn(S::eF32, b.ep, ui::BuiltIn::eTessFactorLimit));
      } else if (k == 2) {
        b.add(Op::SetGsInputPrimitive(b.ep, ui::PrimitiveType::eTrianglesAdj));
        decl = b.add(Op::DclInputBuiltIn(S::eU32, b.ep, ui::BuiltIn::eGsVertexCountIn));
      } else if (k == 5) {
        type = S::eU32;
        decl = b.add(Op::DclInputBuiltIn(S::eU32, b.ep, ui::BuiltIn::eSampleMask));
      } else {
        decl = b.add(Op::DclInputBuiltIn(V(S::eF32, 2), b.ep, ui::BuiltIn::eSamplePosition));
        if (k == 0) {
          type = V(S::eF32, 2);
        } else {
          address = b.makeConstant(k - 3);
        }
      }
      b.add(Op::Semantic(decl, k, "SV_Something"));
      if (forward) {
        // The phi of a loop comes before the value
        auto cond = b.add(Op::DclSpecConstant(S::eBool, b.ep, 0u, false));
        auto init = b.makeConstantZero(type);
                auto merge = b.add(Op::Label());
        auto cont  = b.addBefore(merge, Op::Label());
        auto head  = b.addBefore(cont, Op::LabelLoop(merge, cont));
        b.addBefore(head, Op::Branch(head));
        auto phi = b.addBefore(cont, Op::Phi(type));
        b.addBefore(cont, Op::BranchConditional(cond, cont, merge));
        auto load = b.addBefore(merge, Op::InputLoad(type, decl, address));
        b.addBefore(merge, Op::Branch(head));
        b.rewriteOp(phi, Op::Phi(type).addPhi(b.label, init).addPhi(cont, load));
        b.add(Op::DebugName(load, "loaded"));
        b.setCursor(merge);
      } else {
        b.add(Op::DebugName(b.add(Op::InputLoad(type, decl, address)), "loaded"));
      }
      b.run("built-in " + std::to_string(k) + (forward ? " forward" : ""), sets);
    }
  }
  // Parameters, with and without an ID that is known in advance
  for (uint32_t forward = 0; forward < 2; forward++) {
    Manual b(ShaderStage::ePixel);
    auto   p0 = b.add(Op::DclParam(S::eF32)), p1 = b.add(Op::DclParam(V(S::eU32, 3)));
    b.add(Op::DebugName(p0, "first"));
    b.add(Op::Semantic(p1, 0u, "second"));
    auto f     = b.addBefore(b.function, Op::Function(S::eF32).addParam(p0).addParam(p1));
    auto label = b.addAfter(f, Op::Label());
    auto end   = b.addAfter(label, Op::FunctionEnd());
    auto cond  = b.add(Op::DclSpecConstant(S::eBool, b.ep, 0u, false));
    auto merge = b.addBefore(end, Op::Label());
    auto cont  = b.addBefore(merge, Op::Label());
    auto head  = b.addBefore(cont, Op::LabelLoop(merge, cont));
    b.addBefore(head, Op::Branch(head));
    auto phi = b.addBefore(cont, Op::Phi(S::eF32));
    b.addBefore(cont, Op::BranchConditional(cond, cont, merge));
    auto load = b.addBefore(merge, Op::ParamLoad(S::eF32, f, p0));
    b.addBefore(merge, Op::ParamLoad(V(S::eU32, 3), f, p1));
    b.addBefore(merge, Op::Branch(head));
    b.rewriteOp(phi, Op::Phi(S::eF32).addPhi(label, b.makeConstant(1.0f)).addPhi(cont, forward ? load : b.makeConstant(2.0f)));
    b.addBefore(end, Op::Return(S::eF32, phi));
    b.add(Op::FunctionCall(S::eF32, f).addParam(b.makeConstant(2.0f)).addParam(b.makeConstant(1u, 2u, 3u)));
    b.run(forward ? "parameters forward" : "parameters", sets);
  }
  // Storage images with every combination of flags
  for (uint32_t bits = 0; bits < 32; bits++) {
    for (auto stage : {ShaderStage::ePixel, ShaderStage::eCompute}) {
      Manual     b(stage);
      const bool fixed = bits & 16;
      uint32_t   reg   = 0;
      for (S t : {S::eF32, S::eU32, S::eI32, S::eU64, S::eI64}) {
        if (!fixed && ui::byteSize(t) == 8) {
          continue;
        }
        for (auto kind : {ui::ResourceKind::eImage2D, ui::ResourceKind::eImage2DArray, ui::ResourceKind::eImage1D,
                          ui::ResourceKind::eImage3D, ui::ResourceKind::eBufferTyped}) {
          const uint32_t n = kind == ui::ResourceKind::eImage3D ? 3 : kind <= ui::ResourceKind::eBufferTyped || kind == ui::ResourceKind::eImage1D ? 1 : 2;
          auto           uav   = b.add(Op::DclUav(t, b.ep, 0u, reg++, 1u, kind, uavFlags(bits)));
          auto           desc  = b.load(S::eUav, uav);
          auto           coord = n == 1 ? b.makeConstant(1u) : n == 2 ? b.makeConstant(1u, 2u) : b.makeConstant(1u, 2u, 3u);
          SsaDef         layer = kind == ui::ResourceKind::eImage2DArray ? b.makeConstant(1u) : SsaDef();
          SsaDef         value = b.makeUndef(V(t, 4));
          for (uint32_t precise = 0; precise < 2; precise++) {
            if (!(bits & 4)) {
              Op op = kind == ui::ResourceKind::eBufferTyped ? Op::BufferLoad(V(t, 4), desc, coord, 0u)
                                                             : Op::ImageLoad(V(t, 4), desc, SsaDef(), layer, coord, SsaDef(), SsaDef());
              b.add(precise ? op.setFlags(ui::OpFlag::ePrecise) : op);
            }
          }
          if (!(bits & 2)) {
            b.add(kind == ui::ResourceKind::eBufferTyped ? Op::BufferStore(desc, coord, value, 0u) : Op::ImageStore(desc, layer, coord, value));
          }
        }
      }
      b.run("storage images " + std::to_string(bits), 4);
    }
  }
  // Raw and structured buffers with every kind of address
  for (uint32_t bits = 0; bits < 8; bits++) {
    for (auto stage : {ShaderStage::ePixel, ShaderStage::eCompute}) {
      Manual b(stage);
      auto   index = [&, offset = 0u]() mutable {
        auto d = b.add(Op::DclPushData(S::eU32, b.ep, offset, stage));
        offset += 4;
        return b.add(Op::PushDataLoad(S::eU32, d, SsaDef()));
      };
      std::vector<SsaDef> dyn = {index(), index(), index()};
      // Vectors that no composite is known for
      SsaDef vec[5];
      for (uint32_t n = 2; n <= 4; n++) {
        auto d = b.add(Op::DclPushData(V(S::eU32, n), b.ep, 16u * (n - 1), stage));
        vec[n] = b.add(Op::PushDataLoad(V(S::eU32, n), d, SsaDef()));
      }
      auto address = [&](uint32_t n, uint32_t mode, bool isStruct, bool isVector) {
        if (n == 1) {
          return mode ? dyn[0] : b.makeConstant(3u);
        }
        if (mode == 0) {
          return n == 2 ? b.makeConstant(3u, 1u) : n == 3 ? b.makeConstant(3u, 1u, 0u) : b.makeConstant(3u, 1u, 1u, 1u);
        }
        if (mode == 1 && !isStruct && !isVector) {
          return vec[n];
        }
        Op c(ui::OpCode::eCompositeConstruct, T(V(S::eU32, n)));
        for (uint32_t i = 0; i < n; i++) {
          c.addOperand((isStruct && i == 1) || (isVector && i == n - 1) || (mode >> i & 1) ? b.makeConstant(i ? 1u : 5u) : dyn[i % 3]);
        }
        return b.add(c);
      };
      const T element = T().addStructMember(S::eF32).addStructMember(S::eF32, 4).addStructMember(S::eU32);
      const T types[] = {
        T(S::eF32).addArrayDimension(0),
        T(S::eF32).addArrayDimension(8).addArrayDimension(0),
        T(S::eF32).addArrayDimension(4).addArrayDimension(5).addArrayDimension(0),
        T(S::eF32, 4).addArrayDimension(4).addArrayDimension(5).addArrayDimension(0),
        T(element).addArrayDimension(0),
        T(element).addArrayDimension(3).addArrayDimension(0),
      };
      uint32_t reg = 0;
      for (const T& type : types) {
        const bool     isStruct = type.getSubType(0u).isStructType();
        const bool     nested   = &type == &types[5];
        const uint32_t dims     = nested ? 0 : isStruct ? 2 : type.getArrayDimensions() + type.getBaseType(0u).isVector();
        const auto     kind     = &type == types ? ui::ResourceKind::eBufferRaw : ui::ResourceKind::eBufferStructured;
        for (uint32_t count : {1u, 3u, 0u}) {
          auto uav = b.add(Op::DclUav(type, b.ep, 1u, reg++, count, kind, uavFlags(bits)));
          b.add(reg % 4 ? Op::DebugName(uav, "buffer") : Op::Semantic(uav, reg, "buffer"));
          b.add(Op::DebugMemberName(uav, 1u, "member"));
          Op d   = Op::DescriptorLoad(S::eUav, uav, count == 1 ? b.makeConstant(0u) : dyn[1]);
          auto desc = b.add(count == 0 ? d.setFlags(ui::OpFlag::eNonUniform) : d);
          b.add(Op::BufferQuerySize(desc));
          for (uint32_t mode = 0; mode < 16; mode++) {
            const uint32_t n = nested ? 4 : dims;
            SsaDef a;
            uint32_t width;
            if (nested) {
              Op c(ui::OpCode::eCompositeConstruct, T(V(S::eU32, 4)));
              c.addOperand(mode & 1 ? b.makeConstant(4u) : dyn[0]).addOperand(mode & 2 ? b.makeConstant(2u) : dyn[1])
                .addOperand(b.makeConstant(1u)).addOperand(b.makeConstant(mode >> 2 & 1u));
              a     = b.add(c);
              width = 1 + (mode >> 3) * 2;
            } else {
              a     = address(n, mode, isStruct, type.getBaseType(0u).isVector());
              width = isStruct ? 1 : 1 + G() % 4;
            }
            for (V t : {V(S::eF32, isStruct && !nested ? 4 : width)}) {
              const auto flags = mode & 1 ? ui::OpFlags(ui::OpFlag::ePrecise) : ui::OpFlags(ui::OpFlag::eInBounds);
              if (isStruct || !(bits & 4)) {
                b.add(Op::DebugName(b.add(Op::BufferLoad(t, desc, a, 4u << mode % 4).setFlags(flags)), "value"));
              }
              if (!(bits & 2)) {
                b.add(Op::BufferStore(desc, a, b.makeUndef(t), 4u << mode % 4).setFlags(flags));
              }
            }
          }
        }
      }
      b.run("buffers " + std::to_string(bits), sets);
    }
  }
  // Atomics
  for (auto stage : {ShaderStage::ePixel, ShaderStage::eCompute}) {
    for (uint32_t bits : {0u, 1u}) {
      Manual b(stage);
      auto   type    = T(S::eU32).addArrayDimension(0);
      auto   raw     = b.add(Op::DclUav(type, b.ep, 0u, 0u, 1u, ui::ResourceKind::eBufferRaw, uavFlags(bits)));
      auto   raws    = b.add(Op::DclUav(type, b.ep, 0u, 1u, 0u, ui::ResourceKind::eBufferRaw, uavFlags(bits)));
      auto   typed   = b.add(Op::DclUav(S::eU32, b.ep, 0u, 9u, 1u, ui::ResourceKind::eBufferTyped, uavFlags(bits | 16)));
      auto   image   = b.add(Op::DclUav(S::eU32, b.ep, 0u, 8u, 1u, ui::ResourceKind::eImage2DArray, uavFlags(bits | 16)));
      auto   counter = b.add(Op::DclUavCounter(b.ep, raw)), counters = b.add(Op::DclUavCounter(b.ep, raws));
      b.add(Op::DebugName(counter, "counter"));
      auto idx     = b.makeConstant(7u);
      auto pointer = b.add(Op::Pointer(type, b.makeConstant(uint64_t(0x1000)), uavFlags(bits)));
      auto dRaw    = b.load(S::eUav, raw), dTyped = b.load(S::eUav, typed), dImage = b.load(S::eUav, image);
      auto dRaws   = b.add(Op::DescriptorLoad(S::eUav, raws, idx).setFlags(ui::OpFlag::eNonUniform));
      auto dCount  = b.load(S::eUavCounter, counter);
      auto dCounts = b.add(Op::DescriptorLoad(S::eUavCounter, counters, idx).setFlags(ui::OpFlag::eNonUniform));
      SsaDef lds;
      if (stage == ShaderStage::eCompute) {
        lds = b.add(Op::DclLds(T(S::eU32).addArrayDimension(16), b.ep));
      }
      for (uint32_t k = 0; k <= uint32_t(ui::AtomicOp::eDec); k++) {
        const auto op    = ui::AtomicOp(k);
        const bool none  = op == ui::AtomicOp::eLoad || op == ui::AtomicOp::eInc || op == ui::AtomicOp::eDec;
        for (T result : {T(S::eU32), T()}) {
          if (op == ui::AtomicOp::eStore && !result.isVoidType()) {
            continue;
          }
          for (uint32_t composite = 0; composite < 2; composite++) {
            SsaDef args = none ? SsaDef() : op != ui::AtomicOp::eCompareExchange ? idx
                        : composite ? b.add(Op::CompositeConstruct(V(S::eU32, 2), idx, b.makeConstant(1u))) : b.makeConstant(5u, 6u);
            b.add(Op::BufferAtomic(op, result, dRaw, idx, args));
            b.add(Op::BufferAtomic(op, result, dRaws, idx, args));
            b.add(Op::BufferAtomic(op, result, dTyped, idx, args));
            b.add(Op::ImageAtomic(op, result, dImage, idx, b.makeConstant(1u, 2u), args));
            b.add(Op::MemoryAtomic(op, result, pointer, idx, args));
            if (lds) {
              b.add(Op::LdsAtomic(op, result, lds, idx, args));
            }
            if (none && !result.isVoidType()) {
              b.add(Op::CounterAtomic(op, result, dCount));
              b.add(Op::CounterAtomic(op, result, dCounts));
            }
          }
        }
      }
      b.run("atomics", sets);
    }
  }
  // Physical pointers
  {
    Manual  b(ShaderStage::eCompute);
    const T types[] = {T(S::eF32), T(V(S::eF32, 3)), T(S::eF32, 4).addArrayDimension(0),
                       T().addStructMember(S::eF32).addStructMember(S::eU32, 2),
                       T().addStructMember(S::eF32).addStructMember(S::eF32, 4).addArrayDimension(5)};
    for (uint32_t repeat = 0; repeat < 2; repeat++) {
      for (const T& type : types) {
        for (uint32_t bits = 0; bits < 8; bits++) {
          auto   p = b.add(Op::Pointer(type, b.makeConstant(uint64_t(bits) << 33), uavFlags(bits)));
          SsaDef a = type.isBasicType() ? SsaDef() : type.isStructType() ? b.makeConstant(1u)
                   : type.getSubType(0u).isStructType() ? b.makeConstant(2u, 1u) : b.makeConstant(3u);
          T      t = type.isBasicType() ? type : type.isStructType() ? T(V(S::eU32, 2)) : T(V(S::eF32, 4));
          b.add(Op::DebugName(p, "pointer"));
          b.add(Op::MemoryLoad(t, p, a, 4u << bits % 3));
          b.add(Op::MemoryStore(p, a, b.makeUndef(t), 16u));
        }
      }
    }
    b.run("pointers", sets);
  }
  // Floating point modes and hints
  for (uint32_t k = 0; k < 256; k++) {
    Manual b(ShaderStage::ePixel);
    auto   flags = [] {
      ui::OpFlags f = {};
      for (auto x : {ui::OpFlag::ePrecise, ui::OpFlag::eNoNan, ui::OpFlag::eNoInf, ui::OpFlag::eNoSz}) {
        if (G() % 3) {
          f |= x;
        }
      }
      return f;
    };
    for (S t : {S::eF16, S::eF32, S::eF64}) {
      b.add(Op::SetFpMode(b.ep, t, flags(), G() % 2 ? ui::RoundMode::eZero : ui::RoundMode::eNearestEven,
                          G() % 2 ? ui::DenormMode::eFlush : ui::DenormMode::ePreserve));
      std::vector<SsaDef> v = {b.add(Op::Undef(t)), b.add(Op::Cast(t, b.add(Op::Undef(t))).setFlags(flags()))};
      auto                arg = [&] { return v[G() % v.size()]; };
      for (uint32_t i = 0; i < 24; i++) {
        Op op;
        switch (G() % 12) {
          case 0 : op = Op::FAdd(t, arg(), arg()); break;
          case 1 : op = Op::FMul(t, arg(), arg()); break;
          case 2 : op = Op::FMad(t, arg(), arg(), arg()); break;
          case 3 : op = Op::FSgn(t, arg()); break;
          case 4 : op = Op::FRound(t, arg(), ui::RoundMode(1u << G() % 4)); break;
          case 5 : op = Op::FClamp(t, arg(), arg(), arg()); break;
          case 6 : op = Op::FRcp(t, arg()); break;
          case 7 : op = Op::FNeg(t, arg()); break;
          case 8 : op = Op::FEq(S::eBool, arg(), arg()); break;
          case 9 : op = Op::FLt(S::eBool, arg(), arg()); break;
          case 10: op = Op::FIsNan(S::eBool, arg()); break;
          default: op = Op::FSqrt(t, arg()); break;
        }
        auto d = b.add(op.setFlags(flags()));
        if (!op.getType().getBaseType(0u).isBoolType()) {
          v.push_back(d);
        }
      }
      for (auto mode : {ui::DerivativeMode::eDefault, ui::DerivativeMode::eCoarse, ui::DerivativeMode::eFine}) {
        if (t == S::eF32) {
          b.add(Op::DerivX(t, arg(), mode));
          b.add(Op::DerivY(t, arg(), mode));
        }
      }
    }
    b.run("float modes " + std::to_string(k), sets);
  }
  // Integer conversions between all types
  {
    Manual b(ShaderStage::eCompute);
    for (S s : scalars) {
      for (S d : scalars) {
        for (uint32_t n = 1; n <= 4; n++) {
          const V from(s, n), to(d, n);
          auto    x = b.makeUndef(from);
          if (s == d) {
            continue;
          }
          if (from.isIntType() && to.isIntType()) {
            b.add(Op::ConvertItoI(to, x));
          } else if (from.isFloatType() && to.isFloatType()) {
            b.add(Op::ConvertFtoF(to, x));
          } else {
            b.add(from.isFloatType() ? Op::ConvertFtoI(to, x) : Op::ConvertItoF(to, x));
          }
          if (ui::byteSize(s) == ui::byteSize(d)) {
            b.add(Op::Cast(to, x));
          }
        }
      }
    }
    b.run("conversions", sets);
  }
  // Barriers
  {
    Manual b(ShaderStage::eCompute);
    for (uint32_t k = 0; k < 100; k++) {
      ui::MemoryTypeFlags m = {};
      if (k / 25 & 1) {
        m |= ui::MemoryType::eLds;
      }
      if (k / 25 & 2) {
        m |= ui::MemoryType::eUav;
      }
      b.add(Op::Barrier(ui::Scope(k % 5), ui::Scope(k / 5 % 5), m));
    }
    b.add(Op::Drain(T(), b.makeConstant(1u)));
    b.add(Op::Drain(S::eU32, b.makeConstant(1u)));
    b.run("barriers", sets);
  }
  for (auto scope : {ui::RovScope::eSample, ui::RovScope::ePixel, ui::RovScope::eVrsBlock}) {
    Manual b(ShaderStage::ePixel);
    b.add(Op::RovScopedLockBegin(ui::MemoryType::eUav, scope));
    b.add(Op::RovScopedLockEnd(ui::MemoryType::eUav));
    b.run("locks", sets);
  }
  // Many constant buffers, for the limits
  for (uint32_t k = 0; k < 64; k++) {
    Manual b(ShaderStage::ePixel);
    for (uint32_t i = 0; i < 20; i++) {
      const uint32_t sizes[] = {1, 16, 17, 256, 4096, 4097, 65536};
      const uint32_t count   = G() % 4 ? 1 : G() % 4;
      auto cbv = b.add(Op::DclCbv(T(S::eF32, 4).addArrayDimension(sizes[G() % 7]), b.ep, G() % 3, i * 7 % 20, count));
      auto d   = b.add(Op::DescriptorLoad(S::eCbv, cbv, b.makeConstant(count == 1 ? 0u : 1u)));
      b.add(Op::BufferLoad(V(S::eF32, 4), d, b.makeConstant(0u), 16u));
      b.add(Op::BufferLoad(V(S::eF32, 2), d, b.makeConstant(0u, 1u), 16u));
    }
    // Buffers that are not arrays, with a plain type and with a struct
    const T record = T().addStructMember(S::eF32, 3).addStructMember(S::eU32).addStructMember(S::eF32, 4);
    auto    plain  = b.add(Op::DclCbv(V(S::eF32, 4), b.ep, 3u, k % 5, 1u));
    auto    cbv    = b.add(Op::DclCbv(record, b.ep, 3u, k % 7, 1u + k % 2));
    auto    uav    = b.add(Op::DclUav(record, b.ep, 0u, 0u, 1u, ui::ResourceKind::eBufferStructured, uavFlags(k & 1)));
    for (uint32_t i = 0; i < 3; i++) {
      b.add(Op::DebugMemberName(cbv, i, i == 1 ? "count" : "vector"));
      b.add(Op::DebugMemberName(uav, i, "field"));
    }
    b.add(Op::BufferLoad(V(S::eF32, 4), b.load(S::eCbv, plain), SsaDef(), 16u));
    auto d = b.load(S::eCbv, cbv);
    b.add(Op::BufferLoad(V(S::eF32, 3), d, b.makeConstant(0u), 16u));
    b.add(Op::BufferLoad(V(S::eF32, 2), d, b.makeConstant(2u, 1u), 4u));
    b.run("constant buffers " + std::to_string(k), 16);
  }
  // Push data in any order, with and without names
  for (uint32_t k = 0; k < 64; k++) {
    Manual b(ShaderStage::eVertex);
    for (uint32_t i = 0; i < 12; i++) {
      T type;
      if (G() % 2) {
        type.addStructMember(S::eF32, 1 + G() % 4).addStructMember(S::eU32).addStructMember(S::eU64);
      } else {
        type = T(V(S::eF32, 1 + G() % 4));
      }
      auto d = b.add(Op::DclPushData(type, b.ep, (G() % 32) * 8, G() % 2 ? ui::ShaderStageMask(ShaderStage::eVertex) : ui::ShaderStageMask(ShaderStage::eVertex) | ShaderStage::ePixel));
      if (G() % 2) {
        b.add(type.isStructType() ? Op::DebugMemberName(d, uint32_t(G() % 3), "member") : Op::DebugName(d, "variable"));
      }
      if (G() % 4 == 0) {
        b.add(Op::Semantic(d, 1u, "semantic"));
      }
      if (type.isStructType()) {
        b.add(Op::PushDataLoad(S::eU64, d, b.makeConstant(2u)));
        b.add(Op::PushDataLoad(S::eU32, d, b.makeConstant(1u)));
        if (type.getBaseType(0).isVector()) {
          b.add(Op::PushDataLoad(S::eF32, d, b.makeConstant(0u, 1u)));
        }
      } else {
        b.add(Op::PushDataLoad(type, d, SsaDef()));
      }
    }
    b.run("push data " + std::to_string(k), sets);
  }
}

/// usage: diff_spirv <corpus folder> <option sets> [folder for the modules of the port]
int main(int argc, char** argv) {
  // A failed assertion must not open a message box
  for (int type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
    _CrtSetReportMode(type, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
  }
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  std::signal(SIGABRT, crash);
  std::signal(SIGSEGV, crash);
  std::signal(SIGILL, crash);

  const uint32_t sets = std::atoi(argv[2]);
  output              = argc > 3 ? argv[3] : "";

  manual(sets);

  for (auto& t : u::test_api::enumerateTestsInCategory(nullptr, nullptr)) {
    compare("raw/" + t.category + "/" + t.name, t.builder, sets);
  }
  for (uint32_t k = 0; k < 3; k++) {
    for (auto& t : u::test_api::enumerateTestsInCategory(nullptr, nullptr)) {
      current = t.category + "/" + t.name;
      if (legalize(t.builder, k ? G() : 0)) {
        compare("legal" + std::to_string(k) + "/" + t.category + "/" + t.name, t.builder, sets);
      }
    }
  }
  uint64_t failed = 0, shaders = 0;
  for (auto& e : std::filesystem::directory_iterator(argv[1])) {
    if (e.path().extension() != ".bin") {
      continue;
    }
    const auto    name = e.path().filename().string();
    std::ifstream f(e.path(), std::ios::binary);
    Bytes         code((std::istreambuf_iterator<char>(f)), {});
    current = name;
    if (auto ir = frontEnd(name, code)) {
      shaders++;
      if (legalize(*ir, G())) {
        compare(name, *ir, sets);
      }
    } else {
      failed++;
    }
  }
  for (auto& [phase, count] : rejected) {
    std::cout << count << " shaders left out because upstream asserts in " << phase << "\n";
  }
  std::cout << shaders << " compiled shaders (" << failed << " rejected by upstream), " << skipped
            << " modules skipped that are not lowered\n"
            << opcodes.size() << " different SPIR-V opcodes\n"
            << "TOTAL " << checks << " modules, " << words << " words, " << mismatches << " mismatches\n";
  return mismatches != 0;
}
