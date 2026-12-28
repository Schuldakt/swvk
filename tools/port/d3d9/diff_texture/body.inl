// The part that is the same for both sides, on top of the names that each one defines. Included in
// the struct of a side.
  D3D9DeviceEx* d = nullptr;
  struct Object { TDesc desc; IUnknown* object; Texture* texture; std::vector<IUnknown*> held; std::vector<int> refs; int uses[2]; void* app; };
  std::vector<Object> o; uint64_t seq = 0;
  std::pair<int, int> targets[5]; IDirect3DBaseTexture9* bound[21];

  IDirect3DSurface9* surface(int i, int f, int l) { auto& x = o[i]; IDirect3DSurface9* s = nullptr;
    if (x.desc.kind == Tex2D) static_cast<IDirect3DTexture9*>(x.object)->GetSurfaceLevel(l, &s);
    else if (x.desc.kind == TexCube) static_cast<IDirect3DCubeTexture9*>(x.object)->GetCubeMapSurface(D3DCUBEMAP_FACES(f), l, &s);
    else if (x.desc.kind >= RenderTarget) { s = static_cast<IDirect3DSurface9*>(x.object); s->AddRef(); }
    return s; }
  static D3DRESOURCETYPE type(const TDesc& t) { return t.kind == Tex2D ? D3DRTYPE_TEXTURE : t.kind == TexCube ? D3DRTYPE_CUBETEXTURE : t.kind == TexVolume ? D3DRTYPE_VOLUMETEXTURE : D3DRTYPE_SURFACE; }
  IDirect3DBaseTexture9* base(int i) { auto& x = o[i]; switch (x.desc.kind) { case Tex2D: return static_cast<IDirect3DTexture9*>(x.object); case TexCube: return static_cast<IDirect3DCubeTexture9*>(x.object); case TexVolume: return static_cast<IDirect3DVolumeTexture9*>(x.object); } return nullptr; }

  long create(const TDesc& t) override {
    IUnknown* x = nullptr; HRESULT r; HANDLE h = nullptr; HANDLE* ph = nullptr; void* app = nullptr;
    if (t.imported) { app = calloc(1, size_t(t.w) * t.h * 16 + 64); paint(app, size_t(t.w) * t.h * 4, t.w); h = app; ph = &h; }
    auto f = D3DFORMAT(t.format); auto p = D3DPOOL(t.pool); auto m = D3DMULTISAMPLE_TYPE(t.samples);
    switch (t.kind) {
      case Tex2D: { IDirect3DTexture9* n; r = d->CreateTexture(t.w, t.h, t.levels, t.usage, f, p, &n, ph); x = n; break; }
      case TexCube: { IDirect3DCubeTexture9* n; r = d->CreateCubeTexture(t.w, t.levels, t.usage, f, p, &n, nullptr); x = n; break; }
      case TexVolume: { IDirect3DVolumeTexture9* n; r = d->CreateVolumeTexture(t.w, t.h, t.d, t.levels, t.usage, f, p, &n, nullptr); x = n; break; }
      case RenderTarget: { IDirect3DSurface9* n; r = t.ex ? d->CreateRenderTargetEx(t.w, t.h, f, m, t.quality, t.flag, &n, nullptr, t.usage) : d->CreateRenderTarget(t.w, t.h, f, m, t.quality, t.flag, &n, nullptr); x = n; break; }
      case DepthStencil: { IDirect3DSurface9* n; r = t.ex ? d->CreateDepthStencilSurfaceEx(t.w, t.h, f, m, t.quality, t.flag, &n, nullptr, t.usage) : d->CreateDepthStencilSurface(t.w, t.h, f, m, t.quality, t.flag, &n, nullptr); x = n; break; }
      default: { IDirect3DSurface9* n; r = t.ex ? d->CreateOffscreenPlainSurfaceEx(t.w, t.h, f, p, &n, ph, t.usage) : d->CreateOffscreenPlainSurface(t.w, t.h, f, p, &n, ph); x = n; break; }
    }
    add("create %lx %d losable %d memory %u", r, x != nullptr, losable(), d->GetAvailableTextureMem());
    if (!x) { free(app); return r; }
    o.push_back({ t, x, common(x, t.kind), {}, {}, {}, app }); describe(int(o.size()) - 1);
    return r; }
  void describe(int i) {
    auto& t = o[i].desc; DWORD n = 1; if (t.kind < RenderTarget) n = base(i)->GetLevelCount();
    for (DWORD l = 0; l <= n; l++) {
      if (t.kind == TexVolume) { D3DVOLUME_DESC e = {}; HRESULT r = static_cast<IDirect3DVolumeTexture9*>(o[i].object)->GetLevelDesc(l, &e); add("volume %lu %lx %d %d %lx %d %u %u %u", l, r, e.Format, e.Type, e.Usage, e.Pool, e.Width, e.Height, e.Depth); continue; }
      D3DSURFACE_DESC e = {}; HRESULT r = 0;
      if (t.kind == Tex2D) r = static_cast<IDirect3DTexture9*>(o[i].object)->GetLevelDesc(l, &e);
      else if (t.kind == TexCube) r = static_cast<IDirect3DCubeTexture9*>(o[i].object)->GetLevelDesc(l, &e);
      else if (l == 0) r = static_cast<IDirect3DSurface9*>(o[i].object)->GetDesc(&e);
      add("desc %lu %lx %d %d %lx %d %d %lu %u %u", l, r, e.Format, e.Type, e.Usage, e.Pool, e.MultiSampleType, e.MultiSampleQuality, e.Width, e.Height); } }
  void buffer(bool index, uint32_t size, uint32_t usage, uint32_t format, uint32_t pool) override {
    IUnknown* x = nullptr; HRESULT r;
    if (index) { IDirect3DIndexBuffer9* n; r = d->CreateIndexBuffer(size, usage, D3DFORMAT(format), D3DPOOL(pool), &n, nullptr); x = n; }
    else { IDirect3DVertexBuffer9* n; r = d->CreateVertexBuffer(size, usage, format, D3DPOOL(pool), &n, nullptr); x = n; }
    add("vertices %lx losable %d", r, losable()); sync(); if (x) add("released %lu", x->Release()); }
  size_t count() override { return o.size(); }
  bool alive(int i) override { return o[i].object != nullptr; }
  void destroy(int i) override {
    if (!o[i].object) return; for (int s = 0; s < 21; s++) if (base(i) && bound[s] == base(i)) bind(s, -1);
    for (int s = 0; s < 5; s++) if (targets[s].first == i) target(s, -1, 0, 0);
    for (int w : {0, 1}) while (o[i].uses[w]) release(i, w);
    while (!o[i].held.empty()) refs(i, 0, 0, 1);
    add("destroyed %lu", o[i].object->Release()); free(o[i].app); o[i].object = nullptr; o[i].texture = nullptr;
    add("losable %d memory %u", losable(), d->GetAvailableTextureMem()); }
  void lock(int i, int f, int l, const D3DBOX* b, DWORD g, bool via, uint32_t seed) override {
    auto& t = o[i].desc; D3DLOCKED_BOX k = { 7, 9, nullptr }; HRESULT r; RECT q; const RECT* pq = nullptr;
    if (b) { q = { LONG(b->Left), LONG(b->Top), LONG(b->Right), LONG(b->Bottom) }; pq = &q; }
    if (t.kind == TexVolume) {
      auto* v = static_cast<IDirect3DVolumeTexture9*>(o[i].object);
      if (via) r = v->LockBox(l, &k, b, g); else { IDirect3DVolume9* s = nullptr; r = v->GetVolumeLevel(l, &s); if (s) { r = s->LockBox(&k, b, g); s->Release(); } }
    } else {
      D3DLOCKED_RECT e = { 7, nullptr };
      if (via && t.kind == Tex2D) r = static_cast<IDirect3DTexture9*>(o[i].object)->LockRect(l, &e, pq, g);
      else if (via && t.kind == TexCube) r = static_cast<IDirect3DCubeTexture9*>(o[i].object)->LockRect(D3DCUBEMAP_FACES(f), l, &e, pq, g);
      else { auto* s = surface(i, f, l); r = D3DERR_INVALIDCALL; if (s) { r = s->LockRect(&e, pq, g); s->Release(); } }
      k = { e.Pitch, 0, e.pBits };
    }
    char* start = static_cast<char*>(data(i, 0)); long long at = k.pBits ? static_cast<char*>(k.pBits) - start : -1;
    add("lock %lx %lld pitch %d %d", r, at, k.RowPitch, k.SlicePitch);
    if (SUCCEEDED(r)) { // what is there, then something new, as far as it belongs to the level
      int s = sub(i, f, l); uint64_t n = levelSize(i, s); auto* m = static_cast<uint8_t*>(data(i, s)); add("contents %llx", (unsigned long long)hash(m, n));
      if (!(g & D3DLOCK_READONLY)) paint(m, n, seed); } }
  void unlock(int i, int f, int l, bool via) override { auto& t = o[i].desc; HRESULT r;
    if (t.kind == TexVolume) r = static_cast<IDirect3DVolumeTexture9*>(o[i].object)->UnlockBox(l);
    else if (via && t.kind == Tex2D) r = static_cast<IDirect3DTexture9*>(o[i].object)->UnlockRect(l);
    else if (via && t.kind == TexCube) r = static_cast<IDirect3DCubeTexture9*>(o[i].object)->UnlockRect(D3DCUBEMAP_FACES(f), l);
    else { auto* s = surface(i, f, l); r = D3DERR_INVALIDCALL; if (s) { r = s->UnlockRect(); s->Release(); } }
    add("unlock %lx", r); }
  void dirty(int i, int f, const D3DBOX* b) override { auto& t = o[i].desc; RECT q; const RECT* pq = nullptr; if (b) { q = { LONG(b->Left), LONG(b->Top), LONG(b->Right), LONG(b->Bottom) }; pq = &q; } HRESULT r = 0;
    if (t.kind == Tex2D) r = static_cast<IDirect3DTexture9*>(o[i].object)->AddDirtyRect(pq);
    if (t.kind == TexCube) r = static_cast<IDirect3DCubeTexture9*>(o[i].object)->AddDirtyRect(D3DCUBEMAP_FACES(f), pq);
    if (t.kind == TexVolume) r = static_cast<IDirect3DVolumeTexture9*>(o[i].object)->AddDirtyBox(b);
    add("dirty %lx", r); }
  void updateSurface(int s, int sf, int sl, const RECT* q, int e, int df, int dl, const POINT* p) override { auto *a = surface(s, sf, sl), *b = surface(e, df, dl); add("update surface %lx", d->UpdateSurface(a, q, b, p)); if (a) a->Release(); if (b) b->Release(); }
  void updateTexture(int s, int e) override { add("update texture %lx", d->UpdateTexture(base(s), base(e))); }
  void readBack(int s, int sf, int sl, int e, int df, int dl) override { auto *a = surface(s, sf, sl), *b = surface(e, df, dl); add("read back %lx", d->GetRenderTargetData(a, b)); if (a) a->Release(); if (b) b->Release(); if (o[e].app) add("app %llx", (unsigned long long)hash(o[e].app, levelSize(e, 0))); }
  void stretch(int s, int sf, int sl, const RECT* q, int e, int df, int dl, const RECT* p, int filter) override { auto *a = surface(s, sf, sl), *b = surface(e, df, dl); add("stretch %lx", d->StretchRect(a, q, b, p, D3DTEXTUREFILTERTYPE(filter))); if (a) a->Release(); if (b) b->Release(); }
  void fill(int i, int f, int l, const RECT* q, uint32_t c) override { auto* a = surface(i, f, l); add("fill %lx", d->ColorFill(a, q, c)); if (a) a->Release(); }
  void mips(int i, int filter) override { auto* b = base(i); if (!b) return; if (filter < 0) b->GenerateMipSubLevels(); else add("filter %lx", b->SetAutoGenFilterType(D3DTEXTUREFILTERTYPE(filter))); add("filter is %d", b->GetAutoGenFilterType()); }
  void lod(int i, uint32_t n) override { auto* b = base(i); if (b) { DWORD before = b->SetLOD(n); add("lod %lu %lu priority %lu %lu", before, b->GetLOD(), b->SetPriority(n), b->GetPriority()); } }
  void preLoad(int i, int f, int l) override { if (l < 0 || o[i].desc.kind == TexVolume) { if (base(i)) base(i)->PreLoad(); return; } if (auto* s = surface(i, f, l)) { s->PreLoad(); s->Release(); } }
  // 0 takes a reference to a part, 1 releases one, 2 looks at the interfaces of a part
  void refs(int i, int f, int l, int op) override { auto& x = o[i];
    if (op == 0) { IUnknown* n = nullptr; if (x.desc.kind == TexVolume) { IDirect3DVolume9* v = nullptr; static_cast<IDirect3DVolumeTexture9*>(x.object)->GetVolumeLevel(l, &v); n = v; } else n = surface(i, f, l); if (n) x.held.push_back(n); }
    else if (op == 1) { if (!x.held.empty()) { add("release %lu", x.held.back()->Release()); x.held.pop_back(); } }
    else if (x.desc.kind != TexVolume) { if (auto* s = surface(i, f, l)) { for (const IID* q : { &__uuidof(IUnknown), &__uuidof(IDirect3DSurface9), &__uuidof(IDirect3DResource9), &__uuidof(IDirect3DTexture9), &__uuidof(IDirect3DBaseTexture9), &__uuidof(IDirect3DCubeTexture9), &__uuidof(IDirect3DDevice9) }) {
        void *c = nullptr, *e = nullptr; HRESULT a = s->QueryInterface(*q, &e), b = s->GetContainer(*q, &c); add("interface %lx %d container %lx %d %d", a, e == s, b, c == x.object, c == static_cast<IDirect3DDevice9Ex*>(d));
        if (e) static_cast<IUnknown*>(e)->Release(); if (c) static_cast<IUnknown*>(c)->Release(); } s->Release(); } }
    counts(i); }
  void setLost(int s) override { lost(s); }
  void sync() override { synchronize(); }
