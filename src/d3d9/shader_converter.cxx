/// @file shader_converter.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Converts Direct3D 9 bytecode to the shaders of the backend
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cassert>
#include <fstream>
#include <ios>
#include <span>
#include <string>
#include <utility>

#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/shader_converter.hxx>
#include <d3d9/shader_lowering.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/util.hxx>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/context.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <log/log.hxx>
#include <sha1/util.hxx>
#include <swtor-vk/shader_key.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

auto computeShaderKey(D3D9ShaderType           type,
                      dakt::span<const uint8t> bytecode,
                      const D3D9ShaderOptions& options) -> SwvkShaderHash {
  // Not the structure itself, which could have padding
  const dakt::array<uint8t, 2> OptionBytes = {
   dakt::to_underlying(options.floatEmulation),
   static_cast<uint8t>(options.forceSamplerTypeSpecConstants),
  };

  const dakt::array Chunks = {
   Sha1Data{   .data = bytecode.data(),    .size = bytecode.size()},
   Sha1Data{.data = OptionBytes.data(), .size = OptionBytes.size()},
  };

  return {getShaderStage(type),
          static_cast<uint32t>(bytecode.size()),
          Sha1Hash::compute(dakt::span<const Sha1Data>(Chunks)).digest()};
}

D3D9ShaderConverter::D3D9ShaderConverter(const SwvkShaderHash&     key,
                                         const D3D9ShaderOptions&  options,
                                         dakt::span<const uint8t>  bytecode,
                                         const D3D9ShaderAnalysis& analysis)
    : m_bytecode(bytecode.begin(), bytecode.end())
    , m_key(key)
    , m_options(options)
    , m_analysis(analysis) {
  assert(bytecode.size() == analysis.getLength());
}

void D3D9ShaderConverter::convertShader(dxbc_spv::ir::Builder& builder) {
  const dakt::string              Name = m_key.toString();

  dxbc_spv::sm3::ConverterOptions options;
  options.name               = Name;
  options.includeDebugNames  = true;
  options.fastFloatEmulation = m_options.floatEmulation == D3D9FloatEmulation::kEnabled;
  options.forceDynamicTextureType =
    m_options.forceSamplerTypeSpecConstants && m_key.stage() == VK_SHADER_STAGE_FRAGMENT_BIT;

  dxbc_spv::sm3::Converter converter(dxbc_spv::util::ByteReader(m_bytecode), options);

  if (!converter.convertShader(builder)) {
    throw SwvkError(str::format("Failed to convert shader: ", Name));
  }

  lowerLegacyInputs(builder, m_analysis);
}

auto D3D9ShaderConverter::determineResourceIndex(dxbc_spv::ir::ShaderStage stage,
                                                 dxbc_spv::ir::ScalarType  type,
                                                 uint32t                   regSpace,
                                                 uint32t regIndex) const -> uint32t {
  switch (type) {
    // The declarations have binding slots already
    case dxbc_spv::ir::ScalarType::kCbv: return regIndex;

    case dxbc_spv::ir::ScalarType::kSrv:
    case dxbc_spv::ir::ScalarType::kSampler:
      return computeTextureBinding(stage == dxbc_spv::ir::ShaderStage::kPixel
                                     ? D3D9ShaderType::kPixelShader
                                     : D3D9ShaderType::kVertexShader,
                                   regIndex);

    default: break;
  }

  Logger::error(str::format("Missing resource index. Shader: ",
                            m_key.toString(),
                            ", regSpace: ",
                            regSpace,
                            ", regIndex: ",
                            regIndex));
  return ~0U;
}

void D3D9ShaderConverter::dumpSource(const dakt::string& path) const {
  dakt::ofstream file(str::toPath(str::format(path, "/", m_key.toString(), ".sm3_dxbc")),
                      dakt::ios_base::binary | dakt::ios_base::trunc);
  const void*    pData = m_bytecode.data();
  file.write(static_cast<const char*>(pData), static_cast<dakt::streamsize>(m_bytecode.size()));
}

auto D3D9ShaderConverter::getDebugName() const -> dakt::string {
  return m_key.toString();
}

DAKTLIB_END_NAMESPACE_SWVK
