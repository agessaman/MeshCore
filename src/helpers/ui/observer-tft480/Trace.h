#pragma once
#include <stdint.h>
#include <string.h>

namespace tft480 {
namespace trace_detail {

// Input positions are Q4 pixel-edge coordinates. Coverage uses pixel centers.
// Every step is monotone in y, so six rows suffice for a four-pixel round pen.
// Combine the overlapping footprints before blending into the PSRAM sprite.
template<class Surface>
class Stroke {
  Surface& out;
  const uint16_t color;
  const int left, direction, radius, coverageScale, on, period;
  int top, first = 0;
  static constexpr int rows = 6, width = 32;  // max pitch 23 + cap at both ends
  uint8_t ink[rows][width] = {};

  void flush() {
    uint8_t* row = ink[first];
    for (int i = 0; i < width; ++i)
      if (row[i]) out.pixel(left+i, direction*top, color, row[i]);
    memset(row, 0, width);
    if (++first == rows) first = 0;
    ++top;
  }

  // A one-pixel coverage ramp in squared distance about the pen edge.
  void stamp(int x, int y) {
    int outer = radius + 8, inner = radius - 8;
    int xStart = (x-outer+8) >> 4, xEnd = (x+outer-8) >> 4;
    int yStart = (y-outer+8) >> 4, yEnd = (y+outer-8) >> 4;
    int low = direction > 0 ? yStart : -yEnd;
    int high = direction > 0 ? yEnd : -yStart;
    while (top < low) flush();
    for (int v = low; v <= high; ++v) {
      int dy = (direction*v)*16+8-y;
      uint8_t* row = ink[(first+v-top)%rows];
      for (int u = xStart; u <= xEnd; ++u) {
        int dx = u*16+8-x;
        int d = dx*dx+dy*dy;
        if (d >= outer*outer) continue;
        int coverage = d <= inner*inner ? 255 : ((outer*outer-d)*coverageScale >> 8);
        if (coverage > row[u-left]) row[u-left] = uint8_t(coverage);
      }
    }
  }

  // Length of a short chord, Q4 in, Q8 out. Axis-aligned runs are exact.
  static int length(int dx, int dy) {
    if (!dx) return (dy < 0 ? -dy : dy)*16;
    if (!dy) return dx*16;
    unsigned value = (dx*dx+dy*dy)*256u;
    unsigned root = 0;
    for (unsigned bit = 1u << 28; bit; bit >>= 2) {
      if (value >= root+bit) {
        value -= root+bit;
        root = (root >> 1)+bit;
      } else root >>= 1;
    }
    return root + (value > root);
  }

  int px, py;
  int& phase;

public:
  Stroke(Surface& surface, int x, int y, int sign, uint16_t rgb, int r, int style, int& distance)
      : out(surface), color(rgb), left((x >> 4)-3), direction(sign), radius(r),
        coverageScale((255*256)/(32*r)), on(style == 1 ? 4*r*16 : r*16),
        period(style == 1 ? 7*r*16 : style == 2 ? (21*r*16+2)/5 : 0),
        top(sign*(y >> 4)-3), px(x), py(y), phase(distance) {
    if (phase < 0 || phase >= period) phase = 0;
  }

  void lineTo(int x, int y) {
    int dx = x-px, dy = y-py;
    int len = length(dx,dy);
    if (!len) return;
    // Bound the spacing to half a pixel, and always land exactly at dash
    // boundaries. Gaps cost one advance regardless of their length.
    int at = 0;
    while (at < len) {
      bool draw = !period || phase < on;
      int step = len-at;
      if (period) {
        int until = (draw ? on : period)-phase;
        if (until < step) step = until;
      }
      if (draw) {
        if (step > 128) step = 128;
        if (!at || (period && !phase)) stamp(px+dx*at/len, py+dy*at/len);
        stamp(px+dx*(at+step)/len, py+dy*(at+step)/len);
      }
      at += step;
      if (period) {
        phase += step;
        if (phase == period) phase = 0;
      }
    }
    px = x;
    py = y;
  }
  void finish() { for (int i = 0; i < rows; ++i) flush(); }
};
}  // namespace trace_detail

// One command per step, including both shoulders. Bits 0..1 select solid,
// dash or dot. Bits 2/3 extend isolated extrema to the bin center. Bits 4..5
// select 4, 3.2, 2.6 or 2 px. Each trace owns its Q8 phase, reset at the start.
template<class Surface>
inline void drawStep(Surface& c, int x0, int y0, int x1, int y1, uint16_t color, unsigned flags, int& phase) {
  if (x1 <= x0 || x1-x0 > 23*16) return;
  static constexpr int radii[] = {32,26,21,16};
  int sign = y1 < y0 ? -1 : 1;
  trace_detail::Stroke<Surface> pen(c, x0,y0,sign,color,radii[(flags>>4)&3],flags&3,phase);
  int mid = (x0+x1)/2;
  int r = sign*(y1-y0)/2;
  if (r > mid-x0) r = mid-x0;
  if (r) {
    int a = flags&4 ? mid-x0 : r;
    int b = flags&8 ? x1-mid : r;
    // sin(i*pi/16) in Q10. Eight chords approximate a quarter-circle
    // within 0.06 px at the largest radius. Shallow crests compress in y.
    static constexpr int sine[] = {0,200,392,569,724,851,946,1004,1024};
    auto span = [](int radius, int i) { return (radius*sine[i]+512) >> 10; };
    pen.lineTo(mid-a,y0);
    for (int i = 1; i <= 8; ++i)
      pen.lineTo(mid-a+span(a,i),y0+sign*(r-span(r,8-i)));
    pen.lineTo(mid,y1-sign*r);
    for (int i = 1; i <= 8; ++i)
      pen.lineTo(mid+b-span(b,8-i),y1-sign*(r-span(r,i)));
  }
  pen.lineTo(x1,y1);
  pen.finish();
}
}  // namespace tft480
