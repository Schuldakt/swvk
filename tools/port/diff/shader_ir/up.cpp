// The upstream half: the real converter of d3d9_shader.cpp with its pass, and the shader object.
#include <sstream>
#include "d3d9_shader.cpp"
#include <ir/ir_serialize.h>
#include "common.inc"
using namespace dxvk;
namespace ir = dxbc_spv::ir;
// The differences of the front end are on purpose, and stay
uint32_t g_fixes = UNPATCHED ?
#include "dxbc/generators/front_end_fixes.inc"
  : ~0u;
int      g_steps = 0;
extern const uint32_t g_firstVsSampler = D3D9ShaderResourceMapping::computeTextureBinding(D3D9ShaderType::VertexShader, 0u);
namespace dxvk { Logger Logger::s_instance("up.log"); }
#define OP(x) ir::Op::x
#define E(x) e##x
#define T(x) ir::Type(x)
namespace {
using ShaderBinding = DxvkShaderBinding; using ShaderIo = DxvkShaderIo; using IoVar = DxvkShaderIoVar; using IrShader = DxvkIrShader;
using BindingMap = DxvkShaderBindingMap; using Linkage = DxvkShaderLinkage;
struct PushDataBlock : DxvkPushDataBlock { static constexpr uint32_t kBlocks = MaxBlockCount; PushDataBlock(const DxvkPushDataBlock& b) : DxvkPushDataBlock(b) { } };
size_t bindingCount(const DxvkPipelineLayoutBuilder& l) { return l.getBindings().bindingCount; }
const DxvkShaderDescriptor& bindingAt(const DxvkPipelineLayoutBuilder& l, size_t i) { return l.getBindings().bindings[i]; }
}
#include "body.inc"
namespace {
std::vector<uint8_t> serialize(const ir::Builder& b) { ir::Serializer s(b); std::vector<uint8_t> d(s.computeSerializedSize()); s.serialize(d.data(), d.size()); return d; }
// Keeps what the front end returns
struct Converter : DxvkIrShaderConverter {
  Converter(const Case& c, Result& r, Rc<D3D9ShaderConverter> d3d9) : c(c), r(r), d3d9(std::move(d3d9)) { }
  void convertShader(ir::Builder& b) override {
    if (!d3d9) buildShader(b, Rng{c.seed}, c.isPs); else d3d9->convertShader(b);
    r.lowered = serialize(b);
    // The port gets this shader without the original IDs, and a few passes depend on them
    if (d3d9) { b = ir::Builder(); if (!ir::Deserializer(r.lowered.data(), r.lowered.size()).deserialize(b)) throw UpstreamAssert{"deserializer"}; }
  }
  uint32_t determineResourceIndex(ir::ShaderStage s, ir::ScalarType t, uint32_t space, uint32_t index) const override {
    return d3d9 ? d3d9->determineResourceIndex(s, t, space, index) : 100u * uint32_t(t) + index; }
  void dumpSource(const std::string&) const override { }
  std::string getDebugName() const override { return "shader"; }
  const Case& c; Result& r; Rc<D3D9ShaderConverter> d3d9;
};
}
void runUp(const Case& c, Result& r) {
  g_steps = 0;
  try {
    Rc<D3D9ShaderConverter> d3d9;
    DxvkIrShaderCreateInfo info = { };
    if (!c.code.empty()) {
      dxbc_spv::util::ByteReader reader(c.code.data(), c.code.size() * 4);
      dxbc_spv::sm3::Converter::Options options = { };
      options.name = "shader"; options.includeDebugNames = true; options.fastFloatEmulation = c.fast;
      options.isSWVP = c.swvp && !c.isPs; options.forceDynamicTextureType = c.dynamic && c.isPs;
      ir::Builder b;
      if (!dxbc_spv::sm3::Converter(reader, options).convertShader(b)) { r.error = "rejected"; return; }
      r.sm3 = serialize(b);
      D3D9ShaderAnalysis analysis(reader, c.swvp && !c.isPs);
      if (!analysis) { r.error = "rejected by the analysis"; return; }
      r.flatInputs = analysis.GetFlatShadingMask();
      uint8_t hash[16] = { };
      D3D9ShaderOptions o = { };
      o.isSWVP = c.swvp && !c.isPs; o.d3d9FloatEmulation = c.fast ? D3D9FloatEmulation::Enabled : D3D9FloatEmulation::Strict; o.forceSamplerTypeSpecConstants = c.dynamic;
      d3d9 = new D3D9ShaderConverter(DxvkShaderHash(c.isPs ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, uint32_t(c.code.size() * 4), hash, 16), o, c.code.data(), analysis);
    }
    info.options.flags = DxvkShaderCompileFlags(uint16_t(c.compileFlags)); info.options.spirv = DxvkShaderSpirvFlags(c.spirvFlags);
    info.options.maxUniformBufferSize = c.maxCbvSize; info.options.maxUniformBufferCount = c.maxCbvCount;
    info.options.builtInPushDataOffset = c.builtInOffset; info.options.minStorageBufferAlignment = c.ssboAlignment;
    info.flatShadingInputs = c.findFlatInputs ? r.flatInputs : c.flatInputs;
    Rc<DxvkIrShader> shader = new DxvkIrShader(info, new Converter(c, r, d3d9));
    auto data = shader->getSerializedIr();
    r.ir.assign(data.first, data.first + data.second);
    runShader(*shader, c, r);
  } catch (const UpstreamAssert& e) {
    r.error = e.what;
  } catch (int) {
    r.error = "endless loop in the arithmetic pass";
  } catch (const DxvkError& e) {
    r.error = e.message();
  }
}
