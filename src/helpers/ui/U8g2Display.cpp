#include "emoji/OledLabel.h"
#include "U8g2Display.h"

// Color scheme
ColorVal UIColor::window_bkg = 0;
ColorVal UIColor::title_bkg = 0;
ColorVal UIColor::title_txt = 1;
ColorVal UIColor::primary_txt = 1;
ColorVal UIColor::secondary_txt = 1;
ColorVal UIColor::warning_txt = 1;
ColorVal UIColor::popup_bkg = 0;
ColorVal UIColor::popup_txt = 1;
ColorVal UIColor::corp_blue = 1;

#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
uint16_t U8g2Display::getLabelWidth(const char* text) {
  return Emoji::OledLabel<8>::measure(text, [&](char c) { return _u8g2.getGlyphWidth(c); });
}

void U8g2Display::printLabel(const char* text, int pixels) {
  // The scrolling status bar supplies its full width and may start offscreen.
  if (pixels < 0) pixels = width() - _cursorX;
  _cursorX = Emoji::OledLabel<8>::render(text, _cursorX, _cursorY, pixels, 8,
      [&](char c) { return _u8g2.getGlyphWidth(c); },
      [&](int x, int y, char c) {
        if (x > -8 && x < width()) _u8g2.drawGlyph(x, y, c);
      },
      [&](int x, int y) {
        if (x >= 0 && x < width()) _u8g2.drawPixel(x, y);
      }).x;
}
#endif
