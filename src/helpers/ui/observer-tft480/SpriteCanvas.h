#pragma once

#include "RenderPlan.h"
#include <LovyanGFX.hpp>
#include <esp_heap_caps.h>
#include <new>

namespace tft480 {
class SpriteCanvas : public Canvas {
  LGFX_Sprite image;
  void* pixelsStorage = nullptr;
  RenderPlan* plan = nullptr;
  LGFX_Sprite* message = nullptr;

  // Feed the panel its native byte order. Otherwise LovyanGFX converts
  // during pushImageDMA and can fall back to synchronous output.
#ifdef TFT480_ST7796
  using Pixel = lgfx::swap565_t;
#else
  using Pixel = lgfx::bgr888_t;
#endif
  static_assert(sizeof(Pixel)*8 == Pixel::bits, "DMA pixels must be packed");
  static constexpr int tilePixels = 1280;
  Pixel* tiles[2] = {};
  int fill = 0, region = 0, row = 0;
  Rect tile = {};
  bool active = false, ready = false;
#ifdef TFT480_UI_DEBUG
  uint32_t frames = 0, regions = 0, peakUs = 0, lastReport = 0;
  uint64_t bytes = 0;
#endif

  void prepare() {
    tile = plan->tile(region, row, tilePixels);
    auto& source = message ? *message : image;
    auto pixels = static_cast<const lgfx::swap565_t*>(source.getBuffer());
    Pixel* dest = tiles[fill];
    for (int y = 0; y < tile.h; ++y) {
      if (message) {
        int zoom = metrics.messageZoom();
        int sy = (tile.y+y-(metrics.height-source.height()*zoom)/2)/zoom;
        for (int x = 0; x < tile.w; ++x)
          *dest++ = sy < source.height() ? pixels[sy*source.width()+(tile.x+x)/zoom] : lgfx::swap565_t();
      } else {
        auto src = pixels + (tile.y+y)*metrics.width + tile.x;
        for (int x = 0; x < tile.w; ++x) *dest++ = src[x];
      }
    }
    ready = true;
  }

public:
  bool begin() {
    if (metrics.width > tilePixels) return false;
    void* storage = ps_malloc(sizeof(RenderPlan));
    if (!storage) return false;
    plan = new (storage) RenderPlan;
    for (auto& p : tiles) {
      void* mem = heap_caps_malloc(tilePixels*sizeof(Pixel), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
      if (!mem) return false;
      p = new (mem) Pixel[tilePixels];
    }
    // DMA reads only the staging tiles. Rebind the same PSRAM allocation
    // with a different stride, even if the previous tile is still in flight.
    pixelsStorage = ps_malloc((metrics.width*metrics.height+1)*sizeof(Color));
    if (!pixelsStorage) return false;
    image.setColorDepth(16);
    orient(metrics);
    image.setFont(&fonts::AsciiFont8x16);
    image.setTextWrap(false);
    return true;
  }

  void orient(Metrics layout) {
    metrics = layout;
    image.setBuffer(pixelsStorage, metrics.width, metrics.height);
    plan->orient(layout);
    invalidate();
  }

  RenderPlan& start(int tab) {
    message = nullptr;
    region = row = 0;
    ready = false;
    plan->start(tab);
    return *plan;
  }
  bool showBlink(int tab, bool on) {
    if (busy() || !plan->showing(tab)) return false;
    keyLed(start(tab), 3, statusLed(tab, Health::Fault, on));
    return true;
  }
  void invalidate() {
    if (plan) {
      start(-1);
      region = plan->regions();
    }
  }
  void showMessage(LGFX_Sprite& buffer) {
    invalidate();
    // A different negative screen forces a full transfer even between messages.
    start(-2);
    message = &buffer;
  }
  bool busy() const { return active || ready || region < plan->regions(); }
  bool finish(LGFX_Device& lcd) {
    if (!active) return true;
    if (lcd.dmaBusy()) return false;
    lcd.endWrite();
    active = false;
    return true;
  }

  // Keep the outer transaction open until the next completed DMA poll.
  // The second tile may be filled while the first is on the wire.
  void service(LGFX_Device& lcd, uint32_t started) {
    if (!plan->valid()) {
      Serial.println("TFT480: render plan overflow");
      invalidate();
      return;
    }
    while (plan->pending()) {
      if (uint32_t(micros()-started) >= 2500) return;
      plan->replayOne(*this);
    }
    if (region >= plan->regions() || uint32_t(micros()-started) >= 2700) return;
    if (!ready) prepare();
    if (!finish(lcd)) return;
    lcd.startWrite();
    lcd.pushImageDMA(tile.x, tile.y, tile.w, tile.h, tiles[fill]);
    active = true;
    ready = false;
    fill ^= 1;
#ifdef TFT480_UI_DEBUG
    bytes += tile.w*tile.h*sizeof(Pixel);
    if (!row) ++regions;
    if (!row && !region) ++frames;
#endif
    row += tile.h;
    if (row == plan->region(region).h) { ++region; row = 0; }
  }
#ifdef TFT480_UI_DEBUG
  void report(uint32_t elapsed) {
    if (elapsed > peakUs) peakUs = elapsed;
    if (millis()-lastReport < 60000) return;
    lastReport = millis();
    Serial.printf("ui.stats 60s frames=%u regions=%u bytes=%llu max_ms=%u.%03u\n",
                  frames, regions, bytes, peakUs/1000, peakUs%1000);
    frames = regions = peakUs = 0;
    bytes = 0;
  }
#endif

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
