#pragma once

#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "emoji/Index.h"
#ifdef UI_EMOJI_MONO
#include "emoji/Mono.h"
#endif
#ifdef UI_EMOJI_COLOR
#include "emoji/Color.h"
#endif

namespace Emoji {

inline int lookup(uint32_t cp) {
  int lo = 0, hi = glyphCount;
  while (lo < hi) {
    int mid = (lo + hi) / 2;
    uint32_t value = codepoint(mid);
    if (value < cp) lo = mid + 1;
    else if (value > cp) hi = mid;
    else {
#if defined(UI_EMOJI_COLOR) && !defined(UI_EMOJI_MONO)
      if (!colorGlyph(mid)) return -1;
#endif
      return mid;
    }
  }
  return -1;
}

// Invalid sequences consume one byte so the next valid character survives.
inline uint32_t decode(const char*& p, const char* end) {
  if (p == end) return 0;
  uint8_t lead = *p++;
  if (lead < 0x80) return lead;
  if (lead < 0xc2 || lead > 0xf4) return 0xfffd;
  int extra = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
  if (end - p < extra) return 0xfffd;
  uint32_t cp = lead & (0x3f >> extra);
  for (int i = 0; i < extra; ++i) {
    uint8_t b = p[i];
    if ((b & 0xc0) != 0x80) return 0xfffd;
    cp = (cp << 6) | (b & 0x3f);
  }
  if ((extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
      (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) return 0xfffd;
  p += extra;
  return cp;
}

struct Cluster {
  int id;
  char ascii;
  int cells() const { return id < 0 ? 1 : 2; }
};

inline bool regional(uint32_t cp) { return cp >= 0x1f1e6 && cp <= 0x1f1ff; }

// Call with p < end. Joined emoji use the first base that starts the sequence.
template<bool Glyphs>
inline Cluster nextCluster(const char*& p, const char* end) {
  uint32_t base = decode(p, end);
  bool pair = regional(base);
  bool compound = false;
  while (p < end && (uint8_t)*p >= 0x80) {
    const char* q = p;
    uint32_t cp = decode(q, end);
    if (cp == 0xfe0e || cp == 0xfe0f || (cp >= 0x1f3fb && cp <= 0x1f3ff)) {
      p = q;
    } else if (cp == 0x200d) {
      if (q < end) decode(q, end);
      p = q;
      compound = true;
    } else if (cp == 0x20e3 || (pair && regional(cp))) {
      p = q;
      compound = true;
    } else {
      break;
    }
    pair = false;
  }
  if (base < 128) return {-1, static_cast<char>(!compound && base >= 32 && base <= 126 ? base : '?')};
  return {Glyphs ? lookup(base) : -1, '?'};
}

inline Cluster next(const char*& p, const char* end) {
  return nextCluster<true>(p, end);
}

inline size_t measure(const char* p, const char* end) {
  size_t cells = 0;
  while (p < end) cells += next(p, end).cells();
  return cells;
}

// The prefix ends on a cluster boundary and excludes the trailing dots.
struct Fit {
  const char* end;
  size_t dots;
};

inline Fit truncate(const char* p, const char* end, size_t cells) {
  if (measure(p, end) <= cells) return {end, 0};
  size_t dots = cells < 3 ? cells : 3;
  cells -= dots;
  while (p < end && cells) {
    const char* q = p;
    size_t width = next(q, end).cells();
    if (width > cells) break;
    cells -= width;
    p = q;
  }
  return {p, dots};
}

// Set Advance to zero to measure unsupported emoji as a single question mark.
template<size_t Advance, class CharWidth>
size_t measurePixels(const char* p, const char* end, CharWidth width) {
  size_t pixels = 0;
  while (p < end) {
    Cluster c = nextCluster<(Advance != 0)>(p, end);
    pixels += c.id < 0 ? width(c.ascii) : Advance;
  }
  return pixels;
}

template<size_t Advance, class CharWidth>
Fit truncatePixels(const char* p, const char* end, size_t pixels, CharWidth width) {
  if (measurePixels<Advance>(p, end, width) <= pixels) return {end, 0};
  size_t dot = width('.');
  size_t dots = 0;
  while (dots < 3 && dot && dot <= pixels) {
    pixels -= dot;
    ++dots;
  }
  while (p < end) {
    const char* q = p;
    Cluster c = nextCluster<(Advance != 0)>(q, end);
    size_t step = c.id < 0 ? width(c.ascii) : Advance;
    if (step > pixels) break;
    pixels -= step;
    p = q;
  }
  return {p, dots};
}

// Plot only opaque pixels, using the text color for monochrome glyphs.
template<class Plot>
inline void draw(int id, uint16_t tint, Plot plot) {
  if (id < 0 || id >= glyphCount) return;
#ifdef UI_EMOJI_COLOR
  if (const uint16_t* pixels = colorGlyph(id)) {
    for (int i = 0; i < 256; ++i) {
      if (pixels[i] != 1) plot(i % 16, i / 16, pixels[i]);
    }
    return;
  }
#endif
#ifdef UI_EMOJI_MONO
  const uint16_t* rows = monoGlyph(id);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      if (rows[y] & (1u << x)) plot(x, y, tint);
    }
  }
#endif
}

}  // namespace Emoji
#endif
