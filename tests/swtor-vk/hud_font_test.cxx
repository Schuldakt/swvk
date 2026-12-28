/// @file hud_font_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the HUD font against counts and checksums of the upstream data
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <utility>

#include <hud/hud_font.hxx>
#include <support/check.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

// Printed by tools/port/hud/gen_hud_font.py, which works them out from dxvk_hud_font.cpp
constexpr int32t  kSize           = 32;
constexpr uint32t kWidth          = 510U;
constexpr uint32t kHeight         = 172U;
constexpr uint32t kFalloff        = 5U;
constexpr uint32t kAdvance        = 24U;
constexpr usize   kGlyphCount     = 95U;
constexpr uint64t kGlyphHash      = 0x6DE8F839C1B53FEBULL;
constexpr usize   kTextureSize    = 87'720U;
constexpr uint64t kTextureSum     = 5'038'761U;
constexpr usize   kTextureNonZero = 59'376U;
constexpr uint64t kTextureHash    = 0x4F7EFC229BD60656ULL;

/// @brief 64-bit FNV-1a hash
class Fnv1a {

  public:
    void addByte(uint32t byte) noexcept { m_state = (m_state ^ byte) * kPrime; }

    /// @brief Adds the four bytes of @p word, low byte first
    void addWord(uint32t word) noexcept {
      constexpr uint32t kByteMask = 0xFFU;

      for (uint32t i = 0U; i < sizeof(word); i++) {
        addByte((word >> (i * bit::kBitsPerByte)) & kByteMask);
      }
    }

    [[nodiscard]] auto value() const noexcept -> uint64t { return m_state; }

  private:
    static constexpr uint64t kOffsetBasis = 0xCBF29CE484222325ULL;
    static constexpr uint64t kPrime       = 0x100000001B3ULL;

    uint64t                  m_state      = kOffsetBasis;
};

void checkMetrics(test::Checker& checker) {
  checker.check(hud::kHudFont.size == kSize, "size");
  checker.check(hud::kHudFont.width == kWidth, "width");
  checker.check(hud::kHudFont.height == kHeight, "height");
  checker.check(hud::kHudFont.falloff == kFalloff, "falloff");
  checker.check(hud::kHudFont.advance == kAdvance, "advance");
}

void checkGlyphs(test::Checker& checker) {
  Fnv1a hash;

  for (const hud::HudGlyph& glyph : hud::kHudFont.glyphs) {
    hash.addWord(glyph.codePoint);
    hash.addWord(static_cast<uint32t>(glyph.x));
    hash.addWord(static_cast<uint32t>(glyph.y));
    hash.addWord(static_cast<uint32t>(glyph.w));
    hash.addWord(static_cast<uint32t>(glyph.h));
    hash.addWord(static_cast<uint32t>(glyph.originX));
    hash.addWord(static_cast<uint32t>(glyph.originY));
  }

  checker.check(hud::kHudFont.glyphs.size() == kGlyphCount, "glyph count");
  checker.check(hash.value() == kGlyphHash, "glyph data is the upstream data");
}

void checkGlyphLayout(test::Checker& checker) {
  constexpr uint32t kFirstCodePoint = 0x20U;

  // The renderer uses the code point as an index into a table of 256 glyphs. The font has the
  // printable ASCII characters, in order and without a gap.
  uint32t codePoint                 = kFirstCodePoint;

  for (const hud::HudGlyph& glyph : hud::kHudFont.glyphs) {
    checker.check(glyph.codePoint == codePoint, "code points are consecutive");
    codePoint += 1U;

    checker.check(glyph.x >= 0 && glyph.y >= 0 && glyph.w > 0 && glyph.h > 0,
                  "a glyph covers texels");
    checker.check(dakt::cmp_less_equal(glyph.x + glyph.w, kWidth)
                    && dakt::cmp_less_equal(glyph.y + glyph.h, kHeight),
                  "a glyph is inside the texture");
  }
}

void checkTexture(test::Checker& checker) {
  Fnv1a   hash;
  uint64t sum     = 0U;
  usize   nonZero = 0U;

  for (const uint8t Texel : hud::kHudFont.texture) {
    hash.addByte(Texel);
    sum     += Texel;
    nonZero += Texel != 0U ? 1U : 0U;
  }

  checker.check(hud::kHudFont.texture.size() == kTextureSize, "texture size");
  checker.check(hud::kHudFont.texture.size() == usize{kWidth} * kHeight, "one byte for each texel");
  checker.check(sum == kTextureSum, "texture sum");
  checker.check(nonZero == kTextureNonZero, "texels that are not zero");
  checker.check(hash.value() == kTextureHash, "texture data is the upstream data");
}

auto run() -> int {
  test::Checker checker;

  checkMetrics(checker);
  checkGlyphs(checker);
  checkGlyphLayout(checker);
  checkTexture(checker);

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
