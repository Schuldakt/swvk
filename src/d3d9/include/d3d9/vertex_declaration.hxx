/// @file vertex_declaration.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Vertex declarations and their conversion from and to FVF codes
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_VERTEX_DECLARATION_HXX
#define SWVK_D3D9_VERTEX_DECLARATION_HXX

#include <core/config>
#include <core/flags>

#include <array>
#include <span>

#include <com/include.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/include.hxx>
#include <d3d9/input_layout.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief The elements of a declaration that the fixed-function pipeline cares about
enum class D3D9VertexDeclFlag : uint8t {
  kHasColor0       = 1U << 0U,
  kHasColor1       = 1U << 1U,
  kHasPositionT    = 1U << 2U,
  kHasPointSize    = 1U << 3U,
  kHasFog          = 1U << 4U,
  kHasBlendWeight  = 1U << 5U,
  kHasBlendIndices = 1U << 6U,
};

using D3D9VertexDeclFlags = dakt::Flags<D3D9VertexDeclFlag>;

/// @brief Vertex declaration
class D3D9VertexDecl final : public D3D9DeviceChild<IDirect3DVertexDeclaration9> {

  public:
    /// ID for @ref findObject
    static constexpr GUID kObjectId = {
     .Data1 = 0x5B0E'71D4U,
     .Data2 = 0x3C62U,
     .Data3 = 0x4F18U,
     .Data4 = {0xA9U, 0x07U, 0x2EU, 0xD1U, 0x64U, 0x8BU, 0xF3U, 0x06U},
    };

    /// @brief Creates the declaration that a flexible vertex format code stands for
    D3D9VertexDecl(D3D9DeviceEx* device, DWORD fvf);

    /// @param device The device
    /// @param elements The elements, without the end marker
    D3D9VertexDecl(D3D9DeviceEx* device, dakt::span<const D3DVERTEXELEMENT9> elements);

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override;

    auto STDMETHODCALLTYPE GetDeclaration(D3DVERTEXELEMENT9* pElement, UINT* pNumElements)
      -> HRESULT override;

    /// @returns The FVF code that stands for the declaration, 0 if there is none
    [[nodiscard]] auto getFvf() const noexcept -> DWORD { return m_fvf; }

    [[nodiscard]] auto getElements() const noexcept -> const D3D9VertexElements& {
      return m_elements;
    }

    /// @returns Size in bytes of a vertex in a stream, as far as the declaration covers it
    [[nodiscard]] auto getSize(UINT stream) const noexcept -> UINT { return m_sizes[stream]; }

    [[nodiscard]] auto testFlag(D3D9VertexDeclFlag flag) const noexcept -> bool {
      return m_flags.test(flag);
    }

    [[nodiscard]] auto getFlags() const noexcept -> D3D9VertexDeclFlags { return m_flags; }

    /// @returns Number of components of each texture coordinate set, in three bits each
    [[nodiscard]] auto getTexcoordMask() const noexcept -> uint32t { return m_texcoord_mask; }

    /// @returns Bit mask of the streams the declaration uses
    [[nodiscard]] auto getStreamMask() const noexcept -> uint32t { return m_stream_mask; }

    /// @returns Number of the object, for @ref D3D9InputLayoutCache
    [[nodiscard]] auto getObjectId() const noexcept -> uint32t { return m_object_id; }

  private:
    D3D9VertexElements                      m_elements;
    dakt::array<uint32t, caps::kMaxStreams> m_sizes         = {};
    DWORD                                   m_fvf           = 0U;
    uint32t                                 m_texcoord_mask = 0U;
    uint32t                                 m_stream_mask   = 0U;
    uint32t                                 m_object_id     = D3D9InputLayoutCache::makeObjectId();
    D3D9VertexDeclFlags                     m_flags;

    /// @brief Derives the stream sizes, masks and flags from the elements
    void classify() noexcept;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_VERTEX_DECLARATION_HXX
