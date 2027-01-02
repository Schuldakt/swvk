/// @file dlaa_active_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks when there is DLAA, what happens if not, and how long its feature lives, on the
///        fake driver and with a stand-in for NVIDIA's runtime
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <array>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_scene.hxx>
#include <d3d9/include.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/swapchain_setup.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_ngx.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_presenter.hxx>
#include <swtor-vk/ngx.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <swtor-vk/ngx_library.hxx>
#include <swtor-vk/options.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace test::d3d9 {

struct Dlaa {
    using Type = dakt::unique_ptr<D3D9Dlaa> D3D9DeviceEx::*;
    friend auto                             memberOf(Dlaa tag) noexcept -> Type;
};

struct DlaaLodBias {
    using Type = float D3D9DeviceEx::*;
    friend auto        memberOf(DlaaLodBias tag) noexcept -> Type;
};

template struct Expose<Dlaa, &D3D9DeviceEx::m_dlaa>;
template struct Expose<DlaaLodBias, &D3D9DeviceEx::m_dlaa_lod_bias>;

} // namespace test::d3d9

namespace {

using test::fake::ngx::FakeApi;
using test::fake::ngx::LibraryFolder;
using test::fake::ngx::Names;
using test::fake::ngx::Script;
using test::present9::World;

constexpr const char* kFirstFeature = "create 640x480";
constexpr VkExtent2D  kFirstSize    = {.width = 640U, .height = 480U};
constexpr VkExtent2D  kOtherSize    = {.width = 320U, .height = 200U};
constexpr VkExtent2D  kTooSmall     = {.width  = kOtherSize.width,
                                       .height = SwvkNgx::kMinExtent.height - 1U};
/// Of a render target
constexpr UINT kTargetSize          = 64U;

/// @brief Gives the fake driver what the runtime needs
void makeNvidia(test::fake::Driver& driver) {
  test::fake::Device& device = driver.devices.front();
  device.driverId            = VK_DRIVER_ID_NVIDIA_PROPRIETARY;
  device.extensions.append_range(test::fake::ngx::kExtensions);
  driver.instanceExtensions.emplace_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
}

/// @brief A device with the stand-in, and what the test wants to know about it
class Session {

  public:
    Session(test::Checker& checker, const char* config, Script& script, bool isNvidia = true)
        : m_checker(&checker)
        , m_script(&script)
        , m_world(config,
                  false,
                  &test::fake::presenter::getInstanceProcAddr,
                  isNvidia ? &makeNvidia : nullptr) {
      D3DPRESENT_PARAMETERS parameters = m_world.parameters();
      checker.check(m_world.create(&parameters,
                                   D3DCREATE_HARDWARE_VERTEXPROCESSING,
                                   dakt::make_unique<FakeApi>(script))
                      == D3D_OK,
                    "a device");
    }

    [[nodiscard]] auto dlaa() const -> D3D9Dlaa* {
      return (m_world.device()->*memberOf(test::d3d9::Dlaa{})).get();
    }

    /// @brief Checks the calls to the runtime since the last time
    void expectCalls(const Names& calls, dakt::string_view what) const {
      m_checker->check(m_script->calls == calls, what);

      if (m_script->calls != calls) {
        for (const dakt::string& call : m_script->calls) {
          dakt::cout << "    " << call << '\n';
        }
      }

      m_script->calls.clear();
    }

    /// @brief Checks everything that depends on the decision
    void expectActive(bool isActive, dakt::string_view what) const {
      const D3D9Dlaa*              pDlaa = dlaa();
      const Com<IDirect3DSurface9> Back  = m_world.backBuffer();
      Com<IDirect3DSurface9>       depth;
      Com<IDirect3DSurface9>       target;
      m_world->GetDepthStencilSurface(&depth);
      m_world->CreateRenderTarget(kTargetSize,
                                  kTargetSize,
                                  D3DFMT_A8R8G8B8,
                                  D3DMULTISAMPLE_4_SAMPLES,
                                  0U,
                                  FALSE,
                                  &target,
                                  nullptr);

      m_checker->check((pDlaa != nullptr && pDlaa->isActive()) == isActive, what);
      m_checker->check(m_world->hasSingleSamples() == isActive, what);

      for (const Com<IDirect3DSurface9>& surface : {Back, Com(depth), Com(target)}) {
        m_checker->check(getSurface(surface.ptr())->getCommonTexture()->getSampleCount()
                           == (isActive ? VK_SAMPLE_COUNT_1_BIT : VK_SAMPLE_COUNT_4_BIT),
                         what);
      }
    }

    void reset(const VkExtent2D&   size,
               D3DMULTISAMPLE_TYPE samples = D3DMULTISAMPLE_4_SAMPLES) const {
      D3DPRESENT_PARAMETERS parameters = m_world.parameters();
      parameters.BackBufferWidth       = size.width;
      parameters.BackBufferHeight      = size.height;
      parameters.MultiSampleType       = samples;
      m_checker->check(m_world->Reset(&parameters) == D3D_OK, "a reset");
      m_checker->check(m_world.present() == D3D_OK, "a frame");
    }

    /// @brief Shows a frame whose last pass has FXAA or not
    void play(bool hasFxaa) const {
      dlaa()->game.addPass(hasFxaa);
      m_checker->check(m_world.present() == D3D_OK, "a frame");
    }

    /// @brief Shows a frame with a scene that the next one can use as its history
    void playScene(bool hasFxaa) const {
      constexpr uint32t kObjects  = 20U;

      DlaaFrameTracker& tracker   = dlaa()->tracker;
      const DlaaSurface Back      = tracker.backBuffer();
      const auto        MakeOther = [&Back](const auto& object) -> DlaaSurface {
        return {.id = &object, .width = Back.width, .height = Back.height};
      };

      // Any addresses will do
      const dakt::array<char, 3U> Ids       = {};
      const DlaaSurface           Depth     = MakeOther(Ids[0U]);
      const DlaaSurface           DepthCopy = MakeOther(Ids[1U]);
      const DlaaSurface           ColorCopy = MakeOther(Ids[2U]);

      const test::dlaa::View      Camera;
      test::dlaa::Registers       registers;
      tracker.clear(Back, true);

      for (uint32t i = 0U; i < kObjects; i++) {
        const DlaaMatrix World = test::dlaa::makeWorld(i);
        registers.set(test::dlaa::kClipRegister, multiply(test::dlaa::makeViewProj(Camera), World));
        registers.set(test::dlaa::kWorldRegister, World, 3U);
        dakt::ignore = tracker.draw({.shader      = &test::dlaa::kObjectShader,
                                     .constants   = registers.values,
                                     .target      = Back,
                                     .depth       = Depth,
                                     .writesDepth = true,
                                     .writesColor = true});
      }

      tracker.copy(Depth, DepthCopy, true);
      tracker.copy(Back, ColorCopy, false);
      dakt::ignore = tracker.draw(
        {.target = Back, .depth = DepthCopy, .isTransformed = true, .writesColor = true});
      m_checker->check(tracker.current().state == DlaaFrameState::kReady, "a scene");
      play(hasFxaa);
    }

    /// @returns Whether the next frame goes on from the one before
    [[nodiscard]] auto hasHistory() const -> bool { return dlaa()->tracker.previous().has_value(); }

    /// @brief Checks the model in use, and what depends on it
    void expectPreset(dakt::optional<SwvkNgxPreset> preset, dakt::string_view what) const {
      const D3D9Dlaa& dlaa = *this->dlaa();
      m_checker->check(dlaa.preset == preset, what);
      m_checker->check(dlaa.isActive()
                         == preset.has_value()
                         && m_world->hasSingleSamples()
                         == preset.has_value()
                         && (m_world.device()->*memberOf(test::d3d9::DlaaLodBias{}) != 0.0F)
                         == preset.has_value(),
                       what);
    }

    void end() { m_world.destroy(); }

  private:
    test::Checker* m_checker;
    Script*        m_script;
    World          m_world;
};

/// @brief The runtime must not even be started, because that starts NVIDIA's updater
void checkOff(test::Checker& checker, const LibraryFolder& folder) {
  const dakt::string Path = ";" + folder.pathConfig();

  for (const dakt::string& config : {dakt::string(),
                                     "d3d9.dlaa = False" + Path,
                                     dakt::string("d3d9.dlaaDebug = state"),
                                     "d3d9.dlaa = False;d3d9.dlaaDebug = state" + Path,
                                     folder.config() + ";d3d9.dlaaEvaluate = False"}) {
    const bool bRaw = config.contains("dlaaEvaluate");
    Script     script;
    Session    session(checker, config.c_str(), script);

    checker.check((session.dlaa() != nullptr) == (bRaw || config.contains("state")), "analysis");
    session.expectActive(bRaw, config);
    session.reset(kOtherSize);
    session.expectActive(bRaw, config);
    session.end();
    session.expectCalls({}, "the runtime is never called");
  }
}

/// @brief Without an entry in the configuration, the DLL decides
void checkAutomatic(test::Checker& checker, const LibraryFolder& folder) {
  checker.check(!findNgxLibrary(getNgxDirectories("")), "no DLL next to this test");

  {
    // That there is no DLL is the usual case
    Script  script;
    Session session(checker, "", script);
    checker.check(session.dlaa() == nullptr, "without the DLL, there is nothing of DLAA");
    session.expectActive(false, "no DLL, no option");
    session.end();
    session.expectCalls({}, "the runtime is never called");
  }

  if (!hasNgxApi()) {
    return;
  }

  {
    Script  script;
    Session session(checker, folder.pathConfig().c_str(), script);
    session.expectCalls({"init", "query", kFirstFeature}, "the DLL alone turns DLAA on");
    session.expectPreset(SwvkNgxPreset::kM, "with the model of the game's setting");
    session.expectActive(true, "the DLL, no option");
    session.reset(kFirstSize, D3DMULTISAMPLE_NONE);
    session.play(false);
    session.expectPreset(dakt::nullopt, "and the game can turn it off");
    session.end();
  }

  {
    Script script;
    script.initError = SwvkNgxError::kDriverTooOld;
    Session session(checker, folder.pathConfig().c_str(), script);
    session.expectActive(false, "the DLL, but the runtime refuses");
    session.end();
    session.expectCalls({"init"}, "one attempt");
  }

  Script  script;
  Session session(checker, folder.pathConfig().c_str(), script, false);
  session.expectActive(false, "the DLL, but another GPU");
  session.end();
  session.expectCalls({}, "the runtime is not even called");
}

void checkUnavailable(test::Checker& checker, const LibraryFolder& folder) {
  {
    Script  script;
    Session session(checker, "d3d9.dlaa = True", script);
    checker.check(session.dlaa() == nullptr, "without a DLL, nothing is left of DLAA");
    session.expectActive(false, "no DLL");
    session.end();
    session.expectCalls({}, "the runtime is never called");
  }

  if (!hasNgxApi()) {
    Script  script;
    Session session(checker, folder.config().c_str(), script);
    checker.check(session.dlaa() == nullptr, "nor in a build without the SDK");
    session.expectActive(false, "no SDK");
    session.end();
    session.expectCalls({}, "the runtime is never called");
    return;
  }

  Script script;
  script.initError = SwvkNgxError::kNotSupported;
  Session session(checker, folder.config().c_str(), script);
  checker.check(session.dlaa() == nullptr, "nor if the runtime does not start");
  session.expectActive(false, "not started");
  session.reset(kOtherSize);
  session.expectActive(false, "still not");
  session.end();
  session.expectCalls({"init"}, "it is only tried once");
}

void checkLifetime(test::Checker& checker, const LibraryFolder& folder) {
  Script  script;
  Session session(checker, folder.config().c_str(), script);
  session.expectCalls({"init", "query", kFirstFeature}, "a feature before the first image");
  session.expectActive(true, "it works");

  session.reset(kFirstSize);
  session.expectCalls({}, "the same size keeps the feature");
  session.expectActive(true, "after a reset");

  session.reset(kOtherSize);
  session.expectCalls({"release", "create 320x200"}, "another size, another feature");
  session.expectActive(true, "at another size");

  session.reset(kTooSmall);
  session.expectCalls({"release"}, "a picture that is too small");
  session.expectActive(false, "the game's own anti-aliasing");

  session.reset(kFirstSize);
  session.expectCalls({kFirstFeature}, "large enough again");
  session.expectActive(true, "back");

  session.end();
  session.expectCalls({"release", "shutdown"}, "everything ends, in this order");
}

void checkFeatureFailure(test::Checker& checker, const LibraryFolder& folder) {
  Script script;
  script.createError = SwvkNgxError::kOutOfMemory;
  Session session(checker, folder.config().c_str(), script);
  // The second one is K, in the place of the model that fails
  session.expectCalls({"init", "query", kFirstFeature, "release", kFirstFeature, "release"},
                      "a feature that fails");
  session.expectActive(false, "there is multisampling instead");

  script.createError.reset();
  session.reset(kFirstSize);
  session.expectCalls({kFirstFeature}, "a reset tries again, without another start");
  session.expectActive(true, "it works now");

  session.end();
  session.expectCalls({"release", "shutdown"}, "the end");
}

/// @brief All levels of the menu, one after the other, as the game changes them
void checkMenu(test::Checker& checker, const LibraryFolder& folder) {
  using enum SwvkNgxPreset;

  Script  script;
  Session session(checker, folder.config().c_str(), script);
  session.expectPreset(kM, "4x");
  session.play(false);
  session.expectPreset(kM, "High");
  session.expectCalls({"init", "query", kFirstFeature}, "one feature");

  // The first frame after a reset shows FXAA
  session.reset(kFirstSize);
  session.playScene(true);
  session.expectPreset(kM, "Very High");
  session.expectCalls({}, "High to Very High: the same feature");
  checker.check(session.hasHistory(), "and the same history");
  checker.check(session.dlaa()->description.contains("4x + FXAA"), "but the log tells");
  session.play(true);
  session.play(false);
  session.play(true);
  session.expectCalls({}, "nor later on");

  session.reset(kFirstSize);
  session.play(true);
  session.expectCalls({}, "another option of the game changes nothing");

  session.reset(kFirstSize, D3DMULTISAMPLE_NONE);
  session.expectPreset(kK, "Very High to Off: FXAA is still expected");
  session.play(false);
  session.expectPreset(dakt::nullopt, "Off");
  session.expectCalls({"release", kFirstFeature, "release"}, "K for a frame, then nothing");
  session.play(false);
  session.reset(kFirstSize, D3DMULTISAMPLE_NONE);
  session.play(false);
  session.expectCalls({}, "Off stays off");

  session.reset(kFirstSize, D3DMULTISAMPLE_NONE);
  session.playScene(true);
  session.expectPreset(kK, "Medium, by its FXAA");
  checker.check(!session.hasHistory(), "a new model has no history");
  session.expectCalls({kFirstFeature}, "without another start of the runtime");

  session.reset(kFirstSize);
  session.expectPreset(kM, "Medium to High: FXAA is still expected");
  session.expectCalls({"release", kFirstFeature}, "one change");
  session.playScene(false);
  session.expectPreset(kM, "High again");
  checker.check(session.hasHistory(), "with its history");
  checker.check(script.presets == dakt::vector{kM, kK, kK, kM}, "the models");

  session.end();
  session.expectCalls({"release", "shutdown"}, "the end");
}

/// @brief A model from the options, and one that does not work
void checkOtherPresets(test::Checker& checker, const LibraryFolder& folder) {
  using enum SwvkNgxPreset;

  {
    Script  script;
    Session session(checker, (folder.config() + ";swvk.dlaaPreset = J").c_str(), script);
    session.play(true);
    session.expectPreset(kJ, "a model from the options");
    session.reset(kFirstSize, D3DMULTISAMPLE_NONE);
    session.play(false);
    session.expectPreset(dakt::nullopt, "but Off is off");
    session.end();
    checker.check(script.presets == dakt::vector{kJ}, "one model");
  }

  Script script;
  script.brokenPreset = kM;
  Session session(checker, folder.config().c_str(), script);
  session.expectPreset(kK, "K in the place of M");
  session.playScene(true);
  session.expectPreset(kK, "FXAA is no reason to try M again");
  checker.check(session.hasHistory(), "nor to forget the frames before");
  checker.check(script.presets == dakt::vector{kM, kK}, "in this order");

  // Nothing works in the middle of a session
  script.brokenPreset.reset();
  session.reset(kFirstSize, D3DMULTISAMPLE_NONE);
  session.play(false);
  session.expectPreset(dakt::nullopt, "Off");
  script.createError = SwvkNgxError::kOutOfMemory;
  session.play(true);
  checker.check(session.dlaa()->state == D3D9DlaaState::kStopped && !session.dlaa()->preset,
                "stopped until the next reset");
  script.createError.reset();
  session.play(true);
  checker.check(session.dlaa()->state == D3D9DlaaState::kStopped, "whatever the game shows");
  session.reset(kFirstSize);
  session.expectPreset(kM, "it works again");
  session.end();
}

auto run() -> int {
  test::Checker checker;
  test::present9::install();

  const LibraryFolder Folder;

  test::Checker::phase("off");
  checkOff(checker, Folder);
  test::Checker::phase("automatic");
  checkAutomatic(checker, Folder);
  test::Checker::phase("not available");
  checkUnavailable(checker, Folder);

  if (hasNgxApi()) {
    test::Checker::phase("lifetime");
    checkLifetime(checker, Folder);
    test::Checker::phase("a feature that fails");
    checkFeatureFailure(checker, Folder);
    test::Checker::phase("the menu of the game");
    checkMenu(checker, Folder);
    test::Checker::phase("other models");
    checkOtherPresets(checker, Folder);
  } else {
    dakt::cout << "Built without NVIDIA's SDK\n";
  }

  checker.check(test::present9::isClean(), "nothing is left behind");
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
