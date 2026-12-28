// Upstream side of the Direct3D 9 differential test: the original code behind a C interface
#include "d3d9/d3d9_constant_set.h"
#include "d3d9/d3d9_monitor.h"
#include "d3d9/d3d9_util.h"
#include "d3d9/d3d9_vertex_declaration.h"
#include "d3d9/d3d9_names.h"
#include "d3d9/d3d9_state.h"

#include <cstring>
#include <sstream>

#include "cases.hxx"

using namespace dxvk;

namespace dxvk { Logger Logger::s_instance(""); }

namespace {
uint32_t floatBits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

void describe(const D3D9VertexDecl& decl, uint32_t fvf, RawDeclaration* out) {
  out->fvf = fvf;
  out->flags = decl.GetFlags().raw();
  out->texcoordMask = decl.GetTexcoordMask();
  out->streamMask = decl.GetStreamMask();
  out->count = uint32_t(decl.GetElements().size());
  for (uint32_t i = 0; i < 16; i++) out->sizes[i] = decl.GetSize(i);
  for (uint32_t i = 0; i < out->count; i++) memcpy(&out->elements[i], &decl.GetElements()[i], 8);
}
}

extern "C" {

void upFormat(uint32_t value, uint32_t* out) {
  auto f = D3D9Format(value);
  auto m = ConvertFormatUnfixed(f);
  auto b = GetFormatAlignedBlockSize(f);
  uint32_t r[] = { uint32_t(m.Format), uint32_t(m.FormatSrgb), m.Aspect, uint32_t(m.Swizzle.r), uint32_t(m.Swizzle.g),
    uint32_t(m.Swizzle.b), uint32_t(m.Swizzle.a), uint32_t(m.ConversionFormatInfo.FormatType),
    uint32_t(m.ConversionFormatInfo.Format), uint32_t(m.ConversionFormatInfo.FormatSrgb), m.IsValid(),
    b.Width, b.Height, b.Depth, IsFourCCFormat(f), IsVendorFormat(f), IsDXTFormat(f), IsSurfaceGetDCCompatibleFormat(f),
    IsDepthFormat(f) | (IsDepthStencilFormat(f) << 1) | (IsLockableDepthStencilFormat(f) << 2),
    uint32_t(GetPackedDepthStencilFormat(f)), GetMonitorFormatBpp(f), IsSupportedAdapterFormat(f) | (IsSupportedModeFormat(f) << 1),
    IsSupportedBackBufferFormat(f), uint32_t(DecodeIndexType(f)) };
  static_assert(std::size(r) == kFormatResults);
  memcpy(out, r, sizeof(r));
}

void upFormatPair(uint32_t a, uint32_t b, uint32_t* out) {
  out[0] = AreFormatsSimilar(D3D9Format(a), D3D9Format(b));
  out[1] = IsSupportedBackBufferFormat(D3D9Format(a), D3D9Format(b), TRUE);
  out[2] = IsSupportedBackBufferFormat(D3D9Format(a), D3D9Format(b), FALSE);
}

void upState(uint32_t v, uint32_t e, uint32_t* out) {
  memset(out, 0, kStateResults * 4);
  uint32_t* o = out;
  *o++ = DecodeBlendFactor(D3DBLEND(v), false);
  *o++ = DecodeBlendFactor(D3DBLEND(v), true);
  *o++ = DecodeBlendOp(D3DBLENDOP(v));
  *o++ = DecodeCompareOp(D3DCMPFUNC(v));
  *o++ = DecodeStencilOp(D3DSTENCILOP(v));
  *o++ = DecodeCullMode(D3DCULL(v));
  *o++ = DecodeFillMode(D3DFILLMODE(v));
  *o++ = DecodeDecltype(D3DDECLTYPE(v));
  *o++ = GetDecltypeSize(D3DDECLTYPE(v));
  *o++ = GetDecltypeCount(D3DDECLTYPE(v));
  *o++ = DecodeFilter(D3DTEXTUREFILTERTYPE(v));
  *o++ = DecodeMipFilter(D3DTEXTUREFILTERTYPE(v));
  *o++ = DecodeAddressMode(D3DTEXTUREADDRESS(v));
  *o++ = GetVertexCount(D3DPRIMITIVETYPE(v), e);
  *o++ = InvalidSampler(v);
  *o++ = RemapSamplerState(v);
  *o++ = IsVSSampler(v);
  *o++ = IsPSSampler(v);
  *o++ = GetTransformIndex(D3DTRANSFORMSTATETYPE(v));
  *o++ = IsPoolManaged(D3DPOOL(v));
  *o++ = ColorWriteIndex(v & 3);
  *o++ = RemapTextureStageStateType(D3DTEXTURESTAGESTATETYPE((v & 31) + 1));
  VkSampleCountFlagBits samples = VkSampleCountFlagBits(0);
  *o++ = DecodeMultiSampleType(D3DMULTISAMPLE_TYPE(v), e & 31, &samples);
  *o++ = samples;
  D3D9BlendState state = { D3DBLEND(v), D3DBLEND(e), D3DBLENDOP_ADD };
  FixupBlendState(state);
  *o++ = state.Src;
  *o++ = state.Dst;
  *o++ = floatBits(GetDepthBufferRValue(VkFormat(v), e & 1 ? 0x10de : 0x1002, e & 2, e & 4));
  VkOffset3D offsets[2] = {{ int(v & 15) - 4, int(e & 15) - 4, 0 }, { int((v >> 4) & 31) - 4, int((e >> 4) & 31) - 4, 1 }};
  *o++ = IsBlitRegionInvalid(offsets, { 16, 12, 1 });
  RECT rect = { LONG(v), LONG(e), LONG(e ^ v), LONG(v + 3) };
  VkOffset3D o3; VkExtent3D e3;
  ConvertRect(rect, o3, e3);
  *o++ = o3.x; *o++ = o3.y; *o++ = o3.z; *o++ = e3.width; *o++ = e3.height; *o++ = e3.depth;
  { auto s = DecodeInputAssemblyState(D3DPRIMITIVETYPE(v)); *o++ = s.primitiveTopology(); *o++ = s.primitiveRestart(); *o++ = s.patchVertexCount(); }
}

void upDeclarationFvf(uint32_t fvf, RawDeclaration* out) {
  D3D9VertexDecl decl(nullptr, DWORD(fvf));
  describe(decl, decl.GetFVF(), out);
}

void upDeclarationElements(const RawElement* elements, uint32_t count, RawDeclaration* out) {
  D3D9VertexDecl decl(nullptr, reinterpret_cast<const D3DVERTEXELEMENT9*>(elements), count);
  describe(decl, decl.GetFVF(), out);
}

void upCopy(RawCopy* c) {
  D3D9ConstantBufferLayout floats;
  if (c->kind == 0) floats = D3D9ConstantBufferLayout(c->maxCount);
  if (c->kind == 1) floats = D3D9ConstantBufferLayout(c->maskLength, c->mask);
  if (c->kind == 2) floats = D3D9ConstantBufferLayout(c->maxCount, c->maskLength, c->mask, c->defCount,
    reinterpret_cast<const D3D9ImmediateFloatConstant*>(c->defs));
  D3D9ConstantBufferCopy copy(floats, D3D9ConstantBufferLayout(1, c->mask), D3D9ConstantBufferLayout(c->boolCount));
  auto sizes = copy.getAllocationSizes(c->floatCount);
  c->sizes[0] = sizes.floatBufferSize; c->sizes[1] = sizes.intBufferSize; c->sizes[2] = sizes.boolBufferSize;
  c->hash = copy.hash();
  for (uint32_t i = 0; i < 256; i++) c->found[i] = floats.findConstant(i).value_or(~0u);
  D3D9ConstantBufferCopyArgs args;
  args.floatBuffer = c->floatOut; args.floatBufferSize = sizes.floatBufferSize + c->padding;
  args.intBuffer = c->intOut; args.intBufferSize = sizes.intBufferSize + c->padding;
  args.boolBuffer = c->boolOut; args.boolBufferSize = sizes.boolBufferSize + c->padding;
  args.floatConstantCount = c->floatCount; args.flushNan = c->flushNan;
  args.constFloatApi = reinterpret_cast<const Vector4*>(c->floats);
  args.constIntApi = reinterpret_cast<const Vector4i*>(c->ints);
  args.constBoolApi = c->bools;
  copy.copyConstantData(args);
}

void upName(int kind, uint32_t value, char* out, size_t size) {
  std::ostringstream s;
  if (kind == 0) s << D3D9Format(value); else s << D3DRENDERSTATETYPE(value);
  strncpy(out, s.str().c_str(), size - 1);
  out[size - 1] = 0;
}


static D3D9SpecData g_spec;
void upSpecReset() { g_spec = D3D9SpecData(); }
void upSpec(const RawSpec* in, void* data, uint32_t* c) {
  const uint32_t* v = in->v;
  c[0] = g_spec.setAlphaCompareOp(VkCompareOp(v[0] % 8));
  c[1] = g_spec.setAlphaPrecision(v[1] % 16);
  c[2] = g_spec.setClipPlaneCount(v[2] % 7);
  c[3] = g_spec.setPointScale(v[3] & 1);
  c[4] = g_spec.setPointSprite(v[3] & 2);
  c[5] = g_spec.setGlobalSpecular(v[3] & 4);
  c[6] = g_spec.setFogMode(v[3] & 8, v[3] & 16, D3DFOGMODE(v[4] % 4), D3DFOGMODE(v[5] % 4));
  c[7] = g_spec.setSamplerProjectionMask(v[6]);
  c[8] = g_spec.setPsSamplers(uint64_t(v[7]) << 32 | v[8], v[9] & 0x1fffff, v[10] & 0x1fffff, v[11] & 0x1fffff, v[12] & 0x1fffff);
  c[9] = g_spec.setVsSamplers(v[9] & 0x1fffff, v[11] & 0x1fffff, v[12] & 0x1fffff);
  c[10] = g_spec.setPsShaderModel(v[13] % 5);
  c[11] = g_spec.setVsBoolConstants(v[14]);
  c[12] = g_spec.setPsBoolConstants(v[15]);
  c[13] = g_spec.setTextureStage(v[16] % 8, D3DTEXTUREOP(v[17] % 28), D3DTEXTUREOP(v[17] / 64 % 28), v[17] >> 16 & 0x3f,
    v[18] & 0x3f, v[19] & 0x3f, v[20] & 0x3f, v[18] >> 8 & 0x3f, v[19] >> 8 & 0x3f, v[20] >> 8 & 0x3f);
  c[14] = v[21] % 4 == 0 ? g_spec.disableTextureStage(v[22] % 8) : 2;
  memcpy(data, &g_spec, sizeof(g_spec));
}
void upLight(const float* light, const float* matrix, void* out) {
  D3DLIGHT9 l; Matrix4 m; memcpy(&l, light, sizeof(l)); memcpy(&m, matrix, sizeof(m));
  D3D9Light r(l, m); memcpy(out, &r, sizeof(r));
}
bool upPlanesEqual(const void* a, const void* b) {
  D3D9ClipPlane x, y; memcpy(&x, a, 16); memcpy(&y, b, 16); return x == y;
}
struct FakeState { D3D9ShaderConstantsVSSoftware* vsConsts; D3D9ShaderConstantsPS* psConsts; };
bool upConstants(int kind, uint32_t* state, uint32_t start, const uint32_t* src, uint32_t count) {
  auto* c = reinterpret_cast<D3D9ShaderConstantsPS*>(state);
  FakeState s = { nullptr, c };
  if (kind == 0) return UpdateStateConstants<D3D9ShaderType::PixelShader, D3D9ConstantType::Float>(&s, start, reinterpret_cast<const float*>(src), count);
  if (kind == 1) return UpdateStateConstants<D3D9ShaderType::PixelShader, D3D9ConstantType::Int>(&s, start, reinterpret_cast<const int*>(src), count);
  return UpdateStateConstants<D3D9ShaderType::PixelShader, D3D9ConstantType::Bool>(&s, start, reinterpret_cast<const BOOL*>(src), count);
}

}
