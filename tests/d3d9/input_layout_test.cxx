/// @file input_layout_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks which vertex layouts are made, and that equal ones are only made once
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <span>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/include.hxx>
#include <d3d9/input_layout.hxx>
#include <d3d9/shader_analysis.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <swtor-vk/constant_state.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using dxbc_spv::sm3::SemanticUsage;

using Elements                      = dakt::vector<D3DVERTEXELEMENT9>;

using Frequencies                   = dakt::array<UINT, caps::kMaxStreams>;

constexpr WORD        kNormalOffset = 12U;
constexpr Frequencies kNoInstances  = {};

/// @returns A position and a color in one stream, and a texture coordinate in another
auto makeElements(BYTE colorIndex = 0U) -> Elements {
  return {
   {.Stream     = 0U,
    .Offset     = 0U,
    .Type       = D3DDECLTYPE_FLOAT3,
    .Method     = D3DDECLMETHOD_DEFAULT,
    .Usage      = D3DDECLUSAGE_POSITION,
    .UsageIndex = 0U        },
   {.Stream     = 0U,
    .Offset     = kNormalOffset,
    .Type       = D3DDECLTYPE_D3DCOLOR,
    .Method     = D3DDECLMETHOD_DEFAULT,
    .Usage      = D3DDECLUSAGE_COLOR,
    .UsageIndex = colorIndex},
   {.Stream     = 2U,
    .Offset     = 4U,
    .Type       = D3DDECLTYPE_FLOAT2,
    .Method     = D3DDECLMETHOD_DEFAULT,
    .Usage      = D3DDECLUSAGE_TEXCOORD,
    .UsageIndex = 0U        },
  };
}

auto makeSignature(dakt::span<const SemanticUsage> usages) -> D3D9InputSignature {
  D3D9InputSignature result;

  for (const SemanticUsage Usage : usages) {
    result.add({.usage = Usage, .index = 0U});
  }

  return result;
}

void checkLayout(test::Checker& checker) {
  constexpr dakt::array kUsages = {
   SemanticUsage::kTexCoord, SemanticUsage::kPosition, SemanticUsage::kTangent};
  constexpr uint32t kPositionSize = 12U;
  constexpr uint32t kVectorSize   = 16U;
  constexpr UINT    kDivisor      = 3U;

  Frequencies       frequencies   = {};
  frequencies[2U]                 = D3DSTREAMSOURCE_INSTANCEDATA | kDivisor;

  const D3D9InputLayout Layout =
    makeInputLayout(makeElements(), makeSignature(kUsages), frequencies);
  const SwvkVertexAttribute First   = Layout.attributes[0U].attribute();
  const SwvkVertexAttribute Missing = Layout.attributes[2U].attribute();

  checker.check(Layout.attributeCount == kUsages.size() && Layout.bindingCount == 3U, "counts");
  checker.check(Layout.streamMask == (1U | (1U << 2U) | (1U << D3D9InputLayout::kNullStream)),
                "streams");
  checker.check(
    First.binding == 2U && First.offset == 4U && First.format == VK_FORMAT_R32G32_SFLOAT,
    "attributes are in the order of the inputs");
  checker.check(Missing.binding == D3D9InputLayout::kNullStream, "an input without an element");

  const SwvkVertexBinding Vertices  = Layout.bindings[0U].binding();
  const SwvkVertexBinding Instances = Layout.bindings[1U].binding();
  const SwvkVertexBinding Null      = Layout.bindings[2U].binding();

  checker.check(Vertices.binding
                  == 0U
                  && Vertices.extent
                  == kPositionSize
                  && Vertices.inputRate
                  == VK_VERTEX_INPUT_RATE_VERTEX,
                "only the elements that the shader reads count for the size");
  checker.check(Instances.binding
                  == 2U
                  && Instances.inputRate
                  == VK_VERTEX_INPUT_RATE_INSTANCE
                  && Instances.divisor
                  == kDivisor,
                "data of instances");
  checker.check(Null.binding == D3D9InputLayout::kNullStream && Null.extent == kVectorSize,
                "zeroes for the missing one");
}

void checkCache(test::Checker& checker) {
  constexpr dakt::array    kShort = {SemanticUsage::kPosition};
  constexpr dakt::array    kLong  = {SemanticUsage::kPosition, SemanticUsage::kColor};
  constexpr BYTE           kMany  = 100U;

  const D3D9InputSignature Short  = makeSignature(kShort);
  const D3D9InputSignature Long   = makeSignature(kLong);

  D3D9InputLayoutCache     cache;
  const D3D9InputLayout&   layout    = cache.get(makeElements(), Long, kNoInstances, 0U);
  const D3D9InputLayout    Reference = makeInputLayout(makeElements(), Long, kNoInstances);

  const auto               Data      = [](const SwvkVertexInput& input) -> uint32t {
    return dakt::bit_cast<uint32t>(input);
  };

  checker.check(dakt::ranges::equal(layout.attributes, Reference.attributes, {}, Data, Data)
                  && dakt::ranges::equal(layout.bindings, Reference.bindings, {}, Data, Data)
                  && layout.streamMask
                  == Reference.streamMask,
                "the same as without the cache");

  checker.check(&cache.get(makeElements(), Long, kNoInstances, 0U) == &layout,
                "objects with the same contents");
  checker.check(&cache.get(makeElements(), Short, kNoInstances, 0U) != &layout, "another shader");
  checker.check(&cache.get(makeElements(1U), Long, kNoInstances, 0U) != &layout,
                "another declaration");

  const Elements All = makeElements();
  checker.check(&cache.get(dakt::span(All).first(1U), Long, kNoInstances, 0U) != &layout,
                "fewer elements");

  // Only the streams in the mask count
  Frequencies frequencies          = {};
  frequencies[0U]                  = D3DSTREAMSOURCE_INDEXEDDATA | kMany;
  frequencies[2U]                  = D3DSTREAMSOURCE_INSTANCEDATA | 1U;

  const D3D9InputLayout& instanced = cache.get(makeElements(), Long, frequencies, 1U << 2U);
  checker.check(&cache.get(makeElements(), Long, frequencies, 0U) == &layout, "without instances");
  checker.check(&instanced != &layout, "with instances");
  checker.check(&cache.get(makeElements(), Long, frequencies, 1U << 2U) == &instanced,
                "the same instances");

  frequencies[2U] += 1U;
  checker.check(&cache.get(makeElements(), Long, frequencies, 1U << 2U) != &instanced,
                "another divisor");

  const usize Before = cache.size();

  for (BYTE i = 2U; i < kMany; i++) {
    (void)cache.get(makeElements(i), Long, kNoInstances, 0U);
  }

  checker.check(cache.size() == Before + kMany - 2U, "each has a layout");
  checker.check(&cache.get(makeElements(), Long, kNoInstances, 0U) == &layout,
                "references stay valid");
}

/// @brief The table in front of the cache only knows the last objects
void checkRecent(test::Checker& checker) {
  constexpr dakt::array    kUsages = {SemanticUsage::kPosition};
  constexpr uint32t        kPairs  = 2'000U;

  D3D9InputLayoutCache     cache;
  const D3D9InputSignature Signature = makeSignature(kUsages);
  const D3D9InputLayout&   first     = cache.get(makeElements(), Signature, kNoInstances, 0U);
  const D3D9InputLayout&   second    = cache.get(makeElements(1U), Signature, kNoInstances, 0U);

  const uint32t            Id        = D3D9InputLayoutCache::makeObjectId();
  checker.check(Id != 0U && D3D9InputLayoutCache::makeObjectId() != Id, "numbers are unique");

  checker.check(cache.findRecent(Id, 0U, 0U) == nullptr, "nothing at first");
  cache.addRecent(Id, 0U, 0U, first);
  checker.check(cache.findRecent(Id, 0U, 0U) == &first, "the same objects");
  checker.check(cache.findRecent(Id, 1U, 0U)
                  == nullptr
                  && cache.findRecent(Id + 1U, 0U, 0U)
                  == nullptr
                  && cache.findRecent(Id, 0U, 1U)
                  == nullptr,
                "other objects, or instances");

  bool isRight = true;

  for (uint32t i = 0U; i < kPairs; i++) {
    cache.addRecent(i + 1U, i % 3U, 0U, i % 2U == 0U ? first : second);

    // Either forgotten or right
    for (uint32t k = 0U; k <= i; k++) {
      const D3D9InputLayout* pFound = cache.findRecent(k + 1U, k % 3U, 0U);
      isRight = isRight && (pFound == nullptr || pFound == (k % 2U == 0U ? &first : &second));
    }
  }

  checker.check(isRight, "never the layout of other objects");
}

auto run() -> int {
  test::Checker checker;

  checkLayout(checker);
  checkCache(checker);
  checkRecent(checker);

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
