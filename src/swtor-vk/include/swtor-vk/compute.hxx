/// @file compute.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compute pipelines and their variants
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_COMPUTE_HXX
#define SWVK_SWTOR_VK_COMPUTE_HXX

#include <core/config>

#include <array>
#include <optional>
#include <string>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// Specialization constants that belong to the client API
inline constexpr uint32t kUserSpecConstantMask = (1U << kMaxNumSpecConstants) - 1U;

/// @brief Specialization constant state for pipelines
///
/// Can only be used when all pipeline state is known. Constants that are 0 are left out, since
/// that is the value they have in the shader.
struct SwvkPipelineSpecConstantState {
    SwvkPipelineSpecConstantState() = default;

    /// @param mask The constants that the shaders use
    /// @param state Values of the constants
    SwvkPipelineSpecConstantState(uint32t mask, const SwvkScInfo& state);

    /// Refers to the arrays of the object that it was created in. A copy of this object can be
    /// compared, but not passed to Vulkan.
    VkSpecializationInfo                                        scInfo         = {};
    dakt::array<VkSpecializationMapEntry, kMaxNumSpecConstants> scConstantMap  = {};
    dakt::array<uint32t, kMaxNumSpecConstants>                  scConstantData = {};

    [[nodiscard]] auto eq(const SwvkPipelineSpecConstantState& other) const noexcept -> bool;

    [[nodiscard]] auto hash() const noexcept -> usize;

    /// @brief Describes the constants that are set, one per line
    /// @returns The text for the log, empty if every constant is 0
    [[nodiscard]] static auto describe(const SwvkScInfo& state) -> dakt::string;
};

/// @brief Shaders used in compute pipelines
struct SwvkComputePipelineShaders {
    Rc<SwvkShader>     cs;

    [[nodiscard]] auto eq(const SwvkComputePipelineShaders& other) const noexcept -> bool {
      return cs == other.cs;
    }

    [[nodiscard]] auto hash() const noexcept -> usize { return SwvkShader::getCookie(cs); }
};

/// @brief Compute pipeline instance
struct SwvkComputePipelineInstance {
    VkPipeline handle = VK_NULL_HANDLE;
};

/// @brief Compute pipeline
///
/// Stores a compute pipeline object and the corresponding pipeline layout. Unlike graphics
/// pipelines, compute pipelines do not need to be recompiled against any sort of pipeline state
/// other than specialization constants.
class SwvkComputePipeline {

  public:
    /// @param device The device
    /// @param factory Creates and owns the layout objects
    /// @param stats Counters to update when a variant is compiled
    /// @param shaders The shaders
    /// @param library Pipeline library of the shader. Must outlive this object.
    SwvkComputePipeline(SwvkDevice*                device,
                        SwvkPipelineLayoutFactory* factory,
                        SwvkPipelineStats*         stats,
                        SwvkComputePipelineShaders shaders,
                        SwvkShaderPipelineLibrary* library);

    ~SwvkComputePipeline();

    SwvkComputePipeline(const SwvkComputePipeline&)                    = delete;
    SwvkComputePipeline(SwvkComputePipeline&&)                         = delete;
    auto operator=(const SwvkComputePipeline&) -> SwvkComputePipeline& = delete;
    auto operator=(SwvkComputePipeline&&) -> SwvkComputePipeline&      = delete;

    /// @returns Shaders used by the pipeline
    [[nodiscard]] auto shaders() const noexcept -> const SwvkComputePipelineShaders& {
      return m_shaders;
    }

    /// @returns Pipeline layout
    [[nodiscard]] auto getLayout() const noexcept -> const SwvkPipelineBindings* {
      return &m_layout;
    }

    /// @brief Queries spec constant mask
    ///
    /// This only includes user spec constants.
    /// @returns Bit mask of used spec constants
    [[nodiscard]] auto getSpecConstantMask() const -> uint32t {
      return m_shaders.cs->metadata().specConstantMask & kUserSpecConstantMask;
    }

    /// @brief Retrieves pipeline handle
    ///
    /// Compiles the pipeline if necessary. Only one thread may call this at a time.
    /// @param state Pipeline state
    /// @returns Pipeline handle, null if the pipeline cannot be compiled
    [[nodiscard]] auto getPipelineHandle(const SwvkComputePipelineStateInfo& state) -> VkPipeline;

    /// @brief Debug name
    /// @returns The start of the compute shader's debug name
    [[nodiscard]] auto debugName() const noexcept -> const char* { return m_debug_name.c_str(); }

  private:
    SwvkDevice*                m_device  = nullptr;
    SwvkPipelineStats*         m_stats   = nullptr;

    SwvkShaderPipelineLibrary* m_library = nullptr;
    /// Empty until the pipeline is used for the first time
    dakt::optional<VkPipeline> m_library_handle;

    SwvkComputePipelineShaders m_shaders;
    SwvkPipelineBindings       m_layout;

    dakt::string               m_debug_name;

    Mutex                      m_mutex;
    SwvkPipelineVariantTable<SwvkComputePipelineStateInfo, SwvkComputePipelineInstance> m_pipelines;

    [[nodiscard]] auto createInstance(const SwvkComputePipelineStateInfo& state)
      -> SwvkComputePipelineInstance*;

    [[nodiscard]] auto createPipeline(const SwvkComputePipelineStateInfo& state) const
      -> VkPipeline;

    void logPipelineState(LogLevel level, const SwvkComputePipelineStateInfo& state) const;

    [[nodiscard]] auto createDebugName() const -> dakt::string;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_COMPUTE_HXX
