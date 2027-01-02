/// @file shader_analysis.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds out which constants, samplers, inputs and render targets a shader uses
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_SHADER_ANALYSIS_HXX
#define SWVK_D3D9_SHADER_ANALYSIS_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <optional>
#include <span>
#include <utility>

#include <d3d9/constant_copy.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <swtor-vk/hash.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Number of constants that a shader defines itself: the highest index of each type plus one
struct D3D9ImmediateConstantsInfo {
    uint32t floatCount = 0U;
    uint32t intCount   = 0U;
    uint32t boolCount  = 0U;
};

/// @brief Constants that a shader reads
struct D3D9ShaderConstantsInfo {
    /// Highest index of each type plus one. With dynamic indexing, all float constants count.
    uint32t floatCount             = 0U;
    uint32t intCount               = 0U;
    uint32t boolCount              = 0U;
    /// Boolean constants that are read. Not set for software vertex processing, which allows more
    /// constants than there are bits.
    uint32t boolMask               = 0U;
    /// Highest float constant that can be read, plus one. Less than @ref floatCount if indices are
    /// computed in the shader, but its table of constants tells where the arrays end.
    uint32t floatLimit             = 0U;
    /// Whether the index of a float constant is computed in the shader
    bool floatsAccessedDynamically = false;
};

/// One bit per render target
using D3D9RenderTargetMask = uint8t;
/// One bit per sampler, numbered as in our internal way of storing samplers
using D3D9SamplerMask      = uint32t;

/// @brief Packed semantic
///
/// Extremely compact representation of a semantic that can be used for look-up purposes.
class D3D9PackedSemantic {

  public:
    /// @brief Creates a semantic that no shader can have
    constexpr D3D9PackedSemantic() noexcept = default;

    /// @param semantic The semantic. Only the lower four bits of its usage and index are stored.
    constexpr explicit D3D9PackedSemantic(const dxbc_spv::sm3::Semantic& semantic) noexcept
        : m_value(static_cast<uint8t>((dakt::to_underlying(semantic.usage) & kFieldMask)
                                      | ((semantic.index & kFieldMask) << kIndexShift))) {}

    [[nodiscard]] constexpr auto unpack() const noexcept -> dxbc_spv::sm3::Semantic {
      return {
       .usage = static_cast<dxbc_spv::sm3::SemanticUsage>(m_value & kFieldMask),
       .index = static_cast<uint32t>(m_value) >> kIndexShift,
      };
    }

    [[nodiscard]] constexpr auto operator==(const D3D9PackedSemantic& other) const noexcept
      -> bool = default;

  private:
    static constexpr uint32t kIndexShift = 4U;
    static constexpr uint32t kFieldMask  = 0xFU;
    static constexpr uint8t  kInvalid    = 0xFFU;

    uint8t                   m_value     = kInvalid;
};

/// @brief Input signature
///
/// Fixed-size structure that stores the semantic that corresponds to any given vertex shader input.
/// Inputs are numbered in the order of their declarations.
class D3D9InputSignature {

  public:
    /// @returns Number of inputs
    [[nodiscard]] constexpr auto size() const noexcept -> uint32t { return m_size; }

    /// @param index Index of the input, less than @ref size
    /// @returns Semantic of the input
    [[nodiscard]] constexpr auto get(uint32t index) const noexcept -> dxbc_spv::sm3::Semantic {
      return m_entries[index].unpack();
    }

    /// @brief Adds an input with a given semantic
    ///
    /// Does nothing if there is no room. That takes about twice as many declarations as a vertex
    /// shader has input registers.
    constexpr void add(const dxbc_spv::sm3::Semantic& semantic) noexcept {
      assert(semantic.index < kMaxSemanticIndex);

      if (m_size < m_entries.size()) {
        m_entries[m_size++] = D3D9PackedSemantic(semantic);
      }
    }

    /// @brief Finds the input for a given semantic
    /// @returns Index of the first input with that semantic, or nothing if there is none
    [[nodiscard]] constexpr auto find(const dxbc_spv::sm3::Semantic& semantic) const noexcept
      -> dakt::optional<uint32t> {
      const auto Inputs = dakt::span(m_entries).first(m_size);
      const auto Iter   = dakt::ranges::find(Inputs, D3D9PackedSemantic(semantic));

      if (Iter == Inputs.end()) {
        return dakt::nullopt;
      }

      return static_cast<uint32t>(dakt::ranges::distance(Inputs.begin(), Iter));
    }

    [[nodiscard]] constexpr auto operator==(const D3D9InputSignature& other) const noexcept
      -> bool = default;

    [[nodiscard]] constexpr auto hash() const noexcept -> usize {
      using Words = dakt::array<uint64t, sizeof(D3D9InputSignature) / sizeof(uint64t)>;

      SwvkHashState state;

      for (const uint64t Word : dakt::bit_cast<Words>(*this)) {
        state.add(Word);
      }

      return state.value();
    }

  private:
    static constexpr uint32t kMaxSemanticIndex             = 16U;
    /// Together with the size, the entries fill half a cache line. The command stream copies the
    /// signature for every change of the vertex layout.
    static constexpr usize                      kMaxInputs = 31U;

    dakt::array<D3D9PackedSemantic, kMaxInputs> m_entries  = {};
    uint8t                                      m_size     = 0U;
};

static_assert(sizeof(D3D9InputSignature) == 4U * sizeof(uint64t));

/// @brief Properties of a shader that the frontend needs before the shader is compiled
class D3D9ShaderAnalysis {

  public:
    /// @brief Creates the analysis of no shader
    D3D9ShaderAnalysis() = default;

    /// @brief Analyzes a shader. The result converts to @c false if the shader is not valid.
    /// @param code The bytecode. It may be followed by other data.
    /// @param swvp Whether the device can use software vertex processing, which has more constants.
    ///             Ignored for pixel shaders.
    D3D9ShaderAnalysis(const dxbc_spv::util::ByteReader& code, bool swvp);

    /// @returns Type and version of the shader
    [[nodiscard]] auto getShaderInfo() const noexcept -> dxbc_spv::sm3::ShaderInfo {
      return m_shader_info;
    }

    /// @returns Size of the bytecode in bytes, 0 if the shader is not valid
    [[nodiscard]] auto getLength() const noexcept -> usize { return m_length; }

    [[nodiscard]] auto getConstantsInfo() const noexcept -> const D3D9ShaderConstantsInfo& {
      return m_constants;
    }

    [[nodiscard]] auto getImmediateConstants() const noexcept -> const D3D9ImmediateConstantsInfo& {
      return m_immediate_constants;
    }

    /// @returns Render targets that a pixel shader writes
    [[nodiscard]] auto getRenderTargetMask() const noexcept -> D3D9RenderTargetMask {
      return m_used_render_targets;
    }

    /// @returns Layout of the constant buffers, null if the shader is not valid. Shaders with
    ///          compatible layouts have the same one, and it is never destroyed.
    [[nodiscard]] auto getConstantLayout() const noexcept -> const D3D9ConstantBufferCopy* {
      return m_constant_layout;
    }

    /// @returns Samplers that the shader uses or declares
    [[nodiscard]] auto getSamplerMask() const noexcept -> D3D9SamplerMask {
      return m_used_samplers;
    }

    /// @returns Samplers that the shader reads with a level of detail of its own (@c texldl) at
    ///          least once, numbered as in @ref getSamplerMask
    [[nodiscard]] auto getExplicitLodMask() const noexcept -> D3D9SamplerMask {
      return m_explicit_lod_samplers;
    }

    /// @returns Register of the constant below which FXAA leaves the contrast of a pixel alone, or
    ///          nothing if the shader has no FXAA
    ///
    /// The game's shaders have the names of the FXAA library in their constant tables.
    [[nodiscard]] auto getFxaaThreshold() const noexcept -> const dakt::optional<uint32t>& {
      return m_fxaa_threshold;
    }

    /// @returns Declared inputs of a vertex shader
    [[nodiscard]] auto getInputSignature() const noexcept -> const D3D9InputSignature& {
      return m_input_signature;
    }

    /// @returns Locations of the pixel shader inputs that flat shading applies to
    [[nodiscard]] auto getFlatShadingMask() const noexcept -> uint32t {
      return m_flat_shading_mask;
    }

    /// @returns Whether the shader is valid
    [[nodiscard]] explicit operator bool() const noexcept { return m_length != 0U; }

  private:
    /// @brief Indices of the used constants and values of the ones that the shader defines
    struct ConstantUsage;

    dxbc_spv::sm3::ShaderInfo     m_shader_info;
    usize                         m_length = 0U;

    D3D9ShaderConstantsInfo       m_constants;
    D3D9ImmediateConstantsInfo    m_immediate_constants;
    const D3D9ConstantBufferCopy* m_constant_layout       = nullptr;

    D3D9SamplerMask               m_used_samplers         = 0U;
    D3D9SamplerMask               m_explicit_lod_samplers = 0U;
    uint32t                       m_flat_shading_mask     = 0U;
    D3D9RenderTargetMask          m_used_render_targets   = 0U;
    dakt::optional<uint32t>       m_fxaa_threshold;

    D3D9InputSignature            m_input_signature;

    [[nodiscard]] auto            isPixelShader() const noexcept -> bool {
      return m_shader_info.getType() == dxbc_spv::sm3::ShaderType::kPixel;
    }

    void handleInstruction(const dxbc_spv::sm3::Instruction& op, ConstantUsage& usage);

    /// @param operand The operand
    /// @param count Number of consecutive registers that the instruction reads
    /// @param usage Used constants
    void handleSource(const dxbc_spv::sm3::Operand& operand, uint32t count, ConstantUsage& usage);

    void
    handleFloatConstant(const dxbc_spv::sm3::Operand& operand, uint32t count, ConstantUsage& usage);

    void handleDefinition(const dxbc_spv::sm3::Instruction& op, ConstantUsage& usage);

    void handleDeclaration(const dxbc_spv::sm3::Instruction& op);

    /// @brief Applies flat shading to an input
    void addFlatShading(const dxbc_spv::sm3::Semantic& semantic) noexcept;

    /// @brief Creates the layout of the constant buffers from the constants of the whole shader
    void createConstantLayout(ConstantUsage& usage);
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_SHADER_ANALYSIS_HXX
