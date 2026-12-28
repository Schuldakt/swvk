/// @file device_fixed_function.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief State of the Direct3D 9 device for the shaders that replace the fixed-function pipeline
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <bit>
#include <span>
#include <utility>

#include <com/include.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/constant_buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/fixed_function.hxx>
#include <d3d9/fixed_function_state.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/spec_data.hxx>
#include <d3d9/state.hxx>
#include <d3d9/util.hxx>
#include <d3d9/vertex_declaration.hxx>
#include <util/matrix.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

using enum D3D9DeviceDirtyFlag;
using enum D3D9TextureStageStateType;

constexpr auto isEnabled(DWORD value) noexcept -> bool {
  return value != 0U;
}

constexpr auto get(const D3D9TextureStageState& stage, D3D9TextureStageStateType type) noexcept
  -> DWORD {
  return stage[dakt::to_underlying(type)];
}

auto getOp(const D3D9TextureStageState& stage, D3D9TextureStageStateType type) noexcept
  -> D3DTEXTUREOP {
  return dakt::bit_cast<D3DTEXTUREOP>(get(stage, type));
}

constexpr auto isBumpMap(D3DTEXTUREOP op) noexcept -> bool {
  return op == D3DTOP_BUMPENVMAP || op == D3DTOP_BUMPENVMAPLUMINANCE;
}

/// @returns Bit mask of the arguments 0, 1 and 2 that an operation uses
constexpr auto getArgMask(D3DTEXTUREOP op) noexcept -> uint32t {
  constexpr uint32t kArg1 = 1U << 1U;
  constexpr uint32t kArg2 = 1U << 2U;
  constexpr uint32t kAll  = 0b111U;

  switch (op) {
    // No args used
    case D3DTOP_DISABLE:
    case D3DTOP_BUMPENVMAP:
    case D3DTOP_BUMPENVMAPLUMINANCE: return 0U;

    // Arg 1 only
    case D3DTOP_SELECTARG1         :
    case D3DTOP_PREMODULATE        : return kArg1;

    // Arg 2 only
    case D3DTOP_SELECTARG2         : return kArg2;

    // Arg 0, 1, 2
    case D3DTOP_MULTIPLYADD        :
    case D3DTOP_LERP               : return kAll;

    // Arg 1, 2
    default                        : return kArg1 | kArg2;
  }
}

/// @returns The arguments, with 0 for those that the operation does not use
constexpr auto selectArgs(D3DTEXTUREOP op, dakt::array<DWORD, 3> args) noexcept
  -> dakt::array<DWORD, 3> {
  const uint32t Mask = getArgMask(op);

  for (uint32t i = 0U; i < args.size(); i++) {
    if ((Mask & (1U << i)) == 0U) {
      args[i] = 0U;
    }
  }

  return args;
}

auto getColorArgs(const D3D9TextureStageState& stage) noexcept -> dakt::array<DWORD, 3> {
  return {get(stage, kColorArg0), get(stage, kColorArg1), get(stage, kColorArg2)};
}

auto getAlphaArgs(const D3D9TextureStageState& stage) noexcept -> dakt::array<DWORD, 3> {
  return {get(stage, kAlphaArg0), get(stage, kAlphaArg1), get(stage, kAlphaArg2)};
}

/// @returns Whether an argument that the operation uses is the texture
auto readsTexture(D3DTEXTUREOP op, const dakt::array<DWORD, 3>& args) noexcept -> bool {
  const uint32t Mask   = getArgMask(op);
  bool          result = false;

  for (uint32t i = 0U; i < args.size(); i++) {
    result = result || ((Mask & (1U << i)) != 0U && (args[i] & D3DTA_SELECTMASK) == D3DTA_TEXTURE);
  }

  return result;
}

/// @returns What an operation reads
/// @param premodulate Whether the operation of the previous stage was @c D3DTOP_PREMODULATE
auto getStageFlags(D3DTEXTUREOP op, const dakt::array<DWORD, 3>& args, bool premodulate) noexcept
  -> D3D9TextureStageStateFlags {
  using enum D3D9TextureStageStateFlag;

  // Some ops inherently sample the texture or use the current accumulator even if there is no
  // explicit texture argument
  D3D9TextureStageStateFlags result;

  if (op == D3DTOP_BLENDTEXTUREALPHA || op == D3DTOP_BLENDTEXTUREALPHAPM || isBumpMap(op)) {
    result.set(kUsesTexture);
  }

  if (op == D3DTOP_BLENDCURRENTALPHA) {
    result.set(kUsesCurrent);
  }

  // Check stage arguments actually used by the op
  const uint32t Mask = getArgMask(op);

  for (uint32t i = 0U; i < args.size(); i++) {
    if ((Mask & (1U << i)) == 0U) {
      continue;
    }

    // Strip modifiers from arguments
    switch (args[i] & D3DTA_SELECTMASK) {
      case D3DTA_TEXTURE: result.set(kUsesTexture); break;
      case D3DTA_CURRENT: result.set(kUsesCurrent); break;
      case D3DTA_TEMP   : result.set(kUsesTemp); break;
      default           : break;
    }
  }

  if (premodulate && result.test(kUsesCurrent)) {
    result.set(kUsesTexture);
  }

  return result;
}

/// @brief Follows which textures have an effect on the result of the texture stages
class StageTextureTracker {

  public:
    /// @param stage Index of the stage, one after the other from 0
    /// @param ops What the stage does
    void add(uint32t stage, const D3D9TextureStageOps& ops) noexcept {
      using enum D3D9TextureStageStateFlag;

      D3D9TextureStageStateFlags flags =
        getStageFlags(ops.colorOp, ops.colorArgs, m_premodulate_color);
      flags.set(getStageFlags(ops.alphaOp, ops.alphaArgs, m_premodulate_alpha));

      uint32t textures  = dakt::exchange(m_bump, 0U);
      textures         |= flags.test(kUsesTexture) ? 1U << stage : 0U;
      textures         |= flags.test(kUsesCurrent) ? m_current : 0U;
      textures         |= flags.test(kUsesTemp) ? m_temp : 0U;

      uint32t& target   = (ops.resultArg & D3DTA_SELECTMASK) == D3DTA_TEMP ? m_temp : m_current;

      // Bump env forwards the previous value unmodified
      if (isBumpMap(ops.colorOp)) {
        m_bump    = textures;
        textures |= target;
      }

      target              = textures;

      // Ensure subsequent stage gets bound for premodulate
      m_premodulate_color = ops.colorOp == D3DTOP_PREMODULATE;
      m_premodulate_alpha = ops.alphaOp == D3DTOP_PREMODULATE;
    }

    /// @returns Bit mask of the textures that the final color depends on
    [[nodiscard]] auto textures() const noexcept -> uint32t { return m_current; }

  private:
    uint32t m_current           = 0U;
    uint32t m_temp              = 0U;
    uint32t m_bump              = 0U;
    bool    m_premodulate_color = false;
    bool    m_premodulate_alpha = false;
};

} // namespace

// Vertex shader

void D3D9DeviceEx::updateFixedFunctionVs() {
  const D3D9RenderStates&   states   = *m_state.renderStates;
  const D3D9VertexDeclFlags Elements = m_state.vertexDecl->getFlags();
  const DWORD               dwBlend  = states[D3DRS_VERTEXBLEND];

  const bool                bIndexed = Elements.test(D3D9VertexDeclFlag::kHasBlendIndices)
                                       && isEnabled(states[D3DRS_INDEXEDVERTEXBLENDENABLE]);
  // Without weights, blending only does something if there are indices
  const bool bCanBlend =
    dwBlend == D3DVBF_0WEIGHTS ? bIndexed : Elements.test(D3D9VertexDeclFlag::kHasBlendWeight);

  D3D9FfVertexBlendMode blendMode  = D3D9FfVertexBlendMode::kDisabled;
  const bool            bTransform = Elements.test(D3D9VertexDeclFlag::kHasPositionT);

  if (dwBlend != D3DVBF_DISABLE && !bTransform && bCanBlend) {
    blendMode =
      dwBlend == D3DVBF_TWEENING ? D3D9FfVertexBlendMode::kTween : D3D9FfVertexBlendMode::kNormal;
  }

  if (bTransform && (m_dirty.test(kFfViewport) || m_ff_z_test != isZTestEnabled())) {
    updateViewportInfo();
  }

  if (m_dirty.test(kFfVertexData)) {
    updateFixedFunctionConstants(blendMode, bIndexed);
  }

  if (m_dirty.test(kFfVertexBlend) && blendMode == D3D9FfVertexBlendMode::kNormal) {
    m_dirty.clr(kFfVertexBlend);

    const Matrix4&            view = m_state.transforms[getTransformIndex(D3DTS_VIEW)];
    const dakt::span<Matrix4> Data = getConstantBuffer(D3D9ConstantBufferIndex::kVsVertexBlendData)
                                       .allocTyped<Matrix4>(kD3D9MaxVertexBlendTransformsHw);

    for (uint32t i = 0U; i < Data.size(); i++) {
      Data[i] = view * m_state.transforms[getTransformIndex(worldMatrixState(i))];
    }
  }
}

void D3D9DeviceEx::updateViewportInfo() {
  m_dirty.clr(kFfViewport);
  m_dirty.set(kFfVertexData);

  // For us to account for the Vulkan viewport rules when translating Window Coords -> Real Coords:
  // We need to negate the inverse extent we multiply by, this follows through to the offset when
  // that gets timesed by it. The 1.0f additional offset however does not, so we account for that
  // there manually.
  constexpr float     kClipSize = 2.0F;
  const D3DVIEWPORT9& viewport  = m_state.viewport;

  m_ff_z_test                   = isZTestEnabled();

  m_viewport_info.inverseExtent = Vector4(kClipSize / static_cast<float>(viewport.Width),
                                          -kClipSize / static_cast<float>(viewport.Height),
                                          m_ff_z_test ? 1.0F : 0.0F,
                                          1.0F);

  const Vector4 Offset(
    -static_cast<float>(viewport.X), -static_cast<float>(viewport.Y), 0.0F, 0.0F);

  m_viewport_info.inverseOffset =
    (Offset * m_viewport_info.inverseExtent) + Vector4(-1.0F, 1.0F, 0.0F, 0.0F);
}

void D3D9DeviceEx::updateFixedFunctionConstants(D3D9FfVertexBlendMode blendMode, bool indexed) {
  m_dirty.clr(kFfVertexData);

  const D3D9RenderStates&   states     = *m_state.renderStates;
  const D3D9VertexDecl&     decl       = *m_state.vertexDecl.ptr();
  const D3D9VertexDeclFlags Elements   = decl.getFlags();
  const Matrix4&            view       = m_state.transforms[getTransformIndex(D3DTS_VIEW)];
  const Matrix4&            projection = m_state.transforms[getTransformIndex(D3DTS_PROJECTION)];
  const Matrix4 WorldView = view * m_state.transforms[getTransformIndex(worldMatrixState(0U))];

  // Not written to the buffer directly: that is slow to read, and all of it needs a value
  D3D9FixedFunctionVs data;
  data.worldView     = WorldView;
  data.normalMatrix  = tryInverse(WorldView).value_or(Matrix4());
  data.inverseView   = transpose(inverse(view));
  data.projection    = projection;
  data.worldViewProj = projection * WorldView;

  for (uint32t i = 0U; i < data.texcoordMatrices.size(); i++) {
    data.texcoordMatrices[i] = m_state.transforms[getTransformIndex(D3DTS_TEXTURE0) + i];
  }

  data.viewportInfo = m_viewport_info;

  uint8t lightCount = 0U;

  for (const D3D9LightState& light : m_state.lights) {
    // D3D8/9 will allow lights with invalid types to be set and retrieved, and even enabled,
    // however they won't affect overall lighting
    const auto Type = static_cast<uint32t>(light.light.Type);

    if (light.isEnabled
        && Type
        >= D3DLIGHT_POINT
        && Type
        <= D3DLIGHT_DIRECTIONAL
        && lightCount
        < caps::kMaxEnabledLights) {
      data.lights[lightCount++] = D3D9Light(light.light, view);
    }
  }

  data.material           = *m_state.material;
  data.globalAmbient      = states[D3DRS_AMBIENT];
  data.tweenFactor        = dakt::bit_cast<float>(states[D3DRS_TWEENFACTOR]);

  data.vertexHasPositionT = Elements.test(D3D9VertexDeclFlag::kHasPositionT);
  data.vertexHasColor0    = Elements.test(D3D9VertexDeclFlag::kHasColor0);
  data.vertexHasColor1    = Elements.test(D3D9VertexDeclFlag::kHasColor1);
  data.vertexHasPointSize = Elements.test(D3D9VertexDeclFlag::kHasPointSize);
  data.vertexHasFog       = Elements.test(D3D9VertexDeclFlag::kHasFog);

  const bool bLighting    = isEnabled(states[D3DRS_LIGHTING]) && !data.vertexHasPositionT;

  data.useLighting        = bLighting;
  data.normalizeNormals   = isEnabled(states[D3DRS_NORMALIZENORMALS]);
  data.localViewer        = isEnabled(states[D3DRS_LOCALVIEWER]) && bLighting;
  data.rangeFog           = isEnabled(states[D3DRS_RANGEFOGENABLE]);
  data.lightCount         = bLighting ? lightCount : uint8t{0U};

  // A color that the vertices do not have is the one of the material
  uint32t sources         = 0U;

  if (bLighting && isEnabled(states[D3DRS_COLORVERTEX])) {
    sources |= data.vertexHasColor0 ? D3DMCS_COLOR1 : D3DMCS_MATERIAL;
    sources |= data.vertexHasColor1 ? D3DMCS_COLOR2 : D3DMCS_MATERIAL;
  }

  data.diffuseSource  = static_cast<uint8t>(states[D3DRS_DIFFUSEMATERIALSOURCE] & sources);
  data.ambientSource  = static_cast<uint8t>(states[D3DRS_AMBIENTMATERIALSOURCE] & sources);
  data.specularSource = static_cast<uint8t>(states[D3DRS_SPECULARMATERIALSOURCE] & sources);
  data.emissiveSource = static_cast<uint8t>(states[D3DRS_EMISSIVEMATERIALSOURCE] & sources);

  for (uint32t i = 0U; i < caps::kMaxTextureBlendStages; i++) {
    constexpr uint32t            kMask   = 0b111U;
    const D3D9TextureStageState& stage   = m_state.textureStages[i];
    const DWORD                  dwIndex = get(stage, kTexCoordIndex);
    const DWORD dwTransform              = get(stage, kTextureTransformFlags) & ~D3DTTFF_PROJECTED;

    data.texcoordTransformFlags[i]       = static_cast<uint8t>(dwTransform & kMask);
    data.texcoordFlags[i]                = static_cast<uint8t>((dwIndex & kTciMask) >> kTciOffset);
    data.texcoordIndices[i]              = static_cast<uint8t>(dwIndex & kMask);
  }

  data.vertexTexcoordDeclMask = decl.getTexcoordMask();
  data.vertexBlendMode        = dakt::to_underlying(blendMode);

  if (blendMode == D3D9FfVertexBlendMode::kNormal) {
    data.vertexBlendIndexed = indexed;
    data.vertexBlendCount   = static_cast<uint8t>(states[D3DRS_VERTEXBLEND]);
  }

  data.vertexClipping = isEnabled(states[D3DRS_CLIPPLANEENABLE]);

  getConstantBuffer(D3D9ConstantBufferIndex::kVsFixedFunction)
    .allocTyped<D3D9FixedFunctionVs>(1U)
    .front() = data;
}

// Pixel shader

auto D3D9DeviceEx::countTextureStages() const noexcept -> uint32t {
  uint32t count = 0U;

  // All subsequent stages are disabled too following the first disabled stage
  for (const D3D9TextureStageState& stage : *m_state.textureStages) {
    const D3DTEXTUREOP ColorOp = getOp(stage, kColorOp);

    // The stage is invalid and gets disabled, along with all subsequent stages, if and only if any
    // active color argument for the given color op is TEXTURE. Alpha is ignored, and implicit
    // texture sampling is also ignored.
    if (ColorOp
        == D3DTOP_DISABLE
        || (m_bound_textures[count] == nullptr && readsTexture(ColorOp, getColorArgs(stage)))) {
      break;
    }

    count++;
  }

  return count;
}

auto D3D9DeviceEx::canDiscardStageColor(uint32t stage, uint32t stageCount) const noexcept -> bool {
  // Without a color target. We will generally have to preserve alpha for alpha test, ATOC, etc.
  if (hasRenderTargetBound(0U)) [[likely]] {
    return false;
  }

  // Keep bump stages since they feed into texcoords for the next stage
  if (isBumpMap(getOp(m_state.textureStages[stage], kColorOp))) {
    return false;
  }

  // Dot product can be used as an alpha op, but consumes color. Might need to preserve all previous
  // color stages.
  for (uint32t i = stage + 1U; i < stageCount; i++) {
    if (getOp(m_state.textureStages[i], kAlphaOp) == D3DTOP_DOTPRODUCT3) {
      return false;
    }
  }

  return true;
}

auto D3D9DeviceEx::getTextureStageOps(uint32t stage, uint32t stageCount) const noexcept
  -> D3D9TextureStageOps {
  const D3D9TextureStageState& states = m_state.textureStages[stage];

  D3D9TextureStageOps          ops;
  ops.colorOp   = getOp(states, kColorOp);
  ops.alphaOp   = getOp(states, kAlphaOp);
  ops.resultArg = get(states, kResultArg);
  ops.colorArgs = selectArgs(ops.colorOp, getColorArgs(states));
  ops.alphaArgs = selectArgs(ops.alphaOp, getAlphaArgs(states));

  // Initialize first alpha stage with diffuse alpha if left undefined
  if (stage == 0U && ops.resultArg == D3DTA_TEMP && ops.alphaOp == D3DTOP_DISABLE) {
    ops.alphaOp   = D3DTOP_SELECTARG1;
    ops.alphaArgs = {0U, D3DTA_DIFFUSE, 0U};
  }

  // Discard color if we can. Pick the source in such a way that we don't use any VS inputs.
  if (canDiscardStageColor(stage, stageCount)) {
    ops.colorOp   = D3DTOP_SELECTARG1;
    ops.colorArgs = {0U, D3DTA_TFACTOR, 0U};
  }

  // The last stage *always* writes to current
  if (stage + 1U == stageCount) {
    ops.resultArg = D3DTA_CURRENT;
  }

  return ops;
}

void D3D9DeviceEx::updateFixedFunctionPs() {
  // The flags are set based on the specialized shaders
  m_dirty.clr(kFfPixelShader);

  const uint32t       StageCount = countTextureStages();
  StageTextureTracker tracker;
  bool                dirty = false;

  for (uint32t i = 0U; i < StageCount; i++) {
    const D3D9TextureStageOps Ops = getTextureStageOps(i, StageCount);
    tracker.add(i, Ops);
    dirty = m_spec_data.setTextureStage(i, Ops) || dirty;
  }

  for (uint32t i = StageCount; i < caps::kTextureStageCount; i++) {
    dirty = m_spec_data.disableTextureStage(i) || dirty;
  }

  if (dirty) {
    m_dirty.set(kSpecializationEntries);
  }

  // Track which textures are used to avoid unnecessary binding and unnecessary hazard checks
  const uint32t Textures = tracker.textures();
  const uint32t Previous = dakt::exchange(m_texture_slot_tracking.ffpsTextures, Textures);

  if (Previous != Textures) {
    updateActiveHazardsRt(Previous | Textures);
    updateActiveHazardsDs(Previous | Textures);
  }
}

DAKTLIB_END_NAMESPACE_SWVK
