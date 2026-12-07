#pragma once

#include <string.h>

#include "NtpDiagPolicy.h"

namespace LinkPingPolicy {

constexpr unsigned kEchoCount = 3;

enum class TargetKind { Gateway, IPv4, Hostname };

struct Target {
  TargetKind kind;
  const char* name;
  uint8_t octets[4];
};

inline Target parseTarget(const char* input) {
  while (*input == ' ') ++input;
  if (*input == '\0' ||
      ((input[0] == 'g' || input[0] == 'G') &&
       (input[1] == 'w' || input[1] == 'W') && input[2] == '\0')) {
    return {TargetKind::Gateway, nullptr, {}};
  }

  Target literal{TargetKind::IPv4, nullptr, {}};
  const char* cursor = input;
  for (unsigned i = 0; i < 4; ++i) {
    unsigned value = 0;
    unsigned digits = 0;
    while (*cursor >= '0' && *cursor <= '9' && digits < 3) {
      value = value * 10 + (*cursor++ - '0');
      ++digits;
    }
    if (digits == 0 || value > 255 || *cursor != (i == 3 ? '\0' : '.')) {
      return {TargetKind::Hostname, input, {}};
    }
    literal.octets[i] = static_cast<uint8_t>(value);
    ++cursor;
  }
  return literal;
}

struct Snapshot {
  uint32_t id;
  uint32_t completed_ms;
  uint64_t reply_time_ms;
  unsigned received;
  unsigned timed_out;
  unsigned sent;  // echoes the stack actually transmitted (set at the end)
  bool running;
  char target[84];
};

inline uint32_t nextId(uint32_t last_id) {
  const uint32_t id = last_id + 1;
  return id == 0 ? 1 : id;
}

inline void formatTarget(Snapshot& snapshot, const Target& target, const uint8_t (&ip)[4]) {
  char address[16];
  snprintf(address, sizeof(address), "%u.%u.%u.%u",
           (unsigned)ip[0], (unsigned)ip[1], (unsigned)ip[2], (unsigned)ip[3]);
  if (target.kind == TargetKind::Gateway) {
    snprintf(snapshot.target, sizeof(snapshot.target), "gw %s", address);
  } else if (target.kind == TargetKind::Hostname) {
    const bool shorten = strlen(target.name) > 63;
    snprintf(snapshot.target, sizeof(snapshot.target), "%.*s%s/%s",
             shorten ? 60 : 63, target.name, shorten ? "..." : "", address);
  } else {
    snprintf(snapshot.target, sizeof(snapshot.target), "%s", address);
  }
}

inline void formatError(char* reply, size_t size, const char* error) {
  snprintf(reply, size, "> ping: %s", error);
}

inline void formatStarted(char* reply, size_t size, const Snapshot& snapshot) {
  snprintf(reply, size, "> ping #%lu started (%s)", (unsigned long)snapshot.id, snapshot.target);
}

inline void formatBusy(char* reply, size_t size, uint32_t id) {
  snprintf(reply, size, "> ping #%lu running", (unsigned long)id);
}

inline void formatStatus(char* reply, size_t size, const Snapshot& snapshot, uint32_t now_ms) {
  if (snapshot.id == 0) {
    formatError(reply, size, "none yet");
  } else if (snapshot.running) {
    snprintf(reply, size, "> ping #%lu running (%u/%u)",
             (unsigned long)snapshot.id, snapshot.received, kEchoCount);
  } else {
    char label[32];
    NtpDiagPolicy::formatSnapshotLabel(label, sizeof(label), snapshot.id,
                                      now_ms - snapshot.completed_ms);
    const unsigned attempted = snapshot.received + snapshot.timed_out;
    if (snapshot.received == 0 && snapshot.sent < attempted) {
      // Fewer echoes left than were attempted: the node could not send, so the target never saw them.
      snprintf(reply, size, "> ping %s %s: 0/%u replies (%u sent: send failed)", label, snapshot.target,
               attempted, snapshot.sent);
    } else if (snapshot.received == 0) {
      snprintf(reply, size, "> ping %s %s: 0/%u replies (no answer)", label, snapshot.target, attempted);
    } else {
      const uint64_t avg_ms = (snapshot.reply_time_ms + snapshot.received / 2) / snapshot.received;
      snprintf(reply, size, "> ping %s %s: %u/%u replies, avg %lums",
               label, snapshot.target, snapshot.received, attempted, (unsigned long)avg_ms);
    }
  }
}

}  // namespace LinkPingPolicy
