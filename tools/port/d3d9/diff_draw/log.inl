// Members of both sides. The macros in up_members.inl and port_members.inl name the members of the backend.
// Views and samplers are known by what they are made from, not by the order of their creation.
static uint32_t mix(std::initializer_list<uint64_t> v) { return 0x40000000u | uint32_t(hash(v.begin(), v.size() * 8) & 0x3FFFFFFF); }

// The rest of the lights is not written by upstream. The port writes lights without any color.
// The last two bytes are padding.
static void lightsOf(std::vector<uint8_t>& b) { if (b.size() >= 1884) b[1882] = b[1883] = 0; for (size_t o = 864; o + 112 <= std::min<size_t>(b.size(), 864 + 8 * 112); o += 112) { uint32_t type; memcpy(&type, &b[o + 80], 4); if (type != 1) continue; b[o + 80] = 0; bool zero = true; for (int i = 0; i < 112; i++) zero &= b[o + i] == 0; if (!zero) b[o + 80] = 1; } }

void atDraw(const char* what) {
  auto& t = ctx->m_state.om.renderTargets; add("%s", what);
  add("  targets %x: %x %x %x %x %x %x %x %x feedback %x", id(t.depth.view.ptr()), id(t.color[0].view.ptr()), id(t.color[1].view.ptr()), id(t.color[2].view.ptr()), id(t.color[3].view.ptr()), id(t.color[4].view.ptr()), id(t.color[5].view.ptr()), id(t.color[6].view.ptr()), id(t.color[7].view.ptr()), ctx->m_state.gp.state.om.feedbackLoop());
  auto data = [&](const char* n, int i, auto& s, uint32_t x) { if (s.buffer()) add("  %s %d: buffer %u +%llu %llu, %u, %llx", n, i, bufferId(s.buffer().ptr()), (unsigned long long)s.offset(), (unsigned long long)s.length(), x, (unsigned long long)hash(s.mapPtr(0), s.length())); };
  data("indices", 0, ctx->m_state.vi.indexBuffer, ctx->m_state.vi.indexType); for (int i = 0; i < 16; i++) data("stream", i, ctx->m_state.vi.vertexBuffers[i], ctx->m_state.vi.vertexStrides[i]);
  for (int i = 0; i < 7; i++) { auto& s = ctx->UNIFORM_BUFFERS[i]; if (!s.buffer()) continue; std::vector<uint8_t> b(s.length()); memcpy(b.data(), s.mapPtr(0), b.size()); if (i == 1) { lightsOf(b); if (getenv("DIFF_WORDS")) for (size_t o = 0; o + 16 <= b.size(); o += 16) { uint32_t q[4]; memcpy(q, &b[o], 16); add("    +%zu %x %x %x %x", o, q[0], q[1], q[2], q[3]); } }
    add("  constants %d: buffer %u +%llu %llu, %llx", i, bufferId(s.buffer().ptr()), (unsigned long long)s.offset(), (unsigned long long)s.length(), (unsigned long long)hash(b.data(), b.size())); }
  for (int i = 0; i < 21; i++) if (ctx->m_resources[i].imageView || ctx->m_samplers[i]) add("  texture %d: view %x sampler %x", i, id(ctx->m_resources[i].imageView.ptr()), id(ctx->m_samplers[i].ptr()));
  std::string w; char x[16]; for (uint32_t c : ctx->m_state.gp.constants.data) { snprintf(x, 16, " %x", c); w += x; } add("  specialization%s", w.c_str());
  add("  push data %llx shaders %u %u", (unsigned long long)hash(ctx->m_state.pc.constantData.data(), ctx->m_state.pc.constantData.size()), id(ctx->m_state.gp.shaders.vs.ptr()), id(ctx->m_state.gp.shaders.fs.ptr()));
}
template <typename T> void words(const char* n, const T& v) { std::vector<uint32_t> w((sizeof(T) + 3) / 4); memcpy(w.data(), &v, sizeof(T)); std::string s; char x[16]; for (uint32_t c : w) { snprintf(x, 16, " %x", c); s += x; } add("%s%s", n, s.c_str()); }
template <typename K> uint32_t samplerId(const uint32_t* p, const K* border) { uint64_t b[2] = {}; if (border) memcpy(b, border, 16); return mix({ p[0], p[1], p[2], p[3], b[0], b[1] }); }
