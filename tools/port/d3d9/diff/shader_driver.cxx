/// @file shader_driver.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares shader validation, shader analysis, the fixed-function shaders and the adapter
///        with upstream
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <windows.h>
//
#include <crtdbg.h>
#include <d3dcompiler.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <cstring>
#include <map>
#include <memory>

#include <com/pointer.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/fixed_function.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/shader_validator.hxx>
#include <log/log.hxx>
#include <support/fake_vulkan.hxx>
#include <swtor-vk/instance.hxx>

#include "shader_cases.hxx"
#include "shader_generator.hxx"
#include "shader_hlsl.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance(dakt::string_view{});

namespace {

namespace sm3 = dxbc_spv::sm3;

dakt::map<dakt::string, dakt::pair<uint64t, uint64t>> g_results;

auto check(const char* what, bool good, const dakt::string& context = {}) -> bool {
  auto& r = g_results[what];
  r.first++;
  if (!good && r.second++ < 3) printf("mismatch: %s %s\n", what, context.substr(0, 1500).c_str());
  return good;
}

/// Replaces the shader in messages, for shaders that must not be printed
dakt::string g_context;

auto hex(const Words& w) -> dakt::string {
  if (!g_context.empty()) return g_context;
  dakt::string s;
  for (uint32t v : w) { char b[16]; snprintf(b, 16, "%x ", v); s += b; }
  return s;
}

void describe(const D3D9ConstantBufferLayout& layout, RawLayout* out) {
  out->minCount = layout.computeConstantCount(0);
  out->maxCount = layout.computeConstantCount(~0u);
  out->halfCount = layout.computeConstantCount(out->maxCount / 2);
  out->dynamic = layout.isDynamicallyIndexed();
  auto defined = layout.getShaderDefinedConstants();
  out->definedCount = uint32t(defined.size());
  memcpy(out->defined, defined.data(), 16 * dakt::min<usize>(32, defined.size()));
  for (uint32t i = 0; i < kLookups; i++) out->found[i] = layout.isDynamicallyIndexed() ? 0 : layout.findConstant(i).value_or(~0u);
}

void analyze(const Words& w, bool swvp, RawAnalysis* out) {
  D3D9ShaderAnalysis a(dxbc_spv::util::ByteReader({reinterpret_cast<const uint8t*>(w.data()), w.size() * 4}), swvp);
  memset(out, 0, sizeof(*out));
  out->valid = bool(a);
  out->shaderType = uint32t(a.getShaderInfo().getType());
  out->major = a.getShaderInfo().getVersion().major;
  out->minor = a.getShaderInfo().getVersion().minor;
  out->length = uint32t(a.getLength());
  auto& c = a.getConstantsInfo();
  out->floats = c.floatCount; out->ints = c.intCount; out->bools = c.boolCount;
  out->boolMask = c.boolMask; out->dynamic = c.floatsAccessedDynamically;
  auto& d = a.getImmediateConstants();
  out->definedFloats = d.floatCount; out->definedInts = d.intCount; out->definedBools = d.boolCount;
  out->renderTargets = a.getRenderTargetMask(); out->samplers = a.getSamplerMask();
  out->flatShading = a.getFlatShadingMask();
  auto& s = a.getInputSignature();
  out->inputs = s.size();
  for (uint32t i = 0; i < s.size(); i++) out->semantics[i] = uint32t(s.get(i).usage) << 8 | s.get(i).index;
  for (uint32t i = 0; i < 256; i++) out->found[i] = s.find({sm3::SemanticUsage(i >> 4), i & 15}).value_or(~0u);
  if (!a) return;
  out->layout = a.getConstantLayout();
  for (int i = 0; i < 3; i++) describe(a.getConstantLayout()->getLayout(D3D9ConstantType(i)), &out->layouts[i]);
  auto sizes = a.getConstantLayout()->getAllocationSizes(77);
  out->sizes[0] = sizes.floatBufferSize; out->sizes[1] = sizes.intBufferSize; out->sizes[2] = sizes.boolBufferSize;
}

/// Counts as one check. The report names the values that differ.
template <typename T> void compare(const char* what, const T& a, const T& b, const dakt::string& context) {
  auto* x = reinterpret_cast<const uint32t*>(&a); auto* y = reinterpret_cast<const uint32t*>(&b);
  auto& r = g_results[what];
  r.first++;
  if (!memcmp(&a, &b, sizeof(T))) return;
  r.second++;
  for (usize i = 0; i < sizeof(T) / 4; i++) {
    static int printed = 0;
    if (x[i] != y[i] && printed++ < 20)
      printf("mismatch: %s at dword %zu: upstream %x port %x: %s\n", what, i, x[i], y[i], context.substr(0, 1500).c_str());
  }
}

/// Whether a register occurs whose bit in a mask is out of range, or too many inputs are declared.
/// Upstream shifts too far or writes past the end of an array for these.
auto isOutOfRange(const Words& w) -> bool {
  sm3::Parser parser(dxbc_spv::util::ByteReader({reinterpret_cast<const uint8t*>(w.data()), w.size() * 4}));
  uint32t inputs = 0;
  while (parser) {
    auto op = parser.parseInstruction();
    if (!op) return false;
    auto bad = [](const sm3::Operand& o) {
      switch (o.getRegisterType()) {
        case sm3::RegisterType::kSampler: return o.getIndex() > 15;
        case sm3::RegisterType::kConstBool:
        case sm3::RegisterType::kTexture:
        case sm3::RegisterType::kTemp:
        case sm3::RegisterType::kColorOut: return o.getIndex() > 31;
        default: return false;
      }
    };
    // A texture instruction takes the index of any register as the one of the sampler
    uint32t c = uint32t(op.getOpCode());
    if ((c == 66 && (w[0] >> 8 & 0xff) >= 2) || c == 93 || c == 95) {
      if (op.getSrc(1).getIndex() > 31) return true;
    } else if ((c >= 66 && c <= 77) || (c >= 82 && c <= 86)) {
      if (op.hasDst() && op.getDst().getIndex() > 31) return true;
    }
    if (op.hasDst() && bad(op.getDst())) return true;
    for (uint32t i = 0; i < op.getSrcCount(); i++) if (bad(op.getSrc(i))) return true;
    inputs += op.hasDcl();
  }
  return inputs > 31;
}

uint64t g_skipped = 0, g_valid = 0, g_invalid = 0;
dakt::map<const void*, const void*> g_layouts;
dakt::map<const void*, const void*> g_layouts_reverse;

void compareAnalysis(const Words& w) {
  if (isOutOfRange(w)) { g_skipped++; return; }
  for (bool swvp : {false, true}) {
    static RawAnalysis a, b;
    // Upstream also gives pixel shaders the constants of software vertex processing
    upAnalyze(w.data(), w.size() * 4, swvp && !(w[0] >> 16 & 1), &a);
    analyze(w, swvp, &b);
    (a.valid ? g_valid : g_invalid)++;
    // Equal layouts have to be the same object on both sides
    if (a.valid && b.valid) {
      auto x = g_layouts.emplace(a.layout, b.layout).first->second;
      auto y = g_layouts_reverse.emplace(b.layout, a.layout).first->second;
      check("identity of the layout", x == b.layout && y == a.layout, hex(w));
    }
    a.layout = b.layout = nullptr;
    compare("analysis", a, b, hex(w));
  }
}

uint32t g_call;
auto STDMETHODCALLTYPE record(const char* file, UINT line, DWORD unknown, DWORD id, const char* message, void* user) -> HRESULT {
  auto* out = static_cast<RawValidation*>(user);
  RawReport& r = out->reports[out->reportCount++ % 8];
  r.call = g_call; r.line = line; r.unknown = unknown; r.id = id; r.file = file;
  strncpy(r.message, message, 255);
  return S_OK;
}

void validate(const dakt::vector<RawCall>& calls, RawValidation* out) {
  memset(out, 0, sizeof(*out));
  // Through the interface, as an application calls it
  IDirect3DShaderValidator9* v = ref(new D3D9ShaderValidator());
  for (g_call = 0; g_call < calls.size(); g_call++) {
    const RawCall& c = calls[g_call];
    out->results[g_call] = c.kind == 0 ? v->begin(record, out, 0)
      : c.kind == 1 ? v->instruction(c.file, c.line, reinterpret_cast<const DWORD*>(c.tokens), c.count) : v->end();
  }
  v->Release();
}

uint64t g_declarations = 0, g_unknown = 0;
dakt::map<uint32t, uint64t> g_errors;

/// Compares the validation of up to 1024 calls
void compareValidation(dakt::vector<RawCall> calls, const dakt::string& context) {
  if (calls.size() > 1024) calls.resize(1024);
  // Opcodes that do not exist have no operands in the port, and the ones of others upstream
  for (auto& c : calls) if (c.tokens && (c.tokens[0] & 0xffff) > 48 && (c.tokens[0] & 0xffff) < 64) { g_unknown++; return; }
  static RawValidation a, b;
  upValidate(calls.data(), uint32t(calls.size()), &a);
  validate(calls, &b);
  for (uint32t i = 0; i < dakt::min(a.reportCount, 8u); i++) g_errors[a.reports[i].id]++;
  // Upstream does not check the declarations, although it has an error for them
  if (b.reportCount && b.reports[0].id == 0x12c) {
    g_declarations++;
    uint32t call = b.reports[0].call;
    auto& c = calls[call];
    check("bad declaration", a.results[call] == S_OK && (c.tokens[0] & 0xffff) == 31 && (c.tokens[2] >> 28) == 9 && (c.tokens[2] & 0x7ff) >= 10
      && b.reports[0].unknown == 2 && b.reports[0].line == c.line && b.reports[0].file == c.file, context);
    check("calls before a bad declaration", !memcmp(a.results, b.results, call * 4), context);
    return;
  }
  if (g_context.empty() && memcmp(&a, &b, sizeof(a))) {
    uint32t i = 0;
    while (i < calls.size() && a.results[i] == b.results[i]) i++;
    if (i < calls.size()) {
      printf("validation differs at call %u (kind %u, %u tokens):", i, calls[i].kind, calls[i].count);
      for (uint32t k = 0; calls[i].tokens && k < calls[i].count && k < 8; k++) printf(" %x", calls[i].tokens[k]);
    } else {
      printf("validation differs in the reports only");
    }
    printf("; upstream reports %x: %s\n", a.reports[0].id, a.reports[0].message);
  }
  compare("validation", a, b, context);
}

/// Splits a shader into the calls that an assembler makes for it
auto split(const Words& w) -> dakt::vector<RawCall> {
  dakt::vector<RawCall> calls = {{0, 0, 0, nullptr, nullptr}, {1, 1, 1, "file", w.data()}};
  dxbc_spv::util::ByteReader first({reinterpret_cast<const uint8t*>(w.data()), 4});
  sm3::ShaderInfo info(first);
  for (usize at = 1; at < w.size();) {
    dxbc_spv::util::ByteReader r({reinterpret_cast<const uint8t*>(w.data() + at), (w.size() - at) * 4});
    sm3::Instruction op(r, info);
    usize count = dakt::max<usize>(r.getOffset() / 4, 1);
    calls.push_back({1, uint32t(calls.size()), uint32t(count), "file", w.data() + at});
    at += count;
  }
  calls.push_back({2, 0, 0, nullptr, nullptr});
  return calls;
}

void shader(const Words& w) {
  compareAnalysis(w);
  auto calls = split(w);
  compareValidation(calls, hex(w));
  // The same with a mistake in the order or the length
  for (int k = 0; k < 2; k++) {
    auto c = calls;
    usize i = rnd(uint32t(c.size()));
    switch (rnd(6)) {
      case 0: c.erase(c.begin() + i); break;
      case 1: c.insert(c.begin() + i, c[rnd(uint32t(c.size()))]); break;
      case 2: c[i].tokens = nullptr; break;
      case 3: c[i].count = 0; break;
      case 4: if (c[i].count) c[i].count--; break;
      case 5: dakt::swap(c[i], c[rnd(uint32t(c.size()))]); break;
    }
    // And a second shader with the same object
    c.insert(c.end(), calls.begin(), calls.end());
    compareValidation(c, hex(w));
  }
}

void generated(int n) {
  for (int i = 0; i < n; i++) {
    Generator g(chance(50));
    g.run();
    shader(g.w);
    // Damaged operands. The lengths stay as they are, so that the shader can still be parsed.
    Words d = g.w;
    for (uint32t k = 1 + rnd(4); k; k--) {
      uint32t& t = d[1 + rnd(uint32t(d.size() - 1))];
      if (t >> 31) t ^= 1u << rnd(31);
    }
    shader(d);
    if (chance(20)) { d.resize(1 + rnd(uint32t(d.size()))); shader(d); }
    if (chance(5)) { d[0] = chance(50) ? uint32t(G()) : 0xfffe0000u | rnd(2) << 16 | rnd(5) << 8 | rnd(5); shader(d); }
  }
}

/// Every shader model with every register file and a range of indices, one instruction at a time
void registers() {
  static const uint32t versions[] = {0xfffe0101, 0xfffe0200, 0xfffe0201, 0xfffe0300, 0xffff0101, 0xffff0102, 0xffff0103, 0xffff0104, 0xffff0200, 0xffff0201, 0xffff0300};
  auto reg = [](uint32t t, uint32t i) { return 0x80000000u | (t & 7) << 28 | (t >> 3) << 11 | i; };
  for (uint32t v : versions) for (uint32t t = 0; t < 20; t++) for (uint32t i = 0; i < 40; i++) {
    bool len = (v >> 8 & 0xff) >= 2;
    auto op = [&](uint32t code, uint32t n) { return code | (len ? n << 24 : 0); };
    shader({v, op(1, 2), reg(0, 0) | 0xf0000, reg(t, i) | 0xe40000, 0xffff});
    shader({v, op(1, 2), reg(t, i) | 0xf0000, reg(0, 0) | 0xe40000, 0xffff});
    shader({v, op(20, 3), reg(0, 0) | 0xf0000, reg(t, i) | 0xe40000, reg(t, i) | 0xe40000, 0xffff});
    for (uint32t usage : {0u, 5u, 10u}) for (uint32t index = 0; index < 4; index++)
      shader({v, op(31, 2), 0x80000000u | usage | index << 16, reg(t, i) | 0xf0000, 0xffff});
  }
}

void compiled() {
  int count = 0;
  for (const auto& e : kHlsl)
    for (const char* profile : {"vs_1_1", "vs_2_0", "vs_2_a", "vs_3_0", "ps_2_0", "ps_2_a", "ps_2_b", "ps_3_0"}) {
      if (dakt::string(profile).substr(0, 2) != e.stage) continue;
      for (UINT flags : {0u, UINT(D3DCOMPILE_SKIP_OPTIMIZATION), UINT(D3DCOMPILE_OPTIMIZATION_LEVEL3),
                         UINT(D3DCOMPILE_AVOID_FLOW_CONTROL), UINT(D3DCOMPILE_PREFER_FLOW_CONTROL),
                         UINT(D3DCOMPILE_PARTIAL_PRECISION), UINT(D3DCOMPILE_PACK_MATRIX_ROW_MAJOR), UINT(D3DCOMPILE_DEBUG)}) {
        ID3DBlob *code = nullptr, *log = nullptr;
        if (FAILED(D3DCompile(e.source, strlen(e.source), nullptr, nullptr, nullptr, "main", profile,
                              flags | D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY, 0, &code, &log))) continue;
        Words w(code->GetBufferSize() / 4);
        memcpy(w.data(), code->GetBufferPointer(), w.size() * 4);
        count++;
        shader(w);
        w.insert(w.end(), {1, 2, 3}); // Applications do not tell where the shader ends
        compareAnalysis(w);
      }
    }
  printf("%d compiled shaders\n", count);
}

auto semanticName(const sm3::Semantic& s) -> dakt::string {
  dakt::ostringstream text; text << s.usage << s.index; return text.str();
}

/// What the shaders of the game use. Only counts and names are printed, never the shaders.
struct CorpusStage {
    uint32t shaders = 0, floats = 0, ints = 0, bools = 0, relative = 0, defined = 0, comments = 0;
    dakt::map<dakt::string, uint32t> facts;
};

void inspect(const Words& w, CorpusStage& stage, const dakt::string& name, FILE* table) {
  RawAnalysis a;
  analyze(w, false, &a);
  bool pixel = w[0] >> 16 & 1;
  stage.shaders++;
  stage.floats = dakt::max(stage.floats, a.floats); stage.ints = dakt::max(stage.ints, a.ints); stage.bools = dakt::max(stage.bools, a.bools);
  stage.relative += a.dynamic; stage.defined += a.definedFloats != 0;
  dakt::set<dakt::string> facts;
  char text[64];
  snprintf(text, 64, "samplers used: %02d", dakt::popcount(a.samplers)); facts.insert(text);
  snprintf(text, 64, "highest sampler: %02d", int(dakt::bit_width(a.samplers)) - 1 - (a.samplers && !pixel ? 17 : 0)); facts.insert(text);
  snprintf(text, 64, "render target mask: %x", a.renderTargets); facts.insert(text);
  snprintf(text, 64, "flat shading mask: %x", a.flatShading); facts.insert(text);
  if (!pixel) { snprintf(text, 64, "number of inputs: %02u", a.inputs); facts.insert(text); }
  if (a.bools) { snprintf(text, 64, "boolean mask: %x", a.boolMask); facts.insert(text); }
  if (a.ints) facts.insert("reads integer constants");
  if (a.definedInts) facts.insert("defines integer constants");
  if (a.definedBools) facts.insert("defines boolean constants");
  snprintf(text, 64, "float buffer size: %5u bytes or less", dakt::bit_ceil(dakt::max(a.sizes[0], 16u))); facts.insert(text);
  fprintf(table, "%s", name.c_str());
  sm3::Parser parser(dxbc_spv::util::ByteReader({reinterpret_cast<const uint8t*>(w.data()), w.size() * 4}));
  while (parser) {
    auto op = parser.parseInstruction();
    if (!op) break;
    auto relative = [&](const sm3::Operand& o, const char* what) {
      if (!o.hasRelativeAddressing()) return;
      dakt::ostringstream t;
      t << "relative " << what << " of register type " << int(o.getRegisterType()) << " with " << int(o.getRelativeAddressingRegisterType());
      facts.insert(t.str());
    };
    for (uint32t i = 0; i < op.getSrcCount(); i++) relative(op.getSrc(i), "read");
    if (op.hasDst() && !op.hasImm()) relative(op.getDst(), "write");
    if (op.hasDst() && op.getDst().getRegisterType() == sm3::RegisterType::kDepthOut) facts.insert("writes depth");
    if (op.getOpCode() == sm3::OpCode::kTexKill) facts.insert("discards pixels");
    if (op.isPredicated()) facts.insert("predicated instructions");
    if (!op.hasDcl()) continue;
    auto type = op.getDst().getRegisterType();
    dakt::ostringstream t;
    if (type == sm3::RegisterType::kSampler) {
      t << "sampler type " << op.getDcl().getTextureType();
      if (!pixel) t << " in a vertex shader";
    } else if (type == sm3::RegisterType::kMiscType) {
      t << (op.getDst().getIndex() ? "input vFace" : "input vPos");
    } else {
      bool in = type == sm3::RegisterType::kInput;
      auto s = semanticName(op.getDcl().getSemantic());
      t << (in ? "input " : "output ") << s;
      if (op.getDst().isCentroid()) facts.insert("centroid inputs");
      fprintf(table, "\t%c%s", in ? 'i' : 'o', s.c_str());
    }
    facts.insert(t.str());
  }
  fprintf(table, "\n");
  for (auto& f : facts) stage.facts[f]++;
}

/// Compares the shaders of a folder and prints what they use. The table for the inputs and outputs
/// of each shader goes next to the program.
auto corpus(const char* folder, const char* tablePath) -> int {
  dakt::error_code error;
  if (!dakt::filesystem::is_directory(folder, error)) { printf("skipped: no shaders in %s\n", folder); return 77; }
  CorpusStage stages[2];
  FILE* table = fopen(tablePath, "w");
  uint32t rejected = 0;
  for (auto& e : dakt::filesystem::directory_iterator(folder)) {
    if (e.path().extension() != ".vso" && e.path().extension() != ".pso") continue;
    dakt::ifstream f(e.path(), dakt::ios::binary);
    dakt::string d((dakt::istreambuf_iterator<char>(f)), dakt::istreambuf_iterator<char>());
    Words w(d.size() / 4);
    memcpy(w.data(), d.data(), w.size() * 4);
    auto name = e.path().filename().string();
    // Not shader(): the reports of mismatches print the shader, so give them the file name only
    g_context = name;
    shader(w);
    static RawAnalysis a;
    analyze(w, false, &a);
    check("the length is the size of the file", a.valid && a.length == d.size(), name);
    static RawValidation port;
    auto calls = split(w);
    // A shader has up to 1022 instructions in one comparison, so do longer ones in parts here
    IDirect3DShaderValidator9* v = ref(new D3D9ShaderValidator());
    bool ok = true;
    for (auto& c : calls) ok &= (c.kind == 0 ? v->begin(record, &port, 0) : c.kind == 1 ? v->instruction(c.file, c.line, reinterpret_cast<const DWORD*>(c.tokens), c.count) : v->end()) == D3D_OK;
    v->Release();
    bool upOk = upAccepts(calls.data(), uint32t(calls.size()));
    check("accepted by the validator on both sides", ok == upOk, name);
    if (!ok) { rejected++; printf("rejected: %s\n", name.c_str()); }
    inspect(w, stages[w[0] >> 16 & 1], name, table);
  }
  g_context.clear();
  fclose(table);
  for (int i = 0; i < 2; i++) {
    auto& s = stages[i];
    printf("%s shaders: %u; constants up to c%d, i%d, b%d; %u with relative float constants; %u define float constants\n",
           i ? "pixel" : "vertex", s.shaders, int(s.floats) - 1, int(s.ints) - 1, int(s.bools) - 1, s.relative, s.defined);
    for (auto& [name, count] : s.facts) printf("  %-50s %5u\n", name.c_str(), count);
  }
  printf("rejected by the validator: %u\n", rejected);
  return 0;
}

void fixedFunction() {
  static RawModule a, b;
  for (int kind = 0; kind < 3; kind++) {
    upFixedFunction(kind, &a);
    memset(&b, 0, sizeof(b));
    D3D9FfShaderModuleSet set(kind == 2);
    SwvkShader& s = *set.getShader(kind == 0 ? D3D9ShaderType::kVertexShader : D3D9ShaderType::kPixelShader);
    auto m = s.getShaderMetadata();
    auto l = s.getLayout();
    b.stage = m.stage; b.specMask = m.specConstantMask; b.inputs = m.inputs.getVarCount(); b.outputs = m.outputs.getVarCount();
    b.flat = m.flatShadingInputs; b.sampleRate = m.flags.test(SwvkShaderFlag::kHasSampleRateShading);
    strncpy(b.name, s.debugName().c_str(), 31);
    b.pushMask = l.getPushDataMask();
    for (uint32t i = 0; i < 6; i++) if (b.pushMask >> i & 1) {
      auto p = l.getPushDataBlock(i);
      b.push[i][0] = p.getStageMask(); b.push[i][1] = p.getOffset(); b.push[i][2] = p.getSize(); b.push[i][3] = uint32t(p.getResourceDwordMask());
    }
    b.heapCount = l.getSamplerHeapBindingCount();
    if (b.heapCount) { auto h = l.getSamplerHeapBinding(0); b.heap[0] = h.getStageMask(); b.heap[1] = h.getSet(); b.heap[2] = h.getBinding(); }
    auto r = l.getBindings();
    b.bindingCount = uint32t(r.size());
    for (uint32t i = 0; i < r.size() && i < 16; i++) {
      auto& d = r[i];
      uint32t v[] = {uint32t(d.getDescriptorType()), d.getDescriptorCount(), d.getStageMask(), d.getResourceIndex(), uint32t(d.getViewType()),
        d.isMultisampled(), d.isUniformBuffer(), d.usesDescriptor(), d.getAccess(), d.getSet(), d.getBinding(), d.getBlockOffset()};
      memcpy(b.bindings[i].v, v, sizeof(v));
    }
    check("fixed-function bindings exist", b.bindingCount >= 3);
    compare("fixed-function shader", a, b, "");
  }
  uint32t inputs[32] = {}, count = upFixedFunctionInputs(inputs);
  check("fixed-function input count", count == kFixedFunctionInputSignature.size());
  for (uint32t i = 0; i < count; i++) {
    auto s = kFixedFunctionInputSignature.get(i);
    check("fixed-function input", inputs[i] == (uint32t(s.usage) << 8 | s.index));
  }
}

// ---- Adapter ----

RawAdapter g_in;
uint32t    g_seed;
uint32t    g_modes = 0;

auto mix(uint64t v) -> uint32t {
  v = (v ^ g_seed) * 0x9e3779b97f4a7c15ull; v ^= v >> 29; v *= 0xbf58476d1ce4e5b9ull; return uint32t(v >> 32);
}

VKAPI_ATTR void VKAPI_CALL getFormatProperties(VkPhysicalDevice, VkFormat format, VkFormatProperties2* out) {
  for (auto* p = static_cast<VkBaseOutStructure*>(out->pNext); p; p = p->pNext)
    if (p->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
      auto& f = *reinterpret_cast<VkFormatProperties3*>(p);
      f.optimalTilingFeatures = fakeFormatFeatures(format, false); f.linearTilingFeatures = fakeFormatFeatures(format, true); f.bufferFeatures = 0;
    }
}

VKAPI_ATTR auto VKAPI_CALL getImageFormatProperties(VkPhysicalDevice, const VkPhysicalDeviceImageFormatInfo2* i, VkImageFormatProperties2* out) -> VkResult {
  out->imageFormatProperties.sampleCounts = fakeSampleCounts(i->format, i->type, i->tiling, i->usage, i->flags);
  return out->imageFormatProperties.sampleCounts ? VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED;
}

VKAPI_ATTR auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name) -> PFN_vkVoidFunction {
  if (dakt::string_view(name).starts_with("vkGetPhysicalDeviceFormatProperties2")) return reinterpret_cast<PFN_vkVoidFunction>(&getFormatProperties);
  if (dakt::string_view(name).starts_with("vkGetPhysicalDeviceImageFormatProperties2")) return reinterpret_cast<PFN_vkVoidFunction>(&getImageFormatProperties);
  return test::fake::getInstanceProcAddr(instance, name);
}

void adjustProperties(VkPhysicalDeviceProperties2& p) {
  p.properties.limits.framebufferColorSampleCounts = g_in.colorCounts;
  p.properties.limits.framebufferDepthSampleCounts = g_in.depthCounts;
  p.properties.limits.pointSizeRange[1] = g_in.pointSize;
  if (auto* v = test::fake::findStruct<VkPhysicalDeviceVulkan11Properties>(p.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES)) {
    memcpy(v->deviceUUID, g_in.uuid, 16); memcpy(v->deviceLUID, g_in.luid, 8); v->deviceLUIDValid = g_in.luidValid;
  }
}

void adjustFeatures(VkPhysicalDeviceFeatures2& f) {
  f.features.depthBounds = g_in.depthBounds;
  if (auto* v = test::fake::findStruct<VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT>(f.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT))
    v->attachmentFeedbackLoopLayout = g_in.feedbackLoop;
}

void adapters(int n) {
  static const uint32t vendors[] = {0x1002, 0x10de, 0x8086, 0x5143, 0x10005};
  static const uint32t drivers[] = {VK_DRIVER_ID_NVIDIA_PROPRIETARY, VK_DRIVER_ID_MESA_NVK, VK_DRIVER_ID_MESA_RADV};
  static const char* ratios[] = {"", "", "16:9", "4:3", "7:1", "x"};
  dakt::vector<uint32t> formats;
  for (uint32t i = 0; i < 120; i++) formats.push_back(i);
  const char codes[] = "UYVYRGBGYUY2GRGBDXT1DXT2DXT3DXT4DXT5ATI1ATI2INSTDF24DF16NULLNVDBA2M1ATOCINTZRAWZRESZSSAAR2VBCENTNV12YV12L16 ";
  for (usize i = 0; i + 4 < sizeof(codes); i += 4) { uint32t v; memcpy(&v, codes + i, 4); formats.push_back(v); }
  for (int k = 0; k < n; k++) {
    g_seed = uint32t(G());
    char name[32]; snprintf(name, 32, "Card %u", rnd(1000));
    g_in = {vendors[rnd(5)], rnd(65536), drivers[rnd(3)], 1u | rnd(64), 1u | rnd(64), rnd(2), rnd(2), rnd(2), rnd(2), rnd(4)};
    for (auto& v : g_in.uuid) v = uint8t(G()); for (auto& v : g_in.luid) v = uint8t(G());
    g_in.pointSize = float(rnd(100)); g_in.name = name;
    g_in.customVendorId = chance(20) ? int32t(vendors[rnd(5)]) : -1; g_in.customDeviceId = chance(20) ? int32t(rnd(65536)) : -1;
    g_in.customDesc = chance(20) ? "Custom" : ""; g_in.ratio = ratios[rnd(6)]; g_in.refreshRate = chance(30) ? (chance(50) ? 60 : rnd(200)) : 0;
    g_in.shaderModel = rnd(4);
    for (bool* p : {&g_in.hideNvidia, &g_in.hideNvk, &g_in.hideAmd, &g_in.hideIntel, &g_in.disableA8, &g_in.cubeDepth, &g_in.df, &g_in.x4r4g4b4, &g_in.d32, &g_in.modeCount}) *p = chance(40);
    upCreateAdapter(&g_in);

    test::fake::Device device;
    device.name = name; device.vendorId = g_in.vendorId; device.deviceId = g_in.deviceId; device.driverId = VkDriverId(g_in.driverId);
    device.adjustProperties = &adjustProperties; device.adjustFeatures = &adjustFeatures;
    device.extensions.push_back(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME);
    test::fake::driver().devices = {device};
    auto instance = makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &getInstanceProcAddr);
    D3D9Options o(nullptr, Config());
    o.customVendorId = g_in.customVendorId; o.customDeviceId = g_in.customDeviceId; o.customDeviceDesc = g_in.customDesc;
    o.hideNvidiaGpu = g_in.hideNvidia; o.hideNvkGpu = g_in.hideNvk; o.hideAmdGpu = g_in.hideAmd; o.hideIntelGpu = g_in.hideIntel;
    o.shaderModel = g_in.shaderModel; o.disableA8Rt = g_in.disableA8; o.supportCubeDepthFormats = g_in.cubeDepth;
    o.supportDfFormats = g_in.df; o.supportX4R4G4B4 = g_in.x4r4g4b4; o.useD32forD24 = g_in.d32;
    o.forceAspectRatio = g_in.ratio; o.forceRefreshRate = g_in.refreshRate; o.modeCountCompatibility = g_in.modeCount;
    auto adapter = makeRc<D3D9Adapter>(*instance, instance->enumAdapters(0), o, g_in.extended != 0, g_in.ordinal);

    static RawAdapterInfo a, b;
    if (k % 10 == 0) for (uint32t format : {22u, 21u, 23u, 35u}) for (uint32t scanline : {1u, 2u}) {
      upAdapterInfo(format, scanline, &a);
      memset(&b, 0, sizeof(b));
      b.vendorId = adapter->getVendorId();
      b.results[0] = adapter->getAdapterIdentifier(reinterpret_cast<D3DADAPTER_IDENTIFIER9*>(b.identifier));
      b.results[1] = adapter->getDeviceCaps(D3DDEVTYPE_HAL, reinterpret_cast<D3DCAPS9*>(b.caps));
      if (g_in.luidValid) b.results[2] = adapter->getAdapterLuid(reinterpret_cast<LUID*>(b.luid));
      auto* mode = reinterpret_cast<D3DDISPLAYMODEEX*>(b.mode);
      mode->Size = 24;
      b.results[3] = adapter->getAdapterDisplayModeEx(mode, nullptr);
      b.results[4] = adapter->getDeviceCaps(D3DDEVTYPE_SW, reinterpret_cast<D3DCAPS9*>(b.caps));
      D3DDISPLAYMODEFILTER filter = {sizeof(filter), D3DFORMAT(format), D3DSCANLINEORDERING(scanline)};
      b.modeCount = adapter->getAdapterModeCountEx(&filter);
      for (uint32t i = 0; i < b.modeCount + 1 && i < 1024; i++)
        b.modeResult = b.modeResult * 31 + adapter->enumAdapterModesEx(&filter, i, reinterpret_cast<D3DDISPLAYMODEEX*>(b.modes[i]));
      compare("adapter", a, b, "");
      g_modes = dakt::max(g_modes, a.modeCount);
    }
    for (uint32t f : formats) {
      for (uint32t type = 1; type <= 7; type++) for (int i = 0; i < 6; i++) {
        static const uint32t usages[] = {0, D3DUSAGE_RENDERTARGET, D3DUSAGE_DEPTHSTENCIL, D3DUSAGE_AUTOGENMIPMAP, D3DUSAGE_DMAP,
          D3DUSAGE_QUERY_SRGBREAD, D3DUSAGE_QUERY_SRGBWRITE, D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING, D3DUSAGE_DYNAMIC};
        uint32t usage = usages[rnd(9)] | (chance(50) ? usages[rnd(9)] : 0), display = chance(90) ? 22 : formats[rnd(uint32t(formats.size()))];
        uint32t x = upCheckFormat(display, usage, type, f), y = adapter->checkDeviceFormat(D3D9Format(display), usage, D3DRESOURCETYPE(type), D3D9Format(f));
        g_errors[x]++;
        if (x != y) check("device format", false, dakt::format("{} {:x} {} {:x}: {:x} {:x}", display, usage, type, f, x, y)); else check("device format", true);
      }
      for (uint32t type = 0; type < 18; type++) {
        uint32t p = 99, q = 99, x = upCheckMultiSample(f, type, &p);
        DWORD d = 99; uint32t y = adapter->checkDeviceMultiSampleType(D3D9Format(f), D3DMULTISAMPLE_TYPE(type), &d); q = d;
        if (x != y || p != q) check("sample count", false, dakt::format("{:x} {}: {:x} {:x}", f, type, x, y)); else check("sample count", true);
      }
      for (int i = 0; i < 10; i++) {
        uint32t g = formats[rnd(uint32t(formats.size()))], x[4], y[4];
        upCheckFormatPair(f, g, x);
        y[0] = D3D9Adapter::checkDeviceType(D3D9Format(f), D3D9Format(g), true);
        y[1] = D3D9Adapter::checkDeviceType(D3D9Format(f), D3D9Format(g), false);
        y[2] = adapter->checkDepthStencilMatch(D3D9Format(f), D3D9Format(g));
        y[3] = D3D9Adapter::checkDeviceFormatConversion(D3D9Format(f), D3D9Format(g));
        check("format pair", !memcmp(x, y, 16));
      }
    }
  }
}

} // namespace

extern "C" {
auto fakeFormatFeatures(uint32t format, bool linear) -> uint64t {
  uint32t r = mix(format * 2ull + linear);
  // Most formats support most features
  return uint64t(~(r & r >> 7)) & (linear && r % 3 ? 0u : ~0u);
}
auto fakeSampleCounts(uint32t format, uint32t type, uint32t tiling, uint32t usage, uint32t flags) -> uint32t {
  return mix(uint64t(format) * 7919 + usage * 31ull + flags * 1009ull + type * 3ull + tiling) & 0x7f;
}
}

auto run(int argc, char** argv) -> int {
  for (const int type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) { _CrtSetReportMode(type, _CRTDBG_MODE_FILE); _CrtSetReportFile(type, _CRTDBG_FILE_STDERR); }
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  setvbuf(stdout, nullptr, _IONBF, 0);
  int n = argc > 1 ? atoi(argv[1]) : 20000;
  G.seed(argc > 2 ? atoi(argv[2]) : 1);
  if (argc > 3 && argv[1] == dakt::string_view("corpus")) {
    G.seed(1);
    if (int r = corpus(argv[2], argv[3])) return r;
  } else {
    fixedFunction(); puts("fixed function done");
    registers(); puts("registers done");
    compiled();
    generated(n); puts("generated shaders done");
    adapters(n / 200 + 1); puts("adapter done");
  }
  uint64t checks = 0, failed = 0;
  for (auto& [name, r] : g_results) { printf("%-32s %12llu checks %8llu mismatches\n", name.c_str(), r.first, r.second); checks += r.first; failed += r.second; }
  for (auto& [id, count] : g_errors) printf("  result or error %x: %llu times\n", id, count);
  printf("analysis: %llu valid, %llu invalid, %llu shaders skipped because upstream is undefined; %llu declarations rejected by the port only; %zu layouts\n",
         g_valid, g_invalid, g_skipped, g_declarations, g_layouts.size());
  printf("validation: %llu sequences skipped because of an opcode that does not exist\n", g_unknown);
  printf("adapter: at most %u display modes\n", g_modes);
  printf("%llu checks, %llu mismatches\n", checks, failed);
  return failed != 0;
}

DAKTLIB_END_NAMESPACE_SWVK

auto main(int argc, char** argv) -> int { return dakt::swvk::run(argc, argv); }
