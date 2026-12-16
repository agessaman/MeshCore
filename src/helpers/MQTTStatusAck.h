#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Passive, one sample in flight per slot. The bridge serializes these short
// transitions with the SDK callback, never holding its lock across publish().
class MQTTStatusAck {
 public:
  static constexpr uint32_t timeoutMs = 60000;

  void resetSession() {
    pending = early = 0;
    arming = known = false;
  }

  void tick(uint32_t now) {
    if (pending && now - sent >= timeoutMs) {
      pending = 0;
      ++timeouts;
    }
  }

  // Only the bridge task publishes. A second status must not postpone an
  // outstanding deadline. The client's callback can run before enqueue returns.
  void begin(uint32_t now) {
    tick(now);
    arming = !pending;
    early = 0;
  }

  void finish(int id, uint32_t now) {
    if (!arming) return;  // includes a disconnect during enqueue
    arming = false;
    if (id <= 0) return;
    if (id == early) {
      known = true;
      last = earlyAt;
    } else {
      pending = id;
      sent = now;
    }
  }

  void acknowledged(int id, uint32_t now) {
    if (id <= 0) return;
    if (arming) {
      early = id;
      earlyAt = now;
    } else if (pending == id) {
      tick(now);
      pending = 0;
      known = true;
      last = now;
    }
  }

  // Append whole fields only, after existing errors and packet filters.
  void append(char* buf, size_t size, uint32_t now, bool enabled) const {
    // A reflected "NN|" prefix can consume three bytes of the 160-byte
    // CLI budget. Never displace existing fields to make room for ours.
    if (size > 157) size = 157;
    size_t used = strlen(buf);
    char field[24];
    auto add = [&](int len) {
      if (len > 0 && (size_t)len < sizeof(field) && used + len < size) {
        memcpy(buf + used, field, len + 1);
        used += len;
      }
    };
    if (enabled && known)
      add(snprintf(field, sizeof(field), ", ack:%lus", (unsigned long)((now - last) / 1000)));
    if (timeouts)
      add(snprintf(field, sizeof(field), ", ato:%lu", (unsigned long)timeouts));
  }

 private:
  int pending = 0, early = 0;
  uint32_t sent = 0, last = 0, earlyAt = 0, timeouts = 0;
  bool arming = false, known = false;
};
