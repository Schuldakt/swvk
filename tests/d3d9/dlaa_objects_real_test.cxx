/// @file dlaa_objects_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the motion vectors of objects pixel by pixel on the driver of the machine
/// @version 0.1
/// @date 2026-12-29

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_motion.hxx>
#include <d3d9/dlaa_moving.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/motion_vectors.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace test::d3d9 {

struct Dlaa {
    using Type = dakt::unique_ptr<D3D9Dlaa> D3D9DeviceEx::*;
    friend auto                             memberOf(Dlaa tag) noexcept -> Type;
};

struct Decide {
    using Type = void (D3D9DeviceEx::*)(const D3DPRESENT_PARAMETERS&);
    friend auto       memberOf(Decide tag) noexcept -> Type;
};

struct EndFrame {
    using Type = void (D3D9DeviceEx::*)();
    friend auto       memberOf(EndFrame tag) noexcept -> Type;
};

template struct Expose<Dlaa, &D3D9DeviceEx::m_dlaa>;
template struct Expose<Decide, &D3D9DeviceEx::decideDlaa>;
template struct Expose<EndFrame, &D3D9DeviceEx::endDlaaFrame>;

} // namespace test::d3d9

namespace {

namespace fs = dakt::filesystem;

using test::DeviceSetup;
using test::dlaa::makeMoment;
using test::dlaa::Moment;
using test::dlaa::MovingScene;
using test::dlaa::SceneOptions;
using test::draw::Canvas;
using test::draw::kSize;
using test::real::Model;
using test::real::modelOf;
using test::real::RealDevice;

using Vector2                 = dakt::array<double, 2U>;

constexpr uint32t kFrameCount = 5U;
constexpr double  kHalf       = 0.5;

/// @brief A folder for the files of this process, which is removed at the end
class TemporaryFolder {

  public:
    TemporaryFolder()
        : m_path(fs::temp_directory_path()
                 / dakt::format("swvk_objects_{}", ::GetCurrentProcessId())) {}

    ~TemporaryFolder() {
      try {
        dakt::error_code error;
        fs::remove_all(m_path, error);
      } catch (...) {
        dakt::terminate();
      }
    }

    TemporaryFolder(const TemporaryFolder&)                                  = delete;
    TemporaryFolder(TemporaryFolder&&)                                       = delete;
    auto               operator=(const TemporaryFolder&) -> TemporaryFolder& = delete;
    auto               operator=(TemporaryFolder&&) -> TemporaryFolder&      = delete;

    [[nodiscard]] auto path() const noexcept -> const fs::path& { return m_path; }

  private:
    fs::path m_path;
};

/// @returns The texels of a file of @c SwvkContext::dumpImage, which have four bytes, or nothing
auto readTexels(const fs::path& path) -> dakt::vector<uint32t> {
  constexpr usize          kHeaderSize = 24U;
  constexpr usize          kCount      = usize{kSize} * usize{kSize};

  dakt::ifstream           file(path, dakt::ios::binary);
  const dakt::vector<char> Bytes{dakt::istreambuf_iterator<char>(file), {}};
  dakt::vector<uint32t>    result;

  if (Bytes.size() == kHeaderSize + (kCount * sizeof(uint32t))) {
    result.resize(kCount);
    dakt::memcpy(result.data(), &Bytes[kHeaderSize], kCount * sizeof(uint32t));
  }

  return result;
}

/// @returns The value of a float with 16 bits
auto fromHalf(uint32t bits) -> double {
  constexpr uint32t kMantissaBits = 10U;
  constexpr uint32t kMantissa     = 0x3FFU;
  constexpr uint32t kExponent     = 0x1FU;
  constexpr uint32t kSign         = 0x8000U;
  /// Exponent of the last bit of the mantissa of the smallest number
  constexpr int kSmallest         = -24;

  const auto    Exponent          = static_cast<int>((bits >> kMantissaBits) & kExponent);
  const auto    Mantissa          = static_cast<double>(bits & kMantissa);
  const double  dValue = Exponent == 0
                           ? dakt::ldexp(Mantissa, kSmallest)
                           : dakt::ldexp(Mantissa + (kMantissa + 1.0), kSmallest - 1 + Exponent);
  return (bits & kSign) != 0U ? -dValue : dValue;
}

auto toMotion(uint32t texel) -> Vector2 {
  constexpr uint32t kHalfBits = 16U;
  constexpr uint32t kHalfMask = 0xFFFFU;
  return {fromHalf(texel & kHalfMask), fromHalf(texel >> kHalfBits)};
}

/// @returns How many pixels two vectors are apart
auto distance(const Vector2& first, const Vector2& second) -> double {
  return dakt::hypot(first[0U] - second[0U], first[1U] - second[1U]);
}

/// @brief Calculates the motion of a pixel that shows a flat object, step by step
/// @param now From the object to clip space
/// @param before The same in the frame before
/// @param plane The z coordinate of all points of the object
/// @param x Column of the pixel without jitter
/// @param y Row of the pixel without jitter
auto referenceObjectMotion(
  const DlaaMatrix& now, const DlaaMatrix& before, double plane, double x, double y) -> Vector2 {
  constexpr double kExtent                      = kSize;

  const double     dClipX                       = (2.0 * x / kExtent) - 1.0;
  const double     dClipY                       = 1.0 - (2.0 * y / kExtent);

  // clip.x = dClipX * clip.w and clip.y = dClipY * clip.w are two equations for the two unknown
  // coordinates of the point
  dakt::array<dakt::array<double, 3U>, 2U> rows = {};

  for (usize i = 0U; i < rows.size(); i++) {
    const double dClip = i == 0U ? dClipX : dClipY;
    rows[i]            = {now[i][0U] - (dClip * now[3U][0U]),
                          now[i][1U] - (dClip * now[3U][1U]),
                          (dClip * ((now[3U][2U] * plane) + now[3U][3U]))
                            - ((now[i][2U] * plane) + now[i][3U])};
  }

  const double dScale  = (rows[0U][0U] * rows[1U][1U]) - (rows[0U][1U] * rows[1U][0U]);
  const double dPointX = ((rows[0U][2U] * rows[1U][1U]) - (rows[0U][1U] * rows[1U][2U])) / dScale;
  const double dPointY = ((rows[0U][0U] * rows[1U][2U]) - (rows[0U][2U] * rows[1U][0U])) / dScale;

  const auto   Project = [&](usize row) -> double {
    return (before[row][0U] * dPointX)
           + (before[row][1U] * dPointY)
           + (before[row][2U] * plane)
           + before[row][3U];
  };

  const double dDistance = Project(3U);
  return {(((Project(0U) / dDistance) + 1.0) * kExtent * kHalf) - x,
          ((1.0 - (Project(1U) / dDistance)) * kExtent * kHalf) - y};
}

/// @brief A game that writes the images of each frame to files
class Game {

  public:
    Game(const DeviceSetup& setup, const Com<IDirect3DVertexShader9>& skinnedShader)
        : m_canvas(setup)
        , m_scene(m_canvas, skinnedShader) {
      auto parameters             = D3DPRESENT_PARAMETERS();
      parameters.BackBufferWidth  = UINT{kSize};
      parameters.BackBufferHeight = UINT{kSize};
      parameters.Windowed         = TRUE;
      parameters.MultiSampleType  = D3DMULTISAMPLE_4_SAMPLES;
      (m_canvas.device()->*memberOf(test::d3d9::Decide{}))(parameters);

      dlaa().tracker.setBackBuffer({
       .id     = getSurface(m_scene.target())->getCommonTexture(),
       .width  = static_cast<uint32t>(kSize),
       .height = static_cast<uint32t>(kSize),
      });
    }

    [[nodiscard]] auto dlaa() const noexcept -> D3D9Dlaa& {
      return *(m_canvas.device()->*memberOf(test::d3d9::Dlaa{}));
    }

    /// @returns The cameras of the frame, and its offset
    [[nodiscard]] auto play(const Moment& moment, const SceneOptions& options) const
      -> SwvkMotionCameras {
      m_scene.drawScene(moment, options);
      m_scene.drawPoint();
      const auto Result = makeMotionCameras(dlaa().tracker.current(), dlaa().tracker.previous());
      (m_canvas.device()->*memberOf(test::d3d9::EndFrame{}))();
      m_canvas.device()->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
      return Result;
    }

  private:
    Canvas      m_canvas;
    MovingScene m_scene;
};

/// @brief What is different from one frame to the next, apart from the jitter
enum class Movement : uint8t {
  kEverything, ///< The camera and both objects
  kCamera,     ///< Only the camera
  kNothing,
};

/// @returns Where everything is in a frame
auto momentOf(Movement movement, uint32t frame) -> Moment {
  if (movement == Movement::kEverything) {
    return makeMoment(frame, true);
  }

  // The objects have been moved and turned, but stay there
  Moment result = makeMoment(1U, true);

  if (movement == Movement::kCamera) {
    result.camera = makeMoment(frame, true).camera;
  }

  return result;
}

/// @brief How many pixels were compared, and how far the worst is off
struct Tally {
    uint32t wall                  = 0U;
    uint32t rigid                 = 0U;
    uint32t skinned               = 0U;
    uint32t occluder              = 0U;
    uint32t wrong                 = 0U;
    double  worst                 = 0.0;
    /// Pixels of both objects whose vector is not the one that the camera alone would give them
    uint32t ownMotion             = 0U;
    /// Pixels whose vector is not exactly 0
    uint32t            withMotion = 0U;

    [[nodiscard]] auto objects() const noexcept -> uint32t { return rigid + skinned; }
};

/// @brief Compares each pixel of a frame with what the thing that it shows has done
/// @param frame Not the first one, which has none before it
void compareFrame(Tally&                   tally,
                  const fs::path&          folder,
                  uint32t                  frame,
                  const SwvkMotionCameras& cameras,
                  Movement                 movement) {
  /// Rounding to 16 bits and the matrices, which are floats
  constexpr double kTolerance = 0.02;
  constexpr double kPlane     = -MovingScene::kObjectDistance;

  const auto       Colors     = readTexels(folder / dakt::format("f{:06}_color.img", frame));
  const auto       Motions    = readTexels(folder / dakt::format("f{:06}_motion.img", frame));
  const auto       Depths     = readTexels(folder / dakt::format("f{:06}_depth.img", frame));

  if (Colors.empty() || Motions.empty() || Depths.empty()) {
    tally.wrong += 1U;
    return;
  }

  const Moment Now    = momentOf(movement, frame);
  const Moment Before = momentOf(movement, frame - 1U);

  for (LONG y = 0; y < kSize; y++) {
    for (LONG x = 0; x < kSize; x++) {
      constexpr double kDepthMax = 16'777'215.0;

      const auto       Index     = (static_cast<usize>(y) * usize{kSize}) + static_cast<usize>(x);
      const Vector2    Found     = toMotion(Motions[Index]);
      const double     dColumn   = x - cameras.jitter[0U];
      const double     dRow      = y - cameras.jitter[1U];

      const Vector2    ByCamera  = referenceMotion(cameras, x, y, Depths[Index] / kDepthMax);
      Vector2          expected  = ByCamera;

      if (Colors[Index] == MovingScene::kRigidColor) {
        tally.rigid += 1U;
        expected     = referenceObjectMotion(
          MovingScene::rigidClip(Now), MovingScene::rigidClip(Before), kPlane, dColumn, dRow);
      } else if (Colors[Index] == MovingScene::kSkinnedColor) {
        tally.skinned += 1U;
        expected       = referenceObjectMotion(
          MovingScene::skinnedClip(Now), MovingScene::skinnedClip(Before), kPlane, dColumn, dRow);
      } else if (Colors[Index] == MovingScene::kOccluderColor) {
        tally.occluder += 1U;
      } else {
        tally.wall += 1U;
      }

      const double dError = distance(Found, expected);
      const bool   bObject =
        Colors[Index] == MovingScene::kRigidColor || Colors[Index] == MovingScene::kSkinnedColor;
      tally.worst       = dakt::max(tally.worst, dError);
      tally.wrong      += dError <= kTolerance ? 0U : 1U;
      tally.ownMotion  += bObject && distance(Found, ByCamera) > kTolerance ? 1U : 0U;
      tally.withMotion += Found == Vector2{} ? 0U : 1U;
    }
  }
}

/// @brief Plays some frames, and compares all but the first, which has no motion
auto compareFrames(RealDevice&         real,
                   const fs::path&     folder,
                   const SceneOptions& options,
                   Movement            movement = Movement::kEverything,
                   const fs::path&     shader   = {}) -> Tally {
  Tally            tally;
  dakt::error_code error;
  fs::remove_all(folder, error);
  ::SetEnvironmentVariableA("SWVK_DLAA_DUMP", folder.string().c_str());
  ::SetEnvironmentVariableA("SWVK_DLAA_DUMP_FRAMES", "0-4");

  {
    const DeviceSetup           Setup(real.device());
    Com<IDirect3DVertexShader9> skinned;

    if (!shader.empty()) {
      dakt::ifstream           file(shader, dakt::ios::binary);
      const dakt::vector<char> Code{dakt::istreambuf_iterator<char>(file), {}};
      Setup->CreateVertexShader(static_cast<const DWORD*>(static_cast<const void*>(Code.data())),
                                &skinned);
    }

    const Game                                  Playing(Setup, skinned);
    dakt::array<SwvkMotionCameras, kFrameCount> cameras;

    for (uint32t i = 0U; i < kFrameCount; i++) {
      cameras[i] = Playing.play(momentOf(movement, i), options);
    }

    for (uint32t i = 1U; i < kFrameCount; i++) {
      compareFrame(tally, folder, i, cameras[i], movement);
    }
  }

  ::SetEnvironmentVariableA("SWVK_DLAA_DUMP", nullptr);
  ::SetEnvironmentVariableA("SWVK_DLAA_DUMP_FRAMES", nullptr);
  return tally;
}

void report(const char* name, const Tally& tally) {
  dakt::cout
    << "  "
    << name
    << ": pixels of the wall "
    << tally.wall
    << ", rigid "
    << tally.rigid
    << ", skinned "
    << tally.skinned
    << ", in front "
    << tally.occluder
    << "; wrong "
    << tally.wrong
    << ", worst "
    << tally.worst
    << " pixels; not the motion of the camera "
    << tally.ownMotion
    << ", not 0 "
    << tally.withMotion
    << '\n';
}

void checkScenes(test::Checker& checker, RealDevice& real, const fs::path& folder) {
  constexpr uint32t kMany = 1'000U;

  const Tally       Plain = compareFrames(real, folder, {});
  report("two objects", Plain);
  checker.check(Plain.wrong == 0U && Plain.rigid > kMany && Plain.skinned > kMany, "two objects");
  checker.check(Plain.ownMotion == Plain.objects(), "the camera alone would be wrong for both");

  // Bones are drawn once more in any case, and that must not change anything
  const Tally Camera = compareFrames(real, folder, {}, Movement::kCamera);
  report("only the camera moves", Camera);
  checker.check(Camera.wrong
                  == 0U
                  && Camera.ownMotion
                  == 0U
                  && Camera.rigid
                  > kMany
                  && Camera.skinned
                  > kMany
                  && Camera.withMotion
                  != 0U,
                "objects that stand still have the motion of the camera");

  const Tally Still = compareFrames(real, folder, {}, Movement::kNothing);
  report("nothing moves", Still);
  checker.check(
    Still.wrong == 0U && Still.withMotion == 0U && Still.rigid > kMany && Still.skinned > kMany,
    "a still picture has no motion at all");

  const Tally Covered = compareFrames(real, folder, {.hasOccluder = true, .hasTwin = true});
  report("covered", Covered);
  checker.check(Covered.wrong == 0U && Covered.occluder > kMany, "something in front, and a twin");

  const Tally Cut = compareFrames(real, folder, {.hasHole = true});
  report("cut out", Cut);
  checker.check(Cut.wrong == 0U && Cut.rigid > 0U && Cut.rigid < Plain.rigid,
                "what the game leaves out");

  real.checkMessages("objects");
}

/// @brief A shader of the game does the skinning, if there is one
void checkGameShader(test::Checker& checker, RealDevice& real, const fs::path& folder) {
  // The one for the depth prepass: position only, with the matrix at c200
  const fs::path Shader = fs::path(SWVK_SHADER_CORPUS_DIR) / "shaders" / "vs_927bf800078cce07.vso";

  if (!fs::exists(Shader)) {
    dakt::cout << "  no shaders of the game: this part is left out\n";
    return;
  }

  const Tally Result =
    compareFrames(real, folder, {.hasRigid = false}, Movement::kEverything, Shader);
  report("shader of the game", Result);
  checker.check(Result.wrong == 0U && Result.skinned != 0U, "bones like the game");
  real.checkMessages("shader of the game");
}

void run(test::Checker& checker) {
  // Checks every access that the layer knows of against the barriers
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  const TemporaryFolder Folder;

  test::Checker::phase("objects");
  test::real::forEachModel(checker,
                           [&](RealDevice& real) -> void {
                             checkScenes(checker, real, Folder.path());
                             checkGameShader(checker, real, Folder.path());
                           },
                           {.config = "d3d9.dlaa = True; d3d9.dlaaEvaluate = False"});
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
