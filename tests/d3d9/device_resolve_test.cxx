/// @file device_resolve_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks which commands StretchRect records for multisampled surfaces, on a fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <string>
#include <string_view>

#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_image.hxx>
#include <support/fake_vulkan_renderpass.hxx>
#include <swtor-vk/cs.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::renderpass;
namespace cmd  = test::fake::cmd;

using test::DeviceSetup;
using test::draw::Canvas;

/// @returns The format of a view that was created
auto formatOf(VkImageView view) -> VkFormat {
  VkFormat result = VK_FORMAT_UNDEFINED;

  // The driver uses handles again, and the last view with this one is the right one
  for (const auto& created : test::fake::image::state().views) {
    result = created.handle == view ? created.info.format : result;
  }

  return result;
}

/// @brief A resolve of whole surfaces. Everything else needs a shader, and features of formats that
///        the fake driver does not have. See `resolve_real_test.cxx`.
struct Case {
    dakt::string_view name;
    D3DFORMAT         from = D3DFMT_A8R8G8B8;
    D3DFORMAT         to   = D3DFMT_A8R8G8B8;
    /// The format of the views that are resolved
    VkFormat format        = VK_FORMAT_UNDEFINED;
};

constexpr auto kCases = dakt::to_array<Case>({
 {.name   = "the back buffer to a texture",
  .from   = D3DFMT_A8R8G8B8,
  .to     = D3DFMT_A8R8G8B8,
  .format = VK_FORMAT_B8G8R8A8_SRGB           },
 {   .name   = "to a format without alpha",
  .from   = D3DFMT_A8R8G8B8,
  .to     = D3DFMT_X8R8G8B8,
  .format = VK_FORMAT_B8G8R8A8_SRGB           },
 {                    .name   = "ten bits",
  .from   = D3DFMT_A2R10G10B10,
  .to     = D3DFMT_A2R10G10B10,
  .format = VK_FORMAT_A2R10G10B10_UNORM_PACK32},
 {                      .name   = "floats",
  .from   = D3DFMT_A16B16G16R16F,
  .to     = D3DFMT_A16B16G16R16F,
  .format = VK_FORMAT_R16G16B16A16_SFLOAT     },
});

/// @brief Copies once, and looks at the only render pass
void checkCase(test::Checker&     checker,
               const DeviceSetup& setup,
               const Canvas&      canvas,
               const Case&        expected) {
  const auto Source = canvas.createTarget(D3DMULTISAMPLE_4_SAMPLES, expected.from);
  const auto Target = canvas.createTarget(D3DMULTISAMPLE_NONE, expected.to);

  // The first use of an image
  setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  fake::state().passes.clear();
  const usize Images = test::fake::image::state().images.size();

  checker.check(canvas->StretchRect(Source.ptr(), nullptr, Target.ptr(), nullptr, D3DTEXF_NONE)
                  == D3D_OK,
                expected.name);
  setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);

  checker.check(test::fake::image::state().images.size() == Images, "the images are used directly");

  if (fake::state().passes.size() != 1U || fake::state().passes[0U].colors.size() != 1U) {
    checker.check(false, "one render pass");
    return;
  }

  const fake::Pass&       pass  = fake::state().passes[0U];
  const fake::Attachment& color = pass.colors[0U];
  const auto              Draws =
    dakt::ranges::count_if(cmd::commandsOf(pass.commands), [](const dakt::string& line) -> bool {
      return line.starts_with("Draw(");
    });

  checker.check(formatOf(color.view) == expected.format, expected.name);

  checker.check(color.resolveMode
                  == VK_RESOLVE_MODE_AVERAGE_BIT
                  && formatOf(color.resolveView)
                  == expected.format
                  && Draws
                  == 0,
                "a resolve attachment");
}

/// @brief Copies color and depth that only the application believes to be multisampled
void checkSingleSampled(test::Checker& checker) {
  const DeviceSetup Setup(
    fake::createDevice({.config = "d3d9.reproducibleCommandStream = True; d3d9.dlaa = True; "
                                  "d3d9.dlaaEvaluate = False"}));
  const Canvas Canvas(Setup);

  const auto   CountCopies = []() -> usize {
    usize copies = 0U;

    for (const auto& pool : cmd::state().pools) {
      for (const auto& buffer : pool->buffers) {
        copies += static_cast<usize>(
          dakt::ranges::count_if(buffer->commands, [](const dakt::string& line) -> bool {
            return line.starts_with("CopyImage2");
          }));
      }
    }

    return copies;
  };

  const auto Check = [&](const Com<IDirect3DSurface9>& source,
                         const Com<IDirect3DSurface9>& target,
                         dakt::string_view             name) -> void {
    Setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
    fake::state().passes.clear();
    const usize Before = CountCopies();
    checker.check(Canvas->StretchRect(source.ptr(), nullptr, target.ptr(), nullptr, D3DTEXF_NONE)
                    == D3D_OK,
                  name);
    Setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
    checker.check(CountCopies() == Before + 1U && fake::state().passes.empty(),
                  "a copy without a render pass");
  };

  Check(Canvas.createTarget(D3DMULTISAMPLE_4_SAMPLES), Canvas.createTarget(), "color");
  Check(Canvas.createDepth(test::draw::kSize, D3DMULTISAMPLE_4_SAMPLES),
        Canvas.createDepth(),
        "depth and stencil");
}

auto run() -> int {
  using util::functionCast;

  test::Checker checker;

  // The first of two functions with the same name is used
  test::fake::addDeviceFunctions(dakt::to_array<test::fake::FunctionEntry>({
   {    "vkCreateImage",functionCast<PFN_vkVoidFunction>(&test::fake::image::detail::createImage)       },
   {"vkCreateImageView",
    functionCast<PFN_vkVoidFunction>(&test::fake::image::detail::createImageView)},
  }));
  fake::install();

  // The fake driver has one state for all devices
  {
    const DeviceSetup Setup(
      fake::createDevice({.config = "d3d9.reproducibleCommandStream = True"}));
    const Canvas Target(Setup);

    for (const Case& expected : kCases) {
      checkCase(checker, Setup, Target, expected);
    }
  }

  checkSingleSampled(checker);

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
