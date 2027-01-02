/// @file dlaa_preset_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks which model belongs to a setting of the game, and how the setting is found out
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <array>
#include <cstdlib>
#include <optional>
#include <string_view>

#include <d3d9/dlaa_preset.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <swtor-vk/options.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

constexpr uint32t kMany = 8U;

void              checkMapping(test::Checker& checker) {
  struct Case {
      DlaaGameSetting               setting;
      dakt::optional<SwvkNgxPreset> preset;
      dakt::string_view             name;
  };

  // The levels of the menu are the first and those with FXAA alone, 4x, and 4x with FXAA
  static constexpr auto kCases = dakt::to_array<Case>({
   {                                 .setting = {},.preset = dakt::nullopt,.name = "no anti-aliasing"                                                                                },
   {                    .setting = {.samples = 0U},     .preset = dakt::nullopt, .name = "no anti-aliasing"},
   {                  .setting = {.hasFxaa = true}, .preset = SwvkNgxPreset::kK,             .name = "FXAA"},
   {                    .setting = {.samples = 2U}, .preset = SwvkNgxPreset::kK,               .name = "2x"},
   {   .setting = {.samples = 2U, .hasFxaa = true}, .preset = SwvkNgxPreset::kK,        .name = "2x + FXAA"},
   {                    .setting = {.samples = 4U}, .preset = SwvkNgxPreset::kM,               .name = "4x"},
   {   .setting = {.samples = 4U, .hasFxaa = true}, .preset = SwvkNgxPreset::kM,        .name = "4x + FXAA"},
   {                 .setting = {.samples = kMany}, .preset = SwvkNgxPreset::kM,               .name = "8x"},
   {.setting = {.samples = kMany, .hasFxaa = true},
    .preset  = SwvkNgxPreset::kM,
    .name    = "8x + FXAA"                                                                                 },
  });

  for (const Case& entry : kCases) {
    checker.check(selectDlaaPreset(entry.setting, SwvkNgxPreset::kDefault) == entry.preset,
                  entry.name);
    checker.check(describe(entry.setting) == entry.name, "its name");

    // A model from the options is for every setting but "Off"
    checker.check(selectDlaaPreset(entry.setting, SwvkNgxPreset::kJ)
                    == (entry.preset ? dakt::optional(SwvkNgxPreset::kJ) : dakt::nullopt),
                  "a model from the options");
  }
}

void checkTracker(test::Checker& checker) {
  DlaaSettingTracker tracker;
  tracker.reset(4U);
  checker.check(tracker.setting() == DlaaGameSetting{.samples = 4U}, "no FXAA before it shows");
  checker.check(!tracker.endFrame(), "a frame without a pass tells nothing");

  tracker.addPass(false);
  tracker.addPass(true);
  tracker.addPass(false);
  checker.check(tracker.endFrame() && tracker.setting().hasFxaa, "one of the passes has it");

  tracker.addPass(false);
  checker.check(!tracker.endFrame() && tracker.setting().hasFxaa, "it does not go in between");
  tracker.addPass(true);
  checker.check(!tracker.endFrame(), "nor come again");

  tracker.reset(1U);
  checker.check(tracker.setting() == DlaaGameSetting{.samples = 1U, .hasFxaa = true},
                "a reset for something else keeps it");
  checker.check(!tracker.endFrame() && tracker.setting().hasFxaa, "until there is a pass");
  tracker.addPass(false);
  checker.check(tracker.endFrame() && !tracker.setting().hasFxaa, "the first pass tells");
  tracker.addPass(true);
  checker.check(tracker.endFrame() && tracker.setting().hasFxaa, "FXAA can come later");

  // What was begun before a reset does not count
  tracker.addPass(false);
  tracker.reset(1U);
  checker.check(!tracker.endFrame() && tracker.setting().hasFxaa, "a frame that a reset ends");
}

auto run() -> int {
  test::Checker checker;
  checkMapping(checker);
  checkTracker(checker);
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
