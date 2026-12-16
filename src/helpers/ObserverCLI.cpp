// ObserverCLI.cpp — observer/MQTT/WiFi/timezone/alert/SNMP CLI command handling.
// ObserverConfig members, so any observer host (repeater, room server, companion)
// can serve the same commands over the same /mqtt.json. Host-specific actions go
// through ObserverCallbacks. Each handler returns true if it recognized the
// command, false to fall through to the host's own get/set parser.

#include <Arduino.h>
#include "ObserverConfig.h"

#ifdef WITH_MQTT_BRIDGE
#include "CommonCLI.h"   // StrHelper and shared CLI helpers
#include "OtaChannel.h"
#include "ui/OtaDisplayStatus.h"
#include "TxtDataHelpers.h"
#include "AlertReporter.h"  // for alertReporterBannedChannelMatch[Hex]()
#include "MQTTObserverValidation.h"  // pure input validators (host-testable)
#include "NetworkLink.h"
#include "WifiPowerSavePolicy.h"     // one powersave value->mode/name mapping
#include "WifiTxPowerPolicy.h"       // wifi.txpower parsing and dBm formatting
#include <Utils.h>
#include <climits>
#include <new>
#ifdef ESP_PLATFORM
#include "LinkPing.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#ifndef NETWORK_ETHERNET_ONLY
#include <esp_wifi.h>
#endif
#endif
#ifdef WITH_MQTT_BRIDGE
#include "bridges/MQTTBridge.h"
#include "CrashReport.h"
#include "MQTTConnectionPolicy.h"  // classifySlotActivation() — "will this slot connect here?"
#include "MQTTDefaults.h"
#include "MQTTNeighborsPolicy.h"  // mqtt.neighbors auto/on/off and per-preset opt-in
#include "poll/PollPrefsPolicy.h"
#include "poll/PollWipe.h"
#if defined(WITH_REPEATER_POLL)
#include "poll/PollControlClient.h"
#endif
#if defined(POLL_TEST_CONTROL_CLI)
#include <esp_heap_caps.h>
#endif
#include "MQTTPacketFilter.h"
#include "MQTTTopicRouter.h"   // mqttSlotIata() — a slot's effective region code
#include "ObserverSelfHealRtc.h"  // last self-heal cause and count for get mqtt.selfheal
#endif

// Local copy of the busted-libc-safe atoi (the original in CommonCLI.cpp is static).
static uint32_t _atoi(const char* sp) {
  uint32_t n = 0;
  while (*sp && *sp >= '0' && *sp <= '9') {
    n *= 10;
    n += (*sp++ - '0');
  }
  return n;
}

#ifdef ESP_PLATFORM
// Optional embedded CA bundle symbols produced by board_build.embed_files.
// Weak linkage keeps non-bundle builds linkable.
extern const uint8_t rootca_crt_bundle_start[] asm("_binary_src_certs_x509_crt_bundle_bin_start") __attribute__((weak));
extern const uint8_t rootca_crt_bundle_end[] asm("_binary_src_certs_x509_crt_bundle_bin_end") __attribute__((weak));

static bool parseTlsBundleTarget(const char* input, char* host_out, size_t host_out_size, uint16_t* port_out) {
  if (!input || !host_out || host_out_size == 0 || !port_out) return false;

  while (*input == ' ') input++;
  if (*input == '\0') return false;

  const char* start = input;
  const char* scheme = strstr(input, "://");
  if (scheme) start = scheme + 3;

  const char* end = start;
  while (*end && *end != '/' && *end != '?' && *end != '#') end++;
  if (end <= start) return false;

  uint16_t port = 443;
  const char* host_start = start;
  const char* host_end = end;

  if (*host_start == '[') {
    const char* close = (const char*)memchr(host_start, ']', host_end - host_start);
    if (!close) return false;
    if ((close + 1) < host_end && *(close + 1) == ':') {
      int p = atoi(close + 2);
      if (p <= 0 || p > 65535) return false;
      port = (uint16_t)p;
    }
    host_start++;
    host_end = close;
  } else {
    const char* colon = (const char*)memchr(host_start, ':', host_end - host_start);
    if (colon) {
      int p = atoi(colon + 1);
      if (p <= 0 || p > 65535) return false;
      port = (uint16_t)p;
      host_end = colon;
    }
  }

  size_t host_len = (size_t)(host_end - host_start);
  if (host_len == 0 || host_len >= host_out_size) return false;
  memcpy(host_out, host_start, host_len);
  host_out[host_len] = '\0';
  *port_out = port;
  return true;
}
#endif

#ifdef WITH_MQTT_BRIDGE
static int getMQTTPresetNameCount() {
  // Include virtual presets accepted by CLI parser.
  return MQTT_PRESET_COUNT + 2; // built-ins + custom + none
}

// Reject a value that wouldn't fit its destination MQTTPrefs buffer (which must
// hold the string plus a NUL) so an over-long CLI/web submission fails loudly
// instead of being silently truncated. Fills reply and returns true when too
// long. reply is the caller's 160-byte command buffer.
static bool valueTooLong(const char* val, size_t bufsize, char* reply, const char* label) {
  if (!mqttValueFits(val, bufsize)) {
    snprintf(reply, 160, "Error: %s too long (max %u chars)", label, (unsigned)(bufsize - 1));
    return true;
  }
  return false;
}

static bool isObserverPrefsSetCommand(const char* config) {
  return strncmp(config, "snmp", 4) == 0 ||
      strncmp(config, "radio.watchdog", 14) == 0 ||
      strncmp(config, "mqtt", 4) == 0 ||
      strncmp(config, "wifi.", 5) == 0 ||
      strncmp(config, "timezone", 8) == 0 ||
      strncmp(config, "alert", 5) == 0 ||
      strncmp(config, "display.", 8) == 0 ||
      strncmp(config, "poll", 4) == 0;
}

// Keep observer setters atomic from the caller's perspective. The live object
// is restored if its JSON transaction fails, and the snapshot pointer is valid
// only for this synchronous command dispatch.
class ObserverPrefsRollbackScope {
public:
  ObserverPrefsRollbackScope(const MQTTPrefs** active_snapshot,
                             const MQTTPrefs& live,
                             bool capture)
      : _active_snapshot(active_snapshot) {
    *_active_snapshot = nullptr;
    if (capture) {
      _snapshot = new (std::nothrow) MQTTPrefs;
      if (_snapshot != nullptr) {
        memcpy(_snapshot, &live, sizeof(*_snapshot));
        *_active_snapshot = _snapshot;
      }
    }
  }

  ~ObserverPrefsRollbackScope() {
    *_active_snapshot = nullptr;
    delete _snapshot;
  }

  bool available() const { return _snapshot != nullptr; }

private:
  const MQTTPrefs** _active_snapshot;
  MQTTPrefs* _snapshot = nullptr;
};

static const char* getMQTTPresetNameByIndex(int index) {
  if (index < MQTT_PRESET_COUNT) return MQTT_PRESETS[index].name;
  if (index == MQTT_PRESET_COUNT) return MQTT_PRESET_CUSTOM;
  if (index == MQTT_PRESET_COUNT + 1) return MQTT_PRESET_NONE;
  return nullptr;
}

static void formatMQTTPresetListReply(char* reply, size_t reply_size, int start) {
  if (!reply || reply_size == 0) return;
  reply[0] = '\0';

  const int total = getMQTTPresetNameCount();
  if (start < 0 || start >= total) {
    snprintf(reply, reply_size, "Error: preset list start must be 0-%d", total - 1);
    return;
  }

  // Keep room for continuation marker and null terminator.
  const size_t reserve_for_next = 18;
  size_t used = 0;
  bool wrote_any = false;

  int index = start;
  while (index < total) {
    const char* name = getMQTTPresetNameByIndex(index);
    if (!name) break;
    size_t name_len = strlen(name);
    size_t room = reply_size - used;
    if (room <= reserve_for_next) break;
    size_t needed = name_len + (wrote_any ? 1 : 0); // comma separator
    if (needed >= room - reserve_for_next) break;
    if (wrote_any) {
      reply[used++] = ',';
    }
    memcpy(reply + used, name, name_len);
    used += name_len;
    reply[used] = '\0';
    wrote_any = true;
    index++;
  }

  if (!wrote_any) {
    strcpy(reply, "Error: list page too small");
    return;
  }

  if (index < total) {
    snprintf(reply + used, reply_size - used, "... next:%d", index);
  }
}
#endif

bool ObserverConfig::persistObserverPrefs(char* reply) {
#ifdef WITH_MQTT_BRIDGE
  if (_callbacks->saveObserverPrefs()) return true;
  if (_observer_prefs_rollback != nullptr) {
    memcpy(&_mqtt_prefs, _observer_prefs_rollback, sizeof(_mqtt_prefs));
  }
  // The running node is back on the old value either way, but only claim the
  // change is gone when the write really was undone on flash.
  if (_observer_save_indeterminate) {
    strcpy(reply, "Error: setting not persisted; flash state unresolved, recheck after reboot");
  } else {
    strcpy(reply, "Error: setting not persisted; change rolled back");
  }
  return false;
#else
  (void)reply;
  return false;
#endif
}

#ifdef WITH_MQTT_BRIDGE
enum class PollSetResult { NotMine, Done, Changed };

static bool pollToken(const char* config, const char* literal) {
  const size_t n = strlen(literal);
  if (strncmp(config, literal, n) != 0) return false;
  const char next = config[n];
  return next == '\0' || next == ' ' || next == '\r' || next == '\n';
}

static const char* pollValue(const char* config, const char* literal) {
  const char* p = config + strlen(literal);
  while (*p == ' ') p++;
  return p;
}

static bool pollCopyWord(const char* src, char* dest, size_t dest_len, bool* extra) {
  while (*src == ' ') src++;
  size_t n = 0;
  while (src[n] && src[n] != ' ' && src[n] != '\r' && src[n] != '\n') n++;
  const char* rest = src + n;
  while (*rest == ' ' || *rest == '\r' || *rest == '\n') rest++;
  if (extra) *extra = *rest != '\0';
  if (n == 0 || n >= dest_len) {
    if (dest_len) dest[0] = '\0';
    return false;
  }
  memcpy(dest, src, n);
  dest[n] = '\0';
  return true;
}

static void pollNoteCleared(MQTTPrefs* prefs, const char* which, char* reply) {
  if (prefs->poll_enabled) {
    prefs->poll_enabled = 0;
    snprintf(reply, 160, "OK - %s cleared, polling off", which);
  } else {
    strcpy(reply, "OK");
  }
}

static bool pollParseUnsigned(const char* text, int* out) {
  if (!text || *text == '\0') return false;
  int value = 0;
  for (const char* p = text; *p; p++) {
    if (*p < '0' || *p > '9') return false;
    if (value > 100000) return false;
    value = value * 10 + (*p - '0');
  }
  *out = value;
  return true;
}

static PollSetResult applyPollSet(MQTTPrefs* prefs, ObserverCallbacks* cb,
                                  const char* config, char* reply) {
  const bool mine = pollToken(config, "poll on") || pollToken(config, "poll off") ||
                    pollToken(config, "poll.url") || pollToken(config, "poll.slot") ||
                    pollToken(config, "poll.interval") || pollToken(config, "poll.status") ||
                    pollToken(config, "poll.community") || pollToken(config, "poll.consent") ||
                    pollToken(config, "poll.requests") || pollToken(config, "poll.limit") ||
                    pollToken(config, "poll.gps");
  if (!mine) return PollSetResult::NotMine;
  if (!cb->supportsRepeaterPoll()) {
    strcpy(reply, "Error: not supported on this build");
    return PollSetResult::Done;
  }

  if (pollToken(config, "poll off")) {
    if (pollValue(config, "poll off")[0] != '\0') {
      strcpy(reply, "Error: usage set poll off");
      return PollSetResult::Done;
    }
    prefs->poll_enabled = 0;
    strcpy(reply, "OK");
    return PollSetResult::Changed;
  }
  if (pollToken(config, "poll on")) {
    if (pollValue(config, "poll on")[0] != '\0') {
      strcpy(reply, "Error: usage set poll on");
      return PollSetResult::Done;
    }
    // A blank URL is local mode: readings go to poll.slot and the key never leaves the device.
    const bool local = !mesh_poll::pollUrlHasScheme(prefs->poll_url);
    if (local && prefs->poll_slot == 0) {
      strcpy(reply, "Error: set poll.url, or poll.slot for local mode");
    } else if (prefs->poll_slot > RUNTIME_MQTT_SLOTS) {
      snprintf(reply, 160, "Error: poll.slot must be 1-%d", RUNTIME_MQTT_SLOTS);
    // Without consent the key waits for a JSON mode, where it never leaves the device.
    } else if ((local || prefs->poll_consent != 0) && !cb->ensureRepeaterPollKey(local)) {
      strcpy(reply, "Error: could not create the polling key");
    } else {
      prefs->poll_enabled = 1;
      strcpy(reply, "OK");
      return PollSetResult::Changed;
    }
    return PollSetResult::Done;
  }
  if (pollToken(config, "poll.url")) {
    const char* raw = pollValue(config, "poll.url");
    size_t n = strlen(raw);
    while (n > 0 && (raw[n - 1] == ' ' || raw[n - 1] == '\r' || raw[n - 1] == '\n')) n--;
    if (n == 0 || (n == 4 && memcmp(raw, "none", 4) == 0)) {
      prefs->poll_url[0] = '\0';
      pollNoteCleared(prefs, "poll.url", reply);
      return PollSetResult::Changed;
    }
    if (n >= sizeof(prefs->poll_url)) {
      snprintf(reply, 160, "Error: url too long (max %u chars)",
               (unsigned)(sizeof(prefs->poll_url) - 1));
      return PollSetResult::Done;
    }
    char url[MQTT_POLL_URL_LEN] = {};
    memcpy(url, raw, n);
    url[n] = '\0';
    bool changed = false;
    if (!mesh_poll::normalizePollUrl(url, &changed)) {
      strcpy(reply, "Error: url must start with http:// or https://");
      return PollSetResult::Done;
    }
    memcpy(prefs->poll_url, url, sizeof(prefs->poll_url));
    strcpy(reply, "OK");
    return PollSetResult::Changed;
  }
  if (pollToken(config, "poll.slot")) {
    char word[16];
    bool extra = false;
    if (!pollCopyWord(pollValue(config, "poll.slot"), word, sizeof(word), &extra) || extra) {
      snprintf(reply, 160, "Error: slot must be 1-%d, or 0 to clear", RUNTIME_MQTT_SLOTS);
      return PollSetResult::Done;
    }
    if (strcmp(word, "none") == 0 || strcmp(word, "0") == 0) {
      prefs->poll_slot = 0;   // polling stays on; the policy's broker hosts may pick a slot
      strcpy(reply, "OK");
      // Local mode has no policy to pick one.
      if (!mesh_poll::pollUrlHasScheme(prefs->poll_url)) pollNoteCleared(prefs, "poll.slot", reply);
      return PollSetResult::Changed;
    }
    int slot = 0;
    if (!pollParseUnsigned(word, &slot) || slot < 1 || slot > RUNTIME_MQTT_SLOTS) {
      snprintf(reply, 160, "Error: slot must be 1-%d, or 0 to clear", RUNTIME_MQTT_SLOTS);
      return PollSetResult::Done;
    }
    prefs->poll_slot = static_cast<uint8_t>(slot);
    strcpy(reply, "OK");
    return PollSetResult::Changed;
  }
  if (pollToken(config, "poll.interval")) {
    char word[12];
    bool extra = false;
    int minutes = 0;
    if (!pollCopyWord(pollValue(config, "poll.interval"), word, sizeof(word), &extra) || extra ||
        !pollParseUnsigned(word, &minutes) || !mesh_poll::pollIntervalValid(minutes)) {
      snprintf(reply, 160, "Error: interval must be %u-%u minutes",
               (unsigned)MQTT_POLL_INTERVAL_MIN, (unsigned)MQTT_POLL_INTERVAL_MAX);
      return PollSetResult::Done;
    }
    prefs->poll_interval_min = static_cast<uint16_t>(minutes);
    strcpy(reply, "OK");
    return PollSetResult::Changed;
  }
  if (pollToken(config, "poll.status")) {
    char word[8];
    bool extra = false;
    int hours = 0;
    if (!pollCopyWord(pollValue(config, "poll.status"), word, sizeof(word), &extra) || extra ||
        !pollParseUnsigned(word, &hours) || !mesh_poll::pollStatusHoursValid(hours)) {
      strcpy(reply, "Error: status hours must be 1, 3, 6, 12, or 24");
      return PollSetResult::Done;
    }
    prefs->poll_status_hours = static_cast<uint8_t>(hours);
    strcpy(reply, "OK");
    return PollSetResult::Changed;
  }
  if (pollToken(config, "poll.community")) {
    char word[8];
    bool extra = false;
    if (!pollCopyWord(pollValue(config, "poll.community"), word, sizeof(word), &extra) || extra ||
        (strcmp(word, "on") != 0 && strcmp(word, "off") != 0)) {
      strcpy(reply, "Error: use on or off");
      return PollSetResult::Done;
    }
    prefs->poll_community = word[1] == 'n' ? 1 : 0;
    strcpy(reply, "OK");
    return PollSetResult::Changed;
  }
  if (pollToken(config, "poll.requests")) {
    char word[8];
    bool extra = false;
    if (!pollCopyWord(pollValue(config, "poll.requests"), word, sizeof(word), &extra) || extra ||
        (strcmp(word, "on") != 0 && strcmp(word, "off") != 0)) {
      strcpy(reply, "Error: use on or off");
      return PollSetResult::Done;
    }
    prefs->poll_requests = word[1] == 'n' ? 1 : 0;
    strcpy(reply, "OK");
    return PollSetResult::Changed;
  }
  if (pollToken(config, "poll.gps")) {
    char word[8];
    bool extra = false;
    if (!pollCopyWord(pollValue(config, "poll.gps"), word, sizeof(word), &extra) || extra ||
        (strcmp(word, "on") != 0 && strcmp(word, "off") != 0)) {
      strcpy(reply, "Error: use on or off");
      return PollSetResult::Done;
    }
    prefs->poll_gps = word[1] == 'n' ? 1 : 0;
    strcpy(reply, "OK");
    return PollSetResult::Changed;
  }
  if (pollToken(config, "poll.limit")) {
    char word[8];
    bool extra = false;
    int limit = 0;
    if (!pollCopyWord(pollValue(config, "poll.limit"), word, sizeof(word), &extra) || extra ||
        !pollParseUnsigned(word, &limit) || !mesh_poll::pollLimitValid(limit)) {
      snprintf(reply, 160, "Error: limit must be 1-%u", (unsigned)MQTT_POLL_MAX_TARGETS);
      return PollSetResult::Done;
    }
    prefs->poll_limit = static_cast<uint8_t>(limit);
    strcpy(reply, "OK");
    return PollSetResult::Changed;
  }
  char word[8];
  bool extra = false;
  if (!pollCopyWord(pollValue(config, "poll.consent"), word, sizeof(word), &extra) || extra ||
      (strcmp(word, "yes") != 0 && strcmp(word, "no") != 0)) {
    strcpy(reply, "Error: use yes or no");
    return PollSetResult::Done;
  }
  // Polling stays on either way; consent gates only the key upload.
  prefs->poll_consent = strcmp(word, "no") == 0 ? 0 : 1;
  strcpy(reply, "OK");
  return PollSetResult::Changed;
}

static bool applyPollGet(const MQTTPrefs* prefs, ObserverCallbacks* cb,
                         const char* config, char* reply) {
  // Leave live status and key queries to the poller.
  const bool mine = strcmp(config, "poll.status.hours") == 0 ||
                    strcmp(config, "poll.url") == 0 || strcmp(config, "poll.slot") == 0 ||
                    strcmp(config, "poll.interval") == 0 || strcmp(config, "poll.community") == 0 ||
                    strcmp(config, "poll.consent") == 0 || strcmp(config, "poll.requests") == 0 ||
                    strcmp(config, "poll.limit") == 0 || strcmp(config, "poll.gps") == 0;
  if (!mine) return false;
  if (!cb->supportsRepeaterPoll()) {
    strcpy(reply, "Error: not supported on this build");
    return true;
  }
  if (strcmp(config, "poll.status.hours") == 0) {
    sprintf(reply, "> %u", (unsigned)prefs->poll_status_hours);
  } else if (strcmp(config, "poll.url") == 0) {
    sprintf(reply, "> %s", prefs->poll_url);
  } else if (strcmp(config, "poll.slot") == 0) {
    sprintf(reply, "> %u", (unsigned)prefs->poll_slot);
  } else if (strcmp(config, "poll.interval") == 0) {
    sprintf(reply, "> %u", (unsigned)prefs->poll_interval_min);
  } else if (strcmp(config, "poll.community") == 0) {
    strcpy(reply, prefs->poll_community ? "> on" : "> off");
  } else if (strcmp(config, "poll.requests") == 0) {
    strcpy(reply, prefs->poll_requests ? "> on" : "> off");
  } else if (strcmp(config, "poll.limit") == 0) {
    sprintf(reply, "> %u", (unsigned)prefs->poll_limit);
  } else if (strcmp(config, "poll.gps") == 0) {
    strcpy(reply, prefs->poll_gps ? "> on" : "> off");
  } else {
    strcpy(reply, prefs->poll_consent ? "> yes" : "> no");
  }
  return true;
}

static bool pollRoomFor(ObserverCallbacks* cb, const char* key) {
  uint8_t pub[MQTT_POLL_PUBKEY_SIZE];
  if (mesh_poll::parseTargetHex(key, pub, nullptr) != mesh_poll::TargetHex::Ok) return true;   // addTarget reports it
  return cb->repeaterPollRoomFor(pub);
}

static void pollKeyError(mesh_poll::TargetEdit edit, char* reply, bool full_key) {
  switch (edit) {
    case mesh_poll::TargetEdit::Duplicate:
      strcpy(reply, "Error: target already configured");
      break;
    case mesh_poll::TargetEdit::Full:
      strcpy(reply, "Error: target list is full");
      break;
    case mesh_poll::TargetEdit::NotFound:
      strcpy(reply, "Error: no matching target");
      break;
    case mesh_poll::TargetEdit::Ambiguous:
      strcpy(reply, "Error: ambiguous prefix");
      break;
    case mesh_poll::TargetEdit::BadMode:
      strcpy(reply, "Error: use auto, blank, hello, or set <password>");
      break;
    case mesh_poll::TargetEdit::BadPassword:
      strcpy(reply, "Error: password must be 1-15 printable chars, no spaces");
      break;
    default:
      strcpy(reply, full_key ? "Error: key must be 64 hex chars" : "Error: key must be hex");
      break;
  }
}
#endif

bool ObserverConfig::persistWithRollback(const MQTTPrefs* rollback, char* reply) {
  _observer_prefs_rollback = rollback;
  const bool ok = persistObserverPrefs(reply);
  _observer_prefs_rollback = nullptr;
  return ok;
}

bool ObserverConfig::handleSetCmd(uint32_t sender_timestamp, const char* config, char* reply) {
#ifdef WITH_MQTT_BRIDGE
  const bool needs_snapshot = isObserverPrefsSetCommand(config);
  ObserverPrefsRollbackScope rollback_scope(
      &_observer_prefs_rollback, _mqtt_prefs, needs_snapshot);
  if (needs_snapshot && !rollback_scope.available()) {
    strcpy(reply, "Error: insufficient memory to update observer setting");
    return true;
  }
  bool handled = true;
  if (memcmp(config, "snmp.community ", 15) == 0) {
    if (valueTooLong(&config[15], sizeof(_mqtt_prefs.snmp_community), reply, "snmp.community")) return true;
    StrHelper::strncpy(_mqtt_prefs.snmp_community, &config[15], sizeof(_mqtt_prefs.snmp_community));
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK - restart to apply");
  } else if (memcmp(config, "snmp ", 5) == 0) {
    _mqtt_prefs.snmp_enabled = memcmp(&config[5], "on", 2) == 0;
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK - restart to apply");
  } else if (memcmp(config, "radio.watchdog ", 15) == 0) {
    const char* val = &config[15];
    bool all_digits = (*val != '\0');
    for (const char* sp = val; *sp; sp++) {
      if (*sp < '0' || *sp > '9') { all_digits = false; break; }
    }
    if (*val == '\0') {
      strcpy(reply, "Error: missing radio.watchdog minutes");
    } else if (!all_digits) {
      strcpy(reply, "Error: radio.watchdog must be an integer 0-120");
    } else {
      int mins = atoi(val);
      if (mins > 120) {
        strcpy(reply, "Error: radio.watchdog must be 0-120 minutes");
      } else {
        _mqtt_prefs.radio_watchdog_minutes = (uint8_t)mins;
        if (!persistObserverPrefs(reply)) return true;
        if (mins == 0) {
          strcpy(reply, "OK - radio watchdog disabled");
        } else {
          sprintf(reply, "OK - radio watchdog %d min", mins);
        }
      }
    }
  } else if (memcmp(config, "display.flip ", 13) == 0) {
    const char* val = &config[13];
    if (strcmp(val, "0") == 0 || strcmp(val, "off") == 0) {
      _mqtt_prefs.display_flip = 0;
    } else if (strcmp(val, "1") == 0 || strcmp(val, "on") == 0) {
      _mqtt_prefs.display_flip = 1;
    } else {
      strcpy(reply, "Error: display.flip must be 0/1 (or off/on)");
      return true;
    }
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, _mqtt_prefs.display_flip ? "OK - display rotated 180" : "OK - display upright");
  } else if (memcmp(config, "display.timeout ", 16) == 0) {
    const char* val = &config[16];
    bool all_digits = (*val != '\0');
    for (const char* sp = val; *sp; sp++) {
      if (*sp < '0' || *sp > '9') { all_digits = false; break; }
    }
    if (*val == '\0') {
      strcpy(reply, "Error: missing display.timeout seconds");
    } else if (!all_digits) {
      sprintf(reply, "Error: display.timeout must be an integer 0-%d", DISPLAY_TIMEOUT_MAX_SECS);
    } else {
      long secs = atol(val);
      if (secs > DISPLAY_TIMEOUT_MAX_SECS) {
        sprintf(reply, "Error: display.timeout must be 0-%d seconds", DISPLAY_TIMEOUT_MAX_SECS);
      } else {
        _mqtt_prefs.display_timeout_secs = (uint16_t)secs;
        if (!persistObserverPrefs(reply)) return true;
        if (secs == 0) {
          strcpy(reply, "OK - display stays on");
        } else {
          sprintf(reply, "OK - display off after %ld s", secs);
        }
      }
    }
#ifdef WITH_MQTT_BRIDGE
  } else if (strcmp(config, "mqtt.origin") == 0) {
    _mqtt_prefs.mqtt_origin[0] = '\0';
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK");
  } else if (memcmp(config, "mqtt.origin ", 12) == 0) {
    if (valueTooLong(&config[12], sizeof(_mqtt_prefs.mqtt_origin), reply, "origin")) return true;
    StrHelper::strncpy(_mqtt_prefs.mqtt_origin, &config[12], sizeof(_mqtt_prefs.mqtt_origin));
    StrHelper::stripSurroundingQuotes(_mqtt_prefs.mqtt_origin, sizeof(_mqtt_prefs.mqtt_origin));
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK");
  } else if (memcmp(config, "mqtt.iata ", 10) == 0) {
    const char* iata = &config[10];
    size_t iata_len = strlen(iata);
    if (iata_len == 0) {
      // Empty clears the region code (meshcore-topic publishing stays disabled
      // until one is set). This keeps the pre-existing "clear IATA" capability.
      _mqtt_prefs.mqtt_iata[0] = '\0';
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->restartBridge();
      strcpy(reply, "OK - IATA cleared");
    } else {
      // A region code goes straight into MQTT topic paths, so require exactly
      // three alphanumeric characters (real IATA codes are 3 letters, e.g. DEN).
      if (!mqttIataValid(iata)) {
        strcpy(reply, "Error: IATA code must be exactly 3 letters/digits (e.g. DEN)");
      } else {
        StrHelper::strncpy(_mqtt_prefs.mqtt_iata, iata, sizeof(_mqtt_prefs.mqtt_iata));
        for (int i = 0; _mqtt_prefs.mqtt_iata[i]; i++) {
          _mqtt_prefs.mqtt_iata[i] = toupper(_mqtt_prefs.mqtt_iata[i]);
        }
        if (!persistObserverPrefs(reply)) return true;
        _callbacks->restartBridge();
        strcpy(reply, "OK");
      }
    }
  } else if (memcmp(config, "mqtt.status ", 12) == 0) {
    _mqtt_prefs.mqtt_status_enabled = memcmp(&config[12], "on", 2) == 0;
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK");
  } else if (memcmp(config, "mqtt.packets ", 13) == 0) {
    _mqtt_prefs.mqtt_packets_enabled = memcmp(&config[13], "on", 2) == 0;
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK");
  } else if (memcmp(config, "mqtt.raw ", 9) == 0) {
    _mqtt_prefs.mqtt_raw_enabled = memcmp(&config[9], "on", 2) == 0;
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK");
  } else if (memcmp(config, "mqtt.tx ", 8) == 0) {
    if (memcmp(&config[8], "advert", 6) == 0) {
      _mqtt_prefs.mqtt_tx_enabled = 2;
    } else {
      _mqtt_prefs.mqtt_tx_enabled = memcmp(&config[8], "on", 2) == 0 ? 1 : 0;
    }
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK");
  } else if (memcmp(config, "mqtt.rx ", 8) == 0) {
    _mqtt_prefs.mqtt_rx_enabled = memcmp(&config[8], "on", 2) == 0 ? 1 : 0;
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK");
  } else if (memcmp(config, "mqtt.advert.verify ", 19) == 0) {
    _mqtt_prefs.mqtt_advert_verify = memcmp(&config[19], "on", 2) == 0 ? 1 : 0;
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK");
  } else if (memcmp(config, "mqtt.breaker.interval ", 22) == 0) {
    uint8_t minutes = 0;
    if (!MQTTConnectionPolicy::parseBreakerProbeMinutes(&config[22], &minutes)) {
      sprintf(reply, "Error: breaker interval must be between %u-%u minutes",
              (unsigned)MQTTConnectionPolicy::kBreakerProbeMinMinutes,
              (unsigned)MQTTConnectionPolicy::kBreakerProbeMaxMinutes);
    } else {
      _mqtt_prefs.mqtt_breaker_probe_min = minutes;
      if (!persistObserverPrefs(reply)) return true;
      // Published to the bridge only once saved, so a rolled-back value never applies.
      MQTTBridge::setBreakerProbeMinutes(minutes);
      sprintf(reply, "OK - breaker probe every %u minutes", (unsigned)minutes);
    }
  } else if (memcmp(config, "mqtt.selfheal ", 14) == 0) {
    const char* val = &config[14];
    if (strcmp(val, "on") == 0 || strcmp(val, "off") == 0) {
      // Read live by the self-heal driver on its next tick.
      _mqtt_prefs.mqtt_selfheal_enabled = val[1] == 'n' ? 1 : 0;
      if (!persistObserverPrefs(reply)) return true;
      strcpy(reply, "OK");
    } else {
      strcpy(reply, "Error: use on or off");
    }
  } else if (memcmp(config, "mqtt.interval ", 14) == 0) {
    uint32_t minutes = _atoi(&config[14]);
    if (minutes >= 1 && minutes <= 60) {
      _mqtt_prefs.mqtt_status_interval = minutes * 60000;
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->restartBridge();
      sprintf(reply, "OK - interval set to %u minutes (%lu ms), bridge restarted", minutes, (unsigned long)_mqtt_prefs.mqtt_status_interval);
    } else {
      strcpy(reply, "Error: interval must be between 1-60 minutes");
    }
#if defined(WITH_MQTT_NEIGHBORS)
  } else if (memcmp(config, "mqtt.neighbors.interval ", 24) == 0) {
    // Hours in, milliseconds stored. The 12-336h band keeps the interval under
    // INT32_MAX so the mesh's wrap-safe signed-delta millis math stays valid.
    uint32_t hours = _atoi(&config[24]);
    if (hours >= MQTT_NEIGHBORS_MIN_INTERVAL_HOURS && hours <= MQTT_NEIGHBORS_MAX_INTERVAL_HOURS) {
      _mqtt_prefs.mqtt_neighbors_interval = hours * 3600000UL;
      if (!persistObserverPrefs(reply)) return true;
      sprintf(reply, "OK - neighbors interval set to %u hours (%lu ms)", (unsigned)hours,
              (unsigned long)_mqtt_prefs.mqtt_neighbors_interval);
    } else {
      strcpy(reply, "Error: neighbors interval must be between 12-336 hours");
    }
  } else if (memcmp(config, "mqtt.neighbors ", 15) == 0) {
    // The mesh loop reads this live, so no bridge restart is needed; enabling it
    // triggers a discovery on the next eligible loop pass.
    uint8_t mode;
    if (!mqttNeighborsParseMode(&config[15], &mode)) {
      strcpy(reply, "Error: use auto, on, or off");
    } else {
      _mqtt_prefs.mqtt_neighbors_enabled = mode;
      if (!persistObserverPrefs(reply)) return true;
      strcpy(reply, "OK");
    }
#elif defined(WITH_MQTT_BRIDGE)
  } else if (memcmp(config, "mqtt.neighbors.interval ", 24) == 0 ||
             memcmp(config, "mqtt.neighbors ", 15) == 0) {
    strcpy(reply, "Err - neighbors not enabled in this build");
#endif
  } else if (memcmp(config, "mqtt.ntp ", 9) == 0) {
    const char* host = &config[9];
    while (*host == ' ') host++;
    bool clearing = strcmp(host, "none") == 0;
    if (!clearing && !mqttNtpHostnameValid(host)) {
      strcpy(reply, "Error: invalid NTP hostname");
    } else {
      if (clearing) {
        _mqtt_prefs.mqtt_ntp_server[0] = '\0';
      } else {
        StrHelper::strncpy(_mqtt_prefs.mqtt_ntp_server, host, sizeof(_mqtt_prefs.mqtt_ntp_server));
      }
      if (!persistObserverPrefs(reply)) return true;
#ifdef ESP_PLATFORM
      // Queue a sync on the MQTT task (Core 0) but do NOT block: this handler
      // runs on the Arduino loop task, shared with mesh/radio processing and the
      // web config batch, so a synchronous wait of up to 30 s would stall the
      // node. The sync runs in the background; verify with `get mqtt.ntp.diag`.
      if (!activeNetworkLink().isConnected()) {
        snprintf(reply, 160, "OK - saved (%s not connected; NTP sync pending)",
                 activeNetworkLink().mediumName());
      } else if (!_callbacks->isMqttBridgeRunning()) {
        strcpy(reply, "OK - saved (MQTT bridge not running)");
      } else if (_callbacks->syncMqttNtp()) {
        strcpy(reply, "OK - saved (NTP sync started; check 'get mqtt.ntp.diag')");
      } else {
        strcpy(reply, "OK - saved (NTP sync unavailable)");
      }
#else
      strcpy(reply, "OK - saved");
#endif
    }
  } else if (memcmp(config, "wifi.ssid ", 10) == 0) {
    if (valueTooLong(&config[10], sizeof(_mqtt_prefs.wifi_ssid), reply, "wifi.ssid")) return true;
    StrHelper::strncpy(_mqtt_prefs.wifi_ssid, &config[10], sizeof(_mqtt_prefs.wifi_ssid));
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK");
  } else if (memcmp(config, "wifi.pwd ", 9) == 0) {
    if (valueTooLong(&config[9], sizeof(_mqtt_prefs.wifi_password), reply, "wifi.pwd")) return true;
    StrHelper::strncpy(_mqtt_prefs.wifi_password, &config[9], sizeof(_mqtt_prefs.wifi_password));
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK");
  } else if (memcmp(config, "wifi.powersave ", 15) == 0) {
    uint8_t ps_value;
    if (!WifiPowerSavePolicy::parseName(&config[15], &ps_value)) {
      strcpy(reply, "Error: must be none, min, or max");
    } else {
      _mqtt_prefs.wifi_power_save = ps_value;
      if (!persistObserverPrefs(reply)) return true;
      const char* ps_name = WifiPowerSavePolicy::nameFor(ps_value);
#if defined(ESP_PLATFORM) && !defined(NETWORK_ETHERNET_ONLY)
      if (strcmp(activeNetworkLink().mediumName(), "wifi") == 0 &&
          activeNetworkLink().isConnected()) {
        // Same mapping the link applies on every association, so this cannot
        // drift back apart (see WifiPowerSavePolicy).
        esp_err_t ps_result =
            esp_wifi_set_ps((wifi_ps_type_t)WifiPowerSavePolicy::modeFor(ps_value));
        if (ps_result == ESP_OK) {
          sprintf(reply, "OK - power save set to %s", ps_name);
        } else {
          sprintf(reply, "OK - saved, but failed to apply: %d", ps_result);
        }
      } else {
        sprintf(reply, "OK - saved as %s (will apply on next WiFi connection)", ps_name);
      }
#else
      sprintf(reply, "OK - saved as %s", ps_name);
#endif
    }
  } else if (memcmp(config, "wifi.txpower ", 13) == 0) {
    uint8_t tx_value;
    if (!WifiTxPowerPolicy::parse(&config[13], &tx_value)) {
      sprintf(reply, "Error: must be default or %u..%u (dBm)",
              (unsigned)WifiTxPowerPolicy::kMinDbm, (unsigned)WifiTxPowerPolicy::kMaxDbm);
    } else {
      _mqtt_prefs.wifi_tx_power = tx_value;
      if (!persistObserverPrefs(reply)) return true;
      char stored[12];
      if (tx_value == WifiTxPowerPolicy::kBoardDefault) {
        strcpy(stored, "default");
      } else {
        sprintf(stored, "%u dBm", (unsigned)tx_value);
      }
#if defined(ESP_PLATFORM) && !defined(NETWORK_ETHERNET_ONLY)
      // The radio quantizes the request per chip, so report its readback.
      const int8_t applied = activeNetworkLink().setWifiTxPower(tx_value);
      if (applied >= 0) {
        char applied_dbm[8];
        WifiTxPowerPolicy::formatQdbm(applied_dbm, sizeof(applied_dbm), applied);
        sprintf(reply, "OK - TX power %s (applied %s dBm)", stored, applied_dbm);
      } else if (applied == WifiTxPowerPolicy::kApplyFailed) {
        // Saved; the next association retries it.
        sprintf(reply, "OK - saved as %s, but failed to apply", stored);
      } else {
        sprintf(reply, "OK - saved as %s (will apply when WiFi starts)", stored);
      }
#else
      sprintf(reply, "OK - saved as %s", stored);
#endif
    }
  } else if (memcmp(config, "timezone ", 9) == 0) {
    if (valueTooLong(&config[9], sizeof(_mqtt_prefs.timezone_string), reply, "timezone")) return true;
    StrHelper::strncpy(_mqtt_prefs.timezone_string, &config[9], sizeof(_mqtt_prefs.timezone_string));
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK");
  } else if (memcmp(config, "timezone.offset ", 16) == 0) {
    int8_t offset = _atoi(&config[16]);
    if (offset >= -12 && offset <= 14) {
      _mqtt_prefs.timezone_offset = offset;
      if (!persistObserverPrefs(reply)) return true;
      strcpy(reply, "OK");
    } else {
      strcpy(reply, "Error: timezone offset must be between -12 and +14");
    }
  } else if (config[0] == 'm' && config[1] == 'q' && config[2] == 't' && config[3] == 't' &&
             config[4] >= '1' && config[4] <= ('0' + MAX_MQTT_SLOTS) && config[5] == '.') {
    // Slot-based commands: set mqtt1.preset <name>, set mqtt1.server <host>, etc.
    int slot = config[4] - '1'; // 0-5
    const char* subcmd = &config[6];
    if (memcmp(subcmd, "preset ", 7) == 0) {
      const char* preset_name = &subcmd[7];
      // Validate preset name
      if (findMQTTPreset(preset_name) != nullptr ||
          strcmp(preset_name, MQTT_PRESET_CUSTOM) == 0 ||
          strcmp(preset_name, MQTT_PRESET_NONE) == 0) {
        // Reject duplicate presets (except "none" and "custom")
        const int dup_slot = findMQTTPreset(preset_name) == nullptr ? -1 :
            mqttAssignedPresetSlot(_mqtt_prefs.mqtt_slot_preset,
                                   preset_name, slot);
        if (dup_slot >= 0) {
          sprintf(reply, "Error: preset '%s' is already assigned to slot %d", preset_name, dup_slot + 1);
        } else {
          StrHelper::strncpy(_mqtt_prefs.mqtt_slot_preset[slot], preset_name, sizeof(_mqtt_prefs.mqtt_slot_preset[slot]));
          if (!persistObserverPrefs(reply)) return true;
          _callbacks->restartBridgeSlot(slot);
          // Check if the slot has everything it needs to connect
          const MQTTPresetDef* p = findMQTTPreset(preset_name);
          const char* slot_iata = mqttSlotIata(_mqtt_prefs.mqtt_iata, _mqtt_prefs.mqtt_slot_iata[slot]);
          if (p && p->topic_style == MQTT_TOPIC_MESHRANK && _mqtt_prefs.mqtt_slot_token[slot][0] == '\0') {
            sprintf(reply, "OK - slot %d preset: %s (run 'set mqtt%d.token <your_token>' to connect)", slot + 1, preset_name, slot + 1);
          } else if (p && p->topic_style == MQTT_TOPIC_MESHCORE &&
                     (strlen(slot_iata) == 0 || strcmp(slot_iata, "XXX") == 0)) {
            sprintf(reply, "OK - slot %d preset: %s (run 'set mqtt.iata <airport_code>' to publish)", slot + 1, preset_name);
          } else if (p && mqttPresetNeedsSlotPassword(p) &&
                     _mqtt_prefs.mqtt_slot_password[slot][0] == '\0' &&
                     !mqttPresetNeedsSlotUsername(p)) {
            sprintf(reply,
                    "OK - slot %d preset: %s (run 'set mqtt%d.password <pass>' to connect)",
                    slot + 1, preset_name, slot + 1);
          } else if (p && mqttPresetNeedsSlotCredentials(p) &&
                     (_mqtt_prefs.mqtt_slot_username[slot][0] == '\0' ||
                      _mqtt_prefs.mqtt_slot_password[slot][0] == '\0')) {
            sprintf(reply,
                    "OK - slot %d preset: %s (run 'set mqtt%d.username <user>' and 'set mqtt%d.password <pass>' to connect)",
                    slot + 1, preset_name, slot + 1, slot + 1);
          } else {
            sprintf(reply, "OK - slot %d preset: %s", slot + 1, preset_name);
          }
          // Warn when this slot won't actually connect on this hardware. The set
          // is never blocked — prefs persist so the config carries over if the
          // device is moved to a board with more slots — but flag it, or the
          // operator waits for a connection that never comes (A15). Two failure
          // modes, keyed off the same rule the bridge's setup loop uses
          // (classifySlotActivation): slots past the runtime array are never
          // tried; slots within it are skipped once more than getMaxActiveSlots()
          // are enabled (each WSS/TLS link costs ~40 KB heap).
          if (strcmp(preset_name, MQTT_PRESET_NONE) != 0) {
            bool slot_enabled[MAX_MQTT_SLOTS];
            for (int s = 0; s < MAX_MQTT_SLOTS; s++) {
              slot_enabled[s] = _mqtt_prefs.mqtt_slot_preset[s][0] != '\0' &&
                                strcmp(_mqtt_prefs.mqtt_slot_preset[s], MQTT_PRESET_NONE) != 0;
            }
            const int max_active = MQTTBridge::getMaxActiveSlots();
            const MQTTConnectionPolicy::SlotActivation act =
                MQTTConnectionPolicy::classifySlotActivation(slot, slot_enabled,
                                                             RUNTIME_MQTT_SLOTS, max_active);
            size_t used = strlen(reply);
            if (used < 158) {
              if (act == MQTTConnectionPolicy::SlotActivation::BeyondArray) {
                snprintf(reply + used, 160 - used, " (slot inactive on this hardware)");
              } else if (act == MQTTConnectionPolicy::SlotActivation::OverActiveCap) {
                snprintf(reply + used, 160 - used,
                         " (won't connect: %d-slot limit on this hardware)", max_active);
              }
            }
          }
        }
      } else {
        strcpy(reply, "Error: unknown preset. Use 'get mqtt.presets'");
      }
    } else if (memcmp(subcmd, "server ", 7) == 0) {
      if (valueTooLong(&subcmd[7], sizeof(_mqtt_prefs.mqtt_slot_host[slot]), reply, "server")) return true;
      StrHelper::strncpy(_mqtt_prefs.mqtt_slot_host[slot], &subcmd[7], sizeof(_mqtt_prefs.mqtt_slot_host[slot]));
      if (!persistObserverPrefs(reply)) return true;
      // Reconfigure the slot so the new host reaches the live connection (other
      // custom-slot setters do the same; without it the change only applies on
      // the next reboot/bridge restart).
      _callbacks->restartBridgeSlot(slot);
      strcpy(reply, "OK");
    } else if (memcmp(subcmd, "port ", 5) == 0) {
      int port = atoi(&subcmd[5]);
      if (port > 0 && port <= 65535) {
        _mqtt_prefs.mqtt_slot_port[slot] = port;
        if (!persistObserverPrefs(reply)) return true;
        _callbacks->restartBridgeSlot(slot);
        strcpy(reply, "OK");
      } else {
        strcpy(reply, "Error: port must be between 1 and 65535");
      }
    } else if (memcmp(subcmd, "username ", 9) == 0) {
      if (valueTooLong(&subcmd[9], sizeof(_mqtt_prefs.mqtt_slot_username[slot]), reply, "username")) return true;
      StrHelper::strncpy(_mqtt_prefs.mqtt_slot_username[slot], &subcmd[9], sizeof(_mqtt_prefs.mqtt_slot_username[slot]));
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->restartBridgeSlot(slot);
      strcpy(reply, "OK");
    } else if (memcmp(subcmd, "password ", 9) == 0) {
      if (valueTooLong(&subcmd[9], sizeof(_mqtt_prefs.mqtt_slot_password[slot]), reply, "password")) return true;
      StrHelper::strncpy(_mqtt_prefs.mqtt_slot_password[slot], &subcmd[9], sizeof(_mqtt_prefs.mqtt_slot_password[slot]));
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->restartBridgeSlot(slot);
      strcpy(reply, "OK");
    } else if (memcmp(subcmd, "token ", 6) == 0) {
      if (valueTooLong(&subcmd[6], sizeof(_mqtt_prefs.mqtt_slot_token[slot]), reply, "token")) return true;
      StrHelper::strncpy(_mqtt_prefs.mqtt_slot_token[slot], &subcmd[6], sizeof(_mqtt_prefs.mqtt_slot_token[slot]));
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->restartBridgeSlot(slot);
      sprintf(reply, "OK - slot %d token set", slot + 1);
    } else if (memcmp(subcmd, "topic ", 6) == 0) {
      if (strcmp(_mqtt_prefs.mqtt_slot_preset[slot], "custom") != 0) {
        sprintf(reply, "Error: topic template only applies to custom preset slots");
      } else if (valueTooLong(&subcmd[6], sizeof(_mqtt_prefs.mqtt_slot_topic[slot]), reply, "topic")) {
        return true;
      } else {
        StrHelper::strncpy(_mqtt_prefs.mqtt_slot_topic[slot], &subcmd[6], sizeof(_mqtt_prefs.mqtt_slot_topic[slot]));
        if (!persistObserverPrefs(reply)) return true;
        _callbacks->restartBridgeSlot(slot);
        sprintf(reply, "OK - slot %d topic: %s", slot + 1, _mqtt_prefs.mqtt_slot_topic[slot]);
      }
    } else if (strcmp(subcmd, "iata") == 0 || memcmp(subcmd, "iata ", 5) == 0) {
      // Per-slot region code for MeshCore-style topics. Bare or empty clears
      // the override so the slot follows mqtt.iata again.
      const char* iata = subcmd[4] == '\0' ? "" : &subcmd[5];
      if (iata[0] == '\0') {
        _mqtt_prefs.mqtt_slot_iata[slot][0] = '\0';
        if (!persistObserverPrefs(reply)) return true;
        _callbacks->restartBridgeSlot(slot);
        sprintf(reply, "OK - slot %d IATA cleared (using mqtt.iata)", slot + 1);
      } else if (!mqttIataValid(iata)) {
        strcpy(reply, "Error: IATA code must be exactly 3 letters/digits (e.g. DEN)");
      } else {
        StrHelper::strncpy(_mqtt_prefs.mqtt_slot_iata[slot], iata, sizeof(_mqtt_prefs.mqtt_slot_iata[slot]));
        for (int i = 0; _mqtt_prefs.mqtt_slot_iata[slot][i]; i++) {
          _mqtt_prefs.mqtt_slot_iata[slot][i] = toupper(_mqtt_prefs.mqtt_slot_iata[slot][i]);
        }
        if (!persistObserverPrefs(reply)) return true;
        _callbacks->restartBridgeSlot(slot);
        sprintf(reply, "OK - slot %d IATA: %s", slot + 1, _mqtt_prefs.mqtt_slot_iata[slot]);
      }
    } else if (memcmp(subcmd, "audience ", 9) == 0) {
      if (valueTooLong(&subcmd[9], sizeof(_mqtt_prefs.mqtt_slot_audience[slot]), reply, "audience")) return true;
      StrHelper::strncpy(_mqtt_prefs.mqtt_slot_audience[slot], &subcmd[9], sizeof(_mqtt_prefs.mqtt_slot_audience[slot]));
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->restartBridgeSlot(slot);
      if (_mqtt_prefs.mqtt_slot_audience[slot][0] != '\0') {
        sprintf(reply, "OK - slot %d JWT audience: %s", slot + 1, _mqtt_prefs.mqtt_slot_audience[slot]);
      } else {
        sprintf(reply, "OK - slot %d JWT audience cleared (using username/password auth)", slot + 1);
      }
    } else if (memcmp(subcmd, "audience", 8) == 0 && subcmd[8] == '\0') {
      // "set mqttN.audience" with no value — clear the audience
      _mqtt_prefs.mqtt_slot_audience[slot][0] = '\0';
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->restartBridgeSlot(slot);
      sprintf(reply, "OK - slot %d JWT audience cleared (using username/password auth)", slot + 1);
#if defined(WITH_MQTT_NEIGHBORS)
    } else if (strncmp(subcmd, "neighbors ", 10) == 0) {
      // Read live by the mesh loop; no bridge restart needed.
      uint8_t mode;
      if (!mqttNeighborsParseMode(&subcmd[10], &mode)) {
        strcpy(reply, "Error: use auto, on, or off");
      } else {
        _mqtt_prefs.mqtt_slot_neighbors[slot] = mode;
        if (!persistObserverPrefs(reply)) return true;
        sprintf(reply, "OK - slot %d neighbors: %s", slot + 1, mqttNeighborsModeName(mode));
      }
#elif defined(WITH_MQTT_BRIDGE)
    } else if (strncmp(subcmd, "neighbors ", 10) == 0) {
      strcpy(reply, "Err - neighbors not enabled in this build");
#endif
    } else if (strcmp(subcmd, "filter") == 0 ||
               strncmp(subcmd, "filter ", 7) == 0) {
      // Empty/bare input resets to the backwards-compatible all-types default.
      const char* filter_value = subcmd[6] == '\0' ? "" : &subcmd[7];
      uint16_t filter_mask = 0;
      if (!MQTTPacketFilter::parse(filter_value, &filter_mask)) {
        strcpy(reply, "Error: filter must be all, none, or a CSV of types 0-15 / names (advert,txt_msg,...)");
      } else {
        _mqtt_prefs.mqtt_slot_packet_filter[slot] = filter_mask;
        if (!persistObserverPrefs(reply)) return true;
        char filter_text[MQTTPacketFilter::kFilterTextSize];
        MQTTPacketFilter::format(filter_mask, filter_text, sizeof(filter_text));
        snprintf(reply, 160, "OK - slot %d packet types: %s", slot + 1, filter_text);
        // Slots beyond the runtime array are never published to on this board,
        // so retain the same inactive-hardware warning `preset` gives.
        if (slot >= RUNTIME_MQTT_SLOTS &&
            filter_mask != MQTTPacketFilter::kAllPacketTypes) {
          size_t used = strlen(reply);
          if (used < 158) {
            snprintf(reply + used, 160 - used,
                     " (slot inactive on this hardware)");
          }
        }
      }
    } else {
      snprintf(reply, 160, "unknown config: %s", config);
    }
  } else if (memcmp(config, "mqtt.analyzer.us ", 17) == 0) {
    const int slot = 0;
    if (memcmp(&config[17], "on", 2) == 0) {
      const int dup_slot = mqttAssignedPresetSlot(
          _mqtt_prefs.mqtt_slot_preset, "analyzer-us", slot);
      if (dup_slot >= 0) {
        sprintf(reply, "Error: preset 'analyzer-us' is already assigned to slot %d",
                dup_slot + 1);
        return true;
      }
      StrHelper::strncpy(_mqtt_prefs.mqtt_slot_preset[slot], "analyzer-us", sizeof(_mqtt_prefs.mqtt_slot_preset[slot]));
    } else {
      StrHelper::strncpy(_mqtt_prefs.mqtt_slot_preset[slot], MQTT_PRESET_NONE, sizeof(_mqtt_prefs.mqtt_slot_preset[slot]));
    }
    if (!persistObserverPrefs(reply)) return true;
    _callbacks->restartBridgeSlot(slot);
    strcpy(reply, "OK");
  } else if (memcmp(config, "mqtt.analyzer.eu ", 17) == 0) {
    const int slot = 1;
    if (memcmp(&config[17], "on", 2) == 0) {
      const int dup_slot = mqttAssignedPresetSlot(
          _mqtt_prefs.mqtt_slot_preset, "analyzer-eu", slot);
      if (dup_slot >= 0) {
        sprintf(reply, "Error: preset 'analyzer-eu' is already assigned to slot %d",
                dup_slot + 1);
        return true;
      }
      StrHelper::strncpy(_mqtt_prefs.mqtt_slot_preset[slot], "analyzer-eu", sizeof(_mqtt_prefs.mqtt_slot_preset[slot]));
    } else {
      StrHelper::strncpy(_mqtt_prefs.mqtt_slot_preset[slot], MQTT_PRESET_NONE, sizeof(_mqtt_prefs.mqtt_slot_preset[slot]));
    }
    if (!persistObserverPrefs(reply)) return true;
    _callbacks->restartBridgeSlot(slot);
    strcpy(reply, "OK");
  } else if (memcmp(config, "mqtt.owner ", 11) == 0) {
    const char* owner_key = &config[11];
    if (owner_key[0] == '\0') {
      // Owner key is optional — empty clears it (previously this errored, so a
      // set key could never be removed via the portal/CLI).
      _mqtt_prefs.mqtt_owner_public_key[0] = '\0';
      if (!persistObserverPrefs(reply)) return true;
      strcpy(reply, "OK - owner key cleared");
    } else if (mqttOwnerKeyValid(owner_key)) {
      StrHelper::strncpy(_mqtt_prefs.mqtt_owner_public_key, owner_key, sizeof(_mqtt_prefs.mqtt_owner_public_key));
      if (!persistObserverPrefs(reply)) return true;
      strcpy(reply, "OK");
    } else {
      strcpy(reply, "Error: public key must be 64 hex characters (32 bytes)");
    }
  } else if (memcmp(config, "mqtt.email ", 11) == 0) {
    if (valueTooLong(&config[11], sizeof(_mqtt_prefs.mqtt_email), reply, "email")) return true;
    StrHelper::strncpy(_mqtt_prefs.mqtt_email, &config[11], sizeof(_mqtt_prefs.mqtt_email));
    if (!persistObserverPrefs(reply)) return true;
    strcpy(reply, "OK");
#endif
  } else if (memcmp(config, "alert ", 6) == 0) {
    // set alert on|off
    const char* val = &config[6];
    if (memcmp(val, "on", 2) == 0 && (val[2] == 0 || val[2] == ' ')) {
      _mqtt_prefs.alert_enabled = 1;
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->onAlertConfigChanged();
      strcpy(reply, "OK - alerts on");
    } else if (memcmp(val, "off", 3) == 0 && (val[3] == 0 || val[3] == ' ')) {
      _mqtt_prefs.alert_enabled = 0;
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->onAlertConfigChanged();
      strcpy(reply, "OK - alerts off");
    } else {
      strcpy(reply, "Error: usage set alert on|off");
    }
  } else if (memcmp(config, "alert.psk", 9) == 0 && (config[9] == 0 || config[9] == ' ')) {
    // `set alert.psk` with no argument clears the field (alerts then disabled
    // until a new psk/hashtag is configured).
    const char* val = (config[9] == ' ') ? &config[10] : "";
    while (*val == ' ') val++;
    size_t len = strlen(val);
    if (len == 0) {
      _mqtt_prefs.alert_psk_hex[0] = '\0';
      _mqtt_prefs.alert_hashtag[0] = '\0';
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->onAlertConfigChanged();
      strcpy(reply, "OK - alert.psk cleared (alerts disabled until configured)");
    } else if (val[0] == '#') {
      strcpy(reply, "Error: use 'set alert.hashtag' for hashtag channels");
    } else if (len != 32) {
      // 16-byte channel secret = 32 hex chars. This is what the mobile app's
      // "Share Channel" emits, what `set alert.hashtag` derives, and what the
      // BANNED_ALERT_CHANNELS table holds. 32-byte channels aren't used
      // anywhere in MeshCore practice.
      strcpy(reply, "Error: PSK must be 32 hex chars (16-byte channel secret)");
    } else {
      // Validate all-hex, then normalize via fromHex/toHex so the stored
      // form is always lowercase regardless of input case.
      uint8_t raw[16];
      bool all_hex = true;
      for (size_t i = 0; i < len; i++) {
        if (!mesh::Utils::isHexChar(val[i])) { all_hex = false; break; }
      }
      if (!all_hex || !mesh::Utils::fromHex(raw, 16, val)) {
        strcpy(reply, "Error: PSK must be 32 hex chars (16-byte channel secret)");
      } else {
        char normalized[33];
        mesh::Utils::toHex(normalized, raw, 16);
        if (const char* banned = alertReporterBannedChannelMatchHex(normalized)) {
          // Refuse any key on the banned channel list (Public PSK, well-known
          // auto-responder hashtags like #test/#bot, etc.). Fault alerts on
          // those channels would spam every node in the area.
          sprintf(reply, "Error: refusing banned channel '%s'; pick a private key or hashtag", banned);
        } else {
          StrHelper::strncpy(_mqtt_prefs.alert_psk_hex, normalized, sizeof(_mqtt_prefs.alert_psk_hex));
          // The new PSK is operator-supplied, so any previously-derived
          // hashtag name is no longer accurate provenance — drop it.
          _mqtt_prefs.alert_hashtag[0] = '\0';
          if (!persistObserverPrefs(reply)) return true;
          _callbacks->onAlertConfigChanged();
          strcpy(reply, "OK - alert.psk updated");
        }
      }
    }
  } else if (memcmp(config, "alert.hashtag", 13) == 0 && (config[13] == 0 || config[13] == ' ')) {
    const char* val = (config[13] == ' ') ? &config[14] : "";
    while (*val == ' ') val++;
    size_t in_len = strlen(val);
    if (in_len == 0) {
      _mqtt_prefs.alert_psk_hex[0] = '\0';
      _mqtt_prefs.alert_hashtag[0] = '\0';
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->onAlertConfigChanged();
      strcpy(reply, "OK - alert.hashtag cleared (alerts disabled until configured)");
    } else {
      // Canonical stored form is "#name" because the leading '#' is part of
      // the sha256 input (matching the companion-app hashtag-channel
      // derivation in docs/companion_protocol.md). Accept the user typing
      // either "alerts" or "#alerts".
      char hashtag[sizeof(_mqtt_prefs.alert_hashtag)];
      size_t need = (val[0] == '#') ? in_len : in_len + 1;
      if (need >= sizeof(hashtag)) {
        strcpy(reply, "Error: hashtag too long");
      } else {
        if (val[0] == '#') {
          StrHelper::strncpy(hashtag, val, sizeof(hashtag));
        } else {
          hashtag[0] = '#';
          StrHelper::strncpy(&hashtag[1], val, sizeof(hashtag) - 1);
        }

        // Derive the channel key once: first 16 bytes of sha256("#name"),
        // store hex-encoded in alert_psk_hex. We don't re-derive on every
        // send — operators can later override with `set alert.psk` without
        // leaving stale hashtag text behind.
        uint8_t digest[32];
        mesh::Utils::sha256(digest, sizeof(digest),
                            (const uint8_t*)hashtag, (int)strlen(hashtag));
        if (const char* banned = alertReporterBannedChannelMatch(digest)) {
          // Hashtag derives to a banned key (e.g. `set alert.hashtag test`
          // hits the #test entry). Refuse before clobbering existing config.
          sprintf(reply, "Error: refusing banned channel '%s'", banned);
        } else {
          char hex[33];
          mesh::Utils::toHex(hex, digest, 16);
          StrHelper::strncpy(_mqtt_prefs.alert_hashtag, hashtag, sizeof(_mqtt_prefs.alert_hashtag));
          StrHelper::strncpy(_mqtt_prefs.alert_psk_hex, hex, sizeof(_mqtt_prefs.alert_psk_hex));
          if (!persistObserverPrefs(reply)) return true;
          _callbacks->onAlertConfigChanged();
          sprintf(reply, "OK - alert.hashtag: %s", _mqtt_prefs.alert_hashtag);
        }
      }
    }
  } else if (memcmp(config, "alert.region", 12) == 0 && (config[12] == 0 || config[12] == ' ')) {
    // `set alert.region <name>` overrides the repeater's default_scope for
    // alert sends only. `set alert.region` (no arg) clears it. The name is
    // looked up lazily via RegionMap at send time; we deliberately don't
    // mutate the region map here, so naming an unknown region is allowed
    // but will silently fall back to default_scope until the operator runs
    // `region put` for it.
    const char* val = (config[12] == ' ') ? &config[13] : "";
    while (*val == ' ') val++;
    size_t len = strlen(val);
    if (len == 0) {
      _mqtt_prefs.alert_region[0] = '\0';
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->onAlertConfigChanged();
      strcpy(reply, "OK - alert.region cleared (using default scope)");
    } else if (len >= sizeof(_mqtt_prefs.alert_region)) {
      strcpy(reply, "Error: alert.region too long");
    } else {
      StrHelper::strncpy(_mqtt_prefs.alert_region, val, sizeof(_mqtt_prefs.alert_region));
      StrHelper::stripSurroundingQuotes(_mqtt_prefs.alert_region, sizeof(_mqtt_prefs.alert_region));
      if (!persistObserverPrefs(reply)) return true;
      _callbacks->onAlertConfigChanged();
      sprintf(reply, "OK - alert.region: %s", _mqtt_prefs.alert_region);
    }
  } else if (memcmp(config, "alert.wifi ", 11) == 0) {
    int mins = (int)_atoi(&config[11]);
    if (mins < 0 || mins > 1440) {
      strcpy(reply, "Error: alert.wifi must be 0-1440 minutes (0=off)");
    } else {
      _mqtt_prefs.alert_wifi_minutes = (uint16_t)mins;
      if (!persistObserverPrefs(reply)) return true;
      sprintf(reply, "OK - alert.wifi %d min%s", mins, mins == 0 ? " (disabled)" : "");
    }
  } else if (memcmp(config, "alert.mqtt ", 11) == 0) {
    int mins = (int)_atoi(&config[11]);
    if (mins < 0 || mins > 10080) {
      strcpy(reply, "Error: alert.mqtt must be 0-10080 minutes (0=off)");
    } else {
      _mqtt_prefs.alert_mqtt_minutes = (uint16_t)mins;
      if (!persistObserverPrefs(reply)) return true;
      sprintf(reply, "OK - alert.mqtt %d min%s", mins, mins == 0 ? " (disabled)" : "");
    }
  } else if (memcmp(config, "alert.interval ", 15) == 0) {
    int mins = (int)_atoi(&config[15]);
    // Floor at 60 min: faster re-fires would let a flapping link spam the
    // mesh with a fresh GRP_TXT flood every minute — terrible for airtime.
    if (mins < 60 || mins > 10080) {
      strcpy(reply, "Error: alert.interval must be 60-10080 minutes");
    } else {
      _mqtt_prefs.alert_min_interval_min = (uint16_t)mins;
      if (!persistObserverPrefs(reply)) return true;
      sprintf(reply, "OK - alert.interval %d min", mins);
    }
  } else {
#if defined(WITH_REPEATER_POLL)
    // Revoke control sessions before acknowledging a change to key exchange settings.
    const bool was_enabled = _mqtt_prefs.poll_enabled != 0;
    const bool was_consent = _mqtt_prefs.poll_consent != 0;
    const uint8_t was_slot = _mqtt_prefs.poll_slot;
    char was_url[sizeof(_mqtt_prefs.poll_url)];
    memcpy(was_url, _mqtt_prefs.poll_url, sizeof(was_url));
#endif
    const PollSetResult poll_set = applyPollSet(&_mqtt_prefs, _callbacks, config, reply);
#if defined(WITH_REPEATER_POLL)
    if (poll_set == PollSetResult::Changed &&
        (was_enabled != (_mqtt_prefs.poll_enabled != 0) || was_consent != (_mqtt_prefs.poll_consent != 0) ||
         was_slot != _mqtt_prefs.poll_slot || memcmp(was_url, _mqtt_prefs.poll_url, sizeof(was_url)) != 0)) {
      mesh_poll::invalidateControl();
    }
#endif
    if (poll_set == PollSetResult::NotMine) {
      handled = false;
    } else if (poll_set == PollSetResult::Changed && !persistObserverPrefs(reply)) {
      return true;
    }
#if defined(WITH_REPEATER_POLL)
    if (poll_set == PollSetResult::Changed) _callbacks->onRepeaterPollSettingsChanged();
#endif
  }
  return handled;
#else
  (void)sender_timestamp; (void)config; (void)reply;
  return false;
#endif
}

#if defined(WITH_MQTT_BRIDGE) && defined(WITH_REPEATER_POLL) && defined(POLL_TEST_CONTROL_CLI)
// Run a single control session in bench builds.
static mesh_poll::ControlResult* s_bench_ctl = nullptr;
static bool s_bench_ctl_have = false;

static char benchRoleChar(uint8_t role) {
  switch (role) {
    case mesh_poll::OWNER_ROLE_POLLING: return 'P';
    case mesh_poll::OWNER_ROLE_INDEPENDENT: return 'I';
    case mesh_poll::OWNER_ROLE_STANDBY: return 'S';
    case mesh_poll::OWNER_ROLE_EXCLUDED: return 'X';
    case mesh_poll::OWNER_ROLE_PAUSED: return 'Z';
    case mesh_poll::OWNER_ROLE_DISABLED: return 'D';
    case mesh_poll::OWNER_ROLE_ABSENT: return 'A';
    default: return '?';
  }
}

static bool benchPollControlGet(const char* config, const MQTTPrefs* prefs,
                                const uint8_t* self_pub, char* reply) {
  const bool queue = strcmp(config, "poll.ctl") == 0;
  const bool show = strcmp(config, "poll.ctl.res") == 0;
  if ((!queue && !show) || !self_pub) return false;
  MQTTBridge* bridge = MQTTBridge::pollBenchInstance();
  if (!bridge) {
    strcpy(reply, "> bridge not running");
    return true;
  }
  if (!s_bench_ctl) {
    s_bench_ctl = static_cast<mesh_poll::ControlResult*>(
        heap_caps_calloc(1, sizeof(mesh_poll::ControlResult), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!s_bench_ctl) s_bench_ctl = static_cast<mesh_poll::ControlResult*>(calloc(1, sizeof(mesh_poll::ControlResult)));
    if (!s_bench_ctl) {
      strcpy(reply, "> no memory");
      return true;
    }
  }
  if (bridge->takePollControlResult(*s_bench_ctl)) {
    mesh_poll::wipeControlResult(*s_bench_ctl);   // the bench shows only the public half
    s_bench_ctl_have = true;
  }

  if (queue) {
    mesh_poll::ControlRequest* req =
        static_cast<mesh_poll::ControlRequest*>(calloc(1, sizeof(mesh_poll::ControlRequest)));
    if (!req) {
      strcpy(reply, "> no memory");
      return true;
    }
    strncpy(req->url, prefs->poll_url, sizeof(req->url) - 1);
    req->epoch = mesh_poll::controlEpoch();
    memcpy(req->observer_pub, self_pub, mesh_poll::kPubKeySize);
    req->want = mesh_poll::WANT_OWNERS | mesh_poll::WANT_POLICY | mesh_poll::WANT_SHARED_KEY;
    for (int i = 0; i < (int)(sizeof(prefs->poll_targets) / sizeof(prefs->poll_targets[0])) &&
                    req->target_count < mesh_poll::kMaxTargets; i++) {
      if (mesh_poll::targetIsEmpty(prefs->poll_targets[i])) continue;
      memcpy(req->targets[req->target_count++], prefs->poll_targets[i], mesh_poll::kPubKeySize);
    }
    const bool ok = bridge->requestPollControl(*req);
    free(req);
    strcpy(reply, ok ? "> queued" : "> busy");
    return true;
  }

  if (!s_bench_ctl_have) {
    strcpy(reply, "> no result yet");
    return true;
  }
  const mesh_poll::ControlResult& r = *s_bench_ctl;
  char roles[3 * mesh_poll::kMaxTargets + 1];
  size_t n = 0;
  for (uint8_t i = 0; i < mesh_poll::kMaxTargets; i++) {
    if (!r.owners[i].present && i > 0 && !r.owners_ok) break;
    roles[n++] = r.owners[i].present ? benchRoleChar(r.owners[i].role) : '-';
    if (r.owners[i].present && r.owners[i].role == mesh_poll::OWNER_ROLE_STANDBY) {
      roles[n++] = (char)('0' + (r.owners[i].standby_rank % 10));
    }
  }
  roles[n] = '\0';
  char pub[9];
  for (int i = 0; i < 4; i++) snprintf(pub + 2 * i, 3, "%02x", r.shared_pub[i]);
  snprintf(reply, 160,
           "> st=%d own=%d/%d [%s] pol=%d/%d v=%s pz=%d/%lu win=%lu/%lu blk=%d sh=%d/%d %s",
           r.started ? 1 : 0, (int)r.owners_status, r.owners_ok ? 1 : 0, roles,
           (int)r.policy_status, r.policy_ok ? 1 : 0, r.policy.version, r.policy.paused ? 1 : 0,
           (unsigned long)r.policy.paused_until, (unsigned long)r.policy.direct_s,
           (unsigned long)r.policy.one_hop_s, r.policy.observer_blocked ? 1 : 0,
           (int)r.shared_status, r.shared_ok ? 1 : 0, r.shared_ok ? pub : "-");
  return true;
}
#endif

bool ObserverConfig::handleGetCmd(uint32_t sender_timestamp, const char* config, char* reply) {
#ifdef WITH_MQTT_BRIDGE
  bool handled = true;
  if (memcmp(config, "snmp.community", 14) == 0) {
    sprintf(reply, "> %s", _mqtt_prefs.snmp_community);
  } else if (memcmp(config, "snmp", 4) == 0 && (config[4] == '\0' || config[4] == '\n' || config[4] == '\r')) {
    strcpy(reply, _mqtt_prefs.snmp_enabled ? "> on" : "> off");
  } else if (memcmp(config, "radio.watchdog", 14) == 0) {
    sprintf(reply, "> %d", (uint32_t)_mqtt_prefs.radio_watchdog_minutes);
  } else if (memcmp(config, "display.timeout", 15) == 0) {
    sprintf(reply, "> %d", (uint32_t)_mqtt_prefs.display_timeout_secs);
  } else if (memcmp(config, "display.flip", 12) == 0) {
    strcpy(reply, _mqtt_prefs.display_flip ? "> on" : "> off");
#ifdef WITH_MQTT_BRIDGE
  } else if (memcmp(config, "mqtt.origin", 11) == 0) {
    char effective_origin[32];
    MQTTBridge::getEffectiveMqttOrigin(_callbacks->getObserverNodeName(), &_mqtt_prefs, effective_origin, sizeof(effective_origin));
    sprintf(reply, "> %s", effective_origin);
  } else if (memcmp(config, "mqtt.iata", 9) == 0) {
    sprintf(reply, "> %s", _mqtt_prefs.mqtt_iata);
  } else if (memcmp(config, "mqtt.presets", 12) == 0 && (config[12] == '\0' || config[12] == ' ')) {
    int start = 0;
    if (config[12] == ' ') {
      const char* start_arg = &config[13];
      if (*start_arg == '\0') {
        strcpy(reply, "Error: usage get mqtt.presets [start]");
        return true;
      }
      for (const char* sp = start_arg; *sp; sp++) {
        if (*sp < '0' || *sp > '9') {
          strcpy(reply, "Error: usage get mqtt.presets [start]");
          return true;
        }
      }
      start = (int)_atoi(start_arg);
    }
    formatMQTTPresetListReply(reply, 160, start);
  } else if (memcmp(config, "crash", 5) == 0 && (config[5] == '\0' || config[5] == '\n' || config[5] == '\r')) {
    CrashReport::formatCli(reply, 160);
  } else if (memcmp(config, "mqtt.stacks", 11) == 0) {
    MQTTBridge::formatMqttStacksReply(reply, 160);
  } else if (memcmp(config, "mqtt.stats", 10) == 0) {
    MQTTBridge::formatMqttStatsReply(reply, 160);
  } else if (memcmp(config, "mqtt.status", 11) == 0) {
    MQTTBridge::formatMqttStatusReply(reply, 160, &_mqtt_prefs);
    _callbacks->appendRepeaterPollStatus(reply, 160);
  } else if (memcmp(config, "mqtt.packets", 12) == 0) {
    sprintf(reply, "> %s", _mqtt_prefs.mqtt_packets_enabled ? "on" : "off");
  } else if (memcmp(config, "mqtt.raw", 8) == 0) {
    sprintf(reply, "> %s", _mqtt_prefs.mqtt_raw_enabled ? "on" : "off");
  } else if (memcmp(config, "mqtt.tx", 7) == 0) {
    const char* tx_str = _mqtt_prefs.mqtt_tx_enabled == 2 ? "advert" : (_mqtt_prefs.mqtt_tx_enabled ? "on" : "off");
    sprintf(reply, "> %s", tx_str);
  } else if (memcmp(config, "mqtt.rx", 7) == 0) {
    sprintf(reply, "> %s", _mqtt_prefs.mqtt_rx_enabled ? "on" : "off");
  } else if (memcmp(config, "mqtt.advert.verify", 18) == 0) {
    sprintf(reply, "> %s", _mqtt_prefs.mqtt_advert_verify ? "on" : "off");
  } else if (memcmp(config, "mqtt.breaker.interval", 21) == 0) {
    sprintf(reply, "> %u minutes",
            (unsigned)(MQTTConnectionPolicy::breakerProbeMs(_mqtt_prefs.mqtt_breaker_probe_min) / 60000UL));
  } else if (memcmp(config, "mqtt.selfheal", 13) == 0) {
    const MQTTSelfHealPolicy::RtcRecord rec = ObserverSelfHealRtc::load();
    const uint8_t n = ObserverSelfHealRtc::lastCount(rec);
    if (n == 0) {
      sprintf(reply, "> %s, last: none", _mqtt_prefs.mqtt_selfheal_enabled ? "on" : "off");
    } else {
      sprintf(reply, "> %s, last: %s x%u", _mqtt_prefs.mqtt_selfheal_enabled ? "on" : "off",
              MQTTSelfHealPolicy::causeLabel(ObserverSelfHealRtc::lastCause(rec)), (unsigned)n);
    }
  } else if (memcmp(config, "mqtt.interval", 13) == 0) {
    uint32_t minutes = (_mqtt_prefs.mqtt_status_interval + 29999) / 60000;
    sprintf(reply, "> %u minutes (%lu ms)", minutes, (unsigned long)_mqtt_prefs.mqtt_status_interval);
#if defined(WITH_MQTT_NEIGHBORS)
  // Longer token first: a bare "mqtt.neighbors" (14) would otherwise swallow
  // "mqtt.neighbors.interval" since the GET tokens carry no trailing space.
  } else if (memcmp(config, "mqtt.neighbors.interval", 23) == 0) {
    uint32_t hours = (_mqtt_prefs.mqtt_neighbors_interval + 3599999) / 3600000;
    sprintf(reply, "> %u hours (%lu ms)", (unsigned)hours, (unsigned long)_mqtt_prefs.mqtt_neighbors_interval);
  } else if (memcmp(config, "mqtt.neighbors", 14) == 0) {
    if (_mqtt_prefs.mqtt_neighbors_enabled == MQTT_NEIGHBORS_AUTO) {
      sprintf(reply, "> auto (%s)",
              mqttNeighborsCollectionEnabled(&_mqtt_prefs, RUNTIME_MQTT_SLOTS) ? "active" : "inactive");
    } else {
      sprintf(reply, "> %s", mqttNeighborsModeName(_mqtt_prefs.mqtt_neighbors_enabled));
    }
#elif defined(WITH_MQTT_BRIDGE)
  } else if (memcmp(config, "mqtt.neighbors.interval", 23) == 0 ||
             memcmp(config, "mqtt.neighbors", 14) == 0) {
    strcpy(reply, "Err - neighbors not enabled in this build");
#endif
  } else if (memcmp(config, "mqtt.ntp.diag", 13) == 0 && (config[13] == '\0' || config[13] == ' ')) {
#ifdef ESP_PLATFORM
    // Connectivity probe across all configured NTP servers; never updates the clock.
    // Serial console (sender_timestamp == 0) gets a detailed table; LoRa gets a compact list.
    if (!activeNetworkLink().isConnected()) {
      snprintf(reply, 160, "Error: %s not connected",
               activeNetworkLink().mediumName());
    } else if (!_callbacks->isMqttBridgeRunning()) {
      strcpy(reply, "Error: MQTT bridge not running");
    } else if (!_callbacks->runMqttNtpDiag(reply, 160, sender_timestamp == 0)) {
      strcpy(reply, "Error: NTP diag unavailable");
    }
#else
    strcpy(reply, "Error: not supported on this platform");
#endif
  } else if (memcmp(config, "mqtt.ntp", 8) == 0 && (config[8] == '\0' || config[8] == ' ')) {
    sprintf(reply, "> %s", MQTTBridge::effectiveNtpPrimary(&_mqtt_prefs));
  } else if (config[0] == 'm' && config[1] == 'q' && config[2] == 't' && config[3] == 't' &&
             config[4] >= '1' && config[4] <= ('0' + MAX_MQTT_SLOTS) && config[5] == '.') {
    // Slot-based commands: get mqtt1.preset, get mqtt1.server, etc.
    int slot = config[4] - '1'; // 0-5
    const char* subcmd = &config[6];
    if (memcmp(subcmd, "preset", 6) == 0) {
      sprintf(reply, "> %s", _mqtt_prefs.mqtt_slot_preset[slot]);
    } else if (memcmp(subcmd, "server", 6) == 0) {
      sprintf(reply, "> %s", _mqtt_prefs.mqtt_slot_host[slot]);
    } else if (memcmp(subcmd, "port", 4) == 0) {
      sprintf(reply, "> %d", _mqtt_prefs.mqtt_slot_port[slot]);
    } else if (memcmp(subcmd, "username", 8) == 0) {
      sprintf(reply, "> %s", _mqtt_prefs.mqtt_slot_username[slot]);
    } else if (memcmp(subcmd, "password", 8) == 0) {
      // Serial only; remote sees set/unset.
      if (sender_timestamp == 0) {
        sprintf(reply, "> %s", _mqtt_prefs.mqtt_slot_password[slot]);
      } else {
        strcpy(reply, _mqtt_prefs.mqtt_slot_password[slot][0] ? "> ******** (serial only)" : "> (not set)");
      }
    } else if (memcmp(subcmd, "token", 5) == 0) {
      // Serial only; remote sees set/unset.
      if (_mqtt_prefs.mqtt_slot_token[slot][0] == '\0') {
        strcpy(reply, "> (not set)");
      } else if (sender_timestamp == 0) {
        sprintf(reply, "> %s", _mqtt_prefs.mqtt_slot_token[slot]);
      } else {
        strcpy(reply, "> ******** (serial only)");
      }
    } else if (memcmp(subcmd, "topic", 5) == 0) {
      if (_mqtt_prefs.mqtt_slot_topic[slot][0] != '\0') {
        sprintf(reply, "> %s", _mqtt_prefs.mqtt_slot_topic[slot]);
      } else {
        strcpy(reply, "> (default: meshcore/{iata}/{device}/{type})");
      }
    } else if (strcmp(subcmd, "iata") == 0) {
      if (_mqtt_prefs.mqtt_slot_iata[slot][0] != '\0') {
        sprintf(reply, "> %s", _mqtt_prefs.mqtt_slot_iata[slot]);
      } else {
        sprintf(reply, "> (not set - using mqtt.iata: %s)",
                _mqtt_prefs.mqtt_iata[0] ? _mqtt_prefs.mqtt_iata : "not set");
      }
    } else if (memcmp(subcmd, "audience", 8) == 0) {
      if (_mqtt_prefs.mqtt_slot_audience[slot][0] != '\0') {
        sprintf(reply, "> %s", _mqtt_prefs.mqtt_slot_audience[slot]);
      } else {
        strcpy(reply, "> (not set - custom slots use username/password auth)");
      }
#if defined(WITH_MQTT_NEIGHBORS)
    } else if (strcmp(subcmd, "neighbors") == 0) {
      // Show the setting and whether periodic snapshots reach this slot.
      sprintf(reply, "> %s (periodic: %s)",
              mqttNeighborsModeName(_mqtt_prefs.mqtt_slot_neighbors[slot]),
              mqttNeighborsSlotWants(&_mqtt_prefs, slot, true) ? "yes" : "no");
#elif defined(WITH_MQTT_BRIDGE)
    } else if (strcmp(subcmd, "neighbors") == 0) {
      strcpy(reply, "Err - neighbors not enabled in this build");
#endif
    } else if (strcmp(subcmd, "filter") == 0) {
      char filter_text[MQTTPacketFilter::kFilterTextSize];
      if (MQTTPacketFilter::format(_mqtt_prefs.mqtt_slot_packet_filter[slot],
                                   filter_text, sizeof(filter_text))) {
        snprintf(reply, 160, "> %s", filter_text);
      } else {
        strcpy(reply, "Error: invalid stored packet filter");
      }
    } else if (memcmp(subcmd, "diag", 4) == 0) {
      MQTTBridge::formatSlotDiagReply(reply, 160, slot);
    } else {
      snprintf(reply, 160, "??: %s", config);
    }
  } else if (memcmp(config, "wifi.ssid", 9) == 0) {
    sprintf(reply, "> %s", _mqtt_prefs.wifi_ssid);
  } else if (memcmp(config, "wifi.pwd", 8) == 0) {
    // Serial only (WiFi creds grant LAN access); remote sees set/unset.
    if (sender_timestamp == 0) {
      sprintf(reply, "> %s", _mqtt_prefs.wifi_password);
    } else {
      strcpy(reply, _mqtt_prefs.wifi_password[0] ? "> ******** (serial only)" : "> (not set)");
    }
  } else if (strcmp(config, "link.diag") == 0) {
    activeNetworkLink().formatDiagnostics(reply, 160);
  } else if (strcmp(config, "link.dns") == 0) {
    activeNetworkLink().formatDns(reply, 160);
#ifdef ESP_PLATFORM
  } else if (strcmp(config, "link.ping") == 0) {
    LinkPing::formatStatus(reply, 160);
#endif
  } else if (memcmp(config, "link.status", 11) == 0 ||
             memcmp(config, "wifi.status", 11) == 0) {
    NetworkLink& network = activeNetworkLink();
    const bool wifi_alias = config[0] == 'w';
    if (wifi_alias && strcmp(network.mediumName(), "wifi") != 0) {
      snprintf(reply, 160, "> n/a (%s selected; use get link.status)",
               network.mediumName());
      return true;
    }
    const bool connected = network.isConnected();
    if (connected) {
      const int signal = network.rssi();
      if (wifi_alias) {
        snprintf(reply, 160, "> %s, IP: %s, RSSI: %d dBm",
                 network.statusName(), network.localIP().toString().c_str(), signal);
      } else if (signal == INT_MIN) {
        snprintf(reply, 160, "> %s: connected, IP: %s", network.mediumName(),
                 network.localIP().toString().c_str());
      } else {
        snprintf(reply, 160, "> %s: connected, IP: %s, RSSI: %d dBm",
                 network.mediumName(), network.localIP().toString().c_str(), signal);
      }
#ifdef WITH_MQTT_BRIDGE
      unsigned long connect_at = MQTTBridge::getWifiConnectedAtMillis();
      if (connect_at != 0) {
        unsigned long uptime_ms = millis() - connect_at;
        unsigned long uptime_sec = uptime_ms / 1000;
        unsigned long d = uptime_sec / 86400;
        unsigned long h = (uptime_sec % 86400) / 3600;
        unsigned long m = (uptime_sec % 3600) / 60;
        unsigned long s = uptime_sec % 60;
        // reply points at the caller's char[160] command buffer (see main.cpp);
        // compute the actual remaining space instead of assuming 128.
        const size_t kReplyBufSize = 160;
        size_t len = strlen(reply);
        const size_t reply_remaining = (len < kReplyBufSize) ? (kReplyBufSize - len) : 0;
        if (d > 0) {
          snprintf(reply + len, reply_remaining, ", uptime: %lud %luh %lum %lus", d, h, m, s);
        } else if (h > 0) {
          snprintf(reply + len, reply_remaining, ", uptime: %luh %lum %lus", h, m, s);
        } else if (m > 0) {
          snprintf(reply + len, reply_remaining, ", uptime: %lum %lus", m, s);
        } else {
          snprintf(reply + len, reply_remaining, ", uptime: %lus", s);
        }
      }
#endif
    } else {
#ifdef WITH_MQTT_BRIDGE
      uint8_t reason = network.lastDisconnectReason();
      if (reason != 0) {
        const char* desc = MQTTBridge::wifiReasonStr(reason);
        if (desc) {
          if (wifi_alias) {
            sprintf(reply, "> %s: %s (reason: %d)", network.statusName(), desc, reason);
          } else {
            sprintf(reply, "> %s: %s (reason: %d)", network.mediumName(), desc, reason);
          }
        } else {
          if (wifi_alias) {
            sprintf(reply, "> %s: reason %d", network.statusName(), reason);
          } else {
            sprintf(reply, "> %s: reason %d", network.mediumName(), reason);
          }
        }
      } else {
        if (wifi_alias) {
          sprintf(reply, "> %s (code: %d)", network.statusName(), network.statusCode());
        } else {
          sprintf(reply, "> %s: %s", network.mediumName(), network.statusName());
        }
      }
#else
      if (wifi_alias) {
        sprintf(reply, "> %s (code: %d)", network.statusName(), network.statusCode());
      } else {
        sprintf(reply, "> %s: %s", network.mediumName(), network.statusName());
      }
#endif
    }
  } else if (memcmp(config, "wifi.powersave", 14) == 0) {
    sprintf(reply, "> %s", WifiPowerSavePolicy::nameFor(_mqtt_prefs.wifi_power_save));
  } else if (memcmp(config, "wifi.txpower", 12) == 0) {
    char stored[12];
    if (_mqtt_prefs.wifi_tx_power == WifiTxPowerPolicy::kBoardDefault) {
      strcpy(stored, "default");
    } else {
      sprintf(stored, "%u dBm", (unsigned)_mqtt_prefs.wifi_tx_power);
    }
#if defined(ESP_PLATFORM) && !defined(NETWORK_ETHERNET_ONLY)
    const int8_t applied = activeNetworkLink().appliedWifiTxPower();
    if (applied >= 0) {
      char applied_dbm[8];
      WifiTxPowerPolicy::formatQdbm(applied_dbm, sizeof(applied_dbm), applied);
      sprintf(reply, "> %s, applied %s dBm", stored, applied_dbm);
    } else {
      sprintf(reply, "> %s, not applied yet (WiFi off)", stored);
    }
#else
    sprintf(reply, "> %s", stored);
#endif
  } else if (memcmp(config, "timezone.offset", 15) == 0) {
    // Must precede the "timezone" (8-byte) check below — that prefix-matches
    // "timezone.offset" too, so the more-specific key has to come first or
    // `get timezone.offset` returns the string and never the offset (A3).
    sprintf(reply, "> %d", _mqtt_prefs.timezone_offset);
  } else if (memcmp(config, "timezone", 8) == 0) {
    sprintf(reply, "> %s", _mqtt_prefs.timezone_string);
  } else if (memcmp(config, "mqtt.analyzer.us", 17) == 0) {
    sprintf(reply, "> %s", strcmp(_mqtt_prefs.mqtt_slot_preset[0], "analyzer-us") == 0 ? "on" : "off");
  } else if (memcmp(config, "mqtt.analyzer.eu", 17) == 0) {
    sprintf(reply, "> %s", strcmp(_mqtt_prefs.mqtt_slot_preset[1], "analyzer-eu") == 0 ? "on" : "off");
  } else if (sender_timestamp == 0 && memcmp(config, "mqtt.owner", 10) == 0) {
    if (_mqtt_prefs.mqtt_owner_public_key[0] != '\0') {
      sprintf(reply, "> %s", _mqtt_prefs.mqtt_owner_public_key);
    } else {
      strcpy(reply, "> (not set)");
    }
  } else if (sender_timestamp == 0 && memcmp(config, "mqtt.email", 10) == 0) {
    if (_mqtt_prefs.mqtt_email[0] != '\0') {
      sprintf(reply, "> %s", _mqtt_prefs.mqtt_email);
    } else {
      strcpy(reply, "> (not set)");
    }
  } else if (memcmp(config, "mqtt.config.valid", 17) == 0) {
    bool valid = MQTTBridge::isConfigValid(&_mqtt_prefs);
    sprintf(reply, "> %s", valid ? "valid" : "invalid");
#endif
  } else if (memcmp(config, "alert.hashtag", 13) == 0) {
    sprintf(reply, "> %s", _mqtt_prefs.alert_hashtag[0] ? _mqtt_prefs.alert_hashtag : "(unset)");
  } else if (sender_timestamp == 0 && memcmp(config, "alert.psk", 9) == 0) {  // from serial command line only
    sprintf(reply, "> %s", _mqtt_prefs.alert_psk_hex[0] ? _mqtt_prefs.alert_psk_hex : "(unset)");
  } else if (memcmp(config, "alert.region", 12) == 0) {
    sprintf(reply, "> %s", _mqtt_prefs.alert_region[0] ? _mqtt_prefs.alert_region : "(unset, using default scope)");
  } else if (memcmp(config, "alert.wifi", 10) == 0) {
    sprintf(reply, "> %u min%s", (unsigned)_mqtt_prefs.alert_wifi_minutes,
            _mqtt_prefs.alert_wifi_minutes == 0 ? " (disabled)" : "");
  } else if (memcmp(config, "alert.mqtt", 10) == 0) {
    sprintf(reply, "> %u min%s", (unsigned)_mqtt_prefs.alert_mqtt_minutes,
            _mqtt_prefs.alert_mqtt_minutes == 0 ? " (disabled)" : "");
  } else if (memcmp(config, "alert.interval", 14) == 0) {
    sprintf(reply, "> %u min", (unsigned)_mqtt_prefs.alert_min_interval_min);
  } else if (memcmp(config, "alert", 5) == 0 && (config[5] == 0 || config[5] == '\n' || config[5] == '\r')) {
    sprintf(reply, "> %s", _mqtt_prefs.alert_enabled ? "on" : "off");
#if defined(WITH_REPEATER_POLL) && defined(POLL_TEST_CONTROL_CLI)
  } else if ((strcmp(config, "poll.ctl") == 0 || strcmp(config, "poll.ctl.res") == 0) &&
             _callbacks->repeaterPollControlPending()) {
    strcpy(reply, "> busy");   // the poller's own session owns the mailbox until it is answered
  } else if (benchPollControlGet(config, &_mqtt_prefs, _callbacks->pollObserverPublicKey(), reply)) {
    // bench only
#endif
  } else if (applyPollGet(&_mqtt_prefs, _callbacks, config, reply)) {
    // The poller handles the remaining live queries.
  } else {
    handled = false;
  }
  return handled;
#else
  (void)sender_timestamp; (void)config; (void)reply;
  return false;
#endif
}

bool ObserverConfig::handleCommand(uint32_t sender_timestamp, char* command, char* reply) {
#ifdef WITH_MQTT_BRIDGE
#ifdef ESP_PLATFORM
  const int recovery = mqttRecoverySlot(command, MAX_MQTT_SLOTS);
  if (recovery >= 0) {
    if (_callbacks->isDeferredOtaUpdatePending()) {
      strcpy(reply, "ERR: OTA update pending");
    } else {
      MQTTBridge::requestSlotRecovery(recovery, reply, 160);
    }
    return true;
  }
  if (strncmp(command, "ping", 4) == 0 && (command[4] == '\0' || command[4] == ' ')) {
    LinkPing::start(command + 4, reply, 160, sender_timestamp == 0);
    return true;
  }
#endif
#if defined(ESP_PLATFORM) && defined(TEST_LINK_STALL)
  if (sender_timestamp == 0 && strcmp(command, "test link.stall") == 0) {
    strcpy(reply, activeNetworkLink().testLinkStall()
                    ? "OK - DNS set to 192.0.2.1" : "ERR: Wi-Fi DNS test unavailable");
    return true;
  }
#endif
  if (memcmp(command, "clear crash", 11) == 0) {
    strcpy(reply, CrashReport::clear() ? "OK - crash dump cleared" : "ERR: crash dump erase failed");
    return true;
  } else if (memcmp(command, "tls.bundletest ", 15) == 0) {
#ifdef ESP_PLATFORM
    if (!activeNetworkLink().isConnected()) {
      snprintf(reply, 160, "ERR: %s not connected",
               activeNetworkLink().mediumName());
    } else {
      size_t bundle_len = 0;
      if (rootca_crt_bundle_start != nullptr &&
          rootca_crt_bundle_end != nullptr &&
          rootca_crt_bundle_end > rootca_crt_bundle_start) {
        bundle_len = static_cast<size_t>(rootca_crt_bundle_end - rootca_crt_bundle_start);
      }
      if (bundle_len == 0) {
        strcpy(reply, "ERR: no embedded cert bundle");
      } else {
        char host[96];
        uint16_t port = 443;
        if (!parseTlsBundleTarget(command + 15, host, sizeof(host), &port)) {
          strcpy(reply, "ERR: usage tls.bundletest <host[:port]|url>");
        } else {
          WiFiClientSecure client;
#if ESP_ARDUINO_VERSION_MAJOR >= 3
          client.setCACertBundle(rootca_crt_bundle_start, bundle_len);
#else
          client.setCACertBundle(rootca_crt_bundle_start);
#endif
          client.setTimeout(8000);
          bool ok = client.connect(host, port);
          if (ok) {
            client.stop();
            snprintf(reply, 160, "OK: TLS bundle verified %s:%u", host, (unsigned)port);
          } else {
            snprintf(reply, 160, "ERR: TLS bundle failed %s:%u", host, (unsigned)port);
          }
        }
      }
    }
#else
    strcpy(reply, "ERR: unsupported on this platform");
#endif
    return true;
  } else if (memcmp(command, "ota check", 9) == 0 || memcmp(command, "ota update", 10) == 0) {
    // Observer pull-OTA: fetch this variant's build from the baked-in manifest
    // and flash it. Intentionally a separate command from "start ota" (the
    // manual ElegantOTA web-upload SoftAP) so a remote/online update is never
    // triggered by someone expecting to hand-upload a binary.
    //   ota check  -> report available build, do not flash
    //   ota update -> download and flash, then reboot
#if defined(WITH_MQTT_BRIDGE) && defined(OTA_MANIFEST_BASE)
    if (!activeNetworkLink().isConnected()) {
      snprintf(reply, 160, "ERR: %s not connected",
               activeNetworkLink().mediumName());
    } else if (memcmp(command, "ota check", 9) == 0) {
      if (_callbacks->isDeferredOtaUpdatePending()) {
        strcpy(reply, "ERR: OTA update pending; retry check later");
      } else {
        _board->otaCheck(*_ota_channel, _callbacks->getFirmwareVer(), reply,
                         sender_timestamp == 0);
      }
    } else {
      // `ota update`: cheap pre-check first (plain HTTP, bridge stays up). Only
      // schedule the real update — which tears the bridge down, flashes, and
      // reboots — when an applicable build actually exists. otaFromManifest(dry)
      // returns true iff so; otherwise it leaves the explanation (up to date /
      // cable flash / error) in reply, which we send without disturbing the
      // bridge or misleading the user with a "Beginning update..." that no-ops.
      if (_board->otaFromManifest(ota_resolve_base(*_ota_channel), _callbacks->getFirmwareVer(), true, reply)) {
        // reply now holds "update available: <cur> -> <target> (N behind|new base)",
        // where <target> is "vX.Y.Z.B (hash)". Pull <target> out for a friendlier
        // start message. The "-> " ... trailing " (" framing is produced by
        // ESP32Board::otaFromManifestImpl; <target> ends at the LAST " (" (the
        // "(N behind)"/"(new base)" suffix), since the version's own hash-paren
        // comes before it.
        char target[48] = {0};
        const char* arrow = strstr(reply, "-> ");
        if (arrow) {
          arrow += 3;
          const char* suffix = nullptr;
          for (const char* p = arrow; (p = strstr(p, " (")) != nullptr; p++) suffix = p;
          size_t len = suffix ? (size_t)(suffix - arrow) : strlen(arrow);
          if (len >= sizeof(target)) len = sizeof(target) - 1;
          memcpy(target, arrow, len);
          target[len] = 0;
        }
        // Update is DEFERRED so this ack goes out over the mesh before the flash
        // blocks the loop and reboots (the app loop runs it shortly).
        if (_callbacks->beginDeferredOtaUpdate()) {
#if OTA_DISPLAY_FEEDBACK
          OtaDisplay::begin(OtaDisplay::Source::Manifest);
#endif
          if (target[0]) {
            snprintf(reply, 160, "Updating to %s; reboots when done (~30s offline). Check 'ver' after.", target);
          } else {
            strcpy(reply, "Beginning update... (node will reboot if successful)");
          }
        } else {
          strcpy(reply, "ERR: online OTA not available");
        }
      }
    }
#else
    strcpy(reply, "ERR: online OTA not supported on this build");
#endif
    return true;
  } else if (memcmp(command, "ota branch", 10) == 0 && (command[10] == 0 || command[10] == ' ')) {
    // Switch (or report) the OTA release channel this device pulls from. The
    // selection is persisted (NodePrefs::ota_channel) and resolved to a baked-in
    // base URL by ota_resolve_base(); it changes only WHERE updates are fetched,
    // never the running image's reported version. Reachable from any admin path,
    // same as `ota update`.
#if defined(WITH_MQTT_BRIDGE) && defined(OTA_MANIFEST_BASE)
    const char* arg = command + 10;
    while (*arg == ' ') arg++;
    if (*arg == 0) {
      snprintf(reply, 160, "channel: %s (build: %s), base %s",
               ota_channel_name(*_ota_channel), ota_native_channel_name(),
               ota_resolve_base(*_ota_channel));
    } else {
      uint8_t ch;
      if (!ota_parse_channel(arg, &ch)) {
        strcpy(reply, "ERR: usage ota branch [prod|beta|poll|default] (aliases: stable, dev)");
      } else if (ch == OTA_CH_POLL && !ota_poll_available()) {
        strcpy(reply, "ERR: poll OTA unavailable for this firmware variant");
      } else {
        *_ota_channel = ch;
        _callbacks->saveNodePrefs();
        snprintf(reply, 160, "channel set to %s, base %s; run ota update to switch",
                 ota_channel_name(ch), ota_resolve_base(ch));
      }
    }
#else
    strcpy(reply, "ERR: online OTA not supported on this build");
#endif
    return true;
  } else if (memcmp(command, "start webconfig", 15) == 0 && (command[15] == 0 || command[15] == ' ')) {
    // Web config portal: `start webconfig` binds to the LAN IP (or raises the
    // setup AP when WiFi is unconfigured); `start webconfig ap` forces the AP.
    bool force_ap = (command[15] == ' ' && strcmp(&command[16], "ap") == 0);
    if (command[15] == ' ' && !force_ap) {
      strcpy(reply, "ERR: usage start webconfig [ap]");
    } else if (!_callbacks->startWebConfig(force_ap, reply)) {
      strcpy(reply, "ERR: webconfig not supported on this build");
    }
    return true;
  } else if (strcmp(command, "stop webconfig") == 0) {
    if (!_callbacks->stopWebConfig(reply)) {
      strcpy(reply, "ERR: webconfig not supported on this build");
    }
    return true;
  } else if (memcmp(command, "alert test", 10) == 0 && (command[10] == 0 || command[10] == ' ')) {
    // Send a one-off test alert on the configured alert channel.
    const char* extra = command[10] == ' ' ? &command[11] : "";
    char text[120];
    if (*extra) {
      snprintf(text, sizeof(text), "[test] %s", extra);
    } else {
      strcpy(text, "[test] alert channel ok");
    }
    if (!_mqtt_prefs.alert_psk_hex[0]) {
      strcpy(reply, "Error: alert channel not configured (set alert.psk or set alert.hashtag)");
    } else {
      bool ok = _callbacks->sendAlertText(text);
      if (!ok) {
        strcpy(reply, "Error: alert send failed (bad PSK or PUBLIC key refused?)");
      } else if (!_mqtt_prefs.alert_enabled) {
        // `alert test` deliberately bypasses the master switch, so a successful
        // send here does NOT mean automatic WiFi/MQTT/OTA alerts will fire — those
        // gate on `alert on`. Flag it so a working test can't give false confidence.
        strcpy(reply, "OK - test sent, but automatic alerts are OFF (run 'set alert on')");
      } else {
        strcpy(reply, "OK - alert sent");
      }
    }
    return true;
  }
  // The poller handles runtime commands such as poll enable and poll now.
  if (handlePollObserverCommand(command, reply)) return true;
  return false;
#else
  (void)sender_timestamp; (void)command; (void)reply;
  return false;
#endif
}

#ifdef WITH_MQTT_BRIDGE
bool ObserverConfig::handlePollObserverCommand(const char* command, char* reply) {
  if (strncmp(command, "poll", 4) != 0) return false;
  if (command[4] != '\0' && command[4] != ' ') return false;
  const char* rest = command + 4;
  while (*rest == ' ') rest++;
  if (*rest == '\0') return false;

  char verb[16];
  size_t vi = 0;
  while (rest[vi] && rest[vi] != ' ' && vi + 1 < sizeof(verb)) {
    verb[vi] = rest[vi];
    vi++;
  }
  verb[vi] = '\0';
  if (rest[vi] && rest[vi] != ' ') return false;
  const char* arg = rest + vi;
  while (*arg == ' ') arg++;

  const bool known = strcmp(verb, "add") == 0 || strcmp(verb, "remove") == 0 ||
                     strcmp(verb, "clear") == 0 || strcmp(verb, "list") == 0 ||
                     strcmp(verb, "pw") == 0;
  if (!known) return false;

  if (!_callbacks->supportsRepeaterPoll()) {
    strcpy(reply, "Error: not supported on this build");
    return true;
  }

  char key[80];
  bool extra = false;
  if (strcmp(verb, "list") == 0) {
    if (arg[0] != '\0') {
      strcpy(reply, "Error: usage poll list");
      return true;
    }
    if (!mesh_poll::formatTargetList(_mqtt_prefs.poll_targets, _mqtt_prefs.poll_pw_mode, reply, 160)) {
      strcpy(reply, "Error: poll list too long");
    }
    return true;
  }

  ObserverPrefsRollbackScope rollback(&_observer_prefs_rollback, _mqtt_prefs, true);
  if (!rollback.available()) {
    strcpy(reply, "Error: insufficient memory to update observer setting");
    return true;
  }

  bool changed = false;
  if (strcmp(verb, "clear") == 0) {
    if (arg[0] != '\0') {
      strcpy(reply, "Error: usage poll clear");
      return true;
    }
    mesh_poll::clearTargets(_mqtt_prefs.poll_targets, _mqtt_prefs.poll_pw_mode, _mqtt_prefs.poll_pw);
    strcpy(reply, "OK");
    changed = true;
  } else if (strcmp(verb, "add") == 0) {
    int matches = -1;
    const bool word_ok = pollCopyWord(arg, key, sizeof(key), &extra) && !extra;
    if (word_ok && strlen(key) < 64) {
      // A shorter word is a neighbor key prefix; it must name exactly one heard neighbor.
      uint8_t pub[MQTT_POLL_PUBKEY_SIZE];
      matches = _callbacks->resolveRepeaterPollPrefix(key, pub);
      if (matches == 1) mesh_poll::formatTargetHex(pub, key);
    }
    if (!word_ok) {
      strcpy(reply, "Error: key must be 64 hex chars or a neighbor prefix");
    } else if (matches == 0) {
      strcpy(reply, "Error: no heard neighbor has that prefix");
    } else if (matches > 1) {
      snprintf(reply, 160, "Error: prefix matches %d neighbors", matches);
    } else if (!pollRoomFor(_callbacks, key)) {
      strcpy(reply, "Error: no room left to keep removed targets' admin stops; clear one with poll enable <key>");
    } else {
      const mesh_poll::TargetEdit edit =
          mesh_poll::addTarget(_mqtt_prefs.poll_targets, _mqtt_prefs.poll_pw_mode, _mqtt_prefs.poll_pw, key);
      if (edit == mesh_poll::TargetEdit::Ok) {
        strcpy(reply, "OK");
        changed = true;
      } else {
        pollKeyError(edit, reply, true);
      }
    }
  } else if (strcmp(verb, "remove") == 0) {
    if (!pollCopyWord(arg, key, sizeof(key), &extra) || extra) {
      strcpy(reply, "Error: key must be hex");
    } else {
      const mesh_poll::TargetEdit edit =
          mesh_poll::removeTarget(_mqtt_prefs.poll_targets, _mqtt_prefs.poll_pw_mode, _mqtt_prefs.poll_pw, key);
      if (edit == mesh_poll::TargetEdit::Ok) {
        strcpy(reply, "OK");
        changed = true;
      } else {
        pollKeyError(edit, reply, false);
      }
    }
  } else {
    if (!pollCopyWord(arg, key, sizeof(key), &extra) || !extra) {
      strcpy(reply, "Error: usage poll pw <key> auto|blank|hello|set <password>");
    } else {
      const char* mode_text = arg;
      while (*mode_text && *mode_text != ' ') mode_text++;
      while (*mode_text == ' ') mode_text++;
      uint8_t mode = 0;
      if (pollToken(mode_text, "set")) {
        // The password is never echoed back, not even in an error.
        char password[MQTT_POLL_PW_MAX_LEN + 2];
        bool more = false;
        const bool word_ok =
            pollCopyWord(pollValue(mode_text, "set"), password, sizeof(password), &more) && !more;
        const mesh_poll::TargetEdit edit =
            word_ok ? mesh_poll::setTargetPassword(_mqtt_prefs.poll_targets, _mqtt_prefs.poll_pw_mode,
                                              _mqtt_prefs.poll_pw, key, password)
                    : mesh_poll::TargetEdit::BadPassword;
        mesh_poll::detail::wipe(password, sizeof(password));
        if (edit == mesh_poll::TargetEdit::Ok) {
          strcpy(reply, "OK");
          changed = true;
        } else {
          pollKeyError(edit, reply, false);
        }
      } else if (!mesh_poll::parsePwMode(mode_text, &mode)) {
        strcpy(reply, "Error: use auto, blank, hello, or set <password>");
      } else {
        const mesh_poll::TargetEdit edit = mesh_poll::setTargetPwMode(
            _mqtt_prefs.poll_targets, _mqtt_prefs.poll_pw_mode, _mqtt_prefs.poll_pw, key, mode);
        if (edit == mesh_poll::TargetEdit::Ok) {
          strcpy(reply, "OK");
          changed = true;
        } else {
          pollKeyError(edit, reply, false);
        }
      }
    }
  }
  if (changed && !persistObserverPrefs(reply)) return true;
  return true;
}
#endif
#endif  // WITH_MQTT_BRIDGE
