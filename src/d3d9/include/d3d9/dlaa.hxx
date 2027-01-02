/// @file dlaa.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the Direct3D 9 device keeps for DLAA
/// @version 0.1
/// @date 2026-12-28

#ifndef SWVK_D3D9_DLAA_HXX
#define SWVK_D3D9_DLAA_HXX

#include <core/config>

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <config/config.hxx>
#include <d3d9/dlaa_dump.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_jitter.hxx>
#include <d3d9/dlaa_log.hxx>
#include <d3d9/dlaa_objects.hxx>
#include <d3d9/dlaa_preset.hxx>
#include <d3d9/dlaa_renderer.hxx>
#include <d3d9/dlaa_view.hxx>
#include <d3d9/options.hxx>
#include <d3d9/shader.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <swtor-vk/object_motion.hxx>
#include <swtor-vk/options.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief What the constant tables of the vertex shaders tell, read when a shader is first drawn
class DlaaShaderTable {

  public:
    [[nodiscard]] auto get(D3D9VertexShader& shader) -> const DlaaShaderInfo&;

  private:
    /// Indexed with the number of the object, which is never used twice
    dakt::unordered_map<uint32t, DlaaShaderInfo> m_shaders;
    const DlaaShaderInfo*                        m_last_info = nullptr;
    uint32t                                      m_last_id   = 0U;
};

/// @brief Whether the scene gets DLAA
enum class D3D9DlaaState : uint8t {
  /// Not asked for, or it does not work, or the application wants no anti-aliasing at all.
  /// Multisampling is what the application wants.
  kOff,
  kActive,  ///< The scene is drawn with one sample and jitter, and DLAA smooths it
  kStopped, ///< It worked and has failed. There is one sample until the next @c Reset, and no
            ///< jitter
};

/// @brief A draw of an object that may have moved
struct D3D9DlaaCandidate {
    /// Everything but the matrices and the bones of the frame before
    SwvkObjectMotionDraw draw;
    /// From @ref DlaaObjectTracker::add
    uint32t index = 0U;
    /// From the object to clip space
    DlaaRows now  = {};
};

/// @brief The parts of DLAA, only created if NVIDIA's DLL is there or an option asks for it
///
/// Belongs to the thread of the game. The device fills it in, see the methods with @c Dlaa in
/// their name in dlaa.cxx.
struct D3D9Dlaa {
    /// @param device The device of the backend
    /// @param options The options of the frontend
    /// @param api NVIDIA's runtime, or what a test has instead
    D3D9Dlaa(const Rc<SwvkDevice>&        device,
             const D3D9Options&           options,
             dakt::unique_ptr<SwvkNgxApi> api)
        : log(options.dlaaDebug != D3D9DlaaDebug::kNone)
        , view(device)
        , renderer(isWanted(options, device->instance()->ngxLibrary().has_value())
                     ? dakt::make_unique<DlaaRenderer>(device, options, dakt::move(api))
                     : nullptr)
        , isWatched(isObserved(options))
        , debug(options.dlaaDebug)
        , phases(options.dlaaJitterPhases)
        , objectRows(device) {}

    /// @returns Whether to try DLAA. Without this, NVIDIA's runtime is never called.
    /// @param hasLibrary Whether NVIDIA's DLL was found, see @ref SwvkInstance::ngxLibrary
    [[nodiscard]] static auto isWanted(const D3D9Options& options, bool hasLibrary) noexcept
      -> bool {
      return options.dlaa == Tristate::kAuto ? hasLibrary : options.dlaa == Tristate::kTrue;
    }

    /// @returns Whether anything needs an object of this class
    /// @param hasLibrary As for @ref isWanted
    [[nodiscard]] static auto isNeeded(const D3D9Options& options, bool hasLibrary) -> bool {
      return isWanted(options, hasLibrary) || isObserved(options);
    }

    /// @returns Whether somebody wants to see the analysis, whether or not there is DLAA
    [[nodiscard]] static auto isObserved(const D3D9Options& options) -> bool {
      return options.dlaaDebug != D3D9DlaaDebug::kNone || DlaaDump::isRequested();
    }

    /// @returns Whether DLAA really works, which the option alone does not say
    [[nodiscard]] auto isActive() const noexcept -> bool { return state == D3D9DlaaState::kActive; }

    /// @returns Whether multisampled images are created with one sample
    ///
    /// Only changes in @c Reset, when the application has released all of them, or if the back
    /// buffer has one sample anyway.
    [[nodiscard]] auto replacesSamples() const noexcept -> bool {
      return state != D3D9DlaaState::kOff;
    }

    /// @returns Whether anybody needs to know what is drawn, apart from the setting of the game
    [[nodiscard]] auto isAnalyzing() const noexcept -> bool {
      return state != D3D9DlaaState::kOff || isWatched || log.hasFile();
    }

    /// @brief Changes the state, and the jitter with it, from the next frame on
    void setState(D3D9DlaaState value) noexcept {
      state = value;
      // The debug views alone must not change the scene
      tracker.setJitterPhases(isActive() ? phases : 0U);
    }

    /// @brief Forgets the objects of the frame before the last one
    /// @param isUsable Whether the frame that ends is of use for the next one
    void endObjects(bool isUsable) {
      objects.endFrame(isUsable);
      objectRows.endFrame();
      candidates.clear();
      movingObjectCount = 0U;
    }

    void forgetImages() noexcept {
      colorImage  = nullptr;
      depthImage  = nullptr;
      sceneTarget = nullptr;
      hasCopies   = false;
      hasPicture  = false;
    }

    DlaaFrameTracker tracker;
    DlaaShaderTable  shaders;
    DlaaLog          log;
    DlaaView         view;
    DlaaDump         dump;
    /// Null if DLAA is not wanted. Belongs to the CS thread.
    dakt::unique_ptr<DlaaRenderer> renderer;
    /// Whether a debug view or files are asked for
    bool          isWatched = false;
    D3D9DlaaDebug debug;
    /// Length of the jitter while DLAA is active
    uint32t       phases = 0U;
    D3D9DlaaState state  = D3D9DlaaState::kOff;

    /// The anti-aliasing setting of the game
    DlaaSettingTracker game;
    /// Size of the back buffer
    VkExtent2D extent = {};
    /// The model that the setting of the game asks for, whether or not it works
    dakt::optional<SwvkNgxPreset> wanted;
    /// The model in use, nothing while the state is not @c kActive
    dakt::optional<SwvkNgxPreset> preset;
    /// The last line in the log about all of that
    dakt::string description;

    /// Whether the scene of this frame is the picture of DLAA. FXAA has nothing to do then.
    bool hasPicture = false;
    /// Whether the last draw is an object that can move
    bool isObject   = false;

    /// The images of the scene in the frame that the tracker is in. Null before they are known.
    Rc<SwvkImage> colorImage;
    Rc<SwvkImage> depthImage;
    /// Where the scene was drawn to when the images were taken from there
    const void* sceneTarget = nullptr;
    /// Whether the images come from copies of the game
    bool hasCopies          = false;

    /// What the viewport is moved by, for the draws since it was last changed
    DlaaOffset viewportOffset;
    /// How often the viewport had to be set in this frame for no other reason than the jitter
    uint32t viewportUpdates             = 0U;

    /// How many objects are drawn once more in this frame, for their motion
    uint32t           movingObjectCount = 0U;
    DlaaObjectTracker objects;
    DlaaObjectRows    objectRows;
    /// Objects that may be among them, until all are known
    dakt::vector<D3D9DlaaCandidate> candidates;

    /// Processor time of the analysis in this frame, in clock cycles
    uint64t cycles      = 0U;
    /// Frames for which the last reset is still shown
    uint32t resetFrames = 0U;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DLAA_HXX
