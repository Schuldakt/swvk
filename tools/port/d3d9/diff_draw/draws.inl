// Part of session() in diff_state/driver.cpp: one draw or clear on both devices, and steps that make draws interesting
auto drawNow = [&](Draw::Kind kind) {
  Draw c = {}; c.kind = kind; const D3DPRIMITIVETYPE types[] = { D3DPT_POINTLIST, D3DPT_LINELIST, D3DPT_LINESTRIP, D3DPT_TRIANGLELIST, D3DPT_TRIANGLESTRIP, D3DPT_TRIANGLEFAN };
  c.type = r(2) ? D3DPT_TRIANGLELIST : types[r(6)]; c.base = r(3) ? 0 : int(r(8)) - 3; c.first = r(2) ? 0 : r(6); c.vertices = r(30) ? 1 + r(12) : 0; c.start = r(2) ? 0 : r(400); c.count = r(30) ? 1 + r(5) : 0; c.stride = r(30) ? 4 * (1 + r(16)) : 0; c.format = r(2) ? D3DFMT_INDEX16 : D3DFMT_INDEX32;
  if (!r(kind == Draw::Up || kind == Draw::IndexedUp ? 40 : 200)) c.count = 6000; // more than a cache line, up to the whole buffer
  if (kind == Draw::Up || kind == Draw::IndexedUp) { c.data.resize((size_t(c.count) * 3 + 32) * 16); for (auto& x : c.data) x = uint32_t(g()); c.indices.resize(size_t(c.count) * 3 + 8); for (auto& x : c.indices) x = uint32_t(g()); }
  if (kind == Draw::Clear) { c.flags = r(10) ? r(8) : uint32_t(g()); c.color = uint32_t(g()); c.stencil = r(300); c.z = number(); for (uint32_t n = r(2) ? 0 : 1 + r(3); n--;) { LONG x = LONG(r(150)) - 20, y = LONG(r(150)) - 20; c.rects.push_back(r(6) ? D3DRECT{ x, y, x + LONG(r(120)) - 5, y + LONG(r(120)) - 5 } : D3DRECT{ -1, 0, 5000, 5000 }); } }
  if (const char* why = sides[1]->excluded(c)) { excluded[why]++; return; }
  const char* names[] = { "DrawPrimitive", "DrawIndexedPrimitive", "DrawPrimitiveUP", "DrawIndexedPrimitiveUP", "Clear", "ProcessVertices" }; bool odd = !r(40); auto* v = pick(vbs); auto* e = r(2) ? pick(decls) : nullptr;
  both(names[kind], [&](auto* d, Side& side, int s) { HRESULT h = 0; switch (kind) {
    case Draw::Plain: h = d->DrawPrimitive(c.type, c.first, c.count); break;
    case Draw::Indexed: h = d->DrawIndexedPrimitive(c.type, c.base, c.first, c.vertices, c.start, c.count); break;
    case Draw::Up: h = d->DrawPrimitiveUP(c.type, c.count, c.data.data(), c.stride); break;
    case Draw::IndexedUp: h = d->DrawIndexedPrimitiveUP(c.type, c.first, c.vertices, c.count, c.indices.data(), c.format, c.data.data(), c.stride); break;
    case Draw::Clear: h = d->Clear(c.rects.empty() ? odd : DWORD(c.rects.size()), c.rects.empty() ? nullptr : c.rects.data(), c.flags, c.color, c.z, c.stencil); break;
    default: h = d->ProcessVertices(0, 0, 3, v ? v->p[s] : nullptr, e ? e->p[s] : nullptr, 0); } return h; }); };
auto anyDraw = [&] { const Draw::Kind kinds[] = { Draw::Plain, Draw::Plain, Draw::Indexed, Draw::Indexed, Draw::Indexed, Draw::Up, Draw::IndexedUp, Draw::Clear }; drawNow(kinds[r(8)]); };
auto drawStep = [&](uint32_t op) {
  if (op < 350) for (int n = 1 + int(r(3)); n--;) anyDraw();
  else if (op < 365) { drawNow(Draw::Process); both("Clear", [&](auto* d, Side&, int) { D3DRECT x = {}; return d->Clear(0, &x, 1, 0, 0, 0); }); }
  else if (op < 420) { // A pass over a target that is a texture as well
    auto* t = pick(tex); if (!t || t->kind == 1) return; auto* x = r(3) ? t : pick(tex); if (!x) return; UINT n = r(3) ? 0 : r(4); auto level = [&](int s) { IDirect3DSurface9* p = nullptr; if (t->kind == 0) static_cast<IDirect3DTexture9*>(t->p[s])->GetSurfaceLevel(0, &p); else static_cast<IDirect3DCubeTexture9*>(t->p[s])->GetCubeMapSurface(D3DCUBEMAP_FACE_POSITIVE_X, 0, &p); return p; };
    both("SetRenderTarget", [&](auto* d, Side&, int s) { auto* p = level(s); HRESULT h = d->SetRenderTarget(0, p); p->Release(); return h; }); both("SetDepthStencilSurface", [&](auto* d, Side&, int s) { auto* p = level(s); HRESULT h = d->SetDepthStencilSurface(p); p->Release(); return h; });
    both("SetTexture", [&](auto* d, Side&, int s) { return d->SetTexture(n, x->p[s]); }); DWORD m = r(4) ? 15 : 0, z = r(2);
    both("SetRenderState", [&](auto* d, Side&, int) { return d->SetRenderState(D3DRS_COLORWRITEENABLE, m); }); both("SetRenderState", [&](auto* d, Side&, int) { d->SetRenderState(D3DRS_ZENABLE, 1); return d->SetRenderState(D3DRS_ZWRITEENABLE, z); }); if (r(2)) both("SetPixelShader", [&](auto* d, Side&, int) { return d->SetPixelShader(nullptr); }); anyDraw(); anyDraw(); }
  else if (op < 480) { // Buffers that every draw copies, and indices
    both("SetStreamSource", [&](auto* d, Side&, int) { for (UINT i = 0; i < 16; i++) d->SetStreamSource(i, nullptr, 0, 0); return S_OK; });
    for (UINT i = 0; i < 3; i++) if (auto* v = pick(vbs)) { UINT at = r(3) * 4 * r(9), stride = 4 * r(20); both("SetStreamSource", [&](auto* d, Side&, int s) { return d->SetStreamSource(i, v->p[s], at, stride); }); }
    if (auto* v = pick(ibs)) both("SetIndices", [&](auto* d, Side&, int s) { return d->SetIndices(v->p[s]); }); if (auto* v = pick(decls)) both("SetVertexDeclaration", [&](auto* d, Side&, int s) { return d->SetVertexDeclaration(v->p[s]); });
    if (r(3)) both("SetStreamSourceFreq", [&](auto* d, Side&, int) { for (UINT i = 0; i < 16; i++) d->SetStreamSourceFreq(i, 1); return S_OK; });
    for (int n = 1 + int(r(4)); n--;) drawNow(r(3) ? Draw::Indexed : Draw::Plain); }
  else if (op < 520) { // Locks between draws
    auto* v = pick(vbs); if (!v) return; DWORD f = r(2) ? D3DLOCK_DISCARD : 0; UINT at = r(4) * 4, x = uint32_t(g()); both("Lock", [&](auto*, Side&, int s) { void* p = nullptr; HRESULT h = v->p[s]->Lock(at, 4, &p, f); if (p) memcpy(p, &x, 4); v->p[s]->Unlock(); return h; }); anyDraw(); }
  else if (op < 620) { // Fixed function
    both("SetPixelShader", [&](auto* d, Side&, int) { return d->SetPixelShader(nullptr); }); const D3DTEXTURESTAGESTATETYPE states[] = { D3DTSS_COLOROP, D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_COLORARG0, D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2, D3DTSS_ALPHAARG0, D3DTSS_RESULTARG, D3DTSS_TEXCOORDINDEX, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTSS_BUMPENVMAT01, D3DTSS_CONSTANT };
    for (UINT i = 0; i < 4; i++) { if (r(2)) both("SetTextureStageState", [&](auto* d, Side&, int) { return d->SetTextureStageState(i, D3DTSS_COLOROP, 4); }); for (int n = int(r(5)); n--;) { auto t = states[r(14)]; DWORD x = t == D3DTSS_COLOROP || t == D3DTSS_ALPHAOP ? 1 + r(26) : t == D3DTSS_RESULTARG ? r(2) * 4 + 1 : t == D3DTSS_TEXCOORDINDEX ? r(8) | r(5) << 16 : t == D3DTSS_TEXTURETRANSFORMFLAGS ? r(5) | r(2) << 8 : r(7) | r(4) << 4; both("SetTextureStageState", [&](auto* d, Side&, int) { return d->SetTextureStageState(i, t, x); }); }
      if (r(2)) if (auto* t = pick(tex)) both("SetTexture", [&](auto* d, Side&, int s) { return d->SetTexture(i, t->p[s]); }); }
    if (r(2)) { DWORD fvf = r(2) ? D3DFVF_XYZRHW | D3DFVF_TEX1 : D3DFVF_XYZB2 | D3DFVF_NORMAL | D3DFVF_DIFFUSE | D3DFVF_TEX1, blend = r(4); both("SetFVF", [&](auto* d, Side&, int) { return d->SetFVF(fvf); }); both("SetRenderState", [&](auto* d, Side&, int) { return d->SetRenderState(D3DRS_VERTEXBLEND, blend); }); }
    if (r(2)) { DWORD n = r(4), on = r(4); both("LightEnable", [&](auto* d, Side&, int) { return d->LightEnable(n, on != 0); }); both("SetRenderState", [&](auto* d, Side&, int) { return d->SetRenderState(D3DRS_LIGHTING, on); }); }
    anyDraw(); DWORD zenable = r(2); if (r(2)) both("SetRenderState", [&](auto* d, Side&, int) { return d->SetRenderState(D3DRS_ZENABLE, zenable); }); anyDraw(); }
  else if (op < 635) { // Instances
    for (UINT i = 0; i < 3; i++) if (auto* v = pick(vbs)) { UINT stride = 4 * r(20); both("SetStreamSource", [&](auto* d, Side&, int s) { return d->SetStreamSource(i, v->p[s], 0, stride); }); }
    UINT n = 1 + r(3), k = 1 + r(5), step = D3DSTREAMSOURCE_INSTANCEDATA | (1 + r(2)); both("SetStreamSourceFreq", [&](auto* d, Side&, int) { d->SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | k); return d->SetStreamSourceFreq(n, step); });
    if (auto* v = pick(decls)) both("SetVertexDeclaration", [&](auto* d, Side&, int s) { return d->SetVertexDeclaration(v->p[s]); }); if (auto* v = pick(ibs)) both("SetIndices", [&](auto* d, Side&, int s) { return d->SetIndices(v->p[s]); }); drawNow(Draw::Indexed); drawNow(Draw::IndexedUp); drawNow(Draw::Plain); }
  else if (op < 660) { // States with values that applications use
    const struct { DWORD state, first, count; } states[] = { { D3DRS_ALPHABLENDENABLE, 1, 1 }, { D3DRS_ALPHABLENDENABLE, 0, 2 }, { D3DRS_SRCBLEND, 1, 17 }, { D3DRS_DESTBLEND, 1, 17 }, { D3DRS_SRCBLENDALPHA, 1, 17 }, { D3DRS_DESTBLENDALPHA, 1, 17 }, { D3DRS_SEPARATEALPHABLENDENABLE, 0, 2 }, { D3DRS_BLENDOP, 1, 5 }, { D3DRS_BLENDOPALPHA, 1, 5 },
      { D3DRS_STENCILENABLE, 0, 2 }, { D3DRS_STENCILENABLE, 1, 1 }, { D3DRS_TWOSIDEDSTENCILMODE, 0, 2 }, { D3DRS_STENCILFUNC, 1, 8 }, { D3DRS_STENCILPASS, 1, 8 }, { D3DRS_CCW_STENCILPASS, 1, 8 }, { D3DRS_CCW_STENCILFUNC, 1, 8 }, { D3DRS_CCW_STENCILFAIL, 1, 8 }, { D3DRS_CCW_STENCILZFAIL, 1, 8 }, { D3DRS_STENCILMASK, 0, 256 }, { D3DRS_SHADEMODE, 1, 3 }, { D3DRS_ZFUNC, 1, 8 }, { D3DRS_FILLMODE, 1, 3 }, { D3DRS_CULLMODE, 1, 3 },
      { D3DRS_SRGBWRITEENABLE, 0, 2 }, { D3DRS_COLORWRITEENABLE, 0, 16 }, { D3DRS_POINTSCALEENABLE, 0, 2 }, { D3DRS_VERTEXBLEND, 0, 4 }, { D3DRS_VERTEXBLEND, 255, 2 }, { D3DRS_INDEXEDVERTEXBLENDENABLE, 0, 2 }, { D3DRS_EMISSIVEMATERIALSOURCE, 0, 3 }, { D3DRS_DIFFUSEMATERIALSOURCE, 0, 3 }, { D3DRS_AMBIENTMATERIALSOURCE, 0, 3 }, { D3DRS_LIGHTING, 0, 2 }, { D3DRS_COLORVERTEX, 0, 2 } };
    for (int n = 4 + int(r(16)); n--;) { auto& x = states[r(uint32_t(std::size(states)))]; DWORD v = x.first + r(x.count); both("SetRenderState", [&](auto* d, Side&, int) { return d->SetRenderState(D3DRENDERSTATETYPE(x.state), v); }); }
    if (r(3) == 0) { DWORD on = r(4) ? hacks[5] : hacks[0], which = r(2) ? D3DRS_ADAPTIVETESS_Y : D3DRS_POINTSIZE; both("SetRenderState", [&](auto* d, Side&, int) { d->SetRenderState(D3DRS_ALPHATESTENABLE, 1); return d->SetRenderState(D3DRENDERSTATETYPE(which), on); }); }
    if (r(3) == 0) both("SetFVF", [&](auto* d, Side&, int) { d->SetVertexShader(nullptr); return d->SetFVF(D3DFVF_XYZB3 | D3DFVF_LASTBETA_UBYTE4 | D3DFVF_NORMAL | D3DFVF_DIFFUSE | D3DFVF_SPECULAR); });
    if (r(3) == 0) if (auto* t = pick(targets)) both("SetRenderTarget", [&](auto* d, Side&, int s) { return d->SetRenderTarget(0, t->p[s]); });
    anyDraw(); if (r(2)) drawNow(Draw::Clear); anyDraw(); }
  else if (op < 662) for (int n = 20; n--;) { drawNow(r(2) ? Draw::Up : Draw::IndexedUp); if (bad > 12) return; } // Until the buffer starts again
  else if (op < 675) { // A target of one pixel with a larger depth buffer
    TexDesc t = {}; t.width = t.height = t.depth = t.levels = 1; t.usage = D3DUSAGE_RENDERTARGET; t.format = 21; Object<IDirect3DSurface9> x; for (int s : {0, 1}) x.p[s] = sides[s]->surface(t, false); DWORD mask = r(3) ? 0 : 15; auto* z = pick(depths);
    both("SetRenderTarget", [&](auto* d, Side&, int s) { for (DWORD i = 1; i < 4; i++) d->SetRenderTarget(i, nullptr); if (z) d->SetDepthStencilSurface(z->p[s]); d->SetRenderState(D3DRS_COLORWRITEENABLE, mask); return d->SetRenderTarget(0, x.p[s]); }); drawNow(Draw::Plain); targets.push_back(x); }
  else if (op < 690) { // A viewport and a scissor rectangle that overlap, or one that covers a target
    D3DVIEWPORT9 v = { r(3) * 10, r(3) * 10, 1 + r(120), 1 + r(120), r(3) ? 0.0f : r(2) ? 0.6f : 0.5f, r(2) ? 1.0f : 0.0f }; if (r(3) == 0) v = { 0, 0, 128, 128, 0, 1 }; RECT q = { LONG(r(40)) - 5, LONG(r(40)) - 5, 30 + LONG(r(130)), 30 + LONG(r(130)) }; DWORD on = r(2);
    both("SetViewport", [&](auto* d, Side&, int) { return d->SetViewport(&v); }); both("SetScissorRect", [&](auto* d, Side&, int) { return d->SetScissorRect(&q); }); both("SetRenderState", [&](auto* d, Side&, int) { return d->SetRenderState(D3DRS_SCISSORTESTENABLE, on); }); drawNow(r(2) ? Draw::Clear : Draw::Plain); drawNow(Draw::Clear); }
  else { // Samplers
    UINT n = r(5) ? r(4) : r(16); const D3DSAMPLERSTATETYPE states[] = { D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_ADDRESSW, D3DSAMP_BORDERCOLOR, D3DSAMP_MAGFILTER, D3DSAMP_MINFILTER, D3DSAMP_MIPFILTER, D3DSAMP_MIPMAPLODBIAS, D3DSAMP_MAXMIPLEVEL, D3DSAMP_MAXANISOTROPY, D3DSAMP_SRGBTEXTURE };
    for (int k = 1 + int(r(5)); k--;) { auto t = states[r(11)]; DWORD x = t == D3DSAMP_MIPMAPLODBIAS ? r(3) ? fl(float(int(r(9)) - 4) / 2) : hacks[9 + r(2)] : t == D3DSAMP_BORDERCOLOR ? uint32_t(g()) : t == D3DSAMP_MAXANISOTROPY ? r(18) : t == D3DSAMP_SRGBTEXTURE ? r(2) : t == D3DSAMP_MAXMIPLEVEL ? r(4) : t <= 3 ? 1 + r(5) : r(4); both("SetSamplerState", [&](auto* d, Side&, int) { return d->SetSamplerState(n, t, x); }); }
    if (auto* t = pick(tex)) both("SetTexture", [&](auto* d, Side&, int s) { return d->SetTexture(n, t->p[s]); }); anyDraw(); } };
