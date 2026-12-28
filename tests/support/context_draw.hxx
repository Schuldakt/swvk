/// @file context_draw.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws with a context, and repeats every draw on the host
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_CONTEXT_DRAW_HXX
#define SWVK_TESTS_SUPPORT_CONTEXT_DRAW_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <support/context_samples.hxx>
#include <support/context_shaders.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/shader.hxx>
#include <util/bit.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Everything is drawn as rectangles whose edges are never on a sample, and whose colors are
/// multiples of 1/255, so the host gets the same pixels as any driver.
namespace test::draws {

using samples::Color;
using samples::Contents;
using samples::Position;
using samples::Recording;
using samples::SampleIo;
using samples::Sequence;
using samples::Subject;

using Vector                            = dakt::array<float, 4U>;

/// Size of the render targets, which is also that of the textures
inline constexpr VkExtent3D kTargetSize = {
 .width = kTextureSize.width, .height = kTextureSize.height, .depth = 1U};

inline constexpr uint32t kQuadCount       = 16U;
/// Vertices per rectangle, of which a list uses the first six and a strip the first four
inline constexpr uint32t kQuadVertices    = 8U;
/// Number of buffers of each type
inline constexpr uint32t kBufferCount     = 2U;
/// Number of ranges in each uniform buffer, and of elements in the buffers for instances
inline constexpr uint32t      kEntryCount = 4U;
inline constexpr VkDeviceSize kRangeSize  = 256U;

/// Constant depth biases of the tests are multiples of this. That of the driver may be another one.
inline constexpr float kBiasUnit          = 1.0F / 16'777'216.0F;

inline constexpr float kHalf              = 0.5F;

/// @brief How vertices are laid out in buffers
enum class Layout : uint8t {
  kSeparate    = 0U, ///< Positions and colors in a buffer each
  kPacked      = 1U, ///< Colors have 8 bits per component
  kInterleaved = 2U, ///< One buffer has both
  kOverlapping = 3U, ///< The stride is smaller than what is read, so it cannot be dynamic
  kConstant    = 4U, ///< The stride is 0, so all vertices have the same color
  kOtherSlots  = 5U, ///< Like the first, with other bindings
};

inline constexpr uint32t kLayoutCount = 6U;

/// @brief A rectangle on the screen
struct Quad {
    /// In pixels of a viewport that has the size of a render target
    float left                                                              = 0.0F;
    float top                                                               = 0.0F;
    float right                                                             = 0.0F;
    float bottom                                                            = 0.0F;
    float depth                                                             = 0.0F;
    Color color                                                             = {};
    /// Whether the vertices are in the order of a clock if the viewport is not flipped
    bool               clockwise                                            = true;

    [[nodiscard]] auto operator==(const Quad& other) const noexcept -> bool = default;
};

/// @brief All state of a draw, as the frontend knows it
struct State {
    Features features;
    /// Index of the color target, or nothing
    dakt::optional<usize> target = 0U;
    /// Index of a second target, for shaders that write to one
    dakt::optional<usize> secondTarget;
    bool                  hasDepth  = true;
    /// Aspects of the render targets that the shader reads
    VkImageAspectFlags feedbackLoop = 0U;

    Layout             layout       = Layout::kSeparate;
    uint32t            positions    = 0U;
    uint32t            colors       = 0U;
    /// The colors are those of a rectangle that comes this much later
    uint32t         colorShift      = 0U;
    uint32t         indices         = 0U;
    VkIndexType     indexType       = VK_INDEX_TYPE_UINT16;
    uint32t         instances       = 0U;
    uint32t         divisor         = 1U;
    bool            strip           = false;

    SwvkViewport    viewport        = makeViewport();
    VkCullModeFlags cullMode        = VK_CULL_MODE_NONE;
    VkFrontFace     frontFace       = VK_FRONT_FACE_CLOCKWISE;
    bool            depthClip       = true;
    /// Turns off multisampling like Direct3D 9 does, by moving all samples to the center
    bool centerSamples              = false;
    /// The constant is in units of @ref kBiasUnit
    SwvkDepthBias depthBias;
    /// Whether the unit of the driver has to be the smallest step of the format, if it can be
    bool hasExactBias                 = false;
    /// What the context gets instead of the constant bias, whatever its representation is
    float                 rawBias     = 0.0F;
    SwvkDepthBounds       depthBounds = {.minDepthBounds = 0.0F, .maxDepthBounds = 1.0F};
    SwvkDepthStencilState depthStencil;
    uint32t               stencilReference = 0U;
    uint32t               sampleMask       = 0xFFFFU;
    bool                  alphaToCoverage  = false;
    SwvkBlendMode         blend            = makeOpaque();
    SwvkBlendMode         secondBlend      = makeOpaque();
    SwvkBlendConstants    blendConstants;
    bool                  hasLogicOp   = false;
    VkLogicOp             logicOp      = VK_LOGIC_OP_COPY;

    /// Indices of the buffer and the range in it, or nothing for no buffer
    dakt::optional<usize> vsConstants  = 0U;
    dakt::optional<usize> psConstants  = 0U;
    uint32t               psRange      = 0U;
    Color                 vsPushData   = {};
    Color                 psPushData   = {};
    uint32t               specConstant = 0U;
    /// Index of a texture. The render targets follow the ones that are only textures.
    dakt::optional<usize>     texture  = 0U;

    [[nodiscard]] static auto makeViewport() noexcept -> SwvkViewport {
      return {
       .viewport = {.x        = 0.0F,
                    .y        = 0.0F,
                    .width    = static_cast<float>(kTargetSize.width),
                    .height   = static_cast<float>(kTargetSize.height),
                    .minDepth = 0.0F,
                    .maxDepth = 1.0F},
       .scissor  = {.offset = {},
                    .extent = {.width = kTargetSize.width, .height = kTargetSize.height}},
      };
    }

    [[nodiscard]] static auto makeOpaque() noexcept -> SwvkBlendMode {
      constexpr VkColorComponentFlags kAll = VK_COLOR_COMPONENT_R_BIT
                                             | VK_COLOR_COMPONENT_G_BIT
                                             | VK_COLOR_COMPONENT_B_BIT
                                             | VK_COLOR_COMPONENT_A_BIT;
      SwvkBlendMode                   mode;
      mode.setWriteMask(kAll);
      return mode;
    }

    /// @returns A blend mode for all components
    [[nodiscard]] static auto makeBlend(VkBlendFactor src, VkBlendFactor dst, VkBlendOp op) noexcept
      -> SwvkBlendMode {
      SwvkBlendMode mode = makeOpaque();
      mode.setBlendEnable(true);
      mode.setColorOp(src, dst, op);
      mode.setAlphaOp(src, dst, op);
      mode.normalize();
      return mode;
    }

    /// @returns A state that only has a depth test
    [[nodiscard]] static auto makeDepthTest(VkCompareOp op, bool write) noexcept
      -> SwvkDepthStencilState {
      SwvkDepthStencilState result;
      result.setDepthTest(true);
      result.setDepthWrite(write);
      result.setDepthCompareOp(op);
      return result;
    }
};

/// @brief A draw of one rectangle
struct Call {
    uint32t quad          = 0U;
    uint32t instanceCount = 1U;
    uint32t firstInstance = 0U;
};

/// @brief What a scene is created with
struct SceneOptions {
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    usize                 targets = 2U;
    VkFormat              depth   = VK_FORMAT_D24_UNORM_S8_UINT;
};

/// @brief Compares values the way Vulkan does
/// @param op Operation of a depth or stencil test
/// @param a The new value
/// @param b The value in the attachment
/// @param tolerance Difference below which values are equal
template <typename T>
[[nodiscard]] auto passes(VkCompareOp op, T a, T b, T tolerance = {}) noexcept -> bool {
  const bool bEqual = (a < b ? b - a : a - b) <= tolerance;
  const bool bLess  = !bEqual && a < b;

  switch (op) {
    case VK_COMPARE_OP_NEVER           : return false;
    case VK_COMPARE_OP_LESS            : return bLess;
    case VK_COMPARE_OP_EQUAL           : return bEqual;
    case VK_COMPARE_OP_LESS_OR_EQUAL   : return bLess || bEqual;
    case VK_COMPARE_OP_GREATER         : return !bLess && !bEqual;
    case VK_COMPARE_OP_NOT_EQUAL       : return !bEqual;
    case VK_COMPARE_OP_GREATER_OR_EQUAL: return !bLess;
    default                            : return true;
  }
}

/// @brief The part of the pipeline after rasterization, for one sample
class OutputMerger {

  public:
    /// @returns The result of a stencil operation, before the write mask
    [[nodiscard]] static auto applyStencilOp(VkStencilOp op, uint32t value, uint32t ref) noexcept
      -> uint32t {
      constexpr uint32t kMax = samples::kCodeMask;

      switch (op) {
        case VK_STENCIL_OP_ZERO               : return 0U;
        case VK_STENCIL_OP_REPLACE            : return ref;
        case VK_STENCIL_OP_INCREMENT_AND_CLAMP: return dakt::min(value + 1U, kMax);
        case VK_STENCIL_OP_DECREMENT_AND_CLAMP: return value != 0U ? value - 1U : 0U;
        case VK_STENCIL_OP_INVERT             : return ~value & kMax;
        case VK_STENCIL_OP_INCREMENT_AND_WRAP : return (value + 1U) & kMax;
        case VK_STENCIL_OP_DECREMENT_AND_WRAP : return (value - 1U) & kMax;
        default                               : return value;
      }
    }

    /// @returns A blend factor for one component
    [[nodiscard]] static auto getFactor(VkBlendFactor             factor,
                                        const Color&              src,
                                        const Color&              dst,
                                        const SwvkBlendConstants& constants,
                                        usize                     index) noexcept -> float {
      const Color Constants = {constants.r, constants.g, constants.b, constants.a};

      switch (factor) {
        case VK_BLEND_FACTOR_ONE                     : return 1.0F;
        case VK_BLEND_FACTOR_SRC_COLOR               : return src[index];
        case VK_BLEND_FACTOR_DST_COLOR               : return dst[index];
        case VK_BLEND_FACTOR_SRC_ALPHA               : return src[3U];
        case VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA     : return 1.0F - src[3U];
        case VK_BLEND_FACTOR_DST_ALPHA               : return dst[3U];
        case VK_BLEND_FACTOR_CONSTANT_COLOR          : return Constants[index];
        case VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR: return 1.0F - Constants[index];
        case VK_BLEND_FACTOR_CONSTANT_ALPHA          : return Constants[3U];
        case VK_BLEND_FACTOR_SRC1_COLOR              : return 1.0F - src[index];
        case VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR    : return src[index];
        default                                      : return 0.0F;
      }
    }

    [[nodiscard]] static auto blend(const State&         state,
                                    const SwvkBlendMode& mode,
                                    const Color&         src,
                                    const Color&         dst) noexcept -> Color {
      Color result = dst;

      for (usize i = 0U; i < result.size(); i++) {
        const bool bAlpha = i == 3U;

        if ((mode.writeMask() & (1U << i)) == 0U) {
          continue;
        }

        if (state.hasLogicOp) {
          result[i] = applyLogicOp(state.logicOp, src[i], dst[i]);
          continue;
        }

        if (!mode.blendEnable()) {
          result[i] = src[i];
          continue;
        }

        const float fSrc  = src[i]
                            * getFactor(bAlpha ? mode.alphaSrcFactor() : mode.colorSrcFactor(),
                                        src,
                                        dst,
                                        state.blendConstants,
                                        i);
        const float fDst  = dst[i]
                            * getFactor(bAlpha ? mode.alphaDstFactor() : mode.colorDstFactor(),
                                        src,
                                        dst,
                                        state.blendConstants,
                                        i);
        float       value = 0.0F;

        switch (bAlpha ? mode.alphaBlendOp() : mode.colorBlendOp()) {
          case VK_BLEND_OP_SUBTRACT        : value = fSrc - fDst; break;
          case VK_BLEND_OP_REVERSE_SUBTRACT: value = fDst - fSrc; break;
          case VK_BLEND_OP_MIN             : value = dakt::min(src[i], dst[i]); break;
          case VK_BLEND_OP_MAX             : value = dakt::max(src[i], dst[i]); break;
          default                          : value = fSrc + fDst; break;
        }

        result[i] = quantize(value);
      }

      return result;
    }

    /// @returns What a normalized format with 8 bits stores
    [[nodiscard]] static auto quantize(float value) noexcept -> float {
      return dakt::round(dakt::clamp(value, 0.0F, 1.0F) * kColorSteps) / kColorSteps;
    }

  private:
    [[nodiscard]] static auto applyLogicOp(VkLogicOp op, float src, float dst) noexcept -> float {
      const auto Src    = static_cast<uint32t>(dakt::lround(src * kColorSteps));
      const auto Dst    = static_cast<uint32t>(dakt::lround(dst * kColorSteps));
      uint32t    result = Src;

      switch (op) {
        case VK_LOGIC_OP_AND   : result = Src & Dst; break;
        case VK_LOGIC_OP_OR    : result = Src | Dst; break;
        case VK_LOGIC_OP_XOR   : result = Src ^ Dst; break;
        case VK_LOGIC_OP_INVERT: result = ~Dst & samples::kCodeMask; break;
        default                : break;
      }

      return static_cast<float>(result) / kColorSteps;
    }
};

/// @brief Resources for draws, the state that a context has, and a model of the render targets
///
/// Only tells the context about state that differs from the last draw, as the frontend does. That
/// is what shows a dirty flag that is missing.
class Scene {

  public:
    Scene(const Rc<SwvkDevice>& device, SampleIo& io, const SceneOptions& options = {})
        : m_context(device)
        , m_programs(device)
        , m_io(&io)
        , m_samples(static_cast<uint32t>(options.samples)) {
      for (usize i = 0U; i < options.targets; i++) {
        m_targets.push_back(createImage({.samples = options.samples}));
      }

      m_depth.push_back(createImage({.format = options.depth, .samples = options.samples}));

      m_textures.reserve(kTextures);

      for (usize i = 0U; i < kTextures; i++) {
        // Different contents, since shaders read the last layer, which has its own pattern
        m_textures.push_back(createImage({.layers = static_cast<uint32t>(i) + 1U}));
      }

      for (uint32t i = 0U; i < kBufferCount; i++) {
        createVertexBuffers(i);
        createConstantBuffers(i);
      }

      SwvkSamplerKey key;
      key.setFilter(VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST);
      key.setAddressModes(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                          VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                          VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
      key.setLodRange(0.0F, 0.0F, 0.0F);
      m_sampler = device->createSampler(key);
      m_context->bindResourceSampler(
        VK_SHADER_STAGE_FRAGMENT_BIT, kTextureSlot, Rc<SwvkSampler>(m_sampler));

      measureBias();
    }

    [[nodiscard]] auto context() noexcept -> Recording& { return m_context; }

    [[nodiscard]] auto device() const noexcept -> SwvkDevice& { return m_context.device(); }

    [[nodiscard]] auto target(usize index) noexcept -> Subject& { return m_targets[index]; }

    [[nodiscard]] auto depth() noexcept -> Subject& { return m_depth.front(); }

    [[nodiscard]] auto programs() noexcept -> Programs& { return m_programs; }

    [[nodiscard]] auto textureCount() const noexcept -> usize {
      // Shaders cannot read multisampled targets as regular textures without a resolve
      return kTextures + (m_samples == 1U ? m_targets.size() : 0U);
    }

    /// @returns The rectangle that a draw without an index buffer shows, without its color
    [[nodiscard]] auto quad(uint32t buffer, uint32t index) const -> const Quad& {
      return m_buffers[buffer].quads[index];
    }

    /// @brief Changes all rectangles of a set of vertex buffers
    void setQuads(uint32t index, dakt::span<const Quad> quads) {
      dakt::ranges::copy(quads, m_buffers[index].quads.begin());
      writeQuads(index);
    }

    /// @brief Changes the colors of a set of vertex buffers in between draws
    /// @param index The set
    /// @param random Source of the colors
    /// @param replace Whether the buffer gets new storage, instead of a copy on the GPU
    void changeColors(uint32t index, Sequence& random, bool replace) {
      VertexBuffers& set = m_buffers[index];

      for (Quad& quad : set.quads) {
        quad.color = randomColor(random);
      }

      const dakt::vector<Color> Colors = makeColors(set.quads);
      replaceContents(set.colors, dakt::as_bytes(dakt::span(Colors)), replace);
      writeInterleaved(set, replace);
      writePacked(set, replace);
    }

    /// @brief Changes the contents of a uniform buffer of the pixel shader in between draws
    void changeConstants(uint32t index, Sequence& random, bool replace) {
      UniformBuffers& set = m_uniforms[index];
      randomizeColors(set, random);
      replaceContents(set.colorBuffer, colorRanges(set), replace);
    }

    /// @brief Draws without an index buffer
    void draw(const State& state, dakt::span<const Call> calls) {
      apply(state);

      dakt::vector<VkDrawIndirectCommand> commands;
      commands.reserve(calls.size());

      for (const Call& call : calls) {
        commands.push_back({.vertexCount   = getVertexCount(state),
                            .instanceCount = call.instanceCount,
                            .firstVertex   = call.quad * kQuadVertices,
                            .firstInstance = call.firstInstance});
        repeat(state, call, call.quad);
      }

      m_context->draw(commands);
    }

    void draw(const State& state, uint32t quad) {
      const Call Single = {.quad = quad};
      draw(state, dakt::span(&Single, 1U));
    }

    /// @brief Sets everything up and draws no vertices
    void drawNothing(const State& state) {
      constexpr VkDrawIndirectCommand kNothing = {
       .vertexCount = 0U, .instanceCount = 1U, .firstVertex = 0U, .firstInstance = 0U};
      apply(state);
      m_context->draw(dakt::span(&kNothing, 1U));
    }

    /// @brief Draws with the index buffer, which has the rectangles in another order
    void drawIndexed(const State& state, dakt::span<const Call> calls) {
      apply(state);

      dakt::vector<VkDrawIndexedIndirectCommand> commands;
      commands.reserve(calls.size());

      for (const Call& call : calls) {
        const uint32t Slot = call.quad % kIndexedQuads;

        commands.push_back({.indexCount    = getVertexCount(state),
                            .instanceCount = call.instanceCount,
                            .firstIndex    = Slot * kQuadVertices,
                            .vertexOffset = static_cast<int32t>((call.quad - Slot) * kQuadVertices),
                            .firstInstance = call.firstInstance});
        repeat(state, call, getStoredQuad(state, call.quad));
      }

      m_context->drawIndexed(commands);
    }

    void drawIndexed(const State& state, uint32t quad) {
      const Call Single = {.quad = quad};
      drawIndexed(state, dakt::span(&Single, 1U));
    }

    /// @brief Waits until optimized pipelines have replaced all linked ones
    /// @returns Whether that happened in time
    [[nodiscard]] auto waitForPipelines() const -> bool {
      const auto  Deadline = dakt::chrono::steady_clock::now() + dakt::chrono::minutes(2);
      const auto& manager  = device().objects().pipelineManager();

      while (dakt::chrono::steady_clock::now() < Deadline) {
        const SwvkPipelineWorkerStats Stats = manager.getWorkerStats();

        if (Stats.tasksCompleted == Stats.tasksTotal) {
          return true;
        }

        this_thread::yield();
      }

      return false;
    }

    using ShadeFn = dakt::function<Color(const Color&, const Position&)>;

    /// @brief Sets the part of the pixel shader that depends on what the test has bound
    /// @param shade Called with the color of the vertices and the position. Returns the color.
    void               setShading(ShadeFn shade) { m_shade = dakt::move(shade); }

    [[nodiscard]] auto io() const noexcept -> SampleIo& { return *m_io; }

    [[nodiscard]] auto sampler() const noexcept -> const Rc<SwvkSampler>& { return m_sampler; }

    /// @brief Tells the context about a state without drawing
    void setState(const State& state) { apply(state); }

    /// @returns Whether a draw gives other pixels with another state
    [[nodiscard]] auto isDifferent(const State& a, const State& b, uint32t quad, bool indexed)
      -> bool {
      const dakt::vector<Subject> Targets = m_targets;
      const dakt::vector<Subject> Depth   = m_depth;

      const Call                  Single  = {.quad = quad};
      repeat(a, Single, indexed ? getStoredQuad(a, quad) : quad);
      const dakt::vector<Subject> FirstTargets = dakt::exchange(m_targets, Targets);
      const dakt::vector<Subject> FirstDepth   = dakt::exchange(m_depth, Depth);
      repeat(b, Single, indexed ? getStoredQuad(b, quad) : quad);

      const bool bSame = isSame(m_targets, FirstTargets) && isSame(m_depth, FirstDepth);
      m_targets        = Targets;
      m_depth          = Depth;
      return !bSame;
    }

    /// @brief Forgets what the context was told, so that the next draw sets everything
    void reset() noexcept { m_applied.reset(); }

    /// @returns Whether @ref State::hasExactBias makes a difference
    [[nodiscard]] auto canChangeBiasUnit() const noexcept -> bool {
      constexpr float kTolerance = 0.1F * kBiasUnit;

      return device().features().extDepthBiasControl.depthBiasExact
             != VK_FALSE
             && dakt::abs(m_bias_unit - kBiasUnit)
             > kTolerance;
    }

    /// @returns All images that the draws change
    [[nodiscard]] auto subjects() const -> dakt::vector<const Subject*> {
      dakt::vector<const Subject*> result;
      result.reserve(m_targets.size() + 1U);

      for (const Subject& subject : m_targets) {
        result.push_back(&subject);
      }

      result.push_back(&m_depth.front());
      return result;
    }

    /// @brief Submits everything and compares all render targets with the model
    void compare(Checker& checker, dakt::string_view what) {
      samples::compare(checker, *m_io, m_context, subjects(), what);
      // The commands that read the images have unbound everything but the state of the client
    }

    [[nodiscard]] static auto randomColor(Sequence& random) -> Color {
      const auto Component = [&random]() -> float {
        return static_cast<float>(random.next(samples::kCodeMask + 1U)) / kColorSteps;
      };

      // Alpha is 0 or 1, so that it selects the source or the destination, and alpha to coverage
      // is the same everywhere
      return {Component(), Component(), Component(), random.next(2U) != 0U ? 1.0F : 0.0F};
    }

  private:
    static constexpr usize   kTextures      = 2U;
    static constexpr uint32t kIndexedQuads  = kQuadCount / 2U;
    static constexpr uint32t kInstances     = 4U;
    static constexpr uint32t kListVertices  = 6U;
    static constexpr uint32t kStripVertices = 4U;

    using Bytes                             = dakt::span<const dakt::byte>;

    /// @brief A vertex of the interleaved layout
    struct Vertex {
        Vector position = {};
        Color  color    = {};
    };

    struct VertexBuffers {
        dakt::array<Quad, kQuadCount> quads;
        Rc<SwvkBuffer>                positions;
        Rc<SwvkBuffer>                colors;
        Rc<SwvkBuffer>                packed;
        Rc<SwvkBuffer>                interleaved;
        Rc<SwvkBuffer>                indices16;
        Rc<SwvkBuffer>                indices32;
        /// Offset and color of each instance
        dakt::array<Vertex, kInstances> instances;
        Rc<SwvkBuffer>                  instanceBuffer;
    };

    struct UniformBuffers {
        dakt::array<Vector, kEntryCount> offsets = {};
        dakt::array<Color, kEntryCount>  colors  = {};
        Rc<SwvkBuffer>                   offsetBuffer;
        Rc<SwvkBuffer>                   colorBuffer;
    };

    /// @brief A vertex buffer binding
    struct Stream {
        uint32t            binding = 0U;
        Rc<SwvkBuffer>     buffer;
        VkDeviceSize       offset                                                 = 0U;
        uint32t            stride                                                 = 0U;

        [[nodiscard]] auto operator==(const Stream& other) const noexcept -> bool = default;
    };

    Recording                                 m_context;
    Programs                                  m_programs;
    SampleIo*                                 m_io        = nullptr;
    uint32t                                   m_samples   = 1U;
    float                                     m_bias_unit = kBiasUnit;

    dakt::vector<Subject>                     m_targets;
    dakt::vector<Subject>                     m_depth;
    dakt::vector<Subject>                     m_textures;
    dakt::array<VertexBuffers, kBufferCount>  m_buffers;
    dakt::array<UniformBuffers, kBufferCount> m_uniforms;
    Rc<SwvkSampler>                           m_sampler;

    ShadeFn                                   m_shade;

    /// What the context knows
    dakt::optional<State> m_applied;
    dakt::vector<Stream>  m_streams;

    /// @brief Finds out what a constant depth bias of 1 does
    ///
    /// For a depth buffer with integers, it may be up to twice the difference of two values.
    void measureBias() {
      constexpr float kBias = 1'048'576.0F;

      State           state;
      state.depthStencil                = State::makeDepthTest(VK_COMPARE_OP_ALWAYS, true);
      state.depthBias.depthBiasConstant = kBias;
      m_bias_unit                       = kBiasUnit;
      draw(state, 0U);

      const Quad&             quad    = m_buffers[0U].quads[0U];
      const SampleIo::Pending Pending = m_io->read(*m_context, m_depth.front().image);
      const Position          Inside  = {
       .x = static_cast<uint32t>(quad.left) + 1U,
       .y = static_cast<uint32t>(quad.top) + 1U,
      };

      m_context.finish();
      Contents found        = Pending.get();
      m_bias_unit           = (found.at(samples::kDepthAspect, Inside)[0U] - quad.depth) / kBias;

      // Nothing else was wrong, so this is what the model should have
      m_depth.front().model = dakt::move(found);
    }

    [[nodiscard]] static auto getVertexCount(const State& state) noexcept -> uint32t {
      return state.strip ? kStripVertices : kListVertices;
    }

    /// @returns The rectangle that a draw with an index buffer shows
    [[nodiscard]] static auto getStoredQuad(const State& state, uint32t quad) noexcept -> uint32t {
      // The buffers only have the first half. The rest needs an offset.
      const uint32t Slot = quad % kIndexedQuads;
      return getIndexedQuad(state.indices, Slot) + (quad - Slot);
    }

    /// @returns The rectangle that an index buffer has at a position
    [[nodiscard]] static auto getIndexedQuad(uint32t buffer, uint32t slot) noexcept -> uint32t {
      return buffer == 0U ? kIndexedQuads - 1U - slot : (slot + 3U) % kIndexedQuads;
    }

    [[nodiscard]] auto createImage(samples::ImageDesc desc) -> Subject {
      desc.extent = kTargetSize;
      desc.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      // Everything that the frontend asks for. The context may move an image to new storage.
      desc.usage  = samples::attachmentUsage(desc.format)
                    | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                    | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      return samples::createFilled(*m_io, m_context, desc);
    }

    [[nodiscard]] auto createBuffer(VkDeviceSize         size,
                                    VkBufferUsageFlags   usage,
                                    VkPipelineStageFlags stages,
                                    VkAccessFlags        access) const -> Rc<SwvkBuffer> {
      SwvkBufferCreateInfo info;
      info.size      = size;
      info.usage     = usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      info.stages    = stages | VK_PIPELINE_STAGE_TRANSFER_BIT;
      info.access    = access | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
      info.debugName = "Test buffer";
      return device().createBuffer(
        info, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }

    [[nodiscard]] auto createVertexBuffer(VkDeviceSize size) const -> Rc<SwvkBuffer> {
      return createBuffer(size,
                          VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                          VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                          VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT);
    }

    static void write(const SwvkBuffer& buffer, Bytes data) {
      dakt::memcpy(buffer.mapPtr(0U), data.data(), data.size());
    }

    /// @brief Changes a buffer in between commands
    void replaceContents(const Rc<SwvkBuffer>& buffer, Bytes data, bool replace) {
      if (replace) {
        Rc<SwvkResourceAllocation> storage = buffer->allocateStorage();
        dakt::memcpy(storage->mapPtr(), data.data(), data.size());
        m_context->invalidateBuffer(buffer, dakt::move(storage));
      } else {
        const Rc<SwvkBuffer> Staging = createBuffer(data.size(), 0U, 0U, 0U);
        write(*Staging, data);
        // Not all of it, or it gets new storage as well
        m_context->copyBuffer(buffer, 0U, Staging, 0U, data.size() / 2U);
        m_context->copyBuffer(
          buffer, data.size() / 2U, Staging, data.size() / 2U, data.size() - (data.size() / 2U));
      }
    }

    [[nodiscard]] static auto makePositions(dakt::span<const Quad> quads) -> dakt::vector<Vector> {
      dakt::vector<Vector> result(usize{kQuadCount} * kQuadVertices);

      for (usize i = 0U; i < quads.size(); i++) {
        const Quad& quad   = quads[i];
        const auto  Corner = [&quad](bool right, bool bottom) -> Vector {
          return {toClip(right == quad.clockwise ? quad.right : quad.left, kTargetSize.width),
                  toClip(bottom ? quad.bottom : quad.top, kTargetSize.height),
                  quad.depth,
                  1.0F};
        };

        const auto Vertices = dakt::span(result).subspan(i * kQuadVertices, kQuadVertices);
        Vertices[0U]        = Corner(false, false);
        Vertices[1U]        = Corner(true, false);
        Vertices[2U]        = Corner(false, true);
        // The second triangle of a list, of which a strip needs the first vertex
        Vertices[3U]        = Corner(true, true);
        Vertices[4U]        = Corner(false, true);
        dakt::ranges::fill(Vertices.subspan(4U + 1U), Corner(true, false));
      }

      return result;
    }

    [[nodiscard]] static auto toClip(float value, uint32t size) noexcept -> float {
      return (value / (static_cast<float>(size) * kHalf)) - 1.0F;
    }

    [[nodiscard]] static auto makeColors(dakt::span<const Quad> quads) -> dakt::vector<Color> {
      dakt::vector<Color> result;

      for (const Quad& quad : quads) {
        result.insert(result.end(), kQuadVertices, quad.color);
      }

      return result;
    }

    void writeInterleaved(const VertexBuffers& set, bool replace) {
      const dakt::vector<Vector> Positions = makePositions(set.quads);
      const dakt::vector<Color>  Colors    = makeColors(set.quads);
      dakt::vector<Vertex>       vertices(Positions.size());

      for (usize i = 0U; i < vertices.size(); i++) {
        vertices[i] = {.position = Positions[i], .color = Colors[i]};
      }

      replaceContents(set.interleaved, dakt::as_bytes(dakt::span(vertices)), replace);
    }

    void writePacked(const VertexBuffers& set, bool replace) {
      dakt::vector<dakt::array<uint8t, 4U>> packed;

      for (const Color& color : makeColors(set.quads)) {
        auto& texel = packed.emplace_back();
        dakt::ranges::transform(color, texel.begin(), [](float value) -> uint8t {
          return static_cast<uint8t>(dakt::lround(value * kColorSteps));
        });
      }

      replaceContents(set.packed, dakt::as_bytes(dakt::span(packed)), replace);
    }

    void writeQuads(uint32t index) {
      const VertexBuffers&       set       = m_buffers[index];
      const dakt::vector<Vector> Positions = makePositions(set.quads);
      const dakt::vector<Color>  Colors    = makeColors(set.quads);

      replaceContents(set.positions, dakt::as_bytes(dakt::span(Positions)), true);
      replaceContents(set.colors, dakt::as_bytes(dakt::span(Colors)), true);
      writeInterleaved(set, true);
      writePacked(set, true);
    }

    void createVertexBuffers(uint32t index) {
      constexpr VkDeviceSize kVertices = VkDeviceSize{kQuadCount} * kQuadVertices;

      VertexBuffers&         set       = m_buffers[index];
      Sequence               random;

      for (uint32t i = 0U; i <= index; i++) {
        // Another start for each buffer
        static_cast<void>(random.next(2U));
      }

      set.quads          = randomQuads(random);
      set.positions      = createVertexBuffer(kVertices * sizeof(Vector));
      set.colors         = createVertexBuffer(kVertices * sizeof(Color));
      set.packed         = createVertexBuffer(kVertices * sizeof(uint32t));
      set.interleaved    = createVertexBuffer(kVertices * sizeof(Vertex));
      set.instanceBuffer = createVertexBuffer(sizeof(set.instances));

      for (uint32t i = 0U; i < kInstances; i++) {
        const float fSign = index == 0U ? 1.0F : -1.0F;
        // Whole pixels
        set.instances[i]  = {
         .position = {fSign * static_cast<float>(i * 4U) / static_cast<float>(kTargetSize.width),
                      static_cast<float>(i * 2U) / static_cast<float>(kTargetSize.height),
                      0.0F, 0.0F},
         .color    = randomTint(random),
        };
      }

      write(*set.instanceBuffer, dakt::as_bytes(dakt::span(set.instances)));

      set.indices16 = createIndexBuffer<uint16t>(index);
      set.indices32 = createIndexBuffer<uint32t>(index);
      writeQuads(index);
    }

    template <typename T>
    [[nodiscard]] auto createIndexBuffer(uint32t index) const -> Rc<SwvkBuffer> {
      dakt::vector<T> indices;

      for (uint32t slot = 0U; slot < kIndexedQuads; slot++) {
        for (uint32t i = 0U; i < kQuadVertices; i++) {
          indices.push_back(static_cast<T>((getIndexedQuad(index, slot) * kQuadVertices) + i));
        }
      }

      const Bytes    Data   = dakt::as_bytes(dakt::span(indices));
      Rc<SwvkBuffer> buffer = createBuffer(Data.size(),
                                           VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                           VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                                           VK_ACCESS_INDEX_READ_BIT);
      write(*buffer, Data);
      return buffer;
    }

    /// @returns A color without alpha, which would change the coverage
    [[nodiscard]] static auto randomTint(Sequence& random) -> Color {
      constexpr uint32t kSteps = 64U;
      const auto        Next   = [&random]() -> float {
        return static_cast<float>(random.next(kSteps)) / kColorSteps;
      };

      return {Next(), Next(), Next(), 0.0F};
    }

    static void randomizeColors(UniformBuffers& set, Sequence& random) {
      dakt::ranges::generate(set.colors, [&random]() -> Color { return randomTint(random); });
    }

    /// @returns The contents of the uniform buffer of the pixel shader, which reads a second vector
    [[nodiscard]] static auto colorRanges(const UniformBuffers& set) -> Bytes {
      static dakt::vector<Color> data;
      data.assign(kEntryCount * kRangeSize / sizeof(Color), Color{1.0F, 1.0F, 1.0F, 1.0F});

      for (usize i = 0U; i < kEntryCount; i++) {
        data[(i * kRangeSize / sizeof(Color)) + 1U] = set.colors[i];
      }

      return dakt::as_bytes(dakt::span(data));
    }

    void createConstantBuffers(uint32t index) {
      constexpr VkDeviceSize kSize  = kEntryCount * kRangeSize;
      constexpr float        kPixel = 2.0F / static_cast<float>(kTargetSize.width);

      UniformBuffers&        set    = m_uniforms[index];
      Sequence               random;
      randomizeColors(set, random);

      if (index != 0U) {
        randomizeColors(set, random);
      }

      dakt::vector<Vector> offsets(kSize / sizeof(Vector));

      for (usize i = 0U; i < kEntryCount; i++) {
        set.offsets[i] = {static_cast<float>(i + (usize{3U} * index)) * kPixel, 0.0F, 0.0F, 0.0F};
        offsets[i * kRangeSize / sizeof(Vector)] = set.offsets[i];
      }

      set.offsetBuffer = createBuffer(kSize,
                                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                      VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                                      VK_ACCESS_UNIFORM_READ_BIT);
      set.colorBuffer  = createBuffer(kSize,
                                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                      VK_ACCESS_UNIFORM_READ_BIT);
      write(*set.offsetBuffer, dakt::as_bytes(dakt::span(offsets)));
      write(*set.colorBuffer, colorRanges(set));
    }

    [[nodiscard]] static auto randomQuads(Sequence& random) -> dakt::array<Quad, kQuadCount> {
      constexpr float               kFraction  = 0.2F;
      constexpr uint32t             kMinSize   = 3U;
      constexpr uint32t             kDepths    = 11U;
      constexpr float               kDepthStep = 1.0F / 16.0F;

      dakt::array<Quad, kQuadCount> quads;

      for (Quad& quad : quads) {
        const uint32t Left   = random.next(kTargetSize.width - kMinSize);
        const uint32t Top    = random.next(kTargetSize.height - kMinSize);
        const uint32t Width  = kMinSize + random.next(kTargetSize.width - kMinSize - Left);
        const uint32t Height = kMinSize + random.next(kTargetSize.height - kMinSize - Top);

        quad                 = {
         .left      = static_cast<float>(Left) + kFraction,
         .top       = static_cast<float>(Top) + kFraction,
         .right     = static_cast<float>(Left + Width) + kFraction,
         .bottom    = static_cast<float>(Top + Height) + kFraction,
         .depth     = static_cast<float>(random.next(kDepths) + 3U) * kDepthStep,
         .color     = randomColor(random),
         .clockwise = random.next(3U) != 0U,
        };
      }

      return quads;
    }

    // What the context is told

    void apply(const State& state) {
      const State* pOld = m_applied ? &*m_applied : nullptr;

      applyShaders(state, pOld);
      applyTargets(state, pOld);
      applyVertexInput(state, pOld);
      applyRasterizer(state, pOld);
      applyOutput(state, pOld);
      applyResources(state, pOld);

      m_applied = state;
    }

    void applyShaders(const State& state, const State* old) {
      if (old != nullptr && old->features == state.features) {
        return;
      }

      const Program& program = m_programs.get(state.features);

      for (const Rc<SwvkShader>& shader : {program.vs, program.fs}) {
        if (shader != nullptr && shader->needsCompile()) {
          device().requestCompileShader(shader);
        }
      }

      m_context->bindShader<VK_SHADER_STAGE_VERTEX_BIT>(Rc<SwvkShader>(program.vs));
      m_context->bindShader<VK_SHADER_STAGE_FRAGMENT_BIT>(Rc<SwvkShader>(program.fs));
    }

    void applyTargets(const State& state, const State* old) {
      if (old
          != nullptr
          && old->target
          == state.target
          && old->secondTarget
          == state.secondTarget
          && old->hasDepth
          == state.hasDepth
          && old->feedbackLoop
          == state.feedbackLoop) {
        return;
      }

      SwvkRenderTargets targets;

      if (state.target) {
        targets.color[0U].view = samples::createView(*m_targets[*state.target].image);
      }

      if (state.secondTarget) {
        targets.color[1U].view = samples::createView(*m_targets[*state.secondTarget].image);
      }

      if (state.hasDepth) {
        targets.depth.view = samples::createView(*m_depth.front().image);
      }

      m_context->bindRenderTargets(dakt::move(targets), state.feedbackLoop);
    }

    void applyVertexInput(const State& state, const State* old) {
      const bool bInstanced = state.features.test(Feature::kInstanced);

      if (old
          == nullptr
          || old->layout
          != state.layout
          || old->features.test(Feature::kInstanced)
          != bInstanced
          || old->divisor
          != state.divisor) {
        applyLayout(state, bInstanced);
      }

      for (const Stream& stream : getStreams(state)) {
        applyStream(stream);
      }

      const VertexBuffers& set = m_buffers[state.indices];

      if (old == nullptr || old->indices != state.indices || old->indexType != state.indexType) {
        m_context->bindIndexBuffer(
          SwvkBufferSlice(state.indexType == VK_INDEX_TYPE_UINT16 ? set.indices16 : set.indices32),
          state.indexType);
      }

      if (old == nullptr || old->strip != state.strip) {
        m_context->setInputAssemblyState(SwvkInputAssemblyState(
          state.strip ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
          false));
      }
    }

    /// Bindings of the instance data, and of the other ones in the last layout
    static constexpr uint32t kInstanceBinding      = 9U;
    static constexpr uint32t kOtherPositionBinding = 6U;
    static constexpr uint32t kOtherColorBinding    = 3U;

    void                     applyLayout(const State& state, bool instanced) {
      constexpr VkFormat            kVector   = VK_FORMAT_R32G32B32A32_SFLOAT;
      constexpr uint32t             kSize     = sizeof(Vector);

      const bool                    bOther    = state.layout == Layout::kOtherSlots;
      const bool                    bPacked   = state.layout == Layout::kPacked;
      const bool                    bOverlap  = state.layout == Layout::kOverlapping;
      const bool                    bOne      = state.layout == Layout::kInterleaved;
      const uint32t                 FirstSlot = bOther ? kOtherPositionBinding : 0U;
      const uint32t                 ColorSlot = bOther ? kOtherColorBinding : 1U;

      dakt::vector<SwvkVertexInput> attributes;
      dakt::vector<SwvkVertexInput> bindings;

      const auto                    Attribute =
        [&attributes](uint32t location, uint32t binding, VkFormat format, uint32t offset) -> void {
        attributes.emplace_back(SwvkVertexAttribute{
         .location = location, .binding = binding, .format = format, .offset = offset});
      };

      Attribute(kPositionInput, FirstSlot, kVector, 0U);
      Attribute(kColorInput,
                bOne ? FirstSlot : ColorSlot,
                bPacked ? VK_FORMAT_R8G8B8A8_UNORM : kVector,
                bOne || bOverlap ? kSize : 0U);

      bindings.emplace_back(
        SwvkVertexBinding{.binding = FirstSlot, .extent = bOne ? 2U * kSize : kSize});

      if (!bOne) {
        const uint32t Extent = bOverlap ? 2U * kSize : kSize;
        bindings.emplace_back(SwvkVertexBinding{
         .binding = ColorSlot, .extent = bPacked ? static_cast<uint32t>(sizeof(uint32t)) : Extent});
      }

      if (instanced) {
        Attribute(kOffsetInput, kInstanceBinding, kVector, 0U);
        Attribute(kTintInput, kInstanceBinding, kVector, kSize);
        bindings.emplace_back(SwvkVertexBinding{.binding   = kInstanceBinding,
                                                .extent    = 2U * kSize,
                                                .inputRate = VK_VERTEX_INPUT_RATE_INSTANCE,
                                                .divisor   = state.divisor});
      }

      m_context->setInputLayout(attributes, bindings);
    }

    [[nodiscard]] auto getStreams(const State& state) const -> dakt::vector<Stream> {
      constexpr uint32t    kSize     = sizeof(Vector);

      const VertexBuffers& positions = m_buffers[state.positions];
      const VertexBuffers& colors    = m_buffers[state.colors];
      const VkDeviceSize   First     = VkDeviceSize{state.colorShift} * kQuadVertices;

      dakt::vector<Stream> result;

      switch (state.layout) {
        case Layout::kInterleaved:
          result.push_back(
            {.binding = 0U, .buffer = positions.interleaved, .offset = 0U, .stride = 2U * kSize});
          break;

        case Layout::kPacked:
          result.push_back(
            {.binding = 0U, .buffer = positions.positions, .offset = 0U, .stride = kSize});
          result.push_back({.binding = 1U,
                            .buffer  = colors.packed,
                            .offset  = First * sizeof(uint32t),
                            .stride  = sizeof(uint32t)});
          break;

        default:
          {
            const bool bOther = state.layout == Layout::kOtherSlots;
            result.push_back({.binding = bOther ? kOtherPositionBinding : 0U,
                              .buffer  = positions.positions,
                              .offset  = 0U,
                              .stride  = kSize});
            result.push_back({.binding = bOther ? kOtherColorBinding : 1U,
                              .buffer  = colors.colors,
                              .offset  = First * kSize,
                              .stride  = state.layout == Layout::kConstant ? 0U : kSize});
          }
      }

      if (state.features.test(Feature::kInstanced)) {
        result.push_back({.binding = kInstanceBinding,
                          .buffer  = m_buffers[state.instances].instanceBuffer,
                          .offset  = 0U,
                          .stride  = sizeof(Vertex)});
      }

      return result;
    }

    void applyStream(const Stream& stream) {
      const VkDeviceSize Length = stream.buffer->info().size - stream.offset;
      const auto         Entry  = dakt::ranges::find(m_streams, stream.binding, &Stream::binding);

      if (Entry == m_streams.end()) {
        m_streams.push_back(stream);
      } else if (*Entry == stream) {
        return;
      } else if (Entry->buffer == stream.buffer) {
        *Entry = stream;
        m_context->bindVertexBufferRange(stream.binding, stream.offset, Length, stream.stride);
        return;
      } else {
        *Entry = stream;
      }

      m_context->bindVertexBuffer(
        stream.binding, SwvkBufferSlice(stream.buffer, stream.offset, Length), stream.stride);
    }

    void applyRasterizer(const State& state, const State* old) {
      if (old == nullptr || !isSame(old->viewport, state.viewport)) {
        m_context->setViewports(dakt::span(&state.viewport, 1U));
      }

      if (old
          == nullptr
          || old->cullMode
          != state.cullMode
          || old->frontFace
          != state.frontFace
          || old->depthClip
          != state.depthClip
          || old->centerSamples
          != state.centerSamples) {
        SwvkRasterizerState rasterizer;
        rasterizer.setCullMode(state.cullMode);
        rasterizer.setFrontFace(state.frontFace);
        rasterizer.setDepthClip(state.depthClip);
        rasterizer.setSampleCount(state.centerSamples ? VK_SAMPLE_COUNT_1_BIT
                                                      : VkSampleCountFlags{0U});
        m_context->setRasterizerState(rasterizer);
      }

      if (old
          == nullptr
          || old->sampleMask
          != state.sampleMask
          || old->alphaToCoverage
          != state.alphaToCoverage) {
        SwvkMultisampleState multisample;
        multisample.setSampleMask(static_cast<uint16t>(state.sampleMask));
        multisample.setAlphaToCoverage(state.alphaToCoverage);
        m_context->setMultisampleState(multisample);
      }

      SwvkDepthBiasRepresentation representation;
      SwvkDepthBias               bias = state.depthBias;

      if (state.hasExactBias) {
        representation.depthBiasExact = VK_TRUE;
      } else {
        bias.depthBiasConstant *= kBiasUnit / m_bias_unit;
      }

      if (state.rawBias != 0.0F) {
        bias.depthBiasConstant = state.rawBias;
      }

      m_context->setDepthBiasRepresentation(representation);
      m_context->setDepthBias(bias);
    }

    void applyOutput(const State& state, const State* old) {
      // These methods look for changes themselves
      m_context->setDepthBounds(state.depthBounds);
      m_context->setBlendConstants(state.blendConstants);
      m_context->setStencilReference(state.stencilReference);
      m_context->setDepthStencilState(state.depthStencil);

      if (old == nullptr || !isSame(old->blend, state.blend)) {
        m_context->setBlendMode(0U, state.blend);
      }

      if (old == nullptr || !isSame(old->secondBlend, state.secondBlend)) {
        m_context->setBlendMode(1U, state.secondBlend);
      }

      if (old == nullptr || old->hasLogicOp != state.hasLogicOp || old->logicOp != state.logicOp) {
        SwvkLogicOpState logicOp;
        logicOp.setLogicOp(state.hasLogicOp, state.logicOp);
        m_context->setLogicOpState(logicOp);
      }
    }

    [[nodiscard]] static auto isSame(dakt::span<const Subject> a, dakt::span<const Subject> b)
      -> bool {
      return dakt::ranges::equal(a, b, [](const Subject& first, const Subject& second) -> bool {
        Contents contents = first.model;
        bool     same     = true;

        contents.forEach(
          [&](VkImageAspectFlags aspect, const Position& at, const Color& value) -> void {
            same = same && value == second.model.at(aspect, at);
          });
        return same;
      });
    }

    [[nodiscard]] static auto isSame(const SwvkViewport& a, const SwvkViewport& b) noexcept
      -> bool {
      using Words = dakt::array<uint32t, sizeof(SwvkViewport) / sizeof(uint32t)>;
      return dakt::bit_cast<Words>(a) == dakt::bit_cast<Words>(b);
    }

    [[nodiscard]] static auto isSame(const SwvkBlendMode& a, const SwvkBlendMode& b) noexcept
      -> bool {
      return dakt::bit_cast<uint32t>(a) == dakt::bit_cast<uint32t>(b);
    }

    void applyResources(const State& state, const State* old) {
      if (old == nullptr || old->vsConstants != state.vsConstants) {
        m_context->bindUniformBuffer(
          VK_SHADER_STAGE_VERTEX_BIT,
          kVsConstantSlot,
          state.vsConstants
            ? SwvkBufferSlice(m_uniforms[*state.vsConstants].offsetBuffer, kRangeSize, kRangeSize)
            : SwvkBufferSlice());
      }

      const VkDeviceSize Offset = state.psRange * kRangeSize;

      if (old == nullptr || old->psConstants != state.psConstants) {
        m_context->bindUniformBuffer(
          VK_SHADER_STAGE_FRAGMENT_BIT,
          kPsConstantSlot,
          state.psConstants
            ? SwvkBufferSlice(m_uniforms[*state.psConstants].colorBuffer, Offset, kRangeSize)
            : SwvkBufferSlice());
      } else if (old->psRange != state.psRange && state.psConstants) {
        m_context->bindUniformBufferRange(
          VK_SHADER_STAGE_FRAGMENT_BIT, kPsConstantSlot, Offset, kRangeSize);
      }

      if (old == nullptr || old->vsPushData != state.vsPushData) {
        m_context->pushData(
          VK_SHADER_STAGE_VERTEX_BIT, 0U, dakt::as_bytes(dakt::span(state.vsPushData)));
      }

      if (old == nullptr || old->psPushData != state.psPushData) {
        m_context->pushData(
          VK_SHADER_STAGE_ALL_GRAPHICS, 0U, dakt::as_bytes(dakt::span(state.psPushData)));
      }

      m_context->setSpecConstants(kSpecConstantId, dakt::span(&state.specConstant, 1U));

      if (old == nullptr || old->texture != state.texture) {
        m_context->bindResourceImageView(
          VK_SHADER_STAGE_FRAGMENT_BIT,
          kTextureSlot,
          state.texture ? createTextureView(*getTexture(*state.texture).image) : nullptr);
      }
    }

    [[nodiscard]] auto getTexture(usize index) const noexcept -> const Subject& {
      return index < kTextures ? m_textures[index] : m_targets[index - kTextures];
    }

    /// @returns A view of the last layer
    [[nodiscard]] static auto createTextureView(SwvkImage& image) -> Rc<SwvkImageView> {
      SwvkImageViewKey key;
      key.viewType   = VK_IMAGE_VIEW_TYPE_2D;
      key.format     = image.info().format;
      key.usage      = VK_IMAGE_USAGE_SAMPLED_BIT;
      key.layout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      key.aspects    = VK_IMAGE_ASPECT_COLOR_BIT;
      key.mipCount   = 1U;
      key.layerIndex = static_cast<uint16t>(image.info().numLayers - 1U);
      key.layerCount = 1U;
      return image.createView(key);
    }

    // The model

    /// @brief A rectangle in the coordinates of the framebuffer
    struct Area {
        float left    = 0.0F;
        float top     = 0.0F;
        float right   = 0.0F;
        float bottom  = 0.0F;
        float depth   = 0.0F;
        bool  isFront = true;
    };

    [[nodiscard]] auto getColor(const State& state, uint32t quad) const -> Color {
      if (state.layout == Layout::kInterleaved) {
        return m_buffers[state.positions].quads[quad].color;
      }

      const uint32t Index = (state.layout == Layout::kConstant ? 0U : quad) + state.colorShift;
      const auto&   quads = m_buffers[state.colors].quads;

      // Beyond the end of the buffer, vertices read zero
      return Index < quads.size() ? quads[Index].color : Color{};
    }

    [[nodiscard]] static auto add(const Color& a, const Color& b) noexcept -> Color {
      Color result = {};
      dakt::ranges::transform(a, b, result.begin(), dakt::plus());
      return result;
    }

    /// @brief Repeats a draw on the host
    void repeat(const State& state, const Call& call, uint32t quad) {
      if (state.features.test(Feature::kNoPosition)) {
        return;
      }

      for (uint32t i = 0U; i < call.instanceCount; i++) {
        Vector offset = {};
        Color  color  = getColor(state, quad);

        if (state.features.test(Feature::kInstanced)) {
          const uint32t Step = state.divisor != 0U ? i / state.divisor : 0U;
          const Vertex& vertex =
            m_buffers[state.instances].instances[(call.firstInstance + Step) % kInstances];
          offset = add(offset, vertex.position);
          color  = add(color, vertex.color);
        }

        if (state.features.test(Feature::kVsConstants) && state.vsConstants) {
          // The bound range starts at the second one
          offset = add(offset, m_uniforms[*state.vsConstants].offsets[1U]);
        }

        if (state.features.test(Feature::kVsPushData)) {
          color = add(color, state.vsPushData);
        }

        rasterize(state, m_buffers[state.positions].quads[quad], offset, color);
      }
    }

    [[nodiscard]] static auto
    transform(const State& state, const Quad& quad, const Vector& offset) noexcept -> Area {
      const VkViewport& viewport = state.viewport.viewport;
      const auto        X        = [&](float value) -> float {
        const float fClip = toClip(value, kTargetSize.width) + offset[0U];
        return viewport.x + ((fClip + 1.0F) * viewport.width * kHalf);
      };
      const auto Y = [&](float value) -> float {
        const float fClip = toClip(value, kTargetSize.height) + offset[1U];
        return viewport.y + ((fClip + 1.0F) * viewport.height * kHalf);
      };

      const bool bFlipped = viewport.height < 0.0F;

      return {
       .left    = X(quad.left),
       .top     = Y(bFlipped ? quad.bottom : quad.top),
       .right   = X(quad.right),
       .bottom  = Y(bFlipped ? quad.top : quad.bottom),
       .depth   = viewport.minDepth + (quad.depth * (viewport.maxDepth - viewport.minDepth)),
       .isFront = (quad.clockwise != bFlipped) == (state.frontFace == VK_FRONT_FACE_CLOCKWISE),
      };
    }

    /// @returns Whether a point is in the viewport and the scissor rectangle
    [[nodiscard]] static auto isVisible(const State& state, float x, float y) noexcept -> bool {
      const VkViewport& viewport = state.viewport.viewport;
      const VkRect2D&   scissor  = state.viewport.scissor;
      const float       fTop     = dakt::min(viewport.y, viewport.y + viewport.height);
      const float       fBottom  = dakt::max(viewport.y, viewport.y + viewport.height);
      const auto        X        = static_cast<int32t>(x);
      const auto        Y        = static_cast<int32t>(y);

      return x
             > viewport.x
             && x
             < viewport.x
             + viewport.width
             && y
             > fTop
             && y
             < fBottom
             && X
             >= scissor.offset.x
             && X
             < scissor.offset.x
             + static_cast<int32t>(scissor.extent.width)
             && Y
             >= scissor.offset.y
             && Y
             < scissor.offset.y
             + static_cast<int32t>(scissor.extent.height);
    }

    /// @returns Position of a sample in its pixel
    [[nodiscard]] auto getSamplePosition(const State& state, uint32t sample) const noexcept
      -> dakt::array<float, 2U> {

      constexpr auto kPositions = dakt::to_array<dakt::array<float, 2U>>({
       {0.375F, 0.125F},
       {0.875F, 0.375F},
       {0.125F, 0.625F},
       {0.625F, 0.875F},
      });

      return m_samples == 1U || state.centerSamples ? dakt::array{kHalf, kHalf}
                                                    : kPositions[sample];
    }

    void rasterize(const State& state, const Quad& quad, const Vector& offset, const Color& color) {
      Area Rect = transform(state, quad, offset);

      if ((state.cullMode & (Rect.isFront ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT))
          != 0U
          || (state.depthClip && (quad.depth < 0.0F || quad.depth > 1.0F))) {
        return;
      }

      Rect.depth = dakt::clamp(Rect.depth + getDepthBias(state),
                               state.viewport.viewport.minDepth,
                               state.viewport.viewport.maxDepth);

      for (uint32t y = 0U; y < kTargetSize.height; y++) {
        for (uint32t x = 0U; x < kTargetSize.width; x++) {
          Color shaded = shade(state, color, {.x = x, .y = y});

          for (uint32t sample = 0U; sample < m_samples; sample++) {
            if (state.features.test(Feature::kSampleRate) && sample != 0U) {
              shaded[0U] += 1.0F / kColorSteps;
            }

            const auto  Offset   = getSamplePosition(state, sample);
            const float fX       = static_cast<float>(x) + Offset[0U];
            const float fY       = static_cast<float>(y) + Offset[1U];

            const bool  bCovered = fX
                                   > Rect.left
                                   && fX
                                   < Rect.right
                                   && fY
                                   > Rect.top
                                   && fY
                                   < Rect.bottom
                                   && isVisible(state, fX, fY)
                                   && isSampleWritten(state, shaded, sample);

            if (bCovered) {
              writeSample(state, Rect, shaded, {.x = x, .y = y, .sample = sample});
            }
          }
        }
      }
    }

    [[nodiscard]] static auto
    isSampleWritten(const State& state, const Color& color, uint32t sample) noexcept -> bool {
      return (state.sampleMask & (1U << sample))
             != 0U
             && (!state.alphaToCoverage || color[3U] > 0.0F)
             && (!state.features.test(Feature::kSampleMask) || sample == 0U);
    }

    [[nodiscard]] auto getDepthBias(const State& state) const noexcept -> float {
      if (state.rawBias != 0.0F) {
        return state.rawBias * (state.hasExactBias ? kBiasUnit : m_bias_unit);
      }

      const float fBias = state.depthBias.depthBiasConstant * kBiasUnit;

      if (state.depthBias.depthBiasClamp > 0.0F) {
        return dakt::min(fBias, state.depthBias.depthBiasClamp);
      }

      return state.depthBias.depthBiasClamp < 0.0F
               ? dakt::max(fBias, state.depthBias.depthBiasClamp)
               : fBias;
    }

    /// @returns The color of a pixel
    [[nodiscard]] auto shade(const State& state, Color color, const Position& at) const -> Color {
      if (m_shade) {
        color = m_shade(color, at);
      }

      if (state.features.test(Feature::kTexture) && state.texture) {
        const Subject& texture = getTexture(*state.texture);
        const Position Texel   = {
         .x = at.x, .y = at.y, .layer = texture.image->info().numLayers - 1U};
        color = add(color, texture.model.at(samples::kColorAspect, Texel));
      }

      if (state.features.test(Feature::kPsConstants) && state.psConstants) {
        color = add(color, m_uniforms[*state.psConstants].colors[state.psRange]);
      }

      if (state.features.test(Feature::kPsPushData)) {
        color = add(color, state.psPushData);
      }

      if (state.features.test(Feature::kSpecConstant)) {
        color[0U] += static_cast<float>(state.specConstant) / kColorSteps;
      }

      return color;
    }

    /// @returns Whether the sample passes the tests, after updating depth and stencil
    [[nodiscard]] auto testSample(const State& state, const Area& area, const Position& at)
      -> bool {
      constexpr float kTolerance = 1.0E-5F;

      if (!state.hasDepth) {
        return true;
      }

      const SwvkDepthStencilState& ds    = state.depthStencil;
      Contents&                    model = m_depth.front().model;
      float&                       depth = model.at(samples::kDepthAspect, at)[0U];

      if (depth < state.depthBounds.minDepthBounds || depth > state.depthBounds.maxDepthBounds) {
        return false;
      }

      const bool bDepth =
        !ds.depthTest() || passes(ds.depthCompareOp(), area.depth, depth, kTolerance);

      if (ds.stencilTest() && !testStencil(state, area.isFront, bDepth, at)) {
        return false;
      }

      if (bDepth && ds.depthTest() && ds.depthWrite()) {
        depth = area.depth;
      }

      return bDepth;
    }

    [[nodiscard]] auto
    testStencil(const State& state, bool isFront, bool depthPasses, const Position& at) -> bool {
      const SwvkDepthStencilState& ds    = state.depthStencil;
      const SwvkStencilOp          Op    = isFront ? ds.stencilOpFront() : ds.stencilOpBack();
      float&                       value = m_depth.front().model.at(samples::kStencil, at)[0U];
      const auto                   Old   = static_cast<uint32t>(value);
      const uint32t                Mask  = Op.compareMask();
      const bool  bPasses   = passes(Op.compareOp(), state.stencilReference & Mask, Old & Mask);

      VkStencilOp operation = Op.failOp();

      if (bPasses) {
        operation = depthPasses ? Op.passOp() : Op.depthFailOp();
      }

      const uint32t New   = OutputMerger::applyStencilOp(operation, Old, state.stencilReference);
      const uint32t Write = Op.writeMask();
      value               = static_cast<float>((Old & ~Write) | (New & Write));
      return bPasses;
    }

    void writeSample(const State& state, const Area& area, const Color& color, const Position& at) {
      if (!testSample(state, area, at)) {
        return;
      }

      Color src = {};
      dakt::ranges::transform(
        color, src.begin(), [](float value) -> float { return dakt::clamp(value, 0.0F, 1.0F); });

      if (state.target) {
        Color& dst = m_targets[*state.target].model.at(samples::kColorAspect, at);
        dst        = OutputMerger::blend(state, state.blend, src, dst);
      }

      if (state.secondTarget && state.features.test(Feature::kSecondTarget)) {
        dakt::swap(src[0U], src[1U]);
        Color& dst = m_targets[*state.secondTarget].model.at(samples::kColorAspect, at);
        dst        = OutputMerger::blend(state, state.secondBlend, src, dst);
      }
    }
};

} // namespace test::draws

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_CONTEXT_DRAW_HXX
