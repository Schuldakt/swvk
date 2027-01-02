/// @file dlaa_frame.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds the scene, its cameras and the place for DLAA in the calls of a frame
/// @version 0.1
/// @date 2026-12-28

#ifndef SWVK_D3D9_DLAA_FRAME_HXX
#define SWVK_D3D9_DLAA_FRAME_HXX

#include <core/config>
#include <core/flags>

#include <array>
#include <optional>
#include <span>

#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_jitter.hxx>
#include <util/vector.hxx>

// Knows nothing of the device, so that tests can play calls to it. d3d9/dlaa.hxx connects the two.
// The rules, and how often they hold in the captures of the game, are in docs/DLAA_HANDOFF.md.

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Constant registers that belong to one name, none if @ref count is 0
struct DlaaRegisters {
    uint16t                      first = 0U;
    uint16t                      count = 0U;

    [[nodiscard]] constexpr auto exists() const noexcept -> bool { return count != 0U; }
};

/// @returns The registers with a name, or nothing if there are not as many constants
[[nodiscard]] auto getRows(dakt::span<const Vector4> constants, DlaaRegisters registers) noexcept
  -> dakt::span<const Vector4>;

/// @brief What the names in the constant table of a vertex shader tell
struct DlaaShaderInfo {
    /// From the object to clip space, @c wvp
    DlaaRegisters worldViewProj    = {};
    /// From the object to the world, @c world
    DlaaRegisters world            = {};
    /// From the world to clip space, @c viewProj. Only shaders without a world matrix have it.
    DlaaRegisters viewProj         = {};
    /// @c BoneMatrixRotations, one quaternion for each bone
    DlaaRegisters boneRotations    = {};
    /// @c BoneMatrixTranslations
    DlaaRegisters boneTranslations = {};
    /// It has these two, or @c BoneMatrixPalette
    bool isSkinned                 = false;
    /// @c WindMatrices, or another animation in the shader
    bool isWind                    = false;
    /// One of the shaders of the interface library
    bool isInterface               = false;
};

/// @brief Reads the constant table of a vertex shader
/// @param bytecode The whole shader
[[nodiscard]] auto readDlaaShaderInfo(dakt::span<const uint8t> bytecode) -> DlaaShaderInfo;

/// @brief A render target or depth buffer
struct DlaaSurface {
    /// Tells surfaces apart and is never followed. Null if there is none.
    const void*                  id                                                    = nullptr;
    uint32t                      width                                                 = 0U;
    uint32t                      height                                                = 0U;

    [[nodiscard]] constexpr auto operator==(const DlaaSurface&) const noexcept -> bool = default;
};

inline constexpr dakt::span<const Vector4> kNoDlaaConstants;

/// @brief The part of the state that matters for a draw
struct DlaaDraw {
    /// Null for the fixed-function pipeline
    const DlaaShaderInfo* shader        = nullptr;
    /// All float constants of the vertex shader
    dakt::span<const Vector4> constants = kNoDlaaConstants;
    DlaaSurface               target    = {};
    DlaaSurface               depth     = {};
    /// The vertices are in window coordinates, which bypasses the vertex shader
    bool isTransformed                  = false;
    bool isBlended                      = false;
    bool hasScissor                     = false;
    bool writesDepth                    = false;
    bool writesColor                    = false;
};

enum class DlaaDrawClass : uint8t {
  kOther,      ///< Fixed function, or a shader without a matrix that is known
  kFullScreen, ///< Transformed vertices
  kInterface,
  kOffScreen,  ///< To a target of another size: portraits, icons
  kShadow,     ///< The same without color: shadow maps
  kPrepass,    ///< Depth only, before the objects are drawn again with color
  kStatic,     ///< Opaque object. Whether it moves is not known here.
  kSkinned,    ///< Opaque object with bones
  kWind,       ///< Opaque object that the vertex shader animates
  kLight,      ///< An opaque object again, for one more light
  kBlended,    ///< Transparent object or particles
  kCount,
};

inline constexpr usize kDlaaDrawClassCount = static_cast<usize>(DlaaDrawClass::kCount);

enum class DlaaCameraId : uint8t {
  kNone, ///< No perspective, or not the picture of the scene
  kWorld,
  kSky,  ///< Only turns. Its objects are behind everything else.
};

/// @brief What the tracker found out about a draw
struct DlaaDrawInfo {
    DlaaDrawClass drawClass = DlaaDrawClass::kOther;
    DlaaCameraId  camera    = DlaaCameraId::kNone;
    /// The scene is complete, and this draw is the first that does not belong to it
    bool isPoint            = false;
    /// The draw is a part of the picture that DLAA gets, so it has to be jittered
    bool isJittered         = false;
    /// Only with a camera
    double depthScale       = 0.0;
};

/// @brief Whether a frame can get DLAA
enum class DlaaFrameState : uint8t {
  kReady,
  kNoScene,  ///< Loading screens and the like
  kNoPoint,  ///< There is a scene, but nothing after it
  kNoCamera, ///< There is a scene without a world camera
  kCount,
};

inline constexpr usize kDlaaFrameStateCount = static_cast<usize>(DlaaFrameState::kCount);

/// @brief Why the pictures before this frame are of no use for it
enum class DlaaReset : uint8t {
  kNoHistory  = 1U << 0U, ///< The frame before was not @c kReady
  kDevice     = 1U << 1U, ///< @c Reset
  kSize       = 1U << 2U, ///< The size of the picture has changed
  kProjection = 1U << 3U, ///< Another field of view or depth range
  kMove       = 1U << 4U, ///< The camera is somewhere else
  kTurn       = 1U << 5U, ///< The camera looks somewhere else
};

using DlaaResetFlags                   = dakt::Flags<DlaaReset>;

inline constexpr usize kDlaaResetCount = 6U;

/// @brief One of the two cameras of a frame
struct DlaaSceneCamera {
    DlaaCamera camera;
    /// Number of draws before the point
    uint32t draws       = 0U;
    /// Number of draws whose matrices were combined
    uint32t samples     = 0U;
    /// How far the matrices of single draws are off, in pixels
    double medianError  = 0.0;
    double largestError = 0.0;
    /// Range of @ref DlaaDepthMapping::scale over all draws
    double lowestScale  = 0.0;
    double highestScale = 0.0;
};

/// @brief Everything about a frame that DLAA needs, complete at the point
struct DlaaFrame {
    DlaaFrameState state = DlaaFrameState::kNoScene;
    /// The history has to be dropped if any is set. Only for a frame that is ready.
    DlaaResetFlags reset;
    /// Whether @ref color and @ref depth come from copies of the game. Otherwise, they are what the
    /// last draw of the scene used.
    bool isCopied = false;
    /// The finished scene, without interface
    DlaaSurface color;
    /// Its depth buffer
    DlaaSurface depth;
    /// Size of the picture
    uint32t width  = 0U;
    uint32t height = 0U;
    /// Where the draws with @ref DlaaDrawInfo::isJittered are moved to. Known from the start of the
    /// frame, and the same for all of them. The cameras do not contain it.
    DlaaOffset                      jitter;

    dakt::optional<DlaaSceneCamera> world;
    /// Missing in most interiors. Use the rotation of the world camera then.
    dakt::optional<DlaaSceneCamera> sky;

    /// Change of the world camera since the frame before, if that was ready
    double move                                     = 0.0;
    double turn                                     = 0.0;

    /// Indexed with @ref DlaaDrawClass
    dakt::array<uint32t, kDlaaDrawClassCount> draws = {};
    /// Draws of the scene after the point. They must not be jittered.
    uint32t lateDraws                               = 0U;
    /// Draws of the interface before the point. DLAA would blur them.
    uint32t earlyInterface                          = 0U;

    /// @returns The value in the depth buffer from which on pixels belong to the sky camera
    ///
    /// No object of the world camera can reach it, however far away it is.
    [[nodiscard]] auto getSkyDepth() const noexcept -> double {
      return world ? world->camera.depth.scale : 1.0;
    }
};

/// @brief Follows the calls of the game, on its thread
///
/// Everything has to be called in the order of the game. A frame is over with @ref endFrame.
class DlaaFrameTracker {

  public:
    /// @brief Sets the back buffer. The scene has the same size.
    void setBackBuffer(const DlaaSurface& backBuffer) noexcept { m_back_buffer = backBuffer; }

    [[nodiscard]] auto backBuffer() const noexcept -> const DlaaSurface& { return m_back_buffer; }

    /// @brief Sets the length of the jitter, see @ref DlaaJitter::setPhases
    ///
    /// The current frame keeps its offset. Without a call, there is no jitter.
    void setJitterPhases(uint32t phases) noexcept { m_jitter.setPhases(phases); }

    /// @brief Notes a @c Clear
    /// @param colorOnly Whether depth and stencil are kept
    void clear(const DlaaSurface& target, bool colorOnly) noexcept;

    /// @brief Notes a @c StretchRect of a whole surface to one of the same size
    /// @param isDepth Whether it copies depth
    void copy(const DlaaSurface& source, const DlaaSurface& destination, bool isDepth) noexcept;

    /// @brief Notes a draw, before it is carried out
    ///
    /// If the result has @ref DlaaDrawInfo::isPoint, @ref current is complete.
    [[nodiscard]] auto draw(const DlaaDraw& draw) noexcept -> DlaaDrawInfo;

    /// @brief Notes a @c Reset of the device. No surface from before is used again.
    void reset() noexcept;

    /// @returns The frame so far
    [[nodiscard]] auto current() const noexcept -> const DlaaFrame& { return m_frame; }

    /// @returns The frame before, or nothing if it is not of use for the current one
    [[nodiscard]] auto previous() const noexcept -> const dakt::optional<DlaaFrame>& {
      return m_previous;
    }

    /// @brief Ends the frame
    /// @returns The finished frame, valid until the next call
    auto endFrame() noexcept -> const DlaaFrame&;

  private:
    static constexpr usize kMaxSamples = 32U;

    /// @brief The draws of one camera
    struct Collector {
        uint32t                              draws        = 0U;
        uint32t                              samples      = 0U;
        double                               lowestScale  = 0.0;
        double                               highestScale = 0.0;
        dakt::array<DlaaMatrix, kMaxSamples> matrices     = {};
    };

    DlaaFrame                 m_frame;
    dakt::optional<DlaaFrame> m_previous;
    DlaaFrame                 m_last;
    DlaaJitter                m_jitter;

    Collector                 m_world;
    Collector                 m_sky;

    DlaaSurface               m_back_buffer;

    /// Whether the color of the prepass is gone, so that the objects follow
    bool               m_after_prepass = false;
    bool               m_found         = false;
    bool               m_was_reset     = false;

    DlaaSurface        m_scene_target;
    DlaaSurface        m_scene_depth;
    DlaaSurface        m_color_copy;
    DlaaSurface        m_depth_copy;

    [[nodiscard]] auto isScreenSized(const DlaaSurface& surface) const noexcept -> bool {
      return surface.id
             != nullptr
             && surface.width
             == m_back_buffer.width
             && surface.height
             == m_back_buffer.height;
    }

    [[nodiscard]] auto hasScene() const noexcept -> bool {
      return m_world.draws != 0U || m_sky.draws != 0U;
    }

    /// @returns Class and camera, without counting anything
    [[nodiscard]] auto classify(const DlaaDraw& draw) const noexcept -> DlaaDrawInfo;

    /// @returns Whether the scene is complete if a draw does not belong to it
    [[nodiscard]] auto isSceneComplete(const DlaaDraw& draw, DlaaDrawClass drawClass) const noexcept
      -> bool;

    void addSceneDraw(const DlaaDraw& draw, const DlaaDrawInfo& info) noexcept;

    /// @brief Forgets the current frame
    void startFrame() noexcept;

    /// @brief Fills in everything that is known at the point
    void               finishScene() noexcept;

    [[nodiscard]] auto makeSceneCamera(const Collector& collector) const noexcept
      -> dakt::optional<DlaaSceneCamera>;

    /// @brief Compares the frame with the one before
    void compareFrames() noexcept;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DLAA_FRAME_HXX
