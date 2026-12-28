/// @file cursor.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Hardware and software cursors
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <limits>
#include <utility>

#include <com/include.hxx>
#include <d3d9/cursor.hxx>
#include <d3d9/util.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

D3D9Cursor::~D3D9Cursor() {
  if (m_hardware_cursor != nullptr) {
    ::DestroyCursor(m_hardware_cursor);
  }
}

void D3D9Cursor::resetCursor() {
  m_visible = FALSE;
  showCursor(m_visible);

  if (isHardwareCursor()) {
    resetHardwareCursor();
  } else if (isActiveSoftwareCursor()) {
    resetSoftwareCursor();
  }
}

void D3D9Cursor::resetHardwareCursor() {
  ::DestroyCursor(m_hardware_cursor);
  m_hardware_cursor = nullptr;
}

void D3D9Cursor::resetSoftwareCursor() {
  m_software_cursor.drawCursor  = false;
  m_software_cursor.clearCursor = true;
}

void D3D9Cursor::updateCursor(int x, int y) {
  // SetCursorPosition is used to directly update the position of software cursors, but keep track
  // of the cursor position even when using hardware cursors, in order to ensure a smooth
  // transition/overlap from one type to the other.
  m_software_cursor.x = x;
  m_software_cursor.y = y;

  if (isActiveSoftwareCursor()) {
    return;
  }

  POINT currentPos = {};

  if (::GetCursorPos(&currentPos) != FALSE && currentPos == POINT{.x = x, .y = y}) {
    return;
  }

  ::SetCursorPos(x, y);
}

auto D3D9Cursor::showCursor(BOOL show) -> BOOL {
  // Cursor visibility remains unchanged (typically FALSE) if the cursor isn't set.
  if (!isHardwareCursor() && !isActiveSoftwareCursor()) [[unlikely]] {
    return m_visible;
  }

  if (isHardwareCursor()) {
    ::SetCursor(show != FALSE ? m_hardware_cursor : nullptr);
  } else {
    m_software_cursor.drawCursor = show != FALSE;
  }

  return dakt::exchange(m_visible, show);
}

void D3D9Cursor::setHardwareCursor(UINT xHotSpot, UINT yHotSpot, const CursorBitmap& bitmap) {
  constexpr UINT kMonochromeBits = 1U;
  constexpr UINT kColorBits      = bit::kBitsPerByte * kHardwareCursorFormatSize;
  constexpr int  kWidth          = static_cast<int>(kHardwareCursorWidth);
  constexpr int  kHeight         = static_cast<int>(kHardwareCursorHeight);

  if (isActiveSoftwareCursor()) {
    resetSoftwareCursor();
  }

  CursorMask mask = {};
  mask.fill(dakt::numeric_limits<uint8t>::max());

  ICONINFO info = {
   .fIcon    = FALSE,
   .xHotspot = xHotSpot,
   .yHotspot = yHotSpot,
   .hbmMask  = ::CreateBitmap(kWidth, kHeight, 1U, kMonochromeBits, mask.data()),
   .hbmColor = ::CreateBitmap(kWidth, kHeight, 1U, kColorBits, bitmap.data()),
  };

  if (isHardwareCursor()) {
    ::DestroyCursor(m_hardware_cursor);
  }

  m_hardware_cursor = ::CreateIconIndirect(&info);

  ::DeleteObject(info.hbmMask);
  ::DeleteObject(info.hbmColor);

  showCursor(m_visible);
}

void D3D9Cursor::setSoftwareCursor(UINT xHotSpot, UINT yHotSpot, UINT width, UINT height) {
  // Make sure to hide the win32 cursor.
  ::SetCursor(nullptr);

  if (isHardwareCursor()) {
    resetHardwareCursor();
  }

  m_software_cursor.width       = width;
  m_software_cursor.height      = height;
  m_software_cursor.xHotSpot    = xHotSpot;
  m_software_cursor.yHotSpot    = yHotSpot;
  m_software_cursor.clearCursor = false;

  showCursor(m_visible);
}

DAKTLIB_END_NAMESPACE_SWVK
