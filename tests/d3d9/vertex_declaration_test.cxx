/// @file vertex_declaration_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks vertex declarations, FVF codes and the references of device children
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/include.hxx>
#include <d3d9/vertex_declaration.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;

using Elements = dakt::vector<D3DVERTEXELEMENT9>;

auto element(WORD stream, WORD offset, D3DDECLTYPE type, D3DDECLUSAGE usage, BYTE usageIndex = 0U)
  -> D3DVERTEXELEMENT9 {
  return {
   .Stream     = stream,
   .Offset     = offset,
   .Type       = static_cast<BYTE>(type),
   .Method     = D3DDECLMETHOD_DEFAULT,
   .Usage      = static_cast<BYTE>(usage),
   .UsageIndex = usageIndex,
  };
}

/// @returns The bits D3DFVF_TEXCOORDSIZEn stands for: the format of a texture coordinate set
constexpr auto texcoordSize(DWORD format, uint32t index) -> DWORD {
  constexpr uint32t kFirstBit = 16U;
  return format << (kFirstBit + (2U * index));
}

auto same(const D3DVERTEXELEMENT9& a, const D3DVERTEXELEMENT9& b) -> bool {
  return a.Stream
         == b.Stream
         && a.Offset
         == b.Offset
         && a.Type
         == b.Type
         && a.Method
         == b.Method
         && a.Usage
         == b.Usage
         && a.UsageIndex
         == b.UsageIndex;
}

/// @brief The declarations of a test, all from one device
class Factory {

  public:
    [[nodiscard]] auto setup() const -> const test::DeviceSetup& { return m_setup; }

    [[nodiscard]] auto fromFvf(DWORD fvf) const -> Com<D3D9VertexDecl> {
      return makeCom<D3D9VertexDecl>(m_setup.device(), fvf);
    }

    [[nodiscard]] auto fromElements(const Elements& elements) const -> Com<D3D9VertexDecl> {
      return makeCom<D3D9VertexDecl>(m_setup.device(),
                                     dakt::span<const D3DVERTEXELEMENT9>(elements));
    }

  private:
    test::DeviceSetup m_setup{fake::createDevice({})};
};

void checkFvf(test::Checker&    checker,
              const Factory&    factory,
              DWORD             fvf,
              const Elements&   expected,
              dakt::string_view what) {
  const Com<D3D9VertexDecl> Decl = factory.fromFvf(fvf);
  checker.check(dakt::ranges::equal(Decl->getElements(), expected, &same) && Decl->getFvf() == fvf,
                what);
}

// Offsets of elements after a position of three floats, in units of a dword
constexpr WORD kDword   = 4U;
constexpr WORD kDwords3 = 3U * kDword;
constexpr WORD kDwords4 = 4U * kDword;
constexpr WORD kDwords5 = 5U * kDword;
constexpr WORD kDwords6 = 6U * kDword;
constexpr WORD kDwords7 = 7U * kDword;

void           checkPositions(test::Checker& checker, const Factory& factory) {
  const D3DVERTEXELEMENT9 Position = element(0U, 0U, D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION);
  const auto              Weight   = [](D3DDECLTYPE type) -> D3DVERTEXELEMENT9 {
    return element(0U, kDwords3, type, D3DDECLUSAGE_BLENDWEIGHT);
  };
  const auto Indices = [](WORD offset, D3DDECLTYPE type) -> D3DVERTEXELEMENT9 {
    return element(0U, offset, type, D3DDECLUSAGE_BLENDINDICES);
  };

  checkFvf(checker, factory, 0U, {}, "no elements");
  checkFvf(checker, factory, D3DFVF_XYZ, {Position}, "XYZ");
  checkFvf(checker,
           factory,
           D3DFVF_XYZW,
           {element(0U, 0U, D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITION)},
           "XYZW");
  checkFvf(checker,
           factory,
           D3DFVF_XYZRHW,
           {element(0U, 0U, D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITIONT)},
           "XYZRHW");

  checkFvf(checker, factory, D3DFVF_XYZB1, {Position, Weight(D3DDECLTYPE_FLOAT1)}, "XYZB1");
  checkFvf(checker, factory, D3DFVF_XYZB2, {Position, Weight(D3DDECLTYPE_FLOAT2)}, "XYZB2");
  checkFvf(checker, factory, D3DFVF_XYZB3, {Position, Weight(D3DDECLTYPE_FLOAT3)}, "XYZB3");
  checkFvf(checker, factory, D3DFVF_XYZB4, {Position, Weight(D3DDECLTYPE_FLOAT4)}, "XYZB4");
  checkFvf(checker,
           factory,
           D3DFVF_XYZB5,
           {Position, Weight(D3DDECLTYPE_FLOAT4), Indices(kDwords7, D3DDECLTYPE_FLOAT1)},
           "XYZB5 always has indices");

  checkFvf(checker,
           factory,
           D3DFVF_XYZB1 | D3DFVF_LASTBETA_UBYTE4,
           {Position, Indices(kDwords3, D3DDECLTYPE_UBYTE4)},
           "indices without weights");
  checkFvf(checker,
           factory,
           D3DFVF_XYZB4 | D3DFVF_LASTBETA_D3DCOLOR,
           {Position, Weight(D3DDECLTYPE_FLOAT3), Indices(kDwords6, D3DDECLTYPE_D3DCOLOR)},
           "three weights and color indices");
  checkFvf(checker,
           factory,
           D3DFVF_XYZB5 | D3DFVF_LASTBETA_UBYTE4,
           {Position, Weight(D3DDECLTYPE_FLOAT4), Indices(kDwords7, D3DDECLTYPE_UBYTE4)},
           "four weights and byte indices");
}

void checkComponents(test::Checker& checker, const Factory& factory) {
  constexpr DWORD kManyTexcoords = 15U;
  constexpr usize kMaxTexcoords  = 8U;
  constexpr WORD  kTexcoordSize  = 8U;

  checkFvf(checker,
           factory,
           D3DFVF_XYZ | D3DFVF_PSIZE | D3DFVF_DIFFUSE | D3DFVF_SPECULAR,
           {element(0U, 0U, D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION),
            element(0U, kDwords3, D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_PSIZE),
            element(0U, kDwords4, D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR),
            element(0U, kDwords5, D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 1U)},
           "point size and colors");
  checkFvf(checker,
           factory,
           D3DFVF_NORMAL
             | D3DFVF_TEX4
             | texcoordSize(D3DFVF_TEXTUREFORMAT1, 0U)
             | texcoordSize(D3DFVF_TEXTUREFORMAT2, 1U)
             | texcoordSize(D3DFVF_TEXTUREFORMAT3, 2U)
             | texcoordSize(D3DFVF_TEXTUREFORMAT4, 3U),
           {element(0U, 0U, D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_NORMAL),
            element(0U, kDwords3, D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_TEXCOORD),
            element(0U, kDwords4, D3DDECLTYPE_FLOAT2, D3DDECLUSAGE_TEXCOORD, 1U),
            element(0U, kDwords6, D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_TEXCOORD, 2U),
            element(0U, kDwords6 + kDwords3, D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_TEXCOORD, 3U)},
           "normal and texture coordinates of every size");

  const Com<D3D9VertexDecl> Many = factory.fromFvf(kManyTexcoords << D3DFVF_TEXCOUNT_SHIFT);
  checker.check(Many->getElements().size()
                  == kMaxTexcoords
                  && Many->getSize(0U)
                  == kMaxTexcoords
                  * kTexcoordSize,
                "at most eight sets of texture coordinates");
}

/// @brief Checks that a declaration made from an FVF code leads back to a code
void checkRoundTrip(test::Checker& checker, const Factory& factory) {
  constexpr auto kPositions = dakt::to_array<DWORD>({0U, D3DFVF_XYZ, D3DFVF_XYZRHW});
  constexpr auto kComponents =
    dakt::to_array<DWORD>({D3DFVF_NORMAL, D3DFVF_PSIZE, D3DFVF_DIFFUSE, D3DFVF_SPECULAR});
  constexpr uint32t kCombinations = 1U << kComponents.size();
  constexpr DWORD   kMaxTexcoords = 8U;
  constexpr auto    kSizes        = texcoordSize(D3DFVF_TEXTUREFORMAT1, 1U)
                                    | texcoordSize(D3DFVF_TEXTUREFORMAT3, 2U)
                                    | texcoordSize(D3DFVF_TEXTUREFORMAT4, 3U);

  for (const DWORD dwPosition : kPositions) {
    for (uint32t mask = 0U; mask < kCombinations; mask++) {
      for (DWORD texcoords = 0U; texcoords <= kMaxTexcoords; texcoords++) {
        DWORD fvf  = dwPosition | (texcoords << D3DFVF_TEXCOUNT_SHIFT);
        fvf       |= texcoords >= 4U ? kSizes : 0U;

        for (usize i = 0U; i < kComponents.size(); i++) {
          fvf |= ((mask >> i) & 1U) != 0U ? kComponents[i] : 0U;
        }

        const Com<D3D9VertexDecl> Source = factory.fromFvf(fvf);
        checker.check(factory.fromElements(Source->getElements())->getFvf() == fvf,
                      "elements lead back to the FVF code");
      }
    }
  }
}

void checkFvfFromElements(test::Checker& checker, const Factory& factory) {
  constexpr BYTE kNinth = 8U;

  const auto     Fvf    = [&factory](const Elements& elements) -> DWORD {
    return factory.fromElements(elements)->getFvf();
  };
  const auto Single = [&Fvf](D3DDECLTYPE type, D3DDECLUSAGE usage, BYTE index = 0U) -> DWORD {
    return Fvf({element(0U, 0U, type, usage, index)});
  };

  checker.check(Single(D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_BLENDWEIGHT)
                  == D3DFVF_XYZB1
                  && Single(D3DDECLTYPE_FLOAT2, D3DDECLUSAGE_BLENDWEIGHT)
                  == D3DFVF_XYZB2
                  && Single(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_BLENDWEIGHT)
                  == D3DFVF_XYZB3
                  && Single(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_BLENDWEIGHT)
                  == D3DFVF_XYZB4
                  && Single(D3DDECLTYPE_UBYTE4, D3DDECLUSAGE_BLENDINDICES)
                  == D3DFVF_XYZB1,
                "blend weights and indices");

  checker.check(Single(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITION)
                  == 0U
                  && Single(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION, 1U)
                  == 0U
                  && Single(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITIONT)
                  == 0U
                  && Single(D3DDECLTYPE_UBYTE4, D3DDECLUSAGE_BLENDWEIGHT)
                  == 0U
                  && Single(D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_BLENDWEIGHT, 1U)
                  == 0U
                  && Single(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_BLENDINDICES)
                  == 0U
                  && Single(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_NORMAL, 1U)
                  == 0U
                  && Single(D3DDECLTYPE_FLOAT2, D3DDECLUSAGE_PSIZE)
                  == 0U
                  && Single(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 2U)
                  == 0U
                  && Single(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_COLOR)
                  == 0U
                  && Single(D3DDECLTYPE_SHORT2, D3DDECLUSAGE_TEXCOORD)
                  == 0U
                  && Single(D3DDECLTYPE_FLOAT2, D3DDECLUSAGE_TEXCOORD, kNinth)
                  == 0U
                  && Single(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_TANGENT)
                  == 0U,
                "elements that an FVF code cannot describe");

  checker.check(Fvf({element(0U, 0U, D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION),
                     element(0U, kDwords3, D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_TANGENT)})
                  == 0U,
                "one such element is enough");
  checker.check(Fvf({element(0U, 0U, D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_TEXCOORD),
                     element(0U, kDword, D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_TEXCOORD)})
                  == 0U,
                "the same texture coordinates twice");
  checker.check(Fvf({element(0U, 0U, D3DDECLTYPE_FLOAT2, D3DDECLUSAGE_TEXCOORD, 2U)})
                  == D3DFVF_TEX3,
                "the number of texture coordinates follows from the highest index");
}

void checkClassification(test::Checker& checker, const Factory& factory) {
  constexpr WORD            kStream     = 3U;
  constexpr WORD            kLastStream = 15U;
  constexpr WORD            kOffset     = 32U;
  constexpr BYTE            kFourth     = 3U;
  constexpr BYTE            kOutOfRange = 15U;

  const Com<D3D9VertexDecl> Decl        = factory.fromElements({
   element(0U, 0U, D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION),
   element(0U, kDwords3, D3DDECLTYPE_SHORT4N, D3DDECLUSAGE_NORMAL),
   element(kStream, kOffset, D3DDECLTYPE_FLOAT16_2, D3DDECLUSAGE_TEXCOORD),
   element(kStream, 0U, D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_TEXCOORD, kFourth),
   element(kLastStream, kOffset, D3DDECLTYPE_UNUSED, D3DDECLUSAGE_TEXCOORD, 1U),
   element(0U, 0U, D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_TEXCOORD, kOutOfRange),
  });

  checker.check(Decl->getSize(0U) == kDwords5 && Decl->getSize(kStream) == kOffset + kDword,
                "size of a stream is the end of its last element");
  checker.check(Decl->getSize(1U) == 0U && Decl->getSize(kLastStream) == 0U, "unused streams");
  checker.check(Decl->getStreamMask() == ((1U << 0U) | (1U << kStream) | (1U << kLastStream)),
                "stream mask");
  checker.check(Decl->getTexcoordMask() == (2U | (4U << (3U * kFourth))),
                "texture coordinate mask");
  checker.check(Decl->getFlags().isClear() && Decl->getFvf() == 0U, "no flags");

  using enum D3D9VertexDeclFlag;

  /// @brief A usage and the flag it sets
  struct Row {
      D3DDECLUSAGE       usage = D3DDECLUSAGE_POSITION;
      BYTE               index = 0U;
      D3D9VertexDeclFlag flag  = kHasColor0;
  };

  constexpr auto kRows = dakt::to_array<Row>({
   {       .usage = D3DDECLUSAGE_COLOR, .index = 0U,       .flag = kHasColor0},
   {       .usage = D3DDECLUSAGE_COLOR, .index = 1U,       .flag = kHasColor1},
   {   .usage = D3DDECLUSAGE_POSITIONT, .index = 0U,    .flag = kHasPositionT},
   {       .usage = D3DDECLUSAGE_PSIZE, .index = 0U,    .flag = kHasPointSize},
   {         .usage = D3DDECLUSAGE_FOG, .index = 0U,          .flag = kHasFog},
   { .usage = D3DDECLUSAGE_BLENDWEIGHT, .index = 0U,  .flag = kHasBlendWeight},
   {.usage = D3DDECLUSAGE_BLENDINDICES, .index = 0U, .flag = kHasBlendIndices},
  });

  for (const Row& row : kRows) {
    const Com<D3D9VertexDecl> Single =
      factory.fromElements({element(0U, 0U, D3DDECLTYPE_FLOAT4, row.usage, row.index)});
    checker.check(Single->testFlag(row.flag) && Single->getFlags() == D3D9VertexDeclFlags(row.flag),
                  "flag of an element");
  }

  checker.check(factory.fromElements({element(0U, 0U, D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_COLOR, 2U)})
                  ->getFlags()
                  .isClear(),
                "there are only two colors");
}

void checkInterface(test::Checker& checker, const Factory& factory) {
  const Com<D3D9VertexDecl>         Decl   = factory.fromFvf(D3DFVF_XYZ | D3DFVF_NORMAL);
  UINT                              count  = 0U;
  dakt::array<D3DVERTEXELEMENT9, 4> buffer = {};

  checker.check(Decl->GetDeclaration(buffer.data(), nullptr) == D3DERR_INVALIDCALL,
                "the number of elements is required");
  checker.check(Decl->GetDeclaration(nullptr, &count) == D3D_OK && count == 3U,
                "number of elements, with the end marker");

  count = 0U;
  checker.check(Decl->GetDeclaration(buffer.data(), &count)
                  == D3D_OK
                  && count
                  == 3U
                  && same(buffer[0], Decl->getElements()[0])
                  && same(buffer[1], Decl->getElements()[1])
                  && same(buffer[2], D3DDECL_END())
                  && same(buffer[3], {}),
                "elements and the end marker");

  void* pObject = nullptr;
  checker.check(Decl->QueryInterface(__uuidof(IDirect3DVertexDeclaration9), nullptr) == E_POINTER,
                "QueryInterface without an output");
  checker.check(Decl->QueryInterface(__uuidof(IDirect3DVertexDeclaration9), &pObject)
                  == S_OK
                  && pObject
                  == static_cast<IDirect3DVertexDeclaration9*>(Decl.ptr())
                  && Decl->Release()
                  == 1U,
                "QueryInterface adds a reference");
  checker.check(Decl->QueryInterface(__uuidof(IUnknown), &pObject) == S_OK && Decl->Release() == 1U,
                "QueryInterface for IUnknown");
  checker.check(Decl->QueryInterface(__uuidof(IDirect3DTexture9), &pObject)
                  == E_NOINTERFACE
                  && pObject
                  == nullptr,
                "QueryInterface for something else");
}

void checkReferences(test::Checker& checker, const Factory& factory) {
  const test::DeviceSetup& setup  = factory.setup();
  D3D9DeviceEx&            device = *setup.device();
  checker.check(setup.countReferences() == 1U, "only the test refers to the device");

  {
    const Com<D3D9VertexDecl, false> Private(new D3D9VertexDecl(&device, D3DFVF_XYZ));
    checker.check(setup.countReferences() == 1U && Private->parent() == &device,
                  "an object that the application does not hold does not hold the device");

    checker.check(Private->AddRef() == 1U && setup.countReferences() == 2U,
                  "the first reference takes one to the device");
    checker.check(Private->AddRef() == 2U && setup.countReferences() == 2U, "further ones do not");
    checker.check(Private->Release() == 1U && setup.countReferences() == 2U, "first release");
    checker.check(Private->Release() == 0U && setup.countReferences() == 1U,
                  "the last release lets go of the device");
    checker.check(Private->Release() == 0U && setup.countReferences() == 1U,
                  "a release at zero does nothing");
    checker.check(Private->AddRef() == 1U && Private->Release() == 0U, "it can be used again");
  }

  const Com<D3D9VertexDecl> Decl       = factory.fromFvf(D3DFVF_XYZ);
  IDirect3DDevice9*         pInterface = nullptr;

  checker.check(Decl->GetDevice(nullptr) == D3DERR_INVALIDCALL, "GetDevice without an output");
  checker.check(Decl->GetDevice(&pInterface)
                  == D3D_OK
                  && pInterface
                  == static_cast<IDirect3DDevice9*>(&device)
                  && setup.countReferences()
                  == 3U,
                "GetDevice adds a reference");
  device.Release();
}

auto run() -> int {
  test::Checker checker;

  fake::install();
  fake::reset();

  const Factory TestFactory;

  checkPositions(checker, TestFactory);
  checkComponents(checker, TestFactory);
  checkRoundTrip(checker, TestFactory);
  checkFvfFromElements(checker, TestFactory);
  checkClassification(checker, TestFactory);
  checkInterface(checker, TestFactory);
  checkReferences(checker, TestFactory);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
