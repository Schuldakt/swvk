/// @file state.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Everything that an application can set on a device
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <bit>
#include <exception>
#include <span>
#include <utility>

#include <com/include.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/include.hxx>
#include <d3d9/object_lookup.hxx>
#include <d3d9/state.hxx>
#include <d3d9/texture_object.hxx>
#include <d3d9/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief A render state and its value after a reset
struct RenderStateDefault {
    D3DRENDERSTATETYPE state;
    DWORD              value;
};

/// @returns The value of a state that is a floating-point number
constexpr auto fromFloat(float value) noexcept -> DWORD {
  return dakt::bit_cast<DWORD>(value);
}

/// All channels of a render target
constexpr DWORD kWriteAll            = 0xFU;

constexpr auto  kRenderStateDefaults = dakt::to_array<RenderStateDefault>({
 {  .state = D3DRS_SEPARATEALPHABLENDENABLE,                 .value = FALSE},
 {          .state = D3DRS_ALPHABLENDENABLE,                 .value = FALSE},
 {                   .state = D3DRS_BLENDOP,        .value = D3DBLENDOP_ADD},
 {              .state = D3DRS_BLENDOPALPHA,        .value = D3DBLENDOP_ADD},
 {                 .state = D3DRS_DESTBLEND,         .value = D3DBLEND_ZERO},
 {            .state = D3DRS_DESTBLENDALPHA,         .value = D3DBLEND_ZERO},
 {          .state = D3DRS_COLORWRITEENABLE,             .value = kWriteAll},
 {         .state = D3DRS_COLORWRITEENABLE1,             .value = kWriteAll},
 {         .state = D3DRS_COLORWRITEENABLE2,             .value = kWriteAll},
 {         .state = D3DRS_COLORWRITEENABLE3,             .value = kWriteAll},
 {                  .state = D3DRS_SRCBLEND,          .value = D3DBLEND_ONE},
 {             .state = D3DRS_SRCBLENDALPHA,          .value = D3DBLEND_ONE},
 {               .state = D3DRS_BLENDFACTOR,          .value = 0xFFFF'FFFFU},

 {                     .state = D3DRS_ZFUNC,      .value = D3DCMP_LESSEQUAL},
 {       .state = D3DRS_TWOSIDEDSTENCILMODE,                 .value = FALSE},
 {              .state = D3DRS_ZWRITEENABLE,                  .value = TRUE},
 {             .state = D3DRS_STENCILENABLE,                 .value = FALSE},
 {               .state = D3DRS_STENCILFAIL,     .value = D3DSTENCILOP_KEEP},
 {              .state = D3DRS_STENCILZFAIL,     .value = D3DSTENCILOP_KEEP},
 {               .state = D3DRS_STENCILPASS,     .value = D3DSTENCILOP_KEEP},
 {               .state = D3DRS_STENCILFUNC,         .value = D3DCMP_ALWAYS},
 {           .state = D3DRS_CCW_STENCILFAIL,     .value = D3DSTENCILOP_KEEP},
 {          .state = D3DRS_CCW_STENCILZFAIL,     .value = D3DSTENCILOP_KEEP},
 {           .state = D3DRS_CCW_STENCILPASS,     .value = D3DSTENCILOP_KEEP},
 {           .state = D3DRS_CCW_STENCILFUNC,         .value = D3DCMP_ALWAYS},
 {               .state = D3DRS_STENCILMASK,          .value = 0xFFFF'FFFFU},
 {          .state = D3DRS_STENCILWRITEMASK,          .value = 0xFFFF'FFFFU},
 {                .state = D3DRS_STENCILREF,                    .value = 0U},

 {                  .state = D3DRS_FILLMODE,         .value = D3DFILL_SOLID},
 {                  .state = D3DRS_CULLMODE,           .value = D3DCULL_CCW},
 {                 .state = D3DRS_DEPTHBIAS,       .value = fromFloat(0.0F)},
 {       .state = D3DRS_SLOPESCALEDEPTHBIAS,       .value = fromFloat(0.0F)},
 {         .state = D3DRS_SCISSORTESTENABLE,                 .value = FALSE},

 {           .state = D3DRS_ALPHATESTENABLE,                 .value = FALSE},
 {                 .state = D3DRS_ALPHAFUNC,         .value = D3DCMP_ALWAYS},
 {                  .state = D3DRS_ALPHAREF,                    .value = 0U},

 {      .state = D3DRS_MULTISAMPLEANTIALIAS,                  .value = TRUE},
 {           .state = D3DRS_MULTISAMPLEMASK,          .value = 0xFFFF'FFFFU},

 {             .state = D3DRS_TEXTUREFACTOR,          .value = 0xFFFF'FFFFU},

 {     .state = D3DRS_DIFFUSEMATERIALSOURCE,         .value = D3DMCS_COLOR1},
 {    .state = D3DRS_SPECULARMATERIALSOURCE,         .value = D3DMCS_COLOR2},
 {     .state = D3DRS_AMBIENTMATERIALSOURCE,       .value = D3DMCS_MATERIAL},
 {    .state = D3DRS_EMISSIVEMATERIALSOURCE,       .value = D3DMCS_MATERIAL},
 {                  .state = D3DRS_LIGHTING,                  .value = TRUE},
 {               .state = D3DRS_COLORVERTEX,                  .value = TRUE},
 {               .state = D3DRS_LOCALVIEWER,                  .value = TRUE},
 {            .state = D3DRS_RANGEFOGENABLE,                 .value = FALSE},
 {          .state = D3DRS_NORMALIZENORMALS,                 .value = FALSE},
 {            .state = D3DRS_SPECULARENABLE,                 .value = FALSE},
 {                   .state = D3DRS_AMBIENT,                    .value = 0U},

 {                 .state = D3DRS_FOGENABLE,                 .value = FALSE},
 {                  .state = D3DRS_FOGCOLOR,                    .value = 0U},
 {              .state = D3DRS_FOGTABLEMODE,           .value = D3DFOG_NONE},
 {                  .state = D3DRS_FOGSTART,       .value = fromFloat(0.0F)},
 {                    .state = D3DRS_FOGEND,       .value = fromFloat(1.0F)},
 {                .state = D3DRS_FOGDENSITY,       .value = fromFloat(1.0F)},
 {             .state = D3DRS_FOGVERTEXMODE,           .value = D3DFOG_NONE},

 {           .state = D3DRS_CLIPPLANEENABLE,                    .value = 0U},

 {         .state = D3DRS_POINTSPRITEENABLE,                 .value = FALSE},
 {          .state = D3DRS_POINTSCALEENABLE,                 .value = FALSE},
 {              .state = D3DRS_POINTSCALE_A,       .value = fromFloat(1.0F)},
 {              .state = D3DRS_POINTSCALE_B,       .value = fromFloat(0.0F)},
 {              .state = D3DRS_POINTSCALE_C,       .value = fromFloat(0.0F)},
 {                 .state = D3DRS_POINTSIZE,       .value = fromFloat(1.0F)},
 {             .state = D3DRS_POINTSIZE_MIN,       .value = fromFloat(1.0F)},

 {           .state = D3DRS_SRGBWRITEENABLE,                    .value = 0U},
 {                 .state = D3DRS_SHADEMODE,      .value = D3DSHADE_GOURAUD},

 {               .state = D3DRS_VERTEXBLEND,        .value = D3DVBF_DISABLE},
 {  .state = D3DRS_INDEXEDVERTEXBLENDENABLE,                 .value = FALSE},
 {               .state = D3DRS_TWEENFACTOR,       .value = fromFloat(0.0F)},

 // Nothing implements the states from here on
 {                 .state = D3DRS_LASTPIXEL,                  .value = TRUE},
 {              .state = D3DRS_DITHERENABLE,                 .value = FALSE},
 {                     .state = D3DRS_WRAP0,                    .value = 0U},
 {                     .state = D3DRS_WRAP1,                    .value = 0U},
 {                     .state = D3DRS_WRAP2,                    .value = 0U},
 {                     .state = D3DRS_WRAP3,                    .value = 0U},
 {                     .state = D3DRS_WRAP4,                    .value = 0U},
 {                     .state = D3DRS_WRAP5,                    .value = 0U},
 {                     .state = D3DRS_WRAP6,                    .value = 0U},
 {                     .state = D3DRS_WRAP7,                    .value = 0U},
 {                  .state = D3DRS_CLIPPING,                  .value = TRUE},
 {            .state = D3DRS_PATCHEDGESTYLE, .value = D3DPATCHEDGE_DISCRETE},
 {         .state = D3DRS_DEBUGMONITORTOKEN,         .value = D3DDMT_ENABLE},
 {            .state = D3DRS_POSITIONDEGREE,       .value = D3DDEGREE_CUBIC},
 {              .state = D3DRS_NORMALDEGREE,      .value = D3DDEGREE_LINEAR},
 {     .state = D3DRS_ANTIALIASEDLINEENABLE,                 .value = FALSE},
 {      .state = D3DRS_MINTESSELLATIONLEVEL,       .value = fromFloat(1.0F)},
 {      .state = D3DRS_MAXTESSELLATIONLEVEL,       .value = fromFloat(1.0F)},
 {            .state = D3DRS_ADAPTIVETESS_X,       .value = fromFloat(0.0F)},
 {            .state = D3DRS_ADAPTIVETESS_Y,       .value = fromFloat(0.0F)},
 {            .state = D3DRS_ADAPTIVETESS_Z,       .value = fromFloat(1.0F)},
 {            .state = D3DRS_ADAPTIVETESS_W,       .value = fromFloat(0.0F)},
 {.state = D3DRS_ENABLEADAPTIVETESSELLATION,                 .value = FALSE},
 {                     .state = D3DRS_WRAP8,                    .value = 0U},
 {                     .state = D3DRS_WRAP9,                    .value = 0U},
 {                    .state = D3DRS_WRAP10,                    .value = 0U},
 {                    .state = D3DRS_WRAP11,                    .value = 0U},
 {                    .state = D3DRS_WRAP12,                    .value = 0U},
 {                    .state = D3DRS_WRAP13,                    .value = 0U},
 {                    .state = D3DRS_WRAP14,                    .value = 0U},
 {                    .state = D3DRS_WRAP15,                    .value = 0U},
});

} // namespace

D3D9TextureBinding::~D3D9TextureBinding() {
  try {
    set(nullptr);
  } catch (...) {
    dakt::terminate();
  }
}

void D3D9TextureBinding::set(IDirect3DBaseTexture9* texture) {
  set(texture, findObject<D3D9TextureObject>(texture));
}

void D3D9TextureBinding::set(IDirect3DBaseTexture9* texture, D3D9TextureObject* object) {
  // The new reference comes first, in case that it is the same texture
  if (object != nullptr) {
    object->addTextureRef();
  }

  m_texture                  = texture;
  D3D9TextureObject* pBefore = dakt::exchange(m_object, object);

  if (pBefore != nullptr) {
    pBefore->releaseTextureRef();
  }
}

D3D9SamplerInfo::D3D9SamplerInfo(const D3D9SamplerState& state) noexcept
    : addressU(dakt::bit_cast<D3DTEXTUREADDRESS>(state[D3DSAMP_ADDRESSU]))
    , addressV(dakt::bit_cast<D3DTEXTUREADDRESS>(state[D3DSAMP_ADDRESSV]))
    , addressW(dakt::bit_cast<D3DTEXTUREADDRESS>(state[D3DSAMP_ADDRESSW]))
    , borderColor(state[D3DSAMP_BORDERCOLOR])
    , magFilter(dakt::bit_cast<D3DTEXTUREFILTERTYPE>(state[D3DSAMP_MAGFILTER]))
    , minFilter(dakt::bit_cast<D3DTEXTUREFILTERTYPE>(state[D3DSAMP_MINFILTER]))
    , mipFilter(dakt::bit_cast<D3DTEXTUREFILTERTYPE>(state[D3DSAMP_MIPFILTER]))
    , mipLodBias(dakt::bit_cast<float>(state[D3DSAMP_MIPMAPLODBIAS]))
    , maxMipLevel(state[D3DSAMP_MAXMIPLEVEL])
    , maxAnisotropy(state[D3DSAMP_MAXANISOTROPY]) {
}

void setDefaultRenderStates(D3D9RenderStates& renderStates,
                            bool              autoDepthStencil,
                            float             maxPointSize) noexcept {
  for (const auto& [State, Value] : kRenderStateDefaults) {
    renderStates[State] = Value;
  }

  renderStates[D3DRS_ZENABLE]       = autoDepthStencil ? D3DZB_TRUE : D3DZB_FALSE;
  renderStates[D3DRS_POINTSIZE_MAX] = fromFloat(maxPointSize);
}

void setDefaultTextureStages(
  dakt::span<D3D9TextureStageState, caps::kTextureStageCount> textureStages) noexcept {
  using enum D3D9TextureStageStateType;

  for (uint32t i = 0U; i < textureStages.size(); i++) {
    // Only the first stage does something: it multiplies the texture with the vertex color
    const bool bFirst = i == 0U;
    const auto Set    = [&stage = textureStages[i]](D3D9TextureStageStateType type,
                                                    DWORD                     value) -> void {
      stage[dakt::to_underlying(type)] = value;
    };

    Set(kColorOp, bFirst ? D3DTOP_MODULATE : D3DTOP_DISABLE);
    Set(kColorArg1, D3DTA_TEXTURE);
    Set(kColorArg2, D3DTA_CURRENT);
    Set(kAlphaOp, bFirst ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE);
    Set(kAlphaArg1, D3DTA_TEXTURE);
    Set(kAlphaArg2, D3DTA_CURRENT);
    Set(kBumpEnvMat00, fromFloat(0.0F));
    Set(kBumpEnvMat01, fromFloat(0.0F));
    Set(kBumpEnvMat10, fromFloat(0.0F));
    Set(kBumpEnvMat11, fromFloat(0.0F));
    Set(kTexCoordIndex, i);
    Set(kBumpEnvLScale, fromFloat(0.0F));
    Set(kBumpEnvLOffset, fromFloat(0.0F));
    Set(kTextureTransformFlags, D3DTTFF_DISABLE);
    Set(kColorArg0, D3DTA_CURRENT);
    Set(kAlphaArg0, D3DTA_CURRENT);
    Set(kResultArg, D3DTA_CURRENT);
    Set(kConstant, 0U);
  }
}

void setDefaultSamplerStates(
  dakt::span<D3D9SamplerState, kD3D9SamplerCount> samplerStates) noexcept {
  for (D3D9SamplerState& state : samplerStates) {
    state[D3DSAMP_ADDRESSU]      = D3DTADDRESS_WRAP;
    state[D3DSAMP_ADDRESSV]      = D3DTADDRESS_WRAP;
    state[D3DSAMP_ADDRESSW]      = D3DTADDRESS_WRAP;
    state[D3DSAMP_BORDERCOLOR]   = 0U;
    state[D3DSAMP_MAGFILTER]     = D3DTEXF_POINT;
    state[D3DSAMP_MINFILTER]     = D3DTEXF_POINT;
    state[D3DSAMP_MIPFILTER]     = D3DTEXF_NONE;
    state[D3DSAMP_MIPMAPLODBIAS] = fromFloat(0.0F);
    state[D3DSAMP_MAXMIPLEVEL]   = 0U;
    state[D3DSAMP_MAXANISOTROPY] = 1U;
    state[D3DSAMP_SRGBTEXTURE]   = 0U;
    state[D3DSAMP_ELEMENTINDEX]  = 0U;
    state[D3DSAMP_DMAPOFFSET]    = 0U;
  }
}

DAKTLIB_END_NAMESPACE_SWVK
