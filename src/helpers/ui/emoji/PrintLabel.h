#pragma once

#include "../Emoji.h"

#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
namespace Emoji {

// The caller selects a fixed-width font and positions the cursor.
template<class Surface>
void printLabel(Surface& surface, const char* text, int budget, int pitch, int height, uint16_t tint) {
  int x = surface.getCursorX();
  int y = surface.getCursorY();
  if (!text || x < 0 || x >= surface.width() || pitch <= 0) return;
  int available = (surface.width() - x) / pitch;
  if (budget < 0 || budget > available) budget = available;
  Fit fit = truncate(text, text + strlen(text), budget);
  while (text < fit.end) {
    Cluster c = next(text, fit.end);
    if (c.id < 0) {
      surface.write(c.ascii);
    } else {
      int side = pitch * 2 < height ? pitch * 2 : height;
      if (side > 16) side = 16;
      int left = x + (pitch * 2 - side) / 2;
      int top = y + (height - side) / 2;
      draw(c.id, tint, [&](int dx, int dy, uint16_t color) {
        surface.drawPixel(left + dx * side / 16, top + dy * side / 16, color);
      });
      surface.setCursor(x + pitch * 2, y);
    }
    x += pitch * c.cells();
  }
  for (size_t i = 0; i < fit.dots; ++i) surface.write('.');
}

}  // namespace Emoji
#endif
