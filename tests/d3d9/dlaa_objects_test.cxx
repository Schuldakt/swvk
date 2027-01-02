/// @file dlaa_objects_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks how objects are found again in the next frame, and which are drawn once more
/// @version 0.1
/// @date 2026-12-29

#include <core/config>

#include <array>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>

#include <com/include.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_moving.hxx>
#include <d3d9/dlaa_object.hxx>
#include <d3d9/dlaa_objects.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_renderpass.hxx>
#include <swtor-vk/object_motion.hxx>
#include <util/library.hxx>
#include <util/thread.hxx>
#include <util/vector.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace test::d3d9 {

struct Dlaa {
    using Type = dakt::unique_ptr<D3D9Dlaa> D3D9DeviceEx::*;
    friend auto                             memberOf(Dlaa tag) noexcept -> Type;
};

struct TakeObjects {
    using Type = dakt::vector<SwvkObjectMotionDraw> (D3D9DeviceEx::*)();
    friend auto                                     memberOf(TakeObjects tag) noexcept -> Type;
};

template struct Expose<Dlaa, &D3D9DeviceEx::m_dlaa>;
template struct Expose<TakeObjects, &D3D9DeviceEx::takeDlaaMovingObjects>;

} // namespace test::d3d9

namespace {

using test::DeviceSetup;
using test::dlaa::makeMoment;
using test::dlaa::Moment;
using test::dlaa::MovingScene;
using test::dlaa::SceneOptions;
using test::draw::Canvas;
using test::draw::kSize;

// The driver

/// @brief The pipelines that were created. They are never looked at.
struct Pipelines {
    Mutex                                   mutex;
    dakt::vector<dakt::unique_ptr<uint32t>> objects;
};

auto pipelines() -> Pipelines& {
  static Pipelines instance;
  return instance;
}

VKAPI_ATTR auto VKAPI_CALL createGraphicsPipelines(VkDevice /*device*/,
                                                   VkPipelineCache /*cache*/,
                                                   uint32t /*count*/,
                                                   const VkGraphicsPipelineCreateInfo* /*info*/,
                                                   const VkAllocationCallbacks* /*allocator*/,
                                                   VkPipeline* pipeline) -> VkResult {
  const dakt::scoped_lock Lock(pipelines().mutex);
  pipelines().objects.push_back(dakt::make_unique<uint32t>(0U));
  void* pHandle = pipelines().objects.back().get();
  *pipeline     = static_cast<VkPipeline>(pHandle);
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroyPipeline(VkDevice /*device*/,
                                           VkPipeline /*pipeline*/,
                                           const VkAllocationCallbacks* /*allocator*/) {
}

VKAPI_ATTR void VKAPI_CALL updateDescriptorSets(VkDevice /*device*/,
                                                uint32t /*writeCount*/,
                                                const VkWriteDescriptorSet* /*writes*/,
                                                uint32t /*copyCount*/,
                                                const VkCopyDescriptorSet* /*copies*/) {
}

// Without a device

/// @returns An object with a name, at a place in the world
auto makeObject(uint32t name, float place, dakt::optional<uint32t> bones = {}) -> DlaaObject {
  DlaaObject result;
  result.key.shader            = 1U;
  result.key.firstIndex        = name;
  result.world                 = {Vector4(1.0F, 0.0F, 0.0F, place),
                                  Vector4(0.0F, 1.0F, 0.0F, 0.0F),
                                  Vector4(0.0F, 0.0F, 1.0F, 0.0F),
                                  Vector4()};
  // So that a test can tell which one was found
  result.worldViewProj.front() = Vector4(place);
  result.bones                 = bones;
  return result;
}

/// @brief Adds objects, and looks for all of them when all are there
/// @returns For each where it was in the frame before, or nothing if it is new or stands still
auto playFrame(DlaaObjectTracker& tracker, dakt::span<const DlaaObject> objects)
  -> dakt::vector<dakt::optional<float>> {
  dakt::vector<dakt::optional<uint32t>> indices;
  dakt::vector<dakt::optional<float>>   result;

  for (const DlaaObject& object : objects) {
    indices.push_back(tracker.add(object));
  }

  for (const auto& Index : indices) {
    const DlaaObject* pBefore = Index ? tracker.resolve(*Index) : nullptr;
    result.push_back(pBefore != nullptr ? dakt::optional(pBefore->worldViewProj.front().x())
                                        : dakt::nullopt);
  }

  return result;
}

void checkMatching(test::Checker& checker) {
  using Result             = dakt::vector<dakt::optional<float>>;

  constexpr float   kStep  = 0.25F;
  constexpr float   kFar   = 50.0F;
  constexpr float   kPlace = 7.0F;
  constexpr auto    kNew   = dakt::optional<float>();
  constexpr auto    kStill = dakt::optional<float>();

  DlaaObjectTracker tracker;

  const auto        Play = [&](dakt::initializer_list<DlaaObject> objects) -> Result {
    return playFrame(tracker, dakt::span(objects.begin(), objects.size()));
  };

  checker.check(Play({makeObject(0U, kPlace),
                      makeObject(1U, kPlace),
                      makeObject(2U, kPlace),
                      makeObject(3U, kPlace)})
                  == Result{kNew, kNew, kNew, kNew},
                "nothing in the first frame");
  tracker.endFrame(true);
  checker.check(tracker.size() == 0U, "an empty frame");

  // In another order, one is missing, one is new, one has moved
  checker.check(Play({makeObject(3U, kPlace),
                      makeObject(1U, kPlace + kStep),
                      makeObject(0U, kPlace),
                      makeObject(4U, kPlace)})
                  == Result{kStill, kPlace, kStill, kNew},
                "still, moved, still, new");
  tracker.endFrame(true);

  checker.check(Play({makeObject(1U, kPlace), makeObject(2U, kPlace)})
                  == Result{kPlace + kStep, kNew},
                "it moves back, and one was gone for a frame");
  tracker.endFrame(false);

  checker.check(Play({makeObject(1U, kPlace + kStep)}) == Result{kNew},
                "after a frame that is of no use");
  tracker.endFrame(true);

  // The same geometry three times. The closest one wins, whatever the order.
  dakt::ignore = Play({makeObject(0U, 0.0F), makeObject(0U, kFar), makeObject(0U, -kFar)});
  tracker.endFrame(true);
  checker.check(
    Play({makeObject(0U, kStep - kFar), makeObject(0U, 0.0F), makeObject(0U, kFar + kStep)})
      == Result{-kFar, kStill, kFar},
    "each its own");
  tracker.endFrame(true);

  // A copy comes into view, next to one that stands still and is drawn later
  checker.check(Play({makeObject(0U, kStep), makeObject(0U, 0.0F)}) == Result{kNew, kStill},
                "a new copy does not take the place of another");
  tracker.endFrame(true);

  // One goes out of view while another one comes into it
  checker.check(Play({makeObject(0U, kFar)}) == Result{kNew}, "nothing moves that far");
}

void checkSkinned(test::Checker& checker) {
  DlaaObjectTracker tracker;

  // Without a place in the world, the order decides
  for (uint32t i = 0U; i < 3U; i++) {
    checker.check(!tracker.add(makeObject(0U, 0.0F, i)), "nothing in the first frame");
  }

  tracker.endFrame(true);

  for (uint32t i = 0U; i < 3U; i++) {
    const auto Index = tracker.add(makeObject(0U, 0.0F, i));
    checker.check(Index.has_value(), "bones may have moved, though the place has not");
    const DlaaObject* pBefore = Index ? tracker.resolve(*Index) : nullptr;
    checker.check(pBefore != nullptr && pBefore->bones == i, "the bones of the same one");
  }

  const auto More = tracker.add(makeObject(0U, 0.0F, 4U));
  checker.check(More && tracker.resolve(*More) == nullptr, "one more than before");
}

/// Many objects, so that places in the table are shared
void checkMany(test::Checker& checker) {
  constexpr uint32t        kCount = 10'000U;
  constexpr uint32t        kStep  = 7U;
  constexpr float          kWay   = 0.25F;

  DlaaObjectTracker        tracker;
  dakt::vector<DlaaObject> objects;
  objects.reserve(kCount);

  for (uint32t i = 0U; i < kCount; i++) {
    objects.push_back(makeObject(i, static_cast<float>(i)));
  }

  dakt::ignore = playFrame(tracker, objects);
  tracker.endFrame(true);
  objects.clear();

  dakt::vector<dakt::optional<float>> expected;

  for (uint32t i = 0U; i < kCount; i++) {
    const uint32t Name   = (i * kStep) % kCount;
    const auto    Place  = static_cast<float>(Name);
    const bool    bMoves = Name % 3U == 0U;
    objects.push_back(makeObject(Name, bMoves ? Place + kWay : Place));
    expected.push_back(bMoves ? dakt::optional(Place) : dakt::nullopt);
  }

  checker.check(playFrame(tracker, objects) == expected && tracker.size() == kCount,
                "all of many objects");
}

// With a device

/// @brief A device that never evaluates anything
class Game {

  public:
    explicit Game(const char* config, DWORD usage = D3DUSAGE_WRITEONLY)
        : m_setup(test::fake::renderpass::createDevice({.config = config}))
        , m_canvas(m_setup)
        , m_scene(m_canvas, nullptr, usage)
        , m_dlaa((m_setup.device()->*memberOf(test::d3d9::Dlaa{})).get()) {
      m_dlaa->tracker.setBackBuffer({
       .id     = getSurface(m_scene.target())->getCommonTexture(),
       .width  = static_cast<uint32t>(kSize),
       .height = static_cast<uint32t>(kSize),
      });
    }

    [[nodiscard]] auto dlaa() const noexcept -> D3D9Dlaa& { return *m_dlaa; }

    /// @brief Draws a frame
    /// @returns What is drawn once more
    [[nodiscard]] auto play(const Moment& moment, const SceneOptions& options = {}) const
      -> dakt::vector<SwvkObjectMotionDraw> {
      m_scene.drawScene(moment, options);
      auto result = (m_setup.device()->*memberOf(test::d3d9::TakeObjects{}))();
      m_scene.drawPoint();
      m_dlaa->endObjects(m_dlaa->tracker.endFrame().state == DlaaFrameState::kReady);
      return result;
    }

  private:
    DeviceSetup m_setup;
    Canvas      m_canvas;
    MovingScene m_scene;
    D3D9Dlaa*   m_dlaa;
};

constexpr const char* kActive = "d3d9.dlaa = True; d3d9.dlaaEvaluate = False";

void                  checkDraws(test::Checker& checker) {
  constexpr uint32t kIndexCount   = 6U;
  constexpr uint32t kWeightOffset = 12U;
  constexpr uint32t kBoneOffset   = 16U;
  constexpr double  kTurn         = 0.1;

  const Game        Playing(kActive);

  checker.check(Playing.play(makeMoment(0U, false)).empty(), "nothing in the first frame");

  const auto Moving = Playing.play(makeMoment(1U, false));
  checker.check(Moving.size() == 2U, "the two that move, and not the wall");

  if (Moving.size() == 2U) {
    const SwvkObjectMotionDraw& rigid   = Moving.front();
    const SwvkObjectMotionDraw& skinned = Moving.back();
    checker.check(!rigid.isSkinned && skinned.isSkinned, "in their order");
    checker.check(rigid.indexCount
                    == kIndexCount
                    && rigid.vertexStride
                    == sizeof(test::dlaa::Position)
                    && rigid.cullMode
                    == VK_CULL_MODE_NONE,
                  "the draw");
    checker.check(skinned.vertexStride
                    == sizeof(test::dlaa::SkinnedVertex)
                    && skinned.weightOffset
                    == kWeightOffset
                    && skinned.boneOffset
                    == kBoneOffset,
                  "the vertices");
    checker.check(rigid.rows.currentMatrix
                    != rigid.rows.previousMatrix
                    && skinned.rows.currentMatrix
                    >= skinned.rows.currentBones
                    + kMotionBoneRows
                    && skinned.rows.previousBones
                    == 0U,
                  "the rows");
  }

  // Only the camera moves. Nobody knows that of bones.
  Moment turned     = makeMoment(1U, false);
  turned.camera.yaw = kTurn;
  const auto Still  = Playing.play(turned);
  checker.check(Still.size() == 1U && Still.front().isSkinned, "what stands still");

  checker.check(Playing.play(makeMoment(2U, true), {.hasSkinned = false, .hasTwin = true}).size()
                  == 1U,
                "the same geometry at another place is another object");

  // A loading screen
  Playing.dlaa().endObjects(Playing.dlaa().tracker.endFrame().state == DlaaFrameState::kReady);
  checker.check(Playing.play(makeMoment(3U, true)).empty(), "nothing after a loading screen");
  checker.check(Playing.play(makeMoment(4U, true)).size() == 2U, "and again after that");

  const Moment Same = makeMoment(4U, true);
  checker.check(Playing.play(Same, {.hasSkinned = false}).empty(), "nothing moves");
}

void checkExceptions(test::Checker& checker) {
  {
    const Game Observed("d3d9.dlaaDebug = state");
    dakt::ignore = Observed.play(makeMoment(0U, false));
    checker.check(Observed.play(makeMoment(1U, false)).empty(), "without DLAA");
    checker.check(Observed.dlaa().objectRows.current() == nullptr, "and without memory");
  }

  {
    const Game Dynamic(kActive, D3DUSAGE_WRITEONLY | D3DUSAGE_DYNAMIC);
    dakt::ignore = Dynamic.play(makeMoment(0U, false));
    checker.check(Dynamic.play(makeMoment(1U, false)).empty(), "vertices of the processor");
  }
}

auto run() -> int {
  using util::functionCast;

  test::Checker checker;

  checkMatching(checker);
  checkSkinned(checker);
  checkMany(checker);

  // The first of two functions with the same name is used
  test::fake::addDeviceFunctions(dakt::to_array<test::fake::FunctionEntry>({
   {"vkCreateGraphicsPipelines", functionCast<PFN_vkVoidFunction>(&createGraphicsPipelines)},
   {        "vkDestroyPipeline",         functionCast<PFN_vkVoidFunction>(&destroyPipeline)},
   {   "vkUpdateDescriptorSets",    functionCast<PFN_vkVoidFunction>(&updateDescriptorSets)},
  }));
  test::fake::renderpass::install();

  checkDraws(checker);
  checkExceptions(checker);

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
