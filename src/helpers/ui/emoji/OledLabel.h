#pragma once

#include "../Emoji.h"

#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
#ifdef UI_EMOJI_MONO
#include "Mono8.h"
#include "Mono10.h"
#endif

namespace Emoji {

struct Cursor { int x, y; };

template<int Side>
struct OledLabel {
  static_assert(Side == 8 || Side == 10, "Unsupported OLED glyph size");
#ifdef UI_EMOJI_MONO
  static constexpr int advance = Side + 1;
#else
  static constexpr int advance = 0;
#endif

  template<class CharWidth>
  static size_t measure(const char* text, CharWidth width) {
    return text ? measurePixels<advance>(text, text + strlen(text), width) : 0;
  }

  template<class CharWidth, class DrawChar, class Plot>
  static Cursor render(const char* text, int x, int y, int pixels, int lineHeight,
                       CharWidth width, DrawChar drawChar, Plot plot, bool wrap = false) {
    if (!text || pixels <= 0) return {x, y};
    const char* end = text + strlen(text);
    Fit fit = wrap ? Fit{end, 0} : truncatePixels<advance>(text, end, pixels, width);
    int left = x;
    while (text < fit.end) {
      bool newline = wrap && *text == '\n';
      Cluster c = nextCluster<(advance != 0)>(text, fit.end);
      int step = c.id < 0 ? width(c.ascii) : advance;
      if (!newline && step > pixels) continue;
      if (wrap && (newline || x + step > left + pixels)) {
        x = left;
        y += lineHeight;
        if (newline || c.ascii == ' ') continue;
      }
      if (c.id < 0) {
        drawChar(x, y, c.ascii);
      }
#ifdef UI_EMOJI_MONO
      else {
        const uint8_t* bits = Side == 8 ? monoGlyph8(c.id) : monoGlyph10(c.id);
        int top = y + (lineHeight - Side) / 2;
        for (int i = 0; i < Side * Side; ++i) {
          if (bits[i / 8] & (1 << (i % 8))) plot(x + i % Side, top + i / Side);
        }
      }
#endif
      x += step;
    }
    for (size_t i = 0; i < fit.dots; ++i) {
      drawChar(x, y, '.');
      x += width('.');
    }
    return {x, y};
  }
};

template<class Surface>
void printOled(Surface& display, const char* text, int pixels, uint16_t color, bool wrap = false) {
  int x = display.getCursorX(), y = display.getCursorY();
  int available = display.width() - x;
  if (pixels < 0 || pixels > available) pixels = available;
  int16_t x1, y1;
  uint16_t pitch, height;
  display.getTextBounds("M", 0, 0, &x1, &y1, &pitch, &height);
  if (height < 10) height = 10;
  Cursor right = OledLabel<10>::render(text, x, y, pixels, height,
      [pitch](char) { return pitch; },
      [&](int px, int py, char c) {
        display.setCursor(px, py);
        display.write(c);
      },
      [&](int px, int py) { display.drawPixel(px, py, color); }, wrap);
  display.setCursor(right.x, right.y);
}

}  // namespace Emoji
#endif
