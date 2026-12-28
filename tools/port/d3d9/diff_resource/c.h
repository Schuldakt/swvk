#pragma once
#include <windows.h>
#include <d3d9.h>
#include <cstdint>
struct Desc { UINT w,h,d,layers,mips; DWORD usage; UINT format, pool, type; };
struct Snap { uint32_t v[600]; uint32_t n; };
struct Tex; 
extern "C" {
IDirect3DVertexBuffer9* upNew(int pool,bool ext); void upDel(IDirect3DVertexBuffer9*);
void* upTex(const Desc*); void upTexDel(void*);
void upTexOp(void*,int op,uint32_t a,uint32_t b,const D3DBOX* box,uint64_t seq); void upTexSnap(void*,uint32_t sub,Snap*);
bool upEx(DWORD usage,bool h); bool upUses(const Desc*);
}
