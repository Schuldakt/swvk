/// @file shader.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Vertex and pixel shader objects, and the set of shaders of a device
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <mutex>
#include <span>
#include <string>

#include <d3d9/shader.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/shader_converter.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/shader_key.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

D3D9CommonShader::D3D9CommonShader(SwvkDevice&                 device,
                                   const SwvkShaderHash&       key,
                                   const D3D9ShaderAnalysis&   analysis,
                                   const D3D9ShaderCreateInfo& info,
                                   dakt::span<const uint8t>    bytecode)
    : m_analysis(analysis) {
  const dakt::string Name = key.toString();
  Logger::debug(str::format("Compiling shader ", Name));

  // Without a converter, this only looks into the shader cache
  m_shader = device.createCachedShader(Name, info.irCreateInfo, nullptr);

  if (m_shader == nullptr) {
    m_shader = device.createCachedShader(
      Name,
      info.irCreateInfo,
      makeRc<D3D9ShaderConverter>(key, info.shaderOptions, bytecode, analysis));
  }

  device.registerShader(m_shader);
}

auto D3D9ShaderModuleSet::getShaderModule(SwvkDevice&                 device,
                                          const SwvkShaderHash&       key,
                                          const D3D9ShaderAnalysis&   analysis,
                                          const D3D9ShaderCreateInfo& info,
                                          dakt::span<const uint8t> bytecode) -> D3D9CommonShader {
  const dakt::scoped_lock Lock(m_mutex);

  if (const auto Entry = m_modules.find(key); Entry != m_modules.end()) {
    return Entry->second;
  }

  return m_modules.try_emplace(key, device, key, analysis, info, bytecode).first->second;
}

DAKTLIB_END_NAMESPACE_SWVK
