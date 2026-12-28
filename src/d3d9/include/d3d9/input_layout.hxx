/// @file input_layout.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Vertex layouts for the backend, made from a vertex declaration and the inputs of a shader
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_D3D9_INPUT_LAYOUT_HXX
#define SWVK_D3D9_INPUT_LAYOUT_HXX

#include <core/config>

#include <array>
#include <span>
#include <unordered_map>

#include <d3d9/caps.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader_analysis.hxx>
#include <swtor-vk/constant_state.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Vertex attributes and buffer bindings of a vertex shader
struct D3D9InputLayout {
    /// Binding of the attributes that the vertex declaration does not have
    static constexpr uint32t kNullStream                          = caps::kMaxStreams;

    /// Fixed-function can have a lot of attributes...
    static constexpr uint32t                       kMaxAttributes = caps::kInputRegisterCount * 2U;

    dakt::array<SwvkVertexInput, kMaxAttributes>   attributes     = {};
    dakt::array<SwvkVertexInput, kNullStream + 1U> bindings       = {};
    uint32t                                        attributeCount = 0U;
    uint32t                                        bindingCount   = 0U;
    /// Bit mask of the streams, and of @ref kNullStream
    uint32t streamMask                                            = 0U;
};

/// @param elements Elements of the vertex declaration
/// @param signature Inputs of the shader
/// @param frequencies The stream frequencies
/// @returns The layout
[[nodiscard]] auto makeInputLayout(dakt::span<const D3DVERTEXELEMENT9>       elements,
                                   const D3D9InputSignature&                 signature,
                                   dakt::span<const UINT, caps::kMaxStreams> frequencies)
  -> D3D9InputLayout;

/// @brief Layouts of everything that has been drawn
///
/// The game changes the declaration or the vertex shader for every second or third draw, but only
/// has a few different pairs of them. A layout is made once, and draws refer to it from then on.
/// Objects with the same contents have the same layout, whenever they are created. Not thread-safe.
class D3D9InputLayoutCache {

  public:
    /// @returns A number that no other object has, not even after it is gone. Never 0.
    [[nodiscard]] static auto makeObjectId() noexcept -> uint32t;

    /// @brief Looks for the layout of two objects
    ///
    /// Takes a fraction of the time of @ref get, which has to be asked if there is nothing.
    /// @param declaration Number of the vertex declaration
    /// @param shader Number of the shader, 0 for the fixed-function pipeline
    /// @param instanced As for @ref get, but only for streams that advance with every instance
    /// @returns The layout, or @c nullptr
    [[nodiscard]] auto findRecent(uint32t declaration,
                                  uint32t shader,
                                  uint32t instanced) const noexcept -> const D3D9InputLayout* {
      const Recent& recent = m_recent[slotOf(declaration, shader)];
      return recent.declaration
                 == declaration
                 && recent.shader
                 == shader
                 && recent.instanced
                 == instanced
               ? recent.layout
               : nullptr;
    }

    /// @brief Remembers a layout for @ref findRecent, until its place is needed for another one
    void addRecent(uint32t                declaration,
                   uint32t                shader,
                   uint32t                instanced,
                   const D3D9InputLayout& layout) noexcept {
      m_recent[slotOf(declaration, shader)] = {
       .declaration = declaration, .shader = shader, .instanced = instanced, .layout = &layout};
    }

    /// @param elements Elements of the vertex declaration
    /// @param signature Inputs of the shader
    /// @param frequencies The stream frequencies
    /// @param instanced Bit mask of the streams of the declaration that have the data of instances.
    ///        The frequencies of all others do not matter.
    /// @returns The layout. The reference is valid as long as the cache.
    [[nodiscard]] auto get(dakt::span<const D3DVERTEXELEMENT9>       elements,
                           const D3D9InputSignature&                 signature,
                           dakt::span<const UINT, caps::kMaxStreams> frequencies,
                           uint32t instanced) -> const D3D9InputLayout&;

    /// @returns Number of different layouts
    [[nodiscard]] auto size() const noexcept -> usize { return m_layouts.size(); }

  private:
    struct Recent {
        uint32t                declaration = 0U;
        uint32t                shader      = 0U;
        uint32t                instanced   = 0U;
        const D3D9InputLayout* layout      = nullptr;
    };

    static constexpr usize              kRecentCount = 512U;

    dakt::array<Recent, kRecentCount>   m_recent     = {};

    [[nodiscard]] static constexpr auto slotOf(uint32t declaration, uint32t shader) noexcept
      -> usize {
      // Objects that are created one after the other are used together
      constexpr uint32t kDeclarationFactor = 37U;
      return ((declaration * kDeclarationFactor) + shader) % kRecentCount;
    }

    /// 0 for each stream without the data of instances
    using Frequencies = dakt::array<UINT, caps::kMaxStreams>;

    struct Entry {
        D3D9VertexElements elements;
        D3D9InputSignature signature;
        Frequencies        frequencies = {};
        D3D9InputLayout    layout;
    };

    /// By the hash of everything but the layout. The entries stay where they are.
    dakt::unordered_multimap<usize, Entry> m_layouts;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_INPUT_LAYOUT_HXX
