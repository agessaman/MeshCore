#pragma once

#include "Metrics.h"
#include "PacketMix.h"
#include "../DisplayFrameSignature.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace tft480 {
using Color = uint16_t;
constexpr Color black = 0x0842, bezel = 0x18E4, face = 0x2946, edge = 0x528B;
constexpr Color white = 0xF79E, muted = 0xAD76, violet = 0x81D3;
constexpr Color green = 0x0754, blue = 0x2E9E, salmon = 0xFBAC;

struct Canvas;
inline void segment(Canvas&, int, int, int, int, Color, int);

struct Canvas {
  bool chrome = true;
  // Called in stable layout order for each dynamic rectangle on a tab.
  virtual bool changed(Rect, uint32_t) { return true; }
  virtual void trace(int x, int y, int x2, int y2, Color col, int dash) {
    segment(*this, x, y, x2, y2, col, dash);
  }
  Metrics metrics = Metrics::wide();
  virtual void box(int x, int y, int w, int h, Color color, int radius = 0) = 0;
  virtual void dot(int x, int y, int r, Color color) = 0;
  virtual void line(int x, int y, int x2, int y2, Color color) = 0;
  virtual void title(int x, int baseline, const char* value, bool small) = 0;
  virtual void text(int x, int y, Color color, const char* value, int scale = 1) = 0;

  void plainField(int x, int y, int cells, Color color, const char* value, bool right = false) {
    field(x, y, cells, color, value, right, 1, false);
  }

  // The device and preview use AsciiFont8x16. Keep network strings inside
  // their own column, including UTF-8 names and embedded control characters.
  void field(int x, int y, int cells, Color color, const char* value, bool right = false, int scale = 1, bool track = true) {
    char buf[61];
    int n = 0;
    while (*value && n < cells && n < 60) {
      unsigned char ch = *value++;
      if ((ch & 0xC0) != 0x80) buf[n++] = ch >= 32 && ch <= 126 ? ch : '?';
    }
    if (*value && n) buf[n-1] = '~';
    buf[n] = 0;
    Rect bounds = {x, y, cells*8*scale, 16*scale};
    if (track && !changed(bounds, DisplayFrameSignature::append(color, buf))) return;
    if (track && !chrome) box(x, y, bounds.w, bounds.h, black);
    if (n) text(x + (right ? (cells-n)*8*scale : 0), y, color, buf, scale);
  }
};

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

struct Controls {
  int tab = 0;
  int minutes = 20;
  bool mix = false;
  Bucket filter = All;
  bool hold = false;
  bool dim = false;
  enum Result { Ignore, Update, Sleep, Wake };

  Result tap(int x, int y, bool awake, const Metrics& m = Metrics::wide()) {
    if (!awake) return Wake;
    if (x < 0 || x >= m.width || y < 0 || y >= m.height) return Ignore;
    if (y >= m.keyTop()) tab = x / m.keyWidth();
    else if (y >= m.header) return Ignore;
    else if (x >= m.sleepX()) return Sleep;
    else if (x >= m.dimX()) dim = !dim;
    else if (tab == 3 || x < m.selectorX(tab)) return Ignore;
    else if (x < m.actionX(tab)) {
      if (tab == 0) mix = !mix;
      else if (tab == 2) filter = Bucket((filter+1) % (All+1));
      else return Ignore;
    } else if (tab == 2) hold = !hold;
    else minutes = minutes == 20 ? 60 : 20;
    return Update;
  }

  void cycle() { tab = (tab + 1) % 4; }
};

inline void button(Canvas& c, int x, int end, const char* label, bool active = false) {
  const auto& m = c.metrics;
  int pad = m.inset();
  int w = end-x-2*pad, h = m.header-4*pad;
  x += pad;
  if (x < m.sleepX() && !c.changed({x, 2*pad, w, h}, DisplayFrameSignature::append(active, label))) return;
  c.box(x, 2*pad, w, h, active ? salmon : edge, 4);
  c.box(x+1, 2*pad+1, w-2, h-2, active ? 0x6186 : face, 3);
  c.text(x+(w-int(strlen(label))*8)/2, m.header/2-7, white, label);
}

inline void frame(Canvas& c, const Controls& s) {
  const auto& m = c.metrics;
  static const char* titles[] = {"TRAFFIC", "AIRTIME", "WIRE MONITOR", "STATUS"};
  int pad = m.inset();
  if (c.chrome) {
    c.box(0, 0, m.width, m.height, bezel);
    c.box(pad, pad, m.width-2*pad, m.keyTop()-2*pad, edge, 5);
    c.box(pad+1, pad+1, m.width-2*pad-2, m.keyTop()-2*pad-2, black, 4);
    c.box(pad+2, pad+2, m.width-2*pad-4, m.header-pad-2, bezel, 3);
    // FreeSansBold capitals span -17..0 (12 pt) or -12..0 (9 pt)
    // relative to baseline. Ascii8x16 capitals occupy rows 2..11.
    c.title(m.margin, m.header/2 + (m.small() ? 6 : 8),
            m.small() && s.tab == 2 ? "WIRE" : titles[s.tab], m.small());
  }
  if (s.tab == 0) button(c, m.selectorX(0), m.actionX(0), s.mix ? "MIX" : "TOTAL");
  if (s.tab == 2) button(c, m.selectorX(2), m.actionX(2), abbreviation(s.filter), s.filter != All);
  if (s.tab < 2) button(c, m.actionX(s.tab), m.dimX(), m.small() ?
      (s.minutes == 20 ? "20M" : "60M") : (s.minutes == 20 ? "20 MIN >" : "60 MIN >"));
  if (s.tab == 2) button(c, m.actionX(2), m.dimX(), s.hold ? (m.small() ? "RUN" : "RESUME") : "HOLD", s.hold);
  button(c, m.dimX(), m.sleepX(), s.dim ? (m.small() ? "LIGHT" : "BRIGHT") : "DIM");
  if (!c.chrome) return;
  button(c, m.sleepX(), m.width-pad-2, "SLEEP");
  c.box(pad+2, m.header-1, m.width-2*pad-4, 1, violet);
  for (int i = 0; i < 4; i++) {
    int x = m.keyWidth()*i + pad, y = m.keyTop()+pad;
    int w = m.keyWidth()-2*pad, h = m.keys-2*pad;
    bool on = i == s.tab;
    c.box(x, y, w, h, 0, 6);
    c.box(x+2, y+1, w-4, h-pad-2, edge, 5);
    c.box(x+3, y+3, w-6, h-pad-5, face, 4);
    c.box(x+6, y+5, w-12, h-pad-10, on ? 0x2105 : bezel, 3);
    char number[] = {char('1'+i), 0};
    int mid = y+(h-pad)/2;
    c.text(x+6+(w-12)/4-4*m.titleScale, mid-7*m.titleScale, on ? white : muted, number, m.titleScale);
    int led = x+6+3*(w-12)/4, radius = h/6;
    c.dot(led, mid, radius, on ? 0x50C3 : black);
    c.dot(led, mid, radius-2, on ? 0xF945 : face);
    c.dot(led-1, mid-1, radius/3, on ? 0xFD93 : edge);
  }
}
}  // namespace tft480
