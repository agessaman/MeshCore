#pragma once
#include "Canvas.h"
#include "History.h"

namespace tft480 {
inline void uptime(char* buf, size_t size, uint32_t seconds) {
  snprintf(buf, size, "%luh %02lum", (unsigned long)(seconds / 3600), (unsigned long)(seconds / 60 % 60));
}

inline void segment(Canvas& c, int x, int y, int x2, int y2, Color col, int dash) {
  int dy = y2-y;
  int len = x2-x;
  if (dy > len) len = dy;
  if (-dy > len) len = -dy;
  if (!dash) {
    c.line(x, y, x2, y2, col);
    c.line(x, y+1, x2, y2+1, col);
    c.line(x+1, y, x2+1, y2, col);
    c.line(x-1, y, x2-1, y2, col);
    c.line(x, y-1, x2, y2-1, col);
  } else {
    for (int i = 0; i < len; ++i) {
      int px = x + i*(x2-x)/len, py = y + i*dy/len;
      if ((px + py/3) % (dash*2) < dash) c.box(px, py, 2, 2, col);
    }
  }
}

inline void graph(Canvas& c, const Controls& s, const History& history, uint32_t seconds,
                  const char* node) {
  const bool air = s.tab == 1;
  const int points = s.minutes*4;
  int n = history.size()-1;
  if (n > points) n = points;
  Color colors[] = {green, blue, salmon};
  const char* names[] = {"RX", air ? "TX" : "FWD", "DROP"};
  uint32_t peak = air ? 10 : 5;
  char buf[64];
  for (int i = 0; i < n; ++i) {
    Window v = history.window(i, 4);
    if (air) {
      if (v.rxPermille > peak) peak = v.rxPermille;
      if (v.txPermille > peak) peak = v.txPermille;
    } else {
      if (v.rx > peak) peak = v.rx;
      if (v.fwd > peak) peak = v.fwd;
      if (v.drop > peak) peak = v.drop;
    }
  }
  const auto& m = c.metrics;
  const Rect plot = m.plot();
  const int left = plot.x+2, right = plot.x+plot.w-7;
  const int top = plot.y+6, bottom = plot.y+plot.h-6;
  for (int i = 0; i <= 4; ++i) {
    int y = top+i*(bottom-top)/4, x = left+i*(right-left)/4;
    c.line(left, y, right, y, bezel);
    c.line(x, top, x, bottom, bezel);
  }
  if (air) snprintf(buf, sizeof(buf), "0 - %.1f%%", peak/10.0);
  else snprintf(buf, sizeof(buf), "0 - %lu PKT/MIN", (unsigned long)peak);
  c.text(m.margin, m.header+m.inset(), muted, buf);
  c.text(right-24, m.header+m.inset(), muted, "NOW");
  for (int y = top-3; y <= bottom; y += 8) c.box(right, y, 1, 4, muted);
  if (n <= 0) c.text(m.width/2-92, (top+bottom)/2-8, muted, "COLLECTING FIRST SAMPLE");
  int last[3] = {}, prevX = 0;
  for (int i = n-1; i >= 0; --i) {
    Window v = history.window(i, 4);
    uint32_t values[] = {air ? v.rxPermille : v.rx, air ? v.txPermille : v.fwd, v.drop};
    int x = right - i*(right-left)/points;
    for (int j = 0; j < (air ? 2 : 3); ++j) {
      int y = bottom - values[j]*(bottom-top)/peak;
      if (prevX) segment(c, prevX, last[j], x, y, colors[j], j == 1 ? 5 : j == 2 ? 2 : 0);
      last[j] = y;
    }
    prevX = x;
  }
  Window current = history.window(0, 4);
  for (int j = 0; j < (air ? 2 : 3); ++j) {
    if (n > 0) {
      c.dot(right, last[j], 5, colors[j]);
      c.dot(right, last[j], 2, black);
    }
    int x = m.margin + j*m.bodyWidth()/(air ? 2 : 3);
    c.text(x, m.legend()+8*(m.titleScale-1), colors[j], names[j]);
    if (n <= 0) strcpy(buf, "--");
    else if (air) snprintf(buf, sizeof(buf), "%.1f%%", (j ? current.txPermille : current.rxPermille)/10.0);
    else snprintf(buf, sizeof(buf), "%lu", (unsigned long)(j == 0 ? current.rx : j == 1 ? current.fwd : current.drop));
    c.text(x + (m.small() ? 36 : 46), m.legend(), white, buf, m.titleScale);
  }
  c.box(m.margin, m.footer()-m.inset(), m.bodyWidth(), 1, violet);
  if (air) {
    c.field(m.margin, m.footer(), m.bodyWidth()/8-21, white, node);
    c.text(m.width-m.margin-19*8, m.footer(), muted, "REPEATER / OBSERVER");
  } else {
    char up[20];
    uptime(up, sizeof(up), seconds);
    Window hour = history.window(0, 240);
    snprintf(buf, sizeof(buf), "UP %s", up);
    int col = m.bodyWidth()/3;
    c.field(m.margin, m.footer(), col/8, muted, buf);
    snprintf(buf, sizeof(buf), "PKT/1H %lu", (unsigned long)hour.rx);
    c.field(m.margin+col, m.footer(), col/8, white, buf);
    snprintf(buf, sizeof(buf), "CRC/1H %lu", (unsigned long)hour.crc);
    c.field(m.margin+2*col, m.footer(), col/8, muted, buf, true);
  }
}
}  // namespace tft480
