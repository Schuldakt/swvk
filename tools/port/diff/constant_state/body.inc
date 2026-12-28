// The same operations for both halves. N(x) is the type x of this half.
namespace {
template<typename T> T load(const uint32_t* in) { T t; memcpy(static_cast<void*>(&t), in, sizeof(T)); return t; }
template<typename T> uint32_t* store(uint32_t* out, const T& t) { out[(sizeof(T) - 1) / 4] = 0; memcpy(out, &t, sizeof(T)); return out + (sizeof(T) + 3) / 4; }
template<void (*F)(const uint32_t*, uint32_t*)> void batch(const uint32_t* in, uint32_t* out, size_t n) { for (size_t i = 0; i < n; i++) F(in + i * kIn, out + i * kOut); }

using IA = N(InputAssemblyState); using RS = N(RasterizerState); using MS = N(MultisampleState); using SO = N(StencilOp);
using DS = N(DepthStencilState); using LO = N(LogicOpState); using BM = N(BlendMode);
using VA = N(VertexAttribute); using VB = N(VertexBinding); using VI = N(VertexInput); using PA = N(PackedVertexAttribute); using PB = N(PackedVertexBinding);

uint32_t* get(uint32_t* o, const IA& s) { *o++ = s.primitiveTopology(); *o++ = s.primitiveRestart(); *o++ = s.patchVertexCount(); return o; }
uint32_t* get(uint32_t* o, const RS& s) { *o++ = s.polygonMode(); *o++ = s.cullMode(); *o++ = s.frontFace(); *o++ = s.depthClip(); *o++ = s.conservativeMode(); *o++ = s.sampleCount(); *o++ = s.flatShading(); *o++ = s.lineMode(); return o; }
uint32_t* get(uint32_t* o, const MS& s) { *o++ = s.sampleMask(); *o++ = s.alphaToCoverage(); return o; }
uint32_t* get(uint32_t* o, const SO& s) { *o++ = s.failOp(); *o++ = s.passOp(); *o++ = s.depthFailOp(); *o++ = s.compareOp(); *o++ = s.compareMask(); *o++ = s.writeMask(); return o; }
uint32_t* get(uint32_t* o, const DS& s) { *o++ = s.depthTest(); *o++ = s.depthWrite(); *o++ = s.stencilTest(); *o++ = s.depthCompareOp(); o = store(o, s.stencilOpFront()); return store(o, s.stencilOpBack()); }
uint32_t* get(uint32_t* o, const LO& s) { *o++ = s.logicOpEnable(); *o++ = s.logicOp(); return o; }
uint32_t* get(uint32_t* o, const BM& s) { *o++ = s.blendEnable(); *o++ = s.colorSrcFactor(); *o++ = s.colorDstFactor(); *o++ = s.colorBlendOp(); *o++ = s.alphaSrcFactor(); *o++ = s.alphaDstFactor(); *o++ = s.alphaBlendOp(); *o++ = s.writeMask(); return o; }

// The setters run on random bits, so that a setter that touches anything else is found. in[0] to
// in[3] are the state, in[4] picks the setters, the rest are full-range arguments.
void setIa(const uint32_t* in, uint32_t* out) { auto s = load<IA>(in); uint32_t m = in[4];
  if (m & 1) s.setPrimitiveTopology(VkPrimitiveTopology(in[5])); if (m & 2) s.setPrimitiveRestart(in[6] & 1); if (m & 4) s.setPatchVertexCount(in[7]); get(store(out, s), s); }
void newIa(const uint32_t* in, uint32_t* out) { IA s(VkPrimitiveTopology(in[0]), in[1] & 1); get(store(out, s), s); }
void setRs(const uint32_t* in, uint32_t* out) { auto s = load<RS>(in); uint32_t m = in[4];
  if (m & 1) s.setPolygonMode(VkPolygonMode(in[5])); if (m & 2) s.setCullMode(in[6]); if (m & 4) s.setFrontFace(VkFrontFace(in[7])); if (m & 8) s.setDepthClip(in[8] & 1);
  if (m & 16) s.setConservativeMode(VkConservativeRasterizationModeEXT(in[9])); if (m & 32) s.setSampleCount(in[10]); if (m & 64) s.setFlatShading(in[11] & 1);
  if (m & 128) s.setLineMode(VkLineRasterizationModeEXT(in[12])); get(store(out, s), s); }
void setMs(const uint32_t* in, uint32_t* out) { auto s = load<MS>(in); uint32_t m = in[4]; if (m & 1) s.setSampleMask(uint16_t(in[5])); if (m & 2) s.setAlphaToCoverage(in[6] & 1); get(store(out, s), s); }
void setSo(const uint32_t* in, uint32_t* out) { auto s = load<SO>(in); uint32_t m = in[4];
  if (m & 1) s.setFailOp(VkStencilOp(in[5])); if (m & 2) s.setPassOp(VkStencilOp(in[6])); if (m & 4) s.setDepthFailOp(VkStencilOp(in[7])); if (m & 8) s.setCompareOp(VkCompareOp(in[8]));
  if (m & 16) s.setCompareMask(uint8_t(in[9])); if (m & 32) s.setWriteMask(uint8_t(in[10])); get(store(out, s), s); }
void eqSo(const uint32_t* in, uint32_t* out) { uint32_t w = in[0]; if (in[1] & 1) w ^= 1u << (in[2] % 32); auto a = load<SO>(in), b = load<SO>(&w); out[0] = a.eq(b); out[1] = b.eq(a); out[2] = a.eq(a); }
void setDs(const uint32_t* in, uint32_t* out) { auto s = load<DS>(in); uint32_t m = in[4];
  if (m & 1) s.setDepthTest(in[5] & 1); if (m & 2) s.setDepthWrite(in[6] & 1); if (m & 4) s.setStencilTest(in[7] & 1); if (m & 8) s.setDepthCompareOp(VkCompareOp(in[8]));
  if (m & 16) s.setStencilOpFront(load<SO>(in + 9)); if (m & 32) s.setStencilOpBack(load<SO>(in + 10)); get(store(out, s), s); }
void normDs(const uint32_t* in, uint32_t* out) { auto s = load<DS>(in); s.normalize(); out = store(out, s); s.normalize(); store(out, s); }
// Mostly keep, always, never and small masks, which the normalization looks for
void normDsLikely(const uint32_t* in, uint32_t* out) {
  auto op = [](uint32_t r) { static const uint32_t c[] = { 7, 7, 0, 2, 1, 3, 4, 6 }; SO s = SO(); auto k = [&](int i) { uint32_t v = r >> i & 7; return VkStencilOp(v < 5 ? 0 : v); };
    s.setFailOp(k(0)); s.setPassOp(k(3)); s.setDepthFailOp(k(6)); s.setCompareOp(VkCompareOp(c[r >> 9 & 7])); s.setCompareMask(uint8_t(r >> 12)); s.setWriteMask((r >> 20 & 3) ? uint8_t(r >> 22) : 0); return s; };
  static const uint32_t d[] = { 7, 7, 0, 2, 1, 3, 4, 6 }; DS s = DS(); s.setDepthTest(in[0] & 1); s.setDepthWrite(in[0] & 2); s.setStencilTest(in[0] & 12); s.setDepthCompareOp(VkCompareOp(d[in[0] >> 4 & 7]));
  s.setStencilOpFront(op(in[1])); s.setStencilOpBack(op(in[2])); s.normalize(); get(store(out, s), s); }
void setLo(const uint32_t* in, uint32_t* out) { auto s = load<LO>(in); if (in[4] & 1) s.setLogicOp(in[5] & 1, VkLogicOp(in[6])); get(store(out, s), s); }
void setBm(const uint32_t* in, uint32_t* out) { auto s = load<BM>(in); uint32_t m = in[4];
  if (m & 1) s.setBlendEnable(in[5] & 1); if (m & 2) s.setColorOp(VkBlendFactor(in[6]), VkBlendFactor(in[7]), VkBlendOp(in[8])); if (m & 4) s.setAlphaOp(VkBlendFactor(in[9]), VkBlendFactor(in[10]), VkBlendOp(in[11]));
  if (m & 8) s.setWriteMask(in[12]); get(store(out, s), s); }
uint32_t* vertex(uint32_t* o, const VI& v) { auto a = v.attribute(); *o++ = a.location; *o++ = a.binding; *o++ = a.format; *o++ = a.offset; auto b = v.binding(); *o++ = b.binding; *o++ = b.extent; *o++ = b.inputRate; *o++ = b.divisor; return o; }
void newVi(const uint32_t* in, uint32_t* out) {
  uint32_t shift = in[8] % 32; // small numbers too, which fit
  VA a; a.location = in[0] >> shift; a.binding = in[1] >> shift; a.format = VkFormat(in[2] >> shift); a.offset = in[3] >> shift;
  VB b; b.binding = in[4] >> shift; b.extent = in[5] >> shift; b.inputRate = VkVertexInputRate(in[6] >> shift); b.divisor = in[7] >> shift;
  VI x(a), y(b); out = vertex(store(out, x), x); vertex(store(out, y), y); }
void packVi(const uint32_t* in, uint32_t* out) { auto a = load<PA>(in).unpack(); auto b = load<PB>(in + 1).unpack(); PA pa(a); PB pb(b); out = store(store(out, pa), pb); *out++ = pa.location; *out++ = pa.binding; *out++ = pa.format; *out++ = pa.offset; *out++ = pa.reserved; *out++ = pb.binding; *out++ = pb.extent; *out++ = pb.inputRate; *out++ = pb.divisor; }
// Any bits as floats, including NaN and the two zeroes; equal more often than not
template<typename T> uint32_t* cmp(const uint32_t* in, uint32_t* out, uint32_t pick) {
  uint32_t a[4], b[4]; static const uint32_t odd[] = { 0, 0x80000000u, 0x7fc00000u, 0x3f800000u };
  for (int i = 0; i < 4; i++) { a[i] = (pick >> (2 * i) & 3) ? in[i] : odd[in[i] % 4]; b[i] = (pick >> (8 + 2 * i) & 3) ? a[i] : odd[in[i + 4] % 4]; }
  auto x = load<T>(a), y = load<T>(b); *out++ = x == y; *out++ = x != y; *out++ = x == x; return out; }
void compare(const uint32_t* in, uint32_t* out) { out = cmp<N(BlendConstants)>(in, out, in[8]); out = cmp<N(DepthBiasRepresentation)>(in, out, in[9]); out = cmp<N(DepthBias)>(in, out, in[10]); cmp<N(DepthBounds)>(in, out, in[11]); }

const Op g_ops[] = { { "input assembly setters", batch<setIa> }, { "input assembly constructor", batch<newIa> }, { "rasterizer setters", batch<setRs> }, { "multisample setters", batch<setMs> },
  { "stencil setters", batch<setSo> }, { "stencil eq", batch<eqSo> }, { "depth-stencil setters", batch<setDs> }, { "depth-stencil normalize, any bits", batch<normDs> },
  { "depth-stencil normalize, likely values", batch<normDsLikely> }, { "logic op setters", batch<setLo> }, { "blend setters", batch<setBm> }, { "vertex input", batch<newVi> },
  { "packed attribute and binding", batch<packVi> }, { "comparison operators", batch<compare> } };

void blend(uint32_t first, uint32_t* out, size_t n) { for (size_t i = 0; i < n; i++) { uint32_t w = first + uint32_t(i); auto s = load<BM>(&w); s.normalize(); store(out + i, s); } }
void stencil(uint32_t first, uint32_t* out, size_t n) { for (size_t i = 0; i < n; i++) { uint32_t v = first + uint32_t(i), w = (v & 0xffff) | (v & 0xff0000) << 8 | (v * 37 & 0xff) << 16; auto s = load<SO>(&w); out[2 * i + 1] = s.normalize(VkCompareOp(v >> 24)); store(out + 2 * i, s); } }
void input(uint32_t first, uint32_t* out, size_t n) { for (size_t i = 0; i < n; i++) { uint32_t w = first + uint32_t(i); vertex(out + 8 * i, load<VI>(&w)); } }
void words(uint32_t* out) { for (uint32_t w = 0; w < 65536; w++, out += 24) { memset(out, 0xCD, 96); uint32_t v = w << 16 | w; auto o = get(out, load<IA>(&w)); o = get(o, load<RS>(&w)); o = get(o, load<LO>(&w)); get(o, load<MS>(&v)); } }

const Api g_api = { g_ops, sizeof(g_ops) / sizeof(*g_ops), blend, stencil, input, words, { sizeof(IA), sizeof(RS), sizeof(MS), sizeof(SO), sizeof(DS), sizeof(LO), sizeof(BM), sizeof(PA), sizeof(PB), sizeof(VI), sizeof(VA), sizeof(VB) } };
}
