// Upstream side of the shader comparison: the original validator, analysis and fixed-function
// shaders behind a C interface
#include "d3d9/d3d9_device.h"
#include "d3d9/d3d9_fixed_function.h"
#include "d3d9/d3d9_shader_analysis.h"
#include "d3d9/d3d9_shader_validator.h"

#include <cstring>

#include "shader_cases.hxx"

using namespace dxvk;

namespace dxvk { Logger Logger::s_instance(""); }

namespace {
void describe(const D3D9ConstantBufferLayout& layout, RawLayout* out) {
  out->minCount = layout.computeConstantCount(0);
  out->maxCount = layout.computeConstantCount(~0u);
  out->halfCount = layout.computeConstantCount(out->maxCount / 2);
  out->dynamic = layout.isDynamicallyIndexed();
  auto defined = layout.getShaderDefinedConstants();
  out->definedCount = 0;
  if (defined) {
    // The count is not public: it is the end of the last range that has them
    for (uint32_t i = 0; i < layout.getRangeCount(); i++)
      if (auto r = layout.getRange(i); r.isShaderDefined)
        out->definedCount = std::max<uint32_t>(out->definedCount, r.srcIndex + r.count);
    memcpy(out->defined, defined, 16 * std::min(32u, out->definedCount));
  }
  for (uint32_t i = 0; i < kLookups; i++) out->found[i] = layout.isDynamicallyIndexed() ? 0 : layout.findConstant(i).value_or(~0u);
}
}

extern "C" {

void upAnalyze(const uint32_t* words, size_t size, bool swvp, RawAnalysis* out) {
  D3D9ShaderAnalysis a(dxbc_spv::util::ByteReader(words, size), swvp);
  memset(out, 0, sizeof(*out));
  out->valid = bool(a);
  out->shaderType = uint32_t(a.GetShaderInfo().getType());
  out->major = a.GetShaderInfo().getVersion().first;
  out->minor = a.GetShaderInfo().getVersion().second;
  out->length = a.GetLength();
  auto& c = a.GetConstantsInfo();
  out->floats = c.floatCount; out->ints = c.intCount; out->bools = c.boolCount;
  out->boolMask = c.boolMask; out->dynamic = c.floatsAccessedDynamically;
  auto& d = a.GetImmediateConstants();
  out->definedFloats = d.floatCount; out->definedInts = d.intCount; out->definedBools = d.boolCount;
  out->renderTargets = a.GetRenderTargetMask(); out->samplers = a.GetSamplerMask();
  out->flatShading = a.GetFlatShadingMask();
  auto& s = a.GetInputSignature();
  out->inputs = s.size();
  for (uint32_t i = 0; i < s.size(); i++) out->semantics[i] = uint32_t(s.get(i).usage) << 8 | s.get(i).index;
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t f = s.find({ dxbc_spv::sm3::SemanticUsage(i >> 4), i & 15 });
    out->found[i] = f < s.size() ? f : ~0u; // How the device tests it
  }
  if (!a) return;
  out->layout = a.GetConstantLayout();
  for (int i = 0; i < 3; i++) describe(a.GetConstantLayout()->getLayout(D3D9ConstantType(i)), &out->layouts[i]);
  auto sizes = a.GetConstantLayout()->getAllocationSizes(77);
  out->sizes[0] = sizes.floatBufferSize; out->sizes[1] = sizes.intBufferSize; out->sizes[2] = sizes.boolBufferSize;
}

static uint32_t g_call;
static HRESULT STDMETHODCALLTYPE record(const char* file, UINT line, DWORD unknown, D3D9ShaderValidatorMessage id, const char* message, void* user) {
  auto* out = static_cast<RawValidation*>(user);
  RawReport& r = out->reports[out->reportCount++ % 8];
  r.call = g_call; r.line = line; r.unknown = unknown; r.id = uint32_t(id); r.file = file;
  strncpy(r.message, message, 255);
  return S_OK;
}

void upValidate(const RawCall* calls, uint32_t count, RawValidation* out) {
  memset(out, 0, sizeof(*out));
  Com<D3D9ShaderValidator> v = new D3D9ShaderValidator();
  for (g_call = 0; g_call < count; g_call++) {
    const RawCall& c = calls[g_call];
    out->results[g_call] = c.kind == 0 ? v->Begin(record, out, 0)
      : c.kind == 1 ? v->Instruction(c.file, c.line, reinterpret_cast<const DWORD*>(c.tokens), c.count) : v->End();
  }
}

bool upAccepts(const RawCall* calls, uint32_t count) {
  Com<D3D9ShaderValidator> v = new D3D9ShaderValidator();
  bool ok = true;
  for (uint32_t i = 0; i < count; i++) {
    const RawCall& c = calls[i];
    ok &= (c.kind == 0 ? v->Begin(nullptr, nullptr, 0)
      : c.kind == 1 ? v->Instruction(c.file, c.line, reinterpret_cast<const DWORD*>(c.tokens), c.count) : v->End()) == D3D_OK;
  }
  return ok;
}

void upFixedFunction(int kind, RawModule* out) {
  memset(out, 0, sizeof(*out));
  // Only the options of the device are read
  static auto* device = static_cast<D3D9DeviceEx*>(calloc(1, sizeof(D3D9DeviceEx)));
  const_cast<bool&>(device->GetOptions()->forceSampleRateShading) = kind == 2;
  D3D9FFShaderModuleSet set(device);
  Rc<DxvkShader> s = kind == 0 ? set.GetShader<D3D9ShaderType::VertexShader>() : set.GetShader<D3D9ShaderType::PixelShader>();
  auto m = s->getShaderMetadata();
  auto l = s->getLayout();
  out->stage = m.stage; out->specMask = m.specConstantMask; out->inputs = m.inputs.getVarCount(); out->outputs = m.outputs.getVarCount();
  out->flat = m.flatShadingInputs; out->sampleRate = m.flags.test(DxvkShaderFlag::HasSampleRateShading);
  strncpy(out->name, s->debugName().c_str(), 31);
  out->pushMask = l.getPushDataMask();
  for (uint32_t i = 0; i < 6; i++) if (out->pushMask >> i & 1) {
    auto b = l.getPushDataBlock(i);
    out->push[i][0] = b.getStageMask(); out->push[i][1] = b.getOffset(); out->push[i][2] = b.getSize(); out->push[i][3] = uint32_t(b.getResourceDwordMask());
  }
  out->heapCount = l.getSamplerHeapBindingCount();
  if (out->heapCount) { auto h = l.getSamplerHeapBinding(0); out->heap[0] = h.getStageMask(); out->heap[1] = h.getSet(); out->heap[2] = h.getBinding(); }
  auto r = l.getBindings();
  out->bindingCount = r.bindingCount;
  for (uint32_t i = 0; i < r.bindingCount && i < 16; i++) {
    auto& b = r.bindings[i];
    uint32_t v[] = { uint32_t(b.getDescriptorType()), b.getDescriptorCount(), b.getStageMask(), b.getResourceIndex(), uint32_t(b.getViewType()),
      b.isMultisampled(), b.isUniformBuffer(), b.usesDescriptor(), b.getAccess(), b.getSet(), b.getBinding(), b.getBlockOffset() };
    memcpy(out->bindings[i].v, v, sizeof(v));
  }
}

uint32_t upFixedFunctionInputs(uint32_t* out) {
  auto& s = GetFixedFunctionIsgn();
  for (uint32_t i = 0; i < s.size(); i++) out[i] = uint32_t(s.get(i).usage) << 8 | s.get(i).index;
  return s.size();
}

}
