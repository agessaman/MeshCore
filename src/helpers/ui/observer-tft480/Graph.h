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
  for (int i = 0; i <= 4; ++i) {
    c.line(18, 76+i*25, 456, 76+i*25, bezel);
    c.line(18+i*109, 76, 18+i*109, 176, bezel);
  }
  if (air) snprintf(buf, sizeof(buf), "0 - %.1f%%", peak/10.0);
  else snprintf(buf, sizeof(buf), "0 - %lu PKT/MIN", (unsigned long)peak);
  c.text(18, 52, muted, buf);
  c.text(428, 52, muted, "NOW");
  for (int y = 72; y <= 176; y += 8) c.box(456, y, 1, 4, muted);
  if (n <= 0) c.text(152, 118, muted, "COLLECTING FIRST SAMPLE");
  int last[3] = {}, prevX = 0;
  for (int i = n-1; i >= 0; --i) {
    Window v = history.window(i, 4);
    uint32_t values[] = {air ? v.rxPermille : v.rx, air ? v.txPermille : v.fwd, v.drop};
    int x = 456 - i*438/points;
    for (int j = 0; j < (air ? 2 : 3); ++j) {
      int y = 176 - values[j]*100/peak;
      if (prevX) segment(c, prevX, last[j], x, y, colors[j], j == 1 ? 5 : j == 2 ? 2 : 0);
      last[j] = y;
    }
    prevX = x;
  }
  Window current = history.window(0, 4);
  for (int j = 0; j < (air ? 2 : 3); ++j) {
    if (n > 0) {
      c.dot(456, last[j], 5, colors[j]);
      c.dot(456, last[j], 2, black);
    }
    int x = 18 + j*(air ? 224 : 150);
    c.text(x, 195, colors[j], names[j]);
    if (n <= 0) strcpy(buf, "--");
    else if (air) snprintf(buf, sizeof(buf), "%.1f%%", (j ? current.txPermille : current.rxPermille)/10.0);
    else snprintf(buf, sizeof(buf), "%lu", (unsigned long)(j == 0 ? current.rx : j == 1 ? current.fwd : current.drop));
    c.text(x + 46, 186, white, buf, 2);
  }
  c.box(16, 219, 448, 1, violet);
  if (air) {
    c.field(18, 227, 32, white, node);
    c.text(308, 227, muted, "REPEATER / OBSERVER");
  } else {
    char up[20];
    uptime(up, sizeof(up), seconds);
    Window hour = history.window(0, 240);
    snprintf(buf, sizeof(buf), "UP %s", up);
    c.field(18, 227, 17, muted, buf);
    snprintf(buf, sizeof(buf), "PKT/1H %lu", (unsigned long)hour.rx);
    c.field(170, 227, 18, white, buf);
    snprintf(buf, sizeof(buf), "CRC/1H %lu", (unsigned long)hour.crc);
    c.field(320, 227, 18, muted, buf, true);
  }
}
}  // namespace tft480
