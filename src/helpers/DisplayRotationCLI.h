#pragma once

#include "ui/DisplayRotation.h"
#include <stdio.h>
#include <string.h>

namespace DisplayRotationCLI {
inline bool get(const char* config, uint8_t q, char* reply) {
  if (strcmp(config, "display.rotate") == 0) {
    sprintf(reply, "> %d", q);
  } else if (strcmp(config, "display.flip") == 0) {
    strcpy(reply, (q & 2) ? "> on" : "> off");
  } else {
    return false;
  }
  return true;
}

enum class Result { Unhandled, Invalid, Changed };

// Return an empty argument for a missing value and nullptr for another key.
inline const char* argument(const char* config, const char* key) {
  const size_t n = strlen(key);
  if (strncmp(config, key, n) != 0) return nullptr;
  if (!config[n]) return "";
  return config[n] == ' ' ? config + n + 1 : nullptr;
}

inline Result parse(const char* config, uint8_t& q, char* reply) {
  if (const char* value = argument(config, "display.rotate")) {
    if (*value >= '0' && *value <= '3' && !value[1]) {
      q = *value - '0';
      return Result::Changed;
    }
    strcpy(reply, "Error: display.rotate must be 0-3");
    return Result::Invalid;
  }
  if (const char* value = argument(config, "display.flip")) {
    if (strcmp(value, "0") == 0 || strcmp(value, "off") == 0) {
      q &= 1;
    } else if (strcmp(value, "1") == 0 || strcmp(value, "on") == 0) {
      q |= 2;
    } else {
      strcpy(reply, "Error: display.flip must be 0/1 (or off/on)");
      return Result::Invalid;
    }
    return Result::Changed;
  }
  return Result::Unhandled;
}

inline void saved(uint8_t q, uint8_t mask, char* reply) {
  const int degrees = q * 90;
  const int shown = DisplayRotation::effective(q, mask) * 90;
  if (!mask) {
    sprintf(reply, "OK - saved rotation %d (no observer display)", degrees);
  } else if (shown != degrees) {
    sprintf(reply, "OK - saved rotation %d (%s; showing %d)", degrees,
            mask == 1 ? "fixed orientation" : "unsupported rotation", shown);
  } else {
    sprintf(reply, "OK - display rotated %d", degrees);
  }
}
}
