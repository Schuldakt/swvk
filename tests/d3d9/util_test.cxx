/// @file util_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the conversions of Direct3D 9 state to Vulkan
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <string_view>

#include <com/include.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/util.hxx>
#include <support/check.hxx>
#include <swtor-vk/constant_state.hxx>
#include <util/matrix.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief A value and what it is converted to
template <typename In, typename Out> struct Row {
    In  in  = {};
    Out out = {};
};

struct BlendFactorRow {
    D3DBLEND      in    = D3DBLEND_ZERO;
    VkBlendFactor color = VK_BLEND_FACTOR_ZERO;
    VkBlendFactor alpha = VK_BLEND_FACTOR_ZERO;
};

// The tables hold every case of the upstream switch statements

constexpr auto kBlendOps       = dakt::to_array<Row<D3DBLENDOP, VkBlendOp>>({
 {        .in = D3DBLENDOP_ADD,              .out = VK_BLEND_OP_ADD},
 {   .in = D3DBLENDOP_SUBTRACT,         .out = VK_BLEND_OP_SUBTRACT},
 {.in = D3DBLENDOP_REVSUBTRACT, .out = VK_BLEND_OP_REVERSE_SUBTRACT},
 {        .in = D3DBLENDOP_MIN,              .out = VK_BLEND_OP_MIN},
 {        .in = D3DBLENDOP_MAX,              .out = VK_BLEND_OP_MAX},
});

constexpr auto kCompareOps     = dakt::to_array<Row<D3DCMPFUNC, VkCompareOp>>({
 {       .in = D3DCMP_NEVER,            .out = VK_COMPARE_OP_NEVER},
 {        .in = D3DCMP_LESS,             .out = VK_COMPARE_OP_LESS},
 {       .in = D3DCMP_EQUAL,            .out = VK_COMPARE_OP_EQUAL},
 {   .in = D3DCMP_LESSEQUAL,    .out = VK_COMPARE_OP_LESS_OR_EQUAL},
 {     .in = D3DCMP_GREATER,          .out = VK_COMPARE_OP_GREATER},
 {    .in = D3DCMP_NOTEQUAL,        .out = VK_COMPARE_OP_NOT_EQUAL},
 {.in = D3DCMP_GREATEREQUAL, .out = VK_COMPARE_OP_GREATER_OR_EQUAL},
 {      .in = D3DCMP_ALWAYS,           .out = VK_COMPARE_OP_ALWAYS},
});

constexpr auto kStencilOps     = dakt::to_array<Row<D3DSTENCILOP, VkStencilOp>>({
 {   .in = D3DSTENCILOP_KEEP,                .out = VK_STENCIL_OP_KEEP},
 {   .in = D3DSTENCILOP_ZERO,                .out = VK_STENCIL_OP_ZERO},
 {.in = D3DSTENCILOP_REPLACE,             .out = VK_STENCIL_OP_REPLACE},
 {.in = D3DSTENCILOP_INCRSAT, .out = VK_STENCIL_OP_INCREMENT_AND_CLAMP},
 {.in = D3DSTENCILOP_DECRSAT, .out = VK_STENCIL_OP_DECREMENT_AND_CLAMP},
 { .in = D3DSTENCILOP_INVERT,              .out = VK_STENCIL_OP_INVERT},
 {   .in = D3DSTENCILOP_INCR,  .out = VK_STENCIL_OP_INCREMENT_AND_WRAP},
 {   .in = D3DSTENCILOP_DECR,  .out = VK_STENCIL_OP_DECREMENT_AND_WRAP},
});

constexpr auto kCullModes      = dakt::to_array<Row<D3DCULL, VkCullModeFlagBits>>({
 {  .in = D3DCULL_CW, .out = VK_CULL_MODE_FRONT_BIT},
 { .in = D3DCULL_CCW,  .out = VK_CULL_MODE_BACK_BIT},
 {.in = D3DCULL_NONE,      .out = VK_CULL_MODE_NONE},
});

constexpr auto kFillModes      = dakt::to_array<Row<D3DFILLMODE, VkPolygonMode>>({
 {    .in = D3DFILL_POINT, .out = VK_POLYGON_MODE_POINT},
 {.in = D3DFILL_WIREFRAME,  .out = VK_POLYGON_MODE_LINE},
 {    .in = D3DFILL_SOLID,  .out = VK_POLYGON_MODE_FILL},
});

constexpr auto kDecltypes      = dakt::to_array<Row<D3DDECLTYPE, VkFormat>>({
 {   .in = D3DDECLTYPE_FLOAT1,                 .out = VK_FORMAT_R32_SFLOAT},
 {   .in = D3DDECLTYPE_FLOAT2,              .out = VK_FORMAT_R32G32_SFLOAT},
 {   .in = D3DDECLTYPE_FLOAT3,           .out = VK_FORMAT_R32G32B32_SFLOAT},
 {   .in = D3DDECLTYPE_FLOAT4,        .out = VK_FORMAT_R32G32B32A32_SFLOAT},
 { .in = D3DDECLTYPE_D3DCOLOR,             .out = VK_FORMAT_B8G8R8A8_UNORM},
 {   .in = D3DDECLTYPE_UBYTE4,           .out = VK_FORMAT_R8G8B8A8_USCALED},
 {   .in = D3DDECLTYPE_SHORT2,             .out = VK_FORMAT_R16G16_SSCALED},
 {   .in = D3DDECLTYPE_SHORT4,       .out = VK_FORMAT_R16G16B16A16_SSCALED},
 {  .in = D3DDECLTYPE_UBYTE4N,             .out = VK_FORMAT_R8G8B8A8_UNORM},
 {  .in = D3DDECLTYPE_SHORT2N,               .out = VK_FORMAT_R16G16_SNORM},
 {  .in = D3DDECLTYPE_SHORT4N,         .out = VK_FORMAT_R16G16B16A16_SNORM},
 { .in = D3DDECLTYPE_USHORT2N,               .out = VK_FORMAT_R16G16_UNORM},
 { .in = D3DDECLTYPE_USHORT4N,         .out = VK_FORMAT_R16G16B16A16_UNORM},
 {    .in = D3DDECLTYPE_UDEC3, .out = VK_FORMAT_A2B10G10R10_USCALED_PACK32},
 {.in = D3DDECLTYPE_FLOAT16_2,              .out = VK_FORMAT_R16G16_SFLOAT},
 {.in = D3DDECLTYPE_FLOAT16_4,        .out = VK_FORMAT_R16G16B16A16_SFLOAT},
 {    .in = D3DDECLTYPE_DEC3N,   .out = VK_FORMAT_A2B10G10R10_SNORM_PACK32},
 {   .in = D3DDECLTYPE_UNUSED,                  .out = VK_FORMAT_UNDEFINED},
});

constexpr auto kDecltypeSizes  = dakt::to_array<Row<D3DDECLTYPE, uint32t>>({
 {   .in = D3DDECLTYPE_FLOAT1,  .out = 4U},
 {   .in = D3DDECLTYPE_FLOAT2,  .out = 8U},
 {   .in = D3DDECLTYPE_FLOAT3, .out = 12U},
 {   .in = D3DDECLTYPE_FLOAT4, .out = 16U},
 { .in = D3DDECLTYPE_D3DCOLOR,  .out = 4U},
 {   .in = D3DDECLTYPE_UBYTE4,  .out = 4U},
 {   .in = D3DDECLTYPE_SHORT2,  .out = 4U},
 {   .in = D3DDECLTYPE_SHORT4,  .out = 8U},
 {  .in = D3DDECLTYPE_UBYTE4N,  .out = 4U},
 {  .in = D3DDECLTYPE_SHORT2N,  .out = 4U},
 {  .in = D3DDECLTYPE_SHORT4N,  .out = 8U},
 { .in = D3DDECLTYPE_USHORT2N,  .out = 4U},
 { .in = D3DDECLTYPE_USHORT4N,  .out = 8U},
 {    .in = D3DDECLTYPE_UDEC3,  .out = 4U},
 {    .in = D3DDECLTYPE_DEC3N,  .out = 4U},
 {.in = D3DDECLTYPE_FLOAT16_2,  .out = 4U},
 {.in = D3DDECLTYPE_FLOAT16_4,  .out = 8U},
});

constexpr auto kDecltypeCounts = dakt::to_array<Row<D3DDECLTYPE, uint32t>>({
 {   .in = D3DDECLTYPE_FLOAT1, .out = 1U},
 {   .in = D3DDECLTYPE_FLOAT2, .out = 2U},
 {   .in = D3DDECLTYPE_FLOAT3, .out = 3U},
 {   .in = D3DDECLTYPE_FLOAT4, .out = 4U},
 { .in = D3DDECLTYPE_D3DCOLOR, .out = 4U},
 {   .in = D3DDECLTYPE_UBYTE4, .out = 4U},
 {   .in = D3DDECLTYPE_SHORT2, .out = 2U},
 {   .in = D3DDECLTYPE_SHORT4, .out = 4U},
 {  .in = D3DDECLTYPE_UBYTE4N, .out = 4U},
 {  .in = D3DDECLTYPE_SHORT2N, .out = 2U},
 {  .in = D3DDECLTYPE_SHORT4N, .out = 4U},
 { .in = D3DDECLTYPE_USHORT2N, .out = 2U},
 { .in = D3DDECLTYPE_USHORT4N, .out = 4U},
 {    .in = D3DDECLTYPE_UDEC3, .out = 3U},
 {    .in = D3DDECLTYPE_DEC3N, .out = 3U},
 {.in = D3DDECLTYPE_FLOAT16_2, .out = 2U},
 {.in = D3DDECLTYPE_FLOAT16_4, .out = 4U},
});

constexpr auto kBlendFactors   = dakt::to_array<BlendFactorRow>({
 {              .in = D3DBLEND_ZERO,.color = VK_BLEND_FACTOR_ZERO,.alpha = VK_BLEND_FACTOR_ZERO                                                                        },
 {               .in = D3DBLEND_ONE,       .color = VK_BLEND_FACTOR_ONE,       .alpha = VK_BLEND_FACTOR_ONE},
 {          .in = D3DBLEND_SRCCOLOR, .color = VK_BLEND_FACTOR_SRC_COLOR, .alpha = VK_BLEND_FACTOR_SRC_COLOR},
 {    .in    = D3DBLEND_INVSRCCOLOR,
  .color = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
  .alpha = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR                                                             },
 {          .in = D3DBLEND_SRCALPHA, .color = VK_BLEND_FACTOR_SRC_ALPHA, .alpha = VK_BLEND_FACTOR_SRC_ALPHA},
 {    .in    = D3DBLEND_INVSRCALPHA,
  .color = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
  .alpha = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA                                                             },
 {         .in = D3DBLEND_DESTALPHA, .color = VK_BLEND_FACTOR_DST_ALPHA, .alpha = VK_BLEND_FACTOR_DST_ALPHA},
 {   .in    = D3DBLEND_INVDESTALPHA,
  .color = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
  .alpha = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA                                                             },
 {         .in = D3DBLEND_DESTCOLOR, .color = VK_BLEND_FACTOR_DST_COLOR, .alpha = VK_BLEND_FACTOR_DST_COLOR},
 {   .in    = D3DBLEND_INVDESTCOLOR,
  .color = VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
  .alpha = VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR                                                             },
 {    .in    = D3DBLEND_SRCALPHASAT,
  .color = VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
  .alpha = VK_BLEND_FACTOR_SRC_ALPHA_SATURATE                                                              },
 {   .in    = D3DBLEND_BOTHSRCALPHA,
  .color = VK_BLEND_FACTOR_SRC_ALPHA,
  .alpha = VK_BLEND_FACTOR_SRC_ALPHA                                                                       },
 {.in    = D3DBLEND_BOTHINVSRCALPHA,
  .color = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
  .alpha = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA                                                             },
 {    .in    = D3DBLEND_BLENDFACTOR,
  .color = VK_BLEND_FACTOR_CONSTANT_COLOR,
  .alpha = VK_BLEND_FACTOR_CONSTANT_ALPHA                                                                  },
 { .in    = D3DBLEND_INVBLENDFACTOR,
  .color = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
  .alpha = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA                                                        },
 {      .in    = D3DBLEND_SRCCOLOR2,
  .color = VK_BLEND_FACTOR_SRC1_COLOR,
  .alpha = VK_BLEND_FACTOR_SRC1_COLOR                                                                      },
 {   .in    = D3DBLEND_INVSRCCOLOR2,
  .color = VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,
  .alpha = VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR                                                            },
});

/// @brief Checks a conversion on every value from 0 to 63 and on a large one
/// @param convert The conversion
/// @param rows The values it knows
/// @param fallback The result for every other value
template <typename In, typename Out, usize Count, typename Fn>
void checkConversion(test::Checker&                          checker,
                     const Fn&                               convert,
                     const dakt::array<Row<In, Out>, Count>& rows,
                     Out                                     fallback,
                     dakt::string_view                       what) {
  constexpr uint32t kValues     = 64U;
  constexpr uint32t kLargeValue = 0x7FFF'FFFFU;

  const auto        Check       = [&](uint32t value) -> void {
    const auto Value    = dakt::bit_cast<In>(value);
    Out        expected = fallback;

    for (const auto& row : rows) {
      if (row.in == Value) {
        expected = row.out;
      }
    }

    checker.check(convert(Value) == expected, what);
  };

  for (uint32t value = 0U; value < kValues; value++) {
    Check(value);
  }

  Check(kLargeValue);
}

void checkConversions(test::Checker& checker) {
  checkConversion(checker, &decodeBlendOp, kBlendOps, VK_BLEND_OP_ADD, "blend operation");
  checkConversion(checker, &decodeCompareOp, kCompareOps, VK_COMPARE_OP_NEVER, "comparison");
  checkConversion(checker, &decodeStencilOp, kStencilOps, VK_STENCIL_OP_KEEP, "stencil operation");
  checkConversion(checker, &decodeFillMode, kFillModes, VK_POLYGON_MODE_FILL, "fill mode");
  checkConversion(checker, &decodeDecltype, kDecltypes, VK_FORMAT_UNDEFINED, "element format");
  checkConversion(checker, &getDecltypeSize, kDecltypeSizes, 0U, "element size");
  checkConversion(checker, &getDecltypeCount, kDecltypeCounts, 0U, "element component count");
  checkConversion(
    checker,
    [](D3DCULL mode) -> VkCullModeFlagBits {
      return static_cast<VkCullModeFlagBits>(decodeCullMode(mode));
    },
    kCullModes,
    VK_CULL_MODE_NONE,
    "cull mode");

  // Transcribed from the lookup table in DecodeAddressMode
  constexpr auto kAddressModes = dakt::to_array<Row<D3DTEXTUREADDRESS, VkSamplerAddressMode>>({
   {      .in = D3DTADDRESS_WRAP,               .out = VK_SAMPLER_ADDRESS_MODE_REPEAT},
   {    .in = D3DTADDRESS_MIRROR,      .out = VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT},
   {     .in = D3DTADDRESS_CLAMP,        .out = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE},
   {    .in = D3DTADDRESS_BORDER,      .out = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER},
   {.in = D3DTADDRESS_MIRRORONCE, .out = VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE},
  });
  checkConversion(
    checker, &decodeAddressMode, kAddressModes, VK_SAMPLER_ADDRESS_MODE_REPEAT, "address mode");

  for (const BlendFactorRow& row : kBlendFactors) {
    checker.check(decodeBlendFactor(row.in, false) == row.color, "color blend factor");
    checker.check(decodeBlendFactor(row.in, true) == row.alpha, "alpha blend factor");
  }
  checker.check(decodeBlendFactor(dakt::bit_cast<D3DBLEND>(0U), false) == VK_BLEND_FACTOR_ZERO,
                "unknown blend factor");

  checker.check(decodeFilter(D3DTEXF_NONE)
                  == VK_FILTER_NEAREST
                  && decodeFilter(D3DTEXF_POINT)
                  == VK_FILTER_NEAREST
                  && decodeFilter(D3DTEXF_LINEAR)
                  == VK_FILTER_LINEAR
                  && decodeFilter(D3DTEXF_ANISOTROPIC)
                  == VK_FILTER_LINEAR,
                "filter");
  checker.check(decodeMipFilter(D3DTEXF_NONE)
                  == VK_SAMPLER_MIPMAP_MODE_NEAREST
                  && decodeMipFilter(D3DTEXF_POINT)
                  == VK_SAMPLER_MIPMAP_MODE_NEAREST
                  && decodeMipFilter(D3DTEXF_LINEAR)
                  == VK_SAMPLER_MIPMAP_MODE_LINEAR,
                "mip filter");
  checker.check(decodeIndexType(D3D9Format::kIndex16)
                  == VK_INDEX_TYPE_UINT16
                  && decodeIndexType(D3D9Format::kIndex32)
                  == VK_INDEX_TYPE_UINT32,
                "index type");
  checker.check(getShaderStage(D3D9ShaderType::kVertexShader)
                  == VK_SHADER_STAGE_VERTEX_BIT
                  && getShaderStage(D3D9ShaderType::kPixelShader)
                  == VK_SHADER_STAGE_FRAGMENT_BIT,
                "shader stage");
}

void checkVertexCount(test::Checker& checker) {
  constexpr UINT kPrimitives = 10U;

  checker.check(getVertexCount(D3DPT_POINTLIST, kPrimitives) == kPrimitives, "points");
  checker.check(getVertexCount(D3DPT_LINELIST, kPrimitives) == 2U * kPrimitives, "lines");
  checker.check(getVertexCount(D3DPT_LINESTRIP, kPrimitives) == kPrimitives + 1U, "line strip");
  checker.check(getVertexCount(D3DPT_TRIANGLELIST, kPrimitives) == 3U * kPrimitives, "triangles");
  checker.check(getVertexCount(D3DPT_TRIANGLESTRIP, kPrimitives)
                  == kPrimitives
                  + 2U
                  && getVertexCount(D3DPT_TRIANGLEFAN, kPrimitives)
                  == kPrimitives
                  + 2U,
                "triangle strip and fan");
  checker.check(
    getVertexCount(dakt::bit_cast<D3DPRIMITIVETYPE>(0U), kPrimitives) == 3U * kPrimitives,
    "unknown primitive type");
}

void checkInputAssembly(test::Checker& checker) {
  const auto Check = [&checker](D3DPRIMITIVETYPE type, VkPrimitiveTopology topology) -> void {
    const SwvkInputAssemblyState State = decodeInputAssemblyState(type);
    checker.check(State.primitiveTopology()
                    == topology
                    && !State.primitiveRestart()
                    && State.patchVertexCount()
                    == 0U,
                  "input assembly state");
  };

  Check(D3DPT_POINTLIST, VK_PRIMITIVE_TOPOLOGY_POINT_LIST);
  Check(D3DPT_LINELIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST);
  Check(D3DPT_LINESTRIP, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP);
  Check(D3DPT_TRIANGLELIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
  Check(D3DPT_TRIANGLESTRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP);
  Check(D3DPT_TRIANGLEFAN, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN);
  Check(dakt::bit_cast<D3DPRIMITIVETYPE>(0U), VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
}

void checkMultiSample(test::Checker& checker) {
  constexpr uint32t kMaxSamples  = 16U;
  constexpr DWORD   kMaxQuality  = 4U;
  constexpr DWORD   kHugeQuality = 32U;

  for (uint32t samples = 0U; samples <= kMaxSamples; samples++) {
    const auto            Type  = dakt::bit_cast<D3DMULTISAMPLE_TYPE>(samples);
    VkSampleCountFlagBits count = VK_SAMPLE_COUNT_FLAG_BITS_MAX_ENUM;

    // The type is the number of samples, except for the one that takes it from the quality level
    if (samples == 0U || (Type != D3DMULTISAMPLE_NONMASKABLE && dakt::has_single_bit(samples))) {
      checker.check(decodeMultiSampleType(Type, 0U, &count)
                      == D3D_OK
                      && static_cast<uint32t>(count)
                      == dakt::max(samples, 1U),
                    "power of two");
    } else if (Type != D3DMULTISAMPLE_NONMASKABLE) {
      checker.check(decodeMultiSampleType(Type, 0U, &count)
                      == D3DERR_NOTAVAILABLE
                      && count
                      == VK_SAMPLE_COUNT_FLAG_BITS_MAX_ENUM,
                    "not a power of two");
    }
  }

  for (DWORD quality = 0U; quality <= kMaxQuality; quality++) {
    VkSampleCountFlagBits count = VK_SAMPLE_COUNT_FLAG_BITS_MAX_ENUM;
    checker.check(decodeMultiSampleType(D3DMULTISAMPLE_NONMASKABLE, quality, &count)
                    == D3D_OK
                    && static_cast<uint32t>(count)
                    == 1U
                    << quality,
                  "sample count from the quality level");
  }

  checker.check(decodeMultiSampleType(D3DMULTISAMPLE_4_SAMPLES, 0U, nullptr) == D3D_OK,
                "the sample count is optional");
  checker.check(
    decodeMultiSampleType(D3DMULTISAMPLE_NONMASKABLE, kMaxQuality + 1U, nullptr)
      == D3DERR_INVALIDCALL
      && decodeMultiSampleType(D3DMULTISAMPLE_NONMASKABLE, kHugeQuality, nullptr)
      == D3DERR_INVALIDCALL
      && decodeMultiSampleType(dakt::bit_cast<D3DMULTISAMPLE_TYPE>(kMaxSamples + 1U), 0U, nullptr)
      == D3DERR_INVALIDCALL,
    "too many samples");
}

void checkSamplers(test::Checker& checker) {
  // Pixel shader samplers 0 to 15, displacement map 256, vertex shader samplers 257 to 260
  constexpr DWORD kFirstInvalid = 16U;
  constexpr DWORD kDisplacement = 256U;
  constexpr DWORD kLast         = 260U;
  constexpr DWORD kEnd          = 300U;

  for (DWORD sampler = 0U; sampler < kEnd; sampler++) {
    const bool bValid = sampler < kFirstInvalid || (sampler >= kDisplacement && sampler <= kLast);
    checker.check(isInvalidSampler(sampler) != bValid, "valid samplers");

    if (bValid) {
      const DWORD dwSlot = remapSamplerState(sampler);
      checker.check(
        dwSlot
          == (sampler < kFirstInvalid ? sampler : sampler - kDisplacement + kFirstInvalid)
          && dwSlot
          < caps::kMaxTextures,
        "sampler slot");
      checker.check(isVsSampler(dwSlot)
                      == (sampler > kDisplacement)
                      && isPsSampler(dwSlot)
                      == (sampler <= kDisplacement),
                    "stage of a sampler");
    }
  }
}

void checkTransforms(test::Checker& checker) {
  constexpr uint32t kFirstWorld  = 10U;
  constexpr uint32t kLastWorld   = 265U;
  constexpr uint32t kLastTexture = 9U;
  constexpr uint32t kLastMatrix  = 255U;

  checker.check(getTransformIndex(D3DTS_VIEW) == 0U && getTransformIndex(D3DTS_PROJECTION) == 1U,
                "view and projection");
  checker.check(
    getTransformIndex(D3DTS_TEXTURE0) == 2U && getTransformIndex(D3DTS_TEXTURE7) == kLastTexture,
    "texture transforms");
  checker.check(getTransformIndex(worldMatrixState(0U))
                  == kFirstWorld
                  && getTransformIndex(worldMatrixState(kLastMatrix))
                  == kLastWorld
                  && kLastWorld
                  + 1U
                  == caps::kMaxTransforms,
                "world matrices");

  // Every element is its row and column, 11 to 44
  constexpr dakt::array<float, 16> kElements = {
   11.0F,
   12.0F,
   13.0F,
   14.0F,
   21.0F,
   22.0F,
   23.0F,
   24.0F,
   31.0F,
   32.0F,
   33.0F,
   34.0F,
   41.0F,
   42.0F,
   43.0F,
   44.0F,
  };
  const auto    Source    = dakt::bit_cast<D3DMATRIX>(kElements);
  const Matrix4 Converted = convertMatrix(&Source);

  checker.check(Converted[0][1] == kElements[1] && Converted[1][0] == kElements[4],
                "rows become vectors");
  checker.check(dakt::bit_cast<dakt::array<float, kElements.size()>>(Converted) == kElements,
                "matrix elements");
  checker.check(convertMatrix(nullptr) == Matrix4(), "no matrix is the identity");
}

void checkGeometry(test::Checker& checker) {
  constexpr D3DBOX kBox = {
   .Left = 1U, .Top = 2U, .Right = 11U, .Bottom = 22U, .Front = 3U, .Back = 33U};
  constexpr RECT       kRect      = {.left = 1, .top = 2, .right = 11, .bottom = 22};
  constexpr VkExtent3D kBoxExtent = {.width = 10U, .height = 20U, .depth = 30U};

  VkOffset3D           offset     = {};
  VkExtent3D           extent     = {};

  convertBox(kBox, offset, extent);
  checker.check(offset.x == 1 && offset.y == 2 && offset.z == 3, "box offset");
  checker.check(extent.width
                  == kBoxExtent.width
                  && extent.height
                  == kBoxExtent.height
                  && extent.depth
                  == kBoxExtent.depth,
                "box extent");

  convertRect(kRect, offset, extent);
  checker.check(offset.x == 1 && offset.y == 2 && offset.z == 0, "rectangle offset");
  checker.check(
    extent.width == kBoxExtent.width && extent.height == kBoxExtent.height && extent.depth == 1U,
    "rectangle extent");

  VkOffset2D offset2 = {};
  VkExtent2D extent2 = {};
  convertRect(kRect, offset2, extent2);
  checker.check(offset2.x
                  == 1
                  && offset2.y
                  == 2
                  && extent2.width
                  == kBoxExtent.width
                  && extent2.height
                  == kBoxExtent.height,
                "2D rectangle");

  const auto Invalid = [kBoxExtent](VkOffset3D first, VkOffset3D last) -> bool {
    return isBlitRegionInvalid(dakt::array{first, last}, kBoxExtent);
  };

  constexpr VkOffset3D kOrigin = {.x = 0, .y = 0, .z = 0};
  constexpr VkOffset3D kCorner = {.x = 10, .y = 20, .z = 1};
  constexpr VkOffset3D kInside = {.x = 4, .y = 4, .z = 0};

  checker.check(!Invalid(kOrigin, kCorner) && !Invalid(kInside, kInside), "valid blit regions");
  checker.check(Invalid(kInside, {.x = 3, .y = 4, .z = 0})
                  && Invalid(kInside, {.x = 4, .y = 3, .z = 0}),
                "inverted blit regions");
  checker.check(Invalid({.x = -1, .y = 0, .z = 0}, kInside)
                  && Invalid({.x = 0, .y = -1, .z = 0}, kInside)
                  && Invalid({.x = -2, .y = -2, .z = 0}, {.x = -1, .y = -1, .z = 0}),
                "blit regions with negative offsets");
  checker.check(Invalid(kOrigin, {.x = kCorner.x + 1, .y = 1, .z = 0})
                  && Invalid(kOrigin, {.x = 1, .y = kCorner.y + 1, .z = 0}),
                "blit regions outside the image");
}

void checkFormats(test::Checker& checker) {
  using enum D3D9Format;

  constexpr auto kPacked = dakt::to_array<Row<D3D9Format, VkFormat>>({
   {       .in = kD15S1,   .out = VK_FORMAT_D16_UNORM_S8_UINT},
   {         .in = kD16,           .out = VK_FORMAT_D16_UNORM},
   { .in = kD16Lockable,           .out = VK_FORMAT_D16_UNORM},
   {        .in = kDF16,           .out = VK_FORMAT_D16_UNORM},
   {       .in = kD24X8, .out = VK_FORMAT_X8_D24_UNORM_PACK32},
   {        .in = kDF24, .out = VK_FORMAT_X8_D24_UNORM_PACK32},
   {     .in = kD24X4S4,   .out = VK_FORMAT_D24_UNORM_S8_UINT},
   {      .in = kD24FS8,   .out = VK_FORMAT_D24_UNORM_S8_UINT},
   {       .in = kD24S8,   .out = VK_FORMAT_D24_UNORM_S8_UINT},
   {        .in = kINTZ,   .out = VK_FORMAT_D24_UNORM_S8_UINT},
   {         .in = kD32,          .out = VK_FORMAT_D32_SFLOAT},
   { .in = kD32Lockable,          .out = VK_FORMAT_D32_SFLOAT},
   {.in = kD32FLockable,          .out = VK_FORMAT_D32_SFLOAT},
   {  .in = kS8Lockable,             .out = VK_FORMAT_S8_UINT},
   {    .in = kA8R8G8B8,           .out = VK_FORMAT_UNDEFINED},
  });

  for (const auto& row : kPacked) {
    checker.check(getPackedDepthStencilFormat(row.in) == row.out, "packed depth-stencil format");
  }

  checker.check(pickSrgb(VK_FORMAT_R8_UNORM, VK_FORMAT_R8_SRGB, true)
                  == VK_FORMAT_R8_SRGB
                  && pickSrgb(VK_FORMAT_R8_UNORM, VK_FORMAT_R8_SRGB, false)
                  == VK_FORMAT_R8_UNORM,
                "pickSrgb");

  checker.check(areFormatsSimilar(kD16, kD16)
                  && areFormatsSimilar(kA8B8G8R8, kX8B8G8R8)
                  && areFormatsSimilar(kA8R8G8B8, kX8R8G8B8)
                  && areFormatsSimilar(kA1R5G5B5, kX1R5G5B5)
                  && areFormatsSimilar(kA4R4G4B4, kX4R4G4B4),
                "similar formats");
  checker.check(!areFormatsSimilar(kX8R8G8B8, kA8R8G8B8)
                  && !areFormatsSimilar(kA8R8G8B8, kX8B8G8R8)
                  && !areFormatsSimilar(kD16, kL16),
                "formats that need a conversion");

  constexpr float   kTwo15       = 32'768.0F;
  constexpr float   kTwo16       = 65'536.0F;
  constexpr float   kTwo23       = 8'388'608.0F;
  constexpr float   kTwo24       = 16'777'216.0F;
  constexpr uint32t kNvidia      = 0x10DEU;
  constexpr uint32t kOtherVendor = 0x1002U;

  checker.check(getDepthBufferRValue(VK_FORMAT_D16_UNORM, kNvidia, false, false)
                  == kTwo15
                  && getDepthBufferRValue(VK_FORMAT_D16_UNORM, kNvidia, true, false)
                  == kTwo16
                  && getDepthBufferRValue(VK_FORMAT_D16_UNORM_S8_UINT, kOtherVendor, false, false)
                  == kTwo16,
                "depth bias factor of 16-bit formats");
  checker.check(getDepthBufferRValue(VK_FORMAT_D24_UNORM_S8_UINT, kNvidia, false, false)
                  == kTwo23
                  && getDepthBufferRValue(VK_FORMAT_D24_UNORM_S8_UINT, kNvidia, true, false)
                  == kTwo24
                  && getDepthBufferRValue(VK_FORMAT_D24_UNORM_S8_UINT, kOtherVendor, false, false)
                  == kTwo24,
                "depth bias factor of 24-bit formats");
  checker.check(getDepthBufferRValue(VK_FORMAT_D32_SFLOAT, kNvidia, false, false)
                  == kTwo23
                  && getDepthBufferRValue(VK_FORMAT_D32_SFLOAT_S8_UINT, kOtherVendor, true, true)
                  == kTwo24,
                "depth bias factor of float formats");
}

void checkState(test::Checker& checker) {
  D3D9BlendState state = {.src = D3DBLEND_BOTHSRCALPHA, .dst = D3DBLEND_ONE};
  fixupBlendState(state);
  checker.check(state.src == D3DBLEND_SRCALPHA && state.dst == D3DBLEND_INVSRCALPHA,
                "BOTHSRCALPHA sets both factors");

  state = {.src = D3DBLEND_BOTHINVSRCALPHA, .dst = D3DBLEND_ONE};
  fixupBlendState(state);
  checker.check(state.src == D3DBLEND_INVSRCALPHA && state.dst == D3DBLEND_SRCALPHA,
                "BOTHINVSRCALPHA sets both factors");

  state = {.src = D3DBLEND_ONE, .dst = D3DBLEND_BOTHSRCALPHA};
  fixupBlendState(state);
  checker.check(state.src == D3DBLEND_ONE && state.dst == D3DBLEND_BOTHSRCALPHA,
                "other source factors are left alone");

  checker.check(colorWriteIndex(0U)
                  == D3DRS_COLORWRITEENABLE
                  && colorWriteIndex(1U)
                  == D3DRS_COLORWRITEENABLE1
                  && colorWriteIndex(2U)
                  == D3DRS_COLORWRITEENABLE2
                  && colorWriteIndex(3U)
                  == D3DRS_COLORWRITEENABLE3,
                "color write states");

  checker.check(isPoolManaged(D3DPOOL_MANAGED)
                  && isPoolManaged(kD3DPoolManagedEx)
                  && !isPoolManaged(D3DPOOL_DEFAULT)
                  && !isPoolManaged(D3DPOOL_SYSTEMMEM)
                  && !isPoolManaged(D3DPOOL_SCRATCH),
                "managed pools");

  using enum D3D9TextureStageStateType;

  constexpr auto kStates =
    dakt::to_array<Row<D3DTEXTURESTAGESTATETYPE, D3D9TextureStageStateType>>({
     {              .in = D3DTSS_COLOROP,               .out = kColorOp},
     {            .in = D3DTSS_COLORARG1,             .out = kColorArg1},
     {            .in = D3DTSS_COLORARG2,             .out = kColorArg2},
     {              .in = D3DTSS_ALPHAOP,               .out = kAlphaOp},
     {            .in = D3DTSS_ALPHAARG1,             .out = kAlphaArg1},
     {            .in = D3DTSS_ALPHAARG2,             .out = kAlphaArg2},
     {         .in = D3DTSS_BUMPENVMAT00,          .out = kBumpEnvMat00},
     {         .in = D3DTSS_BUMPENVMAT01,          .out = kBumpEnvMat01},
     {         .in = D3DTSS_BUMPENVMAT10,          .out = kBumpEnvMat10},
     {         .in = D3DTSS_BUMPENVMAT11,          .out = kBumpEnvMat11},
     {        .in = D3DTSS_TEXCOORDINDEX,         .out = kTexCoordIndex},
     {        .in = D3DTSS_BUMPENVLSCALE,         .out = kBumpEnvLScale},
     {       .in = D3DTSS_BUMPENVLOFFSET,        .out = kBumpEnvLOffset},
     {.in = D3DTSS_TEXTURETRANSFORMFLAGS, .out = kTextureTransformFlags},
     {            .in = D3DTSS_COLORARG0,             .out = kColorArg0},
     {            .in = D3DTSS_ALPHAARG0,             .out = kAlphaArg0},
     {            .in = D3DTSS_RESULTARG,             .out = kResultArg},
     {             .in = D3DTSS_CONSTANT,              .out = kConstant},
  });

  for (const auto& row : kStates) {
    checker.check(remapTextureStageStateType(row.in) == row.out, "texture stage state");
  }
}

/// @brief Checks that a value equals its copy, and that changing any member makes it different
/// @param changes Functions that change one member each
template <typename T, typename... Fn>
void checkEquality(test::Checker& checker, const T& value, const Fn&... changes) {
  const T Copy = value;
  checker.check(value == Copy, "equal structures");

  const auto Differs = [&value](const auto& change) -> bool {
    T other = value;
    change(other);
    return other != value;
  };
  checker.check((Differs(changes) && ...), "every member is compared");
}

void checkOperators(test::Checker& checker) {
  checkEquality(
    checker,
    D3DVIEWPORT9{.X = 1U, .Y = 2U, .Width = 3U, .Height = 4U, .MinZ = 0.0F, .MaxZ = 1.0F},
    [](D3DVIEWPORT9& v) -> void { v.X++; },
    [](D3DVIEWPORT9& v) -> void { v.Y++; },
    [](D3DVIEWPORT9& v) -> void { v.Width++; },
    [](D3DVIEWPORT9& v) -> void { v.Height++; },
    [](D3DVIEWPORT9& v) -> void { v.MinZ = 1.0F; },
    [](D3DVIEWPORT9& v) -> void { v.MaxZ = 0.0F; });
  checkEquality(
    checker,
    RECT{.left = 1, .top = 2, .right = 3, .bottom = 4},
    [](RECT& r) -> void { r.left++; },
    [](RECT& r) -> void { r.top++; },
    [](RECT& r) -> void { r.right++; },
    [](RECT& r) -> void { r.bottom++; });
  checkEquality(
    checker,
    POINT{.x = 1, .y = 2},
    [](POINT& p) -> void { p.x++; },
    [](POINT& p) -> void { p.y++; });
  checkEquality(
    checker,
    D3DDISPLAYMODEEX{.Size             = sizeof(D3DDISPLAYMODEEX),
                     .Width            = 1U,
                     .Height           = 2U,
                     .RefreshRate      = 3U,
                     .Format           = D3DFMT_X8R8G8B8,
                     .ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE},
    [](D3DDISPLAYMODEEX& m) -> void { m.Size++; },
    [](D3DDISPLAYMODEEX& m) -> void { m.Width++; },
    [](D3DDISPLAYMODEEX& m) -> void { m.Height++; },
    [](D3DDISPLAYMODEEX& m) -> void { m.RefreshRate++; },
    [](D3DDISPLAYMODEEX& m) -> void { m.Format = D3DFMT_A8R8G8B8; },
    [](D3DDISPLAYMODEEX& m) -> void { m.ScanLineOrdering = D3DSCANLINEORDERING_INTERLACED; });
}

auto run() -> int {
  test::Checker checker;

  checkConversions(checker);
  checkVertexCount(checker);
  checkInputAssembly(checker);
  checkMultiSample(checker);
  checkSamplers(checker);
  checkTransforms(checker);
  checkGeometry(checker);
  checkFormats(checker);
  checkState(checker);
  checkOperators(checker);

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
