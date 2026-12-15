#pragma once

#include "DisplayDriver.h"

namespace DisplayRotation {
inline uint8_t effective(uint8_t requested, uint8_t supported) {
  if (requested > 3) return 0;
  if (supported & (1 << requested)) return requested;
  return (supported & (1 << 2)) ? requested & 2 : 0;
}

// Consume a preference change only once, even if it maps to the same layout.
class State {
  uint8_t seen = 0xff;
public:
  bool apply(DisplayDriver& display, uint8_t requested, uint8_t& applied) {
    if (requested == seen) return false;
    seen = requested;
    applied = effective(requested, display.supportedQuarterTurns());
    if (!display.setQuarterTurns(applied)) {
      applied = 0;
      display.setQuarterTurns(0);
    }
    display.forceFullRefresh();
    return true;
  }
};
}
