#include "dxvk_device.h"
#include "dxvk_shader_builtin.h"
#include "dxvk_image.h"
#include "dxvk_meta_clear.h"
#include "dxvk_meta_blit.h"
#include "dxvk_meta_mipgen.h"
#include "dxvk_meta_copy.h"
#include "dxvk_meta_resolve.h"
using namespace dxvk;
namespace dxvk { Logger Logger::s_instance("");
  Logger::Logger(const std::string&) : m_minLevel(LogLevel::None) { } Logger::~Logger() { }
  void Logger::log(LogLevel, const std::string&) { } void Logger::warn(const std::string&) { } void Logger::err(const std::string&) { }
  const std::string& DxvkShader::getShaderDumpPath() { static const std::string p; return p; }
  // Writes a private member: an explicit instantiation may name it
  template <auto M> struct Access { friend DxvkPipelineLayoutFlags& flagsOf(DxvkPipelineLayout& l) { return l.*M; } };
  template struct Access<&DxvkPipelineLayout::m_flags>;
  // The friend is inline, so something here has to use it
  auto keepFlagsOf = &flagsOf; }
#define M(x) Dxvk##x
#define DEVICE DxvkDevice
#define IMAGEARG(x) x
#include "body.inc"
void case_up(const Case& c, Result& r) { runCase(c, r); }
