/// @file stateblock.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief State blocks, which record, capture and apply parts of the state
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_STATEBLOCK_HXX
#define SWVK_D3D9_STATEBLOCK_HXX

#include <core/config>
#include <core/flags>

#include <array>

#include <com/include.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/constant_copy.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader.hxx>
#include <d3d9/state.hxx>
#include <d3d9/util.hxx>
#include <d3d9/vertex_declaration.hxx>
#include <util/bit.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief The parts of the state that a state block can have
enum class D3D9CapturedStateFlag : uint32t {
  kVertexDecl    = 1U << 0U,
  kIndices       = 1U << 1U,
  kRenderStates  = 1U << 2U,
  kSamplerStates = 1U << 3U,
  kVertexBuffers = 1U << 4U,
  kTextures      = 1U << 5U,
  kVertexShader  = 1U << 6U,
  kPixelShader   = 1U << 7U,
  kViewport      = 1U << 8U,
  kScissorRect   = 1U << 9U,
  kClipPlanes    = 1U << 10U,
  kVsConstants   = 1U << 11U,
  kPsConstants   = 1U << 12U,
  kStreamFreq    = 1U << 13U,
  kTransforms    = 1U << 14U,
  kTextureStages = 1U << 15U,
  kMaterial      = 1U << 16U,
  kLights        = 1U << 17U,
};

using D3D9CapturedStateFlags = dakt::Flags<D3D9CapturedStateFlag>;

/// @brief The shader constants of one stage that a state block has
/// @tparam FloatCount Number of float constants that can be set
/// @tparam OtherCount Number of integer and of boolean constants that can be set
template <usize FloatCount, usize OtherCount> struct D3D9ConstantCaptures {
    bit::Bitset<FloatCount> fConsts;
    bit::Bitset<OtherCount> iConsts;
    bit::Bitset<OtherCount> bConsts;
};

/// @brief What exactly a state block has
struct D3D9StateCaptures {
    D3D9CapturedStateFlags                                              flags;

    bit::Bitset<kD3D9RenderStateCount>                                  renderStates;

    bit::Bitset<kD3D9SamplerCount>                                      samplers;
    dakt::array<bit::Bitset<kD3D9SamplerStateCount>, kD3D9SamplerCount> samplerStates;

    bit::Bitset<caps::kMaxStreams>                                      vertexBuffers;
    bit::Bitset<kD3D9SamplerCount>                                      textures;
    bit::Bitset<caps::kMaxClipPlanes>                                   clipPlanes;
    bit::Bitset<caps::kMaxStreams>                                      streamFreq;
    bit::Bitset<caps::kMaxTransforms>                                   transforms;
    bit::Bitset<caps::kTextureStageCount>                               textureStages;
    dakt::array<bit::Bitset<kD3D9TextureStageStateCount>, caps::kTextureStageCount>
                                                                               textureStageStates;

    D3D9ConstantCaptures<caps::kMaxFloatConstantsVs, caps::kMaxOtherConstants> vsConsts;
    D3D9ConstantCaptures<caps::kMaxSm3FloatConstantsPs, caps::kMaxOtherConstants> psConsts;

    /// Number of lights that need no memory allocation
    static constexpr usize kEmbeddedLights = 8U;

    /// Lights that are turned on or off
    SmallVector<uint32t, kEmbeddedLights> lightsEnabled;

    void                                  addLightEnable(uint32t index);
};

/// @brief What a state block starts with
enum class D3D9StateBlockType : uint8t {
  kNone, ///< Nothing, it gets what the application sets while it is recorded
  kAll,
  kPixelState,
  kVertexState,
  kUnknown,
};

[[nodiscard]] constexpr auto convertStateBlockType(D3DSTATEBLOCKTYPE type) noexcept
  -> D3D9StateBlockType {
  switch (type) {
    case D3DSBT_ALL        : return D3D9StateBlockType::kAll;
    case D3DSBT_PIXELSTATE : return D3D9StateBlockType::kPixelState;
    case D3DSBT_VERTEXSTATE: return D3D9StateBlockType::kVertexState;
    default                : return D3D9StateBlockType::kUnknown;
  }
}

/// @brief State block
///
/// The setters add a state to the block, with its value. The device has checked the parameters.
class D3D9StateBlock final : public D3D9DeviceChild<IDirect3DStateBlock9> {

  public:
    /// @brief Creates a state block and captures the states of the type
    /// @param device The device
    /// @param type What the block starts with
    D3D9StateBlock(D3D9DeviceEx* device, D3D9StateBlockType type);

    ~D3D9StateBlock() override;

    D3D9StateBlock(const D3D9StateBlock&)                                      = delete;
    D3D9StateBlock(D3D9StateBlock&&)                                           = delete;
    auto                   operator=(const D3D9StateBlock&) -> D3D9StateBlock& = delete;
    auto                   operator=(D3D9StateBlock&&) -> D3D9StateBlock&      = delete;

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override;

    /// @brief Replaces the values of all states that the block has with those of the device
    auto STDMETHODCALLTYPE Capture() -> HRESULT override;

    /// @brief Sets all states that the block has
    auto STDMETHODCALLTYPE Apply() -> HRESULT override;

    void                   setVertexDeclaration(D3D9VertexDecl* decl);

    void                   setIndices(D3D9IndexBuffer* indexData);

    void                   setRenderState(D3DRENDERSTATETYPE state, DWORD value);

    /// @param sampler Sampler index (according to our internal way of storing samplers)
    /// @param type Sampler state
    /// @param value Its value
    void setStateSamplerState(uint32t sampler, D3DSAMPLERSTATETYPE type, DWORD value);

    void setStreamSource(UINT              streamNumber,
                         D3D9VertexBuffer* streamData,
                         UINT              offsetInBytes,
                         UINT              stride);

    void setStreamSourceWithoutOffset(UINT streamNumber, D3D9VertexBuffer* streamData, UINT stride);

    void setStreamSourceFreq(UINT streamNumber, UINT setting);

    /// @param sampler Sampler index (according to our internal way of storing samplers)
    /// @param texture The texture, or @c nullptr
    void setStateTexture(uint32t sampler, IDirect3DBaseTexture9* texture);

    void setVertexShader(D3D9VertexShader* shader);

    void setPixelShader(D3D9PixelShader* shader);

    void setMaterial(const D3DMATERIAL9& material);

    void setLight(DWORD index, const D3DLIGHT9& light);

    void lightEnable(DWORD index, bool enable);

    /// @param index Index of the transform, see @ref getTransformIndex
    /// @param matrix The matrix, or @c nullptr for the identity
    void setStateTransform(uint32t index, const D3DMATRIX* matrix);

    void setStateTextureStageState(uint32t stage, D3D9TextureStageStateType type, DWORD value);

    void setViewport(const D3DVIEWPORT9& viewport);

    void setScissorRect(const RECT& rect);

    void setClipPlane(DWORD index, const D3D9ClipPlane& plane);

    /// @copydoc updateStateConstants
    template <D3D9ShaderType ShaderType, D3D9ConstantType ConstantType, typename T>
    void setShaderConstants(UINT startRegister, const T* constantData, UINT count) {
      auto& captures = [this]() -> auto& {
        if constexpr (ShaderType == D3D9ShaderType::kVertexShader) {
          m_captures.flags.set(D3D9CapturedStateFlag::kVsConstants);
          return m_captures.vsConsts;
        } else {
          m_captures.flags.set(D3D9CapturedStateFlag::kPsConstants);
          return m_captures.psConsts;
        }
      }();

      for (uint32t i = 0U; i < count; i++) {
        if constexpr (ConstantType == D3D9ConstantType::kFloat) {
          captures.fConsts.set(startRegister + i, true);
        } else if constexpr (ConstantType == D3D9ConstantType::kInt) {
          captures.iConsts.set(startRegister + i, true);
        } else {
          captures.bConsts.set(startRegister + i, true);
        }
      }

      updateStateConstants<ShaderType, ConstantType>(m_state, startRegister, constantData, count);
    }

    /// @brief Stores boolean constants of the vertex shader that the block already has
    /// @param index Index of the dword
    /// @param mask Constants to store
    /// @param bits Their values
    void setVertexBoolBitfield(uint32t index, uint32t mask, uint32t bits);

    /// @copydoc setVertexBoolBitfield
    void setPixelBoolBitfield(uint32t index, uint32t mask, uint32t bits);

  private:
    D3D9CapturableState    m_state;
    D3D9StateCaptures      m_captures;

    const D3D9DeviceState* m_device_state;

    void                   capturePixelStates();

    void                   captureVertexStates();

    /// @brief Adds what neither belongs to the pixel nor to the vertex states
    void captureOtherStates();

    /// @brief Copies the captured states from one state to another
    ///
    /// Everything but the vertex declaration.
    /// @param target Has the setters of this class
    /// @param source Has the values
    /// @param withStreamOffset Whether to set the offsets of the vertex buffers as well
    template <typename Target, typename Source>
    void copyStates(Target& target, const Source& source, bool withStreamOffset) const;

    template <typename Target, typename Source>
    void copyArrays(Target& target, const Source& source, bool withStreamOffset) const;

    template <typename Target, typename Source>
    void copyConstants(Target& target, const Source& source) const;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_STATEBLOCK_HXX
