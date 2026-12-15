#pragma once

#include "Canvas.h"
#include <LovyanGFX.hpp>
#include <esp_rom_crc.h>

namespace tft480 {
// Keep the RGB565 source in PSRAM. Check a strip for changes and send at
// most one per mesh loop (~7 ms wire time on ILI9488 at 27 MHz).
class SpriteCanvas : public Canvas {
  LGFX_Sprite image;
  static constexpr int rows = 16;
  uint32_t sent[320 / rows] = {};
  int next = 320;
  bool force = true;

public:
  bool begin() {
    image.setPsram(true);
    image.setColorDepth(16);
    if (!image.createSprite(480, 320)) return false;
    image.setFont(&fonts::AsciiFont8x16);
    image.setTextWrap(false);
    return true;
  }

  void invalidate() { next = 320; force = true; }
  void queue() { next = 0; }
  bool busy() const { return next < 320; }

  void flush(LGFX_Device& lcd) {
    if (!busy()) return;
    auto data = static_cast<const uint8_t*>(image.getBuffer()) + next * 480 * 2;
    uint32_t crc = esp_rom_crc32_le(0, data, rows * 480 * 2);
    if (force || sent[next/rows] != crc) {
      lcd.setClipRect(0, next, 480, rows);
      image.pushSprite(&lcd, 0, 0);
      lcd.clearClipRect();
      sent[next/rows] = crc;
    }
    next += rows;
    if (!busy()) force = false;
  }

  void box(int x, int y, int w, int h, Color col, int radius) override {
    if (radius) image.fillRoundRect(x, y, w, h, radius, col);
    else image.fillRect(x, y, w, h, col);
  }
  void dot(int x, int y, int r, Color col) override { image.fillCircle(x, y, r, col); }
  void line(int x, int y, int x2, int y2, Color col) override { image.drawLine(x, y, x2, y2, col); }
  void text(int x, int y, Color col, const char* value, int scale) override {
    image.setTextColor(col);
    image.setTextSize(scale);
    image.drawString(value, x, y);
  }
};
}  // namespace tft480
