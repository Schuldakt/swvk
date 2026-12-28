/// @file graphics.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Graphics pipelines, their variants and the state they are compiled from
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_GRAPHICS_HXX
#define SWVK_SWTOR_VK_GRAPHICS_HXX

#include <core/config>

#include <array>
#include <atomic>
#include <bit>
#include <string>
#include <unordered_map>

#include <core/flags>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <swtor-vk/compute.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;
class SwvkPipelineManager;

// The state structures below contain Vulkan create infos that point at other members of the same
// object. Pass the object that was constructed from the pipeline state to Vulkan, never a copy: a
// copy still points at the original, and is only good for comparisons and as a lookup key.

/// @brief Flags that describe pipeline properties
///
/// Bit 1 is upstream's flag for transform feedback, which is not supported.
enum class SwvkGraphicsPipelineFlag : uint8t {
  kHasRasterizerDiscard  = 1U << 0U,
  kHasStorageDescriptors = 1U << 2U,
  kHasSampleRateShading  = 1U << 3U,
  kHasSampleMaskExport   = 1U << 4U,
  kHasLayerExport        = 1U << 5U,
  kUnrollMergedDraws     = 1U << 6U,
};

using SwvkGraphicsPipelineFlags = dakt::Flags<SwvkGraphicsPipelineFlag>;

/// @brief Shaders used in graphics pipelines
///
/// D3D9 has no other shader stages. Upstream also has tessellation and geometry shaders here.
struct SwvkGraphicsPipelineShaders {
    Rc<SwvkShader>     vs;
    Rc<SwvkShader>     fs;

    [[nodiscard]] auto eq(const SwvkGraphicsPipelineShaders& other) const noexcept -> bool {
      return vs == other.vs && fs == other.fs;
    }

    [[nodiscard]] auto hash() const noexcept -> usize {
      SwvkHashState state;
      state.add(SwvkShader::getCookie(vs));
      state.add(SwvkShader::getCookie(fs));
      return state.value();
    }

    /// @returns Whether every shader is of the stage it is used for
    [[nodiscard]] auto validate() const -> bool {
      return validateShaderType(vs, VK_SHADER_STAGE_VERTEX_BIT)
             && validateShaderType(fs, VK_SHADER_STAGE_FRAGMENT_BIT);
    }

    /// @returns Whether nothing is rasterized, since the vertex shader writes no position
    [[nodiscard]] auto hasRasterizerDiscard() const -> bool {
      return vs != nullptr && !vs->metadata().flags.test(SwvkShaderFlag::kExportsPosition);
    }

    /// @returns Whether the fragment shader exists and has the given flag
    [[nodiscard]] auto hasFragmentFlag(SwvkShaderFlag flag) const -> bool {
      return fs != nullptr && fs->metadata().flags.test(flag);
    }

    /// @returns Whether a shader is of the given stage. There may be no shader.
    [[nodiscard]] static auto validateShaderType(const Rc<SwvkShader>& shader,
                                                 VkShaderStageFlagBits stage) -> bool {
      return shader == nullptr || shader->metadata().stage == stage;
    }
};

/// @brief Vertex input info for graphics pipelines
///
/// Can be used to compile dedicated pipeline objects for use in a graphics pipeline library, or as
/// part of the data required to compile a full graphics pipeline.
struct SwvkGraphicsPipelineVertexInputState {
    SwvkGraphicsPipelineVertexInputState() = default;

    SwvkGraphicsPipelineVertexInputState(const SwvkDevice*                    device,
                                         const SwvkGraphicsPipelineStateInfo& state,
                                         const SwvkGraphicsPipelineShaders&   shaders);

    VkPipelineInputAssemblyStateCreateInfo iaInfo =
      vk::makeStruct<VkPipelineInputAssemblyStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    VkPipelineVertexInputStateCreateInfo viInfo =
      vk::makeStruct<VkPipelineVertexInputStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    VkPipelineVertexInputDivisorStateCreateInfo viDivisorInfo =
      vk::makeStruct<VkPipelineVertexInputDivisorStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO);

    dakt::array<VkVertexInputBindingDescription, kMaxNumVertexBindings>        viBindings   = {};
    dakt::array<VkVertexInputBindingDivisorDescription, kMaxNumVertexBindings> viDivisors   = {};
    dakt::array<VkVertexInputAttributeDescription, kMaxNumVertexAttributes>    viAttributes = {};

    bool               viUseDynamicVertexStrides                                            = false;

    [[nodiscard]] auto eq(const SwvkGraphicsPipelineVertexInputState& other) const noexcept -> bool;

    [[nodiscard]] auto hash() const noexcept -> usize;
};

/// @brief Vertex input pipeline library
///
/// Creates a Vulkan pipeline object for a given vertex input state vector.
class SwvkGraphicsPipelineVertexInputLibrary {

  public:
    /// @throws SwvkError if the library cannot be created
    SwvkGraphicsPipelineVertexInputLibrary(SwvkDevice*                                 device,
                                           const SwvkGraphicsPipelineVertexInputState& state);

    ~SwvkGraphicsPipelineVertexInputLibrary();

    SwvkGraphicsPipelineVertexInputLibrary(const SwvkGraphicsPipelineVertexInputLibrary&) = delete;
    SwvkGraphicsPipelineVertexInputLibrary(SwvkGraphicsPipelineVertexInputLibrary&&)      = delete;
    auto operator=(const SwvkGraphicsPipelineVertexInputLibrary&)
      -> SwvkGraphicsPipelineVertexInputLibrary& = delete;
    auto operator=(SwvkGraphicsPipelineVertexInputLibrary&&)
      -> SwvkGraphicsPipelineVertexInputLibrary& = delete;

    [[nodiscard]] auto getHandle() const noexcept -> VkPipeline { return m_pipeline; }

  private:
    SwvkDevice* m_device   = nullptr;
    VkPipeline  m_pipeline = VK_NULL_HANDLE;
};

/// @brief Fragment output info for graphics pipelines
///
/// Can be used to compile dedicated pipeline objects for use in a graphics pipeline library, or as
/// part of the data required to compile a full graphics pipeline.
struct SwvkGraphicsPipelineFragmentOutputState {
    SwvkGraphicsPipelineFragmentOutputState() = default;

    SwvkGraphicsPipelineFragmentOutputState(const SwvkDevice*                    device,
                                            const SwvkGraphicsPipelineStateInfo& state,
                                            const SwvkGraphicsPipelineShaders&   shaders);

    VkPipelineRenderingCreateInfo rtInfo = vk::makeStruct<VkPipelineRenderingCreateInfo>(
      VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    VkPipelineColorBlendStateCreateInfo cbInfo =
      vk::makeStruct<VkPipelineColorBlendStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    VkPipelineMultisampleStateCreateInfo msInfo =
      vk::makeStruct<VkPipelineMultisampleStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    VkAttachmentSampleCountInfoNV rtSamples = vk::makeStruct<VkAttachmentSampleCountInfoNV>(
      VK_STRUCTURE_TYPE_ATTACHMENT_SAMPLE_COUNT_INFO_NV);

    VkSampleMask                                                           msSampleMask   = 0U;
    VkImageAspectFlags                                                     feedbackLoop   = 0U;

    dakt::array<VkPipelineColorBlendAttachmentState, kMaxNumRenderTargets> cbAttachments  = {};
    dakt::array<VkFormat, kMaxNumRenderTargets>                            rtColorFormats = {};
    /// 0 for render targets that are not bound
    dakt::array<VkSampleCountFlagBits, kMaxNumRenderTargets> rtSampleCounts =
      dakt::bit_cast<dakt::array<VkSampleCountFlagBits, kMaxNumRenderTargets>>(
        dakt::array<VkSampleCountFlags, kMaxNumRenderTargets>{});

    bool               cbUseDynamicBlendConstants  = false;
    bool               cbUseDynamicAlphaToCoverage = false;

    [[nodiscard]] auto eq(const SwvkGraphicsPipelineFragmentOutputState& other) const noexcept
      -> bool;

    [[nodiscard]] auto hash() const noexcept -> usize;

  private:
    void initColorAttachments(const SwvkGraphicsPipelineStateInfo& state,
                              uint32t                              fsOutputMask) noexcept;

    void initDepthStencilAttachment(const SwvkGraphicsPipelineStateInfo& state) noexcept;

    void initMultisampleState(const SwvkDevice*                    device,
                              const SwvkGraphicsPipelineStateInfo& state,
                              const SwvkGraphicsPipelineShaders&   shaders);

    [[nodiscard]] static auto getAttachmentBlend(const SwvkGraphicsPipelineStateInfo& state,
                                                 uint32t                              index,
                                                 uint32t fsOutputMask) noexcept
      -> VkPipelineColorBlendAttachmentState;
};

/// @brief Fragment output pipeline library
///
/// Creates a Vulkan pipeline object for a given fragment output state vector.
class SwvkGraphicsPipelineFragmentOutputLibrary {

  public:
    /// @throws SwvkError if the library cannot be created
    SwvkGraphicsPipelineFragmentOutputLibrary(SwvkDevice*                                    device,
                                              const SwvkGraphicsPipelineFragmentOutputState& state);

    ~SwvkGraphicsPipelineFragmentOutputLibrary();

    SwvkGraphicsPipelineFragmentOutputLibrary(const SwvkGraphicsPipelineFragmentOutputLibrary&) =
      delete;
    SwvkGraphicsPipelineFragmentOutputLibrary(SwvkGraphicsPipelineFragmentOutputLibrary&&) = delete;
    auto operator=(const SwvkGraphicsPipelineFragmentOutputLibrary&)
      -> SwvkGraphicsPipelineFragmentOutputLibrary& = delete;
    auto operator=(SwvkGraphicsPipelineFragmentOutputLibrary&&)
      -> SwvkGraphicsPipelineFragmentOutputLibrary& = delete;

    [[nodiscard]] auto getHandle() const noexcept -> VkPipeline { return m_pipeline; }

  private:
    SwvkDevice* m_device   = nullptr;
    VkPipeline  m_pipeline = VK_NULL_HANDLE;
};

/// @brief Pre-rasterization info for graphics pipelines
///
/// Can only be used when compiling full graphics pipelines when all pipeline state is known.
struct SwvkGraphicsPipelinePreRasterizationState {
    SwvkGraphicsPipelinePreRasterizationState() = default;

    SwvkGraphicsPipelinePreRasterizationState(const SwvkGraphicsPipelineStateInfo& state,
                                              const SwvkGraphicsPipelineShaders&   shaders);

    /// Viewports and scissors are always dynamic
    VkPipelineViewportStateCreateInfo vpInfo = vk::makeStruct<VkPipelineViewportStateCreateInfo>(
      VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    VkPipelineRasterizationStateCreateInfo rsInfo =
      vk::makeStruct<VkPipelineRasterizationStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    VkPipelineRasterizationDepthClipStateCreateInfoEXT rsDepthClipInfo =
      vk::makeStruct<VkPipelineRasterizationDepthClipStateCreateInfoEXT>(
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT);
    VkPipelineRasterizationConservativeStateCreateInfoEXT rsConservativeInfo =
      vk::makeStruct<VkPipelineRasterizationConservativeStateCreateInfoEXT>(
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT);
    VkPipelineRasterizationLineStateCreateInfo rsLineInfo =
      vk::makeStruct<VkPipelineRasterizationLineStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO);

    [[nodiscard]] auto eq(const SwvkGraphicsPipelinePreRasterizationState& other) const noexcept
      -> bool;

    [[nodiscard]] auto hash() const noexcept -> usize;

    /// @returns Whether lines are drawn, either as such or as the edges of triangles
    [[nodiscard]] static auto isLineRendering(const SwvkGraphicsPipelineStateInfo& state) noexcept
      -> bool;
};

/// @brief Dynamic state for graphics pipelines
struct SwvkGraphicsPipelineDynamicState {
    static constexpr usize kMaxStates  = 20U;

    SwvkGraphicsPipelineDynamicState() = default;

    SwvkGraphicsPipelineDynamicState(const SwvkDevice*                    device,
                                     const SwvkGraphicsPipelineStateInfo& state,
                                     const SwvkGraphicsPipelineShaders&   shaders);

    VkPipelineDynamicStateCreateInfo dyInfo = vk::makeStruct<VkPipelineDynamicStateCreateInfo>(
      VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    dakt::array<VkDynamicState, kMaxStates> dyStates = {};

    [[nodiscard]] auto eq(const SwvkGraphicsPipelineDynamicState& other) const noexcept -> bool;

    [[nodiscard]] auto hash() const noexcept -> usize;

  private:
    void add(VkDynamicState state) noexcept { dyStates[dyInfo.dynamicStateCount++] = state; }
};

/// @brief Shader create info state for graphics pipelines
///
/// Can only be used when all pipeline state is known.
struct SwvkGraphicsPipelineShaderState {
    SwvkGraphicsPipelineShaderState() = default;

    SwvkGraphicsPipelineShaderState(const SwvkGraphicsPipelineShaders&   shaders,
                                    const SwvkGraphicsPipelineStateInfo& state);

    SwvkShaderLinkage  vsInfo;
    SwvkShaderLinkage  fsInfo;

    [[nodiscard]] auto eq(const SwvkGraphicsPipelineShaderState& other) const noexcept -> bool;

    [[nodiscard]] auto hash() const noexcept -> usize;

  private:
    [[nodiscard]] static auto getVertexLinkage(const SwvkGraphicsPipelineShaders&   shaders,
                                               const SwvkGraphicsPipelineStateInfo& state)
      -> SwvkShaderLinkage;

    [[nodiscard]] static auto getFragmentLinkage(const SwvkGraphicsPipelineShaders&   shaders,
                                                 const SwvkGraphicsPipelineStateInfo& state)
      -> SwvkShaderLinkage;
};

/// @brief Graphics pipeline type
enum class SwvkGraphicsPipelineType : uint8t {
  kBasePipeline = 0U, ///< Unoptimized pipeline using graphics pipeline libraries
  kFastPipeline = 1U, ///< Monolithic pipeline with less dynamic state
};

/// @brief Graphics pipeline handle
struct SwvkGraphicsPipelineHandle {
    VkPipeline               handle = VK_NULL_HANDLE;
    SwvkGraphicsPipelineType type   = SwvkGraphicsPipelineType::kFastPipeline;
    SwvkAttachmentMask       attachments;
};

/// @brief Graphics pipeline instance
///
/// The pipelines that belong to one state vector.
struct SwvkGraphicsPipelineInstance {
    SwvkGraphicsPipelineInstance() = default;

    SwvkGraphicsPipelineInstance(VkPipeline         base,
                                 VkPipeline         fast,
                                 SwvkAttachmentMask attachmentMask,
                                 bool               prebuilt) noexcept
        : baseHandle(base)
        , fastHandle(fast)
        , isCompiling(fast != VK_NULL_HANDLE)
        , isPrebuilt(prebuilt)
        , attachments(attachmentMask) {}

    dakt::atomic<VkPipeline> baseHandle = {VK_NULL_HANDLE};
    dakt::atomic<VkPipeline> fastHandle = {VK_NULL_HANDLE};
    /// Set as soon as a thread takes care of the optimized pipeline, and never cleared
    dakt::atomic<bool> isCompiling      = {false};
    /// Set once the pipeline is used for drawing
    dakt::atomic<bool> isUsed           = {false};
    /// Whether the pipeline was known from an earlier session
    bool               isPrebuilt       = false;
    SwvkAttachmentMask attachments;

    /// @brief Finds a pipeline handle to use
    ///
    /// If no optimized pipeline has been compiled yet, uses the slower base pipeline instead.
    [[nodiscard]] auto getHandle() const noexcept -> SwvkGraphicsPipelineHandle {
      if (VkPipeline Fast = fastHandle.load(); Fast != VK_NULL_HANDLE) [[likely]] {
        return {.handle      = Fast,
                .type        = SwvkGraphicsPipelineType::kFastPipeline,
                .attachments = attachments};
      }

      return {.handle      = baseHandle.load(),
              .type        = SwvkGraphicsPipelineType::kBasePipeline,
              .attachments = attachments};
    }
};

/// @brief Base instance key
///
/// Stores the libraries and arguments used to compile a base pipeline.
struct SwvkGraphicsPipelineBaseInstanceKey {
    const SwvkGraphicsPipelineVertexInputLibrary* viLibrary    = nullptr;
    /// Null if there is no rasterization
    const SwvkGraphicsPipelineFragmentOutputLibrary* foLibrary = nullptr;
    /// Null if there is no rasterization. Depends on the specialization constants.
    SwvkShaderPipelineLibrary* fsLibrary                       = nullptr;

    [[nodiscard]] auto eq(const SwvkGraphicsPipelineBaseInstanceKey& other) const noexcept -> bool {
      return viLibrary
             == other.viLibrary
             && foLibrary
             == other.foLibrary
             && fsLibrary
             == other.fsLibrary;
    }

    [[nodiscard]] auto hash() const noexcept -> usize {
      SwvkHashState state;
      state.add(dakt::bit_cast<uintptrt>(viLibrary));
      state.add(dakt::bit_cast<uintptrt>(foLibrary));
      state.add(dakt::bit_cast<uintptrt>(fsLibrary));
      return state.value();
    }
};

/// @brief Fast instance key
///
/// Stores pipeline state used to compile an optimized pipeline. All depth and stencil state is
/// dynamic, so unlike upstream there is no member for the state of the fragment shader stage.
struct SwvkGraphicsPipelineFastInstanceKey {
    SwvkGraphicsPipelineFastInstanceKey() = default;

    SwvkGraphicsPipelineFastInstanceKey(const SwvkDevice*                    device,
                                        const SwvkGraphicsPipelineShaders&   shaders,
                                        const SwvkGraphicsPipelineStateInfo& state,
                                        uint32t                              specConstantMask)
        : shState(shaders, state)
        , dyState(device, state, shaders)
        , viState(device, state, shaders)
        , prState(state, shaders)
        , foState(device, state, shaders)
        , scState(specConstantMask, state.sc) {}

    SwvkGraphicsPipelineShaderState           shState;
    SwvkGraphicsPipelineDynamicState          dyState;
    SwvkGraphicsPipelineVertexInputState      viState;
    SwvkGraphicsPipelinePreRasterizationState prState;
    SwvkGraphicsPipelineFragmentOutputState   foState;
    SwvkPipelineSpecConstantState             scState;

    [[nodiscard]] auto eq(const SwvkGraphicsPipelineFastInstanceKey& other) const noexcept -> bool {
      return shState.eq(other.shState)
             && dyState.eq(other.dyState)
             && viState.eq(other.viState)
             && prState.eq(other.prState)
             && foState.eq(other.foState)
             && scState.eq(other.scState);
    }

    [[nodiscard]] auto hash() const noexcept -> usize {
      SwvkHashState state;
      state.add(shState.hash());
      state.add(dyState.hash());
      state.add(viState.hash());
      state.add(prState.hash());
      state.add(foState.hash());
      state.add(scState.hash());
      return state.value();
    }
};

/// @brief Fast instance object
///
/// Can be accessed from multiple threads concurrently: the handle may only be read once
/// @ref isReady is set. Until then, another thread is still compiling the pipeline.
struct SwvkGraphicsPipelineFastInstanceObject {
    VkPipeline         pipeline = VK_NULL_HANDLE;
    WorkPriority       priority;
    dakt::atomic<bool> isReady = {false};
};

/// @brief Graphics pipeline
///
/// Stores the pipeline layout as well as methods to recompile the graphics pipeline against a
/// given pipeline state vector.
class SwvkGraphicsPipeline {

  public:
    /// @param device The device
    /// @param manager Creates and owns layouts and libraries. Must outlive this object.
    /// @param shaders The shaders. There must be a vertex shader.
    /// @param vsLibrary Pipeline library of the vertex shader
    /// @param fsLibrary Pipeline library of the fragment shader, or the one without a shader
    SwvkGraphicsPipeline(SwvkDevice*                 device,
                         SwvkPipelineManager*        manager,
                         SwvkGraphicsPipelineShaders shaders,
                         SwvkShaderPipelineLibrary*  vsLibrary,
                         SwvkShaderPipelineLibrary*  fsLibrary);

    ~SwvkGraphicsPipeline();

    SwvkGraphicsPipeline(const SwvkGraphicsPipeline&)                    = delete;
    SwvkGraphicsPipeline(SwvkGraphicsPipeline&&)                         = delete;
    auto operator=(const SwvkGraphicsPipeline&) -> SwvkGraphicsPipeline& = delete;
    auto operator=(SwvkGraphicsPipeline&&) -> SwvkGraphicsPipeline&      = delete;

    /// @returns Shaders used by the pipeline
    [[nodiscard]] auto shaders() const noexcept -> const SwvkGraphicsPipelineShaders& {
      return m_shaders;
    }

    /// @returns Graphics pipeline property flags
    [[nodiscard]] auto flags() const noexcept -> SwvkGraphicsPipelineFlags { return m_flags; }

    /// @returns Pipeline layout
    [[nodiscard]] auto getLayout() const noexcept -> const SwvkPipelineBindings* {
      return &m_layout;
    }

    /// @brief Queries spec constant mask
    ///
    /// This only includes user spec constants.
    /// @returns Bit mask of used spec constants
    [[nodiscard]] auto getSpecConstantMask() const noexcept -> uint32t {
      return m_spec_constant_mask & kUserSpecConstantMask;
    }

    /// @brief Queries global resource barrier
    ///
    /// Returns the stages that can access resources in this pipeline with the given pipeline
    /// state, as well as the ways in which resources are accessed. This does not include render
    /// targets. The barrier is meant to be executed after the render pass.
    /// @returns Global barrier
    [[nodiscard]] auto getGlobalBarrier(const SwvkGraphicsPipelineStateInfo& state) const noexcept
      -> SwvkGlobalPipelineBarrier;

    /// @brief Pipeline handle
    ///
    /// Retrieves a pipeline handle for the given pipeline state. If necessary, a new pipeline will
    /// be created.
    /// @param state Pipeline state vector
    /// @returns Pipeline handle and handle type. The handle is null if the state is invalid or the
    ///          pipeline cannot be created.
    /// @throws SwvkError if a vertex input or fragment output library cannot be created
    [[nodiscard]] auto getPipelineHandle(const SwvkGraphicsPipelineStateInfo& state)
      -> SwvkGraphicsPipelineHandle;

    /// @brief Compiles a pipeline
    ///
    /// Compiles the optimized pipeline for the given state on the calling thread, which is meant
    /// to be a worker, and stores the result for future use.
    /// @param state Pipeline state vector
    void compilePipeline(const SwvkGraphicsPipelineStateInfo& state);

    /// @brief Compiles a pipeline that is likely to be needed later
    ///
    /// Like @ref compilePipeline, but does not wait until something is drawn with the state. For
    /// workers. Threads that draw with other states in the meantime are not blocked.
    /// @param state Pipeline state vector, which may come from a file
    void prebuildPipeline(const SwvkGraphicsPipelineStateInfo& state);

    /// @brief Acquires the pipeline
    ///
    /// Increments the use count by one and prevents any Vulkan pipelines from being destroyed.
    /// Must be called before @ref getPipelineHandle or @ref compilePipeline.
    void acquirePipeline();

    /// @brief Releases the pipeline
    ///
    /// Decrements the use count by one. If the counter reaches zero, any Vulkan pipeline objects
    /// may be destroyed.
    void releasePipeline();

    /// @brief Queries debug name for the pipeline
    ///
    /// The pipeline debug name contains the debug name of each shader included in the pipeline.
    /// @returns Pipeline debug name
    [[nodiscard]] auto debugName() const noexcept -> const char* { return m_debug_name.c_str(); }

  private:
    using VariantTable =
      SwvkPipelineVariantTable<SwvkGraphicsPipelineStateInfo, SwvkGraphicsPipelineInstance>;
    using BasePipelineMap =
      dakt::unordered_map<SwvkGraphicsPipelineBaseInstanceKey, VkPipeline, SwvkHash, SwvkEq>;
    using FastPipelineMap = dakt::unordered_map<SwvkGraphicsPipelineFastInstanceKey,
                                                SwvkGraphicsPipelineFastInstanceObject,
                                                SwvkHash,
                                                SwvkEq>;

    SwvkDevice*                 m_device  = nullptr;
    SwvkPipelineManager*        m_manager = nullptr;

    SwvkGraphicsPipelineShaders m_shaders;
    SwvkPipelineBindings        m_layout;
    SwvkGlobalPipelineBarrier   m_barrier;

    SwvkShaderPipelineLibrary*  m_vs_library       = nullptr;
    SwvkShaderPipelineLibrary*  m_fs_library       = nullptr;

    /// Locations that the vertex shader reads
    uint32t m_vs_in                                = 0U;
    /// Render targets that the fragment shader writes
    uint32t                   m_fs_out             = 0U;

    uint32t                   m_spec_constant_mask = 0U;

    SwvkGraphicsPipelineFlags m_flags;

    dakt::string              m_debug_name;

    /// Protects the use count, the base pipelines, and adding to the variants
    Mutex           m_mutex;
    uint32t         m_use_count = 0U;
    VariantTable    m_pipelines;
    BasePipelineMap m_base_pipelines;

    /// Protects the map of optimized pipelines, but not the objects in it
    Mutex              m_fast_mutex;
    FastPipelineMap    m_fast_pipelines;

    [[nodiscard]] auto hasRasterizerDiscard() const noexcept -> bool {
      return m_flags.test(SwvkGraphicsPipelineFlag::kHasRasterizerDiscard);
    }

    /// @brief Looks up or creates the pipelines for a state that is new to the drawing thread
    [[nodiscard]] auto getNewInstance(const SwvkGraphicsPipelineStateInfo& state)
      -> SwvkGraphicsPipelineInstance*;

    /// @brief Creates the pipeline for a state
    /// @param state The state
    /// @param fsLibrary The library to link if @p doCreateBasePipeline is set
    /// @param doCreateBasePipeline Whether to link the pipeline
    [[nodiscard]] auto createInstance(const SwvkGraphicsPipelineStateInfo& state,
                                      SwvkShaderPipelineLibrary*           fsLibrary,
                                      bool doCreateBasePipeline) -> SwvkGraphicsPipelineInstance*;

    /// @brief Waits until the libraries for a state are compiled
    ///
    /// Must only be called if the pipeline can be linked.
    /// @param state The state
    /// @param didWait Set to whether they were not compiled yet
    /// @returns The library of the fragment shader to link, null if there is no rasterization
    [[nodiscard]] auto waitForLibraries(const SwvkGraphicsPipelineStateInfo& state, bool& didWait)
      -> SwvkShaderPipelineLibrary*;

    [[nodiscard]] auto canCreateBasePipeline(const SwvkGraphicsPipelineStateInfo& state) const
      -> bool;

    [[nodiscard]] auto canLinkVertexStage(const SwvkGraphicsPipelineStateInfo& state) const noexcept
      -> bool;

    [[nodiscard]] auto canLinkFragmentStage(const SwvkGraphicsPipelineStateInfo& state) const
      -> bool;

    [[nodiscard]] auto canLinkSampleRateShading(const SwvkGraphicsPipelineStateInfo& state) const
      -> bool;

    [[nodiscard]] auto getBasePipeline(const SwvkGraphicsPipelineStateInfo& state,
                                       SwvkShaderPipelineLibrary* fsLibrary) -> VkPipeline;

    [[nodiscard]] auto createBasePipeline(const SwvkGraphicsPipelineBaseInstanceKey& key) const
      -> VkPipeline;

    [[nodiscard]] auto linkBasePipeline(const SwvkGraphicsPipelineBaseInstanceKey& key,
                                        const SwvkShaderPipelineLibraryHandle&     vs,
                                        const SwvkShaderPipelineLibraryHandle&     fs) const
      -> VkPipeline;

    [[nodiscard]] auto getOptimizedPipeline(const SwvkGraphicsPipelineStateInfo& state)
      -> VkPipeline;

    [[nodiscard]] auto createOptimizedPipeline(const SwvkGraphicsPipelineFastInstanceKey& key) const
      -> VkPipeline;

    void destroyBasePipelines();

    void destroyOptimizedPipelines() noexcept;

    void destroyVulkanPipeline(VkPipeline pipeline) const noexcept;

    /// @returns Flags that pipelines need for the binding model of the device
    [[nodiscard]] auto getBindingModelFlags() const noexcept -> VkPipelineCreateFlags2;

    [[nodiscard]] auto getShaderCode(SwvkShader& shader, const SwvkShaderLinkage& linkage) const
      -> SpirvCodeBuffer;

    [[nodiscard]] auto computeFlags() const -> SwvkGraphicsPipelineFlags;

    [[nodiscard]] auto computeSpecConstantMask() const -> uint32t;

    [[nodiscard]] auto
    computeAttachmentMask(const SwvkGraphicsPipelineStateInfo& state) const noexcept
      -> SwvkAttachmentMask;

    /// @brief Checks whether pipelines can be created for a state
    /// @param trusted Whether the state comes from the context, so that only a few cases that it
    ///        lets through have to be checked
    [[nodiscard]] auto validatePipelineState(const SwvkGraphicsPipelineStateInfo& state,
                                             bool trusted) const -> bool;

    [[nodiscard]] auto validateVertexInput(const SwvkGraphicsPipelineStateInfo& state) const
      -> bool;

    [[nodiscard]] auto
    validateRasterizerState(const SwvkGraphicsPipelineStateInfo& state) const noexcept -> bool;

    [[nodiscard]] auto validateRenderTargets(const SwvkGraphicsPipelineStateInfo& state) const
      -> bool;

    [[nodiscard]] auto buildPipelineLayout() const -> SwvkPipelineLayoutBuilder;

    void logPipelineState(LogLevel level, const SwvkGraphicsPipelineStateInfo& state) const;

    [[nodiscard]] auto createDebugName() const -> dakt::string;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_GRAPHICS_HXX
