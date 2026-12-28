// Makes the shaders and options, runs both halves and compares everything.
#include <windows.h>
#include <crtdbg.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include "common.inc"
using Words = std::vector<uint32_t>;
static std::mt19937_64 G;
static uint32_t rnd(uint32_t n) { return uint32_t(G() % n); }
static bool chance(uint32_t percent) { return rnd(100) < percent; }
#include "generator.inc"
#include "../../../../tests/dxbc-spirv/diff/driver_sm3_hlsl.hxx"
void runUp(const Case& c, Result& r);
void runPort(const Case& c, const std::vector<uint8_t>& lowered, Result& r);

static uint64_t shard, shards, sets;
static uint64_t shaders, runs, linked, modules, words, values, bytes, mismatches, rejected;
static std::map<std::string, uint64_t> asserts;
static std::string moduleDir;

/// Options of the drivers in use, then random ones
static void setOptions(Case& c, uint32_t n) {
  // Supports 16-bit, small push data, clamps conversions; what the device sets on current drivers
  constexpr uint32_t kUsual = 1u << 5 | 1u << 6;
  c.fast = n % 2;
  c.dynamic = c.isPs && n % 5 == 4;
  c.swvp = !c.isPs && n % 7 == 6;
  c.flatInputs = rnd(2) ? uint32_t(G()) : 3u;
  c.seed = G();
  switch (n) {
    case 0: c.compileFlags = kUsual; c.spirvFlags = 0x3FFFFEu & ~(1u << 21); break;             // Legacy descriptors
    case 1: c.compileFlags = kUsual | 1u << 13; c.spirvFlags = 0x3FFFFEu & ~(1u << 21); break;  // Addresses for constant buffers
    case 2: c.compileFlags = kUsual | 1u << 7; c.spirvFlags = 0x3FFFFEu; break;                 // Descriptor heap
    case 3: c.compileFlags = 1u << 8 | 1u << 9 | 1u << 10; c.spirvFlags = 1u << 3; break;       // Few features
    default:
      c.compileFlags = uint32_t(G()) & 0x3FFFu;
      c.spirvFlags = uint32_t(G()) & 0x7FFFFFu;
      if (chance(50)) c.spirvFlags |= 1u << 18 | 1u << 6 | 1u << 12;
      if (chance(30)) c.maxCbvSize = chance(50) ? 16384 : 64 << rnd(5);
      if (chance(20)) c.maxCbvCount = int32_t(rnd(4));
      c.ssboAlignment = chance(60) ? 4 : 1u << rnd(9);
  }
}

/// What the Direct3D 9 frontend passes on current drivers. It always matches semantics.
static void setGameOptions(Case& c, uint32_t n) {
  constexpr uint32_t kUsual = 1u << 6 | 1u << 8 | 1u << 10 | 1u << 11 | 1u << 12;
  c.findFlatInputs = true;
  c.fast = n & 1;
  c.seed = G();
  switch (n / 2 % 4) {
    case 0: c.compileFlags = kUsual | 1u << 5; c.spirvFlags = 0x3FFFFEu; break;                // Nvidia, descriptor heap
    case 1: c.compileFlags = kUsual | 1u << 5; c.spirvFlags = 0x3FFFFEu & ~(1u << 21); break;  // Descriptor sets or buffers
    case 2: c.compileFlags = kUsual | 1u << 13; c.spirvFlags = 0x3FFFFCu & ~(1u << 21); break; // AMD, without 16-bit arithmetic
    case 3: c.compileFlags = 1u << 8 | 1u << 9 | 1u << 10 | 1u << 11 | 1u << 12; c.spirvFlags = 1u << 3; c.ssboAlignment = 64; break; // Few features
  }
}

static bool game = false;

static Result run(Case c, uint32_t n, const std::string& what) {
  if (game) setGameOptions(c, n); else setOptions(c, n);
  Result u, p;
  runs++;
  runUp(c, u);
  if (c.findFlatInputs) c.flatInputs = u.flatInputs;
  if (u.error.starts_with("rejected")) { rejected++; return u; }
  if (!u.error.empty()) { asserts[u.error.substr(u.error.find_last_of('/', u.error.find(".cpp:")) + 1) + (c.code.empty() ? " (hand-made)" : "")]++;
    if (getenv("SHOW_ASSERTIONS")) std::fprintf(stderr, "%s, options %u, flags %x %x: %s\n", what.c_str(), n, c.compileFlags, c.spirvFlags, u.error.c_str()); return u; }
  runPort(c, u.lowered, p);
  modules += u.modules.size(); values += u.info.size(); bytes += u.ir.size();
  for (auto& m : u.modules) words += m.size();
  std::string bad = !p.error.empty() ? p.error : u.sm3 != p.sm3 ? "front end" : u.lowered != p.lowered ? "input" : u.info != p.info ? "metadata or layout" : u.names != p.names ? "names" : u.ir != p.ir ? "IR" : u.modules != p.modules ? "SPIR-V" : "";
  if (!bad.empty() && mismatches++ < 5) {
    std::printf("MISMATCH %s: %s, options %u, seed %llu:", bad.c_str(), what.c_str(), n, (unsigned long long)c.seed);
    if (c.code.size() < 100) for (uint32_t w : c.code) std::printf(" %x", w);
    std::printf("\n");
  }
  if (!moduleDir.empty() && n < 4)
    for (size_t i = 0; i < p.modules.size(); i++) if (i == 0 || i == 2 || i == 3) {
      std::ofstream f(moduleDir + "/" + std::to_string(shard) + "_" + std::to_string(runs) + "_" + std::to_string(i) + ".spv", std::ios::binary);
      f.write(reinterpret_cast<const char*>(p.modules[i].data()), std::streamsize(p.modules[i].size() * 4));
    }
  return u;
}

static void all(const Case& c, const std::string& what) {
  shaders++;
  for (uint32_t n = 0; n < sets; n++) run(c, n, what);
}

static Words readShader(const std::string& path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) { std::fprintf(stderr, "cannot read %s\n", path.c_str()); std::exit(2); }
  Words w(size_t(f.tellg()) / 4);
  f.seekg(0);
  f.read(reinterpret_cast<char*>(w.data()), std::streamsize(w.size() * 4));
  return w;
}

/// The shaders of the game. Each pixel shader also runs after every vertex shader it is used with.
static void runGame(const std::string& directory, const std::string& list) {
  std::map<std::string, std::vector<std::string>> used;
  std::ifstream f(list);
  for (std::string line; std::getline(f, line);) {
    std::istringstream s(line);
    std::string name, vs;
    s >> name;
    auto& names = used[name];
    while (s >> vs) names.push_back(vs);
  }
  std::map<std::pair<std::string, uint32_t>, std::vector<Output>> outputs;
  uint64_t index = 0;
  game = true;
  for (auto& [name, names] : used) {
    if (index++ % shards != shard) continue;
    G.seed(3000000 + index);
    Case c;
    c.isPs = name.starts_with("ps_");
    c.code = readShader(directory + "/" + name);
    shaders++;
    for (uint32_t n = 0; n < sets; n++) {
      c.previous.clear();
      for (auto& vs : names) {
        auto [entry, isNew] = outputs.try_emplace({vs, n});
        if (isNew) {
          Case v;
          v.code = readShader(directory + "/" + vs);
          v.variants = 0;
          setGameOptions(v, n);
          Result r;
          runUp(v, r);
          entry->second = r.outputs;
        }
        c.previous.push_back(entry->second);
        linked++;
      }
      run(c, n, name);
    }
  }
}

// usage: diff_shader_ir <shard> <shards> <generated shaders> <hand-made shaders> <option sets> [directory for modules]
//        diff_shader_ir <shard> <shards> game <output of pairs.py> <option sets> <directory of the shaders> [directory for modules]
int main(int argc, char** argv) {
  for (int type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) { _CrtSetReportMode(type, _CRTDBG_MODE_FILE); _CrtSetReportFile(type, _CRTDBG_FILE_STDERR); }
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  shard = strtoull(argv[1], nullptr, 10); shards = strtoull(argv[2], nullptr, 10); sets = strtoull(argv[5], nullptr, 10);
  const bool isGame = !std::strcmp(argv[3], "game");
  if (argc > 6 + isGame) moduleDir = argv[6 + isGame];
  if (isGame) runGame(argv[6], argv[4]);
  uint64_t index = 0;
  if (!isGame) for (const auto& e : kHlsl)
    for (const char* profile : {"vs_1_1", "vs_2_0", "vs_2_a", "vs_3_0", "ps_2_0", "ps_2_a", "ps_2_b", "ps_3_0"}) {
      if (std::string(profile).substr(0, 2) != e.stage) continue;
      for (UINT flags : {0u, UINT(D3DCOMPILE_SKIP_OPTIMIZATION), UINT(D3DCOMPILE_AVOID_FLOW_CONTROL), UINT(D3DCOMPILE_PREFER_FLOW_CONTROL), UINT(D3DCOMPILE_PARTIAL_PRECISION)}) {
        if (index++ % shards != shard) continue;
        G.seed(index);
        ID3DBlob *code = nullptr, *log = nullptr;
        if (FAILED(D3DCompile(e.source, std::strlen(e.source), nullptr, nullptr, nullptr, "main", profile, flags | D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY, 0, &code, &log))) continue;
        Case c;
        c.isPs = e.stage[0] == 'p';
        c.code.resize(code->GetBufferSize() / 4);
        std::memcpy(c.code.data(), code->GetBufferPointer(), c.code.size() * 4);
        all(c, std::string(e.name) + " " + profile);
      }
    }
  const uint64_t compiled = shaders;
  for (uint64_t i = shard; !isGame && i < strtoull(argv[3], nullptr, 10); i += shards) {
    G.seed(1000000 + i);
    Generator g(chance(50));
    g.run();
    Case c;
    c.isPs = g.isPs;
    c.code = g.w;
    all(c, "generated " + std::to_string(i));
  }
  for (uint64_t i = shard; !isGame && i < strtoull(argv[4], nullptr, 10); i += shards) {
    G.seed(2000000 + i);
    Case c;
    c.isPs = i / shards % 2;
    all(c, "hand-made " + std::to_string(i));
  }
  std::printf("%llu\tcompiled shaders\n%llu\tshaders\n%llu\truns\n%llu\tbytes of IR\n%llu\tvalues of metadata and layout\n%llu\tmodules\n%llu\tpixel shaders after a vertex shader of the game\n%llu\twords of SPIR-V\n%llu\truns rejected by upstream\n%llu\tMISMATCHES\n1\tshards that ended\n",
    compiled, shaders, runs, bytes, values, modules, linked, words, rejected, mismatches);
  for (auto& [what, n] : asserts) std::printf("%llu\tassertion of upstream, %s\n", (unsigned long long)n, what.c_str());
  std::fflush(stdout);
  return mismatches != 0;
}
