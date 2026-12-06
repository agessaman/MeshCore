#pragma once

#include <stdint.h>

namespace LinkStallPolicy {

#ifdef TEST_LINK_STALL
static const uint32_t kStallWindowMs = 2UL * 60000UL;
#else
static const uint32_t kStallWindowMs = 10UL * 60000UL;
#endif
static const uint8_t kMinFailures = 3;
static const uint32_t kRecoveryBackoffMs[] = {
  10UL * 60000UL, 20UL * 60000UL, 40UL * 60000UL, 60UL * 60000UL
};

struct State {
  uint32_t first_failure_ms = 0;
  uint32_t last_recovery_ms = 0;
  uint32_t recoveries = 0;
  uint8_t failures = 0;
  uint8_t backoff_step = 0;
  bool corroborated = false;  // an NTP lookup failed too, not only a broker hostname
};

// Broker lookups alone never corroborate: a mistyped hostname fails on a healthy network.
static inline void noteFailure(State& state, uint32_t now, bool corroborates = true) {
  if (state.failures == 0) state.first_failure_ms = now;
  if (state.failures < UINT8_MAX) ++state.failures;
  if (corroborates) state.corroborated = true;
}

static inline void noteLinkUp(State& state) {
  state.failures = 0;
  state.first_failure_ms = 0;
  state.corroborated = false;
}

static inline void noteProof(State& state) {
  noteLinkUp(state);
  state.backoff_step = 0;
}

static inline uint32_t recoveryBackoffMs(const State& state) {
  const uint8_t index = state.backoff_step == 0 ? 0 : state.backoff_step - 1;
  return kRecoveryBackoffMs[index];
}

static inline bool recoveryDue(const State& state, uint32_t now,
                               bool link_connected, bool switching_locked) {
  return link_connected && !switching_locked && state.corroborated &&
         state.failures >= kMinFailures &&
         (uint32_t)(now - state.first_failure_ms) >= kStallWindowMs &&
         (state.recoveries == 0 ||
          (uint32_t)(now - state.last_recovery_ms) >= recoveryBackoffMs(state));
}

static inline void noteRecovery(State& state, uint32_t now) {
  noteLinkUp(state);
  state.last_recovery_ms = now;
  ++state.recoveries;
  if (state.backoff_step < sizeof(kRecoveryBackoffMs) / sizeof(kRecoveryBackoffMs[0])) {
    ++state.backoff_step;
  }
}

}  // namespace LinkStallPolicy
