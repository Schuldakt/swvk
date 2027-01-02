/// @file dlaa_activity_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks when the device takes note that DLAA works or no longer does, for the bias of its
///        samplers, on the fake driver and with a stand-in for NVIDIA's runtime
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

#include <com/include.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/include.hxx>
#include <d3d9/swapchain_setup.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_ngx.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_presenter.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace test::d3d9 {

struct Dlaa {
    using Type = dakt::unique_ptr<D3D9Dlaa> D3D9DeviceEx::*;
    friend auto                             memberOf(Dlaa tag) noexcept -> Type;
};

template struct Expose<Dlaa, &D3D9DeviceEx::m_dlaa>;

struct DlaaLodBias {
    using Type = float D3D9DeviceEx::*;
    friend auto        memberOf(DlaaLodBias tag) noexcept -> Type;
};

template struct Expose<DlaaLodBias, &D3D9DeviceEx::m_dlaa_lod_bias>;

} // namespace test::d3d9

namespace {

using test::fake::ngx::FakeApi;
using test::fake::ngx::LibraryFolder;
using test::fake::ngx::Script;
using test::present9::World;

constexpr float kBias       = -0.5F;

constexpr UINT  kFirstWidth = 640U;
constexpr UINT  kOtherWidth = 320U;

/// @brief Gives the fake driver what the runtime needs
void makeNvidia(test::fake::Driver& driver) {
  test::fake::Device& device = driver.devices.front();
  device.driverId            = VK_DRIVER_ID_NVIDIA_PROPRIETARY;
  device.extensions.append_range(test::fake::ngx::kExtensions);
  driver.instanceExtensions.emplace_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
}

/// @brief A device that has just been created
class Session {

  public:
    Session(test::Checker& checker, const dakt::string& config, Script& script)
        : m_checker(&checker)
        , m_world(config.c_str(), false, &test::fake::presenter::getInstanceProcAddr, &makeNvidia) {
      D3DPRESENT_PARAMETERS parameters = m_world.parameters();
      checker.check(m_world.create(&parameters,
                                   D3DCREATE_HARDWARE_VERTEXPROCESSING,
                                   dakt::make_unique<FakeApi>(script))
                      == D3D_OK,
                    "a device");
    }

    [[nodiscard]] auto bias() const -> float {
      return m_world.device()->*memberOf(test::d3d9::DlaaLodBias{});
    }

    /// @brief Acts as if the runtime had failed in a frame
    void stop() const {
      (m_world.device()->*memberOf(test::d3d9::Dlaa{}))->setState(D3D9DlaaState::kStopped);
    }

    void present() const { m_checker->check(m_world.present() == D3D_OK, "a frame"); }

    /// @param width Another one needs another feature
    void reset(UINT width = kFirstWidth) const {
      D3DPRESENT_PARAMETERS parameters = m_world.parameters();
      parameters.BackBufferWidth       = width;
      m_checker->check(m_world->Reset(&parameters) == D3D_OK, "a reset");
    }

  private:
    test::Checker* m_checker;
    World          m_world;
};

void checkOff(test::Checker& checker) {
  for (const char* szConfig : {"", "d3d9.dlaa = True", "d3d9.dlaaDebug = state"}) {
    Script        script;
    const Session Off(checker, szConfig, script);
    checker.check(Off.bias() == 0.0F, "no bias without the runtime");
    Off.reset();
    checker.check(Off.bias() == 0.0F, "nor after a reset");
  }
}

void checkFailure(test::Checker& checker, const LibraryFolder& folder) {
  Script        script;
  const Session Playing(checker, folder.config(), script);
  checker.check(Playing.bias() == kBias, "a bias from the start");

  Playing.stop();
  Playing.present();
  checker.check(Playing.bias() == kBias, "it stays until the next reset");

  script.createError = SwvkNgxError::kOutOfMemory;
  Playing.reset(kOtherWidth);
  checker.check(Playing.bias() == 0.0F, "a reset decides again");

  script.createError.reset();
  Playing.reset();
  checker.check(Playing.bias() == kBias, "and it can come back");
}

void checkFirstFailure(test::Checker& checker, const LibraryFolder& folder) {
  Script script;
  script.createError = SwvkNgxError::kOutOfMemory;
  const Session Playing(checker, folder.config(), script);
  checker.check(Playing.bias() == 0.0F, "no bias if the first feature fails");

  script.createError.reset();
  Playing.reset();
  checker.check(Playing.bias() == kBias, "it comes with a reset");
}

auto run() -> int {
  test::Checker checker;
  test::present9::install();

  const LibraryFolder Folder;

  checkOff(checker);

  if (hasNgxApi()) {
    checkFailure(checker, Folder);
    checkFirstFailure(checker, Folder);
  }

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
