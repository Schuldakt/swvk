/// @file options.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Configuration options of the Direct3D 9 frontend
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_OPTIONS_HXX
#define SWVK_D3D9_OPTIONS_HXX

#include <core/config>

#include <string>

#include <config/config.hxx>
#include <swtor-vk/adapter.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief How shaders emulate the Direct3D 9 rule that anything times zero is zero
enum class D3D9FloatEmulation : uint8t {
  kDisabled = 0,
  kEnabled  = 1,
  kStrict   = 2,
};

/// @brief What the DLAA analysis shows on the screen, also without @c d3d9.dlaa
enum class D3D9DlaaDebug : uint8t {
  kNone   = 0U,
  kDepth  = 1U, ///< Distance of every pixel instead of the scene, with the bars of @ref kState
  kCamera = 2U, ///< The camera of every pixel instead of the scene, with the bars as well
  kState  = 3U, ///< Bars over the picture: point found, sky camera, reset, error of the camera
  kMotion = 4U, ///< The motion vectors instead of the scene, only while DLAA works, with the bars
};

/// @brief Frontend options
struct D3D9Options {
    /// @brief Reads the options from a configuration
    /// @param adapter Adapter to pick driver-dependent defaults for. May be @c nullptr, as it is
    ///                before a device exists.
    /// @param config The configuration
    D3D9Options(const SwvkAdapter* adapter, const Config& config);

    /// Override PCI vendor and device IDs reported to the application. This may make apps think
    /// they are running on a different GPU than they do and behave differently. -1 for none.
    int32t       customVendorId;
    int32t       customDeviceId;
    dakt::string customDeviceDesc;

    /// Forced aspect ratio, disable other modes
    dakt::string forceAspectRatio;

    /// Present interval. Overrides the value in D3DPRESENT_PARAMS used in swapchain present.
    int32t presentInterval;

    /// Override maximum frame latency if the app specifies a higher value. May help with frame
    /// timing issues.
    int32t maxFrameLatency;

    /// Limit frame rate
    int32t maxFrameRate;

    /// Max shader model the device can support in the caps
    uint32t shaderModel;

    /// Least anisotropy of samplers with a linear filter and mip maps
    ///
    /// The application can ask for more, but not for less. 0, the default, and -1 leave it to the
    /// application: the option for texture filtering in the menu of the game asks for 1, 4, 8
    /// or 16.
    /// @c D3D9DeviceEx::bindSampler has the exceptions.
    int32t samplerAnisotropy;

    /// Mipmap LOD bias
    ///
    /// Enforces the given LOD bias for all samplers.
    float samplerLodBias;

    /// LOD bias of samplers with an anisotropy of 8 or more, on top of any other
    ///
    /// Nvidia's Vulkan driver takes coarser mips for them than its Direct3D 9 driver, by up to half
    /// a level. -0.25 makes them equal, measured with driver 621.47, and is the default for the
    /// proprietary driver. 0 turns it off, and is the default for all others.
    float anisotropyLodBias;

    /// LOD bias of textures while DLAA works, on top of any other. -0.5 by default.
    ///
    /// DLAA collects details over several frames, so textures can be sharper than one frame could
    /// show. NVIDIA recommends -1, and at most 0 for textures that flicker.
    /// @c D3D9DeviceEx::bindSampler has the exceptions.
    float dlaaLodBias;

    /// Max available memory override, in MiB
    ///
    /// Changes the max initial value used in tracking and GetAvailableTextureMem
    uint32t maxAvailableMemory;

    /// Forced refresh rate, disable other modes
    uint32t forceRefreshRate;

    /// Use device local memory for constant buffers
    Tristate deviceLocalConstantBuffers;

    /// D3D9 Floating Point Emulation (anything * 0 = 0)
    D3D9FloatEmulation d3d9FloatEmulation;

    /// Whether shaders use FP16 for partial precision instructions
    bool useFp16;

    /// Reports Nvidia GPUs running on the proprietary driver as a different vendor (usually AMD)
    bool hideNvidiaGpu;

    /// Reports Nvidia GPUs running on NVK as a different vendor (usually AMD)
    bool hideNvkGpu;

    /// Reports AMD GPUs as a different vendor (usually Nvidia)
    bool hideAmdGpu;

    /// Reports Intel GPUs as a different vendor (usually AMD)
    bool hideIntelGpu;

    /// Whether or not to set the process as DPI aware in Windows when the API interface is created
    bool dpiAware;

    /// Whether or not to do a fast path clear if we're close enough to the whole render target
    bool lenientClear;

    /// Defer surface creation
    bool deferSurfaceCreation;

    /// Support depth formats for cube textures
    bool supportCubeDepthFormats;

    /// Support the DF16 & DF24 texture format
    bool supportDfFormats;

    /// Support X4R4G4B4
    bool supportX4R4G4B4;

    /// Use D32f for D24
    bool useD32forD24;

    /// Disable D3DFMT_A8 for render targets
    bool disableA8Rt;

    /// Whether or not to respect memory tracking for failing resource allocation
    bool memoryTrackTest;

    /// Restrict the mode count to ensure a maximum total count of 24
    bool modeCountCompatibility;

    /// Always use a spec constant to determine sampler type (instead of just in PS 1.x)
    bool forceSamplerTypeSpecConstants;

    /// Forces sample rate shading
    bool forceSampleRateShading;

    /// Allow D3DLOCK_DISCARD
    bool allowDiscard;

    /// Enumerate adapters by displays
    bool enumerateByDisplays;

    /// Report displays on the same Vulkan device as one adapter group
    bool adapterGroups;

    /// Cached dynamic buffers: Maps all buffers in cached memory
    bool cachedWriteOnlyBuffers;

    /// Allow direct buffer mapping
    bool allowDirectBufferMapping;

    /// Force flushing D3DPOOL_DEFAULT buffers at draw time rather than on unlock. Works around
    /// games that write to buffers after unlocking them.
    bool forceDrawTimeBufferUpload;

    /// Free the copy in system memory of a static buffer after each upload
    ///
    /// Another lock without D3DLOCK_DISCARD has to wait for the GPU once, to get the contents back.
    /// The game locks nearly all of these buffers a single time. Small buffers keep their copy, and
    /// all do once this happened 16 times. Turn it off for an application that writes to a buffer
    /// after unlocking it.
    bool releaseBufferCopies;

    /// Ignore the lock range passed to Buffer::Lock for buffers in the D3DPOOL_DEFAULT and mark the
    /// whole buffer dirty instead. Used for games that pass incorrect values.
    bool ignoreDefaultBufferLockRange;

    /// Don't use non seamless cube maps
    bool seamlessCubes;

    /// Clamps negative LOD bias
    bool clampNegativeLodBias;

    /// Enable emulation of device loss when a fullscreen app loses focus
    bool deviceLossOnFocusLoss;

    /// Count losable resources, and reject calls to Reset() if any are still alive
    bool countLosableResources;

    /// Ensure that for the same D3D commands the output VK commands don't change between runs.
    /// Useful for comparative benchmarking, can negatively affect performance.
    bool reproducibleCommandStream;

    /// Add an extra front buffer to make GetFrontBufferData() work correctly when the swapchain
    /// only has a single buffer
    bool extraFrontbuffer;

    /// Replace multisampling with DLAA
    ///
    /// Automatic by default: on if NVIDIA's @c nvngx_dlss.dll is there, which only happens if the
    /// user has copied it next to the program, and off without a word if not. See
    /// @ref D3D9Dlaa::isWanted.
    ///
    /// Render targets and depth buffers with several samples really have one. The application still
    /// sees the number that it asked for. The anti-aliasing setting of the game selects the model:
    /// "Off" is no DLAA either. See @ref selectDlaaPreset.
    Tristate dlaa;

    /// Have NVIDIA's runtime make the picture, only with @ref dlaa
    ///
    /// Off is for debugging, and needs neither the runtime nor its DLL, which are not touched then.
    /// Everything else stays, so the picture is that of a single sample, and moves with the jitter.
    bool dlaaEvaluate;

    /// @c depth, @c camera, @c state or @c motion, anything else for none
    D3D9DlaaDebug dlaaDebug;

    /// Number of frames after which the offsets of the scene start again, only with @ref dlaa. 0 to
    /// draw the scene without offsets, for debugging.
    uint32t dlaaJitterPhases;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_OPTIONS_HXX
