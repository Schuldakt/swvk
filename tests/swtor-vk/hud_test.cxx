/// @file hud_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks how the user configures the HUD, on a fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <hud/hud.hxx>
#include <hud/hud_item.hxx>
#include <hud/hud_renderer.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_hud.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake               = test::fake::hud;
namespace pipelines          = test::fake::pipeline;

constexpr VkExtent2D kExtent = {.width = 640U, .height = 360U};

auto                 makeHud(const fake::Stage& stage, const char* config) -> Rc<hud::Hud> {
  ::SetEnvironmentVariableA("SWVK_HUD", config);
  return makeRc<hud::Hud>(stage.device());
}

void checkOptions(test::Checker& checker) {
  const fake::Stage Stage({.config = "swvk.hud = fps,scale=2"});

  const auto        Has = [&](const char* config, float scale, float opacity) -> bool {
    const Rc<hud::Hud> Hud = makeHud(Stage, config);
    return Hud->options().scale == scale && Hud->options().opacity == opacity;
  };

  struct Case {
      const char*       config;
      float             scale;
      float             opacity;
      dakt::string_view what;
  };

  // The option is only used without the environment variable
  constexpr auto kCases = dakt::to_array<Case>({
   {              .config = nullptr,  .scale = 2.0F, .opacity = 1.0F,               .what = "option"},
   {            .config = "version",  .scale = 1.0F, .opacity = 1.0F, .what = "environment variable"},
   {.config = "scale=0.1,opacity=0", .scale = 0.25F, .opacity = 0.1F,         .what = "lower limits"},
   {.config = "scale=100,opacity=2",  .scale = 4.0F, .opacity = 1.0F,         .what = "upper limits"},
   { .config = "scale=,opacity=abc",  .scale = 1.0F, .opacity = 1.0F,           .what = "no numbers"},
  });

  for (const Case& entry : kCases) {
    checker.check(Has(entry.config, entry.scale, entry.opacity), entry.what);
  }

  checker.check(!makeHud(Stage, nullptr)->empty(), "items from the option");
  checker.check(makeHud(Stage, "scale=2,nothing")->empty(), "no items");
}

void checkItems(test::Checker& checker) {
  const fake::Stage   Stage;
  const Rc<SwvkImage> Image = fake::createImage(*Stage.device(), VK_FORMAT_B8G8R8A8_UNORM, kExtent);
  const auto          View  = fake::createView(*Image, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  const auto          Presenter = fake::createPresenter(Stage.device());

  // Nothing is created or recorded without items
  const Rc<hud::Hud> Empty      = makeHud(Stage, nullptr);
  Empty->update(*Presenter);
  Empty->render(Stage.list(), View);
  checker.check(fake::Stage::commands(true).empty() && pipelines::createdCount() == 0U,
                "an empty HUD does nothing");

  checker.check(Empty->addItem<hud::HudClientApiItem>("api", 1, dakt::string("D3D9")) == nullptr,
                "an item of the client API that is not enabled");

  for (const char* szName : {"version",
                             "devinfo",
                             "fps",
                             "frametimes",
                             "submissions",
                             "drawcalls",
                             "pipelines",
                             "descriptors",
                             "memory",
                             "allocations",
                             "cs",
                             "gpuload",
                             "compiler"}) {
    const Rc<hud::Hud> Hud = makeHud(Stage, szName);
    checker.check(!Hud->empty(), szName);
    Hud->update(*Presenter);
    Hud->render(Stage.list(), View);
    Stage.submit();
  }

  const Rc<hud::Hud> Full = makeHud(Stage, "full");
  checker.check(Full->addItem<hud::HudClientApiItem>("api", 1, dakt::string("D3D9")) != nullptr,
                "an item of the client API");

  for (int i = 0; i < 3; i++) {
    Full->update(*Presenter);
    Full->render(Stage.list(), View);
    checker.check(fake::Stage::names(true).contains("DrawIndirect"), "text is drawn");
    Stage.submit();
  }
}

void run(test::Checker& checker) {
  fake::install();
  checkOptions(checker);
  checkItems(checker);
  checker.check(pipelines::liveCount() == 0U && !pipelines::wasDestroyedTwice(),
                "pipelines are destroyed");
  checker.check(test::fake::cmd::isClean(), "Vulkan is used correctly");
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;
    dakt::swvk::run(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
