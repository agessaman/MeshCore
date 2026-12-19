#pragma once

#include <string.h>

namespace CompanionConsole {
enum class Line { Pending, Ready, Invalid };

template <size_t N, class Port>
Line read(Port& port, char (&command)[N], bool& invalid, bool echo) {
  size_t len = strlen(command);
  while (port.available()) {
    int c = port.read();
    if (c < 0) break;
    if (echo) port.print((char)c);
    if (c == '\r' || c == '\n') {
      if (invalid) {
        command[0] = 0;
        invalid = false;
        return Line::Invalid;
      }
      if (len) return Line::Ready;
    } else if (!c || len >= N - 1) {
      invalid = true;
    } else if (!invalid) {
      command[len++] = (char)c;
      command[len] = 0;
    }
  }
  return Line::Pending;
}

inline bool validFrame(const char* text, size_t length) {
  return length && !memchr(text, 0, length - 1);
}
}
