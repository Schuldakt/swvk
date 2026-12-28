/// @file driver_passes_c.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares the passes of group C with upstream. Built by run_passes_c.sh only, not linted.
/// @version 0.1
/// @date 2026-12-25
///
/// Shaders go through upstream's legalizeIr. Where it runs descriptor_indexing, buffer_indexing,
/// derivative and sync, upstream's pass and the port each run on a copy of the current module, and
/// the serialized results and return values have to be equal. Next to that, both run on randomly
/// changed copies that reach code no real shader does. lower_io runs on the finished module as in
/// DXVK's getCode(), on the raw module as in convertShader(), and in upstream's own tests.

#include <core/config>
#include <crtdbg.h>
#include <csignal>
#include <cstdlib>
#include <dxbc-spirv/dxbc/dxbc_api.h>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/disasm.hxx>
#include <dxbc-spirv/ir/ir_disasm.h>
#include <dxbc-spirv/ir/ir_legalize.h>
#include <dxbc-spirv/ir/ir_serialize.h>
#include <dxbc-spirv/ir/passes/buffer_indexing.hxx>
#include <dxbc-spirv/ir/passes/derivative.hxx>
#include <dxbc-spirv/ir/passes/descriptor_indexing.hxx>
#include <dxbc-spirv/ir/passes/ir_pass_lower_io.h>
#include <dxbc-spirv/ir/passes/lower_io.hxx>
#include <dxbc-spirv/ir/passes/sync.hxx>
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/sm3/sm3_converter.h>
#include <dxbc-spirv/tests/api/test_api.h>
#include <dxbc-spirv/tests/api/test_api_common.h>
#include <dxbc-spirv/tests/api/test_api_io.h>
#include <dxbc-spirv/tests/api/test_api_misc.h>
#include <dxbc-spirv/tests/api/test_api_pass_lower_io.h>
#include <dxbc-spirv/tests/api/test_api_pass_scalarize.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <log/log.hxx>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <type_traits>
namespace u  = ::dxbc_spv;
namespace ui = ::dxbc_spv::ir;
namespace pi = dakt::swvk::dxbc_spv::ir;
namespace dakt::swvk {
Logger Logger::instance(std::string_view{});
}
using Bytes = std::vector<uint8_t>;
using Rng   = std::mt19937_64;
struct Count {
    uint64_t           runs = 0, changed = 0, bad = 0;
    std::set<uint64_t> modules;
};
static std::map<std::string, Count>    R;
static std::map<std::string, uint64_t> G_rejected;
static std::string                     G_name, G_pass;
static uint64_t                        G_module = 0;  ///< Number of the input module
static uint64_t                        G_queries = 0, G_badQueries = 0;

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
static ui::Builder loadU(const Bytes& B) {
  ui::Builder      b;
  ui::Deserializer d(B.data(), B.size());
  if (!d.deserialize(b)) {
    std::cerr << "upstream deserialize fails " << G_name << "\n";
    abort();
  }
  return b;
}
static void loadP(pi::Builder& b, const Bytes& B) {
  pi::Deserializer d(B);
  if (!d.deserialize(b)) {
    std::cerr << "port deserialize fails " << G_name << "\n";
    abort();
  }
}
static void report(const ui::Builder& u, const pi::Builder& p) {
  std::istringstream a(ui::Disassembler(u, {}).disassemble()), b(pi::Disassembler(p, {}).disassemble());
  std::string        l, m;
  for (int n = 0; std::getline(a, l) && std::getline(b, m) && n < 4;) {
    if (l != m) {
      std::cerr << " U " << l << "\n P " << m << "\n";
      n++;
    }
  }
}
static void compare(const std::string& pass, const Bytes& before, const ui::Builder& ub, const pi::Builder& pb, uint64_t ur, uint64_t pr) {
  auto& r = R[pass];
  Bytes S = ser(ub);
  r.runs++;
  r.modules.insert(G_module);
  r.changed += S != before;
  if (S != ser(pb) || ur != pr) {
    if (r.bad++ < 3) {
      std::cerr << "MISMATCH " << pass << " " << G_name << " returns " << ur << " " << pr << "\n";
      report(ub, pb);
    }
  }
}
template <class F> uint64_t call(F&& f) {
  if constexpr (std::is_void_v<decltype(f())>) {
    f();
    return 0;
  } else {
    return uint64_t(f());
  }
}
/// Rejected by an assertion or range check in upstream. The port must not crash on anything else.
template <class F> bool guarded(F&& f) {
  try {
    f();
    return true;
  } catch (const UpstreamAssert& e) {
    G_rejected[std::string(e.what).substr(std::string(e.what).find_last_of("/\\") + 1)]++;
  } catch (const std::exception& e) {
    G_rejected[G_pass + ": " + e.what()]++;
  }
  return false;
}
template <class U, class P> bool step(const std::string& pass, ui::Builder& ub, U uf, P pf) {
  Bytes B = ser(ub);
  ub      = loadU(B);
  pi::Builder pb;
  loadP(pb, B);
  G_pass      = "upstream " + pass;
  uint64_t ur = call([&] { return uf(ub); });
  G_pass      = "port " + pass;
  uint64_t pr = 0;
  try {
    pr = call([&] { return pf(pb); });
  } catch (const std::exception& e) {
    std::cerr << "PORT THROWS " << e.what() << " in " << pass << " " << G_name << "\n";
    std::_Exit(3);
  }
  compare(pass, B, ub, pb, ur, pr);
  return ur;
}

// ---- Input and output maps ----

struct Entry {
    ui::IoLocation loc;
    ui::IoSemantic sem;
};
using Entries = std::vector<Entry>;
static pi::IoLocation toP(ui::IoLocation e) {
  return e.getType() == ui::IoEntryType::eBuiltIn
         ? pi::IoLocation(pi::BuiltIn(uint32_t(e.getBuiltIn())), e.getComponentMask())
         : pi::IoLocation(pi::IoEntryType(e.getType()), e.getLocationIndex(), e.getComponentMask());
}
static pi::IoSemantic toP(const ui::IoSemantic& s) { return {.name = s.name, .index = s.index}; }
static ui::IoMap      mapU(const Entries& list) {
  ui::IoMap m;
  for (auto& e : list) {
    m.add(e.loc, e.sem);
  }
  return m;
}
static pi::IoMap mapP(const Entries& list) {
  pi::IoMap m;
  for (auto& e : list) {
    m.add(toP(e.loc), toP(e.sem));
  }
  return m;
}
static Entries entriesOf(const ui::IoMap& m) {
  Entries r;
  for (const auto& e : m) {
    r.push_back({e, m.getSemanticForEntry(e)});
  }
  return r;
}
static void query(bool equal, const char* what) {
  G_queries++;
  if (!equal && G_badQueries++ < 10) {
    std::cerr << "MISMATCH " << what << " " << G_name << "\n";
  }
}
static bool same(ui::IoLocation a, pi::IoLocation b) {
  return uint32_t(a.getType()) == uint32_t(b.getType()) && a.getLocationIndex() == b.getLocationIndex()
         && uint32_t(a.getBuiltIn()) == uint32_t(b.getBuiltIn()) && a.getComponentMask() == b.getComponentMask()
         && a.getFirstComponentBit() == b.getFirstComponentBit()
         && (!a.getComponentMask() || a.getFirstComponentIndex() == b.getFirstComponentIndex())
         && a.computeComponentCount() == b.computeComponentCount();
}
static bool same(const ui::IoSemantic& a, const pi::IoSemantic& b) {
  return a.name == b.name && a.index == b.index && bool(a) == bool(b);
}
static bool same(const ui::IoMap& a, const pi::IoMap& b) {
  bool ok = a.getCount() == b.getCount();
  for (uint32_t i = 0; ok && i < a.getCount(); i++) {
    ok = same(a.get(i), b.get(i)) && same(a.getSemanticForEntry(a.get(i)), b.getSemanticForEntry(b.get(i)));
  }
  return ok;
}
static std::string mutateName(std::string s, Rng& g) {
  for (auto& c : s) {
    if (g() % 3 == 0) {
      c = g() & 1 ? char(std::toupper(c)) : char(std::tolower(c));
    }
  }
  if (g() % 12 == 0) {
    s += "x";
  }
  return s;
}
/// Outputs of a stage that almost fits
static Entries mutate(const Entries& in, Rng& g) {
  Entries r;
  for (auto e : in) {
    const auto     x    = g() % 100;
    const bool     bi   = e.loc.getType() == ui::IoEntryType::eBuiltIn;
    uint32_t       mask = e.loc.getComponentMask(), idx = e.loc.getLocationIndex();
    auto           type = e.loc.getType();
    if (x < 12) {
      continue;
    }
    if (bi) {
      if (x < 40) {
        mask = (1u << (1 + g() % 8)) - 1;
        if (!ui::IoMap::builtInIsGenerated(e.loc.getBuiltIn(), ui::ShaderStage::eVertex, ui::ShaderStage::ePixel)
            || e.loc.getBuiltIn() == ui::BuiltIn::ePosition) {
          e.loc = ui::IoLocation(e.loc.getBuiltIn(), e.loc.getBuiltIn() == ui::BuiltIn::ePosition ? 0xf : mask);
        }
      }
    } else {
      if (x < 25 && mask > 1) {
        mask &= mask >> 1;
        mask = mask ? mask : 1;
      } else if (x < 35) {
        mask = 0xf;
      } else if (x < 42) {
        idx = g() % 32;
      } else if (x < 48) {
        mask = (mask << 1) & 0xf ? (mask << 1) & 0xf : mask;
      } else if (x < 51) {
        type = ui::IoEntryType(g() & 1);
      } else if (x < 58 && (mask & (mask - 1))) {
        r.push_back({ui::IoLocation(type, idx, mask & -mask), e.sem});
        mask &= mask - 1;
      }
      e.loc = ui::IoLocation(type, idx, mask);
    }
    e.sem.name = mutateName(e.sem.name, g);
    if (g() % 15 == 0) {
      e.sem.index++;
    }
    r.push_back(e);
  }
  std::shuffle(r.begin(), r.end(), g);
  return r;
}
static ui::ShaderStage stageOf(const ui::Builder& b) { return ui::IoMap::getStageForBuilder(b); }
static ui::ShaderStage prevStageOf(ui::ShaderStage s, Rng& g) {
  using S = ui::ShaderStage;
  switch (s) {
    case S::ePixel   : return std::array{S::eVertex, S::eDomain, S::eGeometry}[g() % 3];
    case S::eGeometry: return g() & 1 ? S::eVertex : S::eDomain;
    case S::eHull    : return S::eVertex;
    case S::eDomain  : return S::eHull;
    default          : return S::eFlagEnum;
  }
}

static void ioQueries(ui::Builder& ub, Rng& g) {
  const Bytes B = ser(ub);
  pi::Builder pb;
  loadP(pb, B);
  const auto ui_ = ui::IoMap::forInputs(ub);
  query(same(ui_, pi::IoMap::forInputs(pb)), "forInputs");
  query(uint32_t(stageOf(ub)) == uint32_t(pi::IoMap::getStageForBuilder(pb)), "getStageForBuilder");
  std::vector<Entries> maps = {entriesOf(ui_)};
  for (uint32_t s = 0; s < 4; s++) {
    const auto o = ui::IoMap::forOutputs(ub, s);
    query(same(o, pi::IoMap::forOutputs(pb, s)), "forOutputs");
    maps.push_back(entriesOf(o));
  }
  for (int i = 0; i < 6; i++) {
    maps.push_back(mutate(maps[0], g));
  }
  for (auto& a : maps) {
    const auto ua = mapU(a);
    const auto pa = mapP(a);
    query(same(ua, pa), "IoMap::add");
    const auto stage = stageOf(ub), prev = prevStageOf(stage, g);
    for (int k = 0; k < 2; k++) {
      query(ui::IoMap::checkCompatibility(prev, ua, stage, ui_, k)
              == pi::IoMap::checkCompatibility(pi::ShaderStage(prev), pa, pi::ShaderStage(stage), mapP(maps[0]), k),
            "checkCompatibility");
    }
    for (auto& e : a) {
      const auto x = ua.getLocationForSemantic(e.sem);
      const auto y = pa.getLocationForSemantic(toP(e.sem));
      query(x.has_value() == y.has_value() && (!x || same(*x, *y)), "getLocationForSemantic");
      for (auto& f : maps[0]) {
        query(e.loc.overlaps(f.loc) == toP(e.loc).overlaps(toP(f.loc)) && e.loc.covers(f.loc) == toP(e.loc).covers(toP(f.loc))
                && e.loc.isOrderedBefore(f.loc) == toP(e.loc).isOrderedBefore(toP(f.loc))
                && (e.loc == f.loc) == (toP(e.loc) == toP(f.loc)) && e.sem.matches(f.sem) == toP(e.sem).matches(toP(f.sem)),
              "IoLocation relations");
      }
      ui::LowerIoPass uPass(ub);
      pi::LowerIoPass pPass(pb);
      for (uint32_t k = 0; k < 8; k++) {
        const auto a1 = uPass.getSemanticInfo(e.sem.name.c_str(), e.sem.index, ui::IoSemanticType(k & 1), k >> 1);
        const auto b1 = pPass.getSemanticInfo(e.sem.name, e.sem.index, pi::IoSemanticType(k & 1), k >> 1);
        query(a1.has_value() == b1.has_value() && (!a1 || same(*a1, *b1)), "getSemanticInfo");
      }
    }
  }
}

// ---- lower_io ----

struct IoOp {
    std::string                               name;
    std::function<uint64_t(ui::LowerIoPass&)> uf;
    std::function<uint64_t(pi::LowerIoPass&)> pf;
};
#define IO_OP(name, uExpr, pExpr)                                                                   \
  IoOp {                                                                                            \
    name, [=](ui::LowerIoPass& p) -> uint64_t { return call([&] { return uExpr; }); },              \
      [=](pi::LowerIoPass& p) -> uint64_t { return call([&] { return pExpr; }); }                   \
  }
static uint64_t asInt(ui::SsaDef d) { return d.getId(); }
static uint64_t asInt(pi::SsaDef d) { return d.getId(); }

static IoOp opMismatch(ui::ShaderStage prev, const Entries& e) {
  return IO_OP("lower_io resolveMismatchedIo", (p.resolveMismatchedIo(prev, mapU(e)), 0),
               (p.resolveMismatchedIo(pi::ShaderStage(prev), mapP(e)), 0));
}
static IoOp opSemantic(const Entries& e) {
  return IO_OP("lower_io resolveSemanticIo", p.resolveSemanticIo(mapU(e)), p.resolveSemanticIo(mapP(e)));
}
static IoOp opPatch(const Entries& e) {
  return IO_OP("lower_io resolvePatchConstantLocations", p.resolvePatchConstantLocations(mapU(e)),
               p.resolvePatchConstantLocations(mapP(e)));
}
static IoOp opUnused(const Entries& e) {
  return IO_OP("lower_io resolveUnusedOutputs", p.resolveUnusedOutputs(mapU(e)), p.resolveUnusedOutputs(mapP(e)));
}
static IoOp opSwizzle(const std::vector<ui::IoOutputSwizzle>& s) {
  std::vector<pi::IoOutputSwizzle> t;
  for (auto& e : s) {
    auto c = [](ui::IoOutputComponent x) { return pi::IoOutputComponent(x); };
    t.push_back({c(e.x), c(e.y), c(e.z), c(e.w)});
  }
  return IO_OP("lower_io swizzleOutputs", p.swizzleOutputs(s.size(), s.data()), p.swizzleOutputs(t));
}
static IoOp opXfb(const std::vector<ui::IoXfbInfo>& x, int32_t stream) {
  std::vector<pi::IoXfbInfo> y;
  for (auto& e : x) {
    y.push_back({e.semanticName, e.semanticIndex, e.componentMask, e.stream, e.buffer, e.offset, e.stride});
    query(std::hash<ui::IoXfbInfo>()(e) == std::hash<pi::IoXfbInfo>()(y.back()), "hash of IoXfbInfo");
    query((e == x[0]) == (y.back() == y[0]), "IoXfbInfo ==");
  }
  return IO_OP("lower_io resolveXfbOutputs", p.resolveXfbOutputs(x.size(), x.data(), stream), p.resolveXfbOutputs(y, stream));
}
static IoOp opFlat(uint32_t mask) {
  return IO_OP("lower_io enableFlatInterpolation", p.enableFlatInterpolation(mask), p.enableFlatInterpolation(mask));
}
static IoOp opSample() {
  return IO_OP("lower_io enableSampleInterpolation", p.enableSampleInterpolation(), p.enableSampleInterpolation());
}
static IoOp opGs(uint32_t prim) {
  return IO_OP("lower_io changeGsInputPrimitiveType", p.changeGsInputPrimitiveType(ui::PrimitiveType(prim)),
               p.changeGsInputPrimitiveType(pi::PrimitiveType(prim)));
}
static IoOp opUnwritten() {
  return IO_OP("lower_io resolveUnwrittenPsOutputs", p.resolveUnwrittenPsOutputs(), p.resolveUnwrittenPsOutputs());
}
static IoOp opSpec(uint32_t space, uint32_t index) {
  return IO_OP("lower_io lowerSpecConstantsToCbv", asInt(p.lowerSpecConstantsToCbv(space, index)),
               asInt(p.lowerSpecConstantsToCbv(space, index)));
}
static IoOp opDemote() {
  return IO_OP("lower_io demoteMultisampledSrv", (p.demoteMultisampledSrv(), 0), (p.demoteMultisampledSrv(), 0));
}

/// Runs all operations one by one, and then in a row with a single pass object
static void runIo(const Bytes& B, const std::vector<IoOp>& ops, const char* chain) {
  guarded([&] {
    ui::Builder b = loadU(B);
    for (auto& op : ops) {
      step(op.name, b, [&](ui::Builder& x) { ui::LowerIoPass p(x); return op.uf(p); },
           [&](pi::Builder& x) { pi::LowerIoPass p(x); return op.pf(p); });
    }
  });
  guarded([&] {
    ui::Builder b = loadU(B);
    auto        run = [&](auto& pass, auto fn) {
      uint64_t r = 0;
      for (auto& op : ops) {
        r = r * 31 + (op.*fn)(pass);
      }
      return r;
    };
    step(chain, b, [&](ui::Builder& x) { ui::LowerIoPass p(x); return run(p, &IoOp::uf); },
         [&](pi::Builder& x) { pi::LowerIoPass p(x); return run(p, &IoOp::pf); });
  });
}

/// Replaces some constants with specialization constants
static void addSpecConstants(ui::Builder& b, Rng& g) {
  ui::SsaDef              entry;
  std::vector<ui::SsaDef> constants;
  for (auto [i, e] = b.getDeclarations(); i != e; ++i) {
    if (i->getOpCode() == ui::OpCode::eEntryPoint) {
      entry = i->getDef();
    } else if (i->getOpCode() == ui::OpCode::eConstant && i->getType().isScalarType()
               && (i->getType() == ui::ScalarType::eU32 || i->getType() == ui::ScalarType::eF32)) {
      constants.push_back(i->getDef());
    }
  }
  uint32_t id = g() % 3;
  for (auto c : constants) {
    if (g() % 3) {
      continue;
    }
    const auto               type = b.getOp(c).getType();
    ui::SsaDef               spec;
    std::vector<ui::SsaDef>  uses;
    for (auto [i, e] = b.getUses(c); i != e; ++i) {
      uses.push_back(i->getDef());
    }
    for (auto use : uses) {
      auto op = b.getOp(use);
      using O = ui::OpCode;
      if (op.getOpCode() != O::eFAdd && op.getOpCode() != O::eFMul && op.getOpCode() != O::eIAdd && op.getOpCode() != O::eIAnd
          && op.getOpCode() != O::eFMad && op.getOpCode() != O::eSelect && op.getOpCode() != O::eIEq && op.getOpCode() != O::eIMul
          && op.getOpCode() != O::eOutputStore && op.getOpCode() != O::eCompositeConstruct && op.getOpCode() != O::eFMin) {
        continue;
      }
      if (!spec) {
        spec = b.add(ui::Op::DclSpecConstant(type, entry, id, 1u));
        if (g() & 1) {
          b.add(ui::Op::DebugName(spec, ("spec" + std::to_string(id)).c_str()));
        }
        id += 1 + g() % 3;
      }
      for (uint32_t k = op.getOpCode() == O::eOutputStore ? 2 : 0; k < op.getFirstLiteralOperandIndex(); k++) {
        if (ui::SsaDef(op.getOperand(k)) == c) {
          op.setOperand(k, spec);
        }
      }
      b.rewriteOp(use, std::move(op));
    }
  }
}
/// Reads outputs back, which only works for pixel shaders in reality
static void addOutputLoads(ui::Builder& b, Rng& g) {
  std::vector<ui::SsaDef> stores;
  for (auto [i, e] = b.getCode(); i != e; ++i) {
    if (i->getOpCode() == ui::OpCode::eOutputStore && g() % 3 == 0) {
      stores.push_back(i->getDef());
    }
  }
  for (auto s : stores) {
    const auto type  = b.getOpForOperand(s, 2).getType();
    const auto out   = ui::SsaDef(b.getOp(s).getOperand(0)), addr = ui::SsaDef(b.getOp(s).getOperand(1));
    const auto value = ui::SsaDef(b.getOp(s).getOperand(2));
    const auto load  = b.addBefore(s, ui::Op::OutputLoad(type, out, addr));
    if (type == ui::ScalarType::eF32) {
      const auto sum = b.addBefore(s, ui::Op::FAdd(type, load, value));
      auto       op  = b.getOp(s);
      op.setOperand(2, sum);
      b.rewriteOp(s, op);
    } else {
      b.addBefore(s, ui::Op::Drain(type, load));
    }
  }
}
/// Explicit interpolation of scalars, which has another operand
static void addInterpolation(ui::Builder& b, Rng& g) {
  for (auto i = b.getCode().first; i != b.end(); ++i) {
    if (i->getOpCode() == ui::OpCode::eInputLoad && i->getType().isScalarType() && g() & 1) {
      b.rewriteOp(i->getDef(), ui::Op::InterpolateAtSample(i->getType(), ui::SsaDef(i->getOperand(0)),
                                                           ui::SsaDef(i->getOperand(1)), b.makeConstant(1u)));
    }
  }
}
static std::vector<ui::IoXfbInfo> xfbEntries(const ui::Builder& b, Rng& g) {
  std::vector<ui::IoXfbInfo> r;
  std::array<uint16_t, 4>    offsets = {};
  for (uint32_t s = 0; s < 4; s++) {
    for (auto& e : entriesOf(ui::IoMap::forOutputs(b, s))) {
      if (g() % 5 < 2 || !e.sem) {
        continue;
      }
      ui::IoXfbInfo x;
      x.semanticName  = mutateName(e.sem.name, g);
      x.semanticIndex = uint8_t(e.sem.index);
      x.componentMask = uint8_t(g() % 3 ? 0xf : 1 + g() % 15);
      x.stream        = uint8_t(s);
      x.buffer        = uint8_t(g() % 4);
      x.offset        = offsets[x.buffer];
      x.stride        = uint16_t(64);
      offsets[x.buffer] += 16;
      r.push_back(x);
    }
  }
  std::shuffle(r.begin(), r.end(), g);
  return r;
}
static ui::IoOutputSwizzle randomSwizzle(Rng& g) {
  if (g() % 5 < 2) {
    return {};
  }
  auto c = [&] { return ui::IoOutputComponent(g() % 6); };
  return {c(), c(), c(), c()};
}

/// What DXVK does with a finished shader, for one set of pipeline states
static void getCode(const std::string& name, const Bytes& finished, Rng& g, bool linked) {
  G_name        = name;
  ui::Builder b = loadU(finished);
  if (g() % 3 == 0) {
    addSpecConstants(b, g);
  }
  if (g() % 6 == 0) {
    addOutputLoads(b, g);
  }
  if (stageOf(b) == ui::ShaderStage::ePixel && g() % 4 == 0) {
    addInterpolation(b, g);
  }
  const Bytes B      = ser(b);
  const auto  stage  = stageOf(b);
  const bool  ps     = stage == ui::ShaderStage::ePixel;
  const auto  inputs = entriesOf(ui::IoMap::forInputs(b));
  std::vector<IoOp> ops;
  if (ps) {
    ops.push_back(opUnwritten());
  }
  if (linked) {
    if (ps && g() & 1) {
      ops.push_back(opFlat(uint32_t(g())));
    }
    if (stage == ui::ShaderStage::eGeometry) {
      ops.push_back(opGs(uint32_t(g() % 5)));
    }
    if (ps && g() % 3 == 0) {
      Entries io;
      for (uint32_t i = 0; i < 8; i++) {
        if (i < 2 ? g() % 5 : g() % 5 == 0) {
          io.push_back({ui::IoLocation(ui::IoEntryType::ePerVertex, i, 0xf), {}});
        }
      }
      ops.push_back(opUnused(io));
    }
    if (ps) {
      std::vector<ui::IoOutputSwizzle> s(8);
      for (auto& e : s) {
        e = randomSwizzle(g);
      }
      ops.push_back(opSwizzle(s));
    }
    if (stage != ui::ShaderStage::eCompute) {
      const auto prev = mutate(inputs, g);
      if (g() & 1) {
        ops.push_back(opSemantic(prev));
      }
      ops.push_back(opMismatch(prevStageOf(stage, g), prev));
    }
    if (stage == ui::ShaderStage::eHull) {
      ops.push_back(opPatch(entriesOf(ui::IoMap::forOutputs(b, 0))));
    } else if (stage == ui::ShaderStage::eDomain) {
      ops.push_back(opPatch(inputs));
    } else if (g() % 16 == 0) {
      ops.push_back(opPatch(inputs));
    }
  } else {
    ops.push_back(opSpec(uint32_t(g() % 8), uint32_t(g() % 3)));
  }
  if (ps && g() & 1) {
    ops.push_back(opSample());
  }
  runIo(B, ops, linked ? "lower_io chain of getCode, linked" : "lower_io chain of getCode");
}
static void rawIo(const std::string& name, const Bytes& raw, Rng& g) {
  G_name        = name;
  ui::Builder b = loadU(raw);
  ioQueries(b, g);
  runIo(raw, {opDemote()}, "lower_io demoteMultisampledSrv");
  if (stageOf(b) == ui::ShaderStage::eGeometry || g() % 8 == 0) {
    for (int i = 0; i < 4; i++) {
      ui::Builder c = loadU(raw);
      if (i & 1) {
        addOutputLoads(c, g);
      }
      runIo(ser(c), {opXfb(xfbEntries(c, g), int32_t(g() % 5) - 1), opDemote()}, "lower_io chain of convertShader");
    }
  }
}

// ---- Upstream's own tests, with a pass class that also runs the port ----

namespace dxbc_spv::ir {
class HookedLowerIoPass {
  public:
    HookedLowerIoPass(Builder& b) : m_b(b) {}
    void resolveXfbOutputs(size_t n, const IoXfbInfo* e, int32_t s) { run(opXfb({e, e + n}, s)); }
    void resolvePatchConstantLocations(const IoMap& m) { run(opPatch(entriesOf(m))); }
    void changeGsInputPrimitiveType(PrimitiveType t) { run(opGs(uint32_t(t))); }
    void resolveMismatchedIo(ShaderStage s, const IoMap& m) { run(opMismatch(s, entriesOf(m))); }
    void enableFlatInterpolation(uint32_t m) { run(opFlat(m)); }
    void enableSampleInterpolation() { run(opSample()); }
    void swizzleOutputs(uint32_t n, const IoOutputSwizzle* s) { run(opSwizzle({s, s + n})); }

  private:
    Builder& m_b;
    void     run(const IoOp& op) {
      G_name  = "upstream's test";
      Bytes B = ser(m_b);
      Rng   g(B.size());
      step(op.name, m_b, [&](Builder& x) { LowerIoPass p(x); return op.uf(p); },
           [&](pi::Builder& x) { pi::LowerIoPass p(x); return op.pf(p); });
      ioQueries(m_b, g);
    }
};
}
namespace dxbc_spv::hooked_tests {
using namespace dxbc_spv::test_api;
}
#define test_api hooked_tests
#define LowerIoPass HookedLowerIoPass
#include <dxbc-spirv/tests/api/test_api_pass_lower_io.cpp>
#undef LowerIoPass
#undef test_api

// ---- The other passes ----

struct Options {
    ui::CompileOptions                 u;
    pi::DescriptorIndexingPass::Options descriptor;
    pi::BufferIndexingPass::Options     buffer;
    pi::DerivativePass::Options         derivative;
    pi::SyncPass::Options               sync;
};
static Options makeOptions(uint32_t seed) {
  Options o;
  Rng     g(seed);
  auto    flip = [&](bool& b) { b = seed ? g() & 1 : b; };
  // As DXVK, see DxvkIrShader::convertShader
  auto& a = o.u.arithmeticOptions;
  a.lowerDot = a.lowerMsad = a.lowerUdiv        = true;
  o.u.resourceOptions.allowSubDwordScratchAndLds = true;
  o.u.resourceOptions.flattenLds = o.u.resourceOptions.flattenScratch = false;
  o.u.resourceOptions.structuredCbv = o.u.resourceOptions.structuredSrvUav = true;
  o.u.bufferOptions.useTypedForRaw                                         = seed % 3 == 1;
  o.u.bufferOptions.useTypedForStructured                                  = seed % 3 == 1;
  o.u.bufferOptions.useTypedForSparseFeedback                              = true;
  o.u.bufferOptions.minStructureAlignment                                  = 16;
  o.u.scalarizeOptions.subDwordVectors                                     = true;
  o.u.cseOptions.relocateDescriptorLoad = o.u.cseOptions.resolveOverlappingLoads = true;
  o.u.descriptorIndexing.optimizeDescriptorIndexing                              = true;
  o.u.bufferIndexing.allowDynamicIndexing                                        = true;
  o.u.syncOptions.insertLdsBarriers = o.u.syncOptions.insertUavBarriers = true;
  auto& d = o.u.derivativeOptions;
  flip(d.hoistNontrivialDerivativeOps);
  flip(d.hoistNontrivialImplicitLodOps);
  flip(d.hoistDescriptorLoads);
  auto& s = o.u.syncOptions;
  flip(s.allowWorkgroupCoherence);
  flip(s.insertRovLocks);
  flip(s.insertLdsBarriers);
  flip(s.insertUavBarriers);
  if (seed % 7 == 6) {
    o.u.descriptorIndexing.optimizeDescriptorIndexing = o.u.bufferIndexing.allowDynamicIndexing = false;
  }
  o.descriptor = {.optimizeDescriptorIndexing = o.u.descriptorIndexing.optimizeDescriptorIndexing};
  o.buffer     = {.allowDynamicIndexing = o.u.bufferIndexing.allowDynamicIndexing};
  o.derivative = {d.hoistNontrivialDerivativeOps, d.hoistNontrivialImplicitLodOps, d.hoistDescriptorLoads};
  o.sync       = {s.allowWorkgroupCoherence, s.insertRovLocks, s.insertLdsBarriers, s.insertUavBarriers};
  return o;
}
static bool descriptorIndexing(const char* n, ui::Builder& b, const Options& o) {
  return step(n, b, [&](ui::Builder& x) { return ui::DescriptorIndexingPass::runPass(x, o.u.descriptorIndexing); },
              [&](pi::Builder& x) { return pi::DescriptorIndexingPass::runPass(x, o.descriptor); });
}
static bool bufferIndexing(const char* n, ui::Builder& b, const Options& o) {
  return step(n, b, [&](ui::Builder& x) { return ui::BufferIndexingPass::runPass(x, o.u.bufferIndexing); },
              [&](pi::Builder& x) { return pi::BufferIndexingPass::runPass(x, o.buffer); });
}
static bool derivative(const char* n, ui::Builder& b, const Options& o) {
  return step(n, b, [&](ui::Builder& x) { return ui::DerivativePass::runPass(x, o.u.derivativeOptions); },
              [&](pi::Builder& x) { return pi::DerivativePass::runPass(x, o.derivative); });
}
static bool sync(const char* n, ui::Builder& b, const Options& o) {
  return step(n, b, [&](ui::Builder& x) { ui::SyncPass::runPass(x, o.u.syncOptions); },
              [&](pi::Builder& x) { pi::SyncPass::runPass(x, o.sync); });
}

static std::vector<ui::SsaDef> defs(const ui::Builder& b) {
  std::vector<ui::SsaDef> r;
  for (auto i = b.begin(); i != b.end(); ++i) {
    r.push_back(i->getDef());
  }
  return r;
}
/// Overlapping register ranges
static void mutateBindings(ui::Builder& b, Rng& g) {
  for (auto d : defs(b)) {
    auto op = b.getOp(d);
    if (op.getOpCode() == ui::OpCode::eDclSrv || op.getOpCode() == ui::OpCode::eDclSampler) {
      op.setOperand(2, uint32_t(g() % 6)).setOperand(3, uint32_t(1 + g() % 3));
      if (g() & 1) {
        op.setOperand(1, 0u);
      }
      b.rewriteOp(d, op);
    }
  }
}
/// Integer phis of float values, so that the results of resource accesses are cast first
static void mutatePhis(ui::Builder& b, Rng& g) {
  const ui::Type U(ui::ScalarType::eU32), F(ui::ScalarType::eF32);
  for (auto d : defs(b)) {
    auto op = b.getOp(d);
    if (op.getOpCode() != ui::OpCode::ePhi || op.getType() != F || g() % 4 == 0) {
      continue;
    }
    std::vector<ui::SsaDef> uses;
    b.getUses(d, uses);
    for (uint32_t i = 0; i < op.getOperandCount(); i += 2) {
      auto end = ui::SsaDef(op.getOperand(i));
      while (!ui::isBlockTerminator(b.getOp(end).getOpCode())) {
        end = b.getNext(end);
      }
      op.setOperand(i + 1, b.addBefore(end, ui::Op::Cast(U, ui::SsaDef(op.getOperand(i + 1)))));
    }
    b.rewriteOp(d, op.setType(U));
    auto next = d;
    while (b.getOp(next).getOpCode() == ui::OpCode::ePhi) {
      next = b.getNext(next);
    }
    const auto cast = b.addBefore(next, ui::Op::Cast(F, d));
    for (auto use : uses) {
      auto useOp = b.getOp(use);
      for (uint32_t i = 0; i < useOp.getFirstLiteralOperandIndex(); i++) {
        if (ui::SsaDef(useOp.getOperand(i)) == d) {
          useOp.setOperand(i, cast);
        }
      }
      b.rewriteOp(use, useOp);
    }
  }
}
/// Signed or 16-bit indices for switches and comparisons
static void mutateIndices(ui::Builder& b, Rng& g) {
  using O         = ui::OpCode;
  const auto type = g() & 1 ? ui::ScalarType::eI32 : ui::ScalarType::eU16;
  std::map<ui::SsaDef, ui::SsaDef> casts;
  auto constant = [&](ui::SsaDef c) {
    ui::Op op(O::eConstant, type);
    const auto v = uint32_t(b.getOp(c).getOperand(0));
    type == ui::ScalarType::eI32 ? op.addOperand(int32_t(v)) : op.addOperand(uint16_t(v));
    return b.add(op);
  };
  for (auto d : defs(b)) {
    auto op = b.getOp(d);
    if (op.getOpCode() != O::eSwitch && op.getOpCode() != O::eIEq && op.getOpCode() != O::eINe) {
      continue;
    }
    const auto value = ui::SsaDef(op.getOperand(0));
    const bool cmp   = op.getOpCode() != O::eSwitch;
    if (b.getOp(value).getType() != ui::ScalarType::eU32 || b.getOp(value).isDeclarative()
        || (cmp && !b.getOpForOperand(d, 1).isConstant())) {
      continue;
    }
    if (!casts[value]) {
      auto next = b.getNext(value);
      while (b.getOp(next).getOpCode() == O::ePhi) {
        next = b.getNext(next);
      }
      casts[value] = b.addBefore(next, type == ui::ScalarType::eI32 ? ui::Op::Cast(type, value) : ui::Op::ConvertItoI(type, value));
    }
    op.setOperand(0, casts[value]);
    for (uint32_t i = cmp ? 1 : 2; i < (cmp ? 2 : op.getOperandCount()); i += 2) {
      op.setOperand(i, constant(ui::SsaDef(op.getOperand(i))));
    }
    b.rewriteOp(d, op);
  }
}
/// Derivatives and implicit derivatives anywhere
static void mutateDerivatives(ui::Builder& b, Rng& g) {
  using O = ui::OpCode;
  ui::SsaDef lastFloat;
  for (auto d : defs(b)) {
    auto op = b.getOp(d);
    if (op.getOpCode() == O::eLabel) {
      lastFloat = ui::SsaDef();
    }
    if (op.getOpCode() == O::eDclUav && g() & 1) {
      b.rewriteOp(d, op.setOperand(5, ui::UavFlags(op.getOperand(5)) | ui::UavFlag::eReadOnly));
      continue;
    }
    if (op.getOpCode() == O::eInputLoad && b.getOpForOperand(d, 0).getOpCode() == O::eDclInput && g() % 4 == 0) {
      b.rewriteOp(d, ui::Op::InterpolateAtCentroid(op.getType(), ui::SsaDef(op.getOperand(0)), ui::SsaDef(op.getOperand(1))));
      continue;
    }
    if (op.getOpCode() == O::eImageSample && g() % 4) {
      const bool bias  = ui::SsaDef(op.getOperand(6)) || (g() & 1 && lastFloat);
      const auto coord = b.getOpForOperand(d, 3);
      if (lastFloat && g() % 4 == 0) {
        op.setOperand(3, lastFloat);
      } else if (g() % 3 == 0) {
        const ui::Type U(ui::BasicType(ui::ScalarType::eU32, coord.getType().getBaseType(0).getVectorSize()));
        op.setOperand(3, b.addBefore(d, ui::Op::Cast(coord.getType(), b.addBefore(d, ui::Op::Cast(U, coord.getDef())))));
      }
      op.setOperand(5, ui::SsaDef()).setOperand(8, ui::SsaDef()).setOperand(9, ui::SsaDef());
      if (bias && lastFloat) {
        op.setOperand(6, lastFloat);
      }
      b.rewriteOp(d, op);
      if (g() % 4 == 0) {
        b.addBefore(d, ui::Op::Drain(ui::Type(ui::ScalarType::eF32, 2),
                                     b.addBefore(d, ui::Op::ImageComputeLod(ui::Type(ui::ScalarType::eF32, 2), ui::SsaDef(op.getOperand(0)),
                                                                            ui::SsaDef(op.getOperand(1)), ui::SsaDef(op.getOperand(3))))));
      }
      continue;
    }
    if ((op.getOpCode() == O::eFAdd || op.getOpCode() == O::eFMul || op.getOpCode() == O::eFMin || op.getOpCode() == O::eFMad)
        && op.getType() == ui::ScalarType::eF32) {
      if (g() % 5 == 0) {
        const auto k   = g() % 2;
        const auto arg = ui::SsaDef(op.getOperand(k));
        const auto m   = ui::DerivativeMode(g() % 3);
        if (g() % 4 == 0) {
          b.setOpFlags(arg, ui::OpFlags(ui::OpFlag::eNoNan) | ui::OpFlag::eNoInf);
        }
        op.setOperand(k, b.addBefore(d, g() & 1 ? ui::Op::DerivX(op.getType(), arg, m) : ui::Op::DerivY(op.getType(), arg, m)));
        b.rewriteOp(d, op);
      }
      lastFloat = d;
    }
  }
}
/// Atomics that are really loads or stores, rasterizer-ordered views, fewer barriers
static void mutateSync(ui::Builder& b, Rng& g) {
  using O = ui::OpCode;
  const bool ps = stageOf(b) == ui::ShaderStage::ePixel;
  for (auto d : defs(b)) {
    auto op = b.getOp(d);
    switch (op.getOpCode()) {
      case O::eDclUav: {
        auto flags = ui::UavFlags(op.getOperand(5));
        if (g() % 4 == 0) {
          flags |= ps ? ui::UavFlag::eRasterizerOrdered : ui::UavFlag::eCoherent;
        }
        if (g() % 8 == 0) {
          flags |= g() & 1 ? ui::UavFlag::eReadOnly : ui::UavFlag::eWriteOnly;
        }
        b.rewriteOp(d, op.setOperand(5, flags));
        break;
      }
      case O::eBarrier:
        if (g() & 1) {
          b.remove(d);
        } else if (g() % 4 == 0) {
          b.rewriteOp(d, op.setOperand(2, ui::MemoryTypeFlags(uint8_t(g() % 4))));
        }
        break;
      case O::eLdsAtomic:
      case O::eBufferAtomic:
      case O::eImageAtomic: {
        const uint32_t arg  = op.getOpCode() == O::eImageAtomic ? 3 : 2;
        const auto&    argOp = b.getOpForOperand(d, arg);
        if (!argOp || !argOp.getType().isScalarType() || g() % 4 == 0) {
          break;
        }
        const auto type = argOp.getType();
        const auto kind = ui::AtomicOp(2 + g() % 12);
        ui::SsaDef value(op.getOperand(arg));
        if (g() % 3) {
          value = b.makeConstantZero(type);
        }
        if (kind == ui::AtomicOp::eCompareExchange) {
          const auto other = g() & 1 ? value : ui::SsaDef(op.getOperand(arg));
          value = b.addBefore(d, ui::Op::CompositeConstruct(ui::Type(type.getBaseType(0).getBaseType(), 2), value, other));
        }
        op.setOperand(arg, value).setOperand(op.getFirstLiteralOperandIndex(), kind);
        b.rewriteOp(d, op);
        break;
      }
      default: break;
    }
  }
}
template <class M, class F> void variant(const ui::Builder& b, Rng& g, M mutator, F run) {
  const Bytes B = ser(b);
  guarded([&] {
    ui::Builder c = loadU(B);
    mutator(c, g);
    run(c);
  });
}

/// As upstream's legalizeIr
static void legalize(const std::string& name, const Bytes& input, uint32_t seed) {
  G_name        = name + " options " + std::to_string(seed);
  G_pass        = "legalizeIr";
  ui::Builder b = loadU(input);
  const auto  o = makeOptions(seed);
  Rng         g(seed * 7919 + input.size());
  const auto& c = o.u;
  using namespace ::dxbc_spv::ir;
  ConvertControlFlowPass::runPass(b);
  CleanupControlFlowPass::runPass(b);
  FunctionCleanupPass::runResolveSharedTempPass(b);
  SsaConstructionPass::runPass(b);
  LowerMin16Pass::runPass(b, c.min16Options);
  ScalarizePass::runPass(b, c.scalarizeOptions);
  while (LowerConsumePass::runResolveCastChainsPass(b) | ScalarizePass::runResolveRedundantCompositesPass(b)) {
  }
  if (CleanupScratchPass::runPass(b, c.scratchOptions)) {
    while (ScalarizePass::runResolveRedundantCompositesPass(b) | LowerConsumePass::runResolveCastChainsPass(b)) {
    }
  }
  PropagateTypesPass::runPass(b);
  PropagateResourceTypesPass::runPass(b, c.resourceOptions);
  ConvertBufferKindPass::runPass(b, c.bufferOptions);
  RemoveUnusedPass::runPass(b);
  LowerConsumePass::runLowerConsumePass(b);
  ArithmeticPass::runPropagateInvariancePass(b);
  ArithmeticPass::runEarlyLoweringPasses(b, c.arithmeticOptions);
  const bool ps          = stageOf(b) == ShaderStage::ePixel;
  bool       derivatives = false;
  while (true) {
    bool progress = EvalCompileTimePass::runPass(b, true);
    progress |= ArithmeticPass::runPass(b, c.arithmeticOptions);
    progress |= ConditionPass::runPass(b);
    progress |= CsePass::runPass(b, c.cseOptions);
    progress |= CleanupControlFlowPass::runPass(b);
    progress |= SsaConstructionPass::runResolveTrivialPhiPass(b);
    if (!progress && !std::exchange(derivatives, true)) {
      SsaConstructionPass::runInsertExitPhiPass(b);
      progress |= EvalCompileTimePass::runPass(b, false);
      variant(b, g, mutateBindings, [&](ui::Builder& x) {
        step("descriptor_indexing (deduplicate)", x,
             [&](ui::Builder& y) { return DescriptorIndexingPass::runDeduplicateBindingPass(y, c.descriptorIndexing); },
             [&](pi::Builder& y) { return pi::DescriptorIndexingPass::runDeduplicateBindingPass(y, o.descriptor); });
      });
      variant(b, g, mutateBindings, [&](ui::Builder& x) { descriptorIndexing("descriptor_indexing (random registers)", x, o); });
      variant(b, g, mutatePhis, [&](ui::Builder& x) { descriptorIndexing("descriptor_indexing (integer phis)", x, o); });
      variant(b, g, mutateIndices, [&](ui::Builder& x) {
        descriptorIndexing("descriptor_indexing (other index types)", x, o);
        bufferIndexing("buffer_indexing (other index types)", x, o);
      });
      progress |= descriptorIndexing("descriptor_indexing", b, o);
      progress |= bufferIndexing("buffer_indexing", b, o);
      if (ps) {
        for (int i = 0; i < 3; i++) {
          variant(b, g, mutateDerivatives, [&](ui::Builder& x) { derivative("derivative (random derivatives)", x, o); });
        }
      }
      while (derivative("derivative", b, o)) {
        progress = true;
        if (!CsePass::runPass(b, c.cseOptions)) {
          break;
        }
      }
      SsaConstructionPass::runResolveTrivialPhiPass(b);
    }
    if (!progress) {
      break;
    }
    RemoveUnusedPass::runPass(b);
  }
  ArithmeticPass::runLateLoweringPasses(b, c.arithmeticOptions);
  RemoveUnusedPass::runPass(b);
  while (FunctionCleanupPass::runRemoveParameterPass(b)) {
  }
  RemoveUnusedPass::runPass(b);
  RemoveUnusedPass::runRemoveUnusedFloatModePass(b);
  for (int i = 0; i < 3; i++) {
    variant(b, g, mutateSync, [&](ui::Builder& x) { sync("sync (random changes)", x, o); });
  }
  sync("sync", b, o);
  const Bytes finished = ser(b);
  for (int i = 0; i < 4; i++) {
    getCode(name + " linkage " + std::to_string(i), finished, g, i > 0);
  }
}

static bool frontEnd(ui::Builder& b, const std::string& name, const Bytes& code) {
  G_name = name;
  if (code.size() > 4 && !std::memcmp(code.data(), "DXBC", 4)) {
    u::dxbc::Converter::Options o;
    o.includeDebugNames = code.size() & 4;
    o.name              = "shader";
    auto r              = u::dxbc::compileShaderToIr(code.data(), code.size(), o);
    if (!r) {
      return false;
    }
    b = std::move(*r);
    return true;
  }
  u::sm3::Converter::Options o;
  o.includeDebugNames  = code.size() & 4;
  o.fastFloatEmulation = code.size() & 8;
  o.name               = "shader";
  u::sm3::Converter converter(u::util::ByteReader(code.data(), code.size()), o);
  return converter.convertShader(b);
}

/// usage: diff_passes_c <option sets> <name filter or -> <corpus folders...>
int main(int argc, char** argv) {
  for (int type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
    _CrtSetReportMode(type, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
  }
  _set_error_mode(_OUT_TO_STDERR);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  std::signal(SIGABRT, [](int) {
    std::cerr << "ABORT in " << G_pass << " on " << G_name << "\n";
    std::_Exit(3);
  });
  std::signal(SIGSEGV, [](int) {
    std::cerr << "CRASH in " << G_pass << " on " << G_name << "\n";
    std::_Exit(3);
  });
  const uint32_t    sets   = argc > 1 ? std::atoi(argv[1]) : 3;
  const std::string filter = argc > 2 && std::string(argv[2]) != "-" ? argv[2] : "";
  uint64_t          shaders = 0, failed = 0;

  for (uint32_t b = 0; b < 48u; b++) {
    for (uint32_t s = 0; s < 64; s++) {
      const uint32_t x = s & 7 ? 1u << ((s & 7) - 1) : 0, y = s >> 3 ? 1u << ((s >> 3) - 1) : 0;
      query(ui::IoMap::builtInIsGenerated(ui::BuiltIn(b), ui::ShaderStage(x), ui::ShaderStage(y))
              == pi::IoMap::builtInIsGenerated(pi::BuiltIn(b), pi::ShaderStage(x), pi::ShaderStage(y)),
            "builtInIsGenerated");
    }
  }
#define T(name) guarded([] { u::hooked_tests::test_pass_lower_io_##name(); })
  T(xfb_simple), T(xfb_partial), T(xfb_multi_stream), T(xfb_multi_stream_with_raster), T(xfb_multi_stream_raster_only);
  T(patch_constant_locations_hs), T(patch_constant_locations_ds), T(rewrite_gs_primitive_type), T(mismatch_vs_basic);
  T(mismatch_vs_missing_input), T(mismatch_hs_basic), T(mismatch_hs_missing_input), T(mismatch_ds_basic);
  T(mismatch_ds_missing_input), T(mismatch_ds_straddle_input), T(mismatch_gs_basic), T(mismatch_gs_missing_input);
  T(mismatch_gs_partial_input), T(mismatch_gs_straddle), T(mismatch_ps_basic), T(mismatch_ps_missing_input);
  T(mismatch_ps_partial_input), T(mismatch_ps_missing_builtin), T(mismatch_ps_straddle), T(mismatch_ps_clip_distance_small);
  T(mismatch_ps_clip_distance_large), T(enable_flat_shading), T(enable_sample_shading), T(swizzle_rt);

  auto run = [&](const std::string& name, const Bytes& ir) {
    G_module = ++shaders;
    Rng g(shaders);
    guarded([&] { rawIo(name, ir, g); });
    for (uint32_t i = 0; i < sets; i++) {
      guarded([&] { legalize(name, ir, i ? uint32_t(shaders * 16 + i) : 0u); });
      // Test shaders are not always in the form that legalizeIr expects, but work for lower_io
      guarded([&] { getCode(name + " raw", ir, g, i & 1); });
    }
  };
  for (auto cat : {"lowering", "spirv", "passes"}) {
    for (auto& t : u::test_api::enumerateTestsInCategory(cat, nullptr)) {
      const auto name = t.category + "/" + t.name;
      if (name.find(filter) != std::string::npos) {
        run(name, ser(t.builder));
      }
    }
  }
  std::cerr << shaders << " test shaders\n";
  for (int a = 3; a < argc; a++) {
    for (auto& e : std::filesystem::directory_iterator(argv[a])) {
      const auto name = e.path().filename().string();
      if (e.path().extension() != ".bin" || name.find(filter) == std::string::npos) {
        continue;
      }
      std::ifstream f(e.path(), std::ios::binary);
      Bytes         code((std::istreambuf_iterator<char>(f)), {});
      ui::Builder   b;
      if (guarded([&] { G_pass = "front end"; if (!frontEnd(b, name, code)) { throw std::runtime_error("rejected"); } })) {
        run(name, ser(b));
      } else {
        failed++;
      }
    }
  }
  uint64_t bad = G_badQueries, total = G_queries;
  for (auto& [k, v] : R) {
    std::cout << k << ": " << v.runs << " comparisons on " << v.modules.size() << " modules, " << v.changed << " changed by the pass, " << v.bad << " mismatches\n";
    bad += v.bad;
    total += v.runs;
  }
  std::cout << "IoMap, IoLocation and queries: " << G_queries << " comparisons, " << G_badQueries << " mismatches\n";
  for (auto& [k, v] : G_rejected) {
    std::cout << "rejected by upstream: " << v << " x " << k << "\n";
  }
  std::cout << shaders << " shaders, " << failed << " rejected by the front end, " << total << " comparisons, " << bad << " mismatches\n";
  return bad != 0;
}
