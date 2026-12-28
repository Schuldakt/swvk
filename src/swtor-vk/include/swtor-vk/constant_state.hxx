/// @file constant_state.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Fixed-function state that client APIs set on a context
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_CONSTANT_STATE_HXX
#define SWVK_SWTOR_VK_CONSTANT_STATE_HXX

#include <core/config>

#include <bit>
#include <type_traits>

#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Blend constants
///
/// Stores a blend factor as an RGBA color value.
struct SwvkBlendConstants {
    float              r                                                            = 0.0F;
    float              g                                                            = 0.0F;
    float              b                                                            = 0.0F;
    float              a                                                            = 0.0F;

    [[nodiscard]] auto operator==(const SwvkBlendConstants&) const noexcept -> bool = default;
};

/// @brief Depth bias representation
struct SwvkDepthBiasRepresentation {
    VkDepthBiasRepresentationEXT depthBiasRepresentation =
      VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORMAT_EXT;
    VkBool32           depthBiasExact = VK_FALSE;

    [[nodiscard]] auto operator==(const SwvkDepthBiasRepresentation&) const noexcept
      -> bool = default;
};

/// @brief Depth bias
struct SwvkDepthBias {
    float              depthBiasConstant                                       = 0.0F;
    float              depthBiasSlope                                          = 0.0F;
    float              depthBiasClamp                                          = 0.0F;

    [[nodiscard]] auto operator==(const SwvkDepthBias&) const noexcept -> bool = default;
};

/// @brief Depth bounds
struct SwvkDepthBounds {
    float              minDepthBounds                                            = 0.0F;
    float              maxDepthBounds                                            = 0.0F;

    [[nodiscard]] auto operator==(const SwvkDepthBounds&) const noexcept -> bool = default;
};

// The packed classes below have the sizes and bit layouts of DXVK. A value that does not fit into
// its bits is truncated. All bits are 0 at first.

/// @brief Input assembly state
///
/// Stores the primitive topology and whether or not primitive restart is enabled.
class SwvkInputAssemblyState {

  public:
    constexpr SwvkInputAssemblyState() noexcept = default;

    constexpr SwvkInputAssemblyState(VkPrimitiveTopology topology, bool restart) noexcept
        : m_primitive_topology(static_cast<uint16t>(topology))
        , m_primitive_restart(restart ? 1U : 0U) {}

    /// @returns The topology, or @c VK_PRIMITIVE_TOPOLOGY_MAX_ENUM if it is not a valid one
    [[nodiscard]] constexpr auto primitiveTopology() const noexcept -> VkPrimitiveTopology {
      return m_primitive_topology <= VK_PRIMITIVE_TOPOLOGY_PATCH_LIST
               ? static_cast<VkPrimitiveTopology>(m_primitive_topology)
               : VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    }

    [[nodiscard]] constexpr auto primitiveRestart() const noexcept -> bool {
      return m_primitive_restart != 0U;
    }

    [[nodiscard]] constexpr auto patchVertexCount() const noexcept -> uint32t {
      return m_patch_vertex_count;
    }

    constexpr void setPrimitiveTopology(VkPrimitiveTopology topology) noexcept {
      m_primitive_topology = static_cast<uint16t>(topology);
    }

    constexpr void setPrimitiveRestart(bool enable) noexcept {
      m_primitive_restart = enable ? 1U : 0U;
    }

    constexpr void setPatchVertexCount(uint32t count) noexcept {
      m_patch_vertex_count = static_cast<uint16t>(count);
    }

  private:
    uint16t                  m_primitive_topology : 4 = 0U;
    uint16t                  m_primitive_restart  : 1 = 0U;
    uint16t                  m_patch_vertex_count : 6 = 0U;
    [[maybe_unused]] uint16t m_reserved           : 5 = 0U;
};

/// @brief Rasterizer state
///
/// Stores the operating mode of the rasterizer. The depth bias is separate.
class SwvkRasterizerState {

  public:
    [[nodiscard]] constexpr auto polygonMode() const noexcept -> VkPolygonMode {
      return static_cast<VkPolygonMode>(m_polygon_mode);
    }

    [[nodiscard]] constexpr auto cullMode() const noexcept -> VkCullModeFlags {
      return m_cull_mode;
    }

    [[nodiscard]] constexpr auto frontFace() const noexcept -> VkFrontFace {
      return static_cast<VkFrontFace>(m_front_face);
    }

    [[nodiscard]] constexpr auto depthClip() const noexcept -> bool {
      return m_depth_clip_enable != 0U;
    }

    [[nodiscard]] constexpr auto conservativeMode() const noexcept
      -> VkConservativeRasterizationModeEXT {
      return static_cast<VkConservativeRasterizationModeEXT>(m_conservative_mode);
    }

    [[nodiscard]] constexpr auto sampleCount() const noexcept -> VkSampleCountFlags {
      return m_sample_count;
    }

    [[nodiscard]] constexpr auto flatShading() const noexcept -> bool {
      return m_flat_shading != 0U;
    }

    [[nodiscard]] constexpr auto lineMode() const noexcept -> VkLineRasterizationModeEXT {
      return static_cast<VkLineRasterizationModeEXT>(m_line_mode);
    }

    constexpr void setPolygonMode(VkPolygonMode mode) noexcept {
      m_polygon_mode = static_cast<uint16t>(mode);
    }

    constexpr void setCullMode(VkCullModeFlags mode) noexcept {
      m_cull_mode = static_cast<uint16t>(mode);
    }

    constexpr void setFrontFace(VkFrontFace face) noexcept {
      m_front_face = static_cast<uint16t>(face);
    }

    constexpr void setDepthClip(bool enable) noexcept { m_depth_clip_enable = enable ? 1U : 0U; }

    constexpr void setConservativeMode(VkConservativeRasterizationModeEXT mode) noexcept {
      m_conservative_mode = static_cast<uint16t>(mode);
    }

    /// @param count Sample count to use without render targets, at most 16. 0 if not forced.
    constexpr void setSampleCount(VkSampleCountFlags count) noexcept {
      m_sample_count = static_cast<uint16t>(count);
    }

    constexpr void setFlatShading(bool enable) noexcept { m_flat_shading = enable ? 1U : 0U; }

    constexpr void setLineMode(VkLineRasterizationModeEXT mode) noexcept {
      m_line_mode = static_cast<uint16t>(mode);
    }

  private:
    uint16t m_polygon_mode      : 2 = 0U;
    uint16t m_cull_mode         : 2 = 0U;
    uint16t m_front_face        : 1 = 0U;
    uint16t m_depth_clip_enable : 1 = 0U;
    uint16t m_conservative_mode : 2 = 0U;
    uint16t m_sample_count      : 5 = 0U;
    uint16t m_flat_shading      : 1 = 0U;
    uint16t m_line_mode         : 2 = 0U;
};

/// @brief Multisample state
///
/// Defines how to handle certain aspects of multisampling.
class SwvkMultisampleState {

  public:
    [[nodiscard]] constexpr auto sampleMask() const noexcept -> uint16t { return m_sample_mask; }

    [[nodiscard]] constexpr auto alphaToCoverage() const noexcept -> bool {
      return m_enable_alpha_to_coverage != 0U;
    }

    constexpr void setSampleMask(uint16t mask) noexcept { m_sample_mask = mask; }

    constexpr void setAlphaToCoverage(bool enable) noexcept {
      m_enable_alpha_to_coverage = enable ? 1U : 0U;
    }

  private:
    uint16t                  m_sample_mask                   = 0U;
    uint16t                  m_enable_alpha_to_coverage : 1  = 0U;
    [[maybe_unused]] uint16t m_reserved                 : 15 = 0U;
};

/// @brief Stencil operation of one face
class SwvkStencilOp {

  public:
    [[nodiscard]] constexpr auto failOp() const noexcept -> VkStencilOp {
      return static_cast<VkStencilOp>(m_fail_op);
    }

    [[nodiscard]] constexpr auto passOp() const noexcept -> VkStencilOp {
      return static_cast<VkStencilOp>(m_pass_op);
    }

    [[nodiscard]] constexpr auto depthFailOp() const noexcept -> VkStencilOp {
      return static_cast<VkStencilOp>(m_depth_fail_op);
    }

    [[nodiscard]] constexpr auto compareOp() const noexcept -> VkCompareOp {
      return static_cast<VkCompareOp>(m_compare_op);
    }

    [[nodiscard]] constexpr auto compareMask() const noexcept -> uint8t { return m_compare_mask; }

    [[nodiscard]] constexpr auto writeMask() const noexcept -> uint8t { return m_write_mask; }

    constexpr void setFailOp(VkStencilOp op) noexcept { m_fail_op = static_cast<uint16t>(op); }

    constexpr void setPassOp(VkStencilOp op) noexcept { m_pass_op = static_cast<uint16t>(op); }

    constexpr void setDepthFailOp(VkStencilOp op) noexcept {
      m_depth_fail_op = static_cast<uint16t>(op);
    }

    constexpr void setCompareOp(VkCompareOp op) noexcept {
      m_compare_op = static_cast<uint16t>(op);
    }

    constexpr void setCompareMask(uint8t mask) noexcept { m_compare_mask = mask; }

    constexpr void setWriteMask(uint8t mask) noexcept { m_write_mask = mask; }

    /// @brief Compares all bits
    [[nodiscard]] constexpr auto eq(const SwvkStencilOp& other) const noexcept -> bool {
      return dakt::bit_cast<uint32t>(*this) == dakt::bit_cast<uint32t>(other);
    }

    /// @brief Resets what has no effect, so that equivalent operations are equal
    /// @param depthOp Compare operation of the depth test
    /// @returns @c false if the stencil test of this face does nothing at all
    [[nodiscard]] auto normalize(VkCompareOp depthOp) noexcept -> bool;

  private:
    uint16t                  m_fail_op       : 3 = 0U;
    uint16t                  m_pass_op       : 3 = 0U;
    uint16t                  m_depth_fail_op : 3 = 0U;
    uint16t                  m_compare_op    : 3 = 0U;
    [[maybe_unused]] uint16t m_reserved      : 4 = 0U;
    uint8t                   m_compare_mask      = 0U;
    uint8t                   m_write_mask        = 0U;
};

/// @brief Depth-stencil state
///
/// Defines the depth test and stencil operations for the graphics pipeline.
class SwvkDepthStencilState {

  public:
    [[nodiscard]] constexpr auto depthTest() const noexcept -> bool {
      return m_enable_depth_test != 0U;
    }

    [[nodiscard]] constexpr auto depthWrite() const noexcept -> bool {
      return m_enable_depth_write != 0U;
    }

    [[nodiscard]] constexpr auto stencilTest() const noexcept -> bool {
      return m_enable_stencil_test != 0U;
    }

    [[nodiscard]] constexpr auto depthCompareOp() const noexcept -> VkCompareOp {
      return static_cast<VkCompareOp>(m_depth_compare_op);
    }

    [[nodiscard]] constexpr auto stencilOpFront() const noexcept -> SwvkStencilOp {
      return m_stencil_op_front;
    }

    [[nodiscard]] constexpr auto stencilOpBack() const noexcept -> SwvkStencilOp {
      return m_stencil_op_back;
    }

    constexpr void setDepthTest(bool enable) noexcept { m_enable_depth_test = enable ? 1U : 0U; }

    constexpr void setDepthWrite(bool enable) noexcept { m_enable_depth_write = enable ? 1U : 0U; }

    constexpr void setStencilTest(bool enable) noexcept {
      m_enable_stencil_test = enable ? 1U : 0U;
    }

    constexpr void setDepthCompareOp(VkCompareOp op) noexcept {
      m_depth_compare_op = static_cast<uint16t>(op);
    }

    constexpr void setStencilOpFront(SwvkStencilOp op) noexcept { m_stencil_op_front = op; }

    constexpr void setStencilOpBack(SwvkStencilOp op) noexcept { m_stencil_op_back = op; }

    /// @brief Turns off and resets what has no effect, so that equivalent states are equal
    void normalize() noexcept;

  private:
    uint16t                  m_enable_depth_test   : 1  = 0U;
    uint16t                  m_enable_depth_write  : 1  = 0U;
    uint16t                  m_enable_stencil_test : 1  = 0U;
    uint16t                  m_depth_compare_op    : 3  = 0U;
    [[maybe_unused]] uint16t m_reserved            : 10 = 0U;
    SwvkStencilOp            m_stencil_op_front;
    SwvkStencilOp            m_stencil_op_back;
};

/// @brief Logic op state
class SwvkLogicOpState {

  public:
    [[nodiscard]] constexpr auto logicOpEnable() const noexcept -> bool {
      return m_logic_op_enable != 0U;
    }

    [[nodiscard]] constexpr auto logicOp() const noexcept -> VkLogicOp {
      return static_cast<VkLogicOp>(m_logic_op);
    }

    constexpr void setLogicOp(bool enable, VkLogicOp op) noexcept {
      m_logic_op_enable = enable ? 1U : 0U;
      m_logic_op        = static_cast<uint8t>(op);
    }

  private:
    uint8t                  m_logic_op_enable : 1 = 0U;
    uint8t                  m_logic_op        : 4 = 0U;
    [[maybe_unused]] uint8t m_reserved        : 3 = 0U;
};

/// @brief Blend mode for a single attachment
///
/// Stores the blend state for a single color attachment. Blend modes can be set separately for
/// each attachment.
class SwvkBlendMode {

  public:
    [[nodiscard]] constexpr auto blendEnable() const noexcept -> bool {
      return m_enable_blending != 0U;
    }

    [[nodiscard]] constexpr auto colorSrcFactor() const noexcept -> VkBlendFactor {
      return static_cast<VkBlendFactor>(m_color_src_factor);
    }

    [[nodiscard]] constexpr auto colorDstFactor() const noexcept -> VkBlendFactor {
      return static_cast<VkBlendFactor>(m_color_dst_factor);
    }

    [[nodiscard]] constexpr auto colorBlendOp() const noexcept -> VkBlendOp {
      return static_cast<VkBlendOp>(m_color_blend_op);
    }

    [[nodiscard]] constexpr auto alphaSrcFactor() const noexcept -> VkBlendFactor {
      return static_cast<VkBlendFactor>(m_alpha_src_factor);
    }

    [[nodiscard]] constexpr auto alphaDstFactor() const noexcept -> VkBlendFactor {
      return static_cast<VkBlendFactor>(m_alpha_dst_factor);
    }

    [[nodiscard]] constexpr auto alphaBlendOp() const noexcept -> VkBlendOp {
      return static_cast<VkBlendOp>(m_alpha_blend_op);
    }

    [[nodiscard]] constexpr auto writeMask() const noexcept -> VkColorComponentFlags {
      return m_write_mask;
    }

    constexpr void setBlendEnable(bool enable) noexcept { m_enable_blending = enable ? 1U : 0U; }

    constexpr void
    setColorOp(VkBlendFactor srcFactor, VkBlendFactor dstFactor, VkBlendOp op) noexcept {
      m_color_src_factor = static_cast<uint32t>(srcFactor);
      m_color_dst_factor = static_cast<uint32t>(dstFactor);
      m_color_blend_op   = static_cast<uint32t>(op);
    }

    constexpr void
    setAlphaOp(VkBlendFactor srcFactor, VkBlendFactor dstFactor, VkBlendOp op) noexcept {
      m_alpha_src_factor = static_cast<uint32t>(srcFactor);
      m_alpha_dst_factor = static_cast<uint32t>(dstFactor);
      m_alpha_blend_op   = static_cast<uint32t>(op);
    }

    constexpr void setWriteMask(VkColorComponentFlags mask) noexcept { m_write_mask = mask; }

    /// @brief Turns off and resets what has no effect, so that equivalent modes are equal
    void normalize() noexcept;

  private:
    uint32t                  m_enable_blending  : 1 = 0U;
    uint32t                  m_color_src_factor : 5 = 0U;
    uint32t                  m_color_dst_factor : 5 = 0U;
    uint32t                  m_color_blend_op   : 3 = 0U;
    uint32t                  m_alpha_src_factor : 5 = 0U;
    uint32t                  m_alpha_dst_factor : 5 = 0U;
    uint32t                  m_alpha_blend_op   : 3 = 0U;
    uint32t                  m_write_mask       : 4 = 0U;
    [[maybe_unused]] uint32t m_reserved         : 1 = 0U;
};

/// @brief Vertex attribute description
struct SwvkVertexAttribute {
    uint32t  location = 0U;
    uint32t  binding  = 0U;
    VkFormat format   = VK_FORMAT_UNDEFINED;
    uint32t  offset   = 0U;
};

/// @brief Packed vertex attribute
///
/// Compact representation of a vertex attribute.
struct SwvkPackedVertexAttribute {
    constexpr SwvkPackedVertexAttribute() noexcept = default;

    constexpr explicit SwvkPackedVertexAttribute(const SwvkVertexAttribute& attribute) noexcept
        : location(attribute.location)
        , binding(attribute.binding)
        , format(static_cast<uint32t>(attribute.format))
        , offset(attribute.offset) {}

    uint32t                      location : 5  = 0U;
    uint32t                      binding  : 5  = 0U;
    uint32t                      format   : 7  = 0U;
    uint32t                      offset   : 11 = 0U;
    uint32t                      reserved : 4  = 0U;

    [[nodiscard]] constexpr auto unpack() const noexcept -> SwvkVertexAttribute {
      return {
       .location = location,
       .binding  = binding,
       .format   = static_cast<VkFormat>(format),
       .offset   = offset,
      };
    }
};

/// @brief Vertex binding description
struct SwvkVertexBinding {
    uint32t           binding   = 0U;
    uint32t           extent    = 0U;
    VkVertexInputRate inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    uint32t           divisor   = 0U;
};

/// @brief Packed vertex binding
///
/// Compact representation of a vertex binding. A divisor that does not fit into 14 bits becomes 0.
struct SwvkPackedVertexBinding {
    static constexpr uint32t kDivisorBits        = 14U;

    constexpr SwvkPackedVertexBinding() noexcept = default;

    constexpr explicit SwvkPackedVertexBinding(const SwvkVertexBinding& description) noexcept
        : binding(description.binding)
        , extent(description.extent)
        , inputRate(static_cast<uint32t>(description.inputRate))
        , divisor(description.divisor < (1U << kDivisorBits) ? description.divisor : 0U) {}

    uint32t                      binding   : 5            = 0U;
    uint32t                      extent    : 12           = 0U;
    uint32t                      inputRate : 1            = 0U;
    uint32t                      divisor   : kDivisorBits = 0U;

    [[nodiscard]] constexpr auto unpack() const noexcept -> SwvkVertexBinding {
      return {
       .binding   = binding,
       .extent    = extent,
       .inputRate = static_cast<VkVertexInputRate>(inputRate),
       .divisor   = divisor,
      };
    }
};

/// @brief Packed vertex attribute or vertex binding
///
/// Holds either one in 32 bits and does not know which. Read it as what it was created from.
class SwvkVertexInput {

  public:
    constexpr SwvkVertexInput() noexcept = default;

    constexpr explicit SwvkVertexInput(const SwvkVertexAttribute& attribute) noexcept
        : m_data(dakt::bit_cast<uint32t>(SwvkPackedVertexAttribute(attribute))) {}

    constexpr explicit SwvkVertexInput(const SwvkVertexBinding& binding) noexcept
        : m_data(dakt::bit_cast<uint32t>(SwvkPackedVertexBinding(binding))) {}

    [[nodiscard]] constexpr auto attribute() const noexcept -> SwvkVertexAttribute {
      return dakt::bit_cast<SwvkPackedVertexAttribute>(m_data).unpack();
    }

    [[nodiscard]] constexpr auto binding() const noexcept -> SwvkVertexBinding {
      return dakt::bit_cast<SwvkPackedVertexBinding>(m_data).unpack();
    }

  private:
    uint32t m_data = 0U;
};

/// @brief Whether a packed state has the given size and can be compared as bytes
template <typename T, usize Size>
inline constexpr bool kIsPackedState = sizeof(T)
                                       == Size
                                       && dakt::is_trivially_copyable_v<T>
                                       && dakt::has_unique_object_representations_v<T>;

static_assert(kIsPackedState<SwvkInputAssemblyState, 2U>);
static_assert(kIsPackedState<SwvkRasterizerState, 2U>);
static_assert(kIsPackedState<SwvkMultisampleState, 4U>);
static_assert(kIsPackedState<SwvkStencilOp, 4U>);
static_assert(
  kIsPackedState<SwvkDepthStencilState, sizeof(uint16t) + (2U * sizeof(SwvkStencilOp))>);
static_assert(kIsPackedState<SwvkLogicOpState, 1U>);
static_assert(kIsPackedState<SwvkBlendMode, 4U>);
static_assert(kIsPackedState<SwvkPackedVertexAttribute, 4U>);
static_assert(kIsPackedState<SwvkPackedVertexBinding, 4U>);
static_assert(kIsPackedState<SwvkVertexInput, 4U>);

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_CONSTANT_STATE_HXX
