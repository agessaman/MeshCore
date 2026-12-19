#pragma once

#include <stdint.h>

// When `set webconfig.autostart on` should (re)start the LAN web panel. Pure
// logic so the repeater and room server share it and the host can test it.
#if defined(ESP_PLATFORM) && defined(BOARD_HAS_PSRAM)
#include <esp32-hal-psram.h>
#endif

namespace WebConfigAutostartPolicy {

// An always-on portal costs internal heap that non-PSRAM boards need for TLS.
static inline bool boardSupported() {
#if defined(ESP_PLATFORM) && defined(BOARD_HAS_PSRAM)
  return psramFound();
#else
  return false;
#endif
}

static const uint32_t kRetryMs = 30000;

struct Input {
  bool enabled;           // webconfig.autostart
  bool setup_complete;    // first-run onboarding done (else the setup AP owns boot)
  bool link_connected;    // selected network has an address
  bool running;           // a webconfig session exists (any mode)
  bool stopping;          // a previous session is still tearing down
  bool operator_stopped;  // `stop webconfig` this boot; holds until reboot
  bool retry_armed;       // the last attempt failed
  uint32_t last_attempt;  // millis() of that attempt
};

static inline bool shouldStart(const Input& in, uint32_t now) {
  if (!in.enabled || !in.setup_complete || !in.link_connected) return false;
  if (in.running || in.stopping || in.operator_stopped) return false;
  // Unsigned elapsed: a long outage delays the retry by at most kRetryMs.
  return !in.retry_armed || (uint32_t)(now - in.last_attempt) >= kRetryMs;
}

}  // namespace WebConfigAutostartPolicy
