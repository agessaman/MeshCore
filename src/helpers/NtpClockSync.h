#pragma once

#include <stdint.h>

#include "MQTTConnectionPolicy.h"
#include "NtpSyncPolicy.h"

namespace NtpClockSync {

enum class Source { None, Server, Rtc, System };

struct Result {
  bool ok;
  unsigned long applied;
  Source source;
  int server_index;
  bool clamped;
  uint32_t proposed;  // Server-proposed epoch.
  uint32_t current;   // Pre-write clock reading for a server reply.
};

// Report successful decisions before writing either clock.
template <typename Probe, typename Pause, typename Clock, typename BeforeWrite>
Result sync(const char* const* servers, int server_count, int attempts_per_server,
            bool primary_only, bool allow_step_back, uint32_t min_valid_epoch,
            Probe probe, Pause pause, Clock& clock, bool& validated_once,
            BeforeWrite before_write) {
  const auto walk = NtpSyncPolicy::walkServers(
      servers, server_count, attempts_per_server, probe, pause);
  const bool has_rtc = clock.hasRtc();
  Result result{false, 0, Source::None, -1, false, 0, 0};
  if (walk.ok) {
    // An RTC backed by libc must be read before setSystem changes it.
    const uint32_t current = has_rtc ? clock.rtcNow() : (uint32_t)clock.systemNow();
    const auto step = NtpSyncPolicy::decideStep(
        current, walk.epoch, NtpSyncPolicy::allowFullStepBack(allow_step_back, validated_once));
    result = {true, step.applied, Source::Server, walk.server_index, step.clamped,
              walk.epoch, current};
  } else {
    // Keeps RTC-backed nodes on UDP/123-blocked networks minting JWTs; _ntp_synced gates slot setup.
    // Read both: on a cold boot with an RTC chip, libc still holds the 2024 placeholder.
    const unsigned long system_time = clock.systemNow();
    const uint32_t rtc_time = has_rtc ? clock.rtcNow() : 0;
    switch (MQTTConnectionPolicy::chooseFallbackClock(
        primary_only, (uint32_t)system_time, rtc_time, min_valid_epoch)) {
      case MQTTConnectionPolicy::ClockSource::None:
        return result;
      case MQTTConnectionPolicy::ClockSource::System:
        result = {true, system_time, Source::System, -1, false, 0, 0};
        break;
      case MQTTConnectionPolicy::ClockSource::Rtc:
        result = {true, rtc_time, Source::Rtc, -1, false, 0, 0};
        break;
    }
  }

  before_write(result);
  if (walk.ok) validated_once = true;
  clock.setSystem(result.applied);
  if (has_rtc) clock.setRtc((uint32_t)result.applied);
  return result;
}

}  // namespace NtpClockSync
