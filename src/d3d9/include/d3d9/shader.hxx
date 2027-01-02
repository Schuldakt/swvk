/// @file shader.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Vertex and pixel shader objects, and the set of shaders of a device
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_SHADER_HXX
#define SWVK_D3D9_SHADER_HXX

#include <core/config>

#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/constant_copy.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/include.hxx>
#include <d3d9/input_layout.hxx>
#include <d3d9/object_lookup.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/shader_converter.hxx>
#include <d3d9/util.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <swtor-vk/shader_key.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Everything but the bytecode that a shader is created from
struct D3D9ShaderCreateInfo {
    /// Options of the backend, and the inputs that flat shading applies to
    SwvkIrShaderCreateInfo irCreateInfo;
    D3D9ShaderOptions      shaderOptions;
};

/// @brief Common shader object
///
/// Stores the shader of the backend and what the frontend has to know about it. Copies share the
/// shader.
class D3D9CommonShader {

  public:
    /// @brief Creates an object without a shader
    D3D9CommonShader() = default;

    /// @brief Creates a shader and registers it with the device
    ///
    /// Takes the shader from the cache on disk if it is there. Otherwise, it is converted when a
    /// worker of the device gets to it, so an error in the bytecode does not show here.
    /// @param device Device of the backend
    /// @param key Key of the shader, see @ref computeShaderKey
    /// @param analysis Analysis of the bytecode, without software vertex processing
    /// @param info Options
    /// @param bytecode The bytecode, without anything after the end token
    D3D9CommonShader(SwvkDevice&                 device,
                     const SwvkShaderHash&       key,
                     const D3D9ShaderAnalysis&   analysis,
                     const D3D9ShaderCreateInfo& info,
                     dakt::span<const uint8t>    bytecode);

    [[nodiscard]] auto getShader() const noexcept -> const Rc<SwvkShader>& { return m_shader; }

    [[nodiscard]] auto getName() const -> dakt::string { return m_shader->debugName(); }

    /// @returns Declared inputs of a vertex shader
    [[nodiscard]] auto getInputSignature() const noexcept -> const D3D9InputSignature& {
      return m_analysis.getInputSignature();
    }

    [[nodiscard]] auto getConstantsInfo() const noexcept -> const D3D9ShaderConstantsInfo& {
      return m_analysis.getConstantsInfo();
    }

    [[nodiscard]] auto getImmediateConstants() const noexcept -> const D3D9ImmediateConstantsInfo& {
      return m_analysis.getImmediateConstants();
    }

    /// @returns Layout of the constant buffers. Shaders with the same pointer can share them.
    [[nodiscard]] auto getConstantLayout() const noexcept -> const D3D9ConstantBufferCopy* {
      return m_analysis.getConstantLayout();
    }

    /// @returns Samplers and render targets that the shader uses
    [[nodiscard]] auto getShaderMask() const noexcept -> D3D9ShaderMasks {
      return {.samplerMask     = m_analysis.getSamplerMask(),
              .rtMask          = m_analysis.getRenderTargetMask(),
              .explicitLodMask = m_analysis.getExplicitLodMask()};
    }

    /// @returns See @ref D3D9ShaderAnalysis::getFxaaThreshold
    [[nodiscard]] auto getFxaaThreshold() const noexcept -> const dakt::optional<uint32t>& {
      return m_analysis.getFxaaThreshold();
    }

    /// @returns Type and version of the shader
    [[nodiscard]] auto getInfo() const noexcept -> dxbc_spv::sm3::ShaderInfo {
      return m_analysis.getShaderInfo();
    }

  private:
    D3D9ShaderAnalysis m_analysis;
    Rc<SwvkShader>     m_shader;
};

/// @brief Common shader interface
///
/// Implements the methods of the shader interfaces, which are the same for both types.
/// @tparam Base @c IDirect3DVertexShader9 or @c IDirect3DPixelShader9
template <typename Base> class D3D9Shader : public D3D9DeviceChild<Base> {

  public:
    /// @param device The device
    /// @param shader The shader
    /// @param bytecode The bytecode, which the application can ask for
    D3D9Shader(D3D9DeviceEx* device, D3D9CommonShader shader, dakt::span<const uint8t> bytecode)
        : D3D9DeviceChild<Base>(device)
        , m_shader(dakt::move(shader))
        , m_bytecode(bytecode.begin(), bytecode.end()) {}

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override {
      if (ppvObject == nullptr) {
        return E_POINTER;
      }

      *ppvObject = nullptr;

      if (riid == __uuidof(IUnknown) || riid == __uuidof(Base)) {
        *ppvObject = ref<Base>(this);
        return S_OK;
      }

      if (logQueryInterfaceError(__uuidof(Base), riid)) {
        Logger::warn("D3D9Shader::QueryInterface: Unknown interface query");
        Logger::warn(str::format(riid));
      }

      return E_NOINTERFACE;
    }

    auto STDMETHODCALLTYPE GetFunction(void* pData, UINT* pSizeOfData) -> HRESULT override {
      if (pSizeOfData == nullptr) {
        return D3DERR_INVALIDCALL;
      }

      const UINT uiSize = static_cast<UINT>(m_bytecode.size());

      if (pData == nullptr) {
        *pSizeOfData = uiSize;
        return D3D_OK;
      }

      const usize Count = dakt::min(*pSizeOfData, uiSize);
      dakt::ranges::copy(dakt::span(m_bytecode).first(Count),
                         dakt::span(static_cast<uint8t*>(pData), Count).begin());
      return D3D_OK;
    }

    [[nodiscard]] auto getCommonShader() const noexcept -> const D3D9CommonShader& {
      return m_shader;
    }

  private:
    D3D9CommonShader     m_shader;
    dakt::vector<uint8t> m_bytecode;
};

// Classes of their own and not aliases, so that they can be forward-declared

class D3D9VertexShader final : public D3D9Shader<IDirect3DVertexShader9> {

  public:
    /// ID for @ref findObject
    static constexpr GUID kObjectId = {
     .Data1 = 0x5B0E'71D4U,
     .Data2 = 0x3C62U,
     .Data3 = 0x4F18U,
     .Data4 = {0xA9U, 0x07U, 0x2EU, 0xD1U, 0x64U, 0x8BU, 0xF3U, 0x04U},
    };

    using D3D9Shader::D3D9Shader;

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override {
      if (isObjectQuery(riid, kObjectId) && ppvObject != nullptr) [[likely]] {
        *ppvObject = this;
        return S_OK;
      }

      return D3D9Shader::QueryInterface(riid, ppvObject);
    }

    /// @returns Number of the object, for @ref D3D9InputLayoutCache
    [[nodiscard]] auto getObjectId() const noexcept -> uint32t { return m_object_id; }

  private:
    uint32t m_object_id = D3D9InputLayoutCache::makeObjectId();
};

class D3D9PixelShader final : public D3D9Shader<IDirect3DPixelShader9> {

  public:
    /// ID for @ref findObject
    static constexpr GUID kObjectId = {
     .Data1 = 0x5B0E'71D4U,
     .Data2 = 0x3C62U,
     .Data3 = 0x4F18U,
     .Data4 = {0xA9U, 0x07U, 0x2EU, 0xD1U, 0x64U, 0x8BU, 0xF3U, 0x05U},
    };

    using D3D9Shader::D3D9Shader;

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override {
      if (isObjectQuery(riid, kObjectId) && ppvObject != nullptr) [[likely]] {
        *ppvObject = this;
        return S_OK;
      }

      return D3D9Shader::QueryInterface(riid, ppvObject);
    }
};

/// @brief Shader module set
///
/// Some applications may compile the same shader multiple times, so we should cache the resulting
/// shader modules and reuse them rather than creating new ones. This class is thread-safe. It
/// belongs to one device, which has the same options for all shaders.
class D3D9ShaderModuleSet {

  public:
    /// @brief Looks up a shader, and creates it if it does not exist yet
    ///
    /// Only the key counts for the look-up. See @ref D3D9CommonShader for the parameters.
    [[nodiscard]] auto getShaderModule(SwvkDevice&                 device,
                                       const SwvkShaderHash&       key,
                                       const D3D9ShaderAnalysis&   analysis,
                                       const D3D9ShaderCreateInfo& info,
                                       dakt::span<const uint8t>    bytecode) -> D3D9CommonShader;

  private:
    Mutex                                                                   m_mutex;
    dakt::unordered_map<SwvkShaderHash, D3D9CommonShader, SwvkHash, SwvkEq> m_modules;
};

/// @returns The common shader of a shader object, or null if there is no object
template <typename T>
[[nodiscard]] auto getCommonShader(const T& shader) noexcept -> const D3D9CommonShader* {
  return shader != nullptr ? &shader->getCommonShader() : nullptr;
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_SHADER_HXX
