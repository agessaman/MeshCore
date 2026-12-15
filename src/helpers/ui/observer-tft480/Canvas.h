#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace tft480 {
using Color = uint16_t;
constexpr Color black = 0x0842, bezel = 0x18E4, face = 0x2946, edge = 0x528B;
constexpr Color white = 0xF79E, muted = 0xAD76, violet = 0x81D3;
constexpr Color green = 0x0754, blue = 0x2E9E, salmon = 0xFBAC;

struct Canvas {
  virtual void box(int x, int y, int w, int h, Color color, int radius = 0) = 0;
  virtual void dot(int x, int y, int r, Color color) = 0;
  virtual void line(int x, int y, int x2, int y2, Color color) = 0;
  virtual void text(int x, int y, Color color, const char* value, int scale = 1) = 0;

  // The device and preview use AsciiFont8x16. Keep network strings inside
  // their own column, including UTF-8 names and embedded control characters.
  void field(int x, int y, int cells, Color color, const char* value, bool right = false) {
    char buf[61];
    int n = 0;
    while (*value && n < cells && n < 60) {
      unsigned char ch = *value++;
      if ((ch & 0xC0) != 0x80) buf[n++] = ch >= 32 && ch <= 126 ? ch : '?';
    }
    if (*value && n) buf[n-1] = '~';
    buf[n] = 0;
    text(x + (right ? (cells-n)*8 : 0), y, color, buf);
  }
};

struct Controls {
  int tab = 0;
  int minutes = 20;
  bool hold = false;
  bool dim = false;
  enum Result { Ignore, Update, Sleep, Wake };

  Result tap(int x, int y, bool awake) {
    if (!awake) return Wake;
    if (x < 0 || x >= 480 || y < 0 || y >= 320) return Ignore;
    if (y >= 256) tab = x / 120;
    else if (y >= 48) return Ignore;
    else if (x >= 408) return Sleep;
    else if (x >= 338) dim = !dim;
    else if (x < 236 || tab == 3) return Ignore;
    else if (tab == 2) hold = !hold;
    else minutes = minutes == 20 ? 60 : 20;
    return Update;
  }

  void cycle() { tab = (tab + 1) % 4; }
};

inline void button(Canvas& c, int x, int w, const char* label, bool active = false) {
  c.box(x, 8, w, 32, active ? salmon : edge, 5);
  c.box(x+1, 9, w-2, 30, active ? 0x6186 : face, 4);
  c.text(x+w/2-strlen(label)*4, 16, white, label);
}

inline void frame(Canvas& c, const Controls& s) {
  static const char* titles[] = {"TRAFFIC", "AIRTIME", "WIRE MONITOR", "STATUS"};
  c.box(0, 0, 480, 320, bezel);
  c.box(5, 4, 470, 249, edge, 6);
  c.box(6, 5, 468, 247, black, 5);
  c.box(7, 6, 466, 39, bezel, 4);
  c.text(18, 9, white, titles[s.tab], 2);
  if (s.tab < 2) button(c, 242, 88, s.minutes == 20 ? "20 MIN >" : "60 MIN >");
  if (s.tab == 2) button(c, 242, 88, s.hold ? "RESUME" : "HOLD II", s.hold);
  button(c, 340, 60, s.dim ? "BRIGHT" : "DIM");
  button(c, 410, 58, "SLEEP");
  c.box(7, 45, 466, 1, violet);
  for (int i = 0; i < 4; i++) {
    int x = 120*i;
    bool on = i == s.tab;
    c.box(x+5, 258, 110, 58, 0, 7);
    c.box(x+8, 259, 104, 52, edge, 6);
    c.box(x+9, 261, 102, 49, face, 5);
    c.box(x+12, 264, 96, 43, on ? 0x2105 : bezel, 4);
    char number[] = {char('1'+i), 0};
    c.text(x+30, 269, on ? white : muted, number, 2);
    c.dot(x+83, 285, 10, on ? 0x50C3 : black);
    c.dot(x+83, 285, 7, on ? 0xF945 : face);
    c.dot(x+81, 283, 3, on ? 0xFD93 : edge);
  }
}
}  // namespace tft480
