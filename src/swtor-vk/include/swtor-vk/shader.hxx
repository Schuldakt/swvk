/// @file shader.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shader objects, their metadata and pipeline libraries
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_SHADER_HXX
#define SWVK_SWTOR_VK_SHADER_HXX

#include <core/config>

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <string>

#include <core/flags>

#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader_io.hxx>
#include <util/small_vector.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Shader compile flags
enum class SwvkShaderCompileFlag : uint16t {
  /// Whether to detect and resolve cases of missing shared memory barriers in compute shaders
  kInsertSharedMemoryBarriers = 1U << 0U,
  /// Whether to detect and resolve cases of missing resource memory barriers in compute shaders
  kInsertResourceBarriers     = 1U << 1U,
  /// Whether loads from typed read-write resources require the format of the resource to be R32
  kTypedR32LoadRequiresFormat = 1U << 2U,
  /// Whether to replace all multisampled image resource bindings with single-sampled variants
  kDisableMsaa                = 1U << 3U,
  /// Whether to enable sample interpolation for all interpolated shader inputs
  kEnableSampleRateShading    = 1U << 4U,
  /// Whether the device supports 16-bit int and float arithmetic. Effectively enables min16
  /// lowering.
  kSupports16BitArithmetic    = 1U << 5U,
  /// Whether 16-bit and 8-bit push data is supported. Used to pack sampler indices in the
  /// binding model.
  kSupportsSubDwordPushData   = 1U << 6U,
  /// Whether to lower unsigned int to float conversions. Needed to work around an Nvidia driver
  /// bug.
  kLowerItoF                  = 1U << 7U,
  /// Whether to manually clamp the input for float-to-integer conversions to avoid overflow and
  /// get correct NaN behaviour
  kLowerFtoI                  = 1U << 8U,
  /// Whether to lower sin/cos to a custom approximation. Used on hardware where the built-in
  /// intrinsics are not accurate enough.
  kLowerSinCos                = 1U << 9U,
  /// Whether to clamp non-infinite inputs to f32tof16 in order to work around issues on drivers
  /// that use RTE
  kLowerF32toF16              = 1U << 10U,
  /// Whether to lower built-in constant arrays to a regular constant buffer. The register space
  /// and index for this buffer are defined in the compile options.
  kLowerConstantArrays        = 1U << 11U,
  /// Whether to enable semantic-based I/O interface matching
  kSemanticIo                 = 1U << 12U,
  /// Whether to explicitly use BDA for fully-bound constant buffers
  kLowerInBoundsCbvToBda      = 1U << 13U,
};

using SwvkShaderCompileFlags = dakt::Flags<SwvkShaderCompileFlag>;

/// @brief Shader lowering flags
///
/// These flags do not affect the internal IR.
enum class SwvkShaderSpirvFlag : uint32t {
  /// Whether to export point size
  kExportPointSize            = 1U << 0U,
  /// Whether raw access chains are supported
  kSupportsNvRawAccessChains  = 1U << 1U,
  /// Whether signed zero / inf / nan preserve is supported for the given bit width
  kSupportsSzInfNanPreserve16 = 1U << 2U,
  kSupportsSzInfNanPreserve32 = 1U << 3U,
  kSupportsSzInfNanPreserve64 = 1U << 4U,
  /// Whether rounding to nearest even is supported for the given bit width
  kSupportsRte16              = 1U << 5U,
  kSupportsRte32              = 1U << 6U,
  kSupportsRte64              = 1U << 7U,
  /// Whether rounding towards zero is supported for the given bit width
  kSupportsRtz16              = 1U << 8U,
  kSupportsRtz32              = 1U << 9U,
  kSupportsRtz64              = 1U << 10U,
  /// Whether flushing denorms is supported for the given bit width
  kSupportsDenormFlush16      = 1U << 11U,
  kSupportsDenormFlush32      = 1U << 12U,
  kSupportsDenormFlush64      = 1U << 13U,
  /// Whether preserving denorms is supported for the given bit width
  kSupportsDenormPreserve16   = 1U << 14U,
  kSupportsDenormPreserve32   = 1U << 15U,
  kSupportsDenormPreserve64   = 1U << 16U,
  /// Whether 16/64-bit rounding and denorm modes can be set independently of the corresponding
  /// 32-bit mode
  kIndependentRoundMode       = 1U << 17U,
  kIndependentDenormMode      = 1U << 18U,
  /// Whether float control 2 features are supported
  kSupportsFloatControls2     = 1U << 19U,
  /// Whether dynamic non-uniform resource indexing is supported. Only applies to typed
  /// resources.
  kSupportsResourceIndexing   = 1U << 20U,
  /// Whether descriptor heap is used as the binding model
  kSupportsDescriptorHeap     = 1U << 21U,
  /// Whether scratch memory should be zeroed
  kZeroScratchMemory          = 1U << 22U,
};

using SwvkShaderSpirvFlags = dakt::Flags<SwvkShaderSpirvFlag>;

/// @brief Shader compile options
///
/// Device-level options to enable certain features or behaviours.
struct SwvkShaderOptions {
    /// Compile flags
    SwvkShaderCompileFlags flags;
    /// SPIR-V lowering flags
    SwvkShaderSpirvFlags spirv;
    /// Maximum uniform buffer size, in bytes. Constant buffer bindings larger than this will be
    /// lowered to a storage buffer.
    uint32t maxUniformBufferSize      = 0U;
    /// Maximum uniform buffer count per shader. Constant buffer bindings beyond this will be
    /// lowered to a storage buffer. Negative numbers impose no limit on the number of buffers.
    int32t maxUniformBufferCount      = -1;
    /// Global push data offset for emulated built-ins
    uint32t builtInPushDataOffset     = 0U;
    /// Minimum required storage buffer alignment. Buffers with a smaller guaranteed alignment
    /// must be demoted to typed buffers.
    uint32t minStorageBufferAlignment = 0U;
};

/// @brief Shader flags
///
/// Provides extra information about the features used by a shader. Bit 1 is upstream's flag for
/// transform feedback, which is not supported.
enum class SwvkShaderFlag : uint16t {
  kHasSampleRateShading = 1U << 0U,
  kExportsPosition      = 1U << 2U,
  kExportsLayer         = 1U << 3U,
  kExportsViewport      = 1U << 4U,
  kExportsStencilRef    = 1U << 5U,
  kExportsSampleMask    = 1U << 6U,
  kUsesSampleMask       = 1U << 7U,
  kUsesFragmentCoverage = 1U << 8U,
  kUsesSparseResidency  = 1U << 9U,
  kTessellationPoints   = 1U << 10U,
  kSemanticIo           = 1U << 11U,
};

using SwvkShaderFlags = dakt::Flags<SwvkShaderFlag>;

/// @brief Shader metadata
struct SwvkShaderMetadata {
    /// Shader stage
    VkShaderStageFlagBits stage = VK_SHADER_STAGE_FLAG_BITS_MAX_ENUM;
    /// Specialization constant IDs used by the shader
    uint32t specConstantMask    = 0U;
    /// Input variables consumed by the shader
    SwvkShaderIo inputs;
    /// Output variables produced by the shader
    SwvkShaderIo outputs;
    /// Input primitive topology (for geometry shaders only)
    VkPrimitiveTopology inputTopology  = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    /// Output primitive topology for geometry or tessellation shaders
    VkPrimitiveTopology outputTopology = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    /// Fragment shader input locations to consider for flat shading
    uint32t flatShadingInputs          = 0U;
    /// Tess control patch vertex count
    uint32t patchVertexCount           = 0U;
    /// Shader property flags
    SwvkShaderFlags flags;
};

/// @brief Pipeline state that the code of a shader depends on
struct SwvkShaderLinkage {
    bool                  fsDualSrcBlend  = false;
    bool                  fsFlatShading   = false;
    bool                  sampleLocations = false;
    bool                  semanticIo      = false;

    VkPrimitiveTopology   inputTopology   = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;

    VkShaderStageFlagBits prevStage       = VK_SHADER_STAGE_FLAG_BITS_MAX_ENUM;
    SwvkShaderIo          prevStageOutputs;

    dakt::array<VkComponentMapping, kMaxNumRenderTargets> rtSwizzles = {};

    /// @brief Checks for equality
    ///
    /// As upstream, neither this nor @ref hash looks at @ref inputTopology and @ref prevStage.
    [[nodiscard]] auto eq(const SwvkShaderLinkage& other) const noexcept -> bool;

    [[nodiscard]] auto hash() const noexcept -> usize;
};

/// @brief Values of the specialization constants, by their number
using SwvkSpecConstants = dakt::array<uint32t, kMaxNumSpecConstants>;

/// @brief Shader object
///
/// Stores a shader and information on the bindings that it uses. The code that is passed to
/// Vulkan is created from it for each pipeline.
class SwvkShader : public RcObject {

  public:
    SwvkShader() noexcept;

    virtual ~SwvkShader()                            = default;

    SwvkShader(const SwvkShader&)                    = delete;
    SwvkShader(SwvkShader&&)                         = delete;
    auto operator=(const SwvkShader&) -> SwvkShader& = delete;
    auto operator=(SwvkShader&&) -> SwvkShader&      = delete;

    /// @brief Retrieves shader cookie
    ///
    /// Unique value identifying the shader object that can be used for look-up purposes.
    /// @returns Unique shader cookie, never 0
    [[nodiscard]] auto getCookie() const noexcept -> uint32t { return m_cookie; }

    /// @brief Shader metadata
    ///
    /// The first call may compile the shader. Safe to call from several threads, since a worker
    /// compiles the library of a shader while other threads create pipelines with it.
    /// @returns Shader metadata
    [[nodiscard]] auto metadata() -> const SwvkShaderMetadata& {
      if (!m_has_metadata.load(dakt::memory_order_acquire)) [[unlikely]] {
        initMetadata();
      }

      return m_metadata;
    }

    /// @returns Whether @ref metadata returns at once
    [[nodiscard]] auto hasMetadata() const noexcept -> bool { return m_has_metadata.load(); }

    /// @brief Tests whether this shader needs to be compiled
    ///
    /// If pipeline libraries are supported, this will return @c false once the pipeline library
    /// is being compiled.
    /// @returns @c true if compilation is still needed
    [[nodiscard]] auto needsCompile() const noexcept -> bool { return m_needs_compile.load(); }

    /// @brief Notifies library compile
    ///
    /// Called automatically when pipeline compilation begins.
    /// @returns The previous state of the compile flag, which will be @c true if compilation is
    ///          still required, and @c false otherwise
    auto notifyCompile() noexcept -> bool { return m_needs_compile.exchange(false); }

    /// @brief Queries shader binding layout
    /// @returns Pipeline layout builder
    [[nodiscard]] virtual auto getLayout() -> SwvkPipelineLayoutBuilder                        = 0;

    /// @brief Queries uncached shader metadata
    ///
    /// Compiles the shader as necessary.
    /// @returns Shader metadata
    [[nodiscard]] virtual auto getShaderMetadata() -> SwvkShaderMetadata                       = 0;

    /// @brief Compiles shader
    ///
    /// Performs any IR conversions and lowering that may be necessary. Shader metadata will be
    /// immediately available afterwards.
    virtual void compile()                                                                     = 0;

    /// @brief Retrieves SPIR-V code for the given shader
    ///
    /// Creates the final shader binary with the given binding mapping and pipeline state
    /// information.
    /// @param bindings Binding map
    /// @param linkage Pipeline state info, or null if the state is not known yet
    /// @returns SPIR-V code
    [[nodiscard]] virtual auto getCode(const SwvkShaderBindingMap* bindings,
                                       const SwvkShaderLinkage*    linkage) -> SpirvCodeBuffer = 0;

    /// @brief Dumps SPIR-V shader
    ///
    /// Can be used to store the SPIR-V code in a file.
    /// @param outputStream Stream to write to
    virtual void dump(dakt::ostream& outputStream)                                             = 0;

    /// @brief Retrieves debug name
    /// @returns The shader's name
    [[nodiscard]] virtual auto debugName() -> dakt::string                                     = 0;

    /// @brief Get lookup hash for a shader
    /// @param shader The shader, may be null
    /// @returns The shader's cookie, or 0
    [[nodiscard]] static auto getCookie(const Rc<SwvkShader>& shader) noexcept -> uint32t {
      return shader != nullptr ? shader->getCookie() : 0U;
    }

    /// @brief Queries shader dump path
    ///
    /// Comes from the environment variable @c SWVK_SHADER_DUMP_PATH.
    /// @returns Shader dump path, or empty string
    [[nodiscard]] static auto getShaderDumpPath() -> const dakt::string&;

  private:
    uint32t            m_cookie        = 0U;
    dakt::atomic<bool> m_needs_compile = {true};

    /// Set once the metadata can be read
    dakt::atomic<bool> m_has_metadata  = {false};
    Mutex              m_metadata_mutex;
    SwvkShaderMetadata m_metadata;

    void               initMetadata();
};

/// @brief Shader code collection
///
/// Manages shader stage and shader module create structures that can be passed to pipeline
/// creation. Vulkan shader modules are not used, instead we rely on maintenance5 functionality.
class SwvkShaderStageInfo {

  public:
    /// @param device The device, only used during construction
    /// @param layout Pipeline layout. Must outlive this object.
    SwvkShaderStageInfo(const SwvkDevice* device, const SwvkPipelineLayout* layout);

    ~SwvkShaderStageInfo()                                             = default;

    // The structures point at each other
    SwvkShaderStageInfo(const SwvkShaderStageInfo&)                    = delete;
    SwvkShaderStageInfo(SwvkShaderStageInfo&&)                         = delete;
    auto operator=(const SwvkShaderStageInfo&) -> SwvkShaderStageInfo& = delete;
    auto operator=(SwvkShaderStageInfo&&) -> SwvkShaderStageInfo&      = delete;

    /// @brief Queries shader stage infos
    /// @returns Shader stage infos, valid until a stage is added
    [[nodiscard]] auto getStageInfos() const noexcept
      -> dakt::span<const VkPipelineShaderStageCreateInfo> {
      return {m_stage_infos.data(), m_stage_infos.size()};
    }

    /// @brief Adds a shader stage with specialization info
    ///
    /// At most one stage of each kind can be added.
    /// @param stage Shader stage
    /// @param code SPIR-V code
    /// @param specInfo Specialization info, may be null
    void addStage(VkShaderStageFlagBits       stage,
                  SpirvCodeBuffer&&           code,
                  const VkSpecializationInfo* specInfo);

    /// @brief Adds stage using a module identifier
    /// @param stage Shader stage
    /// @param identifier Shader module identifier
    /// @param specInfo Specialization info, may be null
    void addStage(VkShaderStageFlagBits              stage,
                  const VkShaderModuleIdentifierEXT& identifier,
                  const VkSpecializationInfo*        specInfo);

  private:
    /// All graphics stages
    static constexpr usize kMaxStages = 5U;

    /// What the create info of a stage points at: either the code or the identifier
    struct Module {
        SpirvCodeBuffer                                    code;
        VkShaderModuleIdentifierEXT                        identifier     = {};
        VkShaderModuleCreateInfo                           codeInfo       = {};
        VkPipelineShaderStageModuleIdentifierCreateInfoEXT identifierInfo = {};
    };

    VkShaderDescriptorSetAndBindingMappingInfoEXT            m_mapping = {};
    const void*                                              m_next    = nullptr;

    dakt::array<Module, kMaxStages>                          m_modules = {};
    SmallVector<VkPipelineShaderStageCreateInfo, kMaxStages> m_stage_infos;

    void addStageInfo(VkShaderStageFlagBits       stage,
                      const void*                 next,
                      const VkSpecializationInfo* specInfo);
};

/// @brief Shader identifier set
///
/// Stores a set of shader module identifiers for use in a pipeline library.
struct SwvkShaderIdentifierSet {
    VkShaderModuleIdentifierEXT vs  = makeEmpty();
    VkShaderModuleIdentifierEXT tcs = makeEmpty();
    VkShaderModuleIdentifierEXT tes = makeEmpty();
    VkShaderModuleIdentifierEXT gs  = makeEmpty();
    VkShaderModuleIdentifierEXT fs  = makeEmpty();
    VkShaderModuleIdentifierEXT cs  = makeEmpty();

    [[nodiscard]] static auto   makeEmpty() noexcept -> VkShaderModuleIdentifierEXT {
      return vk::makeStruct<VkShaderModuleIdentifierEXT>(
        VK_STRUCTURE_TYPE_SHADER_MODULE_IDENTIFIER_EXT);
    }
};

/// @brief Shader pipeline library key
class SwvkShaderPipelineLibraryKey {

  public:
    /// @brief Queries number of shaders in the set
    /// @returns Shader count
    [[nodiscard]] auto getShaderCount() const noexcept -> uint32t {
      return static_cast<uint32t>(m_shaders.size());
    }

    /// @brief Queries shader by index
    [[nodiscard]] auto getShader(uint32t index) const noexcept -> SwvkShader* {
      return m_shaders[index].ptr();
    }

    /// @brief Queries shader by stage
    /// @returns Pointer to the shader of the given stage, or null
    [[nodiscard]] auto findShader(VkShaderStageFlagBits stage) const -> SwvkShader*;

    /// @brief Finds last pre-rasterization shader
    /// @returns Pointer to last pre-raster shader, or null
    [[nodiscard]] auto findLastPreRasterShader() const -> SwvkShader*;

    /// @brief Checks whether the given set of shaders disables rasterization
    /// @returns @c true if the pipeline disables rasterization
    [[nodiscard]] auto hasRasterizerDiscard() const -> bool;

    /// @brief Adds a shader to the key
    ///
    /// Shaders must be added in stage order.
    /// @param shader Shader to add
    void addShader(Rc<SwvkShader> shader);

    /// @brief Makes this the key of a library that only works with certain constants
    /// @param constants Values of the specialization constants
    void setSpecConstants(const SwvkSpecConstants& constants) { m_constants = constants; }

    /// @returns The constants that are part of the code, or nothing if it reads them when it runs
    [[nodiscard]] auto getSpecConstants() const noexcept
      -> const dakt::optional<SwvkSpecConstants>& {
      return m_constants;
    }

    /// @brief Checks for equality
    /// @param other Key to compare to
    /// @returns @c true if the keys are equal
    [[nodiscard]] auto eq(const SwvkShaderPipelineLibraryKey& other) const noexcept -> bool;

    /// @brief Computes key hash
    /// @returns Key hash
    [[nodiscard]] auto hash() const noexcept -> usize;

  private:
    /// Number of shaders stored without a heap allocation
    static constexpr usize                        kEmbeddedShaders = 4U;

    SmallVector<Rc<SwvkShader>, kEmbeddedShaders> m_shaders;
    dakt::optional<SwvkSpecConstants>             m_constants;
};

/// @brief Pipeline stats
///
/// Counts the pipelines that were compiled. Owned by the pipeline manager.
struct SwvkPipelineStats {
    dakt::atomic<uint32t> numGraphicsPipelines = {0U};
    dakt::atomic<uint32t> numGraphicsLibraries = {0U};
    dakt::atomic<uint32t> numComputePipelines  = {0U};

    /// Known pipelines that were compiled before they were drawn with
    dakt::atomic<uint32t> numPrebuiltPipelines = {0U};
    /// The ones of them that were drawn with since
    dakt::atomic<uint32t> numPrebuiltUsed      = {0U};
    /// Whole pipelines that a drawing thread had to compile
    dakt::atomic<uint32t> numDrawCompiles      = {0U};
    /// How often and for how many microseconds drawing had to wait for a pipeline
    dakt::atomic<uint32t> numDrawWaits         = {0U};
    dakt::atomic<uint64t> drawWaitTime         = {0U};
    /// Time in microseconds that the workers have spent, all together
    dakt::atomic<uint64t> workerTime           = {0U};

    /// @brief Lets threads continue that wait until something is compiled
    void notifyProgress() noexcept {
      progress += 1U;
      progress.notify_all();
    }

    /// Changes after each library and each pipeline that somebody may wait for
    dakt::atomic<uint32t> progress = {0U};
};

/// @brief Pipeline library handle
///
/// Stores a pipeline library handle and the necessary link flags.
struct SwvkShaderPipelineLibraryHandle {
    VkPipeline             handle    = VK_NULL_HANDLE;
    VkPipelineCreateFlags2 linkFlags = 0U;
};

/// @brief Shader pipeline library
///
/// Stores a pipeline object for either a complete compute pipeline, a pre-rasterization pipeline
/// library consisting of a single vertex shader, or a fragment shader pipeline library. All state
/// unknown at shader compile time will be made dynamic.
///
/// The key of a fragment shader pipeline library can have values of the specialization constants.
/// The driver compiles it in a third of the time then, since most of the code goes away, but it
/// can only be used for states with these values.
class SwvkShaderPipelineLibrary {

  public:
    /// @param device The device
    /// @param factory Creates and owns the layout objects
    /// @param stats Counters to update when the library is first compiled
    /// @param key The shaders. An empty key stands for a fragment library without a shader.
    SwvkShaderPipelineLibrary(SwvkDevice*                  device,
                              SwvkPipelineLayoutFactory*   factory,
                              SwvkPipelineStats*           stats,
                              SwvkShaderPipelineLibraryKey key);

    ~SwvkShaderPipelineLibrary();

    SwvkShaderPipelineLibrary(const SwvkShaderPipelineLibrary&)                    = delete;
    SwvkShaderPipelineLibrary(SwvkShaderPipelineLibrary&&)                         = delete;
    auto operator=(const SwvkShaderPipelineLibrary&) -> SwvkShaderPipelineLibrary& = delete;
    auto operator=(SwvkShaderPipelineLibrary&&) -> SwvkShaderPipelineLibrary&      = delete;

    /// @brief Queries shader module identifier
    ///
    /// Can be used to compile an optimized pipeline using the same shader code, but without having
    /// to wait for the pipeline library for this shader to compile first.
    ///
    /// The library has to have been compiled before, since that creates the pipeline layout.
    /// @param stage Shader stage to query
    /// @returns Shader module identifier. Its size is 0 if identifiers are not supported.
    [[nodiscard]] auto getModuleIdentifier(VkShaderStageFlagBits stage)
      -> VkShaderModuleIdentifierEXT;

    /// @brief Acquires pipeline handle
    ///
    /// Either returns an already compiled pipeline library object, or performs the compilation
    /// step if that has not happened yet. Increments the use count by one.
    /// @returns Vulkan pipeline handle, null if no library can be created
    [[nodiscard]] auto acquirePipelineHandle() -> SwvkShaderPipelineLibraryHandle;

    /// @brief Releases pipeline
    ///
    /// Decrements the use count by 1. If the use count reaches 0, any previously compiled
    /// pipeline library object may be destroyed in order to save memory.
    void releasePipelineHandle();

    /// @brief Compiles the pipeline with default arguments
    ///
    /// This is meant to be called from a worker thread in order to reduce the amount of work done
    /// on the app's main thread.
    void compilePipeline();

    /// @returns Whether a thread has started to compile the pipeline
    [[nodiscard]] auto isStarted() const noexcept -> bool { return m_is_started.load(); }

    /// @brief Has the pipeline compiled with normal priority, now or when that starts
    void hurry() noexcept { m_priority.hurry(); }

    /// @returns Whether the pipeline was compiled, even if that failed. When this changes, so does
    ///          @ref SwvkPipelineStats::progress.
    [[nodiscard]] auto isFinished() const noexcept -> bool { return m_is_finished.load(); }

  private:
    SwvkDevice*                  m_device  = nullptr;
    SwvkPipelineLayoutFactory*   m_factory = nullptr;
    SwvkPipelineStats*           m_stats   = nullptr;

    SwvkShaderPipelineLibraryKey m_shaders;

    /// Created when the shaders are first compiled
    dakt::unique_ptr<SwvkPipelineBindings>          m_layout;

    Mutex                                           m_mutex;
    uint32t                                         m_use_count     = 0U;
    bool                                            m_compiled_once = false;

    WorkPriority                                    m_priority;
    dakt::atomic<bool>                              m_is_started  = {false};
    dakt::atomic<bool>                              m_is_finished = {false};

    dakt::optional<SwvkShaderPipelineLibraryHandle> m_pipeline;

    Mutex                                           m_identifier_mutex;
    SwvkShaderIdentifierSet                         m_identifiers;

    void                                            destroyShaderPipelineLocked() noexcept;

    /// @returns Whether a library stays that was compiled before anything was drawn with it
    [[nodiscard]] auto mustKeepPipeline() const noexcept -> bool;

    [[nodiscard]] auto compileShaderPipelineLocked() -> SwvkShaderPipelineLibraryHandle;

    /// @brief Lets threads continue that wait for the pipeline
    void               finish() noexcept;

    [[nodiscard]] auto compileShaderPipeline(VkPipelineCreateFlags2 flags)
      -> SwvkShaderPipelineLibraryHandle;

    /// @brief Adds the code or the module identifier of one stage
    /// @param specInfo Specialization info, may be null
    /// @returns @c false if @p flags require an identifier, but there is none
    [[nodiscard]] auto addShaderStageLocked(SwvkShaderStageInfo&        stageInfo,
                                            VkShaderStageFlagBits       stage,
                                            VkPipelineCreateFlags2      flags,
                                            const VkSpecializationInfo* specInfo) -> bool;

    [[nodiscard]] auto compileVertexShaderPipeline(const SwvkShaderStageInfo& stageInfo,
                                                   VkPipelineCreateFlags2     flags) const
      -> VkPipeline;

    [[nodiscard]] auto compileFragmentShaderPipeline(const SwvkShaderStageInfo& stageInfo,
                                                     VkPipelineCreateFlags2     flags) const
      -> VkPipeline;

    [[nodiscard]] auto compileComputeShaderPipeline(const SwvkShaderStageInfo& stageInfo,
                                                    VkPipelineCreateFlags2     flags) const
      -> VkPipeline;

    [[nodiscard]] auto getShaderCode(VkShaderStageFlagBits stage) const -> SpirvCodeBuffer;

    void               generateModuleIdentifierLocked(VkShaderModuleIdentifierEXT& identifier,
                                                      const SpirvCodeBuffer&       spirvCode) const;

    [[nodiscard]] auto getShaderStages() const -> VkShaderStageFlags;

    [[nodiscard]] auto getShaderIdentifier(VkShaderStageFlagBits stage)
      -> VkShaderModuleIdentifierEXT&;

    void                      notifyLibraryCompile() const noexcept;

    void                      compileShaders();

    [[nodiscard]] auto        canCreatePipelineLibrary() const -> bool;

    [[nodiscard]] static auto canCreatePipelineLibraryForShader(SwvkShader& shader) -> bool;

    [[nodiscard]] auto        canUsePipelineCacheControl() const noexcept -> bool;

    /// @returns Flags that pipelines need for the binding model of the device
    [[nodiscard]] auto getBindingModelFlags() const noexcept -> VkPipelineCreateFlags2;

    [[nodiscard]] auto getLayoutType() const -> SwvkPipelineLayoutType;

    [[nodiscard]] auto getPipelineLibraryLayout() const -> const SwvkPipelineLayout*;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_SHADER_HXX
