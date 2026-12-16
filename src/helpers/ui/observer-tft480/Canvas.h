#pragma once

#include "../Emoji.h"
#include "Metrics.h"
#include "PixelFont.h"
#include "KeySurface.h"
#include "Trace.h"
#include "PacketMix.h"
#include "../DisplayFrameSignature.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace tft480 {
using Color = uint16_t;
constexpr Color rgb(unsigned hex) {
  return Color((((hex >> 16)*31+127)/255 << 11) |
               ((((hex >> 8)&255)*63+127)/255 << 5) | (((hex&255)*31+127)/255));
}
constexpr Color black = rgb(0x030304), bezel = rgb(0x121214), headerBg = rgb(0x100f11);
constexpr Color face = rgb(0x1a191c), edge = rgb(0x72696d), divider = rgb(0x323034);
constexpr Color white = rgb(0xe9dfe0), muted = rgb(0xb2a5aa), soft = rgb(0x91888d);
constexpr Color amber = rgb(0xf0b640);
constexpr Color green = rgb(0x00ce97), blue = rgb(0x40c4d9), salmon = rgb(0xe1665b);

// Channel, endpoint reversals, pen size and start flag fit the original op byte.
enum TraceFlags { ReverseStart = 4, ReverseEnd = 8, NewPath = 64 };

inline Color blend(Color a, Color b, uint8_t coverage) {
  unsigned t = (coverage+4)/8;
  unsigned pairA = (a | (uint32_t(a)<<16)) & 0x07e0f81f;
  unsigned pairB = (b | (uint32_t(b)<<16)) & 0x07e0f81f;
  unsigned pair = (pairA + ((pairB-pairA)*t >> 5)) & 0x07e0f81f;
  return Color(pair | (pair >> 16));
}

// Canvas::text and RenderPlan store one byte per cluster. Printable ASCII
// stays literal and the high bit tags a two-cell emoji index.
#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
inline Emoji::Cluster unpackCell(uint8_t code) {
  return code >= 128 ? Emoji::Cluster{code - 128, '?'} : Emoji::Cluster{-1, char(code)};
}
#endif

inline int fitPacked(char* text, int cells, bool more = false) {
  int width = 0;
  if (cells <= 0) { *text = 0; return 0; }
  while (*text) {
#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
    int advance = unpackCell(*text).cells();
#else
    int advance = 1;
#endif
    // Reserve one cell for '~' only if this isn't the last cluster.
    if (width + advance + (more || text[1]) > cells) {
      *text++ = '~';
      *text = 0;
      return width + 1;
    }
    width += advance;
    ++text;
  }
  return width;
}

// The byte-count form packs an unterminated packet name (including NULs).
// Wire Inspector fits the complete role/name label after assembly.
inline int copyCells(char* out, int cells, const char* text, int bytes = -1) {
#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
  static_assert(Emoji::glyphCount <= 128, "Packed TFT glyph ID exceeds seven bits");
  const char* end = text + (bytes < 0 ? strlen(text) : size_t(bytes));
  int n = 0;
  while (n < cells && text < end) {
    auto cluster = Emoji::next(text, end);
    out[n++] = cluster.id < 0 ? cluster.ascii : char(128 + cluster.id);
  }
  out[n] = 0;
  return fitPacked(out, cells, text < end);
#else
  int n = 0, i = 0;
  while (n < cells && (bytes < 0 ? text[i] != 0 : i < bytes)) {
    uint8_t ch = text[i++];
    if ((ch & 0xc0) != 0x80) out[n++] = ch >= 32 && ch <= 126 ? ch : '?';
  }
  if (bytes < 0 && n && text[i]) out[n-1] = '~';
  out[n] = 0;
  return n;
#endif
}

inline uint32_t fieldSignature(const char* text, uint32_t style) {
  return (DisplayFrameSignature::append(DisplayFrameSignature::INITIAL, text) ^ style)*16777619u;
}

struct Cursor {
  Rect parts[4] = {};  // Guide, then one ring and its leader per channel.
};

struct Canvas {
  bool chrome = true, redrawKeys = true;
  // Called in stable layout order for each dynamic rectangle on a tab.
  virtual bool changed(Rect, uint32_t) { return true; }
  // One guide column, an 18px RX ring and two 12px rings with leaders.
  static constexpr int stripPixels = 210 + 18*18 + (12+14)*12 + (12+28)*12;
  virtual bool cursor(const Cursor&, bool, int) { return true; }
  virtual void backdrop(Rect, bool, int) {}
  // Q4 coordinates retain fractions between tightly spaced samples.
  int phase[3] = {};
  virtual void trace(int x, int y, int x2, int y2, Color col, int flags) {
    int& distance = phase[flags & 3];
    if (flags & NewPath) distance = 0;
    drawStep(*this, x, y, x2, y2, col, flags, distance);
  }
  Metrics metrics = Metrics::wide();
  virtual void box(int x, int y, int w, int h, Color color, int radius = 0) = 0;
  virtual void pixel(int x, int y, Color col, uint8_t coverage) {
    if (coverage >= 128) box(x, y, 1, 1, col);
  }
  virtual void stipple(Rect r, Color col) {
    for (int y = r.y; y < r.y+r.h; ++y)
      for (int x = r.x+((r.x+y)&1); x < r.x+r.w; x += 2)
        pixel(x, y, col, 255);
  }
  virtual void keyBand(int left, int row, int rows) {
    const Rect cap = metrics.keyFace();
    for (int y = row; y < row+rows; ++y)
      for (int x = 0; x < metrics.keyWidth(); ++x)
        pixel(left+x, metrics.keyTop()+y, keySurface(x, y, metrics.keyWidth(), metrics.keys, cap), 255);
  }
  // Endpoints share the trace's Q4 coordinate space and round pen.
  virtual void ring(int x, int y, int radius, int thickness, Color color) {
    int outer = radius+thickness/2, inner = radius-thickness/2;
    for (int j = (y-outer-8)/16; j <= (y+outer+8)/16; ++j) {
      for (int i = (x-outer-8)/16; i <= (x+outer+8)/16; ++i) {
        int dx = i*16+8-x, dy = j*16+8-y;
        int d = dx*dx+dy*dy;
        int edge = (outer+8)*(outer+8)-d;
        if (edge <= 0) continue;
        int hole = (inner+8)*(inner+8)-d;
        int ink = hole <= 0 ? 0 : hole >= 32*inner ? 255 : hole*255/(32*inner);
        pixel(i, j, blend(color, black, ink), edge >= 32*outer ? 255 : edge*255/(32*outer));
      }
    }
  }
  virtual void dot(int x, int y, int r, Color color) = 0;
  virtual void line(int x, int y, int x2, int y2, Color color) = 0;
  virtual void text(int x, int y, Color color, const char* value, int scale = 1) {
    while (*value) {
#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
      auto cluster = unpackCell(*value);
      if (cluster.id >= 0) {
        ++value;
        Emoji::draw(cluster.id, color, [&](int dx, int dy, Color ink) {
          for (int i = 0; i < scale; ++i)
            for (int j = 0; j < scale; ++j)
              pixel(x+dx*scale+j, y+dy*scale+i, ink, 255);
        });
        x += 8*cluster.cells()*scale;
        continue;
      }
#endif
      x = glyph(*value++, x, y, scale, [&](int dx, int dy, int w, int h) {
        for (int i = 0; i < h; ++i)
          for (int j = 0; j < w; ++j) pixel(dx+j, dy+i, color, 255);
      });
    }
  }

  void plainField(int x, int y, int cells, Color color, const char* value, bool right = false) {
    field(x, y, cells, color, value, right, 1, false);
  }

  // All fields use fixed 8 x 16 cells. Keep network strings inside
  // their own column, including UTF-8 names and embedded control characters.
  void field(int x, int y, int cells, Color color, const char* value, bool right = false, int scale = 1, bool track = true, Color bg = black) {
    char buf[61];
    int n = copyCells(buf, cells < 60 ? cells : 60, value);
    Rect bounds = {x, y, cells*8*scale, 16*scale};
    if (track && !changed(bounds, fieldSignature(buf, color))) return;
    if (track && !chrome) box(x, y, bounds.w, bounds.h, bg);
    if (n) text(x + (right ? (cells-n)*8*scale : 0), y, color, buf, scale);
  }
};

struct Controls {
  int tab = 0;
  int minutes = 20;
  bool mix = false, detail = false;
  int inspectX = -1;
  bool tracing() const { return tab == 1 || (tab == 0 && !mix); }
  bool drag(bool down, int x, const Metrics& m) {
    if (inspectX < 0) return false;
    int next = !down || !tracing() ? -1 : x < m.left() ? m.left() : x > m.right() ? m.right() : x;
    if (inspectX == next) return false;
    inspectX = next;
    return true;
  }
  Bucket filter = All;
  bool hold = false;
  // Keep key 3 selected. The list and inspector have different static chrome.
  int wireSlot = -1;
  int wirePage = 0, wirePages = 0;
  bool inspecting() const { return tab == 2 && wireSlot >= 0; }
  static constexpr int inspector = 4;
  int screen() const { return inspecting() ? inspector : tab; }
  static int keyForScreen(int screen) { return screen == inspector ? 2 : screen; }
  bool dim = false;
  enum Hint { None, Bright, Dim, Sleep } hint = None;
  uint32_t hintAt = 0, pressedAt = 0;
  int pressedKey = -1;
  enum Result { Ignore, Update, Wake };

  void show(Hint mode, uint32_t now) {
    inspectX = -1;
    hint = mode;
    hintAt = now;
    dim = mode != Bright;
    pressedKey = -1;
  }

  Result tap(int x, int y, bool awake, const Metrics& m = Metrics::wide(), uint32_t now = 0) {
    pressedKey = -1;
    inspectX = -1;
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
      if (tab != 2) wireSlot = -1;
    } else if (tracing() && x < m.selector().x-6 && y < m.header) {
      detail = !detail;
    } else if (Metrics::hit(m.selector(), x, y)) {
      if (tab == 0) mix = !mix;
      else if (inspecting()) wirePage = wirePage < wirePages ? wirePage+1 : 0;
      else if (tab == 2) filter = Bucket((filter+1) % (All+1));
      else return Ignore;
    } else if (tab != 3 && Metrics::hit(m.action(), x, y)) {
      if (inspecting()) wireSlot = -1;
      else if (tab == 2) hold = !hold;
      else minutes = minutes == 20 ? 60 : 20;
    } else if (tracing() && y >= m.header && y < m.legend()) {
      inspectX = x;
      drag(true, x, m);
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

  // A long press already cleared pressedKey when it showed DIM or SLEEP.
  bool releaseKey() {
    bool back = inspecting() && pressedKey == 2;
    pressedKey = -1;
    if (back) wireSlot = -1;
    return back;
  }

  void cycle() { inspectX = -1; pressedKey = -1; wireSlot = -1; tab = (tab + 1) % 4; }
};

inline void button(Canvas& c, Rect r, const char* label, bool active = false) {
  if (!c.changed(r, fieldSignature(label, active))) return;
  c.box(r.x, r.y, r.w, r.h, active ? muted : edge);
  c.box(r.x+1, r.y+1, r.w-2, r.h-2, active ? rgb(0xc7b9bd) : face);
  c.text(r.x+(r.w-int(strlen(label))*8)/2, r.y+r.h/2-9, active ? headerBg : white, label);
}

enum class Health { Healthy, Degraded, Fault };
enum class Led { Off, Red, Amber };

inline Led statusLed(int tab, Health health, bool blinkOn) {
  if (health == Health::Degraded) return Led::Amber;
  if (health == Health::Fault) return blinkOn ? Led::Red : Led::Off;
  return tab == 3 ? Led::Red : Led::Off;
}

inline void keyLed(Canvas& c, int i, Led light) {
  const auto& m = c.metrics;
  int x = m.lampX(i), y = m.lampY();
  int r = m.small() ? 5 : 7;
  // Slot zero is also the complete, independent fault-blink plan.
  if (i == 3 && !c.changed({x-r, y-r, 2*r+1, 2*r+1}, uint32_t(light))) return;
  bool on = light != Led::Off;
  c.dot(x, y, r-1, on ? black : rgb(0x131317));
  c.dot(x, y, r-2, !on ? rgb(0x222225) : light == Led::Amber ? amber : rgb(0xd34739));
  if (on) c.dot(x-1, y-1, r/4, light == Led::Amber ? rgb(0xffd67c) : rgb(0xe25846));
}

inline void frame(Canvas& c, const Controls& s, Health health = Health::Healthy, bool blinkOn = true) {
  const auto& m = c.metrics;
  if (c.chrome) {
    c.box(0, 0, m.width, m.keyTop(), bezel);
    c.box(1, 1, m.width-2, m.keyTop()-2, rgb(0x272629));
    c.box(2, 2, m.width-4, m.keyTop()-4, black);
    c.box(3, 3, m.width-6, m.header-3, headerBg);
    c.box(3, 3, m.width-6, 1, rgb(0x272428));
  }
  if (c.chrome && c.redrawKeys) {
    for (int i = 0; i < 4; ++i) {
      int x = m.keyWidth()*i;
      c.keyBand(x, 0, m.keys);
      char number[] = {char('1'+i), 0};
      c.text(m.keyLabelX(i), m.lampY()-9, s.tab == i ? white : rgb(0xc8bdc1), number);
      if (i != 3) keyLed(c, i, s.tab == i ? Led::Red : Led::Off);
    }
  }
  keyLed(c, 3, statusLed(s.tab, health, blinkOn));
  static const char* hints[] = {"", "BRIGHT", "DIM", "SLEEP"};
  static const char* titles[] = {"TRAFFIC", "AIRTIME", "WIRE MONITOR", "STATUS"};
  const char* title = titles[s.tab];
  if (s.tab == 0 && s.mix) title = m.vertical() ? "MIX" : "PACKET MIX";
  if (s.tab == 2 && m.vertical()) title = "WIRE";
  if (s.inspecting()) {
    if (s.wirePage) title = m.vertical() ? "BYTES" : "FRAME BYTES";
    else title = m.vertical() ? "PACKET" : "WIRE INSPECT";
  }
  if (s.hint) title = hints[s.hint];
  // Redrawing a title only clears its cell below the top bezel.
  int clearTop = m.small() ? m.titleTop() : 4;
  int titleCells = m.vertical() ? (s.tab == 3 ? 6 : 7) : (s.tab == 3 ? 8 : 12);
  Rect caption = {m.margin, clearTop, titleCells*8*m.dataScale, m.subtitle()-clearTop};
  if (c.changed(caption, DisplayFrameSignature::append(DisplayFrameSignature::INITIAL, title))) {
    if (!c.chrome) c.box(caption.x, caption.y, caption.w, caption.h, headerBg);
    c.text(caption.x, m.titleTop(), white, title, m.dataScale);
  }
  if (s.tab == 0) button(c, m.selector(), s.mix ? "MIX" : "RATE", s.mix);
  if (s.inspecting()) {
    const char* next = !s.wirePage ? "BYTES" : s.wirePage < s.wirePages ? "MORE >" : "SUMMARY";
    button(c, m.selector(), next, s.wirePage != 0);
    button(c, m.action(), "< LIST");
  } else if (s.tab == 2) {
    button(c, m.selector(), abbreviation(s.filter), s.filter != All);
    button(c, m.action(), s.hold ? "RESUME" : "HOLD", s.hold);
  }
  if (s.tab < 2) button(c, m.action(), s.minutes == 20 ? "20 MIN" : "60 MIN");
}
}  // namespace tft480
