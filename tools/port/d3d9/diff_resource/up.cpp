#include "d3d9/d3d9_resource.h"
#define private public
#include "d3d9/d3d9_common_texture.h"
#undef private
#include "d3d9/d3d9_interop.h"
#include "c.h"
using namespace dxvk;
namespace dxvk { Logger Logger::s_instance("");
// Stand-ins for the parts that need the device
D3D9CommonTexture::D3D9CommonTexture(D3D9DeviceEx* d, IUnknown* i, const D3D9_COMMON_TEXTURE_DESC* p, D3DRESOURCETYPE t, HANDLE*, void*)
 : m_device(d), m_desc(*p), m_type(t), m_d3d9Interop(i, this) {
  m_exposedMipLevels = IsAutomaticMip() ? 1 : m_desc.MipLevels;
  for (auto& b : m_dirtyBoxes) b = {};
  m_mapping.FormatSrgb = m_desc.Width & 1 ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_UNDEFINED; }
D3D9CommonTexture::~D3D9CommonTexture() {}
D3D9VkInteropTexture::D3D9VkInteropTexture(IUnknown* i, D3D9CommonTexture* t) : m_interface(i), m_texture(t) {}
D3D9VkInteropTexture::~D3D9VkInteropTexture() {}
}
struct R final : D3D9Resource<IDirect3DVertexBuffer9> { using D3D9Resource::D3D9Resource;
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) { return E_NOINTERFACE; } void STDMETHODCALLTYPE PreLoad() {}
 D3DRESOURCETYPE STDMETHODCALLTYPE GetType() { return D3DRTYPE_VERTEXBUFFER; } HRESULT STDMETHODCALLTYPE Lock(UINT,UINT,void**,DWORD){return 0;}
 HRESULT STDMETHODCALLTYPE Unlock(){return 0;} HRESULT STDMETHODCALLTYPE GetDesc(D3DVERTEXBUFFER_DESC*){return 0;} };
static D3D9_COMMON_TEXTURE_DESC conv(const Desc* d) { D3D9_COMMON_TEXTURE_DESC r = {}; r.Width=d->w; r.Height=d->h; r.Depth=d->d; r.ArraySize=d->layers; r.MipLevels=d->mips; r.Usage=d->usage; r.Format=D3D9Format(d->format); r.Pool=D3DPOOL(d->pool); return r; }
extern "C" {
IDirect3DVertexBuffer9* upNew(int p,bool e){ return new R(nullptr, D3DPOOL(p), e); } void upDel(IDirect3DVertexBuffer9* r){ delete static_cast<R*>(r); }
void* upTex(const Desc* d){ auto x = conv(d); return new D3D9CommonTexture(nullptr,nullptr,&x,D3DRESOURCETYPE(d->type),nullptr,nullptr); } void upTexDel(void* t){ delete (D3D9CommonTexture*)t; }
bool upEx(DWORD u,bool h){ HANDLE x; return D3D9CommonTexture::ValidateExUsages(u, h ? &x : nullptr); }
bool upUses(const Desc* d){ auto x = conv(d); return D3D9CommonTexture::TextureUsesImage(&x); }
void upTexOp(void* p,int op,uint32_t a,uint32_t b,const D3DBOX* box,uint64_t seq){ auto& t=*(D3D9CommonTexture*)p; switch(op){
 case 0: t.AddDirtyBox(box,a%6); break; case 1: t.ClearDirtyBoxes(); break; case 2: t.SetLocked(a%90,b&1); break; case 3: t.SetNeedsReadback(a%90,b&1); break;
 case 4: t.MarkAllNeedReadback(); break; case 5: t.SetNeedsUpload(a%90,b&1); break; case 6: t.SetAllNeedUpload(); break; case 7: t.SetNeedsMipGen(b&1); break;
 case 8: t.SetMipFilter(D3DTEXTUREFILTERTYPE(b%4)); break; case 9: t.TrackMappingBufferSequenceNumber(a%100,seq); break; case 10: t.MarkTransitionedToHazardLayout(); break; case 11: t.DestroyBuffer(); break; case 12: t.m_totalSize=a; break; } }
void upTexSnap(void* p,uint32_t s,Snap* o){ auto& t=*(D3D9CommonTexture*)p; uint32_t* v=o->v; 
 for(int i=0;i<6;i++){ memcpy(v,&t.GetDirtyBox(i),24); v+=6; }
 for(int i=0;i<90;i++){ *v++=t.GetLocked(i); *v++=t.NeedsReadback(i); *v++=t.NeedsUpload(i); }
 *v++=t.IsAnySubresourceLocked(); *v++=t.NeedsAnyReadback(); *v++=t.NeedsAnyUpload(); *v++=t.NeedsMipGen(); *v++=t.GetMipFilter(); *v++=t.HasBeenTransitionedToHazardLayout();
 uint64_t q=t.GetMappingBufferSequenceNumber(s%100); *v++=uint32_t(q); *v++=uint32_t(q>>32); auto e=t.GetExtentMip(s); *v++=e.width; *v++=e.height; *v++=e.depth; e=t.GetExtent(); *v++=e.width; *v++=e.height; *v++=e.depth;
 *v++=t.CountSubresources(); *v++=t.CalcSubresource(s%6,s%15); *v++=t.GetTotalSize(); *v++=t.IsDynamic(); *v++=t.IsManaged(); *v++=t.IsRenderTarget(); *v++=t.IsDepthStencil(); *v++=t.IsAutomaticMip(); *v++=t.IsSrgbCompatible(); *v++=t.IsNull(); *v++=t.IsCube(); *v++=t.GetType(); *v++=t.GetPool(); *v++=t.ExposedMipLevels();
 *v++=uint32_t(&t.GetSampleView(s&1)==&t.m_sampleView.Srgb); o->n=uint32_t(v-o->v); }
}
