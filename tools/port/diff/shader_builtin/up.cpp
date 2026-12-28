#include <optional>
#include "dxvk_shader_builtin.h"
#include <new>
#include "common.inc"
using namespace dxvk;
static std::string logText;
// Collects what the shader builder prints
namespace dxvk { Logger Logger::s_instance("");
  Logger::Logger(const std::string&) : m_minLevel(LogLevel::Debug) { } Logger::~Logger() { }
  void Logger::log(LogLevel, const std::string& s) { logText += s; } void Logger::warn(const std::string& s) { logText += s; } void Logger::err(const std::string& s) { logText += s; }
  const std::string& DxvkShader::getShaderDumpPath() { static const std::string p; return p; } }
#define OP(x) ir::Op::x
#define E(x) e##x
#define T(x) ir::Type(x)
#define SHADER(layout, name) &device, layout, name
static DxvkDevice device;
// Writes a private member: an explicit instantiation may name it
DxvkPipelineLayoutFlags& flagsOf(DxvkPipelineLayout&);
template <auto M> struct Access { friend DxvkPipelineLayoutFlags& flagsOf(DxvkPipelineLayout& l) { return l.*M; } };
template struct Access<&DxvkPipelineLayout::m_flags>;
namespace { using Shader = DxvkBuiltInShader;
// The constructor needs a device; only the flags are read
struct Layout { alignas(DxvkPipelineLayout) char data[sizeof(DxvkPipelineLayout)] = {}; Layout(bool heap) { if (heap) flagsOf(*get()) = DxvkPipelineLayoutFlag::UsesSamplerHeap; }
  DxvkPipelineLayout* get() { return reinterpret_cast<DxvkPipelineLayout*>(data); } }; }
#include "body.inc"
void case_up(uint64_t n, Result& r, uint64_t* steps) { runCase(n, r, steps); }
