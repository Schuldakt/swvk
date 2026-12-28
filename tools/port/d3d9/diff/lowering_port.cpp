// The port's half of run_lowering.sh: the front end, the pass of shader_lowering.cxx and the shader
// object, driven by the program of tools/port/diff/shader_ir. The converter is the real one.
#include <core/config>
#include <windows.h>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <d3d9/shader_converter.hxx>
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <log/log.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <util/error.hxx>
#include "common.inc"
using namespace dakt::swvk;
namespace ir = dakt::swvk::dxbc_spv::ir;
namespace dakt::swvk { Logger Logger::instance(dakt::string_view{}); }
#define OP(x) ir::Op::make##x
#define E(x) k##x
#define T(x) ir::Type(x)
namespace {
using ShaderBinding = SwvkShaderBinding; using ShaderIo = SwvkShaderIo; using IoVar = SwvkShaderIoVar; using IrShader = SwvkIrShader;
using BindingMap = SwvkShaderBindingMap; using Linkage = SwvkShaderLinkage;
struct PushDataBlock : SwvkPushDataBlock { static constexpr uint32_t kBlocks = kMaxBlockCount; PushDataBlock(const SwvkPushDataBlock& b) : SwvkPushDataBlock(b) { } };
size_t bindingCount(const SwvkPipelineLayoutBuilder& l) { return l.getBindings().size(); }
const SwvkShaderDescriptor& bindingAt(const SwvkPipelineLayoutBuilder& l, size_t i) { return l.getBindings()[i]; }
}
#include "body.inc"
namespace {
std::vector<uint8_t> serialize(const ir::Builder& b) { ir::Serializer s(b); std::vector<uint8_t> d(s.computeSerializedSize()); if (!s.serialize(d)) abort(); return d; }
/// Keeps what the converter returns
struct Converter : SwvkIrShaderConverter {
  Converter(Rc<D3D9ShaderConverter> d3d9, Result& r) : d3d9(std::move(d3d9)), r(r) { }
  void convertShader(ir::Builder& b) override { d3d9->convertShader(b); r.lowered = serialize(b); }
  uint32_t determineResourceIndex(ir::ShaderStage s, ir::ScalarType t, uint32_t space, uint32_t index) const override { return d3d9->determineResourceIndex(s, t, space, index); }
  void dumpSource(const std::string&) const override { }
  std::string getDebugName() const override { return "shader"; }
  Rc<D3D9ShaderConverter> d3d9; Result& r;
};
}
void runPort(const Case& c, const std::vector<uint8_t>&, Result& r) {
  if (c.swvp) { r.error = "software vertex processing is not supported"; return; }
  const std::span code(reinterpret_cast<const uint8_t*>(c.code.data()), c.code.size() * 4);
  dxbc_spv::sm3::ConverterOptions options;
  options.name = "shader"; options.includeDebugNames = true; options.fastFloatEmulation = c.fast;
  options.forceDynamicTextureType = c.dynamic && c.isPs;
  ir::Builder b;
  if (!dxbc_spv::sm3::Converter(dxbc_spv::util::ByteReader(code), options).convertShader(b)) { r.error = "rejected"; return; }
  r.sm3 = serialize(b);
  const D3D9ShaderAnalysis analysis(dxbc_spv::util::ByteReader(code), false);
  if (!analysis) { r.error = "rejected by the analysis"; return; }
  const uint8_t hash[16] = { };
  const D3D9ShaderOptions o{.floatEmulation = c.fast ? D3D9FloatEmulation::kEnabled : D3D9FloatEmulation::kStrict, .forceSamplerTypeSpecConstants = c.dynamic};
  SwvkIrShaderCreateInfo info;
  info.options.flags = SwvkShaderCompileFlags(uint16_t(c.compileFlags)); info.options.spirv = SwvkShaderSpirvFlags(c.spirvFlags);
  info.options.maxUniformBufferSize = c.maxCbvSize; info.options.maxUniformBufferCount = c.maxCbvCount;
  info.options.builtInPushDataOffset = c.builtInOffset; info.options.minStorageBufferAlignment = c.ssboAlignment;
  info.flatShadingInputs = c.findFlatInputs ? analysis.getFlatShadingMask() : c.flatInputs;
  try {
    Rc<SwvkIrShader> shader = makeRc<SwvkIrShader>(info, Rc<SwvkIrShaderConverter>(new Converter(makeRc<D3D9ShaderConverter>(
      SwvkShaderHash(c.isPs ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, uint32_t(code.size()), hash), o, code.first(analysis.getLength()), analysis), r)));
    auto data = shader->getSerializedIr();
    r.ir.assign(data.begin(), data.end());
    runShader(*shader, c, r);
    // The code without a pipeline, and the code for each vertex shader that the game uses
    if (static const char* directory = std::getenv("LINKED_MODULES"); directory && c.findFlatInputs) {
      static int count = 0;
      for (size_t i = 0; i < 2 + c.previous.size(); i++) {
        if (i == 1) continue; // The first one again
        std::ofstream f(std::string(directory) + "/" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(count++) + ".spv", std::ios::binary);
        f.write(reinterpret_cast<const char*>(r.modules[i].data()), std::streamsize(r.modules[i].size() * 4));
      }
    }
  } catch (const SwvkError& e) { r.error = e.msg(); }
}
