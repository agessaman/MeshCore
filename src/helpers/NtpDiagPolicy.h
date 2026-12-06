#pragma once

#include <stdint.h>
#include <stdio.h>

#include "MQTTReplyFormat.h"

namespace NtpDiagPolicy {

struct NtpDiagResult {
  char     server[64];
  bool     ok;
  uint32_t epoch;  // server-reported UTC epoch when ok
  // Why a probe failed, as a static literal ("DNS failed", "unsolicited
  // reply", ...). Previously every failure looked alike, and a name that never
  // resolved could be credited with another server's reply.
  const char* why;
};

struct RequestDecision {
  uint32_t running;
  uint32_t requested;
  bool started_probe;
};

static inline RequestDecision decideRequest(uint32_t running, uint32_t completed_id,
                                            bool have_snapshot, uint32_t age_ms,
                                            uint32_t refresh_ms, uint32_t requested) {
  // The probe that produced the snapshot may still be marked running for an instant
  // after it published; do not report it as a second, newer probe.
  if (have_snapshot && running == completed_id) running = 0;

  // Ask for a fresh probe when nothing is running and what we have is stale (or
  // missing). Repeated reads inside the refresh window reuse the snapshot rather
  // than queueing probe after probe.
  bool started_probe = false;
  if (running == 0 && (!have_snapshot || age_ms >= refresh_ms)) {
    requested = requested + 1;
    if (requested == 0) requested = 1;   // 0 means "never asked"
    started_probe = true;
  }
  return {running, requested, started_probe};
}

// The snapshot is identified by the request id it belongs to and its age, so a
// completion that lands late cannot be mistaken for the answer to a newer read.
static inline void formatSnapshotLabel(char* label, size_t size, uint32_t completed_id,
                                       uint32_t age_ms) {
  const uint32_t secs = age_ms / 1000;
  char age[16];
  if (secs < 60) snprintf(age, sizeof(age), "%lus ago", (unsigned long)secs);
  else if (secs < 3600) snprintf(age, sizeof(age), "%lum ago", (unsigned long)(secs / 60));
  else snprintf(age, sizeof(age), "%luh ago", (unsigned long)(secs / 3600));
  snprintf(label, size, "#%lu %s", (unsigned long)completed_id, age);
}

static inline void formatProbeNote(char* note, size_t size, const RequestDecision& request,
                                   uint32_t running_age_ms) {
  if (request.running != 0) {
    snprintf(note, size, "probe #%lu running (%lus)", (unsigned long)request.running,
             (unsigned long)(running_age_ms / 1000));
  } else if (request.started_probe) {
    snprintf(note, size, "probe #%lu started", (unsigned long)request.requested);
  } else if (size > 0) {
    note[0] = '\0';
  }
}

static inline void formatReply(char* reply, size_t reply_size, bool have_snapshot, bool verbose,
                               const char* snapshot_label, const char* probe_note,
                               const NtpDiagResult* snapshot, int count) {
  if (!have_snapshot) {
    snprintf(reply, reply_size, "> NTP diag: %s - read again in a few seconds",
             probe_note[0] ? probe_note : "no result yet");
  } else if (verbose) {
    int ok_count = 0;
    for (int i = 0; i < count; i++) {
      if (snapshot[i].ok) ok_count++;
    }

    if (probe_note[0]) {
      snprintf(reply, reply_size, "> NTP diag %s: %d/%d OK (%s) (see console)",
               snapshot_label, ok_count, count, probe_note);
    } else {
      snprintf(reply, reply_size, "> NTP diag %s: %d/%d OK (see console)",
               snapshot_label, ok_count, count);
    }
  } else {
    // Compact list for LoRa: "#N <age>[(probe note)]" then one "<server> ok|fail"
    // per line, bounded to reply_size.
    int pos = 0;
    if (probe_note[0]) {
      replyAppendf(reply, reply_size, &pos, "%s (%s)", snapshot_label, probe_note);
    } else {
      replyAppendf(reply, reply_size, &pos, "%s", snapshot_label);
    }
    for (int i = 0; i < count; i++) {
      const NtpDiagResult& r = snapshot[i];
      replyAppendf(reply, reply_size, &pos, "\n%s %s", r.server, r.ok ? "ok" : "fail");
    }
  }
}

}  // namespace NtpDiagPolicy
