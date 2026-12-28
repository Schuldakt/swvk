/// @file device_misc_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks scenes, device loss, the cursor, debug markers and the Ex stubs of the device
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cfenv>
#include <cstdlib>
#include <span>
#include <string_view>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/annotation.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/interface.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_access.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake            = test::fake::cmd;

constexpr DWORD kHardware = D3DCREATE_HARDWARE_VERTEXPROCESSING;
constexpr UINT  kSize     = 256U;
constexpr UINT  kStride   = 16U;

/// @brief A device as the interface creates it, without the swap chain
class InterfaceDevice {

  public:
    explicit InterfaceDevice(const char* config   = "",
                             bool        extended = false,
                             DWORD       flags    = kHardware,
                             const char* debug    = "") {
      // Describes the physical device, which the second instance finds as well
      fake::DeviceOptions options;
      options.debug              = debug;
      const Rc<SwvkDevice> First = fake::createDevice(options);
      ::SetEnvironmentVariableA("SWVK_CONFIG", config);

      m_interface = makeCom<D3D9InterfaceEx>(
        extended,
        makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &fake::getInstanceProcAddr));

      D3D9Adapter& adapter = *m_interface->getAdapter(0U);
      m_device             = makeCom<D3D9DeviceEx>(*m_interface.ptr(),
                                                   adapter,
                                                   D3DDEVTYPE_HAL,
                                                   HWND{},
                                                   flags,
                                                   adapter.getSwvkAdapter()->createDevice());
    }

    [[nodiscard]] auto operator->() const noexcept -> D3D9DeviceEx* { return m_device.ptr(); }

    [[nodiscard]] auto device() noexcept -> Com<D3D9DeviceEx>& { return m_device; }

    [[nodiscard]] auto interface9() noexcept -> Com<D3D9InterfaceEx>& { return m_interface; }

  private:
    Com<D3D9InterfaceEx> m_interface;
    Com<D3D9DeviceEx>    m_device;
};

void checkParent(test::Checker& checker) {
  {
    InterfaceDevice device;
    IDirect3D9*     pInterface = nullptr;

    checker.check(device->GetDirect3D(nullptr) == D3DERR_INVALIDCALL, "no output");
    checker.check(device->GetDirect3D(&pInterface)
                    == D3D_OK
                    && pInterface
                    == static_cast<IDirect3D9Ex*>(device.interface9().ptr()),
                  "the interface of the device");
    checker.check(pInterface->Release() == 2U, "references of the test and of the device");

    // The usual order in an application is the interface first
    device.interface9() = nullptr;
    checker.check(device->GetDirect3D(&pInterface) == D3D_OK && pInterface->Release() == 1U,
                  "the device keeps the interface alive");
    checker.check(device->TestCooperativeLevel() == D3D_OK, "and its adapter");
  }

  checker.check(fake::isClean(), "nothing is left");
}

void checkCaps(test::Checker& checker) {
  constexpr DWORD kMaxMatrixIndex = 8U;

  InterfaceDevice device;
  auto            caps      = dakt::bit_cast<D3DCAPS9>(dakt::array<uint8t, sizeof(D3DCAPS9)>{});
  auto            ofAdapter = caps;

  checker.check(device->GetDeviceCaps(nullptr) == D3DERR_INVALIDCALL, "no output");
  checker.check(device->GetDeviceCaps(&caps)
                  == D3D_OK
                  && device.interface9()->GetDeviceCaps(0U, D3DDEVTYPE_HAL, &ofAdapter)
                  == D3D_OK,
                "capabilities");
  checker.check(
    caps.MaxVertexBlendMatrixIndex == kMaxMatrixIndex && ofAdapter.MaxVertexBlendMatrixIndex == 0U,
    "indexed vertex blending");

  ofAdapter.MaxVertexBlendMatrixIndex = kMaxMatrixIndex;
  checker.check(dakt::ranges::equal(dakt::as_bytes(dakt::span(&caps, 1U)),
                                    dakt::as_bytes(dakt::span(&ofAdapter, 1U))),
                "everything else is as for the adapter");
}

void checkFpu(test::Checker& checker) {
  dakt::fesetround(FE_UPWARD);
  const InterfaceDevice Preserving("", false, kHardware | D3DCREATE_FPU_PRESERVE);
  checker.check(dakt::fegetround() == FE_UPWARD, "the floating point unit is preserved");

  const InterfaceDevice Device;
  checker.check(dakt::fegetround() == FE_TONEAREST, "the floating point unit is set up");
}

void checkScene(test::Checker& checker) {
  const test::DeviceSetup  Setup(fake::createDevice({}));
  D3D9DeviceEx&            device = *Setup.device();
  const test::d3d9::Access Access(&device);

  checker.check(device.EndScene() == D3DERR_INVALIDCALL, "no scene to end");
  checker.check(device.BeginScene() == D3D_OK && device.BeginScene() == D3DERR_INVALIDCALL,
                "only one scene at a time");
  checker.check(device.EndScene() == D3D_OK && device.EndScene() == D3DERR_INVALIDCALL,
                "the scene has ended");

  // A buffer that is unbound stays bound in the context until the end of the scene
  const auto Vertices = Setup.createBuffer(kSize, 0U);
  const auto Indices  = Setup.createBuffer<D3D9IndexBuffer>({.type   = D3DRTYPE_INDEXBUFFER,
                                                             .size   = kSize,
                                                             .usage  = 0U,
                                                             .format = D3D9Format::kIndex16,
                                                             .pool   = D3DPOOL_DEFAULT});

  uint32t    streams  = 0U;
  bool       indices  = false;

  const auto Look     = [&]() -> void {
    Access.emit([&](SwvkContext* context) -> void {
      const auto& vi = test::context::Access(*context).state().vi;
      streams        = 0U;
      indices        = vi.indexBuffer.length() != 0U;

      for (uint32t i = 0U; i < caps::kMaxStreams; i++) {
        streams |= vi.vertexBuffers[i].length() != 0U ? 1U << i : 0U;
      }
    });
    device.synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  };

  constexpr uint32t kStreams = 0x8005U;

  for (uint32t i = 0U; i < caps::kMaxStreams; i++) {
    if ((kStreams & (1U << i)) != 0U) {
      device.SetStreamSource(i, Vertices.ptr(), 0U, kStride);
    }
  }

  device.SetIndices(Indices.ptr());
  device.BeginScene();
  Look();
  checker.check(streams == kStreams && indices, "all buffers are bound");

  device.SetStreamSource(2U, nullptr, 0U, 0U);
  device.SetIndices(nullptr);
  Look();
  checker.check(streams == kStreams && indices, "nothing is unbound at once");

  device.EndScene();
  Look();
  checker.check(streams == (kStreams & ~4U) && !indices, "the end of the scene unbinds them");

  device.SetIndices(Indices.ptr());
  device.BeginScene();
  device.EndScene();
  Look();
  checker.check(streams == (kStreams & ~4U) && indices, "buffers that are set stay");
}

void checkDeviceLoss(test::Checker& checker) {
  const HWND      Window = ::GetDesktopWindow();
  InterfaceDevice device("d3d9.deviceLossOnFocusLoss = True");
  DWORD           dwPasses = 0U;

  checker.check(device->ValidateDevice(&dwPasses) == D3D_OK && dwPasses == 1U, "one pass");
  checker.check(device->ValidateDevice(nullptr) == D3D_OK, "no output");

  device->notifyWindowActivated(Window, false);
  checker.check(device->TestCooperativeLevel() == D3D_OK, "a window is not lost");

  device->notifyFullscreen(Window, true);
  device->notifyWindowActivated(HWND{}, false);
  checker.check(device->TestCooperativeLevel() == D3D_OK, "another window");

  device->notifyWindowActivated(Window, false);
  checker.check(device->TestCooperativeLevel()
                  == D3DERR_DEVICELOST
                  && device->ValidateDevice(nullptr)
                  == D3DERR_DEVICELOST,
                "lost with the focus");

  device->notifyWindowActivated(Window, true);
  checker.check(device->TestCooperativeLevel()
                  == D3DERR_DEVICENOTRESET
                  && device->ValidateDevice(nullptr)
                  == D3DERR_DEVICELOST,
                "waits for a reset");

  // Not by default, not for an Ex device, and not after full screen mode was left
  const InterfaceDevice Default;
  const InterfaceDevice Extended("d3d9.deviceLossOnFocusLoss = True", true);
  const InterfaceDevice Left("d3d9.deviceLossOnFocusLoss = True");
  Left->notifyFullscreen(Window, true);
  Left->notifyFullscreen(HWND{}, false);
  Left->notifyFullscreen(Window, false);

  for (const InterfaceDevice* pDevice : {&Default, &Extended}) {
    (*pDevice)->notifyFullscreen(Window, true);
  }

  for (const InterfaceDevice* pDevice : {&Default, &Extended, &Left}) {
    (*pDevice)->notifyWindowActivated(Window, false);
    checker.check((*pDevice)->TestCooperativeLevel() == D3D_OK, "not lost");
  }
}

void checkStubs(test::Checker& checker) {
  constexpr INT         kPriority = 5;

  const InterfaceDevice Device("", true);
  INT                   priority = kPriority;

  checker.check(Device->EvictManagedResources() == D3D_OK, "EvictManagedResources");
  checker.check(Device->SetDialogBoxMode(TRUE) == D3D_OK, "SetDialogBoxMode");
  checker.check(Device->DrawRectPatch(0U, nullptr, nullptr) == D3D_OK, "DrawRectPatch");
  checker.check(Device->DrawTriPatch(0U, nullptr, nullptr) == D3D_OK, "DrawTriPatch");
  checker.check(Device->DeletePatch(0U) == D3DERR_INVALIDCALL, "DeletePatch");
  checker.check(Device->SetConvolutionMonoKernel(0U, 0U, nullptr, nullptr) == D3DERR_INVALIDCALL,
                "SetConvolutionMonoKernel");
  checker.check(
    Device->ComposeRects(nullptr, nullptr, nullptr, 0U, nullptr, D3DCOMPOSERECTS_COPY, 0, 0)
      == D3D_OK,
    "ComposeRects");
  checker.check(Device->GetGPUThreadPriority(nullptr)
                  == D3DERR_INVALIDCALL
                  && Device->GetGPUThreadPriority(&priority)
                  == D3D_OK
                  && priority
                  == 0,
                "GetGPUThreadPriority");
  checker.check(Device->SetGPUThreadPriority(1) == D3D_OK, "SetGPUThreadPriority");
  checker.check(Device->CheckResourceResidency(nullptr, 0U) == D3D_OK, "CheckResourceResidency");
  checker.check(Device->CheckDeviceState(nullptr) == D3D_OK, "CheckDeviceState");
  checker.check(Device->ShowCursor(TRUE) == FALSE && Device->ShowCursor(TRUE) == FALSE,
                "there is no cursor to show");
}

void checkMarkers(test::Checker& checker) {
  D3D9GlobalAnnotationList& list = D3D9GlobalAnnotationList::instance();

  {
    const InterfaceDevice Without;
    checker.check(
      !list.shouldAnnotate() && list.beginEvent(0U, L"unused") == -1 && list.endEvent() == -1,
      "nobody looks at the markers");
  }

  {
    const InterfaceDevice Device("", false, kHardware, "markers");
    checker.check(list.shouldAnnotate(), "the device registers itself");
    checker.check(list.beginEvent(0U, L"first") == 0 && list.beginEvent(0U, nullptr) == 1,
                  "number of open events");
    list.setMarker(~D3DCOLOR{0U}, L"marker");
    checker.check(list.endEvent() == 2 && list.endEvent() == 1, "number of open events");
    Device->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  }

  // Would call the device that is gone if it was still registered
  checker.check(list.beginEvent(0U, L"after") == 0 && list.endEvent() == 1, "no device");
  checker.check(fake::isClean(), "nothing is left");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  checkParent(checker);
  checkCaps(checker);
  checkFpu(checker);
  checkScene(checker);
  checkDeviceLoss(checker);
  checkStubs(checker);
  checkMarkers(checker);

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
