#include <core/config>
#include <com/include.hxx>
#include <d3d9/fake_device.hxx>
#include <crtdbg.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <random>
#include <d3d9/resource.hxx>
#include <log/log.hxx>
#define private public
#include <d3d9/common_texture.hxx>
#undef private
#include <d3d9/subresource.hxx>
#include "c.h"
DAKTLIB_BEGIN_NAMESPACE_SWVK
Logger Logger::instance(dakt::string_view{});
D3D9CommonTexture::D3D9CommonTexture(D3D9DeviceEx* d,const D3D9CommonTextureDesc& p,D3DRESOURCETYPE t,void*):m_device(d),m_desc(p),m_type(t){
 m_exposed_mip_levels = isAutomaticMip()?1:m_desc.mipLevels; m_mapping.formats[1]= m_desc.width&1?VK_FORMAT_R8G8B8A8_SRGB:VK_FORMAT_UNDEFINED; }
D3D9CommonTexture::~D3D9CommonTexture(){}
void D3D9CommonTexture::preLoadSubresource(UINT){}
Rc<SwvkImageView> D3D9CommonTexture::createView(UINT,UINT,VkImageUsageFlags,VkImageLayout,bool){ return nullptr; }
struct R final : D3D9Resource<IDirect3DVertexBuffer9> { using D3D9Resource::D3D9Resource;
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; } void STDMETHODCALLTYPE PreLoad() override {}
 D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_VERTEXBUFFER; } HRESULT STDMETHODCALLTYPE Lock(UINT,UINT,void**,DWORD) override {return 0;}
 HRESULT STDMETHODCALLTYPE Unlock() override {return 0;} HRESULT STDMETHODCALLTYPE GetDesc(D3DVERTEXBUFFER_DESC*) override {return 0;} };
struct Obj : IUnknown { ULONG n=1; HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void**) override {return E_NOINTERFACE;} ULONG STDMETHODCALLTYPE AddRef() override {return ++n;} ULONG STDMETHODCALLTYPE Release() override {return --n;} };
unsigned long long checks,bad; int hit[4];
void cmp(bool ok,const char* w){ checks++; if(!ok&&bad++<10) printf("mismatch %s\n",w); }
D3D9CommonTextureDesc conv(const Desc& d){ D3D9CommonTextureDesc r; r.width=d.w;r.height=d.h;r.depth=d.d;r.arraySize=d.layers;r.mipLevels=d.mips;r.usage=d.usage;r.format=D3D9Format(d.format);r.pool=D3DPOOL(d.pool); return r; }
void op(D3D9CommonTexture& t,int o,uint32t a,uint32t b,const D3DBOX* box,uint64t seq){ switch(o){
 case 0: t.addDirtyBox(box,a%6); break; case 1: t.clearDirtyBoxes(); break; case 2: t.setLocked(a%90,b&1); break; case 3: t.setNeedsReadback(a%90,b&1); break;
 case 4: t.markAllNeedReadback(); break; case 5: t.setNeedsUpload(a%90,b&1); break; case 6: t.setAllNeedUpload(); break; case 7: t.setNeedsMipGen(b&1); break;
 case 8: t.setMipFilter(D3DTEXTUREFILTERTYPE(b%4)); break; case 9: t.trackMappingBufferSequenceNumber(a%100,seq); break; case 10: t.markTransitionedToHazardLayout(); break; case 11: t.destroyBuffer(); break; case 12: t.m_total_size=a; break; } }
void snap(D3D9CommonTexture& t,uint32t s,Snap* o){ uint32t* v=o->v;
 for(int i=0;i<6;i++){ memcpy(v,&t.getDirtyBox(i),24); v+=6; }
 for(int i=0;i<90;i++){ *v++=t.isLocked(i); *v++=t.needsReadback(i); *v++=t.needsUpload(i); }
 *v++=t.isAnySubresourceLocked(); *v++=t.needsAnyReadback(); *v++=t.needsAnyUpload(); *v++=t.needsMipGen(); *v++=t.getMipFilter(); *v++=t.hasBeenTransitionedToHazardLayout();
 uint64t q=t.getMappingBufferSequenceNumber(s%100); *v++=uint32t(q); *v++=uint32t(q>>32); auto e=t.getExtentMip(s); *v++=e.width; *v++=e.height; *v++=e.depth; e=t.getExtent(); *v++=e.width; *v++=e.height; *v++=e.depth;
 *v++=t.countSubresources(); *v++=t.calcSubresource(s%6,s%15); *v++=t.getTotalSize(); *v++=t.isDynamic(); *v++=t.isManaged(); *v++=t.isRenderTarget(); *v++=t.isDepthStencil(); *v++=t.isAutomaticMip(); *v++=t.isSrgbCompatible(); *v++=t.isNull(); *v++=t.isCube(); *v++=t.getType(); *v++=t.getPool(); *v++=t.exposedMipLevels();
 *v++=uint32t(&t.getSampleView(s&1)==&t.m_sample_view.srgb); o->n=uint32t(v-o->v); }
int run(){ dakt::mt19937_64 g(1); auto r=[&](uint32t n){return uint32t(g()%n);}; 
 Obj a[4],b[4]; GUID ids[5]={}; for(int i=0;i<5;i++) ids[i].Data1=i+1;
 for(int n=0;n<20000;n++){ int pool=dakt::array{0,1,2,3,6}[r(5)]; bool ext=r(2); auto* x=upNew(pool,ext); IDirect3DVertexBuffer9* y=new R(nullptr,D3DPOOL(pool),ext);
  for(int k=0;k<100;k++){ REFGUID id=ids[r(5)]; HRESULT p=0,q=0; switch(r(6)){
   case 0: { unsigned char d[40]; for(auto& c:d) c=(unsigned char)g(); DWORD s=r(41),f=r(4)?0:(r(2)?2:0xFFFFFFFE); const void* z=r(8)?d:nullptr; p=x->SetPrivateData(id,z,s,f); q=y->SetPrivateData(id,z,s,f); break; }
   case 1: { int o=r(5); DWORD s=r(4)?8:r(20),f=r(2)?1:3; p=x->SetPrivateData(id,o<4?&a[o]:nullptr,s,f); q=y->SetPrivateData(id,o<4?&b[o]:nullptr,s,f); break; }
   case 2: case 3: { unsigned char d[48],e[48]; memset(d,0xCD,48); memset(e,0xCD,48); DWORD s=r(3)?r(48):8,t=s; bool nd=!r(5),ns=!r(8); p=x->GetPrivateData(id,nd?nullptr:d,ns?nullptr:&s); q=y->GetPrivateData(id,nd?nullptr:e,ns?nullptr:&t); cmp(s==t,"size");
     void *u,*v; memcpy(&u,d,8); memcpy(&v,e,8); int iu=-1,iv=-1; for(int i=0;i<4;i++){ if(u==&a[i]) iu=i; if(v==&b[i]) iv=i; }
     cmp(iu==iv,"interface"); if(iu>=0){ hit[iu]++; a[iu].n--; b[iu].n--; memset(d,0,8); memset(e,0,8);} cmp(!memcmp(d,e,48),"data"); break; }
   case 4: p=x->FreePrivateData(id); q=y->FreePrivateData(id); break;
   case 5: { DWORD v=(DWORD)g(); p=x->SetPriority(v); q=y->SetPriority(v); cmp(x->GetPriority()==y->GetPriority(),"priority"); break; } }
   cmp(p==q,"result"); for(int i=0;i<4;i++) cmp(a[i].n==b[i].n,"references"); }
  upDel(x); delete static_cast<R*>(y); for(int i=0;i<4;i++) cmp(a[i].n==1&&b[i].n==1,"references at the end"); }
 printf("resource: %llu checks, %llu mismatches, %d interfaces read\n",checks,bad,hit[0]+hit[1]+hit[2]+hit[3]);
 const DWORD us[]={0,D3DUSAGE_DYNAMIC,D3DUSAGE_RENDERTARGET,D3DUSAGE_DEPTHSTENCIL,D3DUSAGE_AUTOGENMIPMAP};
 for(int n=0;n<20000;n++){ Desc d={1+r(300),1+r(300),1+r(20),r(2)?1u:6u,1+r(15),us[r(5)]|us[r(5)],r(5)?21u:uint32t(D3D9Format::kNullFormat),dakt::array<UINT,5>{0,1,2,3,6}[r(5)],3+r(3)}; void* x=upTex(&d); D3D9CommonTexture y(nullptr,conv(d),D3DRESOURCETYPE(d.type),nullptr);
  cmp(upUses(&d)==D3D9CommonTexture::usesImage(conv(d)),"uses image");
  for(int k=0;k<60;k++){ int o=r(3)?0:r(13); uint32t p=(uint32t)g(),q=(uint32t)g(); if(o==12)p%=0x10000000; uint64t s=g(); D3DBOX box={r(320),r(320),r(320),r(320),r(24),r(24)}; bool nb=!r(12); upTexOp(x,o,p,q,nb?nullptr:&box,s); op(y,o,p,q,nb?nullptr:&box,s);
   static Snap c,e; memset(&c,0,sizeof c); memset(&e,0,sizeof e); uint32t sub=r(90); upTexSnap(x,sub,&c); snap(y,sub,&e); for(uint32t i=0;i<c.n;i++) cmp(c.v[i]==e.v[i],"texture state"); cmp(c.n==e.n,"n"); }
  upTexDel(x); }
 for(uint32t bits=0;bits<(1u<<20);bits++) for(bool h:{false,true}) cmp(upEx(bits,h)==D3D9CommonTexture::validateExUsages(bits,h),"ex usages");
 printf("%llu checks, %llu mismatches\n",checks,bad); return bad!=0; }
DAKTLIB_END_NAMESPACE_SWVK
int main(){ for(int t:{_CRT_WARN,_CRT_ERROR,_CRT_ASSERT}){ _CrtSetReportMode(t,_CRTDBG_MODE_FILE); _CrtSetReportFile(t,_CRTDBG_FILE_STDERR);} return dakt::swvk::run(); }
