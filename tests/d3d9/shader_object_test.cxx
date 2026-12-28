/// @file shader_object_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the shader objects that the application gets, on a fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <span>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <d3d9/object_lookup.hxx>
#include <d3d9/shader.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;

using test::DeviceSetup;
using test::draw::Canvas;

using Bytes = dakt::vector<uint8t>;

/// @param setup The device
/// @param shader A new shader with one reference
/// @param code Its bytecode
template <typename Object, typename Interface>
void checkObject(test::Checker&           checker,
                 const DeviceSetup&       setup,
                 Com<Interface>           shader,
                 dakt::span<const uint8t> code) {
  checker.check(setup.countReferences() == 2U, "the shader keeps the device");

  const auto* pObject = findObject<Object>(shader.ptr());
  checker.check(pObject
                  == shader.ptr()
                  && getCommonShader(pObject)->getShader()
                  != nullptr
                  && getCommonShader(Com<Object>())
                  == nullptr,
                "common shader");

  void* pUnknown = nullptr;
  checker.check(shader->QueryInterface(__uuidof(Interface), &pUnknown)
                  == S_OK
                  && pUnknown
                  == shader.ptr()
                  && shader->Release()
                  == 1U,
                "interface, and the look-up took no reference");
  checker.check(shader->QueryInterface(__uuidof(IDirect3DDevice9), &pUnknown)
                  == E_NOINTERFACE
                  && pUnknown
                  == nullptr
                  && shader->QueryInterface(__uuidof(IUnknown), nullptr)
                  == E_POINTER,
                "no other interface");

  UINT uiSize = 0U;
  checker.check(shader->GetFunction(nullptr, nullptr) == D3DERR_INVALIDCALL, "size is required");
  checker.check(shader->GetFunction(nullptr, &uiSize) == D3D_OK && uiSize == code.size(),
                "size of the bytecode");

  Bytes bytes(uiSize);
  checker.check(shader->GetFunction(bytes.data(), &uiSize)
                  == D3D_OK
                  && dakt::ranges::equal(bytes, code),
                "bytecode");

  dakt::ranges::fill(bytes, uint8t{0U});
  uiSize = 4U;
  checker.check(shader->GetFunction(bytes.data(), &uiSize)
                  == D3D_OK
                  && bytes[3U]
                  == code[3U]
                  && dakt::ranges::all_of(dakt::span(bytes).subspan(uiSize),
                                          [](uint8t value) -> bool { return value == 0U; }),
                "part of the bytecode");

  shader = nullptr;
  checker.check(setup.countReferences() == 1U, "the shader releases the device");
}

auto run() -> int {
  test::Checker checker;

  // Keeps devices away from the shader cache of the user
  ::SetEnvironmentVariableA("SWVK_SHADER_CACHE", "0");
  fake::install();
  fake::reset();

  const DeviceSetup Setup(fake::createDevice({}));
  const Canvas      Target(Setup);
  const auto        Vertex = test::draw::makeVertexShader();
  const auto        Pixel  = test::draw::makeConstantShader();

  checkObject<D3D9VertexShader>(
    checker, Setup, Target.createVertexShader(Vertex), Vertex.reader().getData());
  checkObject<D3D9PixelShader>(
    checker, Setup, Target.createPixelShader(Pixel), Pixel.reader().getData());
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
