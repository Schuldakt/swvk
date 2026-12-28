/// @file driver_legalize.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares legalizeIr, and the SPIR-V back end after it, with upstream. Built by
///        run_legalize.sh only, and not linted.
/// @version 0.1
/// @date 2026-12-25
///
/// Every module runs through upstream's legalizeIr and the port's without a break in between. The
/// results have to serialize to the same bytes and have the same SSA IDs. Then upstream's back end
/// builds upstream's result, the port's back end the port's, and the words have to be equal.
///
/// The upstream copy has the fixes of the port, see patch_legalize.py. Each module also runs with
/// all of them switched off. If that makes a difference, the fixes that it takes to get the result of
/// the port are searched. With UNPATCHED, the program is linked with the original instead.

#include <core/config>
#include <algorithm>
#include <crtdbg.h>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <dxbc-spirv/dxbc/dxbc_api.h>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/disasm.hxx>
#include <dxbc-spirv/ir/ir_disasm.h>
#include <dxbc-spirv/ir/ir_legalize.h>
#include <dxbc-spirv/ir/ir_serialize.h>
#include <dxbc-spirv/ir/legalize.hxx>
#include <dxbc-spirv/ir/passes/cfg_cleanup.hxx>
#include <dxbc-spirv/ir/passes/cfg_convert.hxx>
#include <dxbc-spirv/ir/passes/conditions.hxx>
#include <dxbc-spirv/ir/passes/eval.hxx>
#include <dxbc-spirv/ir/passes/function.hxx>
#include <dxbc-spirv/ir/passes/lower_consume.hxx>
#include <dxbc-spirv/ir/passes/propagate_types.hxx>
#include <dxbc-spirv/ir/passes/remove_unused.hxx>
#include <dxbc-spirv/ir/passes/ssa.hxx>
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/sm3/sm3_converter.h>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
#include <dxbc-spirv/spirv/spirv_builder.h>
#include <dxbc-spirv/tests/api/test_api.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <log/log.hxx>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

/// Both versions of legalizeIr without the first step, for modules that already have structured
/// control flow. Converting those would drop their branches.
namespace dxbc_spv::ir {
struct NoConversion {
    static void runPass(Builder&) {}
};
}
namespace dakt::swvk::dxbc_spv::ir {
struct NoConversion {
    static void runPass(Builder&) {}
};
}
#define legalizeIr             legalizeStructuredIr
#define ConvertControlFlowPass NoConversion
#include <dxbc-spirv/ir/ir_legalize.cpp>
#include <ir/legalize.cxx>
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
using ST    = ui::ScalarType;

/// Fixes that are switched on in upstream, and steps of the main loop of its arithmetic pass
uint32_t                 g_fixes = 0;
int                      g_steps = 0;
static const char* const kFixes[] = {
#include "fixes.inc"
};
constexpr uint32_t kAllFixes = (1u << std::size(kFixes)) - 1u;

static std::mt19937_64 G;
static uint32_t        rnd(uint32_t n) { return uint32_t(G() % n); }

#include "builtins.inc"
#include "mapping.inc"

/// Results by name. These have to be 0.
static std::map<std::string, uint64_t> R = {{"MISMATCHES, IR", 0}, {"MISMATCHES, SSA IDs", 0}, {"MISMATCHES, SPIR-V", 0}, {"MISMATCHES, not explained by a fix", 0}};
static uint64_t                        G_reported = 0;
static std::string                     G_name;
static uint64_t                        G_shard = 0, G_shards = 1, G_index = 0;
static uint32_t                        G_sets = 4, G_spirvSets = 3;
static std::ofstream                   G_differences;
static std::set<std::string>           G_skip;
static std::string                     G_group;

/// An assertion, without the folder of the file
static std::string shorten(const std::string& what) {
  const auto folder = what.find("/dxbc-spirv/");
  const auto at     = folder == std::string::npos ? folder : what.rfind('/', what.find(".cpp: "));
  return at == std::string::npos ? what : what.substr(at + 1);
}

static void load(ui::Builder& b, const Bytes& d) {
  b = ui::Builder();
  if (!ui::Deserializer(d.data(), d.size()).deserialize(b)) {
    throw UpstreamAssert{"deserializer"};
  }
}
static Bytes ser(const ui::Builder& b) {
  ui::Serializer s(b);
  Bytes          d(s.computeSerializedSize());
  if (!s.serialize(d.data(), d.size())) {
    throw UpstreamAssert{"serializer"};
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
template <class B> static Words ids(const B& b) {
  Words w;
  for (auto& op : b) {
    w.push_back(op.getDef().getId());
  }
  return w;
}

/// Set 0 has the defaults, set 1 what DXVK uses in DxvkIrShader::convertShader, all others are random
template <class O> static O compileOptions(uint32_t set, uint64_t seed) {
  O               o;
  std::mt19937_64 g(seed);
  if (set == 0) {
    return o;
  }
  const bool random = set > 1;
  auto       flip   = [&](bool& b, bool dxvk) { b = random ? g() & 1 : dxvk; };
  auto&      a      = o.arithmeticOptions;
  // The back end does not know what the first two lower
  a.lowerDot = a.lowerMsad = true;
  flip(a.lowerSinCos, false);
  flip(a.lowerUdiv, true);
  flip(a.lowerF32toF16, false);
  flip(a.lowerConvertFtoI, false);
  flip(a.lowerGsVertexCountIn, false);
  flip(a.hasNvUnsignedItoFBug, true);
  flip(o.min16Options.enableFloat16, true);
  flip(o.min16Options.enableInt16, true);
  auto& t = o.resourceOptions;
  flip(t.allowSubDwordScratchAndLds, true);
  flip(t.flattenLds, false);
  flip(t.flattenScratch, false);
  flip(t.structuredCbv, true);
  flip(t.structuredSrvUav, true);
  auto& k = o.bufferOptions;
  flip(k.useTypedForRaw, false);
  flip(k.useTypedForStructured, false);
  flip(k.useTypedForSparseFeedback, true);
  flip(k.useRawForTypedAtomic, true);
  flip(k.forceFormatForTypedUavRead, false);
  k.minStructureAlignment = random ? uint32_t(g() % 3) * 8 : 4;
  flip(o.scalarizeOptions.subDwordVectors, true);
  auto& y = o.syncOptions;
  flip(y.allowWorkgroupCoherence, false);
  flip(y.insertRovLocks, true);
  flip(y.insertLdsBarriers, false);
  flip(y.insertUavBarriers, false);
  auto& d = o.derivativeOptions;
  flip(d.hoistNontrivialDerivativeOps, true);
  flip(d.hoistNontrivialImplicitLodOps, false);
  flip(d.hoistDescriptorLoads, true);
  flip(o.cseOptions.relocateDescriptorLoad, true);
  flip(o.cseOptions.resolveOverlappingLoads, true);
  flip(o.descriptorIndexing.optimizeDescriptorIndexing, true);
  flip(o.bufferIndexing.allowDynamicIndexing, true);
  if (random) {
    auto& s = o.scratchOptions;
    flip(s.enableBoundChecking, true);
    flip(s.resolveCbvCopy, true);
    flip(s.resolveLdsCopy, true);
    flip(s.unpackConstantIndexedArrays, true);
    flip(s.unpackSmallArrays, true);
    s.maxUnpackedDynamicLoadArraySize  = 1u << (g() % 6);
    s.maxUnpackedDynamicStoreArraySize = 1u << (g() % 5);
    s.maxUnpackedConstantArraySize     = 1u << (g() % 6);
  }
  return o;
}

struct Result {
    std::string        failure;  ///< Assertion of upstream, if one failed
    Bytes              ir;
    Words              ids;
    std::string        spirvFailure;
    std::vector<Words> spirv;
    bool operator==(const Result& o) const {
      return failure == o.failure && ir == o.ir && ids == o.ids && spirv == o.spirv;
    }
};

static Result runUpstream(const Bytes& in, bool structured, uint32_t set, uint64_t seed, uint32_t fixes) {
  Result r;
  g_fixes = fixes;
  g_steps = 0;
  ui::Builder b;
  try {
    load(b, in);
    const auto o = compileOptions<ui::CompileOptions>(set, seed);
    structured ? ui::legalizeStructuredIr(b, o) : ui::legalizeIr(b, o);
    r.ir  = ser(b);
    r.ids = ids(b);
  } catch (const UpstreamAssert& e) {
    r.failure = e.what;
    return r;
  } catch (int) {
    r.failure = "endless loop";
    return r;
  }
  if (!isLowered(b)) {
    r.spirvFailure = "not lowered";
    return r;
  }
  std::mt19937_64 g(seed);
  for (uint32_t i = 0; i < G_spirvSets; i++) {
    const uint64_t           bits = i == 0 ? 1 : i == 1 ? 0x100007fff9ull : g();
    UMapping                 m;
    us::BasicResourceMapping basic;
    try {
      us::SpirvBuilder s(b, i == 1 ? (us::ResourceMapping&)basic : m, options<us::SpirvBuilder>(bits));
      s.buildSpirvBinary();
      r.spirv.push_back(s.getSpirvBinary());
    } catch (const UpstreamAssert& e) {
      r.spirvFailure = e.what;
      break;
    }
  }
  return r;
}

/// @param spirv Number of back end option sets that upstream accepts
static Result runPort(const Bytes& in, bool structured, uint32_t set, uint64_t seed, size_t spirv) {
  Result      r;
  pi::Builder b;
  if (!pi::Deserializer(in).deserialize(b)) {
    abort();
  }
  const auto o = compileOptions<pi::CompileOptions>(set, seed);
  structured ? pi::legalizeStructuredIr(b, o) : pi::legalizeIr(b, o);
  r.ir  = ser(b);
  r.ids = ids(b);
  std::mt19937_64 g(seed);
  for (uint32_t i = 0; i < spirv; i++) {
    const uint64_t           bits = i == 0 ? 1 : i == 1 ? 0x100007fff9ull : g();
    PMapping                 m;
    ps::BasicResourceMapping basic;
    ps::SpirvBuilder         s(b, i == 1 ? (ps::ResourceMapping&)basic : m, options<ps::SpirvBuilder>(bits));
    s.buildSpirvBinary();
    r.spirv.push_back(s.getSpirvBinary());
  }
  return r;
}

static void explain(const Result& a, const Result& b) {
  if (a.ir != b.ir) {
    ui::Builder x, y;
    g_fixes = kAllFixes;
    load(x, a.ir);
    load(y, b.ir);
    std::istringstream s(ui::Disassembler(x, {}).disassemble()), t(ui::Disassembler(y, {}).disassemble());
    std::string        l, m;
    for (int n = 0; n < 6 && std::getline(s, l) && std::getline(t, m);) {
      if (l != m) {
        std::cerr << " U " << l << "\n P " << m << "\n";
        n++;
      }
    }
  }
}

/// Runs one module with one set of options, and compares
static void compare(const Bytes& in, bool structured, uint32_t set, uint64_t seed) {
  const std::string name = G_name + " options " + std::to_string(set);
#ifdef UNPATCHED
  if (G_skip.count(name)) {
    R["skipped, because the original does not end or crashes"]++;
    return;
  }
#endif
  R["runs"]++;
  R["runs, " + G_group]++;
  const Result a = runUpstream(in, structured, set, seed, kAllFixes);
#ifndef UNPATCHED
  if (!a.failure.empty()) {
    R["upstream asserts in legalizeIr, " + G_group]++;
    R["assertion of upstream: " + shorten(a.failure)]++;
  }
  const Result raw = runUpstream(in, structured, set, seed, 0);
  if (raw.failure == "endless loop" || raw.failure == "ScalarizePass: division by zero") {
    G_differences << "SKIP " << name << "\n";
  }
#endif
  if (!a.failure.empty()) {
    G_differences << "ASSERT " << name << "\n";
    return;
  }
  const Result b = runPort(in, structured, set, seed, a.spirv.size());
  R["IR comparisons"]++;
  R["IR comparisons, " + G_group]++;
  if (!a.spirvFailure.empty()) {
    R[a.spirvFailure == "not lowered" ? "IR not in the form for the back end, " + G_group : "assertion of upstream's back end: " + shorten(a.spirvFailure)]++;
  }
  R["SPIR-V comparisons"] += a.spirv.size();
  R["SPIR-V comparisons, " + G_group] += a.spirv.size();
  bool bad = false;
  for (size_t i = 0; i < a.spirv.size(); i++) {
    R["SPIR-V words"] += a.spirv[i].size();
    if (a.spirv[i] != b.spirv[i]) {
      R["MISMATCHES, SPIR-V"]++;
      bad = true;
    }
  }
  if (a.ir != b.ir) {
    R["MISMATCHES, IR"]++;
    bad = true;
  } else if (a.ids != b.ids) {
    R["MISMATCHES, SSA IDs"]++;
    bad = true;
  }
#ifdef UNPATCHED
  if (bad) {
    G_differences << "DIFFERENT " << name << "\n";
  }
#else
  if (bad && G_reported++ < 3) {
    std::cerr << "MISMATCH " << name << "\n";
    explain(a, b);
  }
  if (raw == a) {
    return;
  }
  if (!raw.failure.empty()) {
    G_differences << (raw.failure == "endless loop" || raw.failure == "ScalarizePass: division by zero" ? "" : "ASSERT " + name + "\n");
  } else {
    G_differences << "DIFFERENT " << name << "\n";
  }
  // Take away every fix that is not needed for the result
  uint32_t needed = kAllFixes;
  for (uint32_t i = 0; i < std::size(kFixes); i++) {
    if (runUpstream(in, structured, set, seed, needed & ~(1u << i)) == a) {
      needed &= ~(1u << i);
    }
  }
  for (uint32_t i = 0; i < std::size(kFixes); i++) {
    if (needed >> i & 1) {
      R[std::string("explained by ") + kFixes[i] + (raw.failure.empty() ? "" : " (upstream asserts without it)") + ", " + G_group]++;
    }
  }
  if (!needed || !(runUpstream(in, structured, set, seed, needed) == a)) {
    R["MISMATCHES, not explained by a fix"]++;
  }
#endif
}

/// Takes a module of any generator, with its group for the statistics
static void submit(const std::string& group, const std::string& name, const ui::Builder& module) {
  const uint64_t index = G_index++;
  if (index % G_shards != G_shard) {
    return;
  }
  G_name  = group + "/" + name;
  G_group = group;
  bool structured = false;
  for (const auto& op : module) {
    structured |= op.getOpCode() == ui::OpCode::eLabel;
  }
  auto  random = G;
  Bytes in, lowered;
  g_fixes = kAllFixes;
  try {
    in = ser(module);
    ui::Builder b;
    load(b, in);
    // Upstream's back end takes no Direct3D 9 built-ins, which DXVK replaces before legalizeIr
    G.seed(index);
    lowerBuiltIns(b);
    lowered = ser(b);
  } catch (const UpstreamAssert& e) {
    R["module not usable: " + shorten(e.what)]++;
  }
  G = random;
  if (lowered.empty()) {
    return;
  }
  R["input modules"]++;
  R["input modules, " + group]++;
  for (uint32_t i = 0; i < G_sets; i++) {
    compare(lowered, structured, i, index * 64 + i);
  }
  if (in != lowered) {
    G_name += " with built-ins";
    compare(in, structured, 1, index * 64 + 63);
  }
}

// ---- What the generators of driver_passes_b.cxx use ----

struct Options {
    ui::CompileOptions u;
};
static std::vector<Options> optionSets() { return std::vector<Options>(3); }
struct Checks {
    uint64_t checks = 0;
};
namespace instructions {
static std::map<std::string, Checks>   R;
static std::map<std::string, uint64_t> Skipped;
static uint64_t                        Module = 0;
enum class Arith { eInvariance, eEarly, eRun, eLate };

/// The other driver runs passes here. Takes each module once, before the first pass.
static bool runArithmetic(Arith pass, const std::string& name, ui::Builder& b, const ui::ArithmeticPass::Options&) {
  static uint64_t last = 0;
  if (std::exchange(last, Module) != Module && pass != Arith::eLate) {
    submit("instructions", name + " module " + std::to_string(Module), b);
  }
  return false;
}
#include "random.inc"
#include "generator.inc"
}

/// The random code of driver_passes_b.cxx with scoped control flow and variables, as the front ends emit
/// it. The original has blocks that cfg_cleanup does not take.
struct ScopedGenerator : instructions::Generator {
    struct Variable {
        ui::Type   type;
        ui::SsaDef def;
    };
    ui::SsaDef label() override { return ui::SsaDef(); }

    std::vector<Variable> variables(uint32_t n) {
      std::vector<Variable> v;
      for (uint32_t i = rnd(n); i; i--) {
        ui::Type t(any(), rnd(4) ? 1 : 1 + rnd(4));
        v.push_back({t, b.add(ui::Op::DclTmp(t, entry))});
        // Sometimes undefined unless a branch is taken
        if (rnd(8)) {
          store(v.back());
        }
      }
      return v;
    }
    void store(const Variable& v) { b.add(ui::Op::TmpStore(v.def, value(v.type))); }
    void change(const std::vector<Variable>& list) {
      for (auto& v : list) {
        if (rnd(3)) {
          store(v);
        }
        if (rnd(4) == 0) {
          put(b.add(ui::Op::TmpLoad(v.type, v.def)));
        }
      }
    }
    void finish(const std::vector<Variable>& list) {
      for (auto& v : list) {
        put(b.add(ui::Op::TmpLoad(v.type, v.def)));
      }
    }
    void branch(int depth) override {
      const auto list = variables(4);
      const auto save = pool;
      auto       body = [&] {
        change(list);
        region(depth + 1);
        change(list);
        pool = save;
      };
      if (rnd(4)) {
        auto cond  = value(ST::eBool);
        auto begin = b.add(ui::Op::ScopedIf(ui::SsaDef(), cond));
        body();
        if (rnd(2)) {
          b.add(ui::Op::ScopedElse(begin));
          body();
        }
        b.rewriteOp(begin, ui::Op::ScopedIf(b.add(ui::Op::ScopedEndIf(begin)), cond));
      } else {
        auto selector = value(ST::eU32);
        auto begin    = b.add(ui::Op::ScopedSwitch(ui::SsaDef(), selector));
        for (uint32_t i = 0, n = 1 + rnd(4); i < n; i++) {
          b.add(ui::Op::ScopedSwitchCase(begin, i * (1 + rnd(3) / 2)));
          if (i + 1 == n || rnd(4)) {
            body();
            b.add(ui::Op::ScopedSwitchBreak(begin));
          }
        }
        if (rnd(2)) {
          b.add(ui::Op::ScopedSwitchDefault(begin));
          body();
          b.add(ui::Op::ScopedSwitchBreak(begin));
        }
        b.rewriteOp(begin, ui::Op::ScopedSwitch(b.add(ui::Op::ScopedEndSwitch(begin)), selector));
      }
      finish(list);
    }
    void leave(ui::SsaDef loop) {
      auto cond  = value(ST::eBool);
      auto begin = b.add(ui::Op::ScopedIf(ui::SsaDef(), cond));
      b.add(rnd(4) ? ui::Op::ScopedLoopBreak(loop) : ui::Op::ScopedLoopContinue(loop));
      b.rewriteOp(begin, ui::Op::ScopedIf(b.add(ui::Op::ScopedEndIf(begin)), cond));
    }
    void loop(int depth) override {
      const auto list  = variables(4);
      const auto save  = pool;
      auto       begin = b.add(ui::Op::ScopedLoop(ui::SsaDef()));
      finish(list);
      region(depth + 1);
      if (rnd(3) == 0) {
        leave(begin);
      }
      change(list);
      region(depth + 1);
      leave(begin);
      change(list);
      if (rnd(4) == 0) {
        b.add(ui::Op::ScopedLoopBreak(begin));
      }
      b.rewriteOp(begin, ui::Op::ScopedLoop(b.add(ui::Op::ScopedEndLoop(begin))));
      pool = save;
      finish(list);
    }
};

#include "synthetic.inc"

namespace backend {
static void compare(const std::string& name, const ui::Builder& b, uint32_t) { submit("back end", name, b); }
#include "manual.inc"
}

static bool frontEnd(ui::Builder& b, const std::string& name, const Bytes& code) {
  if (code.size() > 4 && !std::memcmp(code.data(), "DXBC", 4)) {
    u::dxbc::Converter::Options o;
    o.includeDebugNames = code.size() & 4;
    o.lowerIcb          = code.size() & 8;
    o.name              = "shader";
    auto r              = u::dxbc::compileShaderToIr(code.data(), code.size(), o);
    if (r) {
      b = std::move(*r);
    }
    return r.has_value();
  }
  u::sm3::Converter::Options o;
  o.includeDebugNames       = code.size() & 4;
  o.fastFloatEmulation      = code.size() & 8;
  o.forceDynamicTextureType = (code.size() & 16) && name.starts_with("ps");
  o.isSWVP                  = (code.size() & 32) && name.starts_with("vs");
  o.name                    = "shader";
  u::sm3::Converter converter(u::util::ByteReader(code.data(), code.size()), o);
  return converter.convertShader(b);
}

static void corpus(const char* folder) {
  std::vector<std::filesystem::path> files;
  for (auto& e : std::filesystem::directory_iterator(folder)) {
    if (e.path().extension() == ".bin") {
      files.push_back(e.path());
    }
  }
  std::sort(files.begin(), files.end());
  for (auto& path : files) {
    if (G_index % G_shards != G_shard) {
      G_index++;
      continue;
    }
    const auto    name = path.filename().string();
    std::ifstream f(path, std::ios::binary);
    Bytes         code((std::istreambuf_iterator<char>(f)), {});
    ui::Builder   b;
    std::string   error = "rejected";
    g_fixes             = 0;
    try {
      if (frontEnd(b, name, code)) {
        error.clear();
      }
    } catch (const UpstreamAssert& e) {
      error = e.what;
    }
    if (error.empty()) {
      submit(name[3] == 'i' ? std::string("HLSL shader model 5, indexed resources") : std::string("HLSL shader model ") + name[3], name, b);
    } else {
      R["compiled shaders that upstream's front end does not take"]++;
      G_index++;
    }
  }
}

/// usage: diff_legalize <shard> <shards> <option sets> <back end option sets> <random modules>
///                      <file for the differences> <file with modules to skip> <corpus folders...>
int main(int argc, char** argv) {
  // A failed assertion must not open a message box
  for (int type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
    _CrtSetReportMode(type, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
  }
  _set_error_mode(_OUT_TO_STDERR);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  std::signal(SIGABRT, [](int) {
    std::cerr << "ABORT on " << G_name << "\n";
    std::_Exit(3);
  });
  std::signal(SIGSEGV, [](int) {
    std::cerr << "CRASH on " << G_name << "\n";
    std::_Exit(3);
  });
  G_shard                  = std::strtoull(argv[1], nullptr, 10);
  G_shards                 = std::strtoull(argv[2], nullptr, 10);
  G_sets                   = std::atoi(argv[3]);
  G_spirvSets              = std::atoi(argv[4]);
  const uint64_t generated = std::strtoull(argv[5], nullptr, 10);
  G_differences.open(argv[6]);
  std::ifstream skip(argv[7]);
  for (std::string line; std::getline(skip, line);) {
    if (line.starts_with("SKIP ")) {
      G_skip.insert(line.substr(5));
    }
  }

  g_fixes = kAllFixes;
  for (auto& t : u::test_api::enumerateTestsInCategory(nullptr, nullptr)) {
    submit("test shaders", t.category + "/" + t.name, t.builder);
  }
  for (int i = 8; i < argc; i++) {
    corpus(argv[i]);
  }
  g_fixes = kAllFixes;
  backend::manual(0);
  G.seed(1);
  instructions::sweep();
  instructions::identities();
  instructions::patterns();
  for (uint64_t i = 0; i < generated; i++) {
    G.seed(i);
    ScopedGenerator g;
    g.build(5 + rnd(i % 10 ? 60 : 400));
    submit("random code", std::to_string(i), g.b);
  }
  for (uint64_t i = 0; i < generated; i++) {
    submit("random arrays and buffers", std::to_string(i), Synthetic(i).b);
  }

  for (auto& [k, v] : R) {
    std::cout << v << "\t" << k << "\n";
  }
  std::cout << "1\tshards that ended\n";
}
