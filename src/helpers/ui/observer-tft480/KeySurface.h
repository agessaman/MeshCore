#pragma once
#include "Metrics.h"
#include <stdint.h>

namespace tft480 {
// Recess, beveled surround and molded cap. Synthesize the tile in short bands
// once per tab change. No texture buffer or additional DMA allocation.
inline int rim(int x, int y, int w, int h, int radius) {
  int u = x < w/2 ? x : w-1-x;
  int v = y < h/2 ? y : h-1-y;
  if (u < radius && v < radius) {
    int diagonal = u+v-(radius*3+2)/5;
    if (diagonal < u && diagonal < v) return diagonal;
  }
  return u < v ? u : v;
}

inline uint16_t graphite(int level) {
  return uint16_t((level/8 << 11) | ((level+1)/4 << 5) | ((level+4)/8));
}

inline uint16_t keySurface(int x, int y, int width, int height, const Rect& face) {
  const int outer = rim(x-2, y-2, width-4, height-4, 4);
  if (outer < 0) return graphite(x < 2 || x >= width-2 ? 14 : 7);
  const int side = face.x, top = face.y, w = face.w, h = face.h;
  const int cap = rim(x-side, y-top, w, h, 6);
  // Top-left illumination, falling across the full height of the well.
  const int light = (height-1-y)*20/height;
  // Deterministic fine grain, constant through blinks and incremental updates.
  unsigned noise = (x+1)*337u + (y+3)*131u;
  noise = (noise ^ (noise >> 6))*2654435761u;
  int grain = int(noise >> 28)-7;
  int level;
  if (cap >= 0) {
    grain /= 2;
    if (cap == 0) level = y == top ? 61 : x == side ? 32+light : 5;
    else if (cap == 1) level = y <= top+1 ? 84 : x <= side+1 ? 54 : 19;
    else if (cap == 2) level = 21+light/2;
    else level = 30 - (y-top)*3/h;
  } else if (outer < 2) {
    level = y <= 3 ? 53 : x <= 3 ? 17+light*2 : 9+light/3;
  } else if (cap >= -2) {
    level = y < top || x < side ? 10+light/2 : 5;
  } else {
    int shade = y >= top+h ? 11-(y-top-h) : x >= side+w ? 10-(x-side-w) : 0;
    level = 16+light+(-cap)/2 - (shade > 0 ? shade : 0);
  }
  return graphite(level + (level < 12 ? grain/2 : grain));
}
}  // namespace tft480
