/// @file dlaa_frame_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Plays the calls of frames to the DLAA analysis: the point, the cameras and the resets
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <array>
#include <cstdlib>
#include <span>
#include <string_view>
#include <tuple>

#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_jitter.hxx>
#include <d3d9/dlaa_scene.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::dlaa::kClipRegister;
using test::dlaa::kObjectShader;
using test::dlaa::kWorldRegister;
using test::dlaa::makeSky;
using test::dlaa::makeViewProj;
using test::dlaa::makeWorld;
using test::dlaa::Registers;
using test::dlaa::View;

constexpr uint32t kWidth  = 3'440U;
constexpr uint32t kHeight = 1'440U;

/// @brief The surfaces of the game
struct Surfaces {
    static constexpr usize    kCount    = 10U;

    dakt::array<char, kCount> ids       = {};

    DlaaSurface               back      = make(0U, kWidth, kHeight); ///< Back buffer, multisampled
    DlaaSurface               depth     = make(1U, kWidth, kHeight); ///< Its depth buffer
    DlaaSurface               packed    = make(2U, kWidth, kHeight); ///< Copy with the packed depth
    DlaaSurface               color     = make(3U, kWidth, kHeight); ///< Copy of the scene
    DlaaSurface               depthCopy = make(4U, kWidth, kHeight);
    DlaaSurface               bloom     = make(5U, kWidth, kHeight);
    DlaaSurface               occlusion = make(6U, 1'340U, 630U);
    DlaaSurface               blur      = make(7U, 720U, 360U);
    DlaaSurface               shadow    = make(8U, 8'192U, 4'096U);
    DlaaSurface               portrait  = make(9U, 256U, 256U);

    [[nodiscard]] auto make(usize index, uint32t width, uint32t height) const -> DlaaSurface {
      return {.id = &ids[index], .width = width, .height = height};
    }
};

/// @brief What the frames of the game differ in
struct Options {
    View view           = {};
    bool hasSky         = true;
    bool isMultisampled = true;
    bool hasBloom       = false;
    bool hasBlur        = false; ///< Depth of field, with particles after it
    bool hasLateObjects = true;  ///< Transparent objects that are drawn to the copy
};

/// @brief The game: makes calls to a tracker
class Game {

  public:
    Game() { m_tracker.setBackBuffer(m_surfaces.back); }

    [[nodiscard]] auto tracker() noexcept -> DlaaFrameTracker& { return m_tracker; }

    [[nodiscard]] auto surfaces() const noexcept -> const Surfaces& { return m_surfaces; }

    void               resize(uint32t width, uint32t height) {
      for (DlaaSurface* pSurface : {&m_surfaces.back,
                                    &m_surfaces.depth,
                                    &m_surfaces.packed,
                                    &m_surfaces.color,
                                    &m_surfaces.depthCopy,
                                    &m_surfaces.bloom}) {
        pSurface->width  = width;
        pSurface->height = height;
      }

      m_tracker.setBackBuffer(m_surfaces.back);
    }

    /// @brief Draws an object of a camera
    auto drawObject(const View& view, const DlaaSurface& target, DlaaDraw draw = {})
      -> DlaaDrawInfo {
      const DlaaMatrix World = makeWorld(m_object % kObjects);
      m_object++;

      m_registers.set(kClipRegister, multiply(makeViewProj(view), World));
      m_registers.set(kWorldRegister, World, 3U);

      draw.shader    = draw.shader != nullptr ? draw.shader : &kObjectShader;
      draw.constants = m_registers.values;
      draw.target    = target;
      draw.depth     = target.id == m_surfaces.back.id ? m_surfaces.depth : m_surfaces.depthCopy;
      return m_tracker.draw(draw);
    }

    auto drawOpaque(const View& view, const DlaaSurface& target) -> DlaaDrawInfo {
      return drawObject(view, target, {.writesDepth = true, .writesColor = true});
    }

    /// @brief Draws a quad with transformed vertices
    auto drawQuad(const DlaaSurface& target) -> DlaaDrawInfo {
      // The game leaves a vertex shader bound, but nobody uses it
      return m_tracker.draw({.target        = target,
                             .depth         = m_surfaces.depthCopy,
                             .isTransformed = true,
                             .writesColor   = true});
    }

    auto drawInterface() -> DlaaDrawInfo { return drawInterface(m_surfaces.back); }

    auto drawInterface(const DlaaSurface& target) -> DlaaDrawInfo {
      static constexpr DlaaShaderInfo kShader = {.isInterface = true};
      return m_tracker.draw({.shader      = &kShader,
                             .constants   = m_registers.values,
                             .target      = target,
                             .depth       = m_surfaces.depth,
                             .isBlended   = true,
                             .writesColor = true});
    }

    /// @brief Draws everything up to the point, which is the first draw after it
    void drawScene(const Options& options);

    /// @returns What the draw at the point got
    auto drawPoint(const Options& options) -> DlaaDrawInfo;

    /// @brief Draws a whole frame
    auto play(const Options& options) -> const DlaaFrame& {
      drawScene(options);
      dakt::ignore = drawPoint(options);
      drawRest(options);
      return m_tracker.endFrame();
    }

    void drawRest(const Options& options);

  private:
    static constexpr uint32t kObjects = 20U;

    Surfaces                 m_surfaces;
    DlaaFrameTracker         m_tracker;
    Registers                m_registers;
    uint32t                  m_object = 0U;
};

void Game::drawScene(const Options& options) {
  // Without multisampling, the scene goes to textures right away
  const DlaaSurface& prepass = options.isMultisampled ? m_surfaces.back : m_surfaces.packed;
  const DlaaSurface& scene   = options.isMultisampled ? m_surfaces.back : m_surfaces.color;

  m_tracker.clear(prepass, false);

  for (uint32t i = 0U; i < kObjects; i++) {
    dakt::ignore = drawOpaque(options.view, prepass);
  }

  if (options.isMultisampled) {
    m_tracker.copy(m_surfaces.back, m_surfaces.packed, false);
  }

  dakt::ignore = drawQuad(m_surfaces.occlusion);
  m_tracker.clear(scene, true);

  for (uint32t i = 0U; i < kObjects; i++) {
    dakt::ignore = drawOpaque(options.view, scene);
    // A shadow map between them, from somewhere else
    dakt::ignore = drawObject({.yaw = 0.0}, m_surfaces.shadow, {.writesDepth = true});
    dakt::ignore =
      drawObject(options.view, scene, {.isBlended = true, .hasScissor = true, .writesColor = true});
  }

  if (options.hasSky) {
    for (uint32t i = 0U; i < kObjects; i++) {
      dakt::ignore = drawOpaque(makeSky(options.view), scene);
    }
  }

  if (options.isMultisampled) {
    m_tracker.copy(m_surfaces.depth, m_surfaces.depthCopy, true);
    m_tracker.copy(m_surfaces.back, m_surfaces.color, false);
  }

  if (options.hasBloom) {
    dakt::ignore = drawQuad(m_surfaces.bloom);
  }

  if (options.hasLateObjects) {
    dakt::ignore =
      drawObject(options.view, m_surfaces.color, {.isBlended = true, .writesColor = true});
  }
}

auto Game::drawPoint(const Options& options) -> DlaaDrawInfo {
  return drawQuad(options.hasBloom || options.hasBlur ? m_surfaces.blur : m_surfaces.back);
}

void Game::drawRest(const Options& options) {
  if (options.hasBlur) {
    dakt::ignore =
      drawObject(options.view, m_surfaces.color, {.isBlended = true, .writesColor = true});
  }

  if (options.hasBloom || options.hasBlur) {
    dakt::ignore = drawQuad(m_surfaces.back);
  }

  m_tracker.copy(m_surfaces.back, m_surfaces.color, false);
  dakt::ignore = drawInterface();
}

// Checks

void checkShaders(test::Checker& checker) {
  using dxbc_spv::sm3::OpCode;
  using dxbc_spv::sm3::ShaderType;
  using dxbc_spv::sm3::test::Bytecode;
  using dxbc_spv::sm3::test::makeConstantTable;

  constexpr uint32t kFloats      = 2U;
  constexpr uint32t kWorldIndex  = 8U;
  constexpr uint32t kBones       = 100U;
  constexpr uint32t kSkinnedClip = 200U;
  constexpr uint32t kUniforms    = 24U;

  const auto        Read         = [](Bytecode& code) -> DlaaShaderInfo {
    return readDlaaShaderInfo(code.end().reader().getData());
  };

  Bytecode object(ShaderType::kVertex, 3U, 0U);
  object.addComment("PRES something else")
    .addComment(makeConstantTable({
     {.name = "cameraPos", .registerSet = kFloats,          .index = 0U, .count = 1U},
     {      .name = "wvp", .registerSet = kFloats,          .index = 4U, .count = 4U},
     {    .name = "world", .registerSet = kFloats, .index = kWorldIndex, .count = 3U},
  }));
  const DlaaShaderInfo Object = Read(object);
  checker.check(Object.worldViewProj.first == 4U && Object.worldViewProj.count == 4U, "wvp");
  checker.check(Object.world.first == kWorldIndex && Object.world.count == 3U, "world");
  checker.check(!Object.viewProj.exists() && !Object.isSkinned && !Object.isInterface,
                "nothing else");

  Bytecode skinned(ShaderType::kVertex, 3U, 0U);
  skinned.addComment(makeConstantTable({
   {   .name = "BoneMatrixRotations", .registerSet = kFloats,           .index = 0U, .count = kBones},
   {.name = "BoneMatrixTranslations", .registerSet = kFloats,       .index = kBones, .count = kBones},
   {                   .name = "wvp", .registerSet = kFloats, .index = kSkinnedClip,     .count = 4U},
  }));
  const DlaaShaderInfo Skinned = Read(skinned);
  checker.check(Skinned.isSkinned && Skinned.worldViewProj.first == kSkinnedClip, "bones");
  checker.check(Skinned.boneRotations.first
                  == 0U
                  && Skinned.boneRotations.count
                  == kBones
                  && Skinned.boneTranslations.first
                  == kBones
                  && Skinned.boneTranslations.count
                  == kBones,
                "where they are");

  Bytecode other(ShaderType::kVertex, 3U, 0U);
  other.addComment(makeConstantTable({
   {.name = "vfuniforms", .registerSet = kFloats, .index = 0U, .count = kUniforms},
   {       .name = "wvp",      .registerSet = 0U, .index = 1U,        .count = 4U},
  }));
  const DlaaShaderInfo Other = Read(other);
  checker.check(Other.isInterface && !Other.worldViewProj.exists(), "interface, and a boolean wvp");

  Bytecode empty(ShaderType::kVertex, 3U, 0U);
  checker.check(!Read(empty).worldViewProj.exists(), "no table");
  checker.check(!readDlaaShaderInfo({}).worldViewProj.exists(), "no shader");

  // The length of the comment is beyond the end
  const auto Cut = object.reader().getData().first(object.size() / 2U);
  checker.check(!readDlaaShaderInfo(Cut).worldViewProj.exists(), "half of a shader");
}

/// @brief The point has to be found in every kind of frame, with the right surfaces
void checkPoint(test::Checker& checker) {
  struct Case {
      dakt::string_view name;
      Options           options;
  };

  for (const Case& entry : {
        Case{                     .name = "4x",                                          .options = {}},
        Case{.name = "4x without late objects",                   .options = {.hasLateObjects = false}},
        Case{              .name = "4x, bloom",                          .options = {.hasBloom = true}},
        Case{     .name = "4x, depth of field",                           .options = {.hasBlur = true}},
        Case{               .name = "4x, both",         .options = {.hasBloom = true, .hasBlur = true}},
        Case{                     .name = "1x",                   .options = {.isMultisampled = false}},
        Case{              .name = "1x, bloom", .options = {.isMultisampled = false, .hasBloom = true}},
  }) {
    Game game;
    game.drawScene(entry.options);
    checker.check(game.tracker().current().state == DlaaFrameState::kNoScene, "not too early");

    const DlaaDrawInfo Point = game.drawPoint(entry.options);
    checker.check(Point.isPoint && !Point.isJittered, entry.name);

    const DlaaFrame Frame = game.tracker().current();
    checker.check(Frame.state == DlaaFrameState::kReady, entry.name);
    checker.check(Frame.color == game.surfaces().color, "color");
    checker.check(Frame.depth
                    == (entry.options.isMultisampled || entry.options.hasLateObjects
                          ? game.surfaces().depthCopy
                          : game.surfaces().depth),
                  "depth");
    checker.check(Frame.isCopied == entry.options.isMultisampled, "copies");

    game.drawRest(entry.options);
    const DlaaFrame& whole = game.tracker().endFrame();
    checker.check(whole.state == DlaaFrameState::kReady && whole.color == Frame.color, "the end");
    checker.check(whole.lateDraws == (entry.options.hasBlur ? 1U : 0U), "objects after the point");
    checker.check(whole.earlyInterface == 0U, "no interface before the point");
  }
}

void checkOtherFrames(test::Checker& checker) {
  Game game;
  checker.check(game.tracker().endFrame().state == DlaaFrameState::kNoScene, "an empty frame");

  // A loading screen: the game makes its copies, but there are only pictures
  dakt::ignore = game.drawQuad(game.surfaces().occlusion);
  game.tracker().clear(game.surfaces().back, true);
  game.tracker().copy(game.surfaces().depth, game.surfaces().depthCopy, true);
  game.tracker().copy(game.surfaces().back, game.surfaces().color, false);
  dakt::ignore = game.drawQuad(game.surfaces().back);
  dakt::ignore = game.drawInterface();
  checker.check(game.tracker().endFrame().state == DlaaFrameState::kNoScene, "a loading screen");

  // Only a portrait with a camera of its own
  const DlaaDrawInfo Portrait = game.drawOpaque({}, game.surfaces().portrait);
  checker.check(!Portrait.isJittered && Portrait.drawClass == DlaaDrawClass::kOffScreen,
                "portrait");
  dakt::ignore = game.drawInterface();
  checker.check(game.tracker().endFrame().state == DlaaFrameState::kNoScene, "a portrait");

  game.drawScene({});
  checker.check(game.tracker().endFrame().state == DlaaFrameState::kNoPoint, "a scene without end");

  // Before anything has moved the depth of the world to the front
  View whole;
  whole.depth = 1.0;
  checker.check(game.play({.view = whole, .hasSky = false}).state == DlaaFrameState::kNoCamera,
                "a scene without the world camera");

  // The interface can be the first thing after the scene as well
  game.drawScene({});
  checker.check(!game.drawInterface(game.surfaces().portrait).isPoint, "but not in a texture");
  checker.check(game.drawInterface().isPoint, "the interface ends the scene");
}

void checkClasses(test::Checker& checker) {
  static constexpr DlaaShaderInfo kSkinned = {
   .worldViewProj = kObjectShader.worldViewProj, .world = kObjectShader.world, .isSkinned = true};
  static constexpr DlaaShaderInfo kWind = {
   .worldViewProj = kObjectShader.worldViewProj, .world = kObjectShader.world, .isWind = true};
  static constexpr DlaaShaderInfo kUnknown = {};
  constexpr DlaaDraw              kOpaque  = {.writesDepth = true, .writesColor = true};

  Game                            game;
  const DlaaSurface               Back = game.surfaces().back;
  const View                      World;

  const DlaaDrawInfo              First = game.drawOpaque(World, Back);
  checker.check(First.drawClass == DlaaDrawClass::kPrepass && First.isJittered, "prepass");
  game.tracker().clear(Back, true);

  const auto Check =
    [&](DlaaDraw draw, const View& view, DlaaDrawClass expected, DlaaCameraId camera) -> void {
    const DlaaDrawInfo Info = game.drawObject(view, Back, draw);
    checker.check(Info.drawClass == expected && Info.camera == camera, "class of a draw");
    checker.check(Info.isJittered == (camera != DlaaCameraId::kNone), "jitter of a draw");
  };

  DlaaDraw skinned = kOpaque;
  skinned.shader   = &kSkinned;
  DlaaDraw wind    = kOpaque;
  wind.shader      = &kWind;
  DlaaDraw unknown = kOpaque;
  unknown.shader   = &kUnknown;

  Check(kOpaque, World, DlaaDrawClass::kStatic, DlaaCameraId::kWorld);
  Check(kOpaque, makeSky(World), DlaaDrawClass::kStatic, DlaaCameraId::kSky);
  Check(skinned, World, DlaaDrawClass::kSkinned, DlaaCameraId::kWorld);
  Check(wind, World, DlaaDrawClass::kWind, DlaaCameraId::kWorld);
  Check(unknown, World, DlaaDrawClass::kOther, DlaaCameraId::kNone);
  Check({.isBlended = true, .hasScissor = true, .writesColor = true},
        World,
        DlaaDrawClass::kLight,
        DlaaCameraId::kWorld);
  Check(
    {.isBlended = true, .writesColor = true}, World, DlaaDrawClass::kBlended, DlaaCameraId::kWorld);

  checker.check(game.drawObject(World, game.surfaces().shadow, {.writesDepth = true}).drawClass
                  == DlaaDrawClass::kShadow,
                "shadow map");
  checker.check(game.tracker().draw({.target = Back}).drawClass == DlaaDrawClass::kOther,
                "fixed function");

  // A register range that the device does not have
  static constexpr DlaaShaderInfo kOutside = {
   .worldViewProj = {.first = 254U, .count = 4U}
  };
  DlaaDraw outside = kOpaque;
  outside.shader   = &kOutside;
  Check(outside, World, DlaaDrawClass::kOther, DlaaCameraId::kNone);
}

/// @brief Both cameras have to come back from the draws of one frame
void checkCameras(test::Checker& checker) {
  /// In pixels, for points that are 1 to 100 units away
  constexpr double kTolerance    = 0.05;
  constexpr double kError        = 0.2;
  constexpr double kLowestLimit  = 0.8;
  constexpr double kHighestLimit = 0.801;
  constexpr double kScaleRange   = 1e-4;

  const View       World;
  Game             game;
  const DlaaFrame& frame = game.play({.view = World});

  if (!frame.world || !frame.sky) {
    checker.check(false, "two cameras");
    return;
  }

  const auto Expected = makeDlaaCamera(makeViewProj(World));
  const auto Sky      = makeDlaaCamera(makeViewProj(makeSky(World)));

  checker.check(measureDifference(*Expected, frame.world->camera.viewProj, kWidth, kHeight)
                  < kTolerance,
                "world camera");
  checker.check(measureDifference(*Sky, frame.sky->camera.viewProj, kWidth, kHeight) < kTolerance,
                "sky camera");
  checker.check(frame.world->largestError < kError && frame.sky->largestError < kError, "errors");
  checker.check(frame.getSkyDepth() > kLowestLimit && frame.getSkyDepth() < kHighestLimit,
                "limit of the depth");
  checker.check(frame.sky->highestScale - frame.sky->lowestScale < kScaleRange,
                "one depth mapping");

  checker.check(!game.play({.view = World, .hasSky = false}).sky, "no sky indoors");
}

void checkResets(test::Checker& checker) {
  constexpr double kQuickTurn  = 0.27;
  constexpr double kQuickMove  = 2.0;
  constexpr double kLargeTurn  = 1.5;
  constexpr double kJump       = 83.0;
  constexpr double kZoom       = 2.0;
  constexpr double kOtherDepth = 0.7;

  const View       World;
  Game             game;

  const auto       Reset = [&game](const Options& options) -> DlaaResetFlags {
    return game.play(options).reset;
  };

  checker.check(Reset({}) == DlaaResetFlags(DlaaReset::kNoHistory), "the first frame");
  checker.check(game.tracker().previous().has_value(), "a frame for the next one");
  checker.check(Reset({}).isClear(), "the same again");

  // As fast as the game was seen to turn, and faster than it was seen to move
  View moved          = World;
  moved.yaw          += kQuickTurn;
  moved.position[0U] += kQuickMove;
  checker.check(Reset({.view = moved}).isClear(), "a quick movement");

  View turned  = moved;
  turned.yaw  += kLargeTurn;
  checker.check(Reset({.view = turned}) == DlaaResetFlags(DlaaReset::kTurn), "a turn");

  View jumped          = turned;
  jumped.position[2U] += kJump;
  checker.check(Reset({.view = jumped}) == DlaaResetFlags(DlaaReset::kMove), "a jump");

  View narrow    = jumped;
  narrow.scaleX *= kZoom;
  narrow.scaleY *= kZoom;
  checker.check(Reset({.view = narrow}) == DlaaResetFlags(DlaaReset::kProjection), "another lens");

  View deep  = narrow;
  deep.depth = kOtherDepth;
  checker.check(Reset({.view = deep}) == DlaaResetFlags(DlaaReset::kProjection), "another depth");

  constexpr uint32t kSmallWidth  = 2'560U;
  constexpr uint32t kSmallHeight = 1'080U;
  game.resize(kSmallWidth, kSmallHeight);
  checker.check(Reset({.view = deep}) == DlaaResetFlags(DlaaReset::kSize), "another size");

  // The device was reset in the middle of a frame, and a loading screen follows
  game.drawScene({.view = deep});
  game.tracker().reset();
  checker.check(game.tracker().endFrame().state == DlaaFrameState::kNoScene, "after a reset");
  checker.check(Reset({.view = deep}) == DlaaResetFlags(DlaaReset::kNoHistory, DlaaReset::kDevice),
                "the first scene after a reset");
  checker.check(Reset({.view = deep}).isClear(), "the second one");

  dakt::ignore = game.tracker().endFrame();
  checker.check(!game.tracker().previous(), "nothing is kept over a loading screen");
  checker.check(Reset({.view = deep}) == DlaaResetFlags(DlaaReset::kNoHistory),
                "after a loading screen");

  game.drawScene({.view = deep});
  dakt::ignore = game.tracker().endFrame();
  checker.check(Reset({.view = deep}) == DlaaResetFlags(DlaaReset::kNoHistory), "after a miss");
}

/// @brief The offset is known from the start of a frame, follows the history, and starts again with
/// it
void checkJitter(test::Checker& checker) {
  constexpr uint32t kPhases = 4U;
  constexpr double  kJump   = 83.0;

  View              world;
  Game              game;
  DlaaFrameTracker& tracker = game.tracker();

  dakt::ignore              = game.play({.view = world});
  dakt::ignore              = game.play({.view = world});
  checker.check(tracker.current().jitter == DlaaOffset(), "none unless somebody asks for it");

  tracker.setJitterPhases(kPhases);
  dakt::ignore = tracker.endFrame();
  checker.check(tracker.current().jitter == DlaaOffset(), "none before a history");
  dakt::ignore = game.play({.view = world});

  DlaaOffset before;

  for (uint32t i = 0U; i <= kPhases; i++) {
    const DlaaOffset Offset = getHaltonOffset((i % kPhases) + 1U);
    checker.check(tracker.current().jitter == Offset, "one position for each ready frame");

    game.drawScene({.view = world});
    dakt::ignore = game.drawPoint({.view = world});
    checker.check(tracker.current().jitter == Offset, "the offset at the point");
    checker.check(tracker.previous() && tracker.previous()->jitter == before,
                  "the offset of the frame before");
    before = Offset;
    game.drawRest({.view = world});
    checker.check(tracker.endFrame().jitter == Offset, "the offset at the end");
  }

  // The offset of the frame with the cut was chosen before anybody could know
  world.position[0U] += kJump;
  checker.check(tracker.current().jitter == getHaltonOffset(2U), "before a cut");
  checker.check(game.play({.view = world}).reset == DlaaResetFlags(DlaaReset::kMove), "a cut");
  checker.check(tracker.current().jitter == getHaltonOffset(1U), "the sequence starts again");
  dakt::ignore = game.play({.view = world});

  dakt::ignore = tracker.endFrame();
  checker.check(tracker.current().jitter == DlaaOffset(), "none after a loading screen");
  dakt::ignore = game.play({.view = world});
  checker.check(tracker.current().jitter == getHaltonOffset(1U), "until there is a history");

  tracker.reset();
  checker.check(tracker.current().jitter == DlaaOffset(), "none after a reset");

  dakt::ignore = game.play({.view = world});
  tracker.setJitterPhases(0U);
  checker.check(tracker.current().jitter == getHaltonOffset(1U), "a frame keeps its offset");
  dakt::ignore = game.play({.view = world});
  checker.check(tracker.current().jitter == DlaaOffset(), "turned off");
}

auto run() -> int {
  test::Checker checker;

  checkShaders(checker);
  checkPoint(checker);
  checkOtherFrames(checker);
  checkClasses(checker);
  checkCameras(checker);
  checkResets(checker);
  checkJitter(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
