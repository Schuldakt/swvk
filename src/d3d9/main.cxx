/// @file main.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The functions that d3d9.dll exports
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <cassert>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/annotation.hxx>
#include <d3d9/include.hxx>
#include <d3d9/interface.hxx>
#include <d3d9/shader_validator.hxx>
#include <log/log.hxx>
#include <util/dialogs.hxx>
#include <util/env.hxx>
#include <util/error.hxx>

// d3d9.def has the ordinals, and the exported names of functions that no header declares: here they
// are named like all others

class D3DFE_PROCESSVERTICES;
struct _D3D9ON12_ARGS;

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Before everything else in the DLL that could fail
const bool kDialogsSetUp = []() noexcept -> bool {
  util::disableDialogs();
  return true;
}();

} // namespace

Logger Logger::instance(dakt::string_view("d3d9.log"));

namespace {

/// @brief Lets the run-time library of the DLL report an error on purpose
///
/// Only in debug builds, and only if the environment variable @c SWVK_TEST_FAILURE says how:
/// "assert", "vector" or "abort". The test of @ref util::disableDialogs needs it.
void failForTest() {
#ifdef _DEBUG
  const dakt::string Kind = env::getEnvVar("SWVK_TEST_FAILURE");

  assert(Kind != "assert");

  if (Kind == "vector") {
    const dakt::vector<dakt::string> Empty;
    Logger::info(Empty[Kind.size()]);
  }

  if (Kind == "abort") {
    dakt::abort();
  }
#endif
}

/// @returns @c D3DERR_NOTAVAILABLE if there is no Vulkan driver that can be used
auto createInterface(bool isExtended, IDirect3D9Ex** ppInterface) -> HRESULT {
  if (ppInterface == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  *ppInterface = nullptr;

  try {
    *ppInterface = makeCom<D3D9InterfaceEx>(isExtended).ref();
    return D3D_OK;
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
    return D3DERR_NOTAVAILABLE;
  }
}

auto createInterface() -> IDirect3D9* {
  IDirect3D9Ex* pInterface = nullptr;
  return SUCCEEDED(createInterface(false, &pInterface)) ? pInterface : nullptr;
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

extern "C"
{

  auto WINAPI Direct3DCreate9(UINT /*sdkVersion*/) -> IDirect3D9* {
    return dakt::swvk::createInterface();
  }

  auto WINAPI Direct3DCreate9Ex(UINT /*sdkVersion*/, IDirect3D9Ex** ppInterface) -> HRESULT {
    return dakt::swvk::createInterface(true, ppInterface);
  }

  auto WINAPI D3DPERF_BeginEvent(D3DCOLOR color, LPCWSTR name) -> int {
    return dakt::swvk::D3D9GlobalAnnotationList::instance().beginEvent(color, name);
  }

  auto WINAPI D3DPERF_EndEvent() -> int {
    return dakt::swvk::D3D9GlobalAnnotationList::instance().endEvent();
  }

  void WINAPI D3DPERF_SetMarker(D3DCOLOR color, LPCWSTR name) {
    dakt::swvk::D3D9GlobalAnnotationList::instance().setMarker(color, name);
  }

  // By the documentation, this does nothing
  void WINAPI D3DPERF_SetRegion(D3DCOLOR /*color*/, LPCWSTR /*name*/) {
  }

  // A debugger could ask the application to repeat a frame. We never need that.
  auto WINAPI D3DPERF_QueryRepeatFrame() -> BOOL {
    return FALSE;
  }

  // Applications use this to say that they do not want to be debugged
  void WINAPI D3DPERF_SetOptions(DWORD /*options*/) {
  }

  auto WINAPI D3DPERF_GetStatus() -> DWORD {
    return dakt::swvk::D3D9GlobalAnnotationList::instance().shouldAnnotate() ? 1U : 0U;
  }

  // Does nothing, except for a test
  void WINAPI debugSetMute() {
    dakt::swvk::failForTest();
  }

  auto WINAPI debugSetLevel() -> int {
    return 0;
  }

  // Processor Specific Geometry Pipeline, for P3 SIMD/AMD 3DNow

  void WINAPI psgpError(D3DFE_PROCESSVERTICES* /*vertices*/, UINT /*error*/, UINT /*unknown*/) {
  }

  void WINAPI psgpSampleTexture(D3DFE_PROCESSVERTICES* /*vertices*/,
                                UINT /*stage*/,
                                const void* /*coordinates*/,
                                UINT /*count*/,
                                const void* /*colors*/) {
  }

  auto WINAPI direct3DShaderValidatorCreate9() -> dakt::swvk::IDirect3DShaderValidator9* {
    return dakt::swvk::makeCom<dakt::swvk::D3D9ShaderValidator>().ref();
  }

  auto WINAPI direct3D9EnableMaximizedWindowedModeShim(UINT /*enable*/) -> int {
    return 0;
  }

  void WINAPI direct3D9ForceHybridEnumeration(UINT /*hybrid*/) {
  }

  void WINAPI registerAnnotation(dakt::swvk::ID3D9Annotator* annotation) {
    dakt::swvk::D3D9GlobalAnnotationList::instance().registerAnnotator(annotation);
  }

  void WINAPI unregisterAnnotation(dakt::swvk::ID3D9Annotator* annotation) {
    dakt::swvk::D3D9GlobalAnnotationList::instance().unregisterAnnotator(annotation);
  }

  // Direct3D 12 is not supported. As in DXVK, these create an ordinary interface.

  auto WINAPI direct3DCreate9On12(UINT /*sdkVersion*/,
                                  _D3D9ON12_ARGS* /*overrides*/,
                                  UINT /*overrideCount*/) -> IDirect3D9* {
    dakt::swvk::Logger::warn("Direct3DCreate9On12: 9On12 functionality is unimplemented.");
    return dakt::swvk::createInterface();
  }

  auto WINAPI direct3DCreate9On12Ex(UINT /*sdkVersion*/,
                                    _D3D9ON12_ARGS* /*overrides*/,
                                    UINT /*overrideCount*/,
                                    IDirect3D9Ex** ppInterface) -> HRESULT {
    dakt::swvk::Logger::warn("Direct3DCreate9On12Ex: 9On12 functionality is unimplemented.");
    return dakt::swvk::createInterface(true, ppInterface);
  }

} // extern "C"
