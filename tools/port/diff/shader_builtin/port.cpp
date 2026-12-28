#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <ostream>
#include <span>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <core/config>
#include <log/log.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <support/check.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_builtin.hxx>
#include "common.inc"
using namespace dakt::swvk;
namespace ir = dakt::swvk::dxbc_spv::ir;
static std::string logText;
namespace dakt::swvk { Logger Logger::instance(dakt::string_view{});
  Logger::Logger(dakt::string_view) noexcept { m_min_level = LogLevel::kDebug; }
  void Logger::log(LogLevel, const std::string& s) { logText += s; } void Logger::warn(const std::string& s) { logText += s; } void Logger::error(const std::string& s) { logText += s; }
  const std::string& SwvkShader::getShaderDumpPath() { static const std::string p; return p; } }
#define OP(x) ir::Op::make##x
#define E(x) k##x
#define T(x) ir::Type(x)
#define SHADER(layout, name) layout, name
// Writes a private member: an explicit instantiation may name it
SwvkPipelineLayoutFlags& flagsOf(SwvkPipelineLayout&);
template <auto M> struct Access { friend SwvkPipelineLayoutFlags& flagsOf(SwvkPipelineLayout& l) { return l.*M; } };
template struct Access<&SwvkPipelineLayout::m_flags>;
namespace { using Shader = SwvkBuiltInShader;
struct Layout { alignas(SwvkPipelineLayout) char data[sizeof(SwvkPipelineLayout)] = {}; Layout(bool heap) { if (heap) flagsOf(*get()) = SwvkPipelineLayoutFlag::kUsesSamplerHeap; }
  SwvkPipelineLayout* get() { return reinterpret_cast<SwvkPipelineLayout*>(data); } }; }
#include "body.inc"
void case_up(uint64_t n, Result& r, uint64_t* steps);
// usage: <random cases> [directory for modules of the port]
//        show <case>   prints the shader of both halves
int main(int argc, char** argv) {
  test::Checker quiet;
  if (std::string(argv[1]) == "show") { uint64_t steps[kSteps] = {}, n = std::strtoull(argv[2], nullptr, 10); Result u, p; case_up(n, u, steps); runCase(n, p, steps); std::printf("%s\n==== port\n%s", u.text.c_str(), p.text.c_str()); return 0; }
  uint64_t cases = kSweep + std::strtoull(argv[1], nullptr, 10), modules = 0, words = 0, values = 0, text = 0, bad = 0, a[kSteps] = {}, b[kSteps] = {};
  for (uint64_t n = 0; n < cases; n++) {
    Result u, p; case_up(n, u, a); runCase(n, p, b); modules += !p.code.empty(); words += p.code.size(); values += p.values.size(); text += p.text.size();
    if (u.code != p.code || u.values != p.values || u.text != p.text) { if (bad++ < 5) { size_t i = 0; while (i < std::min(u.code.size(), p.code.size()) && u.code[i] == p.code[i]) i++;
        std::printf("case %llu: %zu / %zu words, first difference at %zu, values %s, text %s\n", (unsigned long long)n, u.code.size(), p.code.size(), i, u.values == p.values ? "equal" : "differ", u.text == p.text ? "equal" : "differ"); } }
    if (argc > 2 && !p.code.empty() && (n >= kSweep ? n < kSweep + 3000 : n % 7 == 0)) { std::ofstream f(std::string(argv[2]) + "/" + std::to_string(n) + ".spv", std::ios::binary); f.write(reinterpret_cast<const char*>(p.code.data()), p.code.size() * 4); }
  }
  std::printf("steps:"); for (uint64_t s : b) std::printf(" %llu", (unsigned long long)s);
  std::printf("\n%llu cases, %llu modules, %llu words, %llu values, %llu characters of log, %llu cases with mismatches\n", (unsigned long long)cases, (unsigned long long)modules, (unsigned long long)words, (unsigned long long)values, (unsigned long long)text, (unsigned long long)bad); return bad != 0;
}
