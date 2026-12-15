#pragma once

namespace tft480 {
struct Rect { int x, y, w, h; };

// All profiles use the same 8x16 cell. Reflow columns and reduce
// decoration on the smaller display so text stays at native resolution.
struct Metrics {
  int width, height, margin, header, keys, row, dataScale;
  static Metrics wide() { return {480, 320, 16, 52, 64, 18, 2}; }
  static Metrics compact() { return {320, 240, 8, 42, 40, 16, 1}; }
  static Metrics portrait() { return {320, 480, 12, 52, 60, 18, 2}; }
  static Metrics compactPortrait() { return {240, 320, 8, 42, 44, 16, 1}; }
  static Metrics forRotation(int q) { return q & 1 ? portrait() : wide(); }
  static int panelRotation(int base, int q) { return (base & 4) | ((base + q) & 3); }
  bool vertical() const { return height > width; }
  int messageZoom() const { return vertical() ? 2 : 3; }
  bool small() const { return dataScale == 1; }
  int bodyWidth() const { return width - 2*margin; }
  int bodyRight() const { return width - margin; }
  int subtitle() const { return small() ? 21 : 32; }
  int titleTop() const { return subtitle() - 16*dataScale; }
  int keyTop() const { return height - keys; }
  int keyWidth() const { return width/4; }
  int inset() const { return margin/4; }
  Rect action() const {
    int w = vertical() ? (small() ? 64 : 80) : (small() ? 76 : 100);
    return {bodyRight()-w, 8, w, small() ? 30 : 40};
  }
  Rect selector() const {
    Rect r = action();
    r.x -= r.w+12;
    return r;
  }
  static bool hit(Rect r, int x, int y) {
    return x >= r.x-6 && x < r.x+r.w+6 && y >= r.y-6 && y < r.y+r.h+6;
  }
  // Data columns sit on the same eight-pixel pitch as the glyphs. The
  // numeric columns use right edges so signed values don't move the units.
  int wireAction() const { return margin+(small() ? 80 : 96); }
  int wirePayload() const { return margin+(small() ? 112 : 152); }
  int wireSnrEnd() const { return small() ? 240 : 312; }
  int wireRssiEnd() const { return small() ? 288 : 400; }
  int wireTop() const { return small() ? 60 : 79; }
  int wireRows() const { return vertical() ? (small() ? 10 : 14) : 7; }
  int wireRow() const {
    return vertical() ? (keyTop()-wireTop()-2*inset())/wireRows() : small() ? 19 : 24;
  }
  int footer() const { return vertical() ? keyTop()-2*row-8 : small() ? 178 : 233; }
  // Portrait has one plot and one legend well. Divide the same space into
  // three full-width readings or four rows of two categories each.
  int portraitLegendHeight() const { return small() ? 4*row : 3*row*dataScale; }
  int legend() const { return vertical() ? footer()-portraitLegendHeight()-6 : small() ? 156 : 195; }
  int mixLegend() const { return vertical() ? legend() : small() ? 126 : 191; }
  int traceMid(int i) const {
    if (!vertical()) return legend()+9*dataScale;
    return legend()+((2*i+1)*portraitLegendHeight()+3)/6;
  }
  int mixTop(int i) const {
    if (!vertical()) return mixLegend()+i*row;
    return legend()+i*portraitLegendHeight()/4+(portraitLegendHeight()/4-16)/2;
  }
  int legendLabelOffset() const { return small() ? (vertical() ? 12 : 16) : 28; }
  int legendSwatchWidth() const { return small() ? (vertical() ? 8 : 10) : 20; }
  // An equal gutter on either side of the plot accommodates the end rings.
  int left() const { return margin + (small() ? 6 : 8); }
  int right() const { return width - left(); }
  // Equal groups anchored to both edges. Each gap is shared by two groups.
  struct Columns {
    int x, pitch, span;
    int start(int i) const { return x + pitch*i; }
    int end(int i) const { return start(i) + span; }
  };
  Columns columns(int count, int gap) const {
    int pitch = (bodyWidth()+gap)/count;
    return {margin, pitch, pitch-gap};
  }
  Columns legends(int series) const {
    return columns(series, small() ? (series == 2 ? 16 : 8) : 32);
  }
  int mixColumns() const { return vertical() ? 2 : small() ? 3 : 4; }
  Columns mixGroups() const { return columns(mixColumns(), 8); }
  int statusColumn() const { return small() ? 120 : 184; }
  int top() const { return header + (small() ? 6 : 10); }
  int bottom(bool mix) const {
    if (vertical()) return legend()-(small() ? 7 : 9);
    return small() ? (mix ? 120 : 149) : 186;
  }
  Rect plot(bool mix = false) const {
    return {margin/2, header, width-margin, (mix ? mixLegend() : legend())-header};
  }
  Rect keyFace() const {
    int side = vertical() ? (small() ? 8 : 10) : (small() ? 10 : 18);
    return {side, small() ? 7 : 13, keyWidth()-2*side, small() ? 25 : 35};
  }
  int keyLabelX(int i) const {
    return keyWidth()*i + (vertical() ? keyWidth()/2-(small() ? 12 : 16)-4 : small() ? 19 : 31);
  }
  int lampX(int i) const {
    return keyWidth()*i + (vertical() ? keyWidth()/2+(small() ? 12 : 16) : small() ? 56 : 85);
  }
  int lampY() const { return keyTop() + keyFace().y + keyFace().h/2; }
};
}  // namespace tft480
