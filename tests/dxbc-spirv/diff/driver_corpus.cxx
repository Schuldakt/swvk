/// @file driver_corpus.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares the whole translator with upstream on the shaders of SWTOR, and measures it. Built
///        by run_corpus.sh only, and not linted.
/// @version 0.1
/// @date 2026-12-25
///
/// The chain starts with the port's own front end:
///
///   bytecode -> front end -> pass of d3d9_shader.cpp -> legalizeIr -> lower_io -> SPIR-V back end
///
/// The pass of d3d9_shader.cpp replaces the constants and render states of Direct3D 9 with buffers,
/// push data and specialization constants. It is not ported yet, so both sides get what upstream's
/// makes of the output of the port's front end. The pass that assigns bindings, in dxvk_shader_ir.cpp,
/// is left out: tools/port/diff/shader_ir compares the shader objects, which have it.
///
/// The file is compiled twice: with CORPUS_UPSTREAM_HALF it has the parts that need the headers of
/// upstream's Direct3D 9 frontend.

#ifdef CORPUS_UPSTREAM_HALF

#include "d3d9_shader.cpp"

using namespace dxvk;

uint32_t g_fixes = 0;
int      g_steps = 0;
namespace dxvk {
Logger Logger::s_instance("");
}

/// Runs the pass of d3d9_shader.cpp, as D3D9ShaderConverter::convertShader does
void upLowerInputs(dxbc_spv::ir::Builder& b, const void* code, size_t size, bool fast, bool swvp, bool dynamic) {
  D3D9ShaderAnalysis analysis(dxbc_spv::util::ByteReader(code, size), swvp);
  if (!analysis) {
    throw UpstreamAssert{"analysis"};
  }
  D3D9ShaderOptions o             = {};
  o.isSWVP                        = swvp;
  o.d3d9FloatEmulation            = fast ? D3D9FloatEmulation::Enabled : D3D9FloatEmulation::Strict;
  o.forceSamplerTypeSpecConstants = dynamic;
  D3D9ShaderLowerLegacyInputPass(b, o, analysis).run();
}

#else

#include <core/config>
#include <windows.h>
//
#include <algorithm>
#include <crtdbg.h>
#include <csignal>
#include <cstring>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir_builder.h>
#include <dxbc-spirv/ir/ir_disasm.h>
#include <dxbc-spirv/ir/ir_legalize.h>
#include <dxbc-spirv/ir/ir_serialize.h>
#include <dxbc-spirv/ir/legalize.hxx>
#include <dxbc-spirv/ir/passes/arithmetic.hxx>
#include <dxbc-spirv/ir/passes/buffer_indexing.hxx>
#include <dxbc-spirv/ir/passes/buffer_kind.hxx>
#include <dxbc-spirv/ir/passes/cfg_cleanup.hxx>
#include <dxbc-spirv/ir/passes/cfg_convert.hxx>
#include <dxbc-spirv/ir/passes/conditions.hxx>
#include <dxbc-spirv/ir/passes/cse.hxx>
#include <dxbc-spirv/ir/passes/derivative.hxx>
#include <dxbc-spirv/ir/passes/descriptor_indexing.hxx>
#include <dxbc-spirv/ir/passes/eval.hxx>
#include <dxbc-spirv/ir/passes/function.hxx>
#include <dxbc-spirv/ir/passes/ir_pass_lower_io.h>
#include <dxbc-spirv/ir/passes/lower_consume.hxx>
#include <dxbc-spirv/ir/passes/lower_io.hxx>
#include <dxbc-spirv/ir/passes/lower_min16.hxx>
#include <dxbc-spirv/ir/passes/propagate_resource_types.hxx>
#include <dxbc-spirv/ir/passes/propagate_types.hxx>
#include <dxbc-spirv/ir/passes/remove_unused.hxx>
#include <dxbc-spirv/ir/passes/scalarize.hxx>
#include <dxbc-spirv/ir/passes/scratch.hxx>
#include <dxbc-spirv/ir/passes/ssa.hxx>
#include <dxbc-spirv/ir/passes/sync.hxx>
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/sm3/sm3_converter.h>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
#include <dxbc-spirv/spirv/spirv_builder.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <log/log.hxx>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

// ---- Both versions of legalizeIr again, with a hook around every pass ----

namespace observer {
enum class Mode { eChanges, eTime };
static Mode mode = Mode::eTime;

struct Step {
    std::string name;
    uint64_t    calls = 0, changes = 0, ticks = 0;
    bool        changed = false;  ///< In the current shader
};
static std::vector<Step> steps[2];

static int64_t now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}
static size_t addStep(int side, const std::string& name) {
  steps[side].push_back({name});
  return steps[side].size() - 1;
}

static std::vector<uint8_t> state(const dxbc_spv::ir::Builder&) { return {}; }
/// The serialized shader and its IDs
static std::vector<uint8_t> state(const dakt::swvk::dxbc_spv::ir::Builder& b) {
  dakt::swvk::dxbc_spv::ir::Serializer s(b);
  std::vector<uint8_t>                 d(s.computeSerializedSize());
  if (!s.serialize(d)) {
    abort();
  }
  for (auto& op : b) {
    const uint32_t id = op.getDef().getId();
    d.insert(d.end(), {uint8_t(id), uint8_t(id >> 8), uint8_t(id >> 16), uint8_t(id >> 24)});
  }
  return d;
}

template <int Side, class B, class F> static auto observe(size_t index, const B& b, F&& f) {
  steps[Side][index].calls++;
  struct Guard {
      size_t               index;
      const B&             b;
      std::vector<uint8_t> before = mode == Mode::eChanges ? state(b) : std::vector<uint8_t>();
      int64_t              start  = now();
      ~Guard() {
        auto& s = steps[Side][index];
        s.ticks += now() - start;
        if (mode == Mode::eChanges && before != state(b)) {
          s.changes++;
          s.changed = true;
        }
      }
  } guard{index, b};
  return f();
}

template <int Side, class P> struct Pass;
#define SWVK_METHOD(method)                                                                       \
  template <class B, class... A> static auto method(B& b, const A&... a) {                         \
    static const size_t index = addStep(Side, std::string(Name<P>::text) + " " + #method);         \
    return observe<Side>(index, b, [&] { return P::method(b, a...); });                            \
  }
template <class P> struct Name;
template <int Side, class P> struct Pass {
    SWVK_METHOD(runPass)
    SWVK_METHOD(runResolveSharedTempPass)
    SWVK_METHOD(runRemoveParameterPass)
    SWVK_METHOD(runResolveCastChainsPass)
    SWVK_METHOD(runLowerConsumePass)
    SWVK_METHOD(runResolveRedundantCompositesPass)
    SWVK_METHOD(runPropagateInvariancePass)
    SWVK_METHOD(runEarlyLoweringPasses)
    SWVK_METHOD(runLateLoweringPasses)
    SWVK_METHOD(runResolveTrivialPhiPass)
    SWVK_METHOD(runInsertExitPhiPass)
    SWVK_METHOD(runRemoveUnusedFloatModePass)
};
#undef SWVK_METHOD
}

#define SWVK_PASSES(X)                                                                            \
  X(ConvertControlFlowPass, "cfg_convert")                                                         \
  X(CleanupControlFlowPass, "cfg_cleanup")                                                         \
  X(FunctionCleanupPass, "function")                                                               \
  X(SsaConstructionPass, "ssa")                                                                    \
  X(LowerMin16Pass, "lower_min16")                                                                 \
  X(ScalarizePass, "scalarize")                                                                    \
  X(LowerConsumePass, "lower_consume")                                                             \
  X(CleanupScratchPass, "scratch")                                                                 \
  X(PropagateTypesPass, "propagate_types")                                                         \
  X(PropagateResourceTypesPass, "propagate_resource_types")                                        \
  X(ConvertBufferKindPass, "buffer_kind")                                                          \
  X(RemoveUnusedPass, "remove_unused")                                                             \
  X(ArithmeticPass, "arithmetic")                                                                  \
  X(EvalCompileTimePass, "eval")                                                                   \
  X(ConditionPass, "conditions")                                                                   \
  X(CsePass, "cse")                                                                                \
  X(DescriptorIndexingPass, "descriptor_indexing")                                                 \
  X(BufferIndexingPass, "buffer_indexing")                                                         \
  X(DerivativePass, "derivative")                                                                  \
  X(SyncPass, "sync")

#define X(type, name)                                                                             \
  template <> struct observer::Name<dxbc_spv::ir::type> { static constexpr const char* text = name; }; \
  template <> struct observer::Name<dakt::swvk::dxbc_spv::ir::type> { static constexpr const char* text = name; };
SWVK_PASSES(X)
#undef X
namespace dxbc_spv::ir {
#define X(type, name) using Observed##type = observer::Pass<0, type>;
SWVK_PASSES(X)
#undef X
}
namespace dakt::swvk::dxbc_spv::ir {
#define X(type, name) using Observed##type = observer::Pass<1, type>;
SWVK_PASSES(X)
#undef X
}
#define legalizeIr                 legalizeObserved
#define ConvertControlFlowPass     ObservedConvertControlFlowPass
#define CleanupControlFlowPass     ObservedCleanupControlFlowPass
#define FunctionCleanupPass        ObservedFunctionCleanupPass
#define SsaConstructionPass        ObservedSsaConstructionPass
#define LowerMin16Pass             ObservedLowerMin16Pass
#define ScalarizePass              ObservedScalarizePass
#define LowerConsumePass           ObservedLowerConsumePass
#define CleanupScratchPass         ObservedCleanupScratchPass
#define PropagateTypesPass         ObservedPropagateTypesPass
#define PropagateResourceTypesPass ObservedPropagateResourceTypesPass
#define ConvertBufferKindPass      ObservedConvertBufferKindPass
#define RemoveUnusedPass           ObservedRemoveUnusedPass
#define ArithmeticPass             ObservedArithmeticPass
#define EvalCompileTimePass        ObservedEvalCompileTimePass
#define ConditionPass              ObservedConditionPass
#define CsePass                    ObservedCsePass
#define DescriptorIndexingPass     ObservedDescriptorIndexingPass
#define BufferIndexingPass         ObservedBufferIndexingPass
#define DerivativePass             ObservedDerivativePass
#define SyncPass                   ObservedSyncPass
#include <dxbc-spirv/ir/ir_legalize.cpp>
#include <ir/legalize.cxx>
#undef legalizeIr
#undef ConvertControlFlowPass
#undef CleanupControlFlowPass
#undef FunctionCleanupPass
#undef SsaConstructionPass
#undef LowerMin16Pass
#undef ScalarizePass
#undef LowerConsumePass
#undef CleanupScratchPass
#undef PropagateTypesPass
#undef PropagateResourceTypesPass
#undef ConvertBufferKindPass
#undef RemoveUnusedPass
#undef ArithmeticPass
#undef EvalCompileTimePass
#undef ConditionPass
#undef CsePass
#undef DescriptorIndexingPass
#undef BufferIndexingPass
#undef DerivativePass
#undef SyncPass

// ---- Helpers ----

namespace u   = ::dxbc_spv;
namespace ui  = ::dxbc_spv::ir;
namespace us  = ::dxbc_spv::spirv;
namespace usm = ::dxbc_spv::sm3;
namespace pi  = dakt::swvk::dxbc_spv::ir;
namespace ps  = dakt::swvk::dxbc_spv::spirv;
namespace psm = dakt::swvk::dxbc_spv::sm3;

using Bytes = std::vector<uint8_t>;
using Words = std::vector<uint32_t>;

extern uint32_t g_fixes;
extern int      g_steps;
void upLowerInputs(ui::Builder& b, const void* code, size_t size, bool fast, bool swvp, bool dynamic);
namespace dakt::swvk {
Logger Logger::instance(std::string_view{});
}

static const char* const kFixes[] = {
#include "fixes.inc"
};
constexpr uint32_t kAllFixes = (1u << std::size(kFixes)) - 1u;
/// The fixes that change the IR of valid shaders on purpose, see "Deliberate differences from upstream" in
/// docs/PORT_HANDOFF.md
constexpr uint32_t kFrontEndFixes =
#include "front_end_fixes.inc"
  ;

static uint32_t rnd(uint32_t) { return 0; }
#include "compile_options.inc"
#include "mapping.inc"

/// Results by name. The ones that start with MISMATCHES have to be 0.
static std::map<std::string, uint64_t> R;
static std::string                     G_name;
static std::string                     G_modules;  ///< Folder for the SPIR-V modules of the port

static void mismatch(const std::string& what, const std::string& where) {
  if (R["MISMATCHES, " + what]++ < 3) {
    std::cerr << "MISMATCH " << what << ": " << G_name << " " << where << "\n";
  }
}

static void load(ui::Builder& b, const Bytes& d) {
  if (!ui::Deserializer(d.data(), d.size()).deserialize(b)) {
    throw UpstreamAssert{"deserializer"};
  }
}
static void load(pi::Builder& b, const Bytes& d) {
  if (!pi::Deserializer(d).deserialize(b)) {
    abort();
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

struct Shader {
    std::string name;
    Bytes       code;
    bool        isPs = false;
};
static Shader readShader(const std::filesystem::path& path) {
  std::ifstream f(path, std::ios::binary);
  return {path.stem().string(), Bytes((std::istreambuf_iterator<char>(f)), {}), path.extension() == ".pso"};
}

/// Options of the front end. "alt" is what a device with software vertex processing uses for vertex
/// shaders, and d3d9.forceSamplerTypeSpecConstants for pixel shaders.
struct Front {
    bool fast = false, alt = false;
};
static const char* text(const Front& f) {
  return f.fast ? (f.alt ? "fast alt" : "fast") : (f.alt ? "strict alt" : "strict");
}

static bool upConvert(ui::Builder& b, const Shader& s, const Front& f, bool names = true) {
  usm::Converter::Options o;
  o.name                    = s.name.c_str();
  o.includeDebugNames       = names;
  o.fastFloatEmulation      = f.fast;
  o.isSWVP                  = f.alt && !s.isPs;
  o.forceDynamicTextureType = f.alt && s.isPs;
  return usm::Converter(u::util::ByteReader(s.code.data(), s.code.size()), o).convertShader(b);
}
static bool portConvert(pi::Builder& b, const Shader& s, const Front& f, bool names = true) {
  psm::ConverterOptions o;
  o.name                    = s.name;
  o.includeDebugNames       = names;
  o.fastFloatEmulation      = f.fast;
  o.isSwvp                  = f.alt && !s.isPs;
  o.forceDynamicTextureType = f.alt && s.isPs;
  return psm::Converter(dakt::swvk::dxbc_spv::util::ByteReader(s.code), o).convertShader(b);
}

/// Conditions that the original upstream gets wrong: it ignores the "!" of "if !b0". It also turns the
/// predicate of breakp into a float if there is no "!", but no shader of the game has breakp.
struct Conditions {
    uint32_t wrong = 0;
    Shader   plain;  ///< The shader without the "!"
};
static Conditions findConditions(const Shader& s) {
  Conditions  r{0, s};
  psm::Parser parser{dakt::swvk::dxbc_spv::util::ByteReader(s.code)};
  while (parser) {
    const size_t start = parser.getByteOffset();
    const auto   op    = parser.parseInstruction();
    if (op && op.getOpCode() == psm::OpCode::kIf && op.getSrc(0).getModifier() == psm::OperandModifier::kNot) {
      r.wrong++;
      r.plain.code[start + 7] &= 0xf0;
    } else if (op && op.getOpCode() == psm::OpCode::kBreakP) {
      throw UpstreamAssert{"breakp, which this comparison does not know"};
    }
  }
  return r;
}

static void lowerInputs(ui::Builder& b, const Shader& s, const Front& f) {
  upLowerInputs(b, s.code.data(), s.code.size(), f.fast, f.alt && !s.isPs, f.alt && s.isPs);
}

/// Options that DXVK has in DxvkIrShader::convertShader for a Direct3D 9 device
///   0: NVIDIA 580 and newer, like on the machine of the owner
///   1: Intel, which lowers sine and cosine, with minimum precision types (d3d9.useFP16)
///   others: random
template <class O> static O d3d9Options(uint32_t set, uint64_t seed) {
  if (set > 1) {
    return compileOptions<O>(set, seed);
  }
  auto o                                  = compileOptions<O>(1, seed);
  o.arithmeticOptions.lowerF32toF16       = true;
  o.arithmeticOptions.lowerConvertFtoI    = true;
  o.arithmeticOptions.lowerSinCos         = set == 1;
  o.arithmeticOptions.hasNvUnsignedItoFBug = false;
  o.min16Options.enableFloat16            = set == 1;
  o.min16Options.enableInt16              = set == 1;
  if (set == 0) {
    // minStorageBufferOffsetAlignment is 16
    o.bufferOptions.useTypedForStructured = true;
    o.bufferOptions.useRawForTypedAtomic  = false;
    o.bufferOptions.minStructureAlignment = 16;
  }
  return o;
}

/// Options of the back end, as numbers for options() of driver_spirv.cxx
///   0: what DXVK sets on the machine of the owner: names, raw access chains, signed zeros, infinity and
///      NaN are preserved, 64 KiB for constant buffers. No float modes, since the driver does not
///      flush denormals.
///   1: a device with all float modes and FloatControls2
///   others: random
static uint64_t backEndBits(uint32_t set, uint64_t seed) {
  return set == 0 ? 0x570003ull : set == 1 ? 0x57fff9ull : std::mt19937_64(seed * 77 + set)() | 1;
}

/// What DxvkIrShader::getCode does before the back end
/// @param prev Outputs of the vertex shader, or null if it is not known
static bool lowerIo(ui::Builder& b, bool isPs, bool linked, const ui::IoMap* prev) {
  ui::LowerIoPass io(b);
  bool            compatible = true;
  if (isPs) {
    io.resolveUnwrittenPsOutputs();
  }
  if (linked) {
    if (isPs) {
      std::array<ui::IoOutputSwizzle, 8> swizzles = {};
      io.swizzleOutputs(swizzles.size(), swizzles.data());
    }
    if (prev) {
      compatible = ui::IoMap::checkCompatibility(ui::ShaderStage::eVertex, *prev, ui::ShaderStage::ePixel, ui::IoMap::forInputs(b), true);
      if (!compatible) {
        io.resolveSemanticIo(*prev);
        io.resolveMismatchedIo(ui::ShaderStage::eVertex, *prev);
      }
    }
  } else {
    io.lowerSpecConstantsToCbv(7u, 0u);
  }
  return compatible;
}
static bool lowerIo(pi::Builder& b, bool isPs, bool linked, const pi::IoMap* prev) {
  pi::LowerIoPass io(b);
  bool            compatible = true;
  if (isPs) {
    io.resolveUnwrittenPsOutputs();
  }
  if (linked) {
    if (isPs) {
      std::array<pi::IoOutputSwizzle, 8> swizzles = {};
      io.swizzleOutputs(swizzles);
    }
    if (prev) {
      compatible = pi::IoMap::checkCompatibility(pi::ShaderStage::kVertex, *prev, pi::ShaderStage::kPixel, pi::IoMap::forInputs(b), true);
      if (!compatible) {
        io.resolveSemanticIo(*prev);
        io.resolveMismatchedIo(pi::ShaderStage::kVertex, *prev);
      }
    }
  } else {
    io.lowerSpecConstantsToCbv(7u, 0u);
  }
  return compatible;
}

static Words emit(const ui::Builder& b, uint64_t bits) {
  UMapping         m;
  us::SpirvBuilder s(b, m, options<us::SpirvBuilder>(bits));
  s.buildSpirvBinary();
  return s.getSpirvBinary();
}
static Words emit(const pi::Builder& b, uint64_t bits) {
  PMapping         m;
  ps::SpirvBuilder s(b, m, options<ps::SpirvBuilder>(bits));
  s.buildSpirvBinary();
  return s.getSpirvBinary();
}

/// Result of everything after the front end
struct Output {
    std::string        failure;
    Bytes              ir;
    Words              ids;
    std::vector<Words> spirv;
    bool operator==(const Output& o) const { return failure == o.failure && ir == o.ir && ids == o.ids && spirv == o.spirv; }
};

/// How often each result of legalizeIr is translated: with and without a pipeline, and options of the back end
struct Variant {
    bool     linked;
    uint32_t backEnd;
};
constexpr Variant kVariants[] = {{true, 0}, {false, 0}, {true, 1}, {false, 2}};

template <class B, class O> static void finish(B& b, const Shader& s, uint32_t set, uint64_t seed, Output& r) {
  legalizeIr(b, d3d9Options<O>(set, seed));
  r.ir  = ser(b);
  r.ids = ids(b);
  for (const auto& v : kVariants) {
    B c;
    load(c, r.ir);
    lowerIo(c, s.isPs, v.linked, nullptr);
    r.spirv.push_back(emit(c, backEndBits(v.backEnd, seed)));
  }
}
static Output runUpstream(const Bytes& lowered, const Shader& s, uint32_t set, uint64_t seed, uint32_t fixes) {
  Output r;
  g_fixes = fixes;
  g_steps = 0;
  try {
    ui::Builder b;
    load(b, lowered);
    finish<ui::Builder, ui::CompileOptions>(b, s, set, seed, r);
  } catch (const UpstreamAssert& e) {
    r.failure = e.what;
  } catch (int) {
    r.failure = "endless loop";
  }
  return r;
}
static Output runPortChain(const Bytes& lowered, const Shader& s, uint32_t set, uint64_t seed) {
  Output      r;
  pi::Builder b;
  load(b, lowered);
  finish<pi::Builder, pi::CompileOptions>(b, s, set, seed, r);
  return r;
}

/// The IR that both chains start with: the port's front end, then upstream's pass for the inputs
static Bytes lowered(const Shader& s, const Front& f) {
  pi::Builder p;
  if (!portConvert(p, s, f)) {
    throw UpstreamAssert{"rejected"};
  }
  ui::Builder b;
  load(b, ser(p));
  lowerInputs(b, s, f);
  return ser(b);
}

static void save(const std::string& name, const Words& words) {
  if (!G_modules.empty()) {
    std::ofstream(G_modules + "/" + name + ".spv", std::ios::binary).write(reinterpret_cast<const char*>(words.data()), std::streamsize(words.size() * 4));
  }
}

// ---- Steps ----

constexpr Front kFronts[] = {{false, false}, {true, false}, {false, true}, {true, true}};

static void frontEnd(const Shader& s, const Front& f) {
  g_fixes = kAllFixes;
  ui::Builder a, a2;
  pi::Builder b, b2;
  const auto  conditions = findConditions(s);
#ifdef UNPATCHED
  // The original gives what the port makes of the shader without the "!"
  const Shader& t = conditions.plain;
#else
  const Shader& t = s;
#endif
  const bool  x = upConvert(a, s, f), y = portConvert(b, t, f);
  R["front end, conversions"]++;
  if (x != y || !x) {
    R["front end, rejected by " + std::string(x ? "the port" : y ? "upstream" : "both")]++;
    mismatch("front end, result", text(f));
    return;
  }
  if (ser(a) != ser(b) || ids(a) != ids(b)) {
    // The known difference: names of constants. It is gone without debug names.
    upConvert(a2, s, f, false);
    portConvert(b2, t, f, false);
    if (ser(a2) == ser(b2)) {
      R["front end, only the names of constants differ"]++;
    } else {
      mismatch("front end, IR", text(f));
    }
  }

  // Exactly the shaders with an "if !b0" differ from the original
  {
    ui::Builder original;
    pi::Builder port;
    g_fixes = kAllFixes & ~kFrontEndFixes;
    upConvert(original, s, f);
    g_fixes = kAllFixes;
    portConvert(port, s, f);
    const bool differs = ser(original) != ser(port);
    R["front end, conversions with an \"if !b\""] += conditions.wrong != 0;
    R["front end, conversions that differ from the original as expected"] += differs && conditions.wrong;
    if (differs != (conditions.wrong != 0)) {
      mismatch("front end, difference from the original that is not expected, or missing", text(f));
    }
  }

  // Without a trip through the serializer, and with the inputs of Direct3D 9 still in it
  try {
    g_steps = 0;
    ui::legalizeIr(a, d3d9Options<ui::CompileOptions>(0, 0));
    pi::legalizeIr(b, d3d9Options<pi::CompileOptions>(0, 0));
    R["front end and legalizeIr in one go"]++;
    if (ser(a) != ser(b) || ids(a) != ids(b)) {
      mismatch("front end and legalizeIr in one go", text(f));
    }
  } catch (const UpstreamAssert& e) {
    mismatch(std::string("assertion of upstream: ") + e.what, text(f));
  }
}

/// Everything but the constant table in comments, like preshaders, must not matter
static void comments(const Shader& s) {
  Shader stripped = s;
  Words  in(s.code.size() / 4), out;
  std::memcpy(in.data(), s.code.data(), s.code.size());
  bool removed = false;
  for (size_t i = 0; i < in.size();) {
    const bool   comment = i && (in[i] & 0xffff) == 0xfffe;
    const size_t length  = !i || in[i] == 0xffff ? 1 : 1 + (comment ? in[i] >> 16 & 0x7fff : in[i] >> 24 & 15);
    if (comment && in[i + 1] != 0x42415443) {
      removed = true;
    } else {
      out.insert(out.end(), in.begin() + i, in.begin() + i + length);
    }
    i += length;
  }
  if (!removed) {
    return;
  }
  stripped.code.resize(out.size() * 4);
  std::memcpy(stripped.code.data(), out.data(), stripped.code.size());
  R["shaders with a comment besides the constant table"]++;
  for (auto& f : kFronts) {
    pi::Builder a, b;
    if (!portConvert(a, s, f) || !portConvert(b, stripped, f) || ser(a) != ser(b) || ids(a) != ids(b)) {
      mismatch("IR without the comment", text(f));
    }
  }
}

static void chain(const Shader& s, uint64_t index) {
  for (uint32_t i = 0; i < std::size(kFronts); i++) {
    const Front& f = kFronts[i];
    frontEnd(s, f);
    Bytes in;
    try {
      in = lowered(s, f);
    } catch (const UpstreamAssert& e) {
      mismatch(std::string("pass of d3d9_shader.cpp: ") + e.what, text(f));
      continue;
    }
    for (uint32_t set = 0; set < 4; set++) {
      if (f.alt && set % 2) {
        continue;
      }
      const uint64_t    seed  = index * 64 + i * 8 + set;
      const std::string where = std::string(text(f)) + ", options " + std::to_string(set);
      R["chain, runs"]++;
      const Output a = runUpstream(in, s, set, seed, kAllFixes);
      if (!a.failure.empty()) {
        mismatch("assertion of upstream: " + a.failure, where);
        continue;
      }
      const Output b = runPortChain(in, s, set, seed);
      if (a.ir != b.ir || a.ids != b.ids) {
        mismatch("chain, IR", where);
      }
      for (size_t k = 0; k < a.spirv.size(); k++) {
        R["chain, SPIR-V modules"]++;
        R["chain, SPIR-V words"] += a.spirv[k].size();
        if (a.spirv[k] != b.spirv[k]) {
          mismatch("chain, SPIR-V", where);
        }
      }
      if (set == 0 && !f.alt) {
        for (size_t k = 0; k < 3; k++) {
          save("chain_" + s.name + (f.fast ? "_fast_" : "_strict_") + std::to_string(k), b.spirv[k]);
        }
      }
#ifndef UNPATCHED
      const Output raw = runUpstream(in, s, set, seed, 0);
      R["chain, runs without the fixes"]++;
      if (!(raw == a)) {
        R["chain, runs that differ without the fixes" + std::string(raw.failure.empty() ? "" : " (assertion)")]++;
      }
      // Each fix on its own, for the options that DXVK has by default
      if (set == 0 && !f.alt) {
        for (uint32_t k = 0; k < std::size(kFixes); k++) {
          const bool same = runUpstream(in, s, set, seed, kAllFixes & ~(1u << k)) == a;
          R[std::string("needs the fix, runs: ") + kFixes[k]] += !same;
        }
      }
#endif
    }
#ifndef UNPATCHED
    // The original order of steps in DXVK, where the IDs of the front end stay
    if (!f.alt) {
      g_fixes = kAllFixes;
      g_steps = 0;
      try {
        ui::Builder b;
        upConvert(b, s, f);
        lowerInputs(b, s, f);
        Output r;
        finish<ui::Builder, ui::CompileOptions>(b, s, 0, index * 64 + i * 8, r);
        const Output a = runUpstream(in, s, 0, index * 64 + i * 8, kAllFixes);
        R["upstream alone, original IDs, runs"]++;
        R["upstream alone, original IDs, runs with other SPIR-V"] += r.spirv != a.spirv;
        R["upstream alone, original IDs, runs with another number of words"] += !std::ranges::equal(r.spirv, a.spirv, {}, &Words::size, &Words::size);
      } catch (const UpstreamAssert& e) {
        mismatch(std::string("original order: ") + e.what, text(f));
      }
    }
#endif
  }
}

/// Which passes change something
static void changes(const Shader& s) {
  observer::mode = observer::Mode::eChanges;
  for (uint32_t i = 0; i < std::size(kFronts); i++) {
    for (auto& step : observer::steps[1]) {
      step.calls = step.changes = 0;
      step.changed              = false;
    }
    pi::Builder b;
    load(b, lowered(s, kFronts[i]));
    pi::legalizeObserved(b, d3d9Options<pi::CompileOptions>(0, 0));
    for (auto& step : observer::steps[1]) {
      const std::string name = std::string("pass, ") + text(kFronts[i]) + (s.isPs ? ", ps, " : ", vs, ") + step.name;
      R[name + ": calls"] += step.calls;
      R[name + ": calls with a change"] += step.changes;
      R[name + ": shaders changed"] += step.changed;
    }
  }
}

/// A pixel shader with the outputs of the vertex shader that an effect uses it with
static void pair(const Shader& vertex, const Shader& pixel) {
  g_fixes = kAllFixes;
  g_steps = 0;
  try {
    ui::Builder uv, up;
    pi::Builder pv, pp;
    const Bytes vs = lowered(vertex, {}), px = lowered(pixel, {});
    load(uv, vs);
    load(pv, vs);
    load(up, px);
    load(pp, px);
    ui::legalizeIr(uv, d3d9Options<ui::CompileOptions>(0, 0));
    pi::legalizeIr(pv, d3d9Options<pi::CompileOptions>(0, 0));
    ui::legalizeIr(up, d3d9Options<ui::CompileOptions>(0, 0));
    pi::legalizeIr(pp, d3d9Options<pi::CompileOptions>(0, 0));
    const auto um = ui::IoMap::forOutputs(uv, 0);
    const auto pm = pi::IoMap::forOutputs(pv, 0);
    const bool a = lowerIo(up, true, true, &um), b = lowerIo(pp, true, true, &pm);
    const auto x = emit(up, backEndBits(0, 0)), y = emit(pp, backEndBits(0, 0));
    R["pairs"]++;
    R["pairs whose inputs and outputs do not match as they are"] += !a;
    if (a != b || ser(up) != ser(pp) || x != y) {
      mismatch("pairs", vertex.name);
    }
    save("pair_" + vertex.name + "_" + pixel.name, y);
  } catch (const UpstreamAssert& e) {
    mismatch(std::string("pairs, assertion of upstream: ") + e.what, vertex.name);
  }
}

// ---- Time ----

enum Stage { eParse, eConvert, eLegalize, eSerialize, eLowerIo, eEmit, eFree, eStages };
static const char* const kStages[] = {"parse only", "front end", "legalize", "serialize", "load and lower_io", "SPIR-V", "free"};

struct Sample {
    int64_t t[eStages];
    int64_t total() const { return t[eConvert] + t[eLegalize] + t[eSerialize] + t[eLowerIo] + t[eEmit] + t[eFree]; }
};

static void parseOnly(const Shader& s, ui::Builder*) {
  for (usm::Parser p(u::util::ByteReader(s.code.data(), s.code.size())); p;) {
    p.parseInstruction();
  }
}
static void parseOnly(const Shader& s, pi::Builder*) {
  for (psm::Parser p{dakt::swvk::dxbc_spv::util::ByteReader(s.code)}; p;) {
    (void)p.parseInstruction();
  }
}
static void convertAny(ui::Builder& b, const Shader& s, const Front& f) { upConvert(b, s, f); }
static void convertAny(pi::Builder& b, const Shader& s, const Front& f) { portConvert(b, s, f); }
static size_t G_sink = 0;

template <class B, class O, bool Observed> static Sample measure(const Shader& s, const Bytes& in, const Front& f) {
  using observer::now;
  Sample  r;
  g_steps      = 0;
  int64_t t    = now();
  auto    next = [&](Stage stage) {
    const int64_t n = now();
    r.t[stage]      = n - t;
    t               = now();
  };
  parseOnly(s, static_cast<B*>(nullptr));
  next(eParse);
  auto front = std::make_unique<B>();
  convertAny(*front, s, f);
  next(eConvert);
  auto b = std::make_unique<B>();
  load(*b, in);
  t = now();
  if constexpr (Observed) {
    legalizeObserved(*b, d3d9Options<O>(0, 0));
  } else {
    legalizeIr(*b, d3d9Options<O>(0, 0));
  }
  next(eLegalize);
  const Bytes ir = ser(*b);
  next(eSerialize);
  auto c = std::make_unique<B>();
  load(*c, ir);
  lowerIo(*c, s.isPs, true, nullptr);
  next(eLowerIo);
  G_sink += emit(*c, backEndBits(0, 0)).size();
  next(eEmit);
  // The builder of the front end is the one that legalizeIr changes
  b.reset();
  c.reset();
  next(eFree);
  return r;
}

static int measureAll(const std::vector<std::filesystem::path>& files, int repetitions, const char* csv) {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
  LARGE_INTEGER frequency;
  QueryPerformanceFrequency(&frequency);
  const double ms = 1000.0 / double(frequency.QuadPart);
  g_fixes         = kAllFixes;

  std::vector<Shader> shaders;
  std::vector<Bytes>  inputs;
  for (auto& f : files) {
    shaders.push_back(readShader(f));
    G_name = shaders.back().name;
    inputs.push_back(lowered(shaders.back(), {}));
  }
  std::vector<std::vector<Sample>> samples[2];
  samples[0].resize(shaders.size());
  samples[1].resize(shaders.size());
  for (int r = 0; r < repetitions; r++) {
    for (size_t i = 0; i < shaders.size(); i++) {
      G_name = shaders[i].name;
      for (int k = 0; k < 2; k++) {
        if ((k + r) % 2) {
          samples[0][i].push_back(measure<ui::Builder, ui::CompileOptions, false>(shaders[i], inputs[i], {}));
        } else {
          samples[1][i].push_back(measure<pi::Builder, pi::CompileOptions, false>(shaders[i], inputs[i], {}));
        }
      }
    }
  }
  // The passes one by one, in runs of their own
  for (int r = 0; r < repetitions; r++) {
    for (size_t i = 0; i < shaders.size(); i++) {
      measure<ui::Builder, ui::CompileOptions, true>(shaders[i], inputs[i], {});
      measure<pi::Builder, pi::CompileOptions, true>(shaders[i], inputs[i], {});
    }
  }

  // The fastest repetition is the one that other programs disturbed the least
  std::ofstream out(csv);
  out << "shader,side,bytes,total";
  for (auto* name : kStages) {
    out << "," << name;
  }
  out << "\n";
  for (int side = 0; side < 2; side++) {
    for (size_t i = 0; i < shaders.size(); i++) {
      auto& v = samples[side][i];
      std::sort(v.begin(), v.end(), [](const Sample& a, const Sample& b) { return a.total() < b.total(); });
      const Sample& m = v.front();
      out << shaders[i].name << "," << (side ? "port" : "upstream") << "," << shaders[i].code.size() << "," << double(m.total()) * ms;
      for (auto t : m.t) {
        out << "," << double(t) * ms;
      }
      out << "\n";
    }
  }
  for (int side = 0; side < 2; side++) {
    for (auto& step : observer::steps[side]) {
      out << "pass " << step.name << "," << (side ? "port" : "upstream") << "," << step.calls / repetitions << "," << double(step.ticks) * ms / repetitions << "\n";
    }
  }
  std::cout << "measured " << shaders.size() << " shaders, " << repetitions << " times each (" << G_sink << " words)\n";
  return 0;
}

/// usage: diff_corpus <shard> <shards> <file with pairs> <folder for modules or -> <folder with shaders>
///        diff_corpus time <repetitions> <csv file> <folder with shaders>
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

  const std::filesystem::path        folder = argv[argc - 1];
  std::vector<std::filesystem::path> files;
  for (auto& e : std::filesystem::directory_iterator(folder)) {
    if (e.path().extension() == ".vso" || e.path().extension() == ".pso") {
      files.push_back(e.path());
    }
  }
  std::sort(files.begin(), files.end());

  if (std::string(argv[1]) == "time") {
    try {
      return measureAll(files, std::atoi(argv[2]), argv[3]);
    } catch (const UpstreamAssert& e) {
      std::cerr << "upstream: " << e.what << "\n";
      return 1;
    }
  }

  const uint64_t shard = std::strtoull(argv[1], nullptr, 10), shards = std::strtoull(argv[2], nullptr, 10);
  if (std::string(argv[4]) != "-") {
    G_modules = argv[4];
  }
  for (uint64_t i = shard; i < files.size(); i += shards) {
    const Shader s = readShader(files[i]);
    G_name         = s.name;
    R[s.isPs ? "shaders, ps" : "shaders, vs"]++;
    R["shaders with an \"if !b\""] += findConditions(s).wrong != 0;
    comments(s);
    chain(s, i);
#ifndef UNPATCHED
    changes(s);
#endif
  }

  std::ifstream list(argv[3]);
  std::string   vs, px;
  for (uint64_t i = 0; list >> vs >> px; i++) {
    if (i % shards == shard) {
      G_name = px;
      pair(readShader(folder / vs), readShader(folder / px));
    }
  }

  for (auto& [k, v] : R) {
    std::cout << v << "\t" << k << "\n";
  }
  std::cout << "1\tshards that ended\n";
  return 0;
}

#endif
