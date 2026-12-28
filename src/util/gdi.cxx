/// @file gdi.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The few GDI kernel-mode thunks that Direct3D 9 needs
/// @version 0.1
/// @date 2026-12-25

#include <core/config>
#include <core/error>
#include <core/result>

#include <bit>

#include <com/include.hxx>
#include <util/gdi.hxx>
#include <util/library.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace gdi {

namespace {

// The structures below are the ones the D3DKMT functions of gdi32 take. Only the layout is fixed
// by the system; the functions are looked up by name at run time, so nothing here has to carry
// the system's spelling.

/// @brief Layout of @c D3DKMT_CREATEDCFROMMEMORY
struct KmtCreateDcFromMemory {
    void*         memory     = nullptr;
    D3DFORMAT     format     = D3DFMT_UNKNOWN;
    UINT          width      = 0U;
    UINT          height     = 0U;
    UINT          pitch      = 0U;
    HDC           deviceDc   = nullptr;
    PALETTEENTRY* colorTable = nullptr;
    HDC           dc         = nullptr;
    HANDLE        bitmap     = nullptr;
};

/// @brief Layout of @c D3DKMT_DESTROYDCFROMMEMORY
struct KmtDestroyDcFromMemory {
    HDC    dc     = nullptr;
    HANDLE bitmap = nullptr;
};

/// @brief Layout of @c D3DKMT_ESCAPE
struct KmtEscape {
    UINT  adapter               = 0U;
    UINT  device                = 0U;
    UINT  type                  = 0U;
    UINT  flags                 = 0U;
    void* privateDriverData     = nullptr;
    UINT  privateDriverDataSize = 0U;
    UINT  context               = 0U;
};

/// @brief Wine's escape type for setting the present rectangle of a window
constexpr UINT kEscapeSetPresentRectWine = 0x80000001U;

using CreateDcFromMemoryFn               = LONG(WINAPI*)(KmtCreateDcFromMemory*);
using DestroyDcFromMemoryFn              = LONG(WINAPI*)(const KmtDestroyDcFromMemory*);
using EscapeFn                           = LONG(WINAPI*)(const KmtEscape*);

/// @brief Looks up a function of gdi32, which every process that uses windows has loaded
template <util::FunctionPointer Fn> auto gdiFunction(const char* name) noexcept -> Fn {
  return util::procAddress<Fn>(::GetModuleHandleW(L"gdi32.dll"), name);
}

} // namespace

auto createDcFromMemory(void* memory, D3DFORMAT format, UINT width, UINT height, UINT pitch)
  -> dakt::Result<MemoryDc> {
  static const auto kCreate = gdiFunction<CreateDcFromMemoryFn>("D3DKMTCreateDCFromMemory");

  if (kCreate == nullptr) {
    return dakt::err(dakt::CoreError::kUnsupported);
  }

  KmtCreateDcFromMemory info = {};
  info.memory                = memory;
  info.format                = format;
  info.width                 = width;
  info.height                = height;
  info.pitch                 = pitch;
  info.deviceDc              = ::CreateCompatibleDC(nullptr);

  // NTSTATUS: 0 is success
  const LONG lStatus         = kCreate(&info);
  ::DeleteDC(info.deviceDc);

  if (lStatus != 0) {
    return dakt::err(dakt::CoreError::kUnknown);
  }

  return MemoryDc{.dc = info.dc, .bitmap = info.bitmap};
}

void destroyDcFromMemory(const MemoryDc& memoryDc) noexcept {
  static const auto kDestroy = gdiFunction<DestroyDcFromMemoryFn>("D3DKMTDestroyDCFromMemory");

  if (kDestroy != nullptr) {
    const KmtDestroyDcFromMemory Info = {.dc = memoryDc.dc, .bitmap = memoryDc.bitmap};
    kDestroy(&Info);
  }
}

void setPresentRect(HWND window, const RECT& rect) noexcept {
  static const auto kEscape = gdiFunction<EscapeFn>("D3DKMTEscape");

  if (kEscape == nullptr) {
    return;
  }

  // The escape only reads the rectangle
  RECT      copy               = rect;

  KmtEscape escape             = {};
  escape.type                  = kEscapeSetPresentRectWine;
  escape.privateDriverData     = &copy;
  escape.privateDriverDataSize = sizeof(copy);

  // Window handles fit into 32 bits, also in a 64-bit process
  escape.context               = static_cast<UINT>(dakt::bit_cast<uintptrt>(window));

  kEscape(&escape);
}

} // namespace gdi

DAKTLIB_END_NAMESPACE_SWVK
