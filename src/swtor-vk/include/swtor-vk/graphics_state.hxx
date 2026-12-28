/// @file graphics_state.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Packed pipeline state that identifies a pipeline variant
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_GRAPHICS_STATE_HXX
#define SWVK_SWTOR_VK_GRAPHICS_STATE_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>

#include <swtor-vk/format.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/util.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Packed input assembly state
///
/// Stores the primitive topology and primitive restart info.
class SwvkIaInfo {

  public:
    constexpr SwvkIaInfo() noexcept = default;

    constexpr SwvkIaInfo(VkPrimitiveTopology primitiveTopology,
                         VkBool32            primitiveRestart,
                         uint32t             patchVertexCount) noexcept
        : m_primitive_topology(static_cast<uint16t>(primitiveTopology))
        , m_primitive_restart(static_cast<uint16t>(primitiveRestart))
        , m_patch_vertex_count(static_cast<uint16t>(patchVertexCount)) {}

    [[nodiscard]] constexpr auto primitiveTopology() const noexcept -> VkPrimitiveTopology {
      return m_primitive_topology <= VK_PRIMITIVE_TOPOLOGY_PATCH_LIST
               ? static_cast<VkPrimitiveTopology>(m_primitive_topology)
               : VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    }

    [[nodiscard]] constexpr auto primitiveRestart() const noexcept -> VkBool32 {
      return m_primitive_restart;
    }

    [[nodiscard]] constexpr auto patchVertexCount() const noexcept -> uint32t {
      return m_patch_vertex_count;
    }

  private:
    uint16t                  m_primitive_topology : 4 = 0U;
    uint16t                  m_primitive_restart  : 1 = 0U;
    uint16t                  m_patch_vertex_count : 6 = 0U;
    [[maybe_unused]] uint16t m_reserved           : 5 = 0U;
};

/// @brief Packed input layout metadata
///
/// Stores the number of vertex attributes and bindings in one byte each.
class SwvkIlInfo {

  public:
    constexpr SwvkIlInfo() noexcept = default;

    constexpr SwvkIlInfo(uint32t attributeCount, uint32t bindingCount) noexcept
        : m_attribute_count(static_cast<uint8t>(attributeCount))
        , m_binding_count(static_cast<uint8t>(bindingCount)) {}

    [[nodiscard]] constexpr auto attributeCount() const noexcept -> uint32t {
      return m_attribute_count;
    }

    [[nodiscard]] constexpr auto bindingCount() const noexcept -> uint32t {
      return m_binding_count;
    }

  private:
    uint8t m_attribute_count = 0U;
    uint8t m_binding_count   = 0U;
};

/// @brief Packed vertex attribute
///
/// Stores a vertex attribute description. Assumes that all vertex formats have numerical
/// values of 127 or less (i.e. fit into 7 bits).
class SwvkIlAttribute {

  public:
    constexpr SwvkIlAttribute() noexcept = default;

    constexpr SwvkIlAttribute(uint32t  location,
                              uint32t  binding,
                              VkFormat format,
                              uint32t  offset) noexcept
        : m_location(location)
        , m_binding(binding)
        , m_format(static_cast<uint32t>(format))
        , m_offset(offset) {}

    [[nodiscard]] constexpr auto location() const noexcept -> uint32t { return m_location; }

    [[nodiscard]] constexpr auto binding() const noexcept -> uint32t { return m_binding; }

    [[nodiscard]] constexpr auto format() const noexcept -> VkFormat {
      return static_cast<VkFormat>(m_format);
    }

    [[nodiscard]] constexpr auto offset() const noexcept -> uint32t { return m_offset; }

    [[nodiscard]] constexpr auto description() const noexcept -> VkVertexInputAttributeDescription {
      return {
       .location = m_location,
       .binding  = m_binding,
       .format   = static_cast<VkFormat>(m_format),
       .offset   = m_offset,
      };
    }

  private:
    uint32t                  m_location : 5  = 0U;
    uint32t                  m_binding  : 5  = 0U;
    uint32t                  m_format   : 7  = 0U;
    uint32t                  m_offset   : 11 = 0U;
    [[maybe_unused]] uint32t m_reserved : 4  = 0U;
};

/// @brief Packed vertex binding
///
/// Stores a vertex binding description, including the 32-bit divisor.
class SwvkIlBinding {

  public:
    constexpr SwvkIlBinding() noexcept = default;

    /// @param divisor Instance rate divisor. A divisor that does not fit into 14 bits becomes 0.
    constexpr SwvkIlBinding(uint32t           binding,
                            uint32t           stride,
                            VkVertexInputRate inputRate,
                            uint32t           divisor) noexcept
        : m_binding(binding)
        , m_stride(stride)
        , m_input_rate(static_cast<uint32t>(inputRate))
        , m_divisor(divisor < (1U << kDivisorBits) ? divisor : 0U) {}

    [[nodiscard]] constexpr auto binding() const noexcept -> uint32t { return m_binding; }

    [[nodiscard]] constexpr auto stride() const noexcept -> uint32t { return m_stride; }

    [[nodiscard]] constexpr auto inputRate() const noexcept -> VkVertexInputRate {
      return static_cast<VkVertexInputRate>(m_input_rate);
    }

    [[nodiscard]] constexpr auto divisor() const noexcept -> uint32t { return m_divisor; }

    [[nodiscard]] constexpr auto description() const noexcept -> VkVertexInputBindingDescription {
      return {
       .binding   = m_binding,
       .stride    = m_stride,
       .inputRate = static_cast<VkVertexInputRate>(m_input_rate),
      };
    }

    constexpr void setStride(uint32t stride) noexcept { m_stride = stride; }

  private:
    static constexpr uint32t kDivisorBits      = 14U;

    uint32t                  m_binding    : 5  = 0U;
    uint32t                  m_stride     : 12 = 0U;
    uint32t                  m_input_rate : 1  = 0U;
    uint32t                  m_divisor    : 14 = 0U;
};

/// @brief Packed rasterizer state
///
/// Stores a bunch of flags and parameters related to rasterization in four bytes.
class SwvkRsInfo {

  public:
    constexpr SwvkRsInfo() noexcept = default;

    constexpr SwvkRsInfo(VkBool32                           depthClipEnable,
                         VkPolygonMode                      polygonMode,
                         VkSampleCountFlags                 sampleCount,
                         VkConservativeRasterizationModeEXT conservativeMode,
                         VkBool32                           flatShading,
                         VkLineRasterizationModeEXT         lineMode) noexcept
        : m_depth_clip_enable(static_cast<uint16t>(depthClipEnable))
        , m_polygon_mode(static_cast<uint16t>(polygonMode))
        , m_sample_count(static_cast<uint16t>(sampleCount))
        , m_conservative_mode(static_cast<uint16t>(conservativeMode))
        , m_flat_shading(static_cast<uint16t>(flatShading))
        , m_line_mode(static_cast<uint16t>(lineMode)) {}

    [[nodiscard]] constexpr auto depthClipEnable() const noexcept -> VkBool32 {
      return m_depth_clip_enable;
    }

    [[nodiscard]] constexpr auto polygonMode() const noexcept -> VkPolygonMode {
      return static_cast<VkPolygonMode>(m_polygon_mode);
    }

    [[nodiscard]] constexpr auto sampleCount() const noexcept -> VkSampleCountFlags {
      return m_sample_count;
    }

    [[nodiscard]] constexpr auto conservativeMode() const noexcept
      -> VkConservativeRasterizationModeEXT {
      return static_cast<VkConservativeRasterizationModeEXT>(m_conservative_mode);
    }

    [[nodiscard]] constexpr auto flatShading() const noexcept -> VkBool32 { return m_flat_shading; }

    [[nodiscard]] constexpr auto lineMode() const noexcept -> VkLineRasterizationModeEXT {
      return static_cast<VkLineRasterizationModeEXT>(m_line_mode);
    }

    [[nodiscard]] constexpr auto eq(const SwvkRsInfo& other) const noexcept -> bool {
      return dakt::bit_cast<uint16t>(*this) == dakt::bit_cast<uint16t>(other);
    }

  private:
    uint16t                  m_depth_clip_enable : 1 = 0U;
    uint16t                  m_polygon_mode      : 2 = 0U;
    uint16t                  m_sample_count      : 5 = 0U;
    uint16t                  m_conservative_mode : 2 = 0U;
    uint16t                  m_flat_shading      : 1 = 0U;
    uint16t                  m_line_mode         : 2 = 0U;
    [[maybe_unused]] uint16t m_reserved          : 3 = 0U;
};

/// @brief Packed multisample info
///
/// Stores the sample mask, sample count override and alpha-to-coverage state in four bytes.
class SwvkMsInfo {

  public:
    constexpr SwvkMsInfo() noexcept = default;

    constexpr SwvkMsInfo(VkSampleCountFlags sampleCount,
                         uint32t            sampleMask,
                         VkBool32           enableAlphaToCoverage) noexcept
        : m_sample_count(static_cast<uint16t>(sampleCount))
        , m_enable_alpha_to_coverage(static_cast<uint16t>(enableAlphaToCoverage))
        , m_sample_mask(static_cast<uint16t>(sampleMask)) {}

    [[nodiscard]] constexpr auto sampleCount() const noexcept -> VkSampleCountFlags {
      return m_sample_count;
    }

    [[nodiscard]] constexpr auto sampleMask() const noexcept -> uint32t { return m_sample_mask; }

    [[nodiscard]] constexpr auto enableAlphaToCoverage() const noexcept -> VkBool32 {
      return m_enable_alpha_to_coverage;
    }

    constexpr void setSampleCount(VkSampleCountFlags sampleCount) noexcept {
      m_sample_count = static_cast<uint16t>(sampleCount);
    }

  private:
    uint16t                  m_sample_count             : 5  = 0U;
    uint16t                  m_enable_alpha_to_coverage : 1  = 0U;
    [[maybe_unused]] uint16t m_reserved                 : 10 = 0U;
    uint16t                  m_sample_mask                   = 0U;
};

/// @brief Packed output merger metadata
///
/// Stores the logic op state in two bytes. Blend modes need to be stored separately.
class SwvkOmInfo {

  public:
    constexpr SwvkOmInfo() noexcept = default;

    constexpr SwvkOmInfo(VkBool32           enableLogicOp,
                         VkLogicOp          logicOp,
                         VkImageAspectFlags feedbackLoop) noexcept
        : m_enable_logic_op(static_cast<uint16t>(enableLogicOp))
        , m_logic_op(static_cast<uint16t>(logicOp))
        , m_feedback_loop(static_cast<uint16t>(feedbackLoop)) {}

    [[nodiscard]] constexpr auto enableLogicOp() const noexcept -> VkBool32 {
      return m_enable_logic_op;
    }

    [[nodiscard]] constexpr auto logicOp() const noexcept -> VkLogicOp {
      return static_cast<VkLogicOp>(m_logic_op);
    }

    [[nodiscard]] constexpr auto feedbackLoop() const noexcept -> VkImageAspectFlags {
      return m_feedback_loop;
    }

    constexpr void setFeedbackLoop(VkImageAspectFlags feedbackLoop) noexcept {
      m_feedback_loop = static_cast<uint16t>(feedbackLoop);
    }

  private:
    uint16t                  m_enable_logic_op : 1 = 0U;
    uint16t                  m_logic_op        : 4 = 0U;
    uint16t                  m_feedback_loop   : 2 = 0U;
    [[maybe_unused]] uint16t m_reserved        : 9 = 0U;
};

/// @brief Packed render target formats
///
/// Compact representation of depth-stencil and color attachments, as well as the read-only
/// mask for the depth-stencil attachment, which needs to be known at pipeline compile time.
class SwvkRtInfo {

  public:
    constexpr SwvkRtInfo() noexcept = default;

    constexpr SwvkRtInfo(dakt::span<const VkFormat> colorFormats,
                         VkFormat                   depthStencilFormat,
                         VkImageAspectFlags         depthStencilReadOnlyAspects) noexcept
        : m_packed_data(encodeDepthStencilFormat(depthStencilFormat)
                        | encodeDepthStencilAspects(depthStencilReadOnlyAspects)) {
      for (uint32t i = 0U; i < colorFormats.size(); i++) {
        m_packed_data |= encodeColorFormat(colorFormats[i], i);
      }
    }

    [[nodiscard]] constexpr auto getColorFormat(uint32t index) const noexcept -> VkFormat {
      return decodeColorFormat(m_packed_data, index);
    }

    [[nodiscard]] constexpr auto getDepthStencilFormat() const noexcept -> VkFormat {
      return decodeDepthStencilFormat(m_packed_data);
    }

    [[nodiscard]] constexpr auto getDepthStencilReadOnlyAspects() const noexcept
      -> VkImageAspectFlags {
      return decodeDepthStencilAspects(m_packed_data);
    }

  private:
    /// @brief A run of consecutive format values
    struct FormatRange {
        VkFormat                     first = VK_FORMAT_UNDEFINED;
        VkFormat                     last  = VK_FORMAT_UNDEFINED;

        [[nodiscard]] constexpr auto size() const noexcept -> uint32t {
          return static_cast<uint32t>(last) - static_cast<uint32t>(first) + 1U;
        }
    };

    // Color formats are numbered through these runs and take 7 bits each
    // clang-format off
    static constexpr auto kColorFormatRanges = dakt::to_array<FormatRange>({
      {.first = VK_FORMAT_UNDEFINED,             .last = VK_FORMAT_E5B9G9R9_UFLOAT_PACK32}, // 0 - 123
      {.first = VK_FORMAT_A4R4G4B4_UNORM_PACK16, .last = VK_FORMAT_A4B4G4R4_UNORM_PACK16},  // 124 - 125
      {.first = VK_FORMAT_A1B5G5R5_UNORM_PACK16, .last = VK_FORMAT_A8_UNORM},               // 126 - 127
    });
    // clang-format on

    static constexpr uint32t kColorFormatBits   = 7U;
    static constexpr uint64t kColorFormatMask   = 0x7FU;
    // The depth-stencil formats follow the first run of color formats
    static constexpr uint32t kDepthFormatShift  = 56U;
    static constexpr uint64t kDepthFormatMask   = 0x1FU;
    static constexpr uint32t kDepthAspectsShift = 61U;

    uint64t                  m_packed_data      = 0U;

    [[nodiscard]] static constexpr auto
    encodeDepthStencilAspects(VkImageAspectFlags aspects) noexcept -> uint64t {
      return uint64t{aspects} << kDepthAspectsShift;
    }

    [[nodiscard]] static constexpr auto encodeDepthStencilFormat(VkFormat format) noexcept
      -> uint64t {
      return format != VK_FORMAT_UNDEFINED
               ? (static_cast<uint64t>(format)
                  - static_cast<uint64t>(VK_FORMAT_E5B9G9R9_UFLOAT_PACK32))
                   << kDepthFormatShift
               : 0U;
    }

    [[nodiscard]] static constexpr auto encodeColorFormat(VkFormat format, uint32t index) noexcept
      -> uint64t {
      uint64t value = 0U;

      for (const FormatRange& range : kColorFormatRanges) {
        if (format >= range.first && format <= range.last) {
          value += static_cast<uint32t>(format) - static_cast<uint32t>(range.first);
          break;
        }

        value += range.size();
      }

      return value << (kColorFormatBits * index);
    }

    [[nodiscard]] static constexpr auto decodeDepthStencilAspects(uint64t value) noexcept
      -> VkImageAspectFlags {
      return static_cast<VkImageAspectFlags>(
        (value >> kDepthAspectsShift) & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT));
    }

    [[nodiscard]] static constexpr auto decodeDepthStencilFormat(uint64t value) noexcept
      -> VkFormat {
      value = (value >> kDepthFormatShift) & kDepthFormatMask;

      return value != 0U ? static_cast<VkFormat>(
                             value + static_cast<uint64t>(VK_FORMAT_E5B9G9R9_UFLOAT_PACK32))
                         : VK_FORMAT_UNDEFINED;
    }

    [[nodiscard]] static constexpr auto decodeColorFormat(uint64t value, uint32t index) noexcept
      -> VkFormat {
      value = (value >> (kColorFormatBits * index)) & kColorFormatMask;

      for (const FormatRange& range : kColorFormatRanges) {
        if (value < range.size()) {
          return static_cast<VkFormat>(static_cast<uint32t>(range.first)
                                       + static_cast<uint32t>(value));
        }

        value -= range.size();
      }

      return VK_FORMAT_UNDEFINED;
    }
};

/// @brief Packed attachment blend mode
///
/// Stores blending parameters for a single color attachment in four bytes.
class SwvkOmAttachmentBlend {

  public:
    constexpr SwvkOmAttachmentBlend() noexcept = default;

    constexpr SwvkOmAttachmentBlend(VkBool32              blendEnable,
                                    VkBlendFactor         srcColorBlendFactor,
                                    VkBlendFactor         dstColorBlendFactor,
                                    VkBlendOp             colorBlendOp,
                                    VkBlendFactor         srcAlphaBlendFactor,
                                    VkBlendFactor         dstAlphaBlendFactor,
                                    VkBlendOp             alphaBlendOp,
                                    VkColorComponentFlags colorWriteMask) noexcept
        : m_blend_enable(blendEnable)
        , m_src_color_blend_factor(static_cast<uint32t>(srcColorBlendFactor))
        , m_dst_color_blend_factor(static_cast<uint32t>(dstColorBlendFactor))
        , m_color_blend_op(static_cast<uint32t>(colorBlendOp))
        , m_src_alpha_blend_factor(static_cast<uint32t>(srcAlphaBlendFactor))
        , m_dst_alpha_blend_factor(static_cast<uint32t>(dstAlphaBlendFactor))
        , m_alpha_blend_op(static_cast<uint32t>(alphaBlendOp))
        , m_color_write_mask(colorWriteMask) {}

    [[nodiscard]] constexpr auto blendEnable() const noexcept -> VkBool32 { return m_blend_enable; }

    [[nodiscard]] constexpr auto srcColorBlendFactor() const noexcept -> VkBlendFactor {
      return static_cast<VkBlendFactor>(m_src_color_blend_factor);
    }

    [[nodiscard]] constexpr auto dstColorBlendFactor() const noexcept -> VkBlendFactor {
      return static_cast<VkBlendFactor>(m_dst_color_blend_factor);
    }

    [[nodiscard]] constexpr auto colorBlendOp() const noexcept -> VkBlendOp {
      return static_cast<VkBlendOp>(m_color_blend_op);
    }

    [[nodiscard]] constexpr auto srcAlphaBlendFactor() const noexcept -> VkBlendFactor {
      return static_cast<VkBlendFactor>(m_src_alpha_blend_factor);
    }

    [[nodiscard]] constexpr auto dstAlphaBlendFactor() const noexcept -> VkBlendFactor {
      return static_cast<VkBlendFactor>(m_dst_alpha_blend_factor);
    }

    [[nodiscard]] constexpr auto alphaBlendOp() const noexcept -> VkBlendOp {
      return static_cast<VkBlendOp>(m_alpha_blend_op);
    }

    [[nodiscard]] constexpr auto colorWriteMask() const noexcept -> VkColorComponentFlags {
      return m_color_write_mask;
    }

    [[nodiscard]] constexpr auto state() const noexcept -> VkPipelineColorBlendAttachmentState {
      return {
       .blendEnable         = blendEnable(),
       .srcColorBlendFactor = srcColorBlendFactor(),
       .dstColorBlendFactor = dstColorBlendFactor(),
       .colorBlendOp        = colorBlendOp(),
       .srcAlphaBlendFactor = srcAlphaBlendFactor(),
       .dstAlphaBlendFactor = dstAlphaBlendFactor(),
       .alphaBlendOp        = alphaBlendOp(),
       .colorWriteMask      = colorWriteMask(),
      };
    }

  private:
    uint32t                  m_blend_enable           : 1 = 0U;
    uint32t                  m_src_color_blend_factor : 5 = 0U;
    uint32t                  m_dst_color_blend_factor : 5 = 0U;
    uint32t                  m_color_blend_op         : 3 = 0U;
    uint32t                  m_src_alpha_blend_factor : 5 = 0U;
    uint32t                  m_dst_alpha_blend_factor : 5 = 0U;
    uint32t                  m_alpha_blend_op         : 3 = 0U;
    uint32t                  m_color_write_mask       : 4 = 0U;
    [[maybe_unused]] uint32t m_reserved               : 1 = 0U;
};

/// @brief Packed attachment swizzle
///
/// Stores the component mapping for one single color attachment in one byte.
class SwvkOmAttachmentSwizzle {

  public:
    constexpr SwvkOmAttachmentSwizzle() noexcept = default;

    explicit SwvkOmAttachmentSwizzle(VkComponentMapping mapping) noexcept
        : m_r(static_cast<uint8t>(util::getComponentIndex(mapping.r, 0U)))
        , m_g(static_cast<uint8t>(util::getComponentIndex(mapping.g, 1U)))
        , m_b(static_cast<uint8t>(util::getComponentIndex(mapping.b, 2U)))
        , m_a(static_cast<uint8t>(util::getComponentIndex(mapping.a, 3U))) {}

    [[nodiscard]] constexpr auto rIndex() const noexcept -> uint32t { return m_r; }
    [[nodiscard]] constexpr auto gIndex() const noexcept -> uint32t { return m_g; }
    [[nodiscard]] constexpr auto bIndex() const noexcept -> uint32t { return m_b; }
    [[nodiscard]] constexpr auto aIndex() const noexcept -> uint32t { return m_a; }

    [[nodiscard]] constexpr auto mapping() const noexcept -> VkComponentMapping {
      return {
       .r = decodeSwizzle(m_r),
       .g = decodeSwizzle(m_g),
       .b = decodeSwizzle(m_b),
       .a = decodeSwizzle(m_a),
      };
    }

  private:
    uint8t                              m_r : 2 = 0U;
    uint8t                              m_g : 2 = 0U;
    uint8t                              m_b : 2 = 0U;
    uint8t                              m_a : 2 = 0U;

    [[nodiscard]] static constexpr auto decodeSwizzle(uint8t swizzle) noexcept
      -> VkComponentSwizzle {
      return static_cast<VkComponentSwizzle>(uint32t{swizzle}
                                             + static_cast<uint32t>(VK_COMPONENT_SWIZZLE_R));
    }
};

/// @brief Specialization constant state
///
/// Stores the raw 32-bit spec constant values.
struct SwvkScInfo {
    dakt::array<uint32t, kMaxNumSpecConstants> specConstants = {};
};

/// @brief Alignment of the pipeline states, which are compared with vector instructions
inline constexpr usize kPipelineStateAlignment = 32U;

/// @brief Packed graphics pipeline state
///
/// Stores a compressed representation of the full graphics pipeline state which is optimized
/// for lookup performance. The structure has no padding, so two states are equal exactly when
/// their bytes are, and the bytes can be hashed directly.
struct alignas(kPipelineStateAlignment) SwvkGraphicsPipelineStateInfo {
    [[nodiscard]] auto eq(const SwvkGraphicsPipelineStateInfo& other) const noexcept -> bool {
      return bit::bcmpeq(this, &other);
    }

    [[nodiscard]] auto hash() const noexcept -> usize {
      return bit::fnv1aHash(static_cast<const unsigned char*>(static_cast<const void*>(this)),
                            sizeof(*this));
    }

    [[nodiscard]] constexpr auto useDynamicDepthTest() const noexcept -> bool {
      return rt.getDepthStencilFormat() != VK_FORMAT_UNDEFINED;
    }

    [[nodiscard]] constexpr auto useDynamicDepthBounds() const noexcept -> bool {
      return rt.getDepthStencilFormat() != VK_FORMAT_UNDEFINED;
    }

    [[nodiscard]] auto useDynamicStencilTest() const noexcept -> bool {
      const VkFormat Format = rt.getDepthStencilFormat();
      return Format
             != VK_FORMAT_UNDEFINED
             && (lookupFormatInfo(Format)->aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT)
             != 0U;
    }

    /// @returns @c true if there are bindings and none of them has a stride
    [[nodiscard]] constexpr auto useDynamicVertexStrides() const noexcept -> bool {
      if (il.bindingCount() == 0U) {
        return false;
      }

      return dakt::ranges::none_of(
        dakt::span(ilBindings).first(il.bindingCount()),
        [](const SwvkIlBinding& binding) noexcept -> bool { return binding.stride() != 0U; });
    }

    [[nodiscard]] auto useDynamicBlendConstants() const noexcept -> bool {
      for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
        const SwvkOmAttachmentBlend& blend = dakt::span(omBlend)[i];

        if (rt.getColorFormat(i)
            != VK_FORMAT_UNDEFINED
            && blend.blendEnable()
            != VK_FALSE
            && (util::isBlendConstantBlendFactor(blend.srcColorBlendFactor())
                || util::isBlendConstantBlendFactor(blend.dstColorBlendFactor())
                || util::isBlendConstantBlendFactor(blend.srcAlphaBlendFactor())
                || util::isBlendConstantBlendFactor(blend.dstAlphaBlendFactor()))) {
          return true;
        }
      }

      return false;
    }

    [[nodiscard]] auto useDualSourceBlending() const noexcept -> bool {
      const SwvkOmAttachmentBlend& blend = omBlend[0];

      return blend.blendEnable()
             != VK_FALSE
             && (util::isDualSourceBlendFactor(blend.srcColorBlendFactor())
                 || util::isDualSourceBlendFactor(blend.dstColorBlendFactor())
                 || util::isDualSourceBlendFactor(blend.srcAlphaBlendFactor())
                 || util::isDualSourceBlendFactor(blend.dstAlphaBlendFactor()));
    }

    [[nodiscard]] constexpr auto useSampleLocations() const noexcept -> bool {
      return ms.sampleCount() != VK_SAMPLE_COUNT_1_BIT && rs.sampleCount() == VK_SAMPLE_COUNT_1_BIT;
    }

    [[nodiscard]] constexpr auto writesRenderTarget(uint32t target) const noexcept -> bool {
      return dakt::span(omBlend)[target].colorWriteMask()
             != 0U
             && rt.getColorFormat(target)
             != VK_FORMAT_UNDEFINED;
    }

    /// @brief Determines the rasterization sample count
    /// @param allowOverride Whether more rasterization samples than render target samples may
    ///        be used
    [[nodiscard]] constexpr auto determineRasterSamples(bool allowOverride) const noexcept
      -> VkSampleCountFlagBits {
      const VkSampleCountFlags MsCount = ms.sampleCount();
      const VkSampleCountFlags RsCount = rs.sampleCount();

      // If there are any render targets bound, we generally want to use that sample count. If
      // the device supports it, we may potentially use more rasterization samples.
      if (MsCount != 0U && (MsCount >= RsCount || !allowOverride)) {
        return static_cast<VkSampleCountFlagBits>(MsCount);
      }

      if (RsCount != 0U) {
        return static_cast<VkSampleCountFlagBits>(RsCount);
      }

      // Fallback if both are 0 for whatever reason.
      return VK_SAMPLE_COUNT_1_BIT;
    }

    SwvkIaInfo ia;
    SwvkIlInfo il;
    SwvkRsInfo rs;
    SwvkMsInfo ms;
    SwvkOmInfo om;
    /// Fills the gap in front of the 64-bit render target info
    uint32t                                                    reserved = 0U;
    SwvkRtInfo                                                 rt;
    SwvkScInfo                                                 sc;

    dakt::array<SwvkOmAttachmentSwizzle, kMaxNumRenderTargets> omSwizzle    = {};
    dakt::array<SwvkOmAttachmentBlend, kMaxNumRenderTargets>   omBlend      = {};
    dakt::array<SwvkIlAttribute, kMaxNumVertexAttributes>      ilAttributes = {};
    dakt::array<SwvkIlBinding, kMaxNumVertexBindings>          ilBindings   = {};

    /// Fills the structure up to its alignment
    dakt::array<uint32t, 4> reservedTail                                    = {};
};

static_assert(dakt::has_unique_object_representations_v<SwvkGraphicsPipelineStateInfo>,
              "the pipeline state is compared and hashed as bytes, so it must not have padding");

/// @brief Compute pipeline state info
struct alignas(kPipelineStateAlignment) SwvkComputePipelineStateInfo {
    [[nodiscard]] auto eq(const SwvkComputePipelineStateInfo& other) const noexcept -> bool {
      return bit::bcmpeq(this, &other);
    }

    [[nodiscard]] auto hash() const noexcept -> usize {
      return bit::fnv1aHash(static_cast<const unsigned char*>(static_cast<const void*>(this)),
                            sizeof(*this));
    }

    SwvkScInfo sc;

    /// Fills the structure up to its alignment
    dakt::array<uint32t, 4> reservedTail = {};
};

static_assert(dakt::has_unique_object_representations_v<SwvkComputePipelineStateInfo>,
              "the pipeline state is compared and hashed as bytes, so it must not have padding");

/// @brief Lock-free table of pipeline variants
///
/// Maps pipeline states to pipeline variants. Entries can be added by one thread at a time
/// while any number of threads look entries up; entries are never removed.
/// @tparam K State type with @c eq and @c hash
/// @tparam V Variant type
template <typename K, typename V> class SwvkPipelineVariantTable {
    static constexpr usize kLayerBits     = 5U;
    static constexpr usize kLayerSize     = usize{1U} << kLayerBits;
    static constexpr int   kHashThreshold = 4;

  public:
    SwvkPipelineVariantTable() = default;

    ~SwvkPipelineVariantTable() {
      // Takes ownership of every entry again
      iter(m_table,
           [](Entry* entry) noexcept -> void { const dakt::unique_ptr<Entry> Owner(entry); });
    }

    SwvkPipelineVariantTable(const SwvkPipelineVariantTable&)                    = delete;
    SwvkPipelineVariantTable(SwvkPipelineVariantTable&&)                         = delete;
    auto operator=(const SwvkPipelineVariantTable&) -> SwvkPipelineVariantTable& = delete;
    auto operator=(SwvkPipelineVariantTable&&) -> SwvkPipelineVariantTable&      = delete;

    /// @brief Looks up the variant of a state
    /// @returns The variant, or @c nullptr if there is none
    [[nodiscard]] auto find(const K& key) const -> V* {
      // Draws with the same shaders often have the state of the last ones, even if other shaders
      // were used in between. One comparison is much cheaper than the hash.
      if (Entry* pRecent = m_recent.load(dakt::memory_order_acquire);
          pRecent != nullptr && pRecent->key.eq(key)) [[likely]] {
        return &pRecent->value;
      }

      Entry* pEntry = findEntry(key);

      if (pEntry == nullptr) {
        return nullptr;
      }

      m_recent.store(pEntry, dakt::memory_order_release);
      return &pEntry->value;
    }

    /// @brief Adds a variant for a state that has none yet
    /// @param key The state
    /// @param args Constructor arguments of the variant
    /// @returns The new variant
    template <typename... Args> auto add(const K& key, Args&&... args) -> V* {
      const usize Hash = key.hash();

      // The table owns the entry from here on
      Entry* pEntry  = dakt::make_unique<Entry>(key, Hash, dakt::forward<Args>(args)...).release();

      // Try to insert the new entry into the top-level look-up table. If the given entry is
      // already set, try the next level.
      Table* pTable  = &m_table;
      Entry* pTarget = nullptr;
      usize  index   = 0U;
      usize  shift   = 0U;

      while (pTarget == nullptr) {
        index = computeListIndex(Hash, shift);

        // If this succeeds, this is the first entry at the given index
        if (dakt::span(pTable->entries)[index].compare_exchange_strong(
              pTarget, pEntry, dakt::memory_order_release, dakt::memory_order_acquire)) {
          break;
        }

        // Check if there is a hash collision
        if (pTarget->hash == Hash) {
          break;
        }

        pTable   = &pTarget->table;
        pTarget  = nullptr;
        shift   += kLayerBits;
      }

      if (pTarget == nullptr) {
        // Update mask now that the corresponding entry is non-null
        pTable->mask.fetch_or(1U << index, dakt::memory_order_release);
        return &pEntry->value;
      }

      // The new entry has the same hash as the target entry, so just append it to the linked
      // list. This should be rare.
      while (true) {
        Entry* pNext = nullptr;

        if (pTarget->next.compare_exchange_strong(
              pNext, pEntry, dakt::memory_order_release, dakt::memory_order_acquire)) {
          return &pEntry->value;
        }

        pTarget = pNext;
      }
    }

    /// @brief Calls @p fn with every variant
    template <typename Fn> void forEach(const Fn& fn) const {
      iter(m_table, [&fn](Entry* entry) -> void { fn(entry->value); });
    }

  private:
    struct Entry;

    struct Table {
        dakt::array<dakt::atomic<Entry*>, kLayerSize> entries = {};
        dakt::atomic<uint32t>                         mask    = {0U};
    };

    struct Entry {
        template <typename... Args>
        Entry(const K& k, usize h, Args&&... args)
            : key(k)
            , hash(h)
            , value(dakt::forward<Args>(args)...) {}

        K     key   = {};
        usize hash  = 0U;
        V     value = {};
        /// Entries whose hash continues with the bits of the next level
        Table table;
        /// Next entry with the same hash
        dakt::atomic<Entry*> next = {nullptr};
    };

    Table m_table;
    /// The entry that was found last, only to look there first. Any entry is right.
    mutable dakt::atomic<Entry*> m_recent = {nullptr};

    /// @returns The entry with the given key, or @c nullptr if there is none
    [[nodiscard]] auto findEntry(const K& key) const -> Entry* {
      // If the number of variants is small, avoid computing the state hash since that is
      // somewhat expensive to do
      const uint32t Mask = m_table.mask.load(dakt::memory_order_acquire);

      if (dakt::popcount(Mask) < kHashThreshold) [[likely]] {
        bool singleLevel = true;

        for (const uint32t Index : bit::BitMask(Mask)) {
          // If more than one level is present, we need to consider those as well, but we can
          // only do that on the hash path.
          Entry* pEntry = dakt::span(m_table.entries)[Index].load(dakt::memory_order_acquire);
          singleLevel   = singleLevel && pEntry->table.mask.load(dakt::memory_order_relaxed) == 0U;

          if (Entry* pFound = findInList(pEntry, key); pFound != nullptr) {
            return pFound;
          }
        }

        if (singleLevel) [[likely]] {
          return nullptr;
        }
      }

      // Compute hash and traverse entries
      const usize  Hash   = key.hash();
      usize        shift  = 0U;
      const Table* pTable = &m_table;

      while (true) {
        const usize Index  = computeListIndex(Hash, shift);
        shift             += kLayerBits;

        Entry* pEntry      = dakt::span(pTable->entries)[Index].load(dakt::memory_order_acquire);

        if (pEntry == nullptr) {
          // No pipeline found
          return nullptr;
        }

        // Fetch next table from list head and ensure that the hash matches
        pTable = &pEntry->table;

        if (pEntry->hash != Hash) {
          continue;
        }

        if (Entry* pFound = findInList(pEntry, key); pFound != nullptr) {
          return pFound;
        }
      }
    }

    /// @returns The entry with the given key in a list of entries with one hash
    [[nodiscard]] static auto findInList(Entry* entry, const K& key) -> Entry* {
      while (entry != nullptr) {
        if (entry->key.eq(key)) {
          return entry;
        }

        entry = entry->next.load(dakt::memory_order_acquire);
      }

      return nullptr;
    }

    template <typename Fn> static void iter(const Table& table, const Fn& fn) {
      const uint32t Mask = table.mask.load(dakt::memory_order_acquire);

      for (const uint32t Index : bit::BitMask(Mask)) {
        Entry* pEntry = dakt::span(table.entries)[Index].load(dakt::memory_order_relaxed);

        // Recurse first so that the function can be used for destruction. Only the first entry
        // in each list can have a sub-table.
        if (pEntry->table.mask.load(dakt::memory_order_relaxed) != 0U) {
          iter(pEntry->table, fn);
        }

        while (pEntry != nullptr) {
          Entry* pNext = pEntry->next.load(dakt::memory_order_acquire);
          fn(pEntry);
          pEntry = pNext;
        }
      }
    }

    [[nodiscard]] static constexpr auto computeListIndex(usize hash, usize shift) noexcept
      -> usize {
      // Swap bytes to ensure that high bits of the hash contribute to the index. This is useful
      // since hashes often only differ in the high 32 bits.
      return ((dakt::byteswap(hash) + hash) >> shift) % kLayerSize;
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_GRAPHICS_STATE_HXX
