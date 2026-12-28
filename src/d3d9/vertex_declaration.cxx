/// @file vertex_declaration.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Vertex declarations and their conversion from and to FVF codes
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <optional>
#include <span>
#include <utility>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/include.hxx>
#include <d3d9/object_lookup.hxx>
#include <d3d9/util.hxx>
#include <d3d9/vertex_declaration.hxx>
#include <log/log.hxx>
#include <util/bit.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Number of texture coordinate sets an FVF code can describe
constexpr uint32t kMaxFvfTexcoords = 8U;
/// Mask of the format of one texture coordinate set
constexpr DWORD kTexcoordFormat    = 3U;

/// @returns Position of the format of a texture coordinate set in an FVF code
constexpr auto texcoordFormatShift(uint32t index) noexcept -> uint32t {
  constexpr uint32t kFirstBit = 16U;
  return kFirstBit + (index * 2U);
}

/// @brief Builds the elements that an FVF code stands for, one after the other in stream 0
class FvfElementBuilder {

  public:
    void add(D3DDECLTYPE type, D3DDECLUSAGE usage, uint32t usageIndex = 0U) {
      m_elements.push_back({
       .Stream     = 0U,
       .Offset     = m_offset,
       .Type       = static_cast<BYTE>(type),
       .Method     = D3DDECLMETHOD_DEFAULT,
       .Usage      = static_cast<BYTE>(usage),
       .UsageIndex = static_cast<BYTE>(usageIndex),
      });

      m_offset = static_cast<WORD>(m_offset + getDecltypeSize(type));
    }

    [[nodiscard]] auto takeElements() && noexcept -> D3D9VertexElements {
      return dakt::move(m_elements);
    }

  private:
    D3D9VertexElements m_elements;
    WORD               m_offset = 0U;
};

/// @returns The type of an element with a number of float components from 1 to 4
constexpr auto floatType(uint32t components) noexcept -> D3DDECLTYPE {
  return static_cast<D3DDECLTYPE>(static_cast<uint32t>(D3DDECLTYPE_FLOAT1) + components - 1U);
}

/// @returns The type of the blend indices, if an FVF code with blend weights has them
constexpr auto blendIndexType(DWORD fvf) noexcept -> dakt::optional<D3DDECLTYPE> {
  if ((fvf & D3DFVF_LASTBETA_D3DCOLOR) != 0U) {
    return D3DDECLTYPE_D3DCOLOR;
  }

  if ((fvf & D3DFVF_LASTBETA_UBYTE4) != 0U) {
    return D3DDECLTYPE_UBYTE4;
  }

  if ((fvf & D3DFVF_XYZB5) == D3DFVF_XYZB5) {
    return D3DDECLTYPE_FLOAT1;
  }

  return dakt::nullopt;
}

/// @brief Adds the blend weights and indices of the position formats XYZB1 to XYZB5
void addBlendElements(FvfElementBuilder& builder, DWORD fvf) {
  const auto IndexType  = blendIndexType(fvf);

  // The last of the values holds the indices
  uint32t weights       = (((fvf & D3DFVF_XYZB5) - D3DFVF_XYZB1) / 2U) + 1U;
  weights              -= IndexType.has_value() ? 1U : 0U;

  if (weights > 0U) {
    builder.add(floatType(weights), D3DDECLUSAGE_BLENDWEIGHT);
  }

  if (IndexType.has_value()) {
    builder.add(*IndexType, D3DDECLUSAGE_BLENDINDICES);
  }
}

void addPosition(FvfElementBuilder& builder, DWORD fvf) {
  switch (fvf & D3DFVF_POSITION_MASK) {
    case D3DFVF_XYZ: builder.add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION); break;

    case D3DFVF_XYZB1:
    case D3DFVF_XYZB2:
    case D3DFVF_XYZB3:
    case D3DFVF_XYZB4:
    case D3DFVF_XYZB5:
      builder.add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION);
      addBlendElements(builder, fvf);
      break;

    case D3DFVF_XYZW  : builder.add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITION); break;
    case D3DFVF_XYZRHW: builder.add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITIONT); break;
    default           : break;
  }
}

/// @returns The type of a texture coordinate set
constexpr auto texcoordType(DWORD fvf, uint32t index) noexcept -> D3DDECLTYPE {
  switch ((fvf >> texcoordFormatShift(index)) & kTexcoordFormat) {
    case D3DFVF_TEXTUREFORMAT1: return D3DDECLTYPE_FLOAT1;
    case D3DFVF_TEXTUREFORMAT3: return D3DDECLTYPE_FLOAT3;
    case D3DFVF_TEXTUREFORMAT4: return D3DDECLTYPE_FLOAT4;
    default                   : return D3DDECLTYPE_FLOAT2;
  }
}

auto elementsFromFvf(DWORD fvf) -> D3D9VertexElements {
  FvfElementBuilder builder;
  addPosition(builder, fvf);

  if ((fvf & D3DFVF_NORMAL) != 0U) {
    builder.add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_NORMAL);
  }

  if ((fvf & D3DFVF_PSIZE) != 0U) {
    builder.add(D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_PSIZE);
  }

  if ((fvf & D3DFVF_DIFFUSE) != 0U) {
    builder.add(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR);
  }

  if ((fvf & D3DFVF_SPECULAR) != 0U) {
    builder.add(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 1U);
  }

  const uint32t TexCount =
    dakt::min((fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT, DWORD{kMaxFvfTexcoords});

  for (uint32t i = 0U; i < TexCount; i++) {
    builder.add(texcoordType(fvf, i), D3DDECLUSAGE_TEXCOORD, i);
  }

  return dakt::move(builder).takeElements();
}

/// @returns The FVF bits of a blend weight element, if there are any for its type
constexpr auto blendWeightToFvf(BYTE type) noexcept -> dakt::optional<DWORD> {
  switch (type) {
    case D3DDECLTYPE_FLOAT1: return D3DFVF_XYZB1;
    case D3DDECLTYPE_FLOAT2: return D3DFVF_XYZB2;
    case D3DDECLTYPE_FLOAT3: return D3DFVF_XYZB3;
    case D3DDECLTYPE_FLOAT4: return D3DFVF_XYZB4;
    default                : return dakt::nullopt;
  }
}

/// @brief Maps a texture coordinate set to the FVF bits of its format
/// @param fvf The FVF code so far. A set that already has a format in it is rejected.
constexpr auto texcoordToFvf(const D3DVERTEXELEMENT9& element, DWORD fvf) noexcept
  -> dakt::optional<DWORD> {
  const uint32t Shift = texcoordFormatShift(element.UsageIndex);

  if (((fvf >> Shift) & kTexcoordFormat) != 0U) {
    return dakt::nullopt;
  }

  switch (element.Type) {
    case D3DDECLTYPE_FLOAT1: return DWORD{D3DFVF_TEXTUREFORMAT1} << Shift;
    case D3DDECLTYPE_FLOAT2: return DWORD{D3DFVF_TEXTUREFORMAT2} << Shift;
    case D3DDECLTYPE_FLOAT3: return DWORD{D3DFVF_TEXTUREFORMAT3} << Shift;
    case D3DDECLTYPE_FLOAT4: return DWORD{D3DFVF_TEXTUREFORMAT4} << Shift;
    default                : return dakt::nullopt;
  }
}

/// @brief Maps an element to an FVF code
///
/// Data type              Usage                       Usage index     FVF
/// ----------------------------------------------------------------------------------------
/// D3DDECLTYPE_FLOAT3     D3DDECLUSAGE_POSITION       0               D3DFVF_XYZ
/// D3DDECLTYPE_FLOAT4     D3DDECLUSAGE_POSITIONT      0               D3DFVF_XYZRHW
/// D3DDECLTYPE_FLOATn     D3DDECLUSAGE_BLENDWEIGHT    0               D3DFVF_XYZBn
/// D3DDECLTYPE_UBYTE4     D3DDECLUSAGE_BLENDINDICES   0               D3DFVF_XYZB(nWeights + 1)
/// D3DDECLTYPE_FLOAT3     D3DDECLUSAGE_NORMAL         0               D3DFVF_NORMAL
/// D3DDECLTYPE_FLOAT1     D3DDECLUSAGE_PSIZE          0               D3DFVF_PSIZE
/// D3DDECLTYPE_D3DCOLOR   D3DDECLUSAGE_COLOR          0               D3DFVF_DIFFUSE
/// D3DDECLTYPE_D3DCOLOR   D3DDECLUSAGE_COLOR          1               D3DFVF_SPECULAR
/// D3DDECLTYPE_FLOATm     D3DDECLUSAGE_TEXCOORD       n               D3DFVF_TEXCOORDSIZEm(n)
/// D3DDECLTYPE_FLOAT3     D3DDECLUSAGE_POSITION       1               N / A
/// D3DDECLTYPE_FLOAT3     D3DDECLUSAGE_NORMAL         1               N / A
/// @param element The element
/// @param fvf The FVF code of the elements before it
/// @returns The bits to add, or nothing if no FVF code can describe the element
constexpr auto elementToFvf(const D3DVERTEXELEMENT9& element, DWORD fvf) noexcept
  -> dakt::optional<DWORD> {
  const auto Is = [&element](D3DDECLTYPE type, uint32t usageIndex) noexcept -> bool {
    return element.Type == type && element.UsageIndex == usageIndex;
  };

  switch (element.Usage) {
    case D3DDECLUSAGE_POSITION:
      if (Is(D3DDECLTYPE_FLOAT3, 0U)) {
        return D3DFVF_XYZ;
      }
      break;

    case D3DDECLUSAGE_POSITIONT:
      if (Is(D3DDECLTYPE_FLOAT4, 0U)) {
        return D3DFVF_XYZRHW;
      }
      break;

    case D3DDECLUSAGE_BLENDWEIGHT:
      if (element.UsageIndex == 0U) {
        return blendWeightToFvf(element.Type);
      }
      break;

    case D3DDECLUSAGE_BLENDINDICES:
      if (Is(D3DDECLTYPE_UBYTE4, 0U)) {
        return D3DFVF_XYZB1;
      }
      break;

    case D3DDECLUSAGE_NORMAL:
      if (Is(D3DDECLTYPE_FLOAT3, 0U)) {
        return D3DFVF_NORMAL;
      }
      break;

    case D3DDECLUSAGE_PSIZE:
      if (Is(D3DDECLTYPE_FLOAT1, 0U)) {
        return D3DFVF_PSIZE;
      }
      break;

    case D3DDECLUSAGE_COLOR:
      if (Is(D3DDECLTYPE_D3DCOLOR, 0U)) {
        return D3DFVF_DIFFUSE;
      }
      if (Is(D3DDECLTYPE_D3DCOLOR, 1U)) {
        return D3DFVF_SPECULAR;
      }
      break;

    case D3DDECLUSAGE_TEXCOORD:
      if (element.UsageIndex < kMaxFvfTexcoords) {
        return texcoordToFvf(element, fvf);
      }
      break;

    default: break;
  }

  return dakt::nullopt;
}

/// @returns The FVF code for a list of elements, 0 if there is none
auto elementsToFvf(dakt::span<const D3DVERTEXELEMENT9> elements) noexcept -> DWORD {
  DWORD fvf      = 0U;
  DWORD texCount = 0U;

  for (const D3DVERTEXELEMENT9& element : elements) {
    const dakt::optional<DWORD> Bits = elementToFvf(element, fvf);

    if (!Bits.has_value()) {
      return 0U;
    }

    fvf |= *Bits;

    if (element.Usage == D3DDECLUSAGE_TEXCOORD) {
      texCount = dakt::max(texCount, DWORD{element.UsageIndex} + 1U);
    }
  }

  return fvf | (texCount << D3DFVF_TEXCOUNT_SHIFT);
}

/// @returns The flag that an element sets, if any
constexpr auto elementFlag(const D3DVERTEXELEMENT9& element) noexcept -> D3D9VertexDeclFlags {
  switch (element.Usage) {
    case D3DDECLUSAGE_COLOR:
      if (element.UsageIndex == 0U) {
        return D3D9VertexDeclFlag::kHasColor0;
      }
      if (element.UsageIndex == 1U) {
        return D3D9VertexDeclFlag::kHasColor1;
      }
      return {};
    case D3DDECLUSAGE_POSITIONT   : return D3D9VertexDeclFlag::kHasPositionT;
    case D3DDECLUSAGE_PSIZE       : return D3D9VertexDeclFlag::kHasPointSize;
    case D3DDECLUSAGE_FOG         : return D3D9VertexDeclFlag::kHasFog;
    case D3DDECLUSAGE_BLENDWEIGHT : return D3D9VertexDeclFlag::kHasBlendWeight;
    case D3DDECLUSAGE_BLENDINDICES: return D3D9VertexDeclFlag::kHasBlendIndices;
    default                       : return {};
  }
}

} // namespace

D3D9VertexDecl::D3D9VertexDecl(D3D9DeviceEx* device, DWORD fvf)
    : D3D9DeviceChild(device)
    , m_elements(elementsFromFvf(fvf))
    , m_fvf(fvf) {
  classify();
}

D3D9VertexDecl::D3D9VertexDecl(D3D9DeviceEx* device, dakt::span<const D3DVERTEXELEMENT9> elements)
    : D3D9DeviceChild(device)
    , m_elements(elements.begin(), elements.end())
    , m_fvf(elementsToFvf(elements)) {
  classify();
}

auto STDMETHODCALLTYPE D3D9VertexDecl::QueryInterface(REFIID riid, void** ppvObject) -> HRESULT {
  // The device asks for this with every call that takes the object
  if (isObjectQuery(riid, kObjectId) && ppvObject != nullptr) [[likely]] {
    *ppvObject = this;
    return S_OK;
  }

  if (ppvObject == nullptr) {
    return E_POINTER;
  }

  *ppvObject = nullptr;

  if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DVertexDeclaration9)) {
    *ppvObject = ref<IDirect3DVertexDeclaration9>(this);
    return S_OK;
  }

  if (logQueryInterfaceError(__uuidof(IDirect3DVertexDeclaration9), riid)) {
    Logger::warn("D3D9VertexDecl::QueryInterface: Unknown interface query");
    Logger::warn(str::format(riid));
  }

  return E_NOINTERFACE;
}

auto STDMETHODCALLTYPE D3D9VertexDecl::GetDeclaration(D3DVERTEXELEMENT9* pElement,
                                                      UINT*              pNumElements) -> HRESULT {
  if (pNumElements == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  *pNumElements = static_cast<UINT>(m_elements.size()) + 1U; // Account for D3DDECL_END

  if (pElement == nullptr) {
    return D3D_OK;
  }

  // The native runtime ignores the number of elements passed in here...
  const dakt::span Output(pElement, m_elements.size() + 1U);
  dakt::ranges::copy(m_elements, Output.begin());
  Output.back() = D3DDECL_END();

  return D3D_OK;
}

void D3D9VertexDecl::classify() noexcept {
  constexpr uint32t kBitsPerTexcoord = 3U;

  for (const D3DVERTEXELEMENT9& element : m_elements) {
    const auto Type = static_cast<D3DDECLTYPE>(element.Type);

    if (Type != D3DDECLTYPE_UNUSED) {
      uint32t& size = m_sizes[element.Stream];
      size          = dakt::max(size, element.Offset + getDecltypeSize(Type));
    }

    m_flags.set(elementFlag(element));

    // Sets that are out of range of the mask are not available to the fixed-function pipeline
    const uint32t Shift = element.UsageIndex * kBitsPerTexcoord;

    if (element.Usage == D3DDECLUSAGE_TEXCOORD && Shift < bit::kBitsPerDword) {
      m_texcoord_mask |= getDecltypeCount(Type) << Shift;
    }

    m_stream_mask |= 1U << element.Stream;
  }
}

DAKTLIB_END_NAMESPACE_SWVK
