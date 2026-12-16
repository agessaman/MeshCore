#include "MockDisplay.h"
#include "helpers/ui/emoji/PrintLabel.h"
#include "helpers/ui/observer-dashboard/ObserverDashboard.h"

#include <gtest/gtest.h>

using namespace ObserverDashboard;

TEST(EmojiHeader, NameUsesTheConfiguredTextPath) {
  MockDisplay d(MockDisplay::PORTRAIT);
  Context ctx{};
  ctx.node_name = "A🙈🙉🙊📡🔥🚀B";
  ctx.role_label = "ROOM SERVER";
  drawHeader(d, portraitLayout(), ctx);
  ASSERT_GE(d.ops.size(), 3u);
#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
  EXPECT_EQ(ctx.node_name, d.ops[1].text);
  EXPECT_EQ(14 * 12, d.ops[1].w);
#else
  EXPECT_EQ(std::string(ctx.node_name, 15) + "...", d.ops[1].text);
#endif
}

#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
TEST(EmojiHeader, LandscapeReservesRoleAndGap) {
  MockDisplay d(MockDisplay::LANDSCAPE);
  Context ctx{};
  ctx.node_name = "123456789📡ABCDEF";
  ctx.role_label = "ROOM SERVER";
  drawHeader(d, landscapeLayout(), ctx);
  ASSERT_EQ(3u, d.ops.size());
  EXPECT_EQ("123456789...", d.ops[1].text);
  EXPECT_LT(d.ops[1].x + d.ops[1].w, d.ops[2].x);
}

TEST(EmojiText, DecoderRejectsMalformedAndTruncatedInput) {
  for (const char* s : {"\x80", "\xc0\xaf", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80",
                        "\xf5\x80\x80\x80", "\xe2!\x80", "\xc2", "\xf0\x9f\x98"}) {
    const char* p = s;
    EXPECT_EQ(0xfffdu, Emoji::decode(p, s + strlen(s)));
    EXPECT_EQ(s + 1, p);
  }
  const char raw[] = {'A', char(0xf0), char(0x9f)};
  EXPECT_EQ(3u, Emoji::measure(raw, raw + sizeof(raw)));
  const char* end = raw + sizeof(raw);
  const char* p = end;
  EXPECT_EQ(0u, Emoji::decode(p, end));
  EXPECT_EQ(end, p);
}

TEST(EmojiText, SortedLookupAndCoverage) {
  EXPECT_EQ(128, Emoji::glyphCount);
  for (int i = 0; i < Emoji::glyphCount; ++i) {
    if (i) EXPECT_LT(Emoji::codepoint(i - 1), Emoji::codepoint(i));
    EXPECT_EQ(i, Emoji::lookup(Emoji::codepoint(i)));
  }
  for (auto cp : {0x1f649, 0x1f648, 0x1f64a, 0x1f4e1, 0x1f6f0, 0x2764, 0x26c8}) {
    EXPECT_GE(Emoji::lookup(cp), 0);
  }
  for (auto cp : {0, 0x2601 + 1, 0x10ffff}) EXPECT_EQ(-1, Emoji::lookup(cp));
}

TEST(EmojiText, ClusterWidthsAndFallbacks) {
  for (const char* s : {"❤️", "❤︎", "👍🏿", "👍🏻", "❤️‍🔥", "🐻‍❄️", "🛰️", "🙉"}) {
    const char* p = s;
    const char* end = s + strlen(s);
    EXPECT_EQ(2, Emoji::next(p, end).cells());
    EXPECT_EQ(end, p);
  }
  for (const char* s : {"🇺🇸", "1️⃣", "#⃣", "*️⃣", "👩🏽‍💻", "👨‍👩‍👧‍👦", "界", "é"}) {
    const char* p = s;
    const char* end = s + strlen(s);
    auto c = Emoji::next(p, end);
    EXPECT_EQ(1, c.cells());
    EXPECT_EQ('?', c.ascii);
    EXPECT_EQ(end, p);
  }
  const char* s = "A📡B👍🏽🇺🇸🇨🇦";
  EXPECT_EQ(8u, Emoji::measure(s, s + strlen(s)));
}

TEST(EmojiText, TruncationReservesDotsAndPreservesBoundaries) {
  std::string text = "A👍🏽❤️‍🔥🇺🇸1️⃣xyz";
  const char* p = text.data();
  const char* end = p + text.size();
  std::vector<std::string> expected = {"", ".", "..", "...", "A...", "A...", "A👍🏽...",
                                       "A👍🏽...", "A👍🏽❤️‍🔥...", "A👍🏽❤️‍🔥🇺🇸...", text};
  for (size_t n = 0; n < expected.size(); ++n) {
    auto fit = Emoji::truncate(p, end, n);
    EXPECT_EQ(expected[n], std::string(p, fit.end) + std::string(fit.dots, '.')) << n;
    EXPECT_LE(Emoji::measure(p, fit.end) + fit.dots, n);
  }
}

struct LabelSurface {
  int x = 0, count = 0;
  std::string ascii;
  bool tinted = true;
  int getCursorX() { return x; }
  int getCursorY() { return 5; }
  int width() { return 84; }
  void setCursor(int px, int) { x = px; }
  void write(char c) { ascii += c; x += 12; }
  void drawPixel(int px, int py, uint16_t color) {
    EXPECT_GE(px, 16);
    EXPECT_LT(px, 32);
    EXPECT_GE(py, 5);
    EXPECT_LT(py, 21);
    EXPECT_NE(1, color);
    tinted &= color == 0xabcd;
    ++count;
  }
};

TEST(EmojiText, RenderUsesTwoCellsAndSkipsTransparentPixels) {
  LabelSurface surface;
  Emoji::printLabel(surface, "A❤️界B", -1, 12, 16, 0xabcd);
  EXPECT_EQ("A?B", surface.ascii);
  EXPECT_EQ(60, surface.x);
  EXPECT_GT(surface.count, 0);
  EXPECT_LT(surface.count, 256);
#ifdef UI_EMOJI_COLOR
  EXPECT_FALSE(surface.tinted);
#else
  EXPECT_TRUE(surface.tinted);
#endif
  LabelSurface clipped;
  Emoji::printLabel(clipped, "A📡BCDEFG", -1, 12, 16, 0xabcd);
  EXPECT_EQ("AB...", clipped.ascii);
  EXPECT_EQ(84, clipped.x);
}
#endif
