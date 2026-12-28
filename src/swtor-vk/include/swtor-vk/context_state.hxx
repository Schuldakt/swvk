/// @file context_state.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The state that a context tracks between commands
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_CONTEXT_STATE_HXX
#define SWVK_SWTOR_VK_CONTEXT_STATE_HXX

#include <core/config>
#include <core/flags>

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/renderpass.hxx>
#include <util/small_vector.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Graphics pipeline state flags
///
/// Stores some information on which state of the graphics pipeline has changed and/or needs to be
/// updated. Upstream's flags for compute passes, transform feedback, indirect draws and relaxed
/// barriers are gone with the methods that set them.
enum class SwvkContextFlag : uint64t {
  kGpRenderPassActive         = 1ULL << 0U,  ///< Render pass is currently bound
  kGpRenderPassSuspended      = 1ULL << 1U,  ///< Render pass is currently suspended
  kGpRenderPassSecondaryCmd   = 1ULL << 2U,  ///< Render pass uses secondary command buffer
  kGpRenderPassSideEffects    = 1ULL << 3U,  ///< Render pass has side effects
  kGpRenderPassNeedsFlush     = 1ULL << 4U,  ///< Render pass has pending resolves or discards
  kGpRenderPassUnsynchronized = 1ULL << 5U,  ///< Render pass is not fully serialized
  kGpDirtyRenderTargets       = 1ULL << 6U,  ///< Bound render targets are out of date
  kGpDirtyPipeline            = 1ULL << 7U,  ///< Graphics pipeline binding is out of date
  kGpDirtyPipelineState       = 1ULL << 8U,  ///< Graphics pipeline needs to be recompiled
  kGpDirtyVertexBuffers       = 1ULL << 9U,  ///< Vertex buffer bindings are out of date
  kGpDirtyIndexBuffer         = 1ULL << 10U, ///< Index buffer binding is out of date
  kGpDirtyBlendConstants      = 1ULL << 11U, ///< Blend constants have changed
  kGpDirtyDepthBias           = 1ULL << 12U, ///< Depth bias has changed
  kGpDirtyDepthBounds         = 1ULL << 13U, ///< Depth bounds have changed
  kGpDirtyDepthClip           = 1ULL << 14U, ///< Depth clip state has changed
  kGpDirtyDepthTest           = 1ULL << 15U, ///< Depth test state has changed
  kGpDirtyStencilTest         = 1ULL << 16U, ///< Stencil test state except reference has changed
  kGpDirtyStencilRef          = 1ULL << 17U, ///< Stencil reference has changed
  kGpDirtyMultisampleState    = 1ULL << 18U, ///< Multisample state has changed
  kGpDirtyRasterizerState     = 1ULL << 19U, ///< Cull mode and front face have changed
  kGpDirtySampleLocations     = 1ULL << 20U, ///< Sample locations have changed
  kGpDirtyViewport            = 1ULL << 21U, ///< Viewport state has changed
  kGpDirtySpecConstants       = 1ULL << 22U, ///< Graphics spec constants are out of date
  kGpDirtySpecDataBlock       = 1ULL << 23U, ///< Spec constant fallback data is out of date
  kGpDynamicBlendConstants    = 1ULL << 24U, ///< Blend constants are dynamic
  kGpDynamicDepthBias         = 1ULL << 25U, ///< Depth bias is dynamic
  kGpDynamicDepthBounds       = 1ULL << 26U, ///< Depth bounds are dynamic
  kGpDynamicDepthClip         = 1ULL << 27U, ///< Depth clip state is dynamic
  kGpDynamicDepthTest         = 1ULL << 28U, ///< Depth test is dynamic
  kGpDynamicStencilTest       = 1ULL << 29U, ///< Stencil test state is dynamic
  kGpDynamicMultisampleState  = 1ULL << 30U, ///< Multisample state is dynamic
  kGpDynamicRasterizerState   = 1ULL << 31U, ///< Cull mode and front face are dynamic
  kGpDynamicSampleLocations   = 1ULL << 32U, ///< Sample locations are dynamic
  kGpDynamicVertexStrides     = 1ULL << 33U, ///< Vertex buffer strides are dynamic
  kGpDynamicViewport          = 1ULL << 34U, ///< Viewport is dynamic. Not for rasterizer discard.
  kGpHasPushData              = 1ULL << 35U, ///< Graphics pipeline uses push data
  kGpIndependentSets          = 1ULL << 36U, ///< Pipeline layout was created with independent sets
  kDirtyPushData              = 1ULL << 37U, ///< Push data needs to be updated
};

using SwvkContextFlags = dakt::Flags<SwvkContextFlag>;

/// @brief Binding model implementation
enum class SwvkBindingModel : uint8t {
  kLegacy           = 0U,
  kDescriptorBuffer = 1U,
  kDescriptorHeap   = 2U,
};

/// @brief Context feature bits
///
/// Looked up once, so that drawing does not have to go through the features of the device.
enum class SwvkContextFeature : uint8t {
  kTrackGraphicsPipeline   = 1U << 0U,
  kVariableMultisampleRate = 1U << 1U,
  kDebugUtils              = 1U << 2U,
  kDirectMultiDraw         = 1U << 3U,
  kDescriptorBuffer        = 1U << 4U,
  kDescriptorHeap          = 1U << 5U,
  kDescriptorTemplates     = 1U << 6U,
};

using SwvkContextFeatures = dakt::Flags<SwvkContextFeature>;

/// @brief Index and vertex buffers
struct SwvkVertexInputState {
    SwvkBufferSlice                                     indexBuffer;
    VkIndexType                                         indexType = VK_INDEX_TYPE_UINT32;

    dakt::array<SwvkBufferSlice, kMaxNumVertexBindings> vertexBuffers;
    dakt::array<uint32t, kMaxNumVertexBindings>         vertexStrides = {};
    dakt::array<uint32t, kMaxNumVertexBindings>         vertexExtents = {};
};

/// @brief A viewport and its scissor rectangle
struct SwvkViewport {
    VkViewport viewport = {};
    VkRect2D   scissor  = {};
};

/// @brief Viewports and scissor rectangles, in separate arrays as Vulkan takes them
struct SwvkViewportState {
    uint32t                                   viewportCount = 0U;
    dakt::array<VkViewport, kMaxNumViewports> viewports     = {};
    dakt::array<VkRect2D, kMaxNumViewports>   scissorRects  = {};
};

/// @brief Render targets, and the render pass that is made of them
struct SwvkOutputMergerState {
    /// Points into itself once a render pass was started. Never pass a copy to Vulkan.
    SwvkRenderingInfo renderingInfo;
    /// What the client API has bound
    SwvkRenderTargets renderTargets;
    SwvkRenderPassOps renderPassOps;
    /// What the current or the next render pass uses
    SwvkFramebufferInfo framebufferInfo;
    SwvkAttachmentMask  attachmentMask;
    /// Bounds of what the render pass has rendered to. Empty if low is not less than high.
    VkOffset2D renderAreaLo  = {};
    VkOffset2D renderAreaHi  = {};
    bool       renderLayered = false;

    /// @brief Extends the area that the render pass renders to
    /// @param rect Area to include
    /// @param layered Whether more than the first layer is rendered to
    void adjustRenderArea(const VkRect2D& rect, bool layered) noexcept {
      renderAreaLo = {
       .x = dakt::min(renderAreaLo.x, rect.offset.x),
       .y = dakt::min(renderAreaLo.y, rect.offset.y),
      };
      renderAreaHi = {
       .x = dakt::max(renderAreaHi.x, rect.offset.x + static_cast<int32t>(rect.extent.width)),
       .y = dakt::max(renderAreaHi.y, rect.offset.y + static_cast<int32t>(rect.extent.height)),
      };
      renderLayered = renderLayered || layered;
    }
};

/// @brief Push data, before it is gathered into the layout of a pipeline
struct SwvkPushDataState {
    /// Set by the client API, one block per shader stage
    alignas(uint64t) dakt::array<dakt::byte, kMaxTotalPushDataSize> constantData = {};
    /// Buffer addresses and sampler indices
    alignas(uint64t) dakt::array<dakt::byte, kMaxTotalPushDataSize> resourceData = {};
};

/// @brief Specialization constants
struct SwvkSpecConstantState {
    /// Constants that the bound pipeline uses
    uint32t                                    mask = 0U;
    dakt::array<uint32t, kMaxNumSpecConstants> data = {};

    /// @brief Stores new values
    /// @param index First constant to change
    /// @param values New values, which have to fit
    /// @returns Whether a constant that the bound pipeline uses has a new value
    [[nodiscard]] auto update(uint32t index, dakt::span<const uint32t> values) noexcept -> bool {
      uint32t dirtyMask = 0U;

      for (usize i = 0U; i < values.size(); i++) {
        const usize Constant = index + i;

        if (data[Constant] != values[i]) {
          data[Constant]  = values[i];
          dirtyMask      |= 1U << Constant;
        }
      }

      return (mask & dirtyMask) != 0U;
    }
};

/// @brief Graphics pipeline, and everything it is looked up with
struct SwvkGraphicsPipelineState {
    SwvkGraphicsPipelineStateInfo state;
    SwvkGraphicsPipeline*         pipeline = nullptr;
    SwvkGraphicsPipelineShaders   shaders;
    SwvkSpecConstantState         constants;
    SwvkGraphicsPipelineFlags     flags;
};

/// @brief State that is set with commands instead of being part of the pipeline
struct SwvkDynamicState {
    SwvkBlendConstants          blendConstants;
    SwvkDepthBias               depthBias;
    SwvkDepthBiasRepresentation depthBiasRepresentation;
    SwvkDepthBounds             depthBounds = {.minDepthBounds = 0.0F, .maxDepthBounds = 1.0F};
    SwvkDepthStencilState       depthStencilState;
    uint32t                     stencilReference = 0U;
    VkCullModeFlags             cullMode         = VK_CULL_MODE_BACK_BIT;
    VkFrontFace                 frontFace        = VK_FRONT_FACE_CLOCKWISE;
};

/// @brief A clear or discard that waits for the next render pass
struct SwvkDeferredClear {
    Rc<SwvkImageView>  imageView;
    VkImageAspectFlags discardAspects = 0U;
    VkImageAspectFlags clearAspects   = 0U;
    VkClearValue       clearValue     = {};
};

/// @brief A resolve of an attachment that waits for the end of the render pass
struct SwvkDeferredResolve {
    /// Destination. Null if there is nothing to resolve.
    Rc<SwvkImageView>             imageView;
    uint32t                       layerMask   = 0U;
    VkResolveModeFlagBits         depthMode   = VK_RESOLVE_MODE_NONE;
    VkResolveModeFlagBits         stencilMode = VK_RESOLVE_MODE_NONE;
    VkRenderingAttachmentFlagsKHR flags       = 0U;
};

/// @brief Pipeline state
///
/// Stores all bound shaders, resources, and constant pipeline state objects.
struct SwvkContextState {
    SwvkVertexInputState      vi;
    SwvkViewportState         vp;
    SwvkOutputMergerState     om;
    SwvkPushDataState         pc;
    SwvkDynamicState          dyn;
    SwvkGraphicsPipelineState gp;
};

/// @brief View pair
///
/// Stores a buffer view and an image view. At most one of them is set.
struct SwvkViewPair {
    Rc<SwvkBufferView> bufferView;
    Rc<SwvkImageView>  imageView;
};

/// @brief Deferred clear info
///
/// A clear that is executed in a render pass of its own.
struct SwvkClearInfo {
    Rc<SwvkImageView> view;
    /// For the color or depth aspect
    VkAttachmentLoadOp loadOp         = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    /// For the stencil aspect
    VkAttachmentLoadOp loadOpS        = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    VkClearValue       clearValue     = {};
    VkImageAspectFlags clearAspects   = 0U;
    VkImageAspectFlags discardAspects = 0U;
};

/// @brief Deferred clear batch
class SwvkClearBatch {

  public:
    /// @brief Adds a clear, unless there is none
    void add(dakt::optional<SwvkClearInfo>&& info) {
      if (info.has_value()) {
        m_batch.push_back(*dakt::move(info));
      }
    }

    /// @returns The clears, in the order they were added
    [[nodiscard]] auto entries() const noexcept -> dakt::span<const SwvkClearInfo> {
      return {m_batch.data(), m_batch.size()};
    }

    [[nodiscard]] auto empty() const noexcept -> bool { return m_batch.empty(); }

  private:
    static constexpr usize                      kEmbeddedClears = 16U;

    SmallVector<SwvkClearInfo, kEmbeddedClears> m_batch;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_CONTEXT_STATE_HXX
