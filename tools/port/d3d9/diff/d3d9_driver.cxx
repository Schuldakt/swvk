/// @file d3d9_driver.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares the Direct3D 9 port with upstream on exhaustive and random inputs
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdio>
#include <cstring>
#include <random>
#include <sstream>
#include <vector>

#include <d3d9/constant_copy.hxx>
#include <d3d9/fake_device.hxx>
#include <d3d9/constant_set.hxx>
#include <d3d9/fixed_function_state.hxx>
#include <d3d9/monitor.hxx>
#include <d3d9/names.hxx>
#include <d3d9/spec_data.hxx>
#include <d3d9/util.hxx>
#include <d3d9/vertex_declaration.hxx>
#include <log/log.hxx>

#include "cases.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance(dakt::string_view{});

namespace {

unsigned long long g_checks = 0, g_failed = 0;

void compare(const char* what, unsigned a, unsigned b, const void* x, const void* y, usize size) {
  g_checks++;
  if (memcmp(x, y, size) != 0 && g_failed++ < 20) {
    auto* p = static_cast<const unsigned char*>(x); auto* q = static_cast<const unsigned char*>(y);
    usize i = 0; while (p[i] == q[i]) i++;
    printf("mismatch: %s (0x%x, 0x%x) at dword %zu: upstream %08x port %08x\n", what, a, b, i / 4,
           reinterpret_cast<const unsigned*>(x)[i / 4], reinterpret_cast<const unsigned*>(y)[i / 4]);
  }
}

void portFormat(uint32t value, uint32t* out) {
  auto f = D3D9Format(value);
  auto m = convertFormatUnfixed(f);
  auto b = getFormatAlignedBlockSize(f);
  uint32t r[] = {uint32t(m.format()), uint32t(m.formatSrgb()), m.aspect, uint32t(m.swizzle.r), uint32t(m.swizzle.g),
    uint32t(m.swizzle.b), uint32t(m.swizzle.a), uint32t(m.conversionFormatInfo.formatType),
    uint32t(m.conversionFormatInfo.format), uint32t(m.conversionFormatInfo.formatSrgb), m.isValid(),
    b.width, b.height, b.depth, isFourCcFormat(f), isVendorFormat(f), isDxtFormat(f), isSurfaceGetDcCompatibleFormat(f),
    uint32t(isDepthFormat(f) | (isDepthStencilFormat(f) << 1) | (isLockableDepthStencilFormat(f) << 2)),
    uint32t(getPackedDepthStencilFormat(f)), getMonitorFormatBpp(f), uint32t(isSupportedAdapterFormat(f) | (isSupportedModeFormat(f) << 1)),
    isSupportedBackBufferFormat(f), uint32t(decodeIndexType(f))};
  static_assert(sizeof(r) == kFormatResults * 4);
  memcpy(out, r, sizeof(r));
}

void portState(uint32t v, uint32t e, uint32t* out) {
  memset(out, 0, kStateResults * 4);
  uint32t* o = out;
  *o++ = decodeBlendFactor(D3DBLEND(v), false);
  *o++ = decodeBlendFactor(D3DBLEND(v), true);
  *o++ = decodeBlendOp(D3DBLENDOP(v));
  *o++ = decodeCompareOp(D3DCMPFUNC(v));
  *o++ = decodeStencilOp(D3DSTENCILOP(v));
  *o++ = decodeCullMode(D3DCULL(v));
  *o++ = decodeFillMode(D3DFILLMODE(v));
  *o++ = decodeDecltype(D3DDECLTYPE(v));
  *o++ = getDecltypeSize(D3DDECLTYPE(v));
  *o++ = getDecltypeCount(D3DDECLTYPE(v));
  *o++ = decodeFilter(D3DTEXTUREFILTERTYPE(v));
  *o++ = decodeMipFilter(D3DTEXTUREFILTERTYPE(v));
  *o++ = decodeAddressMode(D3DTEXTUREADDRESS(v));
  *o++ = getVertexCount(D3DPRIMITIVETYPE(v), e);
  *o++ = isInvalidSampler(v);
  *o++ = remapSamplerState(v);
  *o++ = isVsSampler(v);
  *o++ = isPsSampler(v);
  *o++ = getTransformIndex(D3DTRANSFORMSTATETYPE(v));
  *o++ = isPoolManaged(D3DPOOL(v));
  *o++ = colorWriteIndex(v & 3);
  *o++ = uint32t(remapTextureStageStateType(D3DTEXTURESTAGESTATETYPE((v & 31) + 1)));
  VkSampleCountFlagBits samples = VkSampleCountFlagBits(0);
  *o++ = decodeMultiSampleType(D3DMULTISAMPLE_TYPE(v), e & 31, &samples);
  *o++ = samples;
  D3D9BlendState state = {D3DBLEND(v), D3DBLEND(e), D3DBLENDOP_ADD};
  fixupBlendState(state);
  *o++ = state.src;
  *o++ = state.dst;
  *o++ = dakt::bit_cast<uint32t>(getDepthBufferRValue(VkFormat(v), e & 1 ? 0x10de : 0x1002, e & 2, e & 4));
  dakt::array<VkOffset3D, 2> offsets = {VkOffset3D{int(v & 15) - 4, int(e & 15) - 4, 0},
                                        VkOffset3D{int((v >> 4) & 31) - 4, int((e >> 4) & 31) - 4, 1}};
  *o++ = isBlitRegionInvalid(offsets, {16, 12, 1});
  RECT rect = {LONG(v), LONG(e), LONG(e ^ v), LONG(v + 3)};
  VkOffset3D o3; VkExtent3D e3;
  convertRect(rect, o3, e3);
  *o++ = o3.x; *o++ = o3.y; *o++ = o3.z; *o++ = e3.width; *o++ = e3.height; *o++ = e3.depth;
  { auto s = decodeInputAssemblyState(D3DPRIMITIVETYPE(v)); *o++ = s.primitiveTopology(); *o++ = s.primitiveRestart(); *o++ = s.patchVertexCount(); }
}

void describe(const D3D9VertexDecl& decl, RawDeclaration* out) {
  out->fvf = decl.getFvf();
  out->flags = decl.getFlags().raw();
  out->texcoordMask = decl.getTexcoordMask();
  out->streamMask = decl.getStreamMask();
  out->count = uint32t(decl.getElements().size());
  for (uint32t i = 0; i < 16; i++) out->sizes[i] = decl.getSize(i);
  for (uint32t i = 0; i < out->count; i++) memcpy(&out->elements[i], &decl.getElements()[i], 8);
}

void portCopy(RawCopy* c) {
  dakt::span<const uint32t> mask(c->mask, c->maskLength);
  D3D9ConstantBufferLayout floats;
  if (c->kind == 0) floats = D3D9ConstantBufferLayout(c->maxCount);
  if (c->kind == 1) floats = D3D9ConstantBufferLayout(mask);
  if (c->kind == 2) floats = D3D9ConstantBufferLayout(c->maxCount, mask,
    {reinterpret_cast<const D3D9ImmediateFloatConstant*>(c->defs), c->defCount});
  D3D9ConstantBufferCopy copy(floats, D3D9ConstantBufferLayout(mask.first(1)), D3D9ConstantBufferLayout(c->boolCount));
  auto sizes = copy.getAllocationSizes(c->floatCount);
  c->sizes[0] = sizes.floatBufferSize; c->sizes[1] = sizes.intBufferSize; c->sizes[2] = sizes.boolBufferSize;
  c->hash = copy.hash();
  for (uint32t i = 0; i < 256; i++) c->found[i] = floats.findConstant(i).value_or(~0u);
  D3D9ConstantBufferCopyArgs args;
  args.floatBuffer = {static_cast<dakt::byte*>(c->floatOut), sizes.floatBufferSize + c->padding};
  args.intBuffer = {static_cast<dakt::byte*>(c->intOut), sizes.intBufferSize + c->padding};
  args.boolBuffer = {static_cast<dakt::byte*>(c->boolOut), sizes.boolBufferSize + c->padding};
  args.floatConstantCount = c->floatCount; args.flushNan = c->flushNan;
  args.constFloatApi = {reinterpret_cast<const Vector4*>(c->floats), 256};
  args.constIntApi = {reinterpret_cast<const Vector4i*>(c->ints), 32};
  args.constBoolApi = {c->bools, 64};
  copy.copyConstantData(args);
}

void formats(dakt::mt19937& rng) {
  // Every FOURCC that upstream names is below; the rest of the values are dense or random
  dakt::vector<uint32t> values;
  for (uint32t i = 0; i < 1000; i++) values.push_back(i);
  const char codes[] = "UYVYRGBGYUY2GRGBDXT1DXT2DXT3DXT4DXT5MET1ATI1ATI2INSTDF24DF16NULLGET4GET1NVDBA2M1A2M0ATOCINTZRAWZRESZ"
                       "NV11NV12P010P016Y210Y216Y410AYUVYV12420OAI44IA44CENTR2VBCOPMSSAANVCSNVHSNVHUEXT1FXT1GXT1HXT1AL16AR16 R16 L16";
  dakt::vector<uint32t> named(values.begin(), values.begin() + 200);
  for (usize i = 0; i + 4 < sizeof(codes); i += 4) { uint32t v; memcpy(&v, codes + i, 4); values.push_back(v); named.push_back(v); }
  for (int i = 0; i < 20000; i++) values.push_back(rng());
  for (uint32t v : values) {
    uint32t a[kFormatResults], b[kFormatResults];
    upFormat(v, a); portFormat(v, b);
    compare("format", v, 0, a, b, sizeof(a));
    char x[64] = {}, y[64] = {};
    dakt::ostringstream s; s << D3D9Format(v);
    upName(0, v, x, 64); strncpy(y, s.str().c_str(), 63);
    compare("format name", v, 0, x, y, 64);
  }
  for (uint32t v : named) for (uint32t w : named) {
    uint32t a[3], b[3] = {areFormatsSimilar(D3D9Format(v), D3D9Format(w)), isSupportedBackBufferFormat(D3D9Format(v), D3D9Format(w), true),
                          isSupportedBackBufferFormat(D3D9Format(v), D3D9Format(w), false)};
    upFormatPair(v, w, a);
    compare("format pair", v, w, a, b, sizeof(a));
  }
  for (uint32t v = 0; v < 1000; v++) {
    char x[64] = {}, y[64] = {};
    dakt::ostringstream s; s << D3DRENDERSTATETYPE(v);
    upName(1, v, x, 64); strncpy(y, s.str().c_str(), 63);
    compare("render state name", v, 0, x, y, 64);
  }
}

void states(dakt::mt19937& rng) {
  for (uint32t i = 0; i < 2000000; i++) {
    // Small values first, then values above the enumerations. A product of 3 and an address mode
    // must not wrap around, which is what upstream computes.
    uint32t v = i < 600 ? i : rng() % (i % 2 ? 600 : 0x10000000), e = rng() % 600;
    uint32t a[kStateResults], b[kStateResults];
    upState(v, e, a); portState(v, e, b);
    compare("state", v, e, a, b, sizeof(a));
  }
}

void declarations(dakt::mt19937& rng) {
  for (int i = 0; i < 2000000; i++) {
    RawDeclaration a = {}, b = {};
    uint32t fvf = rng();
    upDeclarationFvf(fvf, &a); describe(D3D9VertexDecl(nullptr, DWORD(fvf)), &b);
    compare("declaration from FVF", fvf, 0, &a, &b, sizeof(a));

    // Back to an FVF code, from elements that are mostly the ones that have one
    RawDeclaration c = {}, d = {};
    uint32t count = a.count;
    RawElement elements[64];
    memcpy(elements, a.elements, sizeof(elements));
    for (uint32t n = rng() % 3; n != 0; n--) {
      RawElement& e = elements[rng() % (count + 1)];
      if (&e == &elements[count]) count++;
      e = {uint16t(rng() % 16), uint16t(rng() % 256), uint8t(rng() % 18), 0, uint8t(rng() % 14), uint8t(rng() % 11)};
      if (rng() % 2) e.usageIndex %= 2;
      if (rng() % 2) e.type %= 5;
    }
    upDeclarationElements(elements, count, &c);
    describe(D3D9VertexDecl(nullptr, dakt::span(reinterpret_cast<const D3DVERTEXELEMENT9*>(elements), count)), &d);
    compare("declaration from elements", count, c.fvf, &c, &d, sizeof(c));
  }
}

void copies(dakt::mt19937& rng) {
  struct alignas(64) Out { unsigned char f[6144], i[1024], b[1024]; };
  static Out x, y;
  for (int n = 0; n < 300000; n++) {
    uint32t mask[8], bools[64]; float floats[1024]; int ints[128];
    for (auto& m : mask) { uint32t k = rng() % 5; m = k == 0 ? 0 : k == 1 ? ~0u : k == 2 ? rng() : k == 3 ? rng() & rng() & rng() : ~0u << (rng() % 32); }
    for (auto& v : bools) v = rng();
    for (auto& v : ints) v = int(rng());
    // Raw bits, so NaN of every kind
    for (auto& v : floats) v = dakt::bit_cast<float>(rng() % 8 ? uint32t(rng()) : 0xFF800000u | uint32t(rng()));
    dakt::vector<RawConstant> defs(rng() % 40);
    uint32t base = rng() % 256;
    for (auto& d : defs) { d.index = rng() % 2 ? rng() % 280 : base + rng() % 16; for (auto& v : d.value) v = dakt::bit_cast<float>(uint32t(rng())); }

    RawCopy c = {};
    c.kind = n % 3; c.maxCount = 1 + rng() % 256; c.maskLength = 1 + rng() % 8; c.defCount = uint32t(defs.size());
    c.floatCount = rng() % 300; c.boolCount = 4 * (rng() % 9); c.mask = mask; c.defs = defs.data();
    c.floats = floats; c.ints = ints; c.bools = bools; c.flushNan = rng() % 2; c.padding = 16 * (rng() % 9);
    RawCopy d = c;
    memset(&x, 0xCD, sizeof(x)); memset(&y, 0xCD, sizeof(y));
    c.floatOut = x.f; c.intOut = x.i; c.boolOut = x.b;
    d.floatOut = y.f; d.intOut = y.i; d.boolOut = y.b;
    upCopy(&c); portCopy(&d);
    compare("constant data", n, c.kind, &x, &y, sizeof(x));
    compare("constant sizes", n, c.kind, c.sizes, d.sizes, sizeof(c.sizes));
    compare("constant layout hash", n, c.kind, &c.hash, &d.hash, 8);
    compare("constant lookup", n, c.kind, c.found, d.found, sizeof(c.found));
  }
}

void specData(dakt::mt19937& rng) {
  D3D9SpecData g;
  upSpecReset();
  for (int n = 0; n < 1000000; n++) {
    RawSpec in; static RawSpec last = {};
    // Repeat many of the parameters, so that setters report no change as well
    for (int i = 0; i < 24; i++) in.v[i] = rng() % 3 ? last.v[i] : uint32t(rng());
    last = in;
    const uint32t* v = in.v; uint32t a[15], c[15]; D3D9SpecData up;
    upSpec(&in, &up, a);
    c[0] = g.setAlphaCompareOp(VkCompareOp(v[0] % 8));
    c[1] = g.setAlphaPrecision(v[1] % 16);
    c[2] = g.setClipPlaneCount(v[2] % 7);
    c[3] = g.setPointScale(v[3] & 1);
    c[4] = g.setPointSprite(v[3] & 2);
    c[5] = g.setGlobalSpecular(v[3] & 4);
    c[6] = g.setFogMode(v[3] & 8, v[3] & 16, D3DFOGMODE(v[4] % 4), D3DFOGMODE(v[5] % 4));
    c[7] = g.setSamplerProjectionMask(v[6]);
    c[8] = g.setPsSamplers(uint64t(v[7]) << 32 | v[8], v[9] & 0x1fffff, v[10] & 0x1fffff, v[11] & 0x1fffff, v[12] & 0x1fffff);
    c[9] = g.setVsSamplers(v[9] & 0x1fffff, v[11] & 0x1fffff, v[12] & 0x1fffff);
    c[10] = g.setPsShaderModel(v[13] % 5);
    c[11] = g.setVsBoolConstants(v[14]);
    c[12] = g.setPsBoolConstants(v[15]);
    c[13] = g.setTextureStage(v[16] % 8, {D3DTEXTUREOP(v[17] % 28), D3DTEXTUREOP(v[17] / 64 % 28), v[17] >> 16 & 0x3f,
      {v[18] & 0x3f, v[19] & 0x3f, v[20] & 0x3f}, {v[18] >> 8 & 0x3f, v[19] >> 8 & 0x3f, v[20] >> 8 & 0x3f}});
    c[14] = v[21] % 4 == 0 ? g.disableTextureStage(v[22] % 8) : 2;
    compare("spec data", n, 0, &up, &g, sizeof(g));
    compare("spec data changes", n, 0, a, c, sizeof(a));
  }
}

void lights(dakt::mt19937& rng) {
  dakt::uniform_real_distribution<float> dist(-10.0F, 10.0F);
  for (int n = 0; n < 300000; n++) {
    D3DLIGHT9 l = {}; float m[16];
    static_assert(sizeof(l) == 104);
    float raw[26]; for (float& f : raw) f = dist(rng);
    raw[0] = dakt::bit_cast<float>(uint32t(1 + n % 3));
    for (float& f : m) f = dist(rng);
    memcpy(&l, raw, sizeof(l));
    Matrix4 matrix; memcpy(&matrix, m, sizeof(m));
    unsigned char a[sizeof(D3D9Light)]; upLight(raw, m, a);
    D3D9Light b(l, matrix);
    compare("light", n, 0, a, &b, sizeof(b));
    uint32t p[4], q[4]; for (int i = 0; i < 4; i++) { p[i] = rng() % 2 ? 0 : 0x80000000u | (rng() % 2 ? 0x7fc00000 : 0); q[i] = rng() % 8 ? p[i] : 0; }
    bool x = upPlanesEqual(p, q), y = dakt::bit_cast<D3D9ClipPlane>(p) == dakt::bit_cast<D3D9ClipPlane>(q);
    compare("clip plane", n, 0, &x, &y, 1);
  }
}

void constantUpdates(dakt::mt19937& rng) {
  static D3D9ShaderConstantsPs a = {}, b = {};
  for (int n = 0; n < 300000; n++) {
    int kind = n % 3; uint32t limit = kind == 0 ? 224 : 16;
    uint32t start = rng() % limit, count = 1 + rng() % (limit - start), src[1024];
    for (auto& v : src) v = rng() % 3;
    if (rng() % 2 && kind != 2) memcpy(src, kind == 0 ? (void*)&a.fConsts[start] : (void*)&a.iConsts[start], count * 16);
    if (rng() % 4 == 0) src[rng() % (count * 4)] ^= 0x80000000u;
    bool x = upConstants(kind, reinterpret_cast<uint32t*>(&a), start, src, count), y = true;
    if (kind == 0) y = updateConstants(dakt::span<Vector4>(b.fConsts).subspan(start, count), dakt::span<const Vector4>(reinterpret_cast<Vector4*>(src), count));
    if (kind == 1) y = updateConstants(dakt::span<Vector4i>(b.iConsts).subspan(start, count), dakt::span<const Vector4i>(reinterpret_cast<Vector4i*>(src), count));
    if (kind == 2) updateBoolConstants(b.bConsts, start, {reinterpret_cast<const BOOL*>(src), count});
    compare("constant update", n, kind, &a, &b, sizeof(a));
    compare("constant change", n, kind, &x, &y, 1);
  }
}

} // namespace

auto run() -> int {
  dakt::mt19937 rng(1);
  formats(rng); printf("formats and names done, %llu mismatches\n", g_failed);
  states(rng); printf("states done, %llu mismatches\n", g_failed);
  declarations(rng); printf("declarations done, %llu mismatches\n", g_failed);
  copies(rng); printf("constant buffers done, %llu mismatches\n", g_failed);
  specData(rng); lights(rng); constantUpdates(rng);
  printf("%llu checks, %llu mismatches\n", g_checks, g_failed);
  return g_failed != 0;
}

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int { return dakt::swvk::run(); }
