/// @file cursor_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the cursor state, without moving the cursor of the system
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>

#include <com/include.hxx>
#include <d3d9/cursor.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr UINT kSize    = 64U;
constexpr UINT kHotSpot = 3U;

void           checkSoftwareCursor(test::Checker& checker) {
  constexpr int       kX = 100;
  constexpr int       kY = 200;

  D3D9Cursor          cursor;
  D3D9SoftwareCursor& state = cursor.getSoftwareCursor();

  checker.check(
    !cursor.isSoftwareCursor() && !cursor.isActiveSoftwareCursor() && !cursor.isHardwareCursor(),
    "no cursor at first");
  checker.check(cursor.showCursor(TRUE) == FALSE && cursor.showCursor(TRUE) == FALSE,
                "without a cursor the visibility does not change");

  cursor.setSoftwareCursor(kHotSpot, kHotSpot + 1U, kSize, kSize + 1U);
  checker.check(cursor.isSoftwareCursor() && cursor.isActiveSoftwareCursor(), "software cursor");
  checker.check(state.width
                  == kSize
                  && state.height
                  == kSize
                  + 1U
                  && state.xHotSpot
                  == kHotSpot
                  && state.yHotSpot
                  == kHotSpot
                  + 1U
                  && !state.drawCursor
                  && !state.clearCursor,
                "software cursor size and hot spot");

  checker.check(cursor.showCursor(TRUE) == FALSE && state.drawCursor, "show");
  checker.check(cursor.showCursor(FALSE) == TRUE && !state.drawCursor, "hide");
  checker.check(cursor.showCursor(TRUE) == FALSE, "show again");

  // With an active software cursor, the system cursor is not touched
  cursor.updateCursor(kX, kY);
  checker.check(state.x == kX && state.y == kY, "position");

  cursor.setSoftwareCursor(0U, 0U, kSize, kSize);
  checker.check(state.drawCursor, "a new image keeps the visibility");

  cursor.resetCursor();
  checker.check(cursor.isSoftwareCursor()
                  && !cursor.isActiveSoftwareCursor()
                  && !state.drawCursor
                  && state.clearCursor,
                "a removed cursor still has to be cleared");
  checker.check(cursor.showCursor(TRUE) == FALSE && !state.drawCursor,
                "a removed cursor cannot be shown");

  cursor.setSoftwareCursor(0U, 0U, kSize, 0U);
  checker.check(!cursor.isSoftwareCursor(), "a cursor without a size");
}

void checkHardwareCursor(test::Checker& checker) {
  constexpr CursorBitmap kBitmap = {};

  D3D9Cursor             cursor;
  cursor.setSoftwareCursor(0U, 0U, kSize, kSize);
  cursor.showCursor(TRUE);

  cursor.setHardwareCursor(kHotSpot, kHotSpot, kBitmap);
  checker.check(cursor.isHardwareCursor() && !cursor.isActiveSoftwareCursor(),
                "a hardware cursor replaces the software cursor");
  checker.check(cursor.getSoftwareCursor().clearCursor, "the software cursor has to be cleared");
  checker.check(cursor.showCursor(FALSE) == TRUE && cursor.showCursor(FALSE) == FALSE,
                "the visibility carries over");

  cursor.setHardwareCursor(0U, 0U, kBitmap);
  checker.check(cursor.isHardwareCursor(), "replace a hardware cursor");

  cursor.setSoftwareCursor(0U, 0U, kSize, kSize);
  checker.check(!cursor.isHardwareCursor() && cursor.isActiveSoftwareCursor(),
                "a software cursor replaces the hardware cursor");

  cursor.setHardwareCursor(0U, 0U, kBitmap);
  cursor.resetCursor();
  checker.check(!cursor.isHardwareCursor(), "reset");

  // Released by the destructor
  cursor.setHardwareCursor(0U, 0U, kBitmap);
}

auto run() -> int {
  test::Checker checker;

  checkSoftwareCursor(checker);
  checkHardwareCursor(checker);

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
