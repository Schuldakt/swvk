/// @file options.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Configuration options of the rendering backend
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_OPTIONS_HXX
#define SWVK_SWTOR_VK_OPTIONS_HXX

#include <core/config>

#include <string>
#include <string_view>

#include <config/config.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief The model that NVIDIA's DLSS uses for DLAA
enum class SwvkNgxPreset : uint8t {
  /// In the options: the one that belongs to the game's own anti-aliasing setting. For the runtime:
  /// whatever NVIDIA recommends, at the moment K.
  kDefault,
  kJ, ///< Like K, with less ghosting and more flicker
  kK, ///< The recommended one
  kL, ///< Sharper and more expensive
  kM, ///< Between K and L
};

/// @returns The name of a preset, as in the option
[[nodiscard]] auto presetName(SwvkNgxPreset preset) noexcept -> dakt::string_view;

/// @brief Backend options
///
/// Read from the configuration with the @c swvk. prefix, for example
/// <tt>swvk.numCompilerThreads = 4</tt>.
struct SwvkOptions {
    SwvkOptions() = default;

    /// @brief Reads the options from a configuration
    explicit SwvkOptions(const Config& config);

    /// Enable debug utils
    bool enableDebugUtils                  = false;

    /// Enable memory defragmentation
    Tristate enableMemoryDefrag            = Tristate::kAuto;

    /// Number of compiler threads. 0 picks a number from the CPU core count.
    int32t numCompilerThreads              = 0;

    /// Enable graphics pipeline library
    Tristate enableGraphicsPipelineLibrary = Tristate::kAuto;

    /// Enable descriptor heap
    Tristate enableDescriptorHeap          = Tristate::kAuto;

    /// Enable descriptor buffer
    Tristate enableDescriptorBuffer        = Tristate::kAuto;

    /// Enable unified image layout path
    bool enableUnifiedImageLayout          = true;

    /// Enables pipeline lifetime tracking
    Tristate trackPipelineLifetime         = Tristate::kAuto;

    /// Keep the pipeline libraries of shaders that nothing was drawn with
    ///
    /// Otherwise they are only compiled to have them in the driver's pipeline cache, and created
    /// again from there for the first draw. This saves about 0.2 MiB of private memory for each.
    bool keepUnusedLibraries               = false;

    /// Shader-related options
    Tristate useRawSsbo                    = Tristate::kAuto;

    /// HUD elements
    dakt::string hud;

    /// Forces swap chain into MAILBOX (if true) or FIFO_RELAXED (if false) present mode
    Tristate tearFree                    = Tristate::kAuto;

    /// Controls VK_NV_low_latency2
    Tristate enableNvLowLatency2         = Tristate::kAuto;

    /// Hides integrated GPUs if dedicated GPUs are present. May be necessary for some games that
    /// incorrectly assume monitor layouts.
    bool hideIntegratedGraphics          = false;

    /// Clears all mapped memory to zero.
    bool zeroMappedMemory                = false;

    /// Allows full-screen exclusive mode on Windows
    bool allowFse                        = false;

    /// Distance of the ticks of Windows' clock in milliseconds, for as long as there is a device. 0
    /// leaves it alone. An experiment: it makes timed waits of the application shorter.
    int32t timerPeriod                   = 0;

    /// Whether to enable tiler optimizations
    Tristate tilerMode                   = Tristate::kAuto;

    /// Overrides the memory budget, in bytes. 0 leaves it to the driver.
    VkDeviceSize maxMemoryBudget         = 0U;

    /// Whether to use custom sin/cos approximation
    Tristate lowerSinCos                 = Tristate::kAuto;

    /// Enables implicit resolves that are used to deal with MSAA-related undefined behaviour.
    bool enableImplicitResolves          = true;

    /// Enables NV_raw_access_chains extension on Nvidia
    bool enableNvRawAccessChains         = true;

    /// Enables CUDA interop extensions if available
    bool enableNvCudaInterop             = true;

    /// Enable present timing features
    bool enablePresentTiming             = true;

    /// Enable descriptor update templates
    bool enableDescriptorUpdateTemplates = false;

    /// Whether scratch memory in shaders needs zero-initialization to work around game bugs.
    bool zeroShaderScratchMemory         = false;

    /// Only devices whose name contains this text are used
    dakt::string deviceFilter;

    /// Whether the device has to be ready for DLAA. This is the option @c d3d9.dlaa of the
    /// frontend, which is needed here because it changes how the instance and the device are
    /// created. Automatic is the same as on here: without NVIDIA's DLL, nothing is different.
    Tristate enableNgx = Tristate::kAuto;

    /// Folder of NVIDIA's nvngx_dlss.dll, if it is not next to the program
    dakt::string ngxPath;

    /// The model that DLAA uses, unless the game's own setting is to choose it
    SwvkNgxPreset dlaaPreset = SwvkNgxPreset::kDefault;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_OPTIONS_HXX
