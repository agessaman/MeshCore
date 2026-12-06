#pragma once

#include <stdint.h>

namespace NtpSyncPolicy {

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
