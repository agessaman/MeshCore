#pragma once

#include <stdint.h>
#include <strings.h>

#include "NtpValidation.h"

namespace NtpSyncPolicy {

static inline bool ntpHostnameEquals(const char* a, const char* b) {
  if (!a || !b) return false;
  return strcasecmp(a, b) == 0;
}

static inline const char* effectiveNtpPrimary(const char* custom, const char* fallback) {
  return custom && custom[0] != '\0' ? custom : fallback;
}

static inline int fillNtpServerList(const char* custom, const char* const* fallbacks,
                                   size_t fallback_count, const char* servers[], int capacity) {
  int count = 0;
  if (capacity > 0 && custom && custom[0] != '\0') {
    servers[count++] = custom;
  }
  for (size_t i = 0; i < fallback_count && count < capacity; i++) {
    const char* fb = fallbacks[i];
    bool dup = false;
    for (int j = 0; j < count; j++) {
      if (ntpHostnameEquals(servers[j], fb)) {
        dup = true;
        break;
      }
    }
    if (!dup) {
      servers[count++] = fb;
    }
  }
  return count;
}

struct ProbeReplyCheck {
  bool accepted;
  uint32_t epoch;
  const char* why;
};

class ProbeSession {
  ProbeReplyCheck _last{false, 0, "no reply"};

public:
  const ProbeReplyCheck& result() const { return _last; }

  const ProbeReplyCheck& feed(const uint8_t* data, int read_len,
                              bool have_expected_ip, bool ip_matches,
                              uint16_t remote_port, uint16_t expected_port,
                              NtpValidation::Nonce nonce, uint32_t min_epoch, uint32_t max_epoch) {
    const bool source_ok = (!have_expected_ip || ip_matches) && remote_port == expected_port;
    const auto r = NtpValidation::validate(
        data, read_len > 0 ? (size_t)read_len : 0, source_ok, nonce, min_epoch, max_epoch);
    _last = {r.reject == NtpValidation::kAccepted, r.epoch, NtpValidation::rejectReason(r.reject)};
    return _last;
  }
};

// Routine backward steps up to this are drift and are applied in full.
static const uint32_t kMaxRoutineStepBackSec = 5;
// Above this a backward offset means a misset clock, and the full step is applied.
static const uint32_t kMaxSlewStepBackSec = 60;

struct StepDecision {
  uint32_t applied;
  bool clamped;
};

// The first validated reply since boot and a CLI-forced sync may step back in full.
static inline bool allowFullStepBack(bool forced, bool validated_once) {
  return forced || !validated_once;
}

// Backward offsets between the two limits move back kMaxRoutineStepBackSec per sync.
static inline StepDecision decideStep(uint32_t current, uint32_t proposed,
                                      bool allow_full_step_back) {
  if (!allow_full_step_back && current > proposed) {
    const uint32_t back = current - proposed;
    if (back > kMaxRoutineStepBackSec && back <= kMaxSlewStepBackSec) {
      return {current - kMaxRoutineStepBackSec, true};
    }
  }
  return {proposed, false};
}

enum class ProbeOutcome { Accepted, Rejected, DnsFailed };

struct WalkResult {
  bool ok;
  int server_index;
  uint32_t epoch;
};

template <typename Probe, typename Pause>
WalkResult walkServers(const char* const* servers, int count, int attempts_per_server,
                       Probe probe, Pause pause) {
  const int max_attempts = attempts_per_server > 0 ? attempts_per_server : 1;
  for (int s = 0; s < count; ++s) {
    const char* server = servers[s];
    for (int attempt = 0; attempt < max_attempts; ++attempt) {
      if (attempt > 0) pause(server, attempt + 1, max_attempts);
      uint32_t epoch = 0;
      const ProbeOutcome outcome = probe(server, &epoch);
      if (outcome == ProbeOutcome::Accepted) return {true, s, epoch};
      if (outcome == ProbeOutcome::DnsFailed) break;
    }
  }
  return {false, -1, 0};
}

}  // namespace NtpSyncPolicy
