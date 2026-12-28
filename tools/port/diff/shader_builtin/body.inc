// The shaders that are built with both. OP, E and T hide the spelling: Op::FAdd and Op::makeFAdd,
// eF32 and kF32, and the constructor of Type.
//
// Upstream's flag sets hold garbage unless they are initialized: write `auto m = Flags();`.
namespace {

struct Gen {
  Rng rng; ir::Builder b; Shader& h; ir::ShaderStage stage;
  std::vector<ir::SsaDef> pool, samplers; std::vector<std::pair<ir::SsaDef, std::pair<std::vector<ir::SsaDef>, std::vector<ir::SsaDef>>>> blocks;
  uint32_t offset = 0u, binding = 0u, location = 0u, output = 0u, inputs = 0u; uint64_t* steps;

  Gen(uint64_t seed, Shader& shader, uint64_t* counts) : rng{seed}, h(shader), stage(ir::ShaderStage::E(Compute)), steps(counts) { }

  std::string name(const char* what, uint32_t i) { return std::string(what) + "_" + std::to_string(i); }
  ir::BasicType typeOf(ir::SsaDef d) { return b.getOp(d).getType().getBaseType(0u); }
  ir::SsaDef push(ir::SsaDef d) { pool.push_back(d); return d; }
  ir::SsaDef pick() { return pool[rng(uint32_t(pool.size()))]; }
  // A value of the given type out of what there is, using the helpers to get to the size
  ir::SsaDef pick(ir::ScalarType t, uint32_t n) {
    for (uint32_t i = 0u; i < 16u; i++) {
      auto d = pick(); auto ty = typeOf(d);
      if (ty.getBaseType() != t) continue;
      if (ty.getVectorSize() == n) return d;
      if (ty.getVectorSize() > n) return h.emitExtractVector(b, d, rng(ty.getVectorSize() - n + 1u), n);
      if (ty.isScalar()) return h.emitReplicateScalar(b, ir::BasicType(t, n), d);
    }
    return b.makeConstantZero(T(ir::BasicType(t, n)));
  }
  ir::ScalarType scalar() { ir::ScalarType s[] = { ir::ScalarType::E(U32), ir::ScalarType::E(I32), ir::ScalarType::E(F32), ir::ScalarType::E(F32) }; return s[rng(4u)]; }
  ir::InterpolationModes interpolation() {
    auto m = ir::InterpolationModes(); switch (rng(6u)) { case 1u: m = ir::InterpolationMode::E(Centroid); break; case 2u: m = ir::InterpolationMode::E(Sample); break;
      case 3u: m = ir::InterpolationMode::E(NoPerspective); break; case 4u: m = ir::InterpolationMode::E(NoPerspective) | ir::InterpolationMode::E(Sample); break; case 5u: m = ir::InterpolationMode::E(Flat); break; }
    return m; }
  VkFormat format() { for (;;) { auto f = VkFormat(1u + rng(kCoreFormats - 1u)); if (lookupFormatInfo(f)) return f; } }
  VkImageAspectFlagBits aspect(VkFormat f) { auto a = lookupFormatInfo(f)->aspectMask; if (a & VK_IMAGE_ASPECT_COLOR_BIT) return VK_IMAGE_ASPECT_COLOR_BIT;
    if ((a & VK_IMAGE_ASPECT_STENCIL_BIT) && (!(a & VK_IMAGE_ASPECT_DEPTH_BIT) || rng(2u))) return VK_IMAGE_ASPECT_STENCIL_BIT; return VK_IMAGE_ASPECT_DEPTH_BIT; }

  void begin(uint32_t s) {
    if (s == 0u) { stage = ir::ShaderStage::E(Vertex); auto v = h.buildFullscreenVertexShader(b); push(v.vertexIndex); push(v.instanceIndex); push(v.coord); }
    else if (s == 1u) { stage = ir::ShaderStage::E(Pixel); push(h.buildPixelShader(b).sampleId); }
    else { auto c = h.buildComputeShader(b, { 1u + rng(64u), 1u + rng(8u), 1u + rng(4u) }); push(c.globalId); push(c.groupId); push(c.localId); push(c.localIndex); } }

  // Reads an image in the ways that its kind allows
  void readImage(ir::SsaDef srv, VkImageViewType view, VkSampleCountFlagBits samples, ir::ScalarType t) {
    auto kind = h.determineResourceKind(view, samples); uint32_t dims = ir::resourceCoordComponentCount(kind); bool ms = ir::resourceIsMultisampled(kind);
    bool cube = view == VK_IMAGE_VIEW_TYPE_CUBE || view == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY; bool layered = ir::resourceIsLayered(kind);
    ir::BasicType pixel(t, 4u); ir::SsaDef value;
    if (!samplers.empty() && !ms && (cube || rng(2u))) {
      auto layer = layered ? pick(ir::ScalarType::E(F32), 1u) : ir::SsaDef(); auto coord = pick(ir::ScalarType::E(F32), dims);
      value = b.add(OP(ImageSample)(T(pixel), srv, samplers[rng(uint32_t(samplers.size()))], layer, coord, ir::SsaDef(), b.makeConstant(0.0f), ir::SsaDef(), ir::SsaDef(), ir::SsaDef(), ir::SsaDef(), ir::SsaDef()));
    } else if (!cube) {
      auto layer = layered ? pick(ir::ScalarType::E(U32), 1u) : ir::SsaDef(); auto coord = pick(ir::ScalarType::E(U32), dims);
      auto sample = ms ? b.makeConstant(rng(uint32_t(samples))) : ir::SsaDef(); auto mip = ms ? ir::SsaDef() : b.makeConstant(rng(4u));
      value = b.add(OP(ImageLoad)(T(pixel), srv, mip, layer, coord, sample, ir::SsaDef()));
    } else {
      ir::Type info; uint32_t n = 2u; info.addStructMember(ir::BasicType(ir::ScalarType::E(U32), n)); info.addStructMember(ir::ScalarType::E(U32));
      auto size = b.add(OP(ImageQuerySize)(info, srv, b.makeConstant(0u)));
      value = b.add(OP(CompositeExtract)(T(ir::BasicType(ir::ScalarType::E(U32), n)), size, b.makeConstant(0u)));
    }
    push(value); }

  void step() {
    uint32_t kind = rng(kSteps); steps[kind]++;
    switch (kind) {
      case 0: case 1: { ir::BasicType t(scalar(), 1u + rng(4u)); push(h.declarePushData(b, t, offset, name("arg", offset).c_str())); offset += 4u * t.getVectorSize(); } break;
      case 2: case 3: { auto f = format(); auto a = aspect(f); auto v = VkImageViewType(rng(kViewTypes)); auto s = VkSampleCountFlagBits(1u << rng(kSampleCounts));
        readImage(h.declareImageSrv(b, binding, name("image", binding).c_str(), v, f, a, s), v, s, h.determineSampledType(f, a)); binding++; } break;
      case 4: { auto f = format(); auto d = h.declareTexelBufferSrv(b, binding, name("texels", binding).c_str(), f); binding++;
        push(b.add(OP(BufferLoad)(T(ir::BasicType(h.determineSampledType(f, VK_IMAGE_ASPECT_COLOR_BIT), 4u)), d, pick(ir::ScalarType::E(U32), 1u), 0u))); } break;
      case 5: { ir::BasicType t(scalar(), 1u + rng(4u)); auto d = h.declareBufferSrv(b, binding, name("buffer", binding).c_str(), t); binding++;
        push(b.add(OP(BufferLoad)(T(t), d, pick(ir::ScalarType::E(U32), 1u), 4u))); } break;
      case 6: { auto f = format(); auto v = VkImageViewType(rng(kViewTypes)); auto d = h.declareImageUav(b, binding, name("target", binding).c_str(), v, f); binding++;
        auto k = h.determineResourceKind(v, VK_SAMPLE_COUNT_1_BIT); auto value = h.emitFormatVector(b, f, pick(h.determineSampledType(f, VK_IMAGE_ASPECT_COLOR_BIT), 1u + rng(4u)));
        if (typeOf(value).isScalar()) value = h.emitReplicateScalar(b, ir::BasicType(typeOf(value).getBaseType(), 4u), value);
        auto layer = ir::resourceIsLayered(k) ? pick(ir::ScalarType::E(U32), 1u) : ir::SsaDef(); auto coord = pick(ir::ScalarType::E(U32), ir::resourceCoordComponentCount(k));
        b.add(OP(ImageStore)(d, layer, coord, value)); } break;
      case 7: { auto f = format(); auto d = h.declareTexelBufferUav(b, binding, name("texels", binding).c_str(), f); binding++;
        auto value = pick(h.determineSampledType(f, VK_IMAGE_ASPECT_COLOR_BIT), 4u); auto at = pick(ir::ScalarType::E(U32), 1u); b.add(OP(BufferStore)(d, at, value, 0u)); } break;
      case 8: { ir::BasicType t(scalar(), 1u + rng(4u)); auto d = h.declareBufferUav(b, binding, name("buffer", binding).c_str(), t); binding++;
        auto value = pick(t.getBaseType(), t.getVectorSize()); auto at = pick(ir::ScalarType::E(U32), 1u); b.add(OP(BufferStore)(d, at, value, 4u)); } break;
      case 9: samplers.push_back(h.declareSampler(b, offset, name("sampler", offset).c_str())); offset += 4u; break;
      case 10: if (stage != ir::ShaderStage::E(Compute)) { ir::BasicType t(scalar(), 1u + rng(4u)); push(h.declareInput(b, t, location, name("in", location).c_str(), interpolation())); location++; } break;
      case 11: if (stage == ir::ShaderStage::E(Pixel)) { uint32_t w = rng(2u); if (inputs & (1u << w)) break; inputs |= 1u << w;
          push(h.declareBuiltInInput(b, w ? ir::BasicType(ir::ScalarType::E(U32), 1u) : ir::BasicType(ir::ScalarType::E(F32), 4u), w ? ir::BuiltIn::E(LayerIndex) : ir::BuiltIn::E(Position), interpolation())); } break;
      case 12: { auto v = pick(); uint32_t n = typeOf(v).getVectorSize(), f = rng(n); push(h.emitExtractVector(b, v, f, 1u + rng(n - f))); } break;
      case 13: { auto v = pick(); uint32_t n = typeOf(v).getVectorSize(); if (n < 4u) { auto w = pick(typeOf(v).getBaseType(), 1u + rng(4u - n)); push(h.emitConcatVector(b, v, w)); } } break;
      case 14: { auto t = scalar(); auto v = pick(t, 1u); push(h.emitReplicateScalar(b, ir::BasicType(t, 1u + rng(4u)), v)); } break;
      case 15: push(h.emitFormatVector(b, format(), pick())); break;
      case 16: case 17: { uint32_t c = 1u + rng(4u), s = 1u + rng(4u); auto coord = pick(ir::ScalarType::E(U32), c); auto size = pick(ir::ScalarType::E(U32), s);
        auto cond = h.emitBoundCheck(b, coord, size, 1u + rng(c < s ? c : s)); auto merge = h.emitConditionalBlock(b, cond); blocks.push_back({ merge, { pool, samplers } }); } break;
      case 18: leave(); break;
      case 19: { ir::BasicType t(ir::ScalarType::E(F32), 1u + rng(4u)); auto f = h.buildLinearToSrgbFn(b, T(t)); auto v = pick(t.getBaseType(), t.getVectorSize());
        push(b.add(OP(FunctionCall)(T(t), f).addOperand(v))); } break;
      case 20: if (stage == ir::ShaderStage::E(Pixel)) { auto f = format(); auto s = VkSampleCountFlagBits(1u << rng(kSampleCounts)); auto d = h.declareInputTarget(b, binding, name("attachment", binding).c_str(), rng(8u), f, s); binding++;
          push(b.add(OP(InputTargetLoad)(T(ir::BasicType(h.determineSampledType(f, VK_IMAGE_ASPECT_COLOR_BIT), 4u)), d, s > VK_SAMPLE_COUNT_1_BIT ? b.makeConstant(rng(uint32_t(s))) : ir::SsaDef()))); } break;
      case 21: { auto t = scalar(); uint32_t n = 1u + rng(4u); auto x = pick(t, n), y = pick(t, n); ir::Type ty = T(ir::BasicType(t, n));
        push(b.add(t == ir::ScalarType::E(F32) ? OP(FAdd)(ty, x, y) : OP(IAdd)(ty, x, y))); } break;
      case 22: { auto t = scalar(); uint32_t n = 1u + rng(4u); auto x = pick(t, n); if (t == ir::ScalarType::E(F32)) push(b.add(OP(ConvertFtoI)(T(ir::BasicType(ir::ScalarType::E(I32), n)), x)));
        else push(b.add(OP(ConvertItoF)(T(ir::BasicType(ir::ScalarType::E(F32), n)), x))); } break;
      case 23: { auto x = pick(ir::ScalarType::E(F32), 1u + rng(4u)); auto y = pick(ir::ScalarType::E(F32), typeOf(x).getVectorSize()); push(b.add(OP(FMad)(T(typeOf(x)), x, y, x))); } break;
    } }
  void leave() { if (blocks.empty()) return; b.setCursor(blocks.back().first); pool = blocks.back().second.first; samplers = blocks.back().second.second; blocks.pop_back(); }

  void finish() {
    while (!blocks.empty()) leave();
    if (stage == ir::ShaderStage::E(Compute)) return;
    bool pixel = stage == ir::ShaderStage::E(Pixel);
    if (rng(3u) == 0u) h.exportBuiltIn(b, pixel ? ir::BuiltIn::E(Depth) : ir::BuiltIn::E(LayerIndex), pick(pixel ? ir::ScalarType::E(F32) : ir::ScalarType::E(U32), 1u));
    for (uint32_t n = 1u + rng(4u); output < n; output++) h.exportOutput(b, output, pick(scalar(), 1u + rng(4u)), name("out", output).c_str()); }
};

// One small shader for every format, view type, sample count and aspect
void sweep(uint32_t n, Shader& h, Result& r, uint64_t* steps) {
  auto a = VkImageAspectFlagBits(1u << (n % kAspects)); n /= kAspects; auto s = VkSampleCountFlagBits(1u << (n % kSampleCounts)); n /= kSampleCounts;
  auto v = VkImageViewType(n % kViewTypes); n /= kViewTypes; auto f = VkFormat(1u + n);
  if (!lookupFormatInfo(f)) return;
  r.values.push_back(uint32_t(h.determineSampledType(f, a))); r.values.push_back(uint32_t(h.determineResourceKind(v, s)));
  Gen g(n, h, steps); bool compute = a == VK_IMAGE_ASPECT_COLOR_BIT && s != VK_SAMPLE_COUNT_1_BIT; g.begin(compute ? 2u : 1u);
  if (compute) {
    auto t = h.determineSampledType(f, a); auto k = h.determineResourceKind(v, VK_SAMPLE_COUNT_1_BIT); auto uav = h.declareImageUav(g.b, 0u, "dst", v, f);
    auto value = h.emitFormatVector(g.b, f, h.declarePushData(g.b, ir::BasicType(t, 4u), 0u, "value")); if (g.typeOf(value).isScalar()) value = h.emitReplicateScalar(g.b, ir::BasicType(t, 4u), value);
    auto coord = h.emitExtractVector(g.b, g.pool[0], 0u, ir::resourceCoordComponentCount(k));
    g.b.add(OP(ImageStore)(uav, ir::resourceIsLayered(k) ? h.emitExtractVector(g.b, g.pool[0], 2u, 1u) : ir::SsaDef(), coord, value));
  } else {
    g.samplers.push_back(h.declareSampler(g.b, 0u, "filter")); g.push(h.declareInput(g.b, ir::BasicType(ir::ScalarType::E(F32), 3u), 0u, "coord"));
    g.readImage(h.declareImageSrv(g.b, 0u, "src", v, f, a, s), v, s, h.determineSampledType(f, a)); auto value = h.emitFormatVector(g.b, f, g.pool.back());
    if (a == VK_IMAGE_ASPECT_DEPTH_BIT && g.typeOf(value).isScalar() && g.typeOf(value).isFloatType()) h.exportBuiltIn(g.b, ir::BuiltIn::E(Depth), value); else h.exportOutput(g.b, 0u, value, "color");
  }
  r.code = h.buildShader(g.b); }

void runCase(uint64_t n, Result& r, uint64_t* steps) {
  r = Result(); logText.clear(); Rng rng{n * 77u + 5u}; bool heap = rng(2u); std::string name = rng(5u) ? "shader_" + std::to_string(n) : std::string();
  Layout layout(heap); Shader h(SHADER(layout.get(), name));
  if (n < kSweep) sweep(uint32_t(n), h, r, steps);
  else { Gen g(rng.next(), h, steps); g.begin(rng(3u)); for (uint32_t i = 4u + rng(28u); i; i--) g.step(); g.finish(); r.code = h.buildShader(g.b); }
  r.text = logText; }
}
