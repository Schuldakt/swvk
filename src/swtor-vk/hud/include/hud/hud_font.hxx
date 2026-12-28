/// @file hud_font.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The font the HUD draws text with
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_HUD_HUD_FONT_HXX
#define SWVK_HUD_HUD_FONT_HXX

#include <core/config>

#include <span>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace hud {

/// @brief Location of one character in the font texture
struct HudGlyph {
    uint32t codePoint = 0U; ///< Unicode code point
    int32t  x         = 0;  ///< Left edge in the texture, in texels
    int32t  y         = 0;  ///< Top edge in the texture, in texels
    int32t  w         = 0;  ///< Width, in texels
    int32t  h         = 0;  ///< Height, in texels
    int32t  originX   = 0;  ///< Horizontal pen position relative to the left edge
    int32t  originY   = 0;  ///< Baseline relative to the top edge
};

/// @brief A signed distance field font with a fixed advance
struct HudFont {
    int32t                     size    = 0;  ///< Font size the glyphs were made for, in texels
    uint32t                    width   = 0U; ///< Width of the texture
    uint32t                    height  = 0U; ///< Height of the texture
    uint32t                    falloff = 0U; ///< Range of the distance field, in texels
    uint32t                    advance = 0U; ///< Distance between two characters, in texels

    dakt::span<const HudGlyph> glyphs;       ///< All glyphs, sorted by code point
    dakt::span<const uint8t>   texture;      ///< One byte per texel, row by row without padding
};

/// @brief The built-in font, which has the printable ASCII characters
extern const HudFont kHudFont;

} // namespace hud

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_HUD_HUD_FONT_HXX
