/// @file stateblock.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief State blocks, which record, capture and apply parts of the state
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <utility>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/constant_copy.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/fixed_function_state.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader.hxx>
#include <d3d9/state.hxx>
#include <d3d9/stateblock.hxx>
#include <d3d9/util.hxx>
#include <d3d9/vertex_declaration.hxx>
#include <log/log.hxx>
#include <swtor-vk/frame_calls.hxx>
#include <util/bit.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Render states of a block with the pixel states
constexpr auto kPixelRenderStates  = dakt::to_array<D3DRENDERSTATETYPE>({
 D3DRS_ZENABLE,
 D3DRS_FILLMODE,
 D3DRS_SHADEMODE,
 D3DRS_ZWRITEENABLE,
 D3DRS_ALPHATESTENABLE,
 D3DRS_LASTPIXEL,
 D3DRS_SRCBLEND,
 D3DRS_DESTBLEND,
 D3DRS_ZFUNC,
 D3DRS_ALPHAREF,
 D3DRS_ALPHAFUNC,
 D3DRS_DITHERENABLE,
 D3DRS_FOGSTART,
 D3DRS_FOGEND,
 D3DRS_FOGDENSITY,
 D3DRS_ALPHABLENDENABLE,
 D3DRS_DEPTHBIAS,
 D3DRS_STENCILENABLE,
 D3DRS_STENCILFAIL,
 D3DRS_STENCILZFAIL,
 D3DRS_STENCILPASS,
 D3DRS_STENCILFUNC,
 D3DRS_STENCILREF,
 D3DRS_STENCILMASK,
 D3DRS_STENCILWRITEMASK,
 D3DRS_TEXTUREFACTOR,
 D3DRS_WRAP0,
 D3DRS_WRAP1,
 D3DRS_WRAP2,
 D3DRS_WRAP3,
 D3DRS_WRAP4,
 D3DRS_WRAP5,
 D3DRS_WRAP6,
 D3DRS_WRAP7,
 D3DRS_WRAP8,
 D3DRS_WRAP9,
 D3DRS_WRAP10,
 D3DRS_WRAP11,
 D3DRS_WRAP12,
 D3DRS_WRAP13,
 D3DRS_WRAP14,
 D3DRS_WRAP15,
 D3DRS_COLORWRITEENABLE,
 D3DRS_BLENDOP,
 D3DRS_SCISSORTESTENABLE,
 D3DRS_SLOPESCALEDEPTHBIAS,
 D3DRS_ANTIALIASEDLINEENABLE,
 D3DRS_TWOSIDEDSTENCILMODE,
 D3DRS_CCW_STENCILFAIL,
 D3DRS_CCW_STENCILZFAIL,
 D3DRS_CCW_STENCILPASS,
 D3DRS_CCW_STENCILFUNC,
 D3DRS_COLORWRITEENABLE1,
 D3DRS_COLORWRITEENABLE2,
 D3DRS_COLORWRITEENABLE3,
 D3DRS_BLENDFACTOR,
 D3DRS_SRGBWRITEENABLE,
 D3DRS_SEPARATEALPHABLENDENABLE,
 D3DRS_SRCBLENDALPHA,
 D3DRS_DESTBLENDALPHA,
 D3DRS_BLENDOPALPHA,
});

/// Render states of a block with the vertex states. Some are in both.
constexpr auto kVertexRenderStates = dakt::to_array<D3DRENDERSTATETYPE>({
 D3DRS_CULLMODE,
 D3DRS_FOGENABLE,
 D3DRS_FOGCOLOR,
 D3DRS_FOGTABLEMODE,
 D3DRS_FOGSTART,
 D3DRS_FOGEND,
 D3DRS_FOGDENSITY,
 D3DRS_RANGEFOGENABLE,
 D3DRS_AMBIENT,
 D3DRS_COLORVERTEX,
 D3DRS_FOGVERTEXMODE,
 D3DRS_CLIPPING,
 D3DRS_LIGHTING,
 D3DRS_LOCALVIEWER,
 D3DRS_EMISSIVEMATERIALSOURCE,
 D3DRS_AMBIENTMATERIALSOURCE,
 D3DRS_DIFFUSEMATERIALSOURCE,
 D3DRS_SPECULARMATERIALSOURCE,
 D3DRS_VERTEXBLEND,
 D3DRS_CLIPPLANEENABLE,
 D3DRS_POINTSIZE,
 D3DRS_POINTSIZE_MIN,
 D3DRS_POINTSPRITEENABLE,
 D3DRS_POINTSCALEENABLE,
 D3DRS_POINTSCALE_A,
 D3DRS_POINTSCALE_B,
 D3DRS_POINTSCALE_C,
 D3DRS_MULTISAMPLEANTIALIAS,
 D3DRS_MULTISAMPLEMASK,
 D3DRS_PATCHEDGESTYLE,
 D3DRS_POINTSIZE_MAX,
 D3DRS_INDEXEDVERTEXBLENDENABLE,
 D3DRS_TWEENFACTOR,
 D3DRS_POSITIONDEGREE,
 D3DRS_NORMALDEGREE,
 D3DRS_MINTESSELLATIONLEVEL,
 D3DRS_MAXTESSELLATIONLEVEL,
 D3DRS_ADAPTIVETESS_X,
 D3DRS_ADAPTIVETESS_Y,
 D3DRS_ADAPTIVETESS_Z,
 D3DRS_ADAPTIVETESS_W,
 D3DRS_ENABLEADAPTIVETESSELLATION,
 D3DRS_NORMALIZENORMALS,
 D3DRS_SPECULARENABLE,
 D3DRS_SHADEMODE,
});

/// Sampler states of a block with the pixel states
constexpr auto kPixelSamplerStates = dakt::to_array<D3DSAMPLERSTATETYPE>({
 D3DSAMP_ADDRESSU,
 D3DSAMP_ADDRESSV,
 D3DSAMP_ADDRESSW,
 D3DSAMP_BORDERCOLOR,
 D3DSAMP_MAGFILTER,
 D3DSAMP_MINFILTER,
 D3DSAMP_MIPFILTER,
 D3DSAMP_MIPMAPLODBIAS,
 D3DSAMP_MAXMIPLEVEL,
 D3DSAMP_MAXANISOTROPY,
 D3DSAMP_SRGBTEXTURE,
 D3DSAMP_ELEMENTINDEX,
});

/// @brief Calls a function with the index of every bit that is set
template <usize Bits, typename Fn> void forEachBit(const bit::Bitset<Bits>& set, const Fn& fn) {
  bit::Bitset<Bits> bits = set;

  for (uint32t i = 0U; i < bits.dwordCount(); i++) {
    for (const uint32t Bit : bit::BitMask(bits.dword(i))) {
      fn((i * bit::kBitsPerDword) + Bit);
    }
  }
}

/// @returns The boolean constants that are captured. There is only one dword of them.
auto getBoolMask(bit::Bitset<caps::kMaxOtherConstants> set) noexcept -> uint32t {
  return set.dword(0U);
}

/// @brief Gives the device the same setters as a state block
class DeviceTarget {

  public:
    explicit DeviceTarget(D3D9DeviceEx& device) noexcept
        : m_device(&device) {}

    void setIndices(D3D9IndexBuffer* indexData) const { m_device->SetIndices(indexData); }

    void setRenderState(D3DRENDERSTATETYPE state, DWORD value) const {
      m_device->SetRenderState(state, value);
    }

    void setStateSamplerState(uint32t sampler, D3DSAMPLERSTATETYPE type, DWORD value) const {
      m_device->setStateSamplerState(sampler, type, value);
    }

    void setStreamSource(UINT              streamNumber,
                         D3D9VertexBuffer* streamData,
                         UINT              offsetInBytes,
                         UINT              stride) const {
      m_device->SetStreamSource(streamNumber, streamData, offsetInBytes, stride);
    }

    /// The device always gets the offset
    void setStreamSourceWithoutOffset(UINT              streamNumber,
                                      D3D9VertexBuffer* streamData,
                                      UINT              stride) const {
      setStreamSource(streamNumber, streamData, 0U, stride);
    }

    void setStreamSourceFreq(UINT streamNumber, UINT setting) const {
      m_device->SetStreamSourceFreq(streamNumber, setting);
    }

    void setStateTexture(uint32t sampler, IDirect3DBaseTexture9* texture) const {
      m_device->setStateTexture(sampler, texture);
    }

    void setVertexShader(D3D9VertexShader* shader) const { m_device->SetVertexShader(shader); }

    void setPixelShader(D3D9PixelShader* shader) const { m_device->SetPixelShader(shader); }

    void setMaterial(const D3DMATERIAL9& material) const { m_device->SetMaterial(&material); }

    void setLight(DWORD index, const D3DLIGHT9& light) const { m_device->SetLight(index, &light); }

    void lightEnable(DWORD index, bool enable) const { m_device->LightEnable(index, BOOL{enable}); }

    void setStateTransform(uint32t index, const D3DMATRIX* matrix) const {
      m_device->setStateTransform(index, matrix);
    }

    void
    setStateTextureStageState(uint32t stage, D3D9TextureStageStateType type, DWORD value) const {
      m_device->setStateTextureStageState(stage, type, value);
    }

    void setViewport(const D3DVIEWPORT9& viewport) const { m_device->SetViewport(&viewport); }

    void setScissorRect(const RECT& rect) const { m_device->SetScissorRect(&rect); }

    void setClipPlane(DWORD index, const D3D9ClipPlane& plane) const {
      m_device->SetClipPlane(index, plane.coeff.data());
    }

    template <D3D9ShaderType ShaderType, D3D9ConstantType ConstantType, typename T>
    void setShaderConstants(UINT startRegister, const T* constantData, UINT count) const {
      constexpr bool kIsFloat = ConstantType == D3D9ConstantType::kFloat;

      if constexpr (ShaderType == D3D9ShaderType::kVertexShader) {
        if constexpr (kIsFloat) {
          m_device->SetVertexShaderConstantF(startRegister, constantData, count);
        } else {
          m_device->SetVertexShaderConstantI(startRegister, constantData, count);
        }
      } else {
        if constexpr (kIsFloat) {
          m_device->SetPixelShaderConstantF(startRegister, constantData, count);
        } else {
          m_device->SetPixelShaderConstantI(startRegister, constantData, count);
        }
      }
    }

    void setVertexBoolBitfield(uint32t index, uint32t mask, uint32t bits) const {
      m_device->setVertexBoolBitfield(index, mask, bits);
    }

    void setPixelBoolBitfield(uint32t index, uint32t mask, uint32t bits) const {
      m_device->setPixelBoolBitfield(index, mask, bits);
    }

  private:
    D3D9DeviceEx* m_device;
};

} // namespace

void D3D9StateCaptures::addLightEnable(uint32t index) {
  if (dakt::ranges::find(lightsEnabled, index) == lightsEnabled.end()) {
    lightsEnabled.push_back(index);
  }
}

D3D9StateBlock::D3D9StateBlock(D3D9DeviceEx* device, D3D9StateBlockType type)
    : D3D9DeviceChild<IDirect3DStateBlock9>(device)
    , m_device_state(&device->getState()) {
  if (type == D3D9StateBlockType::kNone) {
    return;
  }

  if (type == D3D9StateBlockType::kPixelState || type == D3D9StateBlockType::kAll) {
    capturePixelStates();
  }

  if (type == D3D9StateBlockType::kVertexState || type == D3D9StateBlockType::kAll) {
    captureVertexStates();
  }

  if (type == D3D9StateBlockType::kAll) {
    captureOtherStates();
  }

  if (m_captures.flags.test(D3D9CapturedStateFlag::kVertexDecl)) {
    setVertexDeclaration(m_device_state->vertexDecl.ptr());
  }

  copyStates(*this, *m_device_state, true);
}

D3D9StateBlock::~D3D9StateBlock() {
  parent()->decrementLosableCounter();
}

auto STDMETHODCALLTYPE D3D9StateBlock::QueryInterface(REFIID riid, void** ppvObject) -> HRESULT {
  if (ppvObject == nullptr) {
    return E_POINTER;
  }

  *ppvObject = nullptr;

  if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DStateBlock9)) {
    *ppvObject = ref<IDirect3DStateBlock9>(this);
    return S_OK;
  }

  if (logQueryInterfaceError(__uuidof(IDirect3DStateBlock9), riid)) {
    Logger::warn("D3D9StateBlock::QueryInterface: Unknown interface query");
    Logger::warn(str::format(riid));
  }

  return E_NOINTERFACE;
}

auto STDMETHODCALLTYPE D3D9StateBlock::Capture() -> HRESULT {
  const auto Timer = parent()->timeCall(SwvkFrameCall::kCaptureStateBlock);
  const auto Lock  = parent()->lockDevice();

  // A state block can't capture state while another is being recorded
  if (parent()->shouldRecord()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (m_captures.flags.test(D3D9CapturedStateFlag::kVertexDecl)) {
    setVertexDeclaration(m_device_state->vertexDecl.ptr());
  }

  // For whatever reason, D3D9 doesn't capture the stream offset
  copyStates(*this, *m_device_state, false);

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9StateBlock::Apply() -> HRESULT {
  const auto Timer = parent()->timeCall(SwvkFrameCall::kApplyStateBlock);
  const auto Lock  = parent()->lockDevice();

  // A state block can't be applied while another is being recorded
  if (parent()->shouldRecord()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (m_captures.flags.test(D3D9CapturedStateFlag::kVertexDecl) && m_state.vertexDecl != nullptr) {
    parent()->SetVertexDeclaration(m_state.vertexDecl.ptr());
  }

  const DeviceTarget Target(*parent());
  copyStates(Target, m_state, true);

  return D3D_OK;
}

void D3D9StateBlock::setVertexDeclaration(D3D9VertexDecl* decl) {
  m_state.vertexDecl = decl;

  m_captures.flags.set(D3D9CapturedStateFlag::kVertexDecl);
}

void D3D9StateBlock::setIndices(D3D9IndexBuffer* indexData) {
  m_state.indices = indexData;

  m_captures.flags.set(D3D9CapturedStateFlag::kIndices);
}

void D3D9StateBlock::setRenderState(D3DRENDERSTATETYPE state, DWORD value) {
  m_state.renderStates[state] = value;

  m_captures.flags.set(D3D9CapturedStateFlag::kRenderStates);
  m_captures.renderStates.set(state, true);
}

void D3D9StateBlock::setStateSamplerState(uint32t sampler, D3DSAMPLERSTATETYPE type, DWORD value) {
  m_state.samplerStates[sampler][type] = value;

  m_captures.flags.set(D3D9CapturedStateFlag::kSamplerStates);
  m_captures.samplers.set(sampler, true);
  m_captures.samplerStates[sampler].set(type, true);
}

void D3D9StateBlock::setStreamSource(UINT              streamNumber,
                                     D3D9VertexBuffer* streamData,
                                     UINT              offsetInBytes,
                                     UINT              stride) {
  m_state.vertexBuffers[streamNumber].offset = offsetInBytes;

  setStreamSourceWithoutOffset(streamNumber, streamData, stride);
}

void D3D9StateBlock::setStreamSourceWithoutOffset(UINT              streamNumber,
                                                  D3D9VertexBuffer* streamData,
                                                  UINT              stride) {
  D3D9VertexBufferBinding& binding = m_state.vertexBuffers[streamNumber];

  binding.vertexBuffer             = streamData;
  binding.stride                   = stride;

  m_captures.flags.set(D3D9CapturedStateFlag::kVertexBuffers);
  m_captures.vertexBuffers.set(streamNumber, true);
}

void D3D9StateBlock::setStreamSourceFreq(UINT streamNumber, UINT setting) {
  m_state.streamFreq[streamNumber] = setting;

  m_captures.flags.set(D3D9CapturedStateFlag::kStreamFreq);
  m_captures.streamFreq.set(streamNumber, true);
}

void D3D9StateBlock::setStateTexture(uint32t sampler, IDirect3DBaseTexture9* texture) {
  m_state.textures[sampler].set(texture);

  m_captures.flags.set(D3D9CapturedStateFlag::kTextures);
  m_captures.textures.set(sampler, true);
}

void D3D9StateBlock::setVertexShader(D3D9VertexShader* shader) {
  m_state.vertexShader = shader;

  m_captures.flags.set(D3D9CapturedStateFlag::kVertexShader);
}

void D3D9StateBlock::setPixelShader(D3D9PixelShader* shader) {
  m_state.pixelShader = shader;

  m_captures.flags.set(D3D9CapturedStateFlag::kPixelShader);
}

void D3D9StateBlock::setMaterial(const D3DMATERIAL9& material) {
  *m_state.material = material;

  m_captures.flags.set(D3D9CapturedStateFlag::kMaterial);
}

void D3D9StateBlock::setLight(DWORD index, const D3DLIGHT9& light) {
  if (index >= m_state.lights.size()) {
    m_state.lights.resize(usize{index} + 1U);
  }

  D3D9LightState& state = m_state.lights[index];
  state.isValid         = true;
  state.light           = light;

  m_captures.flags.set(D3D9CapturedStateFlag::kLights);
}

void D3D9StateBlock::lightEnable(DWORD index, bool enable) {
  if (index >= m_state.lights.size()) [[unlikely]] {
    m_state.lights.resize(usize{index} + 1U);
  }

  // Apply default light on enable, but not disable. No idea if this is correct, but matches the
  // old logic.
  D3D9LightState& state = m_state.lights[index];
  state.isEnabled       = enable;

  if (enable) {
    state.isValid = true;
  }

  m_captures.addLightEnable(index);
  m_captures.flags.set(D3D9CapturedStateFlag::kLights);
}

void D3D9StateBlock::setStateTransform(uint32t index, const D3DMATRIX* matrix) {
  m_state.transforms[index] = convertMatrix(matrix);

  m_captures.flags.set(D3D9CapturedStateFlag::kTransforms);
  m_captures.transforms.set(index, true);
}

void D3D9StateBlock::setStateTextureStageState(uint32t                   stage,
                                               D3D9TextureStageStateType type,
                                               DWORD                     value) {
  const auto Type                    = uint32t{dakt::to_underlying(type)};

  m_state.textureStages[stage][Type] = value;

  m_captures.flags.set(D3D9CapturedStateFlag::kTextureStages);
  m_captures.textureStages.set(stage, true);
  m_captures.textureStageStates[stage].set(Type, true);
}

void D3D9StateBlock::setViewport(const D3DVIEWPORT9& viewport) {
  m_state.viewport = viewport;

  m_captures.flags.set(D3D9CapturedStateFlag::kViewport);
}

void D3D9StateBlock::setScissorRect(const RECT& rect) {
  m_state.scissorRect = rect;

  m_captures.flags.set(D3D9CapturedStateFlag::kScissorRect);
}

void D3D9StateBlock::setClipPlane(DWORD index, const D3D9ClipPlane& plane) {
  m_state.clipPlanes[index] = plane;

  m_captures.flags.set(D3D9CapturedStateFlag::kClipPlanes);
  m_captures.clipPlanes.set(index, true);
}

void D3D9StateBlock::setVertexBoolBitfield(uint32t index, uint32t mask, uint32t bits) {
  uint32t& dword = m_state.vsConsts->bConsts[index];
  dword          = (dword & ~mask) | (bits & mask);
}

void D3D9StateBlock::setPixelBoolBitfield(uint32t index, uint32t mask, uint32t bits) {
  uint32t& dword = m_state.psConsts->bConsts[index];
  dword          = (dword & ~mask) | (bits & mask);
}

void D3D9StateBlock::capturePixelStates() {
  m_captures.flags.set(D3D9CapturedStateFlag::kRenderStates,
                       D3D9CapturedStateFlag::kSamplerStates,
                       D3D9CapturedStateFlag::kPixelShader,
                       D3D9CapturedStateFlag::kPsConstants,
                       D3D9CapturedStateFlag::kTextureStages);

  for (const D3DRENDERSTATETYPE State : kPixelRenderStates) {
    m_captures.renderStates.set(State, true);
  }

  for (uint32t i = 0U; i < kFirstVsSamplerSlot; i++) {
    m_captures.samplers.set(i, true);

    for (const D3DSAMPLERSTATETYPE State : kPixelSamplerStates) {
      m_captures.samplerStates[i].set(State, true);
    }
  }

  m_captures.psConsts.fConsts.setAll();
  m_captures.psConsts.iConsts.setAll();
  m_captures.psConsts.bConsts.setAll();

  m_captures.textureStages.setAll();

  for (auto& stage : m_captures.textureStageStates) {
    stage.setAll();
  }
}

void D3D9StateBlock::captureVertexStates() {
  m_captures.flags.set(D3D9CapturedStateFlag::kRenderStates,
                       D3D9CapturedStateFlag::kSamplerStates,
                       D3D9CapturedStateFlag::kVertexShader,
                       D3D9CapturedStateFlag::kVsConstants,
                       D3D9CapturedStateFlag::kVertexDecl,
                       D3D9CapturedStateFlag::kStreamFreq,
                       D3D9CapturedStateFlag::kLights);

  for (const D3DRENDERSTATETYPE State : kVertexRenderStates) {
    m_captures.renderStates.set(State, true);
  }

  for (uint32t i = kFirstVsSamplerSlot; i < kD3D9SamplerCount; i++) {
    m_captures.samplers.set(i, true);
    m_captures.samplerStates[i].set(D3DSAMP_DMAPOFFSET, true);
  }

  m_captures.vsConsts.fConsts.setAll();
  m_captures.vsConsts.iConsts.setAll();
  m_captures.vsConsts.bConsts.setAll();

  m_captures.streamFreq.setAll();

  for (uint32t i = 0U; i < m_device_state->lights.size(); i++) {
    m_captures.addLightEnable(i);
  }
}

void D3D9StateBlock::captureOtherStates() {
  m_captures.flags.set(D3D9CapturedStateFlag::kTextures,
                       D3D9CapturedStateFlag::kVertexBuffers,
                       D3D9CapturedStateFlag::kIndices,
                       D3D9CapturedStateFlag::kViewport,
                       D3D9CapturedStateFlag::kScissorRect,
                       D3D9CapturedStateFlag::kClipPlanes,
                       D3D9CapturedStateFlag::kTransforms,
                       D3D9CapturedStateFlag::kMaterial);

  m_captures.textures.setAll();
  m_captures.vertexBuffers.setAll();
  m_captures.clipPlanes.setAll();
  m_captures.transforms.setAll();
}

template <typename Target, typename Source>
void D3D9StateBlock::copyStates(Target& target, const Source& source, bool withStreamOffset) const {
  using enum D3D9CapturedStateFlag;
  const D3D9CapturedStateFlags Flags = m_captures.flags;

  // The setters of the device can depend on states that were set before, so the order counts
  if (Flags.test(kStreamFreq)) {
    forEachBit(m_captures.streamFreq, [&target, &source](uint32t index) -> void {
      target.setStreamSourceFreq(index, source.streamFreq[index]);
    });
  }

  if (Flags.test(kIndices)) {
    target.setIndices(source.indices.ptr());
  }

  copyArrays(target, source, withStreamOffset);

  if (Flags.test(kViewport)) {
    target.setViewport(source.viewport);
  }

  if (Flags.test(kScissorRect)) {
    target.setScissorRect(source.scissorRect);
  }

  if (Flags.test(kClipPlanes)) {
    forEachBit(m_captures.clipPlanes, [&target, &source](uint32t index) -> void {
      target.setClipPlane(index, source.clipPlanes[index]);
    });
  }

  copyConstants(target, source);

  if (Flags.test(kLights)) {
    for (uint32t i = 0U; i < source.lights.size(); i++) {
      if (source.lights[i].isValid) {
        target.setLight(i, source.lights[i].light);
      }
    }

    for (const uint32t Index : m_captures.lightsEnabled) {
      if (Index < source.lights.size()) {
        target.lightEnable(Index, source.lights[Index].isEnabled);
      }
    }
  }
}

template <typename Target, typename Source>
void D3D9StateBlock::copyArrays(Target& target, const Source& source, bool withStreamOffset) const {
  using enum D3D9CapturedStateFlag;
  const D3D9CapturedStateFlags Flags = m_captures.flags;

  if (Flags.test(kRenderStates)) {
    forEachBit(m_captures.renderStates, [&target, &source](uint32t index) -> void {
      target.setRenderState(dakt::bit_cast<D3DRENDERSTATETYPE>(index), source.renderStates[index]);
    });
  }

  if (Flags.test(kSamplerStates)) {
    forEachBit(m_captures.samplers, [this, &target, &source](uint32t sampler) -> void {
      forEachBit(m_captures.samplerStates[sampler],
                 [&target, &source, sampler](uint32t index) -> void {
                   target.setStateSamplerState(sampler,
                                               dakt::bit_cast<D3DSAMPLERSTATETYPE>(index),
                                               source.samplerStates[sampler][index]);
                 });
    });
  }

  if (Flags.test(kVertexBuffers)) {
    forEachBit(
      m_captures.vertexBuffers, [&target, &source, withStreamOffset](uint32t index) -> void {
        const D3D9VertexBufferBinding& binding = source.vertexBuffers[index];

        if (withStreamOffset) {
          target.setStreamSource(index, binding.vertexBuffer.ptr(), binding.offset, binding.stride);
        } else {
          target.setStreamSourceWithoutOffset(index, binding.vertexBuffer.ptr(), binding.stride);
        }
      });
  }

  if (Flags.test(kMaterial)) {
    target.setMaterial(*source.material);
  }

  if (Flags.test(kTextures)) {
    forEachBit(m_captures.textures, [&target, &source](uint32t index) -> void {
      target.setStateTexture(index, source.textures[index].get());
    });
  }

  if (Flags.test(kVertexShader)) {
    target.setVertexShader(source.vertexShader.ptr());
  }

  if (Flags.test(kPixelShader)) {
    target.setPixelShader(source.pixelShader.ptr());
  }

  if (Flags.test(kTransforms)) {
    forEachBit(m_captures.transforms, [&target, &source](uint32t index) -> void {
      const auto Matrix = dakt::bit_cast<D3DMATRIX>(source.transforms[index]);
      target.setStateTransform(index, &Matrix);
    });
  }

  if (Flags.test(kTextureStages)) {
    forEachBit(m_captures.textureStages, [this, &target, &source](uint32t stage) -> void {
      forEachBit(m_captures.textureStageStates[stage],
                 [&target, &source, stage](uint32t index) -> void {
                   target.setStateTextureStageState(
                     stage,
                     dakt::bit_cast<D3D9TextureStageStateType>(static_cast<uint8t>(index)),
                     source.textureStages[stage][index]);
                 });
    });
  }
}

template <typename Target, typename Source>
void D3D9StateBlock::copyConstants(Target& target, const Source& source) const {
  using enum D3D9ShaderType;

  if (m_captures.flags.test(D3D9CapturedStateFlag::kVsConstants)) {
    const D3D9ShaderConstantsVsSoftware& constants = *source.vsConsts;

    forEachBit(m_captures.vsConsts.fConsts, [&target, &constants](uint32t index) -> void {
      target.template setShaderConstants<kVertexShader, D3D9ConstantType::kFloat>(
        index, constants.fConsts[index].data.data(), 1U);
    });

    forEachBit(m_captures.vsConsts.iConsts, [&target, &constants](uint32t index) -> void {
      target.template setShaderConstants<kVertexShader, D3D9ConstantType::kInt>(
        index, constants.iConsts[index].data.data(), 1U);
    });

    if (const uint32t Mask = getBoolMask(m_captures.vsConsts.bConsts); Mask != 0U) {
      target.setVertexBoolBitfield(0U, Mask, constants.bConsts[0]);
    }
  }

  if (m_captures.flags.test(D3D9CapturedStateFlag::kPsConstants)) {
    const D3D9ShaderConstantsPs& constants = *source.psConsts;

    forEachBit(m_captures.psConsts.fConsts, [&target, &constants](uint32t index) -> void {
      target.template setShaderConstants<kPixelShader, D3D9ConstantType::kFloat>(
        index, constants.fConsts[index].data.data(), 1U);
    });

    forEachBit(m_captures.psConsts.iConsts, [&target, &constants](uint32t index) -> void {
      target.template setShaderConstants<kPixelShader, D3D9ConstantType::kInt>(
        index, constants.iConsts[index].data.data(), 1U);
    });

    if (const uint32t Mask = getBoolMask(m_captures.psConsts.bConsts); Mask != 0U) {
      target.setPixelBoolBitfield(0U, Mask, constants.bConsts[0]);
    }
  }
}

DAKTLIB_END_NAMESPACE_SWVK
