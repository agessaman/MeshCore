#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// `ping` and `ota check` answer "started" and finish on another task. Callers
// that can wait (WebConfig terminal, LoRa remote admin) hold the reply and
// re-read the result with the poll command until the job ends.
namespace CliAwaitPolicy {

static const uint32_t kPollMs = 500;
static const uint32_t kMaxMs = 20000;

static inline bool isPing(const char* cmd) {
  return cmd && strncmp(cmd, "ping", 4) == 0 && (cmd[4] == '\0' || cmd[4] == ' ');
}

// Companion-radio CLI prefix ("ab|cmd"), reflected at the start of the reply.
static inline size_t prefixLen(const char* cmd) {
  if (cmd) while (*cmd == ' ') cmd++;
  return (cmd && strlen(cmd) > 4 && cmd[2] == '|') ? 3 : 0;
}

static inline bool pingStarted(const char* reply) {
  return reply && strncmp(reply, "> ping #", 8) == 0 && strstr(reply, " started (") != NULL;
}

static inline bool pingRunning(const char* reply) {
  return reply && strncmp(reply, "> ping #", 8) == 0 &&
         (strstr(reply, " started (") != NULL || strstr(reply, " running") != NULL);
}

static inline bool otaCheckRunning(const char* reply) {
  return reply && (strncmp(reply, "OTA check started", 17) == 0 ||
                   strncmp(reply, "OTA check running", 17) == 0);
}

static inline bool isNtpDiag(const char* cmd) {
  return cmd && strcmp(cmd, "get mqtt.ntp.diag") == 0;
}

static inline bool ntpDiagRunning(const char* reply) {
  return reply && strncmp(reply, "> NTP diag", 10) == 0 &&
         (strstr(reply, "probe #") != NULL &&
          (strstr(reply, " started") != NULL || strstr(reply, " running") != NULL));
}

// The command that reads the job's result, or NULL when the reply is already final.
// A ping that only found another ping running is final: its result is not this request's.
static inline const char* pollCommand(const char* cmd, const char* reply) {
  if (cmd) while (*cmd == ' ') cmd++;
  const size_t skip = prefixLen(cmd);
  if (skip && reply && strncmp(reply, cmd, skip) == 0) {
    cmd += skip;
    reply += skip;
  }
  if (isPing(cmd) && pingStarted(reply)) return "get link.ping";
  if (isNtpDiag(cmd) && ntpDiagRunning(reply)) return "get mqtt.ntp.diag";
  if (cmd && strncmp(cmd, "ota check", 9) == 0 && otaCheckRunning(reply)) return "ota check";
  return NULL;
}

static inline bool stillRunning(const char* poll_cmd, const char* poll_reply) {
  if (!poll_cmd) return false;
  if (strcmp(poll_cmd, "get link.ping") == 0) return pingRunning(poll_reply);
  if (strcmp(poll_cmd, "get mqtt.ntp.diag") == 0) return ntpDiagRunning(poll_reply);
  return otaCheckRunning(poll_reply);
}

static inline bool pollDue(uint32_t now, uint32_t last_poll) {
  return (uint32_t)(now - last_poll) >= kPollMs;
}

static inline bool expired(uint32_t now, uint32_t started) {
  return (uint32_t)(now - started) >= kMaxMs;
}

}  // namespace CliAwaitPolicy
