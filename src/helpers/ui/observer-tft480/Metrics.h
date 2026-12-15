#pragma once

namespace tft480 {
struct Rect { int x, y, w, h; };

// Landscape profiles use the same 8x16 cell. Reflow columns and reduce
// decoration on the smaller display so text stays at native resolution.
struct Metrics {
  int width, height, margin, header, keys, row, titleScale;
  static Metrics wide() { return {480, 320, 16, 46, 64, 18, 2}; }
  static Metrics compact() { return {320, 240, 8, 32, 40, 16, 1}; }
  bool small() const { return titleScale == 1; }
  int bodyWidth() const { return width - 2*margin; }
  int keyTop() const { return height - keys; }
  int keyWidth() const { return width/4; }
  int inset() const { return margin/4; }
  int actionX() const { return width/2; }
  int sleepX() const { return width - (small() ? 56 : 72); }
  int dimX() const { return sleepX() - (small() ? 52 : 70); }
  int wireTop() const { return header + (small() ? 18 : 31); }
  int wireRow() const { return (keyTop()-wireTop()-2*inset())/7; }
  int footer() const { return keyTop() - (small() ? 22 : 29); }
  int legend() const { return footer() - (small() ? 21 : 41); }
  Rect plot() const {
    int top = header + (small() ? 19 : 24);
    return {margin, top, bodyWidth(), legend()-top-2};
  }
};
}  // namespace tft480
