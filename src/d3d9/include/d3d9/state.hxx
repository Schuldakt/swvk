/// @file state.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Everything that an application can set on a device
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_STATE_HXX
#define SWVK_D3D9_STATE_HXX

#include <core/config>

#include <array>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/constant_copy.hxx>
#include <d3d9/constant_set.hxx>
#include <d3d9/fixed_function_state.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader.hxx>
#include <d3d9/texture_object.hxx>
#include <d3d9/util.hxx>
#include <d3d9/vertex_declaration.hxx>
#include <util/matrix.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class D3D9Surface;

/// @brief Size of an array that is indexed with @c D3DRENDERSTATETYPE
inline constexpr usize kD3D9RenderStateCount  = 256U;

/// @brief Size of an array that is indexed with @c D3DSAMPLERSTATETYPE
inline constexpr usize kD3D9SamplerStateCount = usize{D3DSAMP_DMAPOFFSET} + 1U;

/// @brief Number of samplers according to our internal way of storing samplers
inline constexpr usize kD3D9SamplerCount      = caps::kMaxTextures;

/// @brief Number of colors in a texture palette
inline constexpr usize kD3D9PaletteEntryCount = 256U;

using D3D9RenderStates                        = dakt::array<DWORD, kD3D9RenderStateCount>;
using D3D9SamplerState                        = dakt::array<DWORD, kD3D9SamplerStateCount>;
/// Indexed with @ref D3D9TextureStageStateType
using D3D9TextureStageState                   = dakt::array<DWORD, kD3D9TextureStageStateCount>;
using D3D9Palette                             = dakt::array<PALETTEENTRY, kD3D9PaletteEntryCount>;

/// @brief A vertex buffer that is bound to a stream
struct D3D9VertexBufferBinding {
    Com<D3D9VertexBuffer, false> vertexBuffer;

    UINT                         offset = 0U;
    UINT                         length = 0U;
    UINT                         stride = 0U;
};

/// @brief Private reference to a texture of any type
///
/// Keeps the object besides the interface, so that nobody has to look it up again. @ref Com cannot
/// hold a @ref D3D9TextureObject.
class D3D9TextureBinding {

  public:
    D3D9TextureBinding() noexcept = default;

    ~D3D9TextureBinding();

    D3D9TextureBinding(const D3D9TextureBinding&)                    = delete;
    D3D9TextureBinding(D3D9TextureBinding&&)                         = delete;
    auto operator=(const D3D9TextureBinding&) -> D3D9TextureBinding& = delete;
    auto operator=(D3D9TextureBinding&&) -> D3D9TextureBinding&      = delete;

    /// @brief Replaces the texture. May destroy the old one.
    /// @param texture The new texture, or @c nullptr
    void               set(IDirect3DBaseTexture9* texture);

    /// @brief The same for a texture that has been looked up already
    /// @param object The object of @p texture, or @c nullptr
    void               set(IDirect3DBaseTexture9* texture, D3D9TextureObject* object);

    [[nodiscard]] auto get() const noexcept -> IDirect3DBaseTexture9* { return m_texture; }

    /// @returns The common part of the texture, or @c nullptr if there is no texture
    [[nodiscard]] auto getCommonTexture() const noexcept -> D3D9CommonTexture* {
      return m_object != nullptr ? m_object->getCommonTexture() : nullptr;
    }

  private:
    IDirect3DBaseTexture9* m_texture = nullptr;
    D3D9TextureObject*     m_object  = nullptr;
};

/// @brief Part of the state that is only allocated when something uses it
///
/// A state block usually has a small part of the whole state.
/// @tparam T Type of the part
template <typename T> class D3D9DynamicItem {

  public:
    [[nodiscard]] auto operator*() -> T& { return ensure(); }

    [[nodiscard]] auto operator*() const -> const T& { return ensure(); }

    [[nodiscard]] auto operator->() -> T* { return &ensure(); }

    [[nodiscard]] auto operator->() const -> const T* { return &ensure(); }

    [[nodiscard]] auto operator[](usize index) -> auto& { return ensure()[index]; }

    [[nodiscard]] auto operator[](usize index) const -> const auto& { return ensure()[index]; }

    /// @returns Whether the part is allocated
    [[nodiscard]] explicit operator bool() const noexcept { return m_data != nullptr; }

  private:
    mutable dakt::unique_ptr<T> m_data;

    auto                        ensure() const -> T& {
      if (m_data == nullptr) {
        m_data = dakt::make_unique<T>();
      }

      return *m_data;
    }
};

/// @brief Part of the state that is always there
/// @tparam T Type of the part
template <typename T> class D3D9StaticItem {

  public:
    [[nodiscard]] auto operator*() noexcept -> T& { return m_data; }

    [[nodiscard]] auto operator*() const noexcept -> const T& { return m_data; }

    [[nodiscard]] auto operator->() noexcept -> T* { return &m_data; }

    [[nodiscard]] auto operator->() const noexcept -> const T* { return &m_data; }

    [[nodiscard]] auto operator[](usize index) noexcept -> auto& { return m_data[index]; }

    [[nodiscard]] auto operator[](usize index) const noexcept -> const auto& {
      return m_data[index];
    }

    [[nodiscard]] explicit operator bool() const noexcept { return true; }

  private:
    T m_data = {};
};

/// @brief The sampler states that the sampler of the backend depends on
struct D3D9SamplerInfo {
    /// @param state All states of the sampler
    explicit D3D9SamplerInfo(const D3D9SamplerState& state) noexcept;

    D3DTEXTUREADDRESS    addressU;
    D3DTEXTUREADDRESS    addressV;
    D3DTEXTUREADDRESS    addressW;
    D3DCOLOR             borderColor;
    D3DTEXTUREFILTERTYPE magFilter;
    D3DTEXTUREFILTERTYPE minFilter;
    D3DTEXTUREFILTERTYPE mipFilter;
    float                mipLodBias;
    DWORD                maxMipLevel;
    DWORD                maxAnisotropy;
};

/// @brief The state of a device, or what a state block has captured of it
/// @tparam Item How the larger parts are stored: @ref D3D9StaticItem or @ref D3D9DynamicItem
template <template <typename> typename Item> struct D3D9State {
    Com<D3D9VertexDecl, false>                                    vertexDecl;
    Com<D3D9IndexBuffer, false>                                   indices;

    Item<D3D9RenderStates>                                        renderStates;

    Item<dakt::array<D3D9SamplerState, kD3D9SamplerCount>>        samplerStates;

    Item<dakt::array<D3D9VertexBufferBinding, caps::kMaxStreams>> vertexBuffers;

    Item<dakt::array<D3D9TextureBinding, kD3D9SamplerCount>>      textures;

    Com<D3D9VertexShader, false>                                  vertexShader;
    Com<D3D9PixelShader, false>                                   pixelShader;

    D3DVIEWPORT9                                                  viewport    = {};
    RECT                                                          scissorRect = {};

    D3DCLIPSTATUS9                                                clipStatus  = {
     .ClipUnion        = 0U,
     .ClipIntersection = ~0U,
    };

    Item<dakt::array<D3D9ClipPlane, caps::kMaxClipPlanes>>             clipPlanes;

    Item<dakt::array<D3D9TextureStageState, caps::kTextureStageCount>> textureStages;

    dakt::unordered_map<UINT, D3D9Palette>                             texturePalettes;
    UINT                                                               texturePaletteNumber = 0U;

    Item<D3D9ShaderConstantsVsSoftware>                                vsConsts;
    Item<D3D9ShaderConstantsPs>                                        psConsts;

    dakt::array<UINT, caps::kMaxStreams>             streamFreq = kDefaultStreamFreq;

    Item<dakt::array<Matrix4, caps::kMaxTransforms>> transforms;

    Item<D3DMATERIAL9>                               material;

    dakt::vector<D3D9LightState>                     lights;

    float                                            nPatchSegments = 0.0F;

    /// Every stream advances once per vertex
    static constexpr dakt::array<UINT, caps::kMaxStreams> kDefaultStreamFreq =
      []() -> dakt::array<UINT, caps::kMaxStreams> {
      dakt::array<UINT, caps::kMaxStreams> result = {};
      result.fill(1U);
      return result;
    }();
};

using D3D9CapturableState = D3D9State<D3D9DynamicItem>;
using D3D9DeviceState     = D3D9State<D3D9StaticItem>;

/// @brief The state of a device with the surfaces that it renders to, which no state block has
struct Direct3DState9 : public D3D9DeviceState {
    dakt::array<Com<D3D9Surface, false>, caps::kMaxSimultaneousRenderTargets> renderTargets;
    Com<D3D9Surface, false>                                                   depthStencil;
};

/// @brief What the backend was told about the primitives
struct D3D9InputAssemblyState {
    /// 0 before the first draw, which is no value of the enumeration
    uint32t primitiveType    = 0U;
    uint32t streamsInstanced = 0U;
    uint32t streamsUsed      = 0U;
};

/// @brief Stores shader constants
/// @tparam ShaderType Shader that reads the constants
/// @tparam ConstantType Type of the constants
/// @param state The state to change
/// @param startRegister Index of the first constant
/// @param constantData The new values: four numbers for each constant, or one boolean
/// @param count Number of constants. All of them must exist.
/// @returns Whether any constant has changed. Always @c true for booleans.
template <D3D9ShaderType ShaderType, D3D9ConstantType ConstantType, typename T, typename State>
auto updateStateConstants(State& state, UINT startRegister, const T* constantData, UINT count)
  -> bool {
  auto& constants = [&state]() -> auto& {
    if constexpr (ShaderType == D3D9ShaderType::kVertexShader) {
      return *state.vsConsts;
    } else {
      return *state.psConsts;
    }
  }();

  if constexpr (ConstantType == D3D9ConstantType::kBool) {
    updateBoolConstants(constants.bConsts, startRegister, dakt::span(constantData, count));
    return true;
  } else {
    using Vector     = Vector4Base<T>;
    const auto* pSrc = static_cast<const Vector*>(static_cast<const void*>(constantData));

    if constexpr (ConstantType == D3D9ConstantType::kFloat) {
      return updateConstants<T>(dakt::span(constants.fConsts).subspan(startRegister, count),
                                dakt::span(pSrc, count));
    } else {
      return updateConstants<T>(dakt::span(constants.iConsts).subspan(startRegister, count),
                                dakt::span(pSrc, count));
    }
  }
}

/// @brief Sets every render state to its value after a reset of the device
/// @param renderStates The render states. Those that do not exist are left alone.
/// @param autoDepthStencil Whether the device creates a depth buffer, which turns on the depth test
/// @param maxPointSize Largest point size that the device supports
void setDefaultRenderStates(D3D9RenderStates& renderStates,
                            bool              autoDepthStencil,
                            float             maxPointSize) noexcept;

/// @brief Sets the states of all texture stages to their values after a reset of the device
void setDefaultTextureStages(
  dakt::span<D3D9TextureStageState, caps::kTextureStageCount> textureStages) noexcept;

/// @brief Sets the states of all samplers to their values after a reset of the device
void setDefaultSamplerStates(
  dakt::span<D3D9SamplerState, kD3D9SamplerCount> samplerStates) noexcept;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_STATE_HXX
