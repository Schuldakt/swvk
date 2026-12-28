/// @file driver_passes_a.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares the passes that prepare a shader with upstream. Built by run_passes_a.sh only,
///        and not linted.
/// @version 0.1
/// @date 2026-12-25
///
/// Every shader goes through upstream's legalizeIr. Before each pass that is ported, the current
/// module is serialized, upstream's pass and the port each run on a copy of it, and the results and
/// return values have to be equal. The next pass gets upstream's result.

#include <core/config>
#include <crtdbg.h>
#include <csetjmp>
#include <csignal>
#include <cstdlib>
#include <dxbc-spirv/dxbc/dxbc_api.h>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/disasm.hxx>
#include <dxbc-spirv/ir/ir_disasm.h>
#include <dxbc-spirv/ir/ir_legalize.h>
#include <dxbc-spirv/ir/ir_serialize.h>
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/sm3/sm3_converter.h>
#include <dxbc-spirv/tests/api/test_api.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <log/log.hxx>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <type_traits>
#if __has_include(<dxbc-spirv/ir/passes/cfg_convert.hxx>)
#include <dxbc-spirv/ir/passes/cfg_convert.hxx>
#define P_CFG_CONVERT 1
#endif
#if __has_include(<dxbc-spirv/ir/passes/cfg_cleanup.hxx>)
#include <dxbc-spirv/ir/passes/cfg_cleanup.hxx>
#define P_CFG_CLEANUP 1
#endif
#if __has_include(<dxbc-spirv/ir/passes/function.hxx>)
#include <dxbc-spirv/ir/passes/function.hxx>
#define P_FUNCTION 1
#endif
#if __has_include(<dxbc-spirv/ir/passes/ssa.hxx>)
#include <dxbc-spirv/ir/passes/ssa.hxx>
#define P_SSA 1
#endif
#if __has_include(<dxbc-spirv/ir/passes/lower_min16.hxx>)
#include <dxbc-spirv/ir/passes/lower_min16.hxx>
#define P_MIN16 1
#endif
#if __has_include(<dxbc-spirv/ir/passes/scalarize.hxx>)
#include <dxbc-spirv/ir/passes/scalarize.hxx>
#define P_SCALARIZE 1
#endif
#if __has_include(<dxbc-spirv/ir/passes/lower_consume.hxx>)
#include <dxbc-spirv/ir/passes/lower_consume.hxx>
#define P_CONSUME 1
#endif
#if __has_include(<dxbc-spirv/ir/passes/scratch.hxx>)
#include <dxbc-spirv/ir/passes/scratch.hxx>
#define P_SCRATCH 1
#endif
#if __has_include(<dxbc-spirv/ir/passes/propagate_types.hxx>)
#include <dxbc-spirv/ir/passes/propagate_types.hxx>
#define P_TYPES 1
#endif
#if __has_include(<dxbc-spirv/ir/passes/propagate_resource_types.hxx>)
#include <dxbc-spirv/ir/passes/propagate_resource_types.hxx>
#define P_RESTYPES 1
#endif
#if __has_include(<dxbc-spirv/ir/passes/buffer_kind.hxx>)
#include <dxbc-spirv/ir/passes/buffer_kind.hxx>
#define P_KIND 1
#endif
#if __has_include(<dxbc-spirv/ir/passes/remove_unused.hxx>)
#include <dxbc-spirv/ir/passes/remove_unused.hxx>
#define P_UNUSED 1
#endif
namespace u  = ::dxbc_spv;
namespace ui = ::dxbc_spv::ir;
namespace pi = dakt::swvk::dxbc_spv::ir;
namespace dakt::swvk {
Logger Logger::instance(std::string_view{});
}
using Bytes = std::vector<uint8_t>;
struct Count {
    uint64_t runs = 0, changed = 0, bad = 0;
};
static std::map<std::string, Count> R;
static std::string                  G_name, G_pass;
static jmp_buf                      G_skip;
static std::map<std::string, int>   G_rejected;

/// Upstream asserts on some of its own test shaders, which are not in the form that legalizeIr
/// expects. Those are left out from that point on. An assert of the port ends the program.
static void crash(int signal) {
  if (signal == SIGABRT && !G_pass.starts_with("port ")) {
    G_rejected[G_pass]++;
    std::signal(SIGABRT, crash);
    std::longjmp(G_skip, 1);
  }
  std::cerr << "ABORT in " << G_pass << " on " << G_name << "\n";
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
    std::cerr << "upstream deserialize fails " << G_name << " " << G_pass << "\n";
    abort();
  }
  return b;
}

static void report(const ui::Builder& u, const pi::Builder& p) {
  auto               x = ui::Disassembler(u, {}).disassemble();
  auto               y = pi::Disassembler(p, {}).disassemble();
  std::istringstream a(x), b(y);
  std::string        l, m;
  int                n = 0;
  while (std::getline(a, l) && std::getline(b, m) && n < 4) {
    if (l != m) {
      std::cerr << " U " << l << "\n P " << m << "\n";
      n++;
    }
  }
}

/// Runs both versions of a pass. They return nothing or a bool.
template <class U, class P> bool step(const char* pass, ui::Builder& ub, U uf, P pf) {
  G_pass  = pass;
  Bytes B = ser(ub);
  ub      = loadU(B);
  pi::Builder      pb;
  pi::Deserializer pd(B);
  if (!pd.deserialize(pb)) {
    std::cerr << "port deserialize fails\n";
    abort();
  }
  bool ur = false, pr = false;
  G_pass = std::string("upstream ") + pass;
  if constexpr (std::is_same_v<decltype(uf(ub)), bool>) {
    ur = uf(ub);
  } else {
    uf(ub);
  }
  G_pass = std::string("port ") + pass;
  if constexpr (std::is_same_v<decltype(pf(pb)), bool>) {
    pr = pf(pb);
  } else {
    pf(pb);
  }
  G_pass  = "comparison";
  auto& r = R[pass];
  Bytes S = ser(ub);
  r.runs++;
  r.changed += S != B;
  if (S != ser(pb) || ur != pr) {
    if (r.bad++ < 3) {
      std::cerr << "MISMATCH " << pass << " " << G_name << " returns " << ur << " " << pr << "\n";
      report(ub, pb);
    }
  }
  return ur;
}
#define UP(expr) [&](ui::Builder& b) { return ui::expr; }
#define PORT(expr) [&](pi::Builder& b) { return pi::expr; }
#define ONLY(expr) (G_pass = #expr, ui::expr)

struct Options {
    ui::CompileOptions u;
#ifdef P_MIN16
    pi::LowerMin16Pass::Options min16;
#endif
#ifdef P_SCALARIZE
    pi::ScalarizePass::Options scalarize;
#endif
#ifdef P_SCRATCH
    pi::CleanupScratchPass::Options scratch;
#endif
#ifdef P_RESTYPES
    pi::PropagateResourceTypesPass::Options resource;
#endif
#ifdef P_KIND
    pi::ConvertBufferKindPass::Options kind;
#endif
};
static Options makeOptions(uint32_t seed) {
  Options         o;
  std::mt19937_64 g(seed);
  auto            flip = [&](bool& b) { b = seed ? g() & 1 : b; };
  auto&           m    = o.u.min16Options;
  flip(m.enableFloat16);
  flip(m.enableInt16);
  flip(o.u.scalarizeOptions.subDwordVectors);
  auto& s = o.u.scratchOptions;
  flip(s.enableBoundChecking);
  flip(s.resolveCbvCopy);
  flip(s.resolveLdsCopy);
  flip(s.unpackConstantIndexedArrays);
  flip(s.unpackSmallArrays);
  if (seed) {
    s.maxUnpackedDynamicLoadArraySize  = 1u << (g() % 6);
    s.maxUnpackedDynamicStoreArraySize = 1u << (g() % 5);
    s.maxUnpackedConstantArraySize     = 1u << (g() % 6);
  }
  auto& t = o.u.resourceOptions;
  flip(t.allowSubDwordScratchAndLds);
  flip(t.flattenLds);
  flip(t.flattenScratch);
  flip(t.structuredCbv);
  flip(t.structuredSrvUav);
  auto& k = o.u.bufferOptions;
  flip(k.useTypedForRaw);
  flip(k.useTypedForStructured);
  flip(k.useTypedForSparseFeedback);
  flip(k.useRawForTypedAtomic);
  flip(k.forceFormatForTypedUavRead);
  if (seed) {
    k.minStructureAlignment = (g() % 3) * 8;
  }
#ifdef P_MIN16
  o.min16 = {.enableFloat16 = m.enableFloat16, .enableInt16 = m.enableInt16};
#endif
#ifdef P_SCALARIZE
  o.scalarize = {.subDwordVectors = o.u.scalarizeOptions.subDwordVectors};
#endif
#ifdef P_SCRATCH
  o.scratch = {.enableBoundChecking              = s.enableBoundChecking,
               .resolveCbvCopy                   = s.resolveCbvCopy,
               .resolveLdsCopy                   = s.resolveLdsCopy,
               .unpackConstantIndexedArrays      = s.unpackConstantIndexedArrays,
               .unpackSmallArrays                = s.unpackSmallArrays,
               .maxUnpackedDynamicLoadArraySize  = s.maxUnpackedDynamicLoadArraySize,
               .maxUnpackedDynamicStoreArraySize = s.maxUnpackedDynamicStoreArraySize,
               .maxUnpackedConstantArraySize     = s.maxUnpackedConstantArraySize};
#endif
#ifdef P_RESTYPES
  o.resource = {.allowSubDwordScratchAndLds = t.allowSubDwordScratchAndLds,
                .flattenLds                 = t.flattenLds,
                .flattenScratch             = t.flattenScratch,
                .structuredCbv              = t.structuredCbv,
                .structuredSrvUav           = t.structuredSrvUav};
#endif
#ifdef P_KIND
  o.kind = {.useTypedForRaw             = k.useTypedForRaw,
            .useTypedForStructured      = k.useTypedForStructured,
            .useTypedForSparseFeedback  = k.useTypedForSparseFeedback,
            .useRawForTypedAtomic       = k.useRawForTypedAtomic,
            .forceFormatForTypedUavRead = k.forceFormatForTypedUavRead,
            .minStructureAlignment      = k.minStructureAlignment};
#endif
  return o;
}

static void convertCf(ui::Builder& b) {
#ifdef P_CFG_CONVERT
  step("cfg_convert",
       b,
       UP(ConvertControlFlowPass::runPass(b)),
       PORT(ConvertControlFlowPass::runPass(b)));
#else
  ONLY(ConvertControlFlowPass::runPass(b));
#endif
}
static bool cleanupCf(ui::Builder& b) {
#ifdef P_CFG_CLEANUP
  return step("cfg_cleanup",
              b,
              UP(CleanupControlFlowPass::runPass(b)),
              PORT(CleanupControlFlowPass::runPass(b)));
#else
  return ONLY(CleanupControlFlowPass::runPass(b));
#endif
}
static void sharedTemps(ui::Builder& b) {
#ifdef P_FUNCTION
  step("function (shared temps)",
       b,
       UP(FunctionCleanupPass::runResolveSharedTempPass(b)),
       PORT(FunctionCleanupPass::runResolveSharedTempPass(b)));
#else
  ONLY(FunctionCleanupPass::runResolveSharedTempPass(b));
#endif
}
static bool removeParams(ui::Builder& b) {
#ifdef P_FUNCTION
  return step("function (parameters)",
              b,
              UP(FunctionCleanupPass::runRemoveParameterPass(b)),
              PORT(FunctionCleanupPass::runRemoveParameterPass(b)));
#else
  return ONLY(FunctionCleanupPass::runRemoveParameterPass(b));
#endif
}
static void ssa(ui::Builder& b) {
#ifdef P_SSA
  step(
    "ssa", b, UP(SsaConstructionPass::runPass(b)), PORT(SsaConstructionPass::runPass(b)));
#else
  ONLY(SsaConstructionPass::runPass(b));
#endif
}
static bool trivialPhi(ui::Builder& b) {
#ifdef P_SSA
  return step("ssa (trivial phi)",
              b,
              UP(SsaConstructionPass::runResolveTrivialPhiPass(b)),
              PORT(SsaConstructionPass::runResolveTrivialPhiPass(b)));
#else
  return ONLY(SsaConstructionPass::runResolveTrivialPhiPass(b));
#endif
}
static void exitPhi(ui::Builder& b) {
#ifdef P_SSA
  step("ssa (exit phi)",
       b,
       UP(SsaConstructionPass::runInsertExitPhiPass(b)),
       PORT(SsaConstructionPass::runInsertExitPhiPass(b)));
#else
  ONLY(SsaConstructionPass::runInsertExitPhiPass(b));
#endif
}
static bool castChains(ui::Builder& b) {
#ifdef P_CONSUME
  return step("lower_consume (cast chains)",
              b,
              UP(LowerConsumePass::runResolveCastChainsPass(b)),
              PORT(LowerConsumePass::runResolveCastChainsPass(b)));
#else
  return ONLY(LowerConsumePass::runResolveCastChainsPass(b));
#endif
}
static bool composites(ui::Builder& b) {
#ifdef P_SCALARIZE
  return step("scalarize (composites)",
              b,
              UP(ScalarizePass::runResolveRedundantCompositesPass(b)),
              PORT(ScalarizePass::runResolveRedundantCompositesPass(b)));
#else
  return ONLY(ScalarizePass::runResolveRedundantCompositesPass(b));
#endif
}
static void unused(ui::Builder& b) {
#ifdef P_UNUSED
  step(
    "remove_unused", b, UP(RemoveUnusedPass::runPass(b)), PORT(RemoveUnusedPass::runPass(b)));
#else
  ONLY(RemoveUnusedPass::runPass(b));
#endif
}
static void resourceTypes(ui::Builder& b, const Options& o) {
#ifdef P_RESTYPES
  step("propagate_resource_types",
       b,
       UP(PropagateResourceTypesPass::runPass(b, o.u.resourceOptions)),
       PORT(PropagateResourceTypesPass::runPass(b, o.resource)));
#else
  ONLY(PropagateResourceTypesPass::runPass(b, o.u.resourceOptions));
#endif
}
static void bufferKind(ui::Builder& b, const Options& o) {
#ifdef P_KIND
  step("buffer_kind",
       b,
       UP(ConvertBufferKindPass::runPass(b, o.u.bufferOptions)),
       PORT(ConvertBufferKindPass::runPass(b, o.kind)));
#else
  ONLY(ConvertBufferKindPass::runPass(b, o.u.bufferOptions));
#endif
}
static void min16(ui::Builder& b, const Options& o) {
#ifdef P_MIN16
  step("lower_min16",
       b,
       UP(LowerMin16Pass::runPass(b, o.u.min16Options)),
       PORT(LowerMin16Pass::runPass(b, o.min16)));
#else
  ONLY(LowerMin16Pass::runPass(b, o.u.min16Options));
#endif
}
static void scalarize(ui::Builder& b, const Options& o) {
#ifdef P_SCALARIZE
  step("scalarize",
       b,
       UP(ScalarizePass::runPass(b, o.u.scalarizeOptions)),
       PORT(ScalarizePass::runPass(b, o.scalarize)));
#else
  ONLY(ScalarizePass::runPass(b, o.u.scalarizeOptions));
#endif
}
static bool scratch(ui::Builder& b, const Options& o) {
#ifdef P_SCRATCH
  return step("scratch",
              b,
              UP(CleanupScratchPass::runPass(b, o.u.scratchOptions)),
              PORT(CleanupScratchPass::runPass(b, o.scratch)));
#else
  return ONLY(CleanupScratchPass::runPass(b, o.u.scratchOptions));
#endif
}
static void propagateTypes(ui::Builder& b) {
#ifdef P_TYPES
  step("propagate_types",
       b,
       UP(PropagateTypesPass::runPass(b)),
       PORT(PropagateTypesPass::runPass(b)));
#else
  ONLY(PropagateTypesPass::runPass(b));
#endif
}
static void lowerConsume(ui::Builder& b) {
#ifdef P_CONSUME
  step("lower_consume",
       b,
       UP(LowerConsumePass::runLowerConsumePass(b)),
       PORT(LowerConsumePass::runLowerConsumePass(b)));
#else
  ONLY(LowerConsumePass::runLowerConsumePass(b));
#endif
}
static void floatMode(ui::Builder& b) {
#ifdef P_UNUSED
  step("remove_unused (float modes)",
       b,
       UP(RemoveUnusedPass::runRemoveUnusedFloatModePass(b)),
       PORT(RemoveUnusedPass::runRemoveUnusedFloatModePass(b)));
#else
  ONLY(RemoveUnusedPass::runRemoveUnusedFloatModePass(b));
#endif
}

/// As upstream's legalizeIr
static void legalize(const std::string& name, const Bytes& input, uint32_t seed) {
  G_name        = name + " options " + std::to_string(seed);
  ui::Builder b = loadU(input);
  const auto  o = makeOptions(seed);
  convertCf(b);
  cleanupCf(b);
  sharedTemps(b);
  ssa(b);
  min16(b, o);
  scalarize(b, o);
  for (bool progress = true; progress;) {
    progress  = castChains(b);
    progress |= composites(b);
  }
  if (scratch(b, o)) {
    for (bool progress = true; progress;) {
      progress  = composites(b);
      progress |= castChains(b);
    }
  }
  propagateTypes(b);
  resourceTypes(b, o);
  bufferKind(b, o);
  unused(b);
  lowerConsume(b);
  ONLY(ArithmeticPass::runPropagateInvariancePass(b));
  ONLY(ArithmeticPass::runEarlyLoweringPasses(b, o.u.arithmeticOptions));
  bool derivatives = false;
  while (true) {
    bool progress  = false;
    progress      |= ONLY(EvalCompileTimePass::runPass(b, true));
    progress      |= ONLY(ArithmeticPass::runPass(b, o.u.arithmeticOptions));
    progress      |= ONLY(ConditionPass::runPass(b));
    progress      |= ONLY(CsePass::runPass(b, o.u.cseOptions));
    progress      |= cleanupCf(b);
    progress      |= trivialPhi(b);
    if (!progress && !std::exchange(derivatives, true)) {
      exitPhi(b);
      progress |= ONLY(EvalCompileTimePass::runPass(b, false));
      progress |= ONLY(DescriptorIndexingPass::runPass(b, o.u.descriptorIndexing));
      progress |= ONLY(BufferIndexingPass::runPass(b, o.u.bufferIndexing));
      while (ONLY(DerivativePass::runPass(b, o.u.derivativeOptions))) {
        progress = true;
        if (!ONLY(CsePass::runPass(b, o.u.cseOptions))) {
          break;
        }
      }
      trivialPhi(b);
    }
    if (!progress) {
      break;
    }
    unused(b);
  }
  ONLY(ArithmeticPass::runLateLoweringPasses(b, o.u.arithmeticOptions));
  unused(b);
  while (removeParams(b)) {
  }
  unused(b);
  floatMode(b);
}

static std::optional<ui::Builder> frontEnd(const std::string& name, const Bytes& code) {
  G_pass = "front end";
  G_name = name;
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
  o.isSWVP                  = (code.size() & 32) && name.starts_with("vs");
  o.name                    = "shader";
  u::sm3::Converter converter(u::util::ByteReader(code.data(), code.size()), o);
  ui::Builder       b;
  if (!converter.convertShader(b)) {
    return std::nullopt;
  }
  return b;
}

/// @brief Builds a random module with what the shaders of the corpus rarely have: arrays that are
///        copied from constants, constant buffers or shared memory, vector variables, and buffers
///        with sparse feedback or atomics
struct Synthetic {
    using S = ui::SsaDef;
    using T = ui::ScalarType;
    using O = ui::Op;
    ui::Builder     b;
    std::mt19937_64 g;
    S               entry, index, out, lds;
    uint32_t        outputs = 0;

    explicit Synthetic(uint64_t seed) : g(seed) {
      auto f = b.add(O::Function(ui::Type()));
      entry  = b.add(O::EntryPoint(f, ui::ShaderStage::eCompute));
      b.add(O::SetCsWorkgroupSize(entry, 8u, 1u, 1u));
      auto id = b.add(O::DclInputBuiltIn(T::eU32, entry, ui::BuiltIn::eLocalThreadIndex));
      index   = b.add(O::InputLoad(T::eU32, id, S()));
      out     = descriptor(uav(ui::Type(T::eUnknown).addArrayDimension(0u), 0u, ui::ResourceKind::eBufferRaw, {}), T::eUav);
      for (uint32_t i = 0, n = 1 + r(3); i < n; i++) {
        switch (r(5)) {
          case 0:
          case 1: array(); break;
          case 2: variable(); break;
          case 3: buffer(); break;
          default: shared();
        }
      }
      b.add(O::Return());
      b.add(O::FunctionEnd());
    }

    uint32_t r(uint32_t n) { return uint32_t(g() % n); }
    S        c(uint32_t v) { return b.makeConstant(v); }
    template <class... A> T any(A... a) { T t[] = {a...}; return t[r(sizeof...(a))]; }
    S uav(const ui::Type& t, uint32_t slot, ui::ResourceKind k, ui::UavFlags f) {
      return b.add(O::DclUav(t, entry, 0u, slot, 1u, k, f));
    }
    S descriptor(S dcl, T t) { return b.add(O::DescriptorLoad(t, dcl, c(0u))); }
    S consume(S v, ui::BasicType t) {
      if (b.getOp(v).getType() == t) { return v; }
      return b.add(O::ConsumeAs(t, v));
    }
    S extract(S v, uint32_t i) {
      auto t = b.getOp(v).getType().getBaseType(0u);
      return t.isScalar() ? v : b.add(O::CompositeExtract(t.getBaseType(), v, c(i)));
    }
    /// Stores every component of a value in the output buffer
    void sink(S v) {
      auto t = b.getOp(v).getType().getBaseType(0u);
      auto k = any(T::eF32, T::eU32, T::eI32);
      if (r(3) == 0 && t.isVector()) { v = consume(v, ui::BasicType(k, t.getVectorSize())); }
      for (uint32_t i = 0; i < t.getVectorSize(); i++) {
        auto x = extract(v, i);
        if (r(2)) { x = consume(x, ui::BasicType(k)); }
        b.add(O::BufferStore(out, c(outputs++), consume(x, ui::BasicType(T::eUnknown)), 4u));
      }
    }
    /// A dynamic or constant index
    S idx(uint32_t n) {
      switch (r(5)) {
        case 0: return c(r(n));
        case 1: return b.add(O::IAnd(T::eU32, index, c(n - 1)));
        case 2: return b.add(O::IAdd(T::eU32, index, c(r(n))));
        default: return index;
      }
    }
    /// Address of a component. Constants are not always put together
    S addr(S i, uint32_t k) {
      if (b.getOp(i).isConstant() && r(4)) { return b.makeConstant(uint32_t(b.getOp(i).getOperand(0u)), k); }
      return b.add(O::CompositeConstruct(ui::BasicType(T::eU32, 2u), i, c(k)));
    }
    S sharedVar() {
      if (!lds) { lds = b.add(O::DclLds(ui::Type(T::eUnknown, 4u).addArrayDimension(48u), entry)); }
      return lds;
    }
    void clobber() {
      auto store = [&] {
        if (r(2)) {
          b.add(O::Barrier(ui::Scope::eWorkgroup, ui::Scope::eWorkgroup, ui::MemoryType::eLds));
        } else {
          b.add(O::LdsStore(sharedVar(), addr(idx(48), r(4)), consume(index, ui::BasicType(T::eUnknown))));
        }
      };
      if (r(2)) { conditional(store); } else { store(); }
    }
    template <class F> void conditional(const F& f) {
      auto cond = b.add(O::ULt(T::eBool, index, c(r(8))));
      auto i    = b.add(O::ScopedIf(S(), cond));
      f();
      auto e    = b.add(O::ScopedEndIf(i));
      b.rewriteOp(i, O::ScopedIf(e, cond));
    }

    void array() {
      const uint32_t n = r(6) ? 1 + r(9) : 1 + r(40), w = 1 + r(4), mode = r(5);
      const T        t = any(T::eUnknown, T::eUnknown, T::eF32, T::eU32);
      ui::BasicType  vec(t, w);
      auto a = b.add(O::DclScratch(ui::Type(vec).addArrayDimension(n), entry));
      if (r(2)) { b.add(O::DebugName(a, "arr")); }
      const uint32_t first = r(3) ? 0 : r(n), base = r(8), comp = r(5 - w), stride = r(12) ? 1 : 2;
      const bool     whole = r(2), cbVec = r(6), dynamic = r(8) == 0;
      S cb, cbd;
      if (mode == 1) {
        cb  = b.add(O::DclCbv(ui::Type(any(T::eUnknown, T::eF32), 4u).addArrayDimension(r(10) ? 64u : 0u), entry, 0u, 1u + outputs, 1u));
        cbd = descriptor(cb, T::eCbv);
      }
      auto cbt = cb ? b.getOp(cb).getType().getBaseType(0u).getBaseType() : t;
      const uint32_t repeat = 1 + r(4);
      for (uint32_t i = first; i < n; i++) {
        if (r(30) == 0) { continue; }
        u::util::small_vector<S, 4u> v;
        S load;
        if (mode == 1) {
          auto pos = dynamic ? b.add(O::IAdd(T::eU32, r(2) ? index : c(base), r(2) ? index : c(base + i))) : c(base + i * stride);
          if (cbVec) { load = b.add(O::BufferLoad(ui::BasicType(cbt, 4u), cbd, pos, 16u)); }
          for (uint32_t k = 0; k < w; k++) {
            v.push_back(cbVec ? extract(load, comp + k) : b.add(O::BufferLoad(cbt, cbd, addr(pos, comp + k), 4u)));
          }
        } else if (mode == 2) {
          if (whole && w > 1) { load = b.add(O::LdsLoad(ui::BasicType(T::eUnknown, 4u), sharedVar(), c(i))); }
          for (uint32_t k = 0; k < w; k++) {
            v.push_back(load ? extract(load, comp + k) : b.add(O::LdsLoad(t, sharedVar(), addr(c(i), comp + k))));
          }
          if (r(3) && w == 4 && load) {
            b.add(O::ScratchStore(a, c(i), consume(load, vec)));
            continue;
          }
        } else {
          for (uint32_t k = 0; k < w; k++) {
            auto x = r(5) ? (i / repeat) * 3 + k : 0u;
            if (mode == 3 && r(3) == 0) {
              v.push_back(consume(index, ui::BasicType(t)));
            } else {
              v.push_back(b.add(O(ui::OpCode::eConstant, ui::Type(t)).addOperand(x)));
            }
          }
        }
        const bool conv = mode != 2 || r(40) == 0;
        if (whole && w > 1 && conv) {
          O op(ui::OpCode::eCompositeConstruct, vec);
          bool k = true;
          for (auto x : v) { x = consume(x, ui::BasicType(t)); k = k && b.getOp(x).isConstant(); op.addOperand(x); }
          if (k) {
            op = O(ui::OpCode::eConstant, vec);
            for (auto x : v) { op.addOperand(b.getOp(x).getOperand(0u)); }
          }
          b.add(O::ScratchStore(a, mode == 3 && r(4) == 0 ? idx(n) : c(i), b.add(std::move(op))));
        } else {
          for (uint32_t k = 0; k < w; k++) {
            auto at = mode == 3 && r(6) == 0 ? idx(n) : c(i);
            b.add(O::ScratchStore(a, w > 1 ? addr(at, k) : at, conv ? consume(v[k], ui::BasicType(t)) : v[k]));
          }
        }
      }
      if (r(3) == 0) { clobber(); }
      for (uint32_t i = 0, loads = r(4) ? 1 + r(3) : r(2); i < loads; i++) {
        auto at    = idx(n);
        auto f     = r(12) ? ui::OpFlags() : ui::OpFlags(ui::OpFlag::eInBounds);
        auto count = w > 1 && r(2) ? 1 + r(w) : w;
        auto type  = ui::BasicType(t, count);
        sink(b.add(O::ScratchLoad(type, a, count == w && r(4) ? at : w > 1 ? addr(at, r(w - count + 1)) : at).setFlags(f)));
      }
    }

    /// A variable that a branch changes, which becomes a phi
    void variable() {
      const T       t = any(T::eF32, T::eUnknown, T::eF16, T::eU16, T::eMinF16, T::eU32);
      ui::BasicType vec(t, 1 + r(4));
      auto v     = b.add(O::DclTmp(vec, entry));
      auto value = [&]() -> S {
        const auto  w = vec.getVectorSize();
        if (r(5) == 0) { return b.makeUndef(vec); }
        O op(ui::OpCode::eCompositeConstruct, vec);
        S x;
        for (uint32_t i = 0; i < w; i++) {
          x = r(6) == 0 ? b.makeUndef(t) : consume(b.add(O::IAdd(T::eU32, index, c(i))), ui::BasicType(t));
          op.addOperand(x);
        }
        return w == 1 ? x : b.add(std::move(op));
      };
      b.add(O::TmpStore(v, value()));
      for (uint32_t i = 0, n = 1 + r(2); i < n; i++) {
        conditional([&] {
          auto x = b.add(O::TmpLoad(vec, v));
          b.add(O::TmpStore(v, r(2) || !ui::Type(vec).getBaseType(0u).isFloatType() ? value() : b.add(O::FAdd(vec, x, x))));
        });
      }
      sink(b.add(O::TmpLoad(vec, v)));
    }

    /// Buffers of all kinds, with sparse feedback, vectors at odd offsets and atomics
    void buffer() {
      const uint32_t kind = r(3), slot = 1 + outputs, stride = 1 + r(12);
      const bool     sparse = kind != 2 && r(3) == 0, rw = kind == 2 || r(2);
      ui::Type       type(kind == 2 ? any(T::eU32, T::eI32) : T::eUnknown);
      if (kind == 1) { type.addArrayDimension(stride); }
      if (kind != 2) { type.addArrayDimension(0u); }
      const auto k = kind == 0 ? ui::ResourceKind::eBufferRaw : kind == 1 ? ui::ResourceKind::eBufferStructured : ui::ResourceKind::eBufferTyped;
      const auto fmt = kind == 2 && r(3) ? ui::UavFlags(ui::UavFlag::eFixedFormat) : ui::UavFlags();
      auto dcl   = rw ? uav(type, slot, k, fmt) : b.add(O::DclSrv(type, entry, 0u, slot, 1u, k));
      auto d     = descriptor(dcl, rw ? T::eUav : T::eSrv);
      auto elem  = type.getBaseType(0u).getBaseType();
      const uint32_t size = 1 + r(std::min(4u, stride));
      for (uint32_t i = 0, n = 1 + r(5); i < n; i++) {
        const uint32_t w  = kind == 2 ? 4u : sparse ? size : 1 + r(kind == 1 ? std::min(4u, stride) : 4u);
        auto           at = idx(16);
        if (kind == 1) { at = r(8) ? addr(at, r(stride - w + 1)) : b.add(O::CompositeConstruct(ui::BasicType(T::eU32, 2u), at, index)); }
        ui::BasicType vec(elem, w);
        switch (r(rw ? 5 : 2)) {
          case 0:
          case 1:
            if (sparse) {
              auto x = b.add(O::BufferLoad(ui::Type(T::eU32).addStructMember(vec), d, at, 4u).setFlags(ui::OpFlag::eSparseFeedback));
              auto f = b.add(O::CompositeExtract(T::eU32, x, c(0u)));
              if (r(2)) {
                sink(b.add(O::CompositeExtract(vec, x, c(1u))));
              } else if (w > 1) {
                sink(b.add(O::CompositeExtract(elem, x, b.makeConstant(1u, r(w)))));
              }
              sink(b.add(O::Select(T::eU32, b.add(O::CheckSparseAccess(f)), c(1u), c(2u))));
            } else {
              sink(b.add(O::BufferLoad(vec, d, at, kind == 2 ? 0u : 4u)));
            }
            break;
          case 2:
            sink(b.add(O::BufferQuerySize(d)));
            break;
          case 3: {
            O op(ui::OpCode::eCompositeConstruct, vec);
            S x;
            for (uint32_t j = 0; j < w; j++) { op.addOperand(x = consume(index, ui::BasicType(elem))); }
            b.add(O::BufferStore(d, at, w > 1 ? b.add(std::move(op)) : x, kind == 2 ? 0u : 4u));
          } break;
          default: {
            auto t = kind == 2 ? elem : any(T::eU32, T::eI32);
            sink(b.add(O::BufferAtomic(ui::AtomicOp::eAdd, t, d, at, consume(index, ui::BasicType(t)))));
          }
        }
      }
    }

    /// Shared memory with structures, dimensions of one element, and dynamic indices
    void shared() {
      const uint32_t n = r(2) ? 1u : 1 + r(8), m = r(2) ? 1 + r(8) : 0u, w = m ? 1u : 1 + r(4);
      ui::Type       type(ui::BasicType(T::eUnknown, w));
      if (m) { type.addArrayDimension(m); }
      type.addArrayDimension(n);
      auto v = b.add(O::DclLds(type, entry));
      for (uint32_t i = 0, k = 1 + r(6); i < k; i++) {
        S at = r(4) ? c(r(n)) : r(4) ? c(0u) : idx(n);
        if (m) {
          at = r(8) ? addr(at, r(m)) : b.add(O::CompositeConstruct(ui::BasicType(T::eU32, 2u), at, index));
        } else if (w > 1 && r(3)) {
          at = addr(at, r(w));
        }
        const bool    vec = !m && b.getOp(at).getType().isScalarType();
        ui::BasicType t(T::eUnknown, vec ? w : 1u);
        switch (r(5)) {
          case 0:
          case 1: sink(b.add(O::LdsLoad(t, v, at))); break;
          case 2:
            if (!vec || w == 1) { sink(b.add(O::LdsAtomic(ui::AtomicOp::eAdd, T::eU32, v, at, index))); }
            break;
          default:
            if (!vec || w == 1) {
              auto x = r(2) ? index : b.add(O::ConvertItoF(any(T::eF32, T::eF16), index));
              b.add(O::LdsStore(v, at, consume(x, t)));
            }
        }
      }
    }
};

/// usage: diff_passes_a <corpus folder> <option sets> [name filter]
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
  const uint32_t    sets   = argc > 2 ? std::atoi(argv[2]) : 3;
  const std::string filter = argc > 3 ? argv[3] : "";
  uint64_t          shaders = 0, failed = 0;
  auto              run = [&](const std::string& name, const Bytes& ir) {
    shaders++;
    for (uint32_t i = 0; i < sets; i++) {
      if (!setjmp(G_skip)) {
        legalize(name, ir, i ? uint32_t(shaders * 16 + i) : 0u);
      }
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
  const uint64_t tests     = shaders;
  const char*    limit     = std::getenv("SYNTHETIC");
  const uint64_t synthetic = limit ? std::strtoull(limit, nullptr, 10) : 6000;
  for (uint64_t i = 0; i < synthetic && std::string("synthetic").find(filter) != std::string::npos; i++) {
    G_pass = "synthetic module";
    if (!setjmp(G_skip)) {
      Synthetic m(i);
      run("synthetic " + std::to_string(i), ser(m.b));
    }
  }
  const uint64_t built = shaders - tests;
  for (auto& e : std::filesystem::directory_iterator(argv[1])) {
    const auto name = e.path().filename().string();
    if (e.path().extension() != ".bin" || name.find(filter) == std::string::npos) {
      continue;
    }
    std::ifstream f(e.path(), std::ios::binary);
    Bytes         code((std::istreambuf_iterator<char>(f)), {});
    if (auto ir = frontEnd(name, code)) {
      run(name, ser(*ir));
    } else {
      failed++;
    }
  }
  uint64_t bad = 0;
  for (auto& [k, v] : R) {
    std::cout << k << ": " << v.runs << " comparisons, " << v.changed << " changed by the pass, "
              << v.bad << " mismatches\n";
    bad += v.bad;
  }
  for (auto& [k, v] : G_rejected) {
    std::cout << "upstream asserts in " << k << ": " << v << "\n";
  }
  std::cout << shaders << " input modules, each with " << sets << " option sets: " << tests
            << " test shaders, " << built << " synthetic, " << shaders - tests - built
            << " compiled from HLSL (" << failed << " more rejected by the front end)\n";
  return bad != 0;
}
