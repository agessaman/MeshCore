#include "helpers/ui/emoji/OledLabel.h"
#include <gtest/gtest.h>

#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
TEST(OledEmoji, ProportionalWidthsReserveDotsAtClusterBoundaries) {
  auto width = [](char c) { return c == '.' ? 2 : c == 'i' ? 3 : 8; };
  const char* text = "i👍🏽❤️‍🔥WW";
  const char* end = text + strlen(text);
  EXPECT_EQ(41u, Emoji::measurePixels<11>(text, end, width));
  EXPECT_EQ(end, Emoji::truncatePixels<11>(text, end, 41, width).end);
  for (int pixels = 0; pixels < 41; ++pixels) {
    auto fit = Emoji::truncatePixels<11>(text, end, pixels, width);
    EXPECT_EQ(pixels < 6 ? pixels / 2 : 3, fit.dots);
    EXPECT_LE(Emoji::measurePixels<11>(text, fit.end, width) + 2 * fit.dots, pixels);
    const char* expected = pixels < 9 ? "" : pixels < 20 ? "i" : pixels < 31 ? "i👍🏽" :
                           pixels < 39 ? "i👍🏽❤️‍🔥" : "i👍🏽❤️‍🔥W";
    EXPECT_EQ(expected, std::string(text, fit.end)) << pixels;
  }
  EXPECT_EQ(35u, Emoji::measurePixels<0>(text, end, width));
}

struct MockOled {
  int x = 2, y = 1;
  std::string ascii;
  bool pixels[64][128] = {};
  int getCursorX() { return x; }
  int getCursorY() { return y; }
  int width() { return 128; }
  void setCursor(int px, int py) { x = px; y = py; }
  void getTextBounds(const char*, int, int, int16_t*, int16_t*, uint16_t* w, uint16_t* h) {
    *w = 6;
    *h = 8;
  }
  void write(char c) { ascii += c; x += 6; }
  void drawPixel(int px, int py, uint16_t color) {
    ASSERT_LT(unsigned(px), 128u);
    ASSERT_LT(unsigned(py), 64u);
    EXPECT_EQ(1, color);
    pixels[py][px] = true;
  }
};

TEST(OledEmoji, RendersOneGlyphOrPlaceholderPerCluster) {
  MockOled d;
  Emoji::printOled(d, "A❤️‍🔥🇨🇦B", -1, 1);
#ifdef UI_EMOJI_MONO
  EXPECT_EQ("A?B", d.ascii);
  EXPECT_EQ(31, d.x);
  const auto* heart = Emoji::monoGlyph10(Emoji::lookup(0x2764));
  for (int y = 0; y < 64; ++y) {
    for (int x = 0; x < 128; ++x) {
      int i = (y - 1) * 10 + x - 8;
      bool set = x >= 8 && x < 18 && y >= 1 && y < 11 && (heart[i / 8] & (1 << (i % 8)));
      EXPECT_EQ(set, d.pixels[y][x]);
    }
  }
#else
  EXPECT_EQ("A??B", d.ascii);
  EXPECT_EQ(26, d.x);
#endif
}

#ifdef UI_EMOJI_MONO
TEST(OledEmoji, BothSmallTablesCoverEveryCodepoint) {
  for (int i = 0; i < Emoji::glyphCount; ++i) {
    int id = Emoji::lookup(Emoji::codepoint(i));
    ASSERT_EQ(i, id);
    const uint8_t empty[13] = {};
    EXPECT_NE(0, memcmp(Emoji::monoGlyph8(id), empty, 8));
    EXPECT_NE(0, memcmp(Emoji::monoGlyph10(id), empty, 13));
    EXPECT_EQ(0, Emoji::monoGlyph10(id)[12] & 0xf0);
  }
}

TEST(OledEmoji, WrapMovesWholeGlyphToNextLine) {
  MockOled d;
  Emoji::printOled(d, "AB👍🏽", 18, 1, true);
  EXPECT_EQ(13, d.x);
  EXPECT_EQ(11, d.y);
  EXPECT_EQ("AB", d.ascii);
}
#endif
#endif
