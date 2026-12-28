/// @file driver_passes_b.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares the passes eval, conditions, cse and arithmetic with upstream. Built by
///        run_passes_b.sh only, and not linted.
/// @version 0.1
/// @date 2026-12-25

#include <core/config>
#include <crtdbg.h>
#include <cstdlib>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/ir_disasm.h>
#include <dxbc-spirv/ir/ir_legalize.h>
#include <dxbc-spirv/ir/ir_serialize.h>
#include <dxbc-spirv/ir/ir_utils.h>
#include <dxbc-spirv/ir/passes/conditions.hxx>
#include <dxbc-spirv/ir/passes/cse.hxx>
#include <dxbc-spirv/ir/passes/eval.hxx>
#include <dxbc-spirv/ir/passes/remove_unused.hxx>
#ifdef HAVE_ARITHMETIC
  #include <dxbc-spirv/ir/passes/arithmetic.hxx>
#endif
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/dxbc/dxbc_api.h>
#include <dxbc-spirv/sm3/sm3_converter.h>
#include <dxbc-spirv/tests/api/test_api.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <log/log.hxx>
#include <map>
#include <random>
#include <sstream>
namespace u  = ::dxbc_spv;
namespace ui = ::dxbc_spv::ir;
namespace pi = dakt::swvk::dxbc_spv::ir;
namespace dakt::swvk {
Logger Logger::instance(std::string_view{});
}
// The patched copy of upstream's arithmetic pass throws when random code sends it into a loop
int g_steps = 0;

struct Count {
    uint64_t checks = 0, bad = 0, changed = 0, idDiff = 0, modules = 0, last = 0;
};
static std::map<std::string, Count> R;
/// Number of the module that is being processed, counting every option set
static uint64_t                     Module = 0;
static std::mt19937_64              G;
static uint32_t                     rnd(uint32_t n) {
  return uint32_t(G() % n);
}

using Bytes = std::vector<uint8_t>;
static Bytes ser(const ui::Builder& b) {
  ui::Serializer s(b);
  Bytes          d(s.computeSerializedSize());
  if (!s.serialize(d.data(), d.size())) {
    abort();
  }
  return d;
}
static Bytes ser(const pi::Builder& b) {
  pi::Serializer s(b);
  Bytes          d(s.computeSerializedSize());
  if (!s.serialize(d)) {
    abort();
  }
  return d;
}
static void load(ui::Builder& b, const Bytes& d) {
  b = ui::Builder();
  if (!ui::Deserializer(d.data(), d.size()).deserialize(b)) {
    abort();
  }
}
static std::string dis(const Bytes& d) {
  ui::Builder b;
  load(b, d);
  ui::Disassembler::Options o;
  o.useEnumNames = o.resolveConstants = true;
  return ui::Disassembler(b, o).disassemble();
}
static void explain(const std::string& pass,
                    const std::string& ctx,
                    const Bytes&       in,
                    const Bytes&       x,
                    const Bytes&       y) {
  std::cerr << "MISMATCH " << pass << " in " << ctx << "\n";
  std::istringstream p(dis(x)), q(dis(y));
  std::string        l, m;
  for (int n = 0; n < 6;) {
    bool a = bool(std::getline(p, l)), b = bool(std::getline(q, m));
    if (!a && !b) {
      break;
    }
    if (!a) {
      l = "<end>";
    }
    if (!b) {
      m = "<end>";
    }
    if (l != m) {
      std::cerr << "  U " << l << "\n  P " << m << "\n";
      n++;
    }
  }
  if (getenv("DUMP")) {
    std::cerr << "IN\n" << dis(in) << "UPSTREAM\n" << dis(x) << "PORT\n" << dis(y);
  }
}

/// Runs a pass on both sides, compares, and leaves upstream's result in the builder
template <class F, class H>
static bool step(const std::string& pass, const std::string& ctx, ui::Builder& ub, F uf, H pf) {
  Bytes in = ser(ub);
  load(ub, in);
  pi::Builder pb;
  if (!pi::Deserializer(in).deserialize(pb)) {
    abort();
  }
  g_steps   = 0;
  bool  a   = uf(ub);
  bool  b   = pf(pb);
  Bytes x   = ser(ub), y = ser(pb);
  auto& r   = R[pass];
  r.checks++;
  r.modules += std::exchange(r.last, Module) != Module;
  r.changed += x != in;
  if (a != b || x != y) {
    if (r.bad++ < 3) {
      explain(pass, ctx + (a != b ? " (progress differs)" : ""), in, x, y);
    }
  } else {
    auto i = pb.begin();
    for (auto& o : ub) {
      if (o.getDef().getId() != i->getDef().getId()) {
        r.idDiff++;
        break;
      }
      ++i;
    }
  }
  return a;
}

struct Options {
    ui::CompileOptions u;
    const char*        name;
};
static std::vector<Options> optionSets() {
  std::vector<Options> r(3);
  r[0].name = "default";
  r[1].name = "dxvk";
  auto& o   = r[1].u;
  o.arithmeticOptions.lowerSinCos             = true;
  o.arithmeticOptions.lowerUdiv               = true;
  o.arithmeticOptions.hasNvUnsignedItoFBug    = true;
  o.cseOptions.relocateDescriptorLoad         = true;
  o.cseOptions.resolveOverlappingLoads        = true;
  o.bufferIndexing.allowDynamicIndexing       = true;
  o.descriptorIndexing.optimizeDescriptorIndexing = true;
  o.min16Options.enableFloat16 = o.min16Options.enableInt16 = false;
  r[2].name = "nolower";
  auto& q   = r[2].u;
  q.arithmeticOptions.lowerDot = q.arithmeticOptions.lowerMsad =
    q.arithmeticOptions.lowerMulLegacy = q.arithmeticOptions.lowerF32toF16 =
      q.arithmeticOptions.lowerConvertFtoI = false;
  q.cseOptions.resolveOverlappingLoads = true;
  q.scalarizeOptions.subDwordVectors   = false;
  return r;
}

static bool runEval(const std::string& c, ui::Builder& b, bool positive) {
  return step(
    "eval",
    c,
    b,
    [&](auto& x) { return ui::EvalCompileTimePass::runPass(x, positive); },
    [&](auto& x) { return pi::EvalCompileTimePass::runPass(x, positive); });
}
static bool runConditions(const std::string& c, ui::Builder& b) {
  return step(
    "conditions",
    c,
    b,
    [&](auto& x) { return ui::ConditionPass::runPass(x); },
    [&](auto& x) { return pi::ConditionPass::runPass(x); });
}
static bool runCse(const std::string& c, ui::Builder& b, const ui::CsePass::Options& o) {
  return step(
    "cse",
    c,
    b,
    [&](auto& x) { return ui::CsePass::runPass(x, o); },
    [&](auto& x) {
      return pi::CsePass::runPass(x,
                                  {.relocateDescriptorLoad  = o.relocateDescriptorLoad,
                                   .resolveOverlappingLoads = o.resolveOverlappingLoads});
    });
}
enum class Arith { eInvariance, eEarly, eRun, eLate };
#ifdef HAVE_ARITHMETIC
static pi::ArithmeticPass::Options portOptions(const ui::ArithmeticPass::Options& o) {
  pi::ArithmeticPass::Options q;
  q.lowerGsVertexCountIn = o.lowerGsVertexCountIn;
  q.lowerDot             = o.lowerDot;
  q.lowerSinCos          = o.lowerSinCos;
  q.lowerMsad            = o.lowerMsad;
  q.lowerMulLegacy       = o.lowerMulLegacy;
  q.lowerUdiv            = o.lowerUdiv;
  q.lowerF32toF16        = o.lowerF32toF16;
  q.lowerConvertFtoI     = o.lowerConvertFtoI;
  q.hasNvUnsignedItoFBug = o.hasNvUnsignedItoFBug;
  return q;
}
#endif
static bool runArithmetic(Arith                             w,
                          const std::string&                c,
                          ui::Builder&                      b,
                          const ui::ArithmeticPass::Options& o) {
  auto uf = [&](ui::Builder& x) {
    switch (w) {
      case Arith::eInvariance: ui::ArithmeticPass::runPropagateInvariancePass(x); return false;
      case Arith::eEarly     : ui::ArithmeticPass::runEarlyLoweringPasses(x, o); return false;
      case Arith::eRun       : return ui::ArithmeticPass::runPass(x, o);
      case Arith::eLate      : ui::ArithmeticPass::runLateLoweringPasses(x, o); return false;
    }
    return false;
  };
#ifdef HAVE_ARITHMETIC
  const auto  q   = portOptions(o);
  const char* n[]        = {"arithmetic invariance", "arithmetic early", "arithmetic run", "arithmetic late"};
  return step(n[int(w)], c, b, uf, [&](pi::Builder& x) {
    switch (w) {
      case Arith::eInvariance: pi::ArithmeticPass::runPropagateInvariancePass(x); return false;
      case Arith::eEarly     : pi::ArithmeticPass::runEarlyLoweringPasses(x, q); return false;
      case Arith::eRun       : return pi::ArithmeticPass::runPass(x, q);
      case Arith::eLate      : pi::ArithmeticPass::runLateLoweringPasses(x, q); return false;
    }
    return false;
  });
#else
  load(b, ser(b));
  g_steps = 0;
  return uf(b);
#endif
}

/// Some test shaders have branches that the clean-up pass does not accept
static bool cleanup(ui::Builder& b) {
  auto [first, last] = b.getCode();
  for (auto i = first; i != last; i++) {
    if (i->getOpCode() == ui::OpCode::eBranchConditional || i->getOpCode() == ui::OpCode::eSwitch) {
      auto& l = b.getOp(ui::findContainingBlock(b, i->getDef()));
      if (ui::Construct(l.getOperand(l.getFirstLiteralOperandIndex()))
            != ui::Construct::eStructuredSelection
          || (i->getOpCode() == ui::OpCode::eBranchConditional
              && (l.getOperand(0) == i->getOperand(1) || i->getOperand(1) == i->getOperand(2)))) {
        return false;
      }
    }
  }
  return ui::CleanupControlFlowPass::runPass(b);
}

/// The steps of legalizeIr, with a comparison at every pass of this group
static void legalize(const std::string& c, ui::Builder& b, const ui::CompileOptions& o) {
  if (getenv("TRACE")) {
    std::cerr << c << "\n";
  }
  Module++;
  runEval(c, b, true);
  bool structured = false;
  for (auto& i : b) {
    structured |= i.getOpCode() == ui::OpCode::eLabel;
  }
  if (!structured) {
    ui::ConvertControlFlowPass::runPass(b);
  }
  cleanup(b);
  ui::FunctionCleanupPass::runResolveSharedTempPass(b);
  ui::SsaConstructionPass::runPass(b);
  ui::LowerMin16Pass::runPass(b, o.min16Options);
  ui::ScalarizePass::runPass(b, o.scalarizeOptions);
  auto casts = [&] {
    for (bool p = true; p;) {
      p = ui::LowerConsumePass::runResolveCastChainsPass(b);
      p |= ui::ScalarizePass::runResolveRedundantCompositesPass(b);
    }
  };
  casts();
  if (ui::CleanupScratchPass::runPass(b, o.scratchOptions)) {
    casts();
  }
  ui::PropagateTypesPass::runPass(b);
  ui::PropagateResourceTypesPass::runPass(b, o.resourceOptions);
  ui::ConvertBufferKindPass::runPass(b, o.bufferOptions);
  ui::RemoveUnusedPass::runPass(b);
  ui::LowerConsumePass::runLowerConsumePass(b);
  runArithmetic(Arith::eInvariance, c, b, o.arithmeticOptions);
  runArithmetic(Arith::eEarly, c, b, o.arithmeticOptions);
  bool derivative = false;
  for (int n = 0; n < 100; n++) {
    bool p = runEval(c, b, true);
    p |= runArithmetic(Arith::eRun, c, b, o.arithmeticOptions);
    p |= runConditions(c, b);
    p |= runCse(c, b, o.cseOptions);
    p |= cleanup(b);
    p |= ui::SsaConstructionPass::runResolveTrivialPhiPass(b);
    if (!p && !std::exchange(derivative, true)) {
      ui::SsaConstructionPass::runInsertExitPhiPass(b);
      p |= runEval(c, b, false);
      p |= ui::DescriptorIndexingPass::runPass(b, o.descriptorIndexing);
      p |= ui::BufferIndexingPass::runPass(b, o.bufferIndexing);
      while (ui::DerivativePass::runPass(b, o.derivativeOptions)) {
        p = true;
        if (!runCse(c, b, o.cseOptions)) {
          break;
        }
      }
      ui::SsaConstructionPass::runResolveTrivialPhiPass(b);
    }
    if (!p) {
      break;
    }
    ui::RemoveUnusedPass::runPass(b);
  }
  runArithmetic(Arith::eLate, c, b, o.arithmeticOptions);
  // To see whether a fix in upstream's copy changes the result, compare this list with UNPATCHED=1
  if (getenv("FINAL")) {
    ui::RemoveUnusedPass::runPass(b);
    const Bytes d = ser(b);
    std::cerr << "FINAL " << c << " " << std::distance(b.getCode().first, b.getCode().second) << " "
              << std::hash<std::string_view>()({reinterpret_cast<const char*>(d.data()), d.size()}) << "\n";
  }
}

static std::map<std::string, uint64_t> Skipped;
static uint64_t totalBad() {
  uint64_t n = 0;
  for (auto& [k, v] : R) {
    n += v.bad;
  }
  return n;
}
static void tryLegalize(const std::string& c, ui::Builder& b, const ui::CompileOptions& o) {
  const uint64_t before = totalBad();
  try {
    legalize(c, b, o);
    if (totalBad() != before) {
      R["shaders (not random modules) with a mismatch"].checks++;
      std::cerr << "SHADER " << c << "\n";
    }
  } catch (const UpstreamAssert& e) {
    R["shaders where upstream asserts"].checks++;
    Skipped[e.what]++;
  } catch (int) {
    R["shaders where upstream loops"].checks++;
  }
}

/// Compiled shaders, translated by upstream's front ends
static void corpus(const char* folder) {
  for (auto& entry : std::filesystem::directory_iterator(folder)) {
    if (entry.path().extension() != ".bin") {
      continue;
    }
    const auto    name = entry.path().filename().string();
    std::ifstream f(entry.path(), std::ios::binary);
    Bytes         code((std::istreambuf_iterator<char>(f)), {});
    ui::Builder   b;
    try {
      if (code.size() > 4 && !std::memcmp(code.data(), "DXBC", 4)) {
        u::dxbc::Converter::Options o;
        o.lowerIcb = code.size() & 8;
        o.name     = "shader";
        auto r     = u::dxbc::compileShaderToIr(code.data(), code.size(), o);
        if (!r) {
          R["compiled shaders rejected by the front end"].checks++;
          continue;
        }
        b = std::move(*r);
      } else {
        u::sm3::Converter::Options o;
        o.fastFloatEmulation      = code.size() & 8;
        o.forceDynamicTextureType = (code.size() & 16) && name.starts_with("ps");
        o.isSWVP                  = (code.size() & 32) && name.starts_with("vs");
        o.name                    = "shader";
        u::sm3::Converter converter(u::util::ByteReader(code.data(), code.size()), o);
        if (!converter.convertShader(b)) {
          R["compiled shaders rejected by the front end"].checks++;
          continue;
        }
      }
    } catch (const UpstreamAssert& e) {
      R["compiled shaders rejected by the front end"].checks++;
      Skipped[e.what]++;
      continue;
    }
    const Bytes ir = ser(b);
    R["compiled shaders, distinct"].checks++;
    for (auto& o : optionSets()) {
      R["compiled shaders"].checks++;
      load(b, ir);
      tryLegalize(name + " " + o.name, b, o.u);
    }
  }
}

static const uint64_t kEdges[] = {0,
                                  1,
                                  2,
                                  3,
                                  4,
                                  8,
                                  16,
                                  31,
                                  32,
                                  0x7f,
                                  0x80,
                                  0xff,
                                  0x7fff,
                                  0x8000,
                                  0xffff,
                                  0x10000,
                                  0x7fffffff,
                                  0x80000000,
                                  0xfffffffe,
                                  0xffffffff,
                                  0x7fffffffffffffff,
                                  0x8000000000000000,
                                  ~0ull,
                                  0x123456789abcdef0};
static const double kFloats[]  = {0.0,
                                  -0.0,
                                  1.0,
                                  -1.0,
                                  2.0,
                                  0.5,
                                  -3.25,
                                  1e30,
                                  -1e30,
                                  65504.0,
                                  65536.0,
                                  1e-7,
                                  1e-40,
                                  -1e-40,
                                  5e-324,
                                  std::numeric_limits<double>::infinity(),
                                  -std::numeric_limits<double>::infinity(),
                                  std::numeric_limits<double>::quiet_NaN(),
                                  -std::numeric_limits<double>::quiet_NaN()};
using ST = ui::ScalarType;
template <class T> static ui::Operand literal(ST t, T v) {
  return ui::Operand(uint64_t(pi::makeLiteral(pi::ScalarType(t), v).as<uint64t>()));
}
static std::vector<ui::Operand> edges(ST t) {
  std::vector<ui::Operand> r;
  if (t == ST::eBool) {
    return {ui::Operand(false), ui::Operand(true)};
  }
  if (ui::BasicType(t).isFloatType()) {
    for (double d : kFloats) {
      r.push_back(literal(t, d));
    }
    // Signaling NaN and the smallest denormal
    uint64_t snan[] = {0x7c01, 0x7f800001, 0x7ff0000000000001};
    int      i      = t == ST::eF16 ? 0 : t == ST::eF32 ? 1 : 2;
    r.push_back(ui::Operand(snan[i]));
    r.push_back(ui::Operand(uint64_t(1)));
    return r;
  }
  for (auto e : kEdges) {
    auto o = literal(t, e);
    if (std::find(r.begin(), r.end(), o) == r.end()) {
      r.push_back(o);
    }
  }
  return r;
}

struct OpInfo {
    ui::OpCode code;
    int        args;
    char       in, out; // b bool, f float, i int, s same as input, u u32
};
static const OpInfo kOps[] = {
#define X(n, a, i, o) {ui::OpCode::e##n, a, i, o},
  X(FEq, 2, 'f', 'b') X(FNe, 2, 'f', 'b') X(FLt, 2, 'f', 'b') X(FLe, 2, 'f', 'b')
    X(FGt, 2, 'f', 'b') X(FGe, 2, 'f', 'b') X(FIsNan, 1, 'f', 'b') X(IEq, 2, 'i', 'b')
      X(INe, 2, 'i', 'b') X(SLt, 2, 'i', 'b') X(SLe, 2, 'i', 'b') X(SGt, 2, 'i', 'b')
        X(SGe, 2, 'i', 'b') X(ULt, 2, 'i', 'b') X(ULe, 2, 'i', 'b') X(UGt, 2, 'i', 'b')
          X(UGe, 2, 'i', 'b') X(BAnd, 2, 'b', 'b') X(BOr, 2, 'b', 'b') X(BEq, 2, 'b', 'b')
            X(BNe, 2, 'b', 'b') X(BNot, 1, 'b', 'b') X(FAbs, 1, 'f', 's') X(FNeg, 1, 'f', 's')
              X(IAnd, 2, 'i', 's') X(IOr, 2, 'i', 's') X(IXor, 2, 'i', 's') X(INot, 1, 'i', 's')
                X(IBitInsert, 4, 'i', 's') X(UBitExtract, 3, 'i', 's') X(SBitExtract, 3, 'i', 's')
                  X(IShl, 2, 'i', 's') X(SShr, 2, 'i', 's') X(UShr, 2, 'i', 's')
                    X(IAdd, 2, 'i', 's') X(ISub, 2, 'i', 's') X(IAbs, 1, 'i', 's')
                      X(INeg, 1, 'i', 's') X(IMul, 2, 'i', 's') X(UDiv, 2, 'i', 's')
                        X(UMod, 2, 'i', 's') X(SMin, 2, 'i', 's') X(SMax, 2, 'i', 's')
                          X(UMin, 2, 'i', 's') X(UMax, 2, 'i', 's') X(SClamp, 3, 'i', 's')
                            X(UClamp, 3, 'i', 's')
  // Not foldable
  X(FAdd, 2, 'f', 's') X(FSub, 2, 'f', 's') X(FMul, 2, 'f', 's') X(FMulLegacy, 2, 'f', 's')
    X(FMad, 3, 'f', 's') X(FMadLegacy, 3, 'f', 's') X(FDiv, 2, 'f', 's') X(FRcp, 1, 'f', 's')
      X(FSqrt, 1, 'f', 's') X(FRsq, 1, 'f', 's') X(FFract, 1, 'f', 's') X(FMin, 2, 'f', 's')
        X(FMax, 2, 'f', 's') X(FClamp, 3, 'f', 's') X(FPowLegacy, 2, 'f', 's')
          X(FLog2Legacy, 1, 'f', 's') X(IBitCount, 1, 'i', 's') X(IBitReverse, 1, 'i', 's')
            X(IFindLsb, 1, 'i', 's') X(SFindMsb, 1, 'i', 's') X(UFindMsb, 1, 'i', 's')
              X(FSin, 1, 'f', 's') X(FCos, 1, 'f', 's')
#undef X
};
constexpr int kFoldable = 47;
static const ST kInts[]     = {ST::eU32, ST::eI32, ST::eU8, ST::eI8, ST::eU16, ST::eI16, ST::eU64, ST::eI64};
static const ST kFloatT[]   = {ST::eF32, ST::eF16, ST::eF64};

/// Every foldable op with every combination of edge values, a few thousand per module, also as
/// vectors, and with a constant in only one operand
static void sweep() {
  ui::ArithmeticPass::Options o;
  for (int k = 0; k < kFoldable; k++) {
    auto&           e = kOps[k];
    std::vector<ST> types;
    if (e.in == 'b') {
      types = {ST::eBool};
    } else if (e.in == 'f') {
      types.assign(std::begin(kFloatT), std::end(kFloatT));
    } else {
      types.assign(std::begin(kInts), std::end(kInts));
    }
    for (auto t : types) {
      auto        v = edges(t);
      ui::Builder b;
      int         n     = 0;
      auto        begin = [&] {
        b = ui::Builder();
        b.add(ui::Op::Function(ui::Type()));
        b.add(ui::Op::Label());
      };
      auto flush = [&] {
        b.add(ui::Op::Return());
        b.add(ui::Op::FunctionEnd());
        Module++;
        runArithmetic(Arith::eRun, "sweep " + std::to_string(int(e.code)) + " type " + std::to_string(int(t)), b, o);
        begin();
        n = 0;
      };
      begin();
      size_t total = 1;
      for (int i = 0; i < e.args; i++) {
        total *= v.size();
      }
      size_t inc = total > 40000 ? total / 20011 | 1 : 1;
      for (size_t c = 0; c < total; c += inc) {
        uint32_t size = 1 + (c % 5 == 0 ? rnd(4) : 0);
        ui::Op   op(e.code, ui::Type(e.out == 'b' ? ST::eBool : t, size));
        std::vector<ui::Op> args(e.args, ui::Op(ui::OpCode::eConstant, ui::Type(t, size)));
        bool                 ok = true;
        for (uint32_t s = 0; s < size; s++) {
          size_t                   x = s ? G() % total : c;
          std::vector<ui::Operand> l;
          for (int i = 0; i < e.args; i++, x /= v.size()) {
            l.push_back(v[x % v.size()]);
            args[i].addOperand(l.back());
          }
          // Clamp with swapped bounds is undefined in upstream
          if (e.code == ui::OpCode::eSClamp) {
            int shift = 64 - 8 * int(ui::byteSize(t));
            ok &= int64_t(uint64_t(l[1]) << shift) <= int64_t(uint64_t(l[2]) << shift);
          }
          if (e.code == ui::OpCode::eUClamp) {
            ok &= uint64_t(l[1]) <= uint64_t(l[2]);
          }
        }
        if (!ok) {
          continue;
        }
        for (auto& a : args) {
          op.addOperand(b.add(a));
        }
        b.add(ui::Op::Drain(op.getType(), b.add(op)));
        R["folded operations"].checks++;
        if (++n == 400) {
          flush();
        }
      }
      flush();
    }
  }
}

/// Every op with a value and edge constants, once more applied to its own result. Also as vectors.
static void identities() {
  ui::ArithmeticPass::Options o;
  for (auto& e : kOps) {
    if (e.code == ui::OpCode::eFSin || e.code == ui::OpCode::eFCos) {
      continue;
    }
    std::vector<ST> types;
    if (e.in == 'b') {
      types = {ST::eBool};
    } else if (e.in == 'f') {
      types.assign(std::begin(kFloatT), std::end(kFloatT));
    } else {
      types.assign(std::begin(kInts), std::end(kInts));
    }
    for (auto t : types) {
      auto v = edges(t);
      for (uint32_t size = 1; size <= 3; size++) {
        for (size_t n = 0; n < v.size() * 8; n += 8) {
          ui::Builder b;
          ui::Type    type(t, size);
          auto        fn    = b.add(ui::Op::Function(ui::Type()));
          auto        entry = b.add(ui::Op::EntryPoint(fn, ui::ShaderStage::ePixel));
          b.add(ui::Op::Label());
          std::vector<ui::SsaDef> in;
          for (uint32_t i = 0; i < 2; i++) {
            auto d = b.add(ui::Op::DclInput(type, entry, i, 0, ui::InterpolationMode::eFlat));
            in.push_back(b.add(ui::Op::InputLoad(type, d, ui::SsaDef())));
          }
          for (size_t k = n; k < n + 8; k++) {
            auto constant = [&](bool first) {
              ui::Op c(ui::OpCode::eConstant, type);
              for (uint32_t s = 0; s < size; s++) {
                c.addOperand(first && (s == 0 || rnd(2)) ? v[n / 8] : v[rnd(uint32_t(v.size()))]);
              }
              return b.add(c);
            };
            auto flags = k % 4 > 1 ? ui::OpFlags(ui::OpFlag::eNoSz) : ui::OpFlags();
            auto apply = [&](ui::SsaDef x) {
              ui::Op op(e.code, ui::Type(e.out == 'b' ? ST::eBool : t, size));
              for (int i = 0; i < e.args; i++) {
                op.addOperand(i == int(k & 1) % e.args ? x : i < 2 ? constant(true) : rnd(3) ? constant(false) : in[1]);
              }
              return b.add(op.setFlags(flags));
            };
            auto x = apply(in[0]);
            b.add(ui::Op::Drain(b.getOp(x).getType(), x));
            if (e.out == 's') {
              x = apply(x);
              b.add(ui::Op::Drain(b.getOp(x).getType(), x));
              auto neg = e.in == 'f' ? ui::OpCode::eFNeg : ui::OpCode::eINeg;
              x        = apply(b.add(ui::Op(neg, type).setFlags(flags).addOperand(x)));
              b.add(ui::Op::Drain(b.getOp(x).getType(), x));
            }
          }
          b.add(ui::Op::Return());
          b.add(ui::Op::FunctionEnd());
          auto c = "identity " + std::to_string(int(e.code)) + " type " + std::to_string(int(t)) + "x" + std::to_string(size);
          Module++;
          try {
            for (int i = 0; i < 4 && runArithmetic(Arith::eRun, c, b, o); i++) {
            }
            runArithmetic(Arith::eLate, c, b, o);
            R["identity modules"].checks++;
          } catch (const UpstreamAssert& a) {
            R["identity modules skipped (upstream asserts)"].checks++;
            Skipped[a.what]++;
          } catch (int) {
            R["identity modules skipped (upstream loops)"].checks++;
          }
        }
      }
    }
  }
}

/// Instructions in the shape that rare transforms look for, which neither shaders nor random code have
static void patterns() {
  using O     = ui::Op;
  using C     = ui::OpCode;
  auto sets   = optionSets();
  for (uint32_t n = 0; n < 6000; n++) {
    G.seed(900000 + n);
    ui::Builder b;
    auto        fn    = b.add(O::Function(ui::Type()));
    auto        entry = b.add(O::EntryPoint(fn, ui::ShaderStage::eGeometry));
    b.add(O::SetGsInputPrimitive(entry, ui::PrimitiveType(uint32_t(ui::PrimitiveType::ePoints) + rnd(5))));
    auto count = b.add(O::DclInputBuiltIn(ST::eU32, entry, ui::BuiltIn::eGsVertexCountIn));
    b.add(O::Label());
    uint32_t inputs = 0;
    auto     in     = [&](ui::Type t) {
      return b.add(O::InputLoad(t, b.add(O::DclInput(t, entry, inputs++, 0, ui::InterpolationMode::eFlat)), ui::SsaDef()));
    };
    auto k = [&](ST t, auto v) { return b.add(O(C::eConstant, t).addOperand(literal(t, v))); };
    auto flags = [&] { return rnd(4) ? ui::OpFlags(ui::OpFlag::eNoSz) : rnd(2) ? ui::OpFlags(ui::OpFlag::ePrecise) : ui::OpFlags(); };
    ST   f = kFloatT[rnd(3)];
    auto edge = [&](ST t) { auto v = edges(t); return b.add(O(C::eConstant, t).addOperand(v[rnd(uint32_t(v.size()))])); };
    ui::SsaDef r;
    switch (n % 9) {
      case 0: {
        ui::SsaDef a = edge(f), c = edge(f);
        auto       x = b.add(O::Select(f, in(ST::eBool), a, c));
        auto       y = rnd(2) ? b.add(O::Select(f, in(ST::eBool), a, c)) : b.add(O::Select(f, in(ST::eBool), c, a));
        r            = b.add(O(rnd(2) ? C::eFMin : C::eFMax, f).addOperands(x, y).setFlags(flags()));
      } break;
      case 1: {
        auto v    = in(ST::eU32);
        auto side = [&](uint32_t i) {
          auto cond = b.add(O::IEq(ST::eBool, v, k(ST::eU32, i)));
          auto val  = in(f), zero = k(f, rnd(2) ? 0.0 : -0.0);
          auto w    = rnd(3) ? zero : in(f);
          return b.add(rnd(4) ? O::Select(f, cond, val, w) : O::Select(f, cond, w, val));
        };
        auto x = side(1), y = side(rnd(4) ? 2 : 1);
        r      = b.add(O::FAdd(f, x, y).setFlags(flags()));
      } break;
      case 2: {
        auto v = in(ST::eU32);
        switch (rnd(3)) {
          case 0: v = b.add(O::IAnd(ST::eU32, v, k(ST::eU32, rnd(4) ? 0xffff : 0xff))); break;
          case 1: v = b.add(O::UShr(ST::eU32, v, k(ST::eU32, rnd(4) ? 16 : 8))); break;
          case 2: v = b.add(O::UBitExtract(ST::eU32, v, k(ST::eU32, rnd(3) * 8), k(ST::eU32, rnd(4) ? 16 : 8))); break;
        }
        r = b.add(O::ConvertPackedF16toF32(ui::Type(rnd(4) ? ST::eF32 : ST::eF16, 2), v).setFlags(flags()));
      } break;
      case 3: {
        auto v = b.add(O::ConvertPackedF16toF32(ui::Type(ST::eF32, 2), in(ST::eU32)));
        auto e = b.add(O::CompositeExtract(ST::eF32, v, k(ST::eU32, rnd(2))));
        r      = b.add(O::ConvertFtoF(rnd(4) ? ST::eF16 : ST::eF64, e).setFlags(flags()));
      } break;
      case 4:
        r = b.add(O::ConvertF32toPackedF16(rnd(2) ? ST::eU16 : ST::eU32, in(ui::Type(rnd(2) ? ST::eF16 : ST::eF32, 2))).setFlags(flags()));
        break;
      case 5:
        r = b.add(O::ConvertPackedF16toF32(ui::Type(rnd(2) ? ST::eF16 : ST::eF32, 2), in(rnd(2) ? ST::eU16 : ST::eU32)).setFlags(flags()));
        break;
      case 6: {
        ST       w = rnd(2) ? ST::eF32 : ST::eF16, v = rnd(2) ? w : ST::eF16;
        ui::Type t(v, 2 + rnd(3));
        C        ops[] = {C::eFDot, C::eFDotLegacy, C::eFDotAdd, C::eFDotAddLegacy};
        uint32_t i     = rnd(4);
        auto     x     = in(t);
        O        op(ops[i], w);
        op.addOperands(x, rnd(4) ? in(t) : x);
        if (i > 1) {
          op.addOperand(rnd(3) ? in(w) : k(w, 0.0));
        }
        r = b.add(op.setFlags(flags()));
      } break;
      case 7: {
        r = b.add(O::InputLoad(ST::eU32, count, ui::SsaDef()));
        if (rnd(2)) {
          C ops[] = {C::eIEq, C::eINe, C::eULt, C::eULe, C::eUGt, C::eUGe};
          r       = b.add(O(ops[rnd(6)], ST::eBool).addOperands(r, k(ST::eU32, rnd(3) / 2)));
        }
      } break;
      case 8: {
        auto x = in(f), y = in(f);
        if (rnd(2)) {
          x = b.add(O::FNeg(f, x));
        }
        if (rnd(2)) {
          y = b.add(O::FNeg(f, y));
        }
        auto m = b.add(O(rnd(2) ? C::eFMul : C::eFMulLegacy, f).addOperands(x, y));
        auto z = rnd(2) ? in(f) : edge(f);
        r      = b.add(rnd(3) ? O::FSub(f, z, m) : O::FSub(f, m, z));
      } break;
    }
    b.add(O::Drain(b.getOp(r).getType(), r));
    b.add(O::Return());
    b.add(O::FunctionEnd());
    auto o                 = sets[rnd(3)].u.arithmeticOptions;
    o.lowerGsVertexCountIn = rnd(2);
    if (rnd(2)) {
      o.lowerDot       = rnd(4);
      o.lowerMulLegacy = rnd(2);
      o.lowerF32toF16  = rnd(2);
    }
    auto c                 = "pattern " + std::to_string(n % 9) + " seed " + std::to_string(n);
    Module++;
    try {
      runArithmetic(Arith::eEarly, c, b, o);
      for (int i = 0; i < 4 && runArithmetic(Arith::eRun, c, b, o); i++) {
      }
      runArithmetic(Arith::eLate, c, b, o);
      R["pattern modules"].checks++;
    } catch (const UpstreamAssert& a) {
      R["pattern modules skipped (upstream asserts)"].checks++;
      Skipped[a.what]++;
    } catch (int) {
      R["pattern modules skipped (upstream loops)"].checks++;
    }
  }
}

/// Random structured code whose instructions prefer to combine recent results
struct Generator {
    ui::Builder                            b;
    std::map<uint32_t, std::vector<ui::SsaDef>> pool;
    ui::SsaDef                             entry, block;
    std::map<uint32_t, ui::SsaDef>         inputs;
    ui::SsaDef                             raw, structured, uav;
    int                                    budget = 0;
    bool                                   wide = false;

    static uint32_t key(ui::Type t) { return uint32_t(t.getBaseType(0).getBaseType()) * 4 + t.getBaseType(0).getVectorSize() - 1; }
    ui::SsaDef      constant(ui::Type t) {
      ui::Op o(ui::OpCode::eConstant, t);
      auto   s     = t.getBaseType(0).getBaseType();
      auto   v     = edges(s);
      bool   few = rnd(3) != 0, splat = rnd(2);
      auto   first = ui::Operand();
      for (uint32_t i = 0; i < t.getBaseType(0).getVectorSize(); i++) {
        ui::Operand x = v[rnd(uint32_t(v.size()))];
        if (few && s != ST::eBool) {
          static const int64_t q[] = {0, 0, 0, 1, 1, -1, 2, 16, 65536, 65535, 32, 5, 6, 7, 8};
          int64_t              w   = q[rnd(15)];
          x = literal(s, w);
        }
        if (i && splat) {
          x = first;
        }
        first = x;
        o.addOperand(x);
      }
      return b.add(o);
    }
    ui::SsaDef opaque(ui::Type t) {
      uint32_t k  = key(t) * 4 + rnd(3);
      auto&    in = inputs[k];
      if (!in) {
        in = b.add(ui::Op::DclInput(t, entry, k, 0, ui::InterpolationMode::eFlat));
      }
      return put(b.add(ui::Op::InputLoad(t, in, ui::SsaDef())));
    }
    ui::SsaDef put(ui::SsaDef d) {
      auto& o = b.getOp(d);
      pool[key(o.getType())].push_back(d);
      return d;
    }
    ui::SsaDef value(ui::Type t) {
      auto& p = pool[key(t)];
      if (rnd(100) < 28) {
        return constant(t);
      }
      if (p.empty() || rnd(100) < 5) {
        return opaque(t);
      }
      uint32_t n = uint32_t(p.size());
      return rnd(3) ? p[n - 1 - rnd(std::min(n, 5u))] : p[rnd(n)];
    }
    ui::OpFlags flags() {
      if (rnd(3)) {
        return ui::OpFlags();
      }
      ui::OpFlag f[] = {ui::OpFlag::ePrecise, ui::OpFlag::eInvariant, ui::OpFlag::eNoNan, ui::OpFlag::eNoInf, ui::OpFlag::eNoSz};
      auto r = ui::OpFlags(f[rnd(5)]);
      return rnd(2) ? r | f[rnd(5)] : r;
    }
    ST anyInt() { return wide ? kInts[rnd(8)] : kInts[rnd(2)]; }
    ST anyFloat() { return wide ? kFloatT[rnd(3)] : ST::eF32; }
    ST any() { return rnd(4) == 0 ? ST::eBool : rnd(2) ? anyInt() : anyFloat(); }
    void instruction() {
      uint32_t r = rnd(100);
      if (r < 55) {
        auto&  e = kOps[rnd(uint32_t(std::size(kOps)))];
        ST     t = e.in == 'b' ? ST::eBool : e.in == 'f' ? anyFloat() : anyInt();
        // These only exist as 32-bit
        if (e.code == ui::OpCode::eFSin || e.code == ui::OpCode::eFCos) {
          t = ST::eF32;
        }
        ui::Op o(e.code, ui::Type(e.out == 'b' ? ST::eBool : t));
        for (int i = 0; i < e.args; i++) {
          o.addOperand(value(t));
        }
        if (e.code == ui::OpCode::eSClamp || e.code == ui::OpCode::eUClamp || e.code == ui::OpCode::eFClamp) {
          o.setOperand(1, b.add(ui::Op(ui::OpCode::eConstant, t).addOperand(literal(t, 1))));
          o.setOperand(2, b.add(ui::Op(ui::OpCode::eConstant, t).addOperand(literal(t, 5))));
        }
        put(b.add(o.setFlags(flags())));
      } else if (r < 70) {
        ST t = any();
        put(b.add(ui::Op::Select(t, value(ST::eBool), value(t), value(t)).setFlags(flags())));
      } else if (r < 76) {
        static const ST g[4][3] = {{ST::eU32, ST::eI32, ST::eF32}, {ST::eU16, ST::eI16, ST::eF16}, {ST::eU64, ST::eI64, ST::eF64}, {ST::eU8, ST::eI8, ST::eU8}};
        auto& s = g[wide ? rnd(4) : 0];
        ST x = s[rnd(3)], y = s[rnd(3)];
        put(b.add(ui::Op::Cast(x, value(y))));
      } else if (r < 79) {
        ST t = anyFloat();
        ui::RoundMode m[] = {ui::RoundMode::eZero, ui::RoundMode::eNearestEven, ui::RoundMode::eNegativeInf, ui::RoundMode::ePositiveInf};
        put(b.add(ui::Op::FRound(t, value(t), m[rnd(4)]).setFlags(flags())));
      } else if (r < 82) {
        ST f = anyFloat(), i = anyInt();
        // Conversions to 8 bits have no lowering for 16-bit floats
        if (rnd(3) == 0 && ui::byteSize(i) > 1) {
          put(b.add(ui::Op::ConvertFtoI(i, value(f)).setFlags(flags())));
        } else if (rnd(2)) {
          put(b.add(ui::Op::ConvertItoF(f, value(i))));
        } else {
          put(b.add(ui::Op::ConvertFtoF(f, value(anyFloat()))));
        }
      } else if (r < 86) {
        ST         t = any();
        uint32_t   n = 2 + rnd(3);
        ui::Op     o(ui::OpCode::eCompositeConstruct, ui::Type(t, n));
        for (uint32_t i = 0; i < n; i++) {
          o.addOperand(value(t));
        }
        put(b.add(o));
      } else if (r < 89) {
        ST       t = any();
        uint32_t n = 2 + rnd(3);
        put(b.add(ui::Op::CompositeExtract(t, value(ui::Type(t, n)), b.makeConstant(rnd(n)))));
      } else if (r < 92) {
        ST       t = anyFloat();
        ui::Type v(t, 2 + rnd(3));
        ui::OpCode c[] = {ui::OpCode::eFDot, ui::OpCode::eFDotLegacy, ui::OpCode::eFDotAdd, ui::OpCode::eFDotAddLegacy};
        int  k = rnd(4);
        auto o = ui::Op(c[k], ui::Type(t)).addOperands(value(v), value(v));
        if (k > 1) {
          o.addOperand(value(t));
        }
        put(b.add(o.setFlags(flags())));
      } else if (r < 94) {
        ui::Type v2(ST::eF32, 2);
        auto     zero = b.makeConstant(0.0f);
        if (rnd(3) == 0) {
          put(b.add(ui::Op::ConvertPackedF16toF32(v2, value(ST::eU32))));
        } else {
          auto x  = b.add(ui::Op::ConvertF32toPackedF16(ST::eU32, b.add(ui::Op::CompositeConstruct(v2, value(ST::eF32), rnd(4) ? zero : value(ST::eF32)))));
          auto y  = b.add(ui::Op::ConvertF32toPackedF16(ST::eU32, b.add(ui::Op::CompositeConstruct(v2, value(ST::eF32), zero))));
          if (rnd(3) == 0) {
            x = b.add(ui::Op::IAnd(ST::eU32, x, b.makeConstant(0xffffu)));
          }
          switch (rnd(3)) {
            case 0: put(b.add(ui::Op::IBitInsert(ST::eU32, x, y, b.makeConstant(16u), b.makeConstant(16u)))); break;
            case 1: put(b.add(ui::Op::IOr(ST::eU32, x, b.add(ui::Op::IShl(ST::eU32, y, b.makeConstant(16u)))))); break;
            case 2: put(b.add(ui::Op::IAdd(ST::eU32, b.add(ui::Op::IMul(ST::eU32, y, b.makeConstant(65536u))), x))); break;
          }
        }
      } else if (r < 97) {
        memory();
      } else if (r < 98) {
        put(b.add(ui::Op::UMSad(ST::eU32, value(ST::eU32), value(ST::eU32), value(ST::eU32))));
      } else if (r < 99) {
        // a < b || a == b || a > b and other chains of comparisons with the same operands
        auto x = value(ST::eF32), y = value(ST::eF32);
        ui::OpCode c[] = {ui::OpCode::eFLt, ui::OpCode::eFEq, ui::OpCode::eFGt};
        std::shuffle(std::begin(c), std::end(c), G);
        ui::SsaDef d[3];
        for (int i = 0; i < 3; i++) {
          d[i] = b.add(ui::Op(c[i], ST::eBool).addOperands(x, y));
        }
        put(b.add(ui::Op::BOr(ST::eBool, b.add(ui::Op::BOr(ST::eBool, d[0], d[1])), d[2])));
      } else {
        // Chains of integer comparisons and rounding patterns
        if (rnd(2)) {
          auto       x = value(ST::eU32);
          ui::SsaDef d;
          for (int i = 0, n = 2 + rnd(5); i < n; i++) {
            ui::OpCode c[] = {ui::OpCode::eIEq, ui::OpCode::eIEq, ui::OpCode::eIEq, ui::OpCode::eULt, ui::OpCode::eUGt, ui::OpCode::eULe, ui::OpCode::eUGe};
            uint32_t   v   = rnd(8) ? rnd(9) : 0xffffffffu - rnd(3);
            auto       e   = b.add(ui::Op(c[rnd(7)], ST::eBool).addOperands(x, b.makeConstant(v)));
            if (rnd(6) == 0) {
              e = b.add(ui::Op::BAnd(ST::eBool, e, b.add(ui::Op::UGe(ST::eBool, x, b.makeConstant(rnd(6))))));
            }
            d = d ? b.add(ui::Op::BOr(ST::eBool, d, e)) : e;
          }
          put(d);
        } else {
          auto x     = value(ST::eF32);
          auto zero  = b.makeConstant(0.0f);
          auto fl    = b.add(ui::Op::FRound(ST::eF32, x, ui::RoundMode::eNegativeInf));
          auto up    = b.add(ui::Op::FAdd(ST::eF32, fl, b.makeConstant(1.0f)));
          bool o     = rnd(2);
          auto fr    = b.add(ui::Op::FFract(ST::eF32, x));
          auto c0    = b.add(ui::Op(o ? ui::OpCode::eFLe : ui::OpCode::eFGt, ST::eBool).addOperands(fr, zero));
          auto c1    = b.add(ui::Op(o ? ui::OpCode::eFGe : ui::OpCode::eFLt, ST::eBool).addOperands(rnd(8) ? x : value(ST::eF32), zero));
          auto c     = b.add(ui::Op(o ? ui::OpCode::eBOr : ui::OpCode::eBAnd, ST::eBool).addOperands(c0, c1));
          put(b.add(ui::Op::Select(ST::eF32, c, o ? fl : up, o ? up : fl)));
        }
      }
    }
    void memory() {
      if (rnd(5) == 0) {
        auto d = b.add(ui::Op::DescriptorLoad(ST::eUav, uav, b.makeConstant(0u)));
        if (rnd(2)) {
          b.add(ui::Op::BufferStore(d, value(ST::eU32), value(ST::eU32), 4));
        } else {
          put(b.add(ui::Op::BufferLoad(ST::eU32, d, value(ST::eU32), 4)));
        }
        return;
      }
      if (rnd(2)) {
        auto     d = b.add(ui::Op::DescriptorLoad(ST::eSrv, raw, b.makeConstant(0u)));
        uint32_t n = 1 + rnd(4);
        put(b.add(ui::Op::BufferLoad(ui::Type(ST::eU32, n), d, rnd(2) ? value(ST::eU32) : b.makeConstant(rnd(2)), 4)));
        return;
      }
      auto     d     = b.add(ui::Op::DescriptorLoad(ST::eSrv, structured, b.makeConstant(0u)));
      uint32_t n     = 2 + rnd(2), m = rnd(2);
      auto     index = value(ST::eU32);
      ui::SsaDef a;
      if (b.getOp(index).isConstant()) {
        ui::Op c(ui::OpCode::eConstant, ui::Type(ST::eU32, n));
        c.addOperands(uint32_t(b.getOp(index).getOperand(0)), m);
        if (n > 2) {
          c.addOperand(rnd(4));
        }
        a = b.add(c);
      } else {
        ui::Op c(ui::OpCode::eCompositeConstruct, ui::Type(ST::eU32, n));
        c.addOperands(index, b.makeConstant(m));
        if (n > 2) {
          c.addOperand(rnd(8) ? b.makeConstant(rnd(4)) : value(ST::eU32));
        }
        a = b.add(c);
      }
      put(b.add(ui::Op::BufferLoad(ui::Type(ST::eF32, n > 2 ? 1 : rnd(2) ? 4 : 1 + rnd(4)), d, a, 4)));
    }
    ui::SsaDef label() { return block = b.add(ui::Op::Label()); }
    void       region(int depth) {
      for (int n = 1 + rnd(14); n && budget > 0; n--, budget--) {
        instruction();
        if (depth < 3 && rnd(12) == 0) {
          rnd(4) ? branch(depth) : loop(depth);
        }
      }
    }
    std::vector<std::pair<ui::Type, ui::SsaDef>> outgoing(const std::vector<ST>& types) {
      std::vector<std::pair<ui::Type, ui::SsaDef>> r;
      for (auto t : types) {
        r.emplace_back(t, value(t));
      }
      return r;
    }
    void branch(int depth) {
      std::vector<ST> types;
      for (int i = rnd(4); i; i--) {
        types.push_back(any());
      }
      auto header = block;
      auto cond   = value(ST::eBool);
      auto at     = b.add(ui::Op::Unreachable());
      auto save   = pool;
      auto t      = label();
      region(depth + 1);
      auto tv  = outgoing(types);
      auto te  = block;
      auto tb  = b.add(ui::Op::Unreachable());
      pool     = save;
      auto f   = label();
      region(depth + 1);
      auto fv  = outgoing(types);
      auto fe  = block;
      auto fb  = b.add(ui::Op::Unreachable());
      pool     = save;
      auto m   = label();
      b.rewriteOp(at, ui::Op::BranchConditional(cond, t, f));
      b.rewriteOp(tb, ui::Op::Branch(m));
      b.rewriteOp(fb, ui::Op::Branch(m));
      if (!uint32_t(b.getOp(header).getOperandCount())) {
        b.rewriteOp(header, ui::Op::LabelSelection(m));
      }
      for (size_t i = 0; i < types.size(); i++) {
        put(b.add(ui::Op::Phi(types[i]).addPhi(te, tv[i].second).addPhi(fe, fv[i].second)));
      }
    }
    void loop(int depth) {
      ST   t    = any();
      auto init = value(t);
      auto pre  = block;
      auto pb   = b.add(ui::Op::Unreachable());
      auto save = pool;
      auto h    = label();
      auto phi  = b.add(ui::Op::Phi(t).addPhi(pre, init));
      put(phi);
      auto hb   = b.add(ui::Op::Unreachable());
      auto body = label();
      region(depth + 1);
      auto cond = value(ST::eBool);
      auto be   = b.add(ui::Op::Unreachable());
      auto cont = label();
      auto next = value(t);
      auto ce   = b.add(ui::Op::Unreachable());
      pool      = save;
      put(phi);
      auto m    = label();
      b.rewriteOp(pb, ui::Op::Branch(h));
      b.rewriteOp(h, ui::Op::LabelLoop(m, cont));
      b.rewriteOp(hb, ui::Op::Branch(body));
      b.rewriteOp(be, ui::Op::BranchConditional(cond, m, cont));
      b.rewriteOp(ce, ui::Op::Branch(h));
      b.rewriteOp(phi, ui::Op::Phi(t).addPhi(pre, init).addPhi(cont, next));
    }
    void build(int size) {
      budget  = size;
      wide    = rnd(3) == 0;
      auto fn = b.add(ui::Op::Function(ui::Type()));
      entry   = b.add(ui::Op::EntryPoint(fn, ui::ShaderStage::ePixel));
      for (auto t : kFloatT) {
        if (rnd(2)) {
          b.add(ui::Op::SetFpMode(entry, t, flags(), ui::RoundMode::eNearestEven, ui::DenormMode::ePreserve));
        }
      }
      raw        = b.add(ui::Op::DclSrv(ui::Type(ST::eU32).addArrayDimension(0), entry, 0, 0, 1, ui::ResourceKind::eBufferRaw));
      structured = b.add(ui::Op::DclSrv(ui::Type(ST::eF32, 4).addArrayDimension(2).addArrayDimension(0), entry, 0, 1, 1, ui::ResourceKind::eBufferStructured));
      uav        = b.add(ui::Op::DclUav(ui::Type(ST::eU32).addArrayDimension(0), entry, 0, 0, 1, ui::ResourceKind::eBufferRaw, ui::UavFlags()));
      std::vector<std::pair<ST, ui::SsaDef>> outs;
      for (auto t : {ST::eF32, ST::eU32, ST::eI32}) {
        auto o = ui::Op::DclOutput(t, entry, uint32_t(outs.size()), 0);
        if (rnd(3) == 0) {
          o.setFlags(ui::OpFlag::eInvariant);
        }
        outs.emplace_back(t, b.add(o));
      }
      label();
      while (budget > 0) {
        region(0);
      }
      for (auto& [k, v] : std::map(pool)) {
        for (size_t i = v.size() > 6 ? v.size() - 6 : 0; i < v.size(); i++) {
          auto s = ST(k / 4);
          if (rnd(3) && k % 4 == 0 && (s == ST::eF32 || s == ST::eU32 || s == ST::eI32)) {
            for (auto& [t, o] : outs) {
              if (t == s) {
                b.add(ui::Op::OutputStore(o, ui::SsaDef(), v[i]));
              }
            }
          } else {
            b.add(ui::Op::Drain(b.getOp(v[i]).getType(), v[i]));
          }
        }
      }
      // Conditions for the compile-time pass
      for (int i = rnd(3); i; i--) {
        ui::Op o = ui::Op::EvalIsSame(ST::eBool);
        for (int n = 1 + rnd(4); n; n--) {
          o.addOperand(value(ST::eU32));
        }
        b.add(ui::Op::Drain(ST::eBool, b.add(o)));
      }
      b.add(ui::Op::Return());
      b.add(ui::Op::FunctionEnd());
    }
};

#ifdef HAVE_ARITHMETIC
/// Runs all passes of the group in a row without loading the shader again in between, so that the
/// numbers of new definitions depend on everything that ran before
static void chain(const std::string& c, const Bytes& in, const ui::CompileOptions& o) {
  ui::Builder ub;
  pi::Builder pb;
  load(ub, in);
  if (!pi::Deserializer(in).deserialize(pb)) {
    abort();
  }
  auto                        opt = portOptions(o.arithmeticOptions);
  const pi::CsePass::Options cse{.relocateDescriptorLoad  = o.cseOptions.relocateDescriptorLoad,
                                  .resolveOverlappingLoads = o.cseOptions.resolveOverlappingLoads};
  g_steps = 0;
  ui::ArithmeticPass::runPropagateInvariancePass(ub);
  ui::ArithmeticPass::runEarlyLoweringPasses(ub, o.arithmeticOptions);
  for (int i = 0; i < 6; i++) {
    ui::EvalCompileTimePass::runPass(ub, true);
    ui::ArithmeticPass::runPass(ub, o.arithmeticOptions);
    ui::ConditionPass::runPass(ub);
    ui::CsePass::runPass(ub, o.cseOptions);
    ui::RemoveUnusedPass::runPass(ub);
  }
  ui::ArithmeticPass::runLateLoweringPasses(ub, o.arithmeticOptions);
  pi::ArithmeticPass::runPropagateInvariancePass(pb);
  pi::ArithmeticPass::runEarlyLoweringPasses(pb, opt);
  for (int i = 0; i < 6; i++) {
    pi::EvalCompileTimePass::runPass(pb, true);
    pi::ArithmeticPass::runPass(pb, opt);
    pi::ConditionPass::runPass(pb);
    pi::CsePass::runPass(pb, cse);
    pi::RemoveUnusedPass::runPass(pb);
  }
  pi::ArithmeticPass::runLateLoweringPasses(pb, opt);
  auto& r = R["chain of all passes"];
  r.checks++;
  r.modules += std::exchange(r.last, Module) != Module;
  Bytes x = ser(ub), y = ser(pb);
  r.changed += x != in;
  if (x != y) {
    if (r.bad++ < 3) {
      explain("chain", c, in, x, y);
    }
    return;
  }
  auto i = pb.begin();
  for (auto& op : ub) {
    if (op.getDef().getId() != i->getDef().getId()) {
      r.idDiff++;
      break;
    }
    ++i;
  }
}
#endif

static void random(uint64_t first, uint64_t count) {
  auto options = optionSets();
  for (uint64_t s = first; s < first + count; s++) {
    G.seed(s);
    Module++;
    Generator g;
    g.build(5 + rnd(s % 10 ? 60 : 400));
    auto& o   = options[s % 3].u;
    auto  c   = "seed " + std::to_string(s);
    auto& b   = g.b;
    if (getenv("TRACE")) {
      std::cerr << c << "\n" << (getenv("DUMP") ? dis(ser(b)) : "");
    }
    try {
#ifdef HAVE_ARITHMETIC
      chain(c, ser(b), o);
#endif
      if (rnd(2)) {
        runArithmetic(Arith::eInvariance, c, b, o.arithmeticOptions);
      }
      if (rnd(4)) {
        runArithmetic(Arith::eEarly, c, b, o.arithmeticOptions);
      }
      for (int n = 0; n < 8; n++) {
        bool p = runEval(c, b, true);
        // Also look at every pass on code that the others have not cleaned up
        for (uint32_t k = 0, f = rnd(3); k < 3; k++) {
          switch ((f + k) % 3) {
            case 0: p |= runArithmetic(Arith::eRun, c, b, o.arithmeticOptions); break;
            case 1: p |= runConditions(c, b); break;
            case 2: p |= runCse(c, b, o.cseOptions); break;
          }
        }
        ui::RemoveUnusedPass::runPass(b);
        if (!p) {
          break;
        }
      }
      runEval(c, b, false);
      runArithmetic(Arith::eLate, c, b, o.arithmeticOptions);
    } catch (int) {
      R["random modules skipped (upstream loops)"].checks++;
    } catch (const UpstreamAssert& e) {
      R["random modules skipped (upstream asserts)"].checks++;
      Skipped[e.what]++;
    }
    R["random modules"].checks++;
  }
}

int main(int argc, char** argv) {
  // Print failed assertions instead of opening a message box
  for (int t : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
    _CrtSetReportMode(t, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(t, _CRTDBG_FILE_STDERR);
  }
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);

  uint64_t first = argc > 2 ? strtoull(argv[2], nullptr, 10) : 0;
  uint64_t count = argc > 3 ? strtoull(argv[3], nullptr, 10) : 20000;
  if (first == 0) {
    G.seed(1);
    if (!getenv("ONLY_SHADERS")) {
      sweep();
      identities();
      patterns();
    }
    for (auto& o : optionSets()) {
      for (auto& cat : u::test_api::enumerateTestCategories()) {
        for (auto& t : u::test_api::enumerateTestsInCategory(cat.c_str(), nullptr)) {
          R["test shaders"].checks++;
          tryLegalize(t.category + "/" + t.name + " " + o.name, t.builder, o.u);
        }
      }
    }
    corpus(argv[1]);
  }
  random(first, count);

  uint64_t bad = 0;
  for (auto& [k, v] : R) {
    std::cout << k << ": " << v.checks;
    if (v.changed || v.bad) {
      std::cout << " comparisons on " << v.modules << " input modules (" << v.changed << " changed the shader), " << v.bad << " mismatches, " << v.idDiff << " with other SSA IDs";
    }
    std::cout << "\n";
    bad += v.bad;
  }
  for (auto& [k, v] : Skipped) {
    std::cout << "upstream asserts " << v << " times: " << k << "\n";
  }
  std::cout << "TOTAL " << bad << " mismatches\n";
  return bad != 0;
}
