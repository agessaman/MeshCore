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
constexpr Color white = 0xF79E, muted = 0xAD76, divider = 0x132C;
constexpr Color amber = 0xFDC6;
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
  virtual void stipple(Rect r, Color col) {
    for (int y = r.y; y < r.y+r.h; ++y)
      for (int x = r.x; x < r.x+r.w; ++x)
        box(x, y, 1, 1, (x+y)%2 ? col : black);
  }
  virtual void dot(int x, int y, int r, Color color) = 0;
  virtual void line(int x, int y, int x2, int y2, Color color) = 0;
  virtual void text(int x, int y, Color color, const char* value, int scale = 1) = 0;

  void plainField(int x, int y, int cells, Color color, const char* value, bool right = false) {
    field(x, y, cells, color, value, right, 1, false);
  }

  // The device and preview use AsciiFont8x16. Keep network strings inside
  // their own column, including UTF-8 names and embedded control characters.
  void field(int x, int y, int cells, Color color, const char* value, bool right = false, int scale = 1, bool track = true, Color bg = black) {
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
    if (track && !chrome) box(x, y, bounds.w, bounds.h, bg);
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
  enum Hint { None, Bright, Dim, Sleep } hint = None;
  uint32_t hintAt = 0, pressedAt = 0;
  int pressedKey = -1;
  enum Result { Ignore, Update, Wake };

  void show(Hint mode, uint32_t now) {
    hint = mode;
    hintAt = now;
    dim = mode != Bright;
    pressedKey = -1;
  }

  Result tap(int x, int y, bool awake, const Metrics& m = Metrics::wide(), uint32_t now = 0) {
    pressedKey = -1;
    if (!awake || hint == Sleep) {
      show(Bright, now);
      return Wake;
    }
    if (x < 0 || x >= m.width || y < 0 || y >= m.height) return Ignore;
    if (y >= m.keyTop()) {
      if (tab == x / m.keyWidth()) {
        pressedKey = tab;
        pressedAt = now;
      }
      tab = x / m.keyWidth();
    } else if (Metrics::hit(m.selector(), x, y)) {
      if (tab == 0) mix = !mix;
      else if (tab == 2) filter = Bucket((filter+1) % (All+1));
      else return Ignore;
    } else if (tab != 3 && Metrics::hit(m.action(), x, y)) {
      if (tab == 2) hold = !hold;
      else minutes = minutes == 20 ? 60 : 20;
    } else return Ignore;
    return Update;
  }

  bool held(uint32_t now, bool down, int x, int y, const Metrics& m) {
    if (!down || x < 0 || x >= m.width || y < m.keyTop() || x/m.keyWidth() != tab)
      pressedKey = -1;
    if (pressedKey != tab || now-pressedAt < 800) return false;
    show(dim ? Sleep : Dim, now);
    return true;
  }

  void cycle() { pressedKey = -1; tab = (tab + 1) % 4; }
};

inline void button(Canvas& c, Rect r, const char* label, bool active = false) {
  if (!c.changed(r, DisplayFrameSignature::append(active, label))) return;
  c.box(r.x, r.y, r.w, r.h, active ? salmon : edge, 4);
  c.box(r.x+1, r.y+1, r.w-2, r.h-2, active ? 0x6186 : face, 3);
  c.text(r.x+(r.w-int(strlen(label))*8)/2, r.y+r.h/2-7, white, label);
}

enum class Health { Healthy, Degraded, Fault };
enum class Led { Off, Red, Amber };

inline Led statusLed(int tab, Health health, bool blinkOn) {
  if (health == Health::Degraded) return Led::Amber;
  if (health == Health::Fault) return blinkOn ? Led::Red : Led::Off;
  return tab == 3 ? Led::Red : Led::Off;
}

// Number and LED sit as a pair centered on the keycap, as in the reference panel.
inline int keyCenter(const Metrics& m, int i) { return m.keyWidth()*i + m.keyWidth()/2; }
inline int keyPairOffset(const Metrics& m) { return m.keyWidth()/6; }

inline void keyLed(Canvas& c, int i, Led light) {
  const auto& m = c.metrics;
  int x = keyCenter(m, i) + keyPairOffset(m);
  int y = m.keyTop()+m.inset()+(m.keys-3*m.inset())/2;
  int r = m.small() ? 5 : 7;
  // First signature on every tab, so a blink can replay this widget alone.
  if (i == 3 && !c.changed({x-r, y-r, 2*r+1, 2*r+1}, uint32_t(light))) return;
  bool on = light != Led::Off;
  c.dot(x, y, r, on ? (light == Led::Red ? 0x50C3 : 0x6200) : black);
  c.dot(x, y, r-2, on ? (light == Led::Red ? 0xF945 : amber) : face);
  c.dot(x-1, y-1, r/3, on ? 0xFD93 : edge);
}

inline void frame(Canvas& c, const Controls& s, Health health = Health::Healthy, bool blinkOn = true) {
  const auto& m = c.metrics;
  static const char* titles[] = {"TRAFFIC", "AIRTIME", "WIRE MONITOR", "STATUS"};
  int pad = m.inset();
  if (c.chrome) {
    c.box(0, 0, m.width, m.height, bezel);
    c.box(pad, pad, m.width-2*pad, m.keyTop()-2*pad, edge, 5);
    c.box(pad+1, pad+1, m.width-2*pad-2, m.keyTop()-2*pad-2, black, 4);
    c.box(pad+2, pad+2, m.width-2*pad-4, m.header-pad-2, bezel, 3);
    c.box(pad+2, m.header-1, m.width-2*pad-4, 1, divider);
  }
  if (c.chrome) for (int i = 0; i < 4; i++) {
    int x = m.keyWidth()*i + pad, y = m.keyTop()+pad;
    int w = m.keyWidth()-2*pad, h = m.keys-2*pad;
    bool on = i == s.tab;
    c.box(x, y, w, h, 0, 6);
    c.box(x+2, y+1, w-4, h-pad-2, edge, 5);
    c.box(x+3, y+3, w-6, h-pad-5, face, 4);
    c.box(x+6, y+5, w-12, h-pad-10, on ? 0x2105 : bezel, 3);
    char number[] = {char('1'+i), 0};
    int mid = y+(h-pad)/2;
    c.text(keyCenter(m, i)-keyPairOffset(m)-4*m.dataScale, mid-7*m.dataScale, on ? white : muted, number, m.dataScale);
    if (i != 3) keyLed(c, i, on ? Led::Red : Led::Off);
  }
  keyLed(c, 3, statusLed(s.tab, health, blinkOn));
  static const char* hints[] = {"", "BRIGHT", "DIM", "SLEEP"};
  const char* title = s.hint ? hints[s.hint] : m.vertical() && s.tab == 2 ? "WIRE" : titles[s.tab];
  Rect caption = {m.margin, m.header/2-7, s.tab == 3 ? 60 : m.vertical() ? 70 : 120, 16};
  if (c.changed(caption, s.hint)) {
    if (!c.chrome) c.box(caption.x, caption.y, caption.w, caption.h, bezel);
    for (int i = 0; title[i]; ++i) {
      char letter[] = {title[i], 0};
      c.text(caption.x+i*10, caption.y, s.hint ? white : muted, letter);
    }
  }
  if (s.tab == 0) button(c, m.selector(), s.mix ? "MIX" : "TOTAL");
  if (s.tab == 2) button(c, m.selector(), abbreviation(s.filter), s.filter != All);
  if (s.tab < 2) button(c, m.action(), s.minutes == 20 ? "WIN 20M" : "WIN 60M");
  if (s.tab == 2) button(c, m.action(), s.hold ? "RESUME" : "HOLD", s.hold);
}
}  // namespace tft480
