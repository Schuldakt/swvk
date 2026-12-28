// The port's half. The pass of d3d9_shader.cpp is not ported yet, so its result comes from upstream.
#include <core/config>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <log/log.hxx>
#include <swtor-vk/shader_ir.hxx>
#include "common.inc"
extern const uint32_t g_firstVsSampler;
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
struct Converter : SwvkIrShaderConverter {
  Converter(const Case& c, const std::vector<uint8_t>& lowered, Result& r) : c(c), lowered(lowered), r(r) { }
  void convertShader(ir::Builder& b) override {
    if (c.code.empty()) buildShader(b, Rng{c.seed}, c.isPs);
    else if (!ir::Deserializer(lowered).deserialize(b)) abort();
    r.lowered = serialize(b);
  }
  uint32_t determineResourceIndex(ir::ShaderStage s, ir::ScalarType t, uint32_t, uint32_t index) const override {
    if (c.code.empty()) return 100u * uint32_t(t) + index;
    return t == ir::ScalarType::kCbv || s == ir::ShaderStage::kPixel ? index : g_firstVsSampler + index; }
  void dumpSource(const std::string&) const override { }
  std::string getDebugName() const override { return "shader"; }
  const Case& c; const std::vector<uint8_t>& lowered; Result& r;
};
}
void runPort(const Case& c, const std::vector<uint8_t>& lowered, Result& r) {
  if (!c.code.empty()) {
    dxbc_spv::sm3::ConverterOptions options;
    options.name = "shader"; options.includeDebugNames = true; options.fastFloatEmulation = c.fast;
    options.isSwvp = c.swvp && !c.isPs; options.forceDynamicTextureType = c.dynamic && c.isPs;
    ir::Builder b;
    dxbc_spv::util::ByteReader reader(std::span(reinterpret_cast<const uint8_t*>(c.code.data()), c.code.size() * 4));
    if (!dxbc_spv::sm3::Converter(reader, options).convertShader(b)) { r.error = "rejected"; return; }
    r.sm3 = serialize(b);
  }
  SwvkIrShaderCreateInfo info;
  info.options.flags = SwvkShaderCompileFlags(uint16_t(c.compileFlags)); info.options.spirv = SwvkShaderSpirvFlags(c.spirvFlags);
  info.options.maxUniformBufferSize = c.maxCbvSize; info.options.maxUniformBufferCount = c.maxCbvCount;
  info.options.builtInPushDataOffset = c.builtInOffset; info.options.minStorageBufferAlignment = c.ssboAlignment;
  info.flatShadingInputs = c.flatInputs;
  Rc<SwvkIrShader> shader = makeRc<SwvkIrShader>(info, Rc<SwvkIrShaderConverter>(new Converter(c, lowered, r)));
  auto data = shader->getSerializedIr();
  r.ir.assign(data.begin(), data.end());
  runShader(*shader, c, r);
  // From the parts, as the shader cache does it
  Result again;
  SwvkIrShader copy(shader->debugName(), info, shader->getShaderMetadata(), shader->getLayout(), r.ir);
  runShader(copy, c, again);
  if (again.info != r.info || again.names != r.names || again.modules != r.modules) r.error = "differs when created from its parts";
}
