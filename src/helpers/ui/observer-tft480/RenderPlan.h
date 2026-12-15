#pragma once

#include "Canvas.h"

namespace tft480 {
// One pending frame, owned by the mesh loop. Copy transient strings now,
// then play the drawing operations over as many loop passes as necessary.
class RenderPlan : public Canvas {
  enum Kind : uint8_t { Box, Line, Dot, Text, Trace, KeyBand, Ring, Backdrop, Stipple };
  struct Op {
    Kind kind;
    uint8_t arg;
    Color color;
    int16_t x, y, a, b;
  };
  static constexpr int maxRegions = 40;
  // 3 traces x 239 segments plus chrome, axes and fields.
  static constexpr int maxOps = 896;
  Op ops[maxOps];
  char strings[1536];
  uint32_t signatures[maxRegions] = {};
  Rect dirty[maxRegions];
  int tab = -1, slot = 0, used = 0, written = 0, next = 0, count = 0;
  Cursor previousCursor = {};
  int previousSample = -1;
  bool overflow = false;

  void add(Kind kind, int x, int y, int a, int b, Color col, int arg = 0) {
    if (used >= maxOps) { overflow = true; return; }
    ops[used++] = {kind, uint8_t(arg), col, int16_t(x), int16_t(y), int16_t(a), int16_t(b)};
  }

public:
  void orient(Metrics layout) {
    metrics = layout;
    start(-1);
  }
  void start(int screen) {
    chrome = tab != screen || overflow;
    // Wire list and inspector share the same physical keys.
    redrawKeys = overflow || Controls::keyForScreen(tab) != Controls::keyForScreen(screen);
    tab = screen;
    overflow = false;
    slot = used = written = next = count = 0;
    if (chrome) {
      previousCursor = {};
      dirty[count++] = {0, 0, metrics.width, redrawKeys ? metrics.height : metrics.keyTop()};
    }
  }
  bool changed(Rect bounds, uint32_t signature) override {
    if (slot == maxRegions || count == maxRegions) { overflow = true; return false; }
    uint32_t& previous = signatures[slot++];
    // The fourth lamp can change even when the rest of the keys stay put.
    bool covered = chrome && (redrawKeys || bounds.y < metrics.keyTop());
    if (!covered && previous == signature) return false;
    previous = signature;
    if (!covered) dirty[count++] = bounds;
    return true;
  }
  bool showing(int screen) const { return tab == screen && !overflow; }
  int regions() const { return count; }
  Rect region(int i) const { return dirty[i]; }
  // Split only on scanline boundaries. The staging buffer must fit one row.
  Rect tile(int i, int row, int pixels) const {
    Rect r = region(i);
    int h = pixels/r.w;
    if (h > r.h-row) h = r.h-row;
    return {r.x, r.y+row, r.w, h};
  }
  bool valid() const { return !overflow; }
  bool pending() const { return next < used; }

  void box(int x, int y, int w, int h, Color col, int radius) override {
    // Split large PSRAM fills so replay can yield even during a tab change.
    // For rounded frames, draw the end caps before filling the middle.
    if (w*h <= 8192) {
      add(Box, x, y, w, h, col, radius);
      return;
    }
    if (radius) {
      int cap = 2*radius+1;
      add(Box, x, y, w, cap, col, radius);
      add(Box, x, y+h-cap, w, cap, col, radius);
      y += radius;
      h -= 2*radius;
    }
    int step = 8192/w;
    for (int i = 0; i < h; i += step) add(Box, x, y+i, w, h-i < step ? h-i : step, col);
  }
  // Restore every old part before saving any new one. Overlapping
  // rectangles then always contain the same bare plot pixels.
  bool cursor(const Cursor& current, bool repaint, int sample) override {
    if (!repaint && previousSample == sample) return false;
    auto queue = [&](const Cursor& cursor, bool save) {
      int offset = 0;
      for (Rect part : cursor.parts) {
        if (!part.w) continue;
        if (offset+part.w*part.h > stripPixels || count == maxRegions) {
          overflow = true;
          return;
        }
        if (!repaint) dirty[count++] = part;
        add(Backdrop, part.x, part.y, part.w, part.h, offset, save);
        offset += part.w*part.h;
      }
    };
    if (!repaint) queue(previousCursor, false);
    queue(current, true);
    previousCursor = current;
    previousSample = sample;
    return current.parts[0].w != 0;
  }
  void stipple(Rect r, Color col) override {
    const int rows = 512/r.w;
    for (int y = 0; y < r.h; y += rows)
      add(Stipple, r.x, r.y+y, r.w, r.h-y < rows ? r.h-y : rows, col);
  }
  void keyBand(int left, int row, int rows) override {
    // Yield between bands, even on a full dashboard redraw.
    for (int i = 0; i < rows; i += 8)
      add(KeyBand, left, row+i, rows-i < 8 ? rows-i : 8, 0, 0);
  }
  void ring(int x, int y, int radius, int thickness, Color col) override {
    add(Ring, x, y, radius, thickness, col);
  }
  void dot(int x, int y, int r, Color col) override { add(Dot, x, y, r, 0, col); }
  void line(int x, int y, int x2, int y2, Color col) override { add(Line, x, y, x2, y2, col); }
  void trace(int x, int y, int x2, int y2, Color col, int flags) override {
    add(Trace, x, y, x2, y2, col, flags);
  }
  void text(int x, int y, Color col, const char* value, int scale) override {
    size_t bytes = strlen(value)+1;
    if (written+bytes > sizeof(strings)) { overflow = true; return; }
    memcpy(strings+written, value, bytes);
    add(Text, x, y, written, 0, col, scale);
    written += bytes;
  }
  void replayOne(Canvas& out) {
    const Op& op = ops[next++];
    switch (op.kind) {
      case Box: out.box(op.x, op.y, op.a, op.b, op.color, op.arg); break;
      case Stipple: out.stipple({op.x, op.y, op.a, op.b}, op.color); break;
      case Backdrop: out.backdrop({op.x, op.y, op.a, op.b}, op.arg, op.color); break;
      case KeyBand: out.keyBand(op.x, op.y, op.a); break;
      case Ring: out.ring(op.x, op.y, op.a, op.b, op.color); break;
      case Dot: out.dot(op.x, op.y, op.a, op.color); break;
      case Line: out.line(op.x, op.y, op.a, op.b, op.color); break;
      case Trace: out.trace(op.x, op.y, op.a, op.b, op.color, op.arg); break;
      case Text: out.text(op.x, op.y, op.color, strings+op.a, op.arg); break;
    }
  }
};
}  // namespace tft480
