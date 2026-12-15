#pragma once

namespace tft480 {
struct Rect { int x, y, w, h; };

// All profiles use the same 8x16 cell. Reflow columns and reduce
// decoration on the smaller display so text stays at native resolution.
struct Metrics {
  int width, height, margin, header, keys, row, dataScale;
  static Metrics wide() { return {480, 320, 16, 56, 64, 18, 2}; }
  static Metrics compact() { return {320, 240, 8, 42, 40, 16, 1}; }
  static Metrics portrait() { return {320, 480, 12, 56, 60, 18, 2}; }
  static Metrics compactPortrait() { return {240, 320, 8, 42, 44, 16, 1}; }
  static Metrics forRotation(int q) { return q & 1 ? portrait() : wide(); }
  static int panelRotation(int base, int q) { return (base & 4) | ((base + q) & 3); }
  bool vertical() const { return height > width; }
  int messageZoom() const { return vertical() ? 2 : 3; }
  bool small() const { return dataScale == 1; }
  int bodyWidth() const { return width - 2*margin; }
  int keyTop() const { return height - keys; }
  int keyWidth() const { return width/4; }
  int inset() const { return margin/4; }
  Rect action() const {
    int w = vertical() ? (small() ? 64 : 80) : (small() ? 76 : 100);
    return {width-margin-w, small() ? 6 : 8, w, small() ? 30 : 40};
  }
  Rect selector() const {
    Rect r = action();
    r.x -= r.w+12;
    return r;
  }
  static bool hit(Rect r, int x, int y) {
    return x >= r.x-6 && x < r.x+r.w+6 && y >= r.y-6 && y < r.y+r.h+6;
  }
  int wireTop() const { return header + (small() ? 18 : 31); }
  int wireRows() const { return vertical() ? (small() ? 10 : 14) : 7; }
  int wireRow() const { return (keyTop()-wireTop()-2*inset())/(wireRows()+1); }
  int footer() const { return keyTop() - (vertical() ? 2*row+8 : small() ? 22 : 29); }
  int legend(bool air = false) const { return footer() - (vertical() ? (air ? 2 : 3)*row*dataScale+6 : small() ? 21 : 41); }
  int mixLegend() const { return vertical() ? footer()-4*row-5 : small() ? footer()-52 : legend(); }
  Rect plot(bool mix = false, bool air = false) const {
    int top = header + (small() ? 19 : 24);
    return {margin, top, bodyWidth(), (mix ? mixLegend() : legend(air))-top-2};
  }
};
}  // namespace tft480
