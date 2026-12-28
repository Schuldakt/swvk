/// @file cursor.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Hardware and software cursors
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_CURSOR_HXX
#define SWVK_D3D9_CURSOR_HXX

#include <core/config>

#include <array>

#include <com/include.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief D3D9 Software Cursor
struct D3D9SoftwareCursor {
    UINT   width     = 0U;
    UINT   height    = 0U;
    UINT   xHotSpot  = 0U;
    UINT   yHotSpot  = 0U;
    int32t x         = 0;
    int32t y         = 0;
    /// Whether the cursor is visible
    bool drawCursor  = false;
    /// Whether the cursor was removed and what is left of it has to be cleared
    bool clearCursor = false;
};

inline constexpr usize kHardwareCursorWidth      = 32U;
inline constexpr usize kHardwareCursorHeight     = 32U;
/// Format Size of 4 bytes (ARGB)
inline constexpr usize kHardwareCursorFormatSize = 4U;
inline constexpr usize kHardwareCursorPitch      = kHardwareCursorWidth * kHardwareCursorFormatSize;

/// @brief ARGB image
using CursorBitmap = dakt::array<uint8t, kHardwareCursorHeight * kHardwareCursorPitch>;
/// @brief Monochrome mask (1 bit)
using CursorMask =
  dakt::array<uint8t, kHardwareCursorHeight * kHardwareCursorWidth / bit::kBitsPerByte>;

/// @brief The cursor of a device
///
/// Small cursors are handed to the system, all others are drawn by the swap chain.
class D3D9Cursor {

  public:
    D3D9Cursor() = default;
    ~D3D9Cursor();

    D3D9Cursor(const D3D9Cursor&)                    = delete;
    D3D9Cursor(D3D9Cursor&&)                         = delete;
    auto operator=(const D3D9Cursor&) -> D3D9Cursor& = delete;
    auto operator=(D3D9Cursor&&) -> D3D9Cursor&      = delete;

    /// @brief Hides and removes the cursor
    void resetCursor();

    void resetHardwareCursor();

    void resetSoftwareCursor();

    /// @brief Moves the cursor
    void updateCursor(int x, int y);

    /// @brief Shows or hides the cursor. Does nothing if no cursor is set.
    /// @returns The previous visibility
    auto showCursor(BOOL show) -> BOOL;

    /// @brief Hands a cursor image to the system, in place of any other cursor
    void setHardwareCursor(UINT xHotSpot, UINT yHotSpot, const CursorBitmap& bitmap);

    /// @brief Sets the size of a cursor that is drawn by the swap chain, in place of any other
    ///        cursor
    void               setSoftwareCursor(UINT xHotSpot, UINT yHotSpot, UINT width, UINT height);

    [[nodiscard]] auto getSoftwareCursor() noexcept -> D3D9SoftwareCursor& {
      return m_software_cursor;
    }

    [[nodiscard]] auto isSoftwareCursor() const noexcept -> bool {
      return m_software_cursor.width > 0U && m_software_cursor.height > 0U;
    }

    [[nodiscard]] auto isActiveSoftwareCursor() const noexcept -> bool {
      return isSoftwareCursor() && !m_software_cursor.clearCursor;
    }

    [[nodiscard]] auto isHardwareCursor() const noexcept -> bool {
      return m_hardware_cursor != nullptr;
    }

  private:
    BOOL               m_visible = FALSE;
    D3D9SoftwareCursor m_software_cursor;
    HCURSOR            m_hardware_cursor = nullptr;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_CURSOR_HXX
