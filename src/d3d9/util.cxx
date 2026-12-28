/// @file util.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Conversions from Direct3D 9 state to Vulkan and small state helpers
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <span>
#include <utility>

#include <com/include.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/util.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/constant_state.hxx>
#include <util/matrix.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

auto decodeMultiSampleType(D3DMULTISAMPLE_TYPE    multiSample,
                           DWORD                  multisampleQuality,
                           VkSampleCountFlagBits* sampleCount) noexcept -> HRESULT {
  // 16 is the largest entry in the D3DMULTISAMPLE_TYPE enum and the largest sample count
  // realistically supported by any hardware.
  constexpr uint32t kMaxSampleCount = 16U;
  constexpr DWORD   kMaxQuality     = 4U;

  uint32t           count           = dakt::max(static_cast<uint32t>(multiSample), 1U);

  if (multiSample == D3DMULTISAMPLE_NONMASKABLE) {
    if (multisampleQuality > kMaxQuality) {
      return D3DERR_INVALIDCALL;
    }

    count = 1U << multisampleQuality;
  }

  if (count > kMaxSampleCount) {
    return D3DERR_INVALIDCALL;
  }

  if (!dakt::has_single_bit(count)) {
    return D3DERR_NOTAVAILABLE;
  }

  if (sampleCount != nullptr) {
    *sampleCount = static_cast<VkSampleCountFlagBits>(count);
  }

  return D3D_OK;
}

auto getPackedDepthStencilFormat(D3D9Format format) noexcept -> VkFormat {
  switch (format) {
    case D3D9Format::kD15S1       : return VK_FORMAT_D16_UNORM_S8_UINT; // This should never happen!

    case D3D9Format::kD16         :
    case D3D9Format::kD16Lockable :
    case D3D9Format::kDF16        : return VK_FORMAT_D16_UNORM;

    case D3D9Format::kD24X8       :
    case D3D9Format::kDF24        : return VK_FORMAT_X8_D24_UNORM_PACK32;

    case D3D9Format::kD24X4S4     :
    case D3D9Format::kD24FS8      :
    case D3D9Format::kD24S8       :
    case D3D9Format::kINTZ        : return VK_FORMAT_D24_UNORM_S8_UINT;

    case D3D9Format::kD32         :
    case D3D9Format::kD32Lockable :
    case D3D9Format::kD32FLockable: return VK_FORMAT_D32_SFLOAT;

    case D3D9Format::kS8Lockable  : return VK_FORMAT_S8_UINT;

    default                       : return VK_FORMAT_UNDEFINED;
  }
}

auto getTransformIndex(D3DTRANSFORMSTATETYPE type) noexcept -> uint32t {
  constexpr uint32t kFirstTexture = 2U;
  constexpr uint32t kFirstWorld   = 10U;
  constexpr auto    kWorldState   = static_cast<uint32t>(worldMatrixState(0U));

  if (type == D3DTS_VIEW) {
    return 0U;
  }

  if (type == D3DTS_PROJECTION) {
    return 1U;
  }

  const auto State = static_cast<uint32t>(type);

  if (type >= D3DTS_TEXTURE0 && type <= D3DTS_TEXTURE7) {
    return kFirstTexture + (State - static_cast<uint32t>(D3DTS_TEXTURE0));
  }

  return kFirstWorld + (State - kWorldState);
}

auto convertMatrix(const D3DMATRIX* matrix) noexcept -> Matrix4 {
  return matrix != nullptr ? dakt::bit_cast<Matrix4>(*matrix) : Matrix4();
}

auto getVertexCount(D3DPRIMITIVETYPE type, UINT count) noexcept -> uint32t {
  switch (type) {
    case D3DPT_POINTLIST    : return count;
    case D3DPT_LINELIST     : return count * 2U;
    case D3DPT_LINESTRIP    : return count + 1U;
    case D3DPT_TRIANGLESTRIP:
    case D3DPT_TRIANGLEFAN  : return count + 2U;
    default                 : return count * 3U; // Triangle list
  }
}

auto decodeInputAssemblyState(D3DPRIMITIVETYPE type) noexcept -> SwvkInputAssemblyState {
  switch (type) {
    case D3DPT_POINTLIST    : return {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, false};
    case D3DPT_LINELIST     : return {VK_PRIMITIVE_TOPOLOGY_LINE_LIST, false};
    case D3DPT_LINESTRIP    : return {VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, false};
    case D3DPT_TRIANGLESTRIP: return {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false};
    case D3DPT_TRIANGLEFAN  : return {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, false};
    case D3DPT_TRIANGLELIST :
    default                 : return {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false};
  }
}

auto decodeBlendFactor(D3DBLEND blendFactor, bool isAlpha) noexcept -> VkBlendFactor {
  switch (blendFactor) {
    case D3DBLEND_ONE            : return VK_BLEND_FACTOR_ONE;
    case D3DBLEND_SRCCOLOR       : return VK_BLEND_FACTOR_SRC_COLOR;
    case D3DBLEND_INVSRCCOLOR    : return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case D3DBLEND_SRCALPHA       :
    case D3DBLEND_BOTHSRCALPHA   : return VK_BLEND_FACTOR_SRC_ALPHA;
    case D3DBLEND_INVSRCALPHA    :
    case D3DBLEND_BOTHINVSRCALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case D3DBLEND_DESTALPHA      : return VK_BLEND_FACTOR_DST_ALPHA;
    case D3DBLEND_INVDESTALPHA   : return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case D3DBLEND_DESTCOLOR      : return VK_BLEND_FACTOR_DST_COLOR;
    case D3DBLEND_INVDESTCOLOR   : return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case D3DBLEND_SRCALPHASAT    : return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case D3DBLEND_BLENDFACTOR:
      return isAlpha ? VK_BLEND_FACTOR_CONSTANT_ALPHA : VK_BLEND_FACTOR_CONSTANT_COLOR;
    case D3DBLEND_INVBLENDFACTOR:
      return isAlpha ? VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA
                     : VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case D3DBLEND_SRCCOLOR2   : return VK_BLEND_FACTOR_SRC1_COLOR;
    case D3DBLEND_INVSRCCOLOR2: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    default                   : return VK_BLEND_FACTOR_ZERO;
  }
}

auto decodeBlendOp(D3DBLENDOP blendOp) noexcept -> VkBlendOp {
  switch (blendOp) {
    case D3DBLENDOP_SUBTRACT   : return VK_BLEND_OP_SUBTRACT;
    case D3DBLENDOP_REVSUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case D3DBLENDOP_MIN        : return VK_BLEND_OP_MIN;
    case D3DBLENDOP_MAX        : return VK_BLEND_OP_MAX;
    default                    : return VK_BLEND_OP_ADD;
  }
}

auto decodeCompareOp(D3DCMPFUNC func) noexcept -> VkCompareOp {
  switch (func) {
    case D3DCMP_LESS        : return VK_COMPARE_OP_LESS;
    case D3DCMP_EQUAL       : return VK_COMPARE_OP_EQUAL;
    case D3DCMP_LESSEQUAL   : return VK_COMPARE_OP_LESS_OR_EQUAL;
    case D3DCMP_GREATER     : return VK_COMPARE_OP_GREATER;
    case D3DCMP_NOTEQUAL    : return VK_COMPARE_OP_NOT_EQUAL;
    case D3DCMP_GREATEREQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case D3DCMP_ALWAYS      : return VK_COMPARE_OP_ALWAYS;
    default                 : return VK_COMPARE_OP_NEVER;
  }
}

auto decodeStencilOp(D3DSTENCILOP op) noexcept -> VkStencilOp {
  switch (op) {
    case D3DSTENCILOP_ZERO   : return VK_STENCIL_OP_ZERO;
    case D3DSTENCILOP_REPLACE: return VK_STENCIL_OP_REPLACE;
    case D3DSTENCILOP_INCRSAT: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case D3DSTENCILOP_DECRSAT: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case D3DSTENCILOP_INVERT : return VK_STENCIL_OP_INVERT;
    case D3DSTENCILOP_INCR   : return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case D3DSTENCILOP_DECR   : return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default                  : return VK_STENCIL_OP_KEEP;
  }
}

auto decodeCullMode(D3DCULL mode) noexcept -> VkCullModeFlags {
  switch (mode) {
    case D3DCULL_CW : return VK_CULL_MODE_FRONT_BIT;
    case D3DCULL_CCW: return VK_CULL_MODE_BACK_BIT;
    default         : return VK_CULL_MODE_NONE;
  }
}

auto decodeFillMode(D3DFILLMODE mode) noexcept -> VkPolygonMode {
  switch (mode) {
    case D3DFILL_POINT    : return VK_POLYGON_MODE_POINT;
    case D3DFILL_WIREFRAME: return VK_POLYGON_MODE_LINE;
    default               : return VK_POLYGON_MODE_FILL;
  }
}

auto decodeDecltype(D3DDECLTYPE type) noexcept -> VkFormat {
  switch (type) {
    case D3DDECLTYPE_FLOAT1   : return VK_FORMAT_R32_SFLOAT;
    case D3DDECLTYPE_FLOAT2   : return VK_FORMAT_R32G32_SFLOAT;
    case D3DDECLTYPE_FLOAT3   : return VK_FORMAT_R32G32B32_SFLOAT;
    case D3DDECLTYPE_FLOAT4   : return VK_FORMAT_R32G32B32A32_SFLOAT;
    case D3DDECLTYPE_D3DCOLOR : return VK_FORMAT_B8G8R8A8_UNORM;
    case D3DDECLTYPE_UBYTE4   : return VK_FORMAT_R8G8B8A8_USCALED;
    case D3DDECLTYPE_SHORT2   : return VK_FORMAT_R16G16_SSCALED;
    case D3DDECLTYPE_SHORT4   : return VK_FORMAT_R16G16B16A16_SSCALED;
    case D3DDECLTYPE_UBYTE4N  : return VK_FORMAT_R8G8B8A8_UNORM;
    case D3DDECLTYPE_SHORT2N  : return VK_FORMAT_R16G16_SNORM;
    case D3DDECLTYPE_SHORT4N  : return VK_FORMAT_R16G16B16A16_SNORM;
    case D3DDECLTYPE_USHORT2N : return VK_FORMAT_R16G16_UNORM;
    case D3DDECLTYPE_USHORT4N : return VK_FORMAT_R16G16B16A16_UNORM;
    case D3DDECLTYPE_UDEC3    : return VK_FORMAT_A2B10G10R10_USCALED_PACK32;
    case D3DDECLTYPE_FLOAT16_2: return VK_FORMAT_R16G16_SFLOAT;
    case D3DDECLTYPE_FLOAT16_4: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case D3DDECLTYPE_DEC3N    : return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
    default                   : return VK_FORMAT_UNDEFINED;
  }
}

auto getDecltypeSize(D3DDECLTYPE type) noexcept -> uint32t {
  constexpr uint32t kDword  = 4U;
  constexpr uint32t kDword2 = 8U;
  constexpr uint32t kDword3 = 12U;
  constexpr uint32t kDword4 = 16U;

  switch (type) {
    case D3DDECLTYPE_FLOAT1:
    case D3DDECLTYPE_D3DCOLOR:
    case D3DDECLTYPE_UBYTE4:
    case D3DDECLTYPE_UBYTE4N:
    case D3DDECLTYPE_SHORT2:
    case D3DDECLTYPE_SHORT2N:
    case D3DDECLTYPE_USHORT2N:
    case D3DDECLTYPE_UDEC3:
    case D3DDECLTYPE_DEC3N:
    case D3DDECLTYPE_FLOAT16_2: return kDword;

    case D3DDECLTYPE_FLOAT2   :
    case D3DDECLTYPE_SHORT4   :
    case D3DDECLTYPE_SHORT4N  :
    case D3DDECLTYPE_USHORT4N :
    case D3DDECLTYPE_FLOAT16_4: return kDword2;

    case D3DDECLTYPE_FLOAT3   : return kDword3;
    case D3DDECLTYPE_FLOAT4   : return kDword4;

    default                   : return 0U;
  }
}

auto getDecltypeCount(D3DDECLTYPE type) noexcept -> uint32t {
  switch (type) {
    case D3DDECLTYPE_FLOAT1   : return 1U;

    case D3DDECLTYPE_FLOAT2   :
    case D3DDECLTYPE_SHORT2   :
    case D3DDECLTYPE_SHORT2N  :
    case D3DDECLTYPE_USHORT2N :
    case D3DDECLTYPE_FLOAT16_2: return 2U;

    case D3DDECLTYPE_FLOAT3   :
    case D3DDECLTYPE_UDEC3    :
    case D3DDECLTYPE_DEC3N    : return 3U;

    case D3DDECLTYPE_FLOAT4   :
    case D3DDECLTYPE_D3DCOLOR :
    case D3DDECLTYPE_UBYTE4   :
    case D3DDECLTYPE_UBYTE4N  :
    case D3DDECLTYPE_SHORT4   :
    case D3DDECLTYPE_SHORT4N  :
    case D3DDECLTYPE_USHORT4N :
    case D3DDECLTYPE_FLOAT16_4: return 4U;

    default                   : return 0U;
  }
}

void convertBox(const D3DBOX& box, VkOffset3D& offset, VkExtent3D& extent) noexcept {
  offset = {
   .x = static_cast<int32t>(box.Left),
   .y = static_cast<int32t>(box.Top),
   .z = static_cast<int32t>(box.Front),
  };
  extent = {
   .width  = box.Right - box.Left,
   .height = box.Bottom - box.Top,
   .depth  = box.Back - box.Front,
  };
}

void convertRect(const RECT& rect, VkOffset3D& offset, VkExtent3D& extent) noexcept {
  offset = {.x = rect.left, .y = rect.top, .z = 0};
  extent = {
   .width  = static_cast<uint32t>(rect.right - rect.left),
   .height = static_cast<uint32t>(rect.bottom - rect.top),
   .depth  = 1U,
  };
}

void convertRect(const RECT& rect, VkOffset2D& offset, VkExtent2D& extent) noexcept {
  offset = {.x = rect.left, .y = rect.top};
  extent = {
   .width  = static_cast<uint32t>(rect.right - rect.left),
   .height = static_cast<uint32t>(rect.bottom - rect.top),
  };
}

auto getDepthBufferRValue(VkFormat format, uint32t vendorId, bool exact, bool forceUnorm) noexcept
  -> float {
  constexpr auto kRange15 = static_cast<float>(1U << 15U);
  constexpr auto kRange16 = static_cast<float>(1U << 16U);
  constexpr auto kRange23 = static_cast<float>(1U << 23U);
  constexpr auto kRange24 = static_cast<float>(1U << 24U);

  const bool     bNvidia  = vendorId == static_cast<uint32t>(SwvkGpuVendor::kNvidia);

  switch (format) {
    case VK_FORMAT_D16_UNORM_S8_UINT:
    case VK_FORMAT_D16_UNORM        : return bNvidia && !exact ? kRange15 : kRange16;
    case VK_FORMAT_D24_UNORM_S8_UINT: return bNvidia && !exact ? kRange23 : kRange24;
    // The 32-bit float formats
    default                         : return forceUnorm ? kRange24 : kRange23;
  }
}

auto unpackColor(D3DCOLOR color) noexcept -> dakt::array<float, 4> {
  // The shifts of red, green, blue and alpha
  constexpr dakt::array<uint32t, 4> kShifts = {16U, 8U, 0U, 24U};
  constexpr uint32t                 kMask   = 0xFFU;
  constexpr float                   kMax    = 255.0F;

  dakt::array<float, 4>             result  = {};
  dakt::ranges::transform(kShifts, result.begin(), [color](uint32t shift) -> float {
    return static_cast<float>((color >> shift) & kMask) / kMax;
  });
  return result;
}

auto isBlitRegionInvalid(dakt::span<const VkOffset3D, 2> offsets, VkExtent3D extent) noexcept
  -> bool {
  const VkOffset3D& first = offsets[0];
  const VkOffset3D& last  = offsets[1];

  // Only bother checking x, y as we don't have 3D blits.
  return last.x
         < first.x
         || last.y
         < first.y
         || first.x
         < 0
         || first.y
         < 0
         || dakt::cmp_greater(last.x, extent.width)
         || dakt::cmp_greater(last.y, extent.height);
}

DAKTLIB_END_NAMESPACE_SWVK
