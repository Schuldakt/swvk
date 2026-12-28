// D3D9DeviceEx::BindSampler makes each sampler on another thread from a D3D9SamplerInfo. This keeps what the port's rules
// for anisotropic filtering depend on, in the same order, for expected() in up_context.inl.
#include "d3d9/d3d9_device.h"
struct SamplerSource { DWORD minFilter, mipFilter, maxAnisotropy, maxMipLevel; float bias; bool cube, volume, mips; };
static std::deque<SamplerSource> samplerSources;
static dxvk::D3D9SamplerInfo keepSampler(const std::array<DWORD, dxvk::SamplerStateCount>& s, const dxvk::D3D9CommonTexture* t) {
  float bias; memcpy(&bias, &s[D3DSAMP_MIPMAPLODBIAS], 4);
  samplerSources.push_back({ s[D3DSAMP_MINFILTER], s[D3DSAMP_MIPFILTER], s[D3DSAMP_MAXANISOTROPY], s[D3DSAMP_MAXMIPLEVEL], bias, t && t->GetType() == D3DRTYPE_CUBETEXTURE, t && t->GetType() == D3DRTYPE_VOLUMETEXTURE, t && t->Desc()->MipLevels > 1 });
  return dxvk::D3D9SamplerInfo(s); }
#define D3D9SamplerInfo(state) keepSampler(state, tex)
