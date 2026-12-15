#pragma once

#include "Canvas.h"

namespace tft480 {
// One pending frame, owned by the mesh loop. Copy transient strings now,
// then play the drawing operations over as many loop passes as necessary.
class RenderPlan : public Canvas {
  enum Kind : uint8_t { Box, Line, Dot, Text, Trace };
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
  bool overflow = false;

  void add(Kind kind, int x, int y, int a, int b, Color col, int arg = 0) {
    if (used >= maxOps) { overflow = true; return; }
    ops[used++] = {kind, uint8_t(arg), col, int16_t(x), int16_t(y), int16_t(a), int16_t(b)};
  }

public:
  void start(int screen) {
    chrome = tab != screen || overflow;
    tab = screen;
    overflow = false;
    slot = used = written = next = count = 0;
    if (chrome) dirty[count++] = {0, 0, metrics.width, metrics.height};
  }
  bool changed(Rect bounds, uint32_t signature) override {
    if (slot == maxRegions) { overflow = true; return false; }
    uint32_t& previous = signatures[slot++];
    if (!chrome && previous == signature) return false;
    previous = signature;
    if (!chrome) dirty[count++] = bounds;
    return true;
  }
  int regions() const { return count; }
  Rect region(int i) const { return dirty[i]; }
  bool valid() const { return !overflow; }
  bool pending() const { return next < used; }

  void box(int x, int y, int w, int h, Color col, int radius) override {
    add(Box, x, y, w, h, col, radius);
  }
  void dot(int x, int y, int r, Color col) override { add(Dot, x, y, r, 0, col); }
  void line(int x, int y, int x2, int y2, Color col) override { add(Line, x, y, x2, y2, col); }
  void trace(int x, int y, int x2, int y2, Color col, int dash) override {
    add(Trace, x, y, x2, y2, col, dash);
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
      case Dot: out.dot(op.x, op.y, op.a, op.color); break;
      case Line: out.line(op.x, op.y, op.a, op.b, op.color); break;
      case Trace: out.trace(op.x, op.y, op.a, op.b, op.color, op.arg); break;
      case Text: out.text(op.x, op.y, op.color, strings+op.a, op.arg); break;
    }
  }
};
}  // namespace tft480
