#include "MQTTBridge.h"
#include "MQTTErrorLabels.h"
#include "../WifiPowerSavePolicy.h"
#include "../MQTTConnectionPolicy.h"
#include "../NtpClockSync.h"
#include "../NtpSyncPolicy.h"
#include "../NtpValidation.h"
#include "../MQTTMessageBuilder.h"
#include "../ObserverSelfHealRtc.h"
#include "../MQTTNeighborsPolicy.h"
#include "../MQTTPacketQueuePolicy.h"
#include "../MQTTReplyFormat.h"
#include "../MQTTRuntimeBufferLifecycle.h"
#include "../MQTTTopicRouter.h"
#include "../AdvertSignature.h"
#include "../TxtDataHelpers.h"
#include "../CrashReport.h"
#if defined(WITH_REPEATER_POLL)
#include "../poll/PollControlClient.h"
#include "../poll/PollPublishAuth.h"
#include "../poll/PollReadings.h"
#include "../poll/PollRegistration.h"
static_assert(kMQTTPollReadingJsonMax >= mesh_poll::kReadingJsonMax, "the reading box must take the builder's worst case");
#endif
#include <WiFiUdp.h>
#include <Timezone.h>
#include <time.h>
#include <sys/time.h>
#include <math.h>
#include <new>

#ifdef WITH_SNMP
#include "../SNMPAgent.h"
#endif

#ifdef ESP_PLATFORM
#ifndef NETWORK_ETHERNET_ONLY
#include <esp_wifi.h>
#endif
#include <esp_tls_errors.h>  // not esp_tls.h: its sys/poll.h clashes with namespace mesh_poll
#include <esp_random.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <mbedtls/platform.h>
#endif

// Effective MQTT origin: empty mqtt_origin follows node_name; otherwise mqtt_origin override (quotes stripped).
static void applyEffectiveOrigin(const char* node_name, const MQTTPrefs* obs, char* dest, size_t dest_size) {
  if (!node_name || !obs || !dest || dest_size == 0) return;
  if (obs->mqtt_origin[0] == '\0') {
    strncpy(dest, node_name, dest_size - 1);
  } else {
    strncpy(dest, obs->mqtt_origin, dest_size - 1);
  }
  dest[dest_size - 1] = '\0';
  StrHelper::stripSurroundingQuotes(dest, dest_size);
}

// Outlives a bridge restart: the RTC keeps the time once it was set.
static std::atomic<bool> s_ntp_time_applied{false};

static const char* const kNtpBuiltinFallbacks[] = {
  "pool.ntp.org",
  "time.google.com",
  "time.cloudflare.com",
  "time.aws.com",
  "time.nist.gov",
};
static constexpr size_t kNtpBuiltinFallbackCount =
    sizeof(kNtpBuiltinFallbacks) / sizeof(kNtpBuiltinFallbacks[0]);
static_assert(MQTTBridge::kMaxNtpServers >= 1 + (int)kNtpBuiltinFallbackCount,
              "kMaxNtpServers must hold the custom primary plus all built-in fallbacks");

// Shared so the retry loop can recognise "this name did not resolve" by pointer
// and stop retrying: nothing was sent, so a second attempt changes nothing.
// Detailed per-server table for the serial console.
static void printNtpDiagTable(const char* label, const NtpDiagPolicy::NtpDiagResult* results, int count) {
  Serial.printf("NTP diag %s - %d server(s):\r\n", label, count);
  for (int i = 0; i < count; i++) {
    const NtpDiagPolicy::NtpDiagResult& r = results[i];
    if (r.ok) {
      time_t t = (time_t)r.epoch;
      struct tm tmv;
      gmtime_r(&t, &tmv);   // caller-owned storage: gmtime()'s buffer is shared
      Serial.printf("  %-20s OK    %04d-%02d-%02d %02d:%02d:%02d UTC\r\n",
                    r.server, tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                    tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    } else {
      Serial.printf("  %-20s FAIL  %s\r\n", r.server, r.why ? r.why : "no reply");
    }
  }
}

static const char* const kNtpDnsFailedReason = "DNS failed";

static int fillNtpServerList(const MQTTPrefs* prefs, const char* servers[]) {
  return NtpSyncPolicy::fillNtpServerList(
      prefs ? prefs->mqtt_ntp_server : nullptr, kNtpBuiltinFallbacks, kNtpBuiltinFallbackCount,
      servers, MQTTBridge::kMaxNtpServers);
}

const char* MQTTBridge::effectiveNtpPrimary(const MQTTPrefs* obs) {
  return NtpSyncPolicy::effectiveNtpPrimary(obs ? obs->mqtt_ntp_server : nullptr,
                                           kNtpBuiltinFallbacks[0]);
}

void MQTTBridge::refreshOriginFromPrefs() {
  if (!_host) return;
  applyEffectiveOrigin(_host->getObserverNodeName(), _obs, _origin, sizeof(_origin));
}

void MQTTBridge::getEffectiveMqttOrigin(const char* node_name, const MQTTPrefs* obs, char* buf, size_t buf_size) {
  if (!buf || buf_size == 0) return;
  if (!node_name || !obs) {
    buf[0] = '\0';
    return;
  }
  applyEffectiveOrigin(node_name, obs, buf, buf_size);
}

static bool isNetworkConfigValid(const MQTTPrefs* obs) {
  return obs && activeNetworkLink().configValid(obs->wifi_ssid);
}

#ifdef WITH_MQTT_BRIDGE

// A custom slot endpoint is complete if a port is set, or if the host is a
// full URI with a scheme (esp-mqtt applies scheme default ports, and the URI
// builder in setupSlot() preserves any embedded port/path).
static bool customEndpointComplete(const char* host, uint16_t port) {
  return host[0] != '\0' && (port != 0 || strstr(host, "://") != nullptr);
}

bool MQTTBridge::isConfigValid(const MQTTPrefs* obs) {
  if (!obs || !isNetworkConfigValid(obs)) return false;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    const char* preset_name = obs->mqtt_slot_preset[i];
    if (preset_name[0] == '\0' || strcmp(preset_name, MQTT_PRESET_NONE) == 0) continue;
    if (strcmp(preset_name, MQTT_PRESET_CUSTOM) == 0) {
      if (customEndpointComplete(obs->mqtt_slot_host[i], obs->mqtt_slot_port[i])) return true;
    } else if (findMQTTPreset(preset_name) != nullptr) {
      return true;
    }
  }
  return false;
}

// Optional embedded CA bundle symbols produced by board_build.embed_files.
// Weak linkage keeps non-bundle builds linkable and allows runtime fallback.
extern const uint8_t rootca_crt_bundle_start[] asm("_binary_src_certs_x509_crt_bundle_bin_start") __attribute__((weak));
extern const uint8_t rootca_crt_bundle_end[] asm("_binary_src_certs_x509_crt_bundle_bin_end") __attribute__((weak));

// Track whether the global cert bundle has been loaded into s_crt_bundle.
// Loading must happen exactly once to avoid a use-after-free race when multiple
// TLS slots are set up in sequence (each connect() launches an async task).
static bool s_ca_bundle_loaded = false;

#if defined(WITH_REPEATER_POLL)
// Global ownership survives orphaning and bridge restart until TLS is destroyed.
static std::atomic<bool> s_poll_tls_alive(false);
static std::atomic<bool> s_poll_session_alive(false);
#endif

// PSRAM-aware allocation: prefer PSRAM on ESP32 when BOARD_HAS_PSRAM, fallback to internal heap or malloc.
// Use psram_free() for any pointer returned by psram_malloc().
static void* psram_malloc(size_t size) {
  if (size == 0) return nullptr;
#if defined(ESP_PLATFORM) && defined(BOARD_HAS_PSRAM)
  void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
  if (p != nullptr) return p;
  p = heap_caps_malloc(size, MALLOC_CAP_INTERNAL);
  return p;
#else
  return malloc(size);
#endif
}

static void* psram_calloc(size_t n, size_t size) {
  if (n == 0 || size == 0) return nullptr;
#if defined(ESP_PLATFORM) && defined(BOARD_HAS_PSRAM)
  void* p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM);
  if (p != nullptr) return p;
  return heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL);
#else
  return calloc(n, size);
#endif
}

static void psram_free(void* ptr) {
  if (ptr == nullptr) return;
#if defined(ESP_PLATFORM)
  heap_caps_free(ptr);
#else
  free(ptr);
#endif
}

static void* psram_realloc(void* ptr, size_t new_size) {
  if (new_size == 0) {
    psram_free(ptr);
    return nullptr;
  }
#if defined(ESP_PLATFORM) && defined(BOARD_HAS_PSRAM)
  void* p = heap_caps_realloc(ptr, new_size, MALLOC_CAP_SPIRAM);
  if (p != nullptr) return p;
  // A block that fell back to internal DRAM on allocation (PSRAM exhausted) cannot
  // be grown in PSRAM; retry there rather than reporting failure.
  return heap_caps_realloc(ptr, new_size, MALLOC_CAP_INTERNAL);
#else
  return realloc(ptr, new_size);
#endif
}

// Install the PSRAM-backed mbedTLS allocator once per boot; the setting lasts for the process.
static void installTlsAllocatorOnce() {
  static bool installed = false;
  if (installed) return;
  installed = true;
#if defined(BOARD_HAS_PSRAM)
  mbedtls_platform_set_calloc_free(psram_calloc, psram_free);
  MQTT_DEBUG_PRINTLN("mbedTLS allocator redirected to PSRAM");
#endif
}

// Shared JSON document pools follow the same PSRAM-first policy as the bridge's
// text buffers. ArduinoJson calls reallocate() when shrinking its pool list and
// asserts the result is non-null for a shrink, which both branches above satisfy.
void* MQTTBridge::JsonScratchAllocator::allocate(size_t size) {
  return psram_malloc(size);
}

void MQTTBridge::JsonScratchAllocator::deallocate(void* ptr) {
  psram_free(ptr);
}

void* MQTTBridge::JsonScratchAllocator::reallocate(void* ptr, size_t new_size) {
  return psram_realloc(ptr, new_size);
}

// Latched by end() when a stop passes its deadline unacknowledged. end() clears
// the diagnostic singleton, so without this `get mqtt.status` could only say
// "not running" and an operator would have no way to learn that the bridge is
// down for the rest of the boot and why.
static bool s_stop_unproven = false;

#ifdef MQTT_MEMORY_DEBUG
// #region agent log
static void agentLogHeap(const char* location, const char* message, const char* hypothesisId,
                         size_t free_h, size_t max_alloc, unsigned long internal_free, unsigned long spiram_free) {
  char buf[320];
  snprintf(buf, sizeof(buf),
          "{\"sessionId\":\"debug-session\",\"location\":\"%s\",\"message\":\"%s\",\"hypothesisId\":\"%s\","
          "\"data\":{\"free\":%u,\"max_alloc\":%u,\"internal_free\":%lu,\"spiram_free\":%lu},\"timestamp\":%lu}",
          location, message, hypothesisId, (unsigned)free_h, (unsigned)max_alloc, internal_free, spiram_free,
          (unsigned long)millis());
  Serial.println(buf);
}
// #endregion
#endif

// Singleton for formatMqttStatusReply (set in begin(), cleared in end())
static MQTTBridge* s_mqtt_bridge_instance = nullptr;

unsigned long MQTTBridge::getWifiConnectedAtMillis() {
  return activeNetworkLink().connectedAtMillis();
}

#if defined(WITH_MQTT_NEIGHBORS)
// Compact "time remaining" for the `get mqtt.status` nbr field: "3h12m" / "12m" / "45s".
static void formatDuration(char* buf, size_t len, uint32_t secs) {
  if (!buf || len == 0) return;
  uint32_t h = secs / 3600;
  uint32_t m = (secs % 3600) / 60;
  if (h > 0) {
    snprintf(buf, len, "%uh%um", (unsigned)h, (unsigned)m);
  } else if (m > 0) {
    snprintf(buf, len, "%um", (unsigned)m);
  } else {
    snprintf(buf, len, "%us", (unsigned)secs);
  }
}
#endif

void MQTTBridge::formatMqttStatusReply(char* buf, size_t bufsize, const MQTTPrefs* obs) {
  if (buf == nullptr || bufsize == 0) return;
  const char* msgs = (obs && obs->mqtt_status_enabled) ? "on" : "off";
  if (s_mqtt_bridge_instance == nullptr || !s_mqtt_bridge_instance->_initialized) {
    snprintf(buf, bufsize, "> msgs: %s (bridge %s)", msgs,
             s_stop_unproven ? "stopped: waiting for the previous stop to finish; reboot if it persists"
                             : "not running");
    return;
  }
  MQTTBridge* b = s_mqtt_bridge_instance;

  // Build per-slot status strings (compact format to fit 160-byte reply buffer)
  // Only show configured slots, skip "none" slots
  int q = 0;
#ifdef ESP_PLATFORM
  if (b->_packet_queue_handle != nullptr) {
    q = (int)uxQueueMessagesWaiting(b->_packet_queue_handle);
  }
#else
  q = b->_queue_count;
#endif

  // replyAppendf clamps pos into the buffer on every call, so no per-append
  // guard or trailing clamp is needed (see MQTTReplyFormat.h / A1).
  int pos = 0;
  replyAppendf(buf, bufsize, &pos, "> msgs: %s", msgs);
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    const MQTTSlot& slot = b->_slots[i];
    const char* name = nullptr;
    const char* state = nullptr;

    if (!slot.enabled && slot.preset) {
      name = slot.preset->name;
      state = "inactive";
    } else if (!slot.enabled) {
      continue;  // Skip unconfigured slots
    } else if (!b->isSlotReady(i)) {
      name = slot.preset ? slot.preset->name : "custom";
      state = "wait";
    } else if (slot.connected) {
      name = slot.preset ? slot.preset->name : "custom";
      state = "ok";
    } else if (slot.circuit_breaker_tripped) {
      name = slot.preset ? slot.preset->name : "custom";
      state = "fail";
    } else {
      name = slot.preset ? slot.preset->name : "custom";
      state = "disc";
    }
    replyAppendf(buf, bufsize, &pos, ", %d: %s (%s)", i + 1, name, state);
  }
  replyAppendf(buf, bufsize, &pos, ", q:%d", q);

#if defined(WITH_MQTT_NEIGHBORS)
  // Periodic neighbors: time to next publish + how the last one went.
  if (mqttNeighborsCollectionEnabled(obs, RUNTIME_MQTT_SLOTS)) {
    char when[16];
    switch (b->_neighbors_phase.load(std::memory_order_relaxed)) {
      case NBR_ACTIVE: strcpy(when, "active"); break;
      case NBR_DUE:    strcpy(when, "due"); break;
      default:
        formatDuration(when, sizeof(when),
                       b->_neighbors_secs_until_next.load(std::memory_order_relaxed));
        break;
    }
    const char* last;
    switch (b->_neighbors_last_result.load(std::memory_order_relaxed)) {
      case NBR_RESULT_OK:   last = "ok"; break;
      case NBR_RESULT_FAIL: last = "failed"; break;
      default:              last = "none"; break;
    }
    replyAppendf(buf, bufsize, &pos, ", nbr: %s/%s", when, last);
  }
#endif
}

// Records the calling task's own free-stack bytes; safe from any task because nothing else is dereferenced.
void MQTTBridge::noteSlotTaskStack(int index) {
#ifdef ESP_PLATFORM
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return;
  _stack_free_slot[index].store((uint32_t)uxTaskGetStackHighWaterMark(nullptr),
                                std::memory_order_relaxed);
#else
  (void)index;
#endif
}

// Free-stack bytes per task for `get mqtt.stacks`: b=bridge, l=loop, a=async_tcp, mN=slot N client task.
void MQTTBridge::formatMqttStacksReply(char* buf, size_t bufsize) {
  if (buf == nullptr || bufsize == 0) return;
  buf[0] = '\0';
  int pos = 0;
  int shown = 0;
  replyAppendf(buf, bufsize, &pos, "> stk");
#ifdef ESP_PLATFORM
  MQTTBridge* b = s_mqtt_bridge_instance;
  const bool running = b != nullptr && b->_initialized;
  if (running) {
    uint32_t v = b->_stack_free_bridge.load(std::memory_order_relaxed);
    if (v != 0) {
      replyAppendf(buf, bufsize, &pos, " b=%u", (unsigned)v);
      shown++;
    }
  }
  // A task can only measure itself here, so the loop mark appears for loop-task callers.
  const char* self = pcTaskGetName(nullptr);
  if (self != nullptr && strcmp(self, "loopTask") == 0) {
    replyAppendf(buf, bufsize, &pos, " l=%u", (unsigned)uxTaskGetStackHighWaterMark(nullptr));
    shown++;
  }
#if INCLUDE_xTaskGetHandle
  // async_tcp is never deleted once created, so its handle stays valid.
  TaskHandle_t async_tcp = xTaskGetHandle("async_tcp");
  if (async_tcp != nullptr) {
    replyAppendf(buf, bufsize, &pos, " a=%u", (unsigned)uxTaskGetStackHighWaterMark(async_tcp));
    shown++;
  }
#endif
  if (running) {
    for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
      uint32_t v = b->_stack_free_slot[i].load(std::memory_order_relaxed);
      if (!b->_slots[i].enabled || v == 0) continue;
      replyAppendf(buf, bufsize, &pos, " m%d=%u", i + 1, (unsigned)v);
      shown++;
    }
  }
#endif
  if (shown == 0) replyAppendf(buf, bufsize, &pos, " n/a");
}

// On-demand publish-health + heap snapshot for the `get mqtt.stats` CLI command.
// Same data as the (MQTT_MEMORY_DEBUG-only) periodic logMemoryStatus() line, but
// returned as a reply instead of logged. Per-slot "sN=ok/err": ok = cumulative
// accepted publishes, err = cumulative failures (socket error / network timeout).
// Outbox should read ~0 (QoS0 publishes synchronously); a rising err isolates a
// broker whose uplink is dropping writes.
void MQTTBridge::formatMqttStatsReply(char* buf, size_t bufsize) {
  if (buf == nullptr || bufsize == 0) return;
  if (s_mqtt_bridge_instance == nullptr || !s_mqtt_bridge_instance->_initialized) {
    snprintf(buf, bufsize, "> (bridge not running)");
    return;
  }
  MQTTBridge* b = s_mqtt_bridge_instance;

  int q = 0;
#ifdef ESP_PLATFORM
  if (b->_packet_queue_handle != nullptr) {
    q = (int)uxQueueMessagesWaiting(b->_packet_queue_handle);
  }
#else
  q = b->_queue_count;
#endif

  size_t outbox_total = 0;
  unsigned long outbox_drops = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (b->_slots[i].client) {
      outbox_total += b->_slots[i].client->getOutboxSize();
      outbox_drops += b->_slots[i].client->getOutboxDrops();
    }
  }

  // drops=<outbox>/<skipped>: outbox-cap drops vs. memory-pressure skips.
  int pos = 0;
  replyAppendf(buf, bufsize, &pos, "> Free=%d Max=%d q:%d/%d Outbox=%u drops=%lu/%d",
               (int)ESP.getFreeHeap(), (int)ESP.getMaxAllocHeap(),
               q, MAX_QUEUE_SIZE, (unsigned)outbox_total,
               outbox_drops, b->_skipped_publishes);
  // filt=<n>: packets the per-slot type filters rejected before the queue.
  // Omitted while zero so an unfiltered node's reply keeps its former length —
  // the per-slot list below is what usually gets clamped away first.
  if (b->_filtered_packets > 0) {
    replyAppendf(buf, bufsize, &pos, " filt=%lu", b->_filtered_packets);
  }
  // badsig=<n>: RX adverts dropped by mqtt.advert.verify. Omitted while zero.
  if (b->_bad_sig_adverts > 0) {
    replyAppendf(buf, bufsize, &pos, " badsig=%lu", b->_bad_sig_adverts);
  }
  // down=<n>: ready slots that are not connected. Without this the reply cannot
  // show an outage at all — sN= counts publishes, and a slot that never connects
  // never publishes, so its ok freezes and its err stays 0 for the whole outage.
  // Omitted while zero, like filt=, so a healthy node's reply keeps its length.
  int down = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (b->_slots[i].enabled && !b->_slots[i].connected && b->isSlotReady(i)) down++;
  }
  if (down > 0) {
    replyAppendf(buf, bufsize, &pos, " down=%d", down);
  }
  replyAppendf(buf, bufsize, &pos, " |");
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (!b->_slots[i].enabled || !b->_slots[i].client) continue;
    // Trailing '!' marks a disconnected slot. Appended after the counts so the
    // established "s(\d)=(\d+)/(\d+)" parsers keep matching unchanged.
    replyAppendf(buf, bufsize, &pos, " s%d=%lu/%lu%s", i + 1,
                 b->_slots[i].client->getPublishOk(),
                 b->_slots[i].client->getPublishErr(),
                 b->_slots[i].connected ? "" : "!");
  }
}

// Structured per-slot status for the webconfig stats endpoint. Same state
// derivation as formatMqttStatusReply above. Returns false for out-of-range,
// unconfigured, or bridge-not-running slots.
bool MQTTBridge::getSlotStatusSnapshot(int slot_index, SlotStatusSnapshot* out) {
  if (out == nullptr || slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) return false;
  if (s_mqtt_bridge_instance == nullptr || !s_mqtt_bridge_instance->_initialized) return false;
  MQTTBridge* b = s_mqtt_bridge_instance;
  const MQTTSlot& slot = b->_slots[slot_index];

  if (!slot.enabled && slot.preset) {
    out->name = slot.preset->name;
    out->state = "inactive";
  } else if (!slot.enabled) {
    return false;  // unconfigured slot
  } else {
    out->name = slot.preset ? slot.preset->name : "custom";
    if (!b->isSlotReady(slot_index)) {
      out->state = "wait";
    } else if (slot.connected) {
      out->state = "ok";
    } else if (slot.circuit_breaker_tripped) {
      out->state = "fail";
    } else {
      out->state = "disc";
    }
  }
  out->publish_ok = slot.client ? slot.client->getPublishOk() : 0;
  out->publish_err = slot.client ? slot.client->getPublishErr() : 0;
  // Lets the portal show why a healthy slot is quiet.
  out->filter_mask = b->_obs ? b->_obs->mqtt_slot_packet_filter[slot_index]
                             : MQTTPacketFilter::kAllPacketTypes;
  return true;
}

bool MQTTBridge::getSlotCounts(int* connected, int* enabled) {
  if (s_mqtt_bridge_instance == nullptr || !s_mqtt_bridge_instance->_initialized) return false;
  const MQTTBridge* b = s_mqtt_bridge_instance;
  int up = 0, on = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (!b->_slots[i].enabled) continue;
    on++;
    if (b->_slots[i].connected) up++;
  }
  if (connected) *connected = up;
  if (enabled) *enabled = on;
  return true;
}

#ifndef MQTT_MAX_ACTIVE_SLOTS_NO_PSRAM
#define MQTT_MAX_ACTIVE_SLOTS_NO_PSRAM 2
#endif

int MQTTBridge::getMaxActiveSlots() {
  // Reserve internal TLS heap for polling on PSRAM boards.
#ifndef MQTT_PSRAM_MAX_ACTIVE_SLOTS
#define MQTT_PSRAM_MAX_ACTIVE_SLOTS 5
#endif
#if defined(ESP_PLATFORM) && defined(BOARD_HAS_PSRAM)
  return psramFound() ? MQTT_PSRAM_MAX_ACTIVE_SLOTS : MQTT_MAX_ACTIVE_SLOTS_NO_PSRAM;
#else
  return MQTT_MAX_ACTIVE_SLOTS_NO_PSRAM;
#endif
}

bool MQTTBridge::stopUnprovenLatched() { return s_stop_unproven; }

bool MQTTBridge::stopAcknowledgedLate() const {
#ifdef ESP_PLATFORM
  return _lifecycle.isStopUnproven() && _stop_acked.load(std::memory_order_acquire);
#else
  return false;
#endif
}

uint8_t MQTTBridge::getLastWifiDisconnectReason() {
  return activeNetworkLink().lastDisconnectReason();
}
unsigned long MQTTBridge::getLastWifiDisconnectTime() {
  return activeNetworkLink().lastDisconnectTime();
}

unsigned long MQTTBridge::getSlotCurrentOutageStartMs(int slot_index) const {
  if (slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) return 0;
  return _slots[slot_index].current_outage_started_ms;
}

bool MQTTBridge::isSlotEnabledAndAttempted(int slot_index) const {
  if (slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) return false;
  const MQTTSlot& s = _slots[slot_index];
  return s.enabled && s.initial_connect_done;
}

const char* MQTTBridge::getSlotPresetName(int slot_index) const {
  if (slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) return "?";
  const MQTTSlot& s = _slots[slot_index];
  if (s.preset && s.preset->name) return s.preset->name;
  if (!s.enabled) return MQTT_PRESET_NONE;
  return MQTT_PRESET_CUSTOM;
}

// The label tables live in MQTTErrorLabels.h so host tests can exercise them.
// These asserts are the contract between that pure table and the SDK actually
// being compiled against: a framework bump that renumbers a reason or an
// esp-tls error fails here instead of silently mislabelling it in the field.
#ifdef ESP_PLATFORM
#ifndef NETWORK_ETHERNET_ONLY
static_assert(MQTTErrorLabels::kWifiNoApFound == WIFI_REASON_NO_AP_FOUND, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiAuthFail == WIFI_REASON_AUTH_FAIL, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiAssocFail == WIFI_REASON_ASSOC_FAIL, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiHandshakeTimeout == WIFI_REASON_HANDSHAKE_TIMEOUT, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiConnectionFail == WIFI_REASON_CONNECTION_FAIL, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiBeaconTimeout == WIFI_REASON_BEACON_TIMEOUT, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiApTsfReset == WIFI_REASON_AP_TSF_RESET, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiRoaming == WIFI_REASON_ROAMING, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiSaQueryTimeout == WIFI_REASON_SA_QUERY_TIMEOUT, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiAuthExpire == WIFI_REASON_AUTH_EXPIRE, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiAssocExpire == WIFI_REASON_ASSOC_EXPIRE, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiAssocLeave == WIFI_REASON_ASSOC_LEAVE, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiBssTransitionDisassoc == WIFI_REASON_BSS_TRANSITION_DISASSOC, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifi4WayHandshakeTimeout == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiGroupCipherInvalid == WIFI_REASON_GROUP_CIPHER_INVALID, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiCipherSuiteRejected == WIFI_REASON_CIPHER_SUITE_REJECTED, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiMissingAcks == WIFI_REASON_MISSING_ACKS, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiTimeout == WIFI_REASON_TIMEOUT, "wifi reason drift");
static_assert(MQTTErrorLabels::kWifiInvalidPmkid == WIFI_REASON_INVALID_PMKID, "wifi reason drift");
#endif

static_assert(MQTTErrorLabels::kTlsCannotResolveHostname == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME, "esp-tls error drift");
static_assert(MQTTErrorLabels::kTlsCannotCreateSocket == ESP_ERR_ESP_TLS_CANNOT_CREATE_SOCKET, "esp-tls error drift");
static_assert(MQTTErrorLabels::kTlsUnsupportedProtoFamily == ESP_ERR_ESP_TLS_UNSUPPORTED_PROTOCOL_FAMILY, "esp-tls error drift");
static_assert(MQTTErrorLabels::kTlsFailedConnectToHost == ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST, "esp-tls error drift");
static_assert(MQTTErrorLabels::kTlsSocketSetoptFailed == ESP_ERR_ESP_TLS_SOCKET_SETOPT_FAILED, "esp-tls error drift");
static_assert(MQTTErrorLabels::kTlsConnectionTimeout == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT, "esp-tls error drift");
static_assert(MQTTErrorLabels::kTlsTcpClosedFin == ESP_ERR_ESP_TLS_TCP_CLOSED_FIN, "esp-tls error drift");
static_assert(MQTTErrorLabels::kTlsMbedtlsCertPartlyOk == ESP_ERR_MBEDTLS_CERT_PARTLY_OK, "esp-tls error drift");
static_assert(MQTTErrorLabels::kTlsMbedtlsSetHostname == ESP_ERR_MBEDTLS_SSL_SET_HOSTNAME_FAILED, "esp-tls error drift");
static_assert(MQTTErrorLabels::kTlsMbedtlsX509ParseFailed == ESP_ERR_MBEDTLS_X509_CRT_PARSE_FAILED, "esp-tls error drift");
static_assert(MQTTErrorLabels::kTlsMbedtlsSslSetupFailed == ESP_ERR_MBEDTLS_SSL_SETUP_FAILED, "esp-tls error drift");
static_assert(MQTTErrorLabels::kTlsMbedtlsSslWriteFailed == ESP_ERR_MBEDTLS_SSL_WRITE_FAILED, "esp-tls error drift");
static_assert(MQTTErrorLabels::kTlsMbedtlsHandshakeFailed == ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED, "esp-tls error drift");
#endif

const char* MQTTBridge::wifiReasonStr(uint8_t reason) {
  return MQTTErrorLabels::wifiReason(reason);
}

const char* MQTTBridge::tlsErrorStr(int32_t err) {
  return MQTTErrorLabels::tlsError(err);
}

// Called on the same CLI path as the slot diagnostics. Do not inspect a
// client here: the bridge task can be replacing it on the other core.
void MQTTBridge::requestSlotRecovery(int index, char* reply, size_t size) {
  MQTTBridge* b = s_mqtt_bridge_instance;
  if (!b || !b->isRunning() || b->_stop_requested.load()) {
    snprintf(reply, size, "> mqtt%d: bridge not running", index + 1);
    return;
  }
  const auto state = index >= 0 && index < RUNTIME_MQTT_SLOTS
      ? b->_recovery[index].request() : MQTTSlotRecovery::State::Inactive;
  snprintf(reply, size, "> mqtt%d: %s", index + 1, mqttRecoveryReply(state));
}

void MQTTBridge::formatSlotDiagReply(char* buf, size_t bufsize, int slot_index) {
  if (!buf || bufsize == 0) return;
  if (!s_mqtt_bridge_instance || !s_mqtt_bridge_instance->_initialized) {
    snprintf(buf, bufsize, "> mqtt%d: bridge not running", slot_index + 1);
    return;
  }
  if (slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) {
    snprintf(buf, bufsize, "> invalid slot");
    return;
  }

  MQTTBridge* b = s_mqtt_bridge_instance;
  const MQTTSlot& slot = b->_slots[slot_index];

  // Determine state string
  const char* state;
  if (!slot.enabled && !slot.preset && slot.host[0] == '\0') {
    snprintf(buf, bufsize, "> mqtt%d: not configured", slot_index + 1);
    return;
  } else if (!slot.enabled) {
    state = "inactive";
  } else if (!b->isSlotReady(slot_index)) {
    // Same classification as `get mqtt.status` and getSlotStatusSnapshot(): the slot
    // is configured but missing a token/IATA/credential, so it was never set up and
    // has no client yet. Previously reported "disc", which read as a network fault.
    state = "wait";
  } else if (slot.client && slot.client_state == ClientState::Quarantined) {
    // Its stop did not complete, so the SDK task was never joined: the slot is
    // out of service for the rest of the boot and its resources are retained
    // on purpose.
    state = "quarantined";
  } else if (!slot.client) {
    // Ready to connect but the client object could not be allocated.
    state = "no client";
  } else if (slot.connected) {
    state = "ok";
  } else if (slot.circuit_breaker_tripped) {
    state = "fail";
  } else {
    state = "disc";
  }

  // replyAppendf clamps pos on every call, so the chained appends below can't
  // walk past the reply buffer even if the accumulated text exceeds it (A1).
  // A non-default filter is the one healthy-looking reason for a slot to stop
  // publishing, so it takes priority over optional ACK data. replyAppendf clamps at
  // the 160-byte reply, and an error tail (TLS + mbedTLS + errno + age) can
  // already reach ~117 chars, so putting the filter first would push the
  // operator's diagnostic detail off the end of a failing slot's line.
  const uint16_t filter_mask = b->_obs ? b->_obs->mqtt_slot_packet_filter[slot_index]
                                       : MQTTPacketFilter::kAllPacketTypes;
  char filter_text[MQTTPacketFilter::kFilterTextSize];
  const bool show_filter = filter_mask != MQTTPacketFilter::kAllPacketTypes &&
      MQTTPacketFilter::format(filter_mask, filter_text, sizeof(filter_text));

  int pos = 0;
  replyAppendf(buf, bufsize, &pos, "> mqtt%d: %s", slot_index + 1, state);
  if (slot.disconnect_count > 0) {
    replyAppendf(buf, bufsize, &pos, ", dc:%lu", (unsigned long)slot.disconnect_count);
    if (slot.first_disconnect_time > 0) {
      unsigned long first_disc_age_sec = (millis() - slot.first_disconnect_time) / 1000;
      replyAppendf(buf, bufsize, &pos, ", first_disc:%lus", first_disc_age_sec);
    }
  }

  // Connected with no errors: nothing more to say about the connection.
  if (slot.connected && slot.last_error_time == 0) {
    replyAppendf(buf, bufsize, &pos, ", no errors");
  } else if (slot.last_error_time > 0) {
    // Broker refusal: the CONNECT reached a broker that answered "no". Reported
    // first because the transport fields below are empty or irrelevant then.
    if (slot.last_connack_code != 0) {
      const char* why = MQTTErrorLabels::connackReason(slot.last_connack_code);
      if (why) {
        replyAppendf(buf, bufsize, &pos, ", refused: %s (%u)", why, (unsigned)slot.last_connack_code);
      } else {
        replyAppendf(buf, bufsize, &pos, ", refused: code %u", (unsigned)slot.last_connack_code);
      }
    }
    // TLS error with human-friendly description
    if (slot.last_tls_err != 0) {
      const char* desc = tlsErrorStr(slot.last_tls_err);
      if (desc) {
        replyAppendf(buf, bufsize, &pos, ", %s (0x%04X)", desc, (unsigned)slot.last_tls_err);
      } else {
        replyAppendf(buf, bufsize, &pos, ", tls:0x%04X", (unsigned)slot.last_tls_err);
      }
    }
    // mbedTLS stack error (shown as negative hex per convention). ESP-IDF stores the
    // magnitude, not the negative mbedTLS code, so normalise instead of negating.
    if (slot.last_tls_stack_err != 0) {
      replyAppendf(buf, bufsize, &pos, ", mbedtls:-0x%04X",
                   (unsigned)mbedtlsErrorMagnitude(slot.last_tls_stack_err));
    }
    // Socket errno
    if (slot.last_sock_errno != 0) {
      replyAppendf(buf, bufsize, &pos, ", sock:%d", slot.last_sock_errno);
    }
    // Time ago
    unsigned long ago_sec = (millis() - slot.last_error_time) / 1000;
    if (ago_sec < 60) {
      replyAppendf(buf, bufsize, &pos, ", %lus ago", ago_sec);
    } else if (ago_sec < 3600) {
      replyAppendf(buf, bufsize, &pos, ", %lum ago", ago_sec / 60);
    } else {
      replyAppendf(buf, bufsize, &pos, ", %luh ago", ago_sec / 3600);
    }
  } else if (!slot.connected) {
    replyAppendf(buf, bufsize, &pos, ", no error info");
  }
  // cf: attempts that never reached onConnect, plus starts that failed outright. A
  // slot retrying into a heap that cannot satisfy the TLS allocation moves only this;
  // the publish counters cannot move at all while the slot is down.
  // After the error tail so a clamped reply loses this count, not the error detail.
  const uint32_t cf = slot.connect_failures + slot.start_failures;
  if (cf > 0) {
    replyAppendf(buf, bufsize, &pos, ", cf:%lu", (unsigned long)cf);
  }

  // Append after connection diagnostics. replyAppendf
  // clamps rather than overflows, but a clipped type list is worse than no
  // list: "…,13,14," parses as a real, different allowlist, and this is the
  // one line an operator reads to find out why a slot is quiet. So the exact
  // text is only emitted when it fits whole; otherwise fall back to a count,
  // which cannot be misread. `get mqttN.filter` always has the exact value.
  if (show_filter) {
    static const int kFilterLabelLen = (int)sizeof(", filter:") - 1;
    const int remaining = pos < (int)bufsize ? (int)bufsize - 1 - pos : 0;
    const uint8_t allowed = MQTTPacketFilter::countTypes(filter_mask);
    const int compact_len = kFilterLabelLen + (allowed >= 10 ? 5 : 4);  // "N/16"
    if (kFilterLabelLen + (int)strlen(filter_text) <= remaining) {
      replyAppendf(buf, bufsize, &pos, ", filter:%s", filter_text);
    } else if (compact_len <= remaining) {
      replyAppendf(buf, bufsize, &pos, ", filter:%u/16", (unsigned)allowed);
    }
    // Neither fits: the slot is reporting so much error detail that the filter
    // would not fit. Omit it rather than mislead.
  }
  portENTER_CRITICAL(&b->_ack_mux);
  const MQTTStatusAck ack = b->_acks[slot_index];
  portEXIT_CRITICAL(&b->_ack_mux);
  ack.append(buf, bufsize, millis(), b->_obs && b->_obs->mqtt_status_enabled);
}

// Bounded cooperative-stop timeout for end() (see MQTTLifecycle::Coordinator).
// Phase 0 hardware characterization (2026-07-19, Heltec V3 non-PSRAM + V4 PSRAM,
// see STABILITY_TESTABILITY_HANDOFF.md): a real mbedTLS/wss client teardown
// (disconnect + esp_mqtt_client_destroy) takes ~5-6 s per CONNECTED slot, applied
// SEQUENTIALLY in destroySlotClients(). So the safe timeout scales with the
// number of slots being torn down, not a single constant: a flat 8 s tripped the
// dirty/force-kill fallback on a healthy 2-slot non-PSRAM node (~11-12 s) and a
// normal 3-slot PSRAM node (~16 s), which withholds OTA on healthy devices.
//
// The budget below gives generous headroom (~8 s/slot vs the ~5-6 s measured)
// plus a fixed base for WiFi/queue/buffer teardown. Headroom is nearly free:
// end() returns as soon as the task acks (it checks _stop_acked before ticking
// the timeout), so a larger bound does NOT slow a healthy stop — it only length-
// ens the wait before force-killing a genuinely wedged task. The timeout is set
// per stop in end() via computeStopTimeoutMs() based on the enabled-slot count.
static const uint32_t MQTT_STOP_TIMEOUT_BASE_MS     = 5000;   // fixed teardown overhead
static const uint32_t MQTT_STOP_TIMEOUT_PER_SLOT_MS = 8000;   // ~5-6 s measured + headroom

// Pause after a clean stop; an allocation right behind teardown has crashed octal-PSRAM boards.
#ifndef MQTT_POST_STOP_SETTLE_MS
  #define MQTT_POST_STOP_SETTLE_MS 300
#endif

// Slot-scaled cooperative-stop timeout. `slots` is the number of MQTT slots that
// will be torn down (enabled/connected); clamped to >=1 so a zero-slot bridge
// still budgets for the base teardown.
static inline uint32_t mqttStopTimeoutForSlots(int slots) {
  if (slots < 1) slots = 1;
  return MQTT_STOP_TIMEOUT_BASE_MS + MQTT_STOP_TIMEOUT_PER_SLOT_MS * (uint32_t)slots;
}

// ---------------------------------------------------------------------------
// Constructor
// ---------------------------------------------------------------------------
MQTTBridge::MQTTBridge(MQTTBridgeHost *host, MQTTPrefs *obs, mesh::PacketManager *mgr, mesh::RTCClock *rtc, mesh::LocalIdentity *identity)
    : BridgeBase(nullptr, mgr, rtc),
      _obs(obs),
      _host(host),
      _network(&activeNetworkLink()),
      _queue_count(0),
      _last_status_publish(0), _last_status_retry(0), _status_interval(300000),
      _last_ntp_sync(0), _ntp_synced(false), _ntp_validated_once(false),
      _ntp_sync_pending(false), _slots_setup_done(false), _max_active_slots(RUNTIME_MQTT_SLOTS),
      _ntp_force_requested(false), _ntp_force_done(false), _ntp_force_result(false),
      _ntp_diag_count(0),
      // Default to UTC; setRules() will be called from syncTimeWithNTP when a
      // non-UTC timezone string is configured. Timezone has no default ctor,
      // so we must pass rules here.
      _timezone_storage(TimeChangeRule{"UTC", Last, Sun, Mar, 0, 0}, TimeChangeRule{"UTC", Last, Sun, Mar, 0, 0}),
      _timezone(&_timezone_storage),
#if defined(BOARD_HAS_PSRAM)
      _last_raw_data(nullptr),
#endif
      _last_raw_len(0), _last_snr(0), _last_rssi(0), _last_raw_timestamp(0),
#if defined(BOARD_HAS_PSRAM)
      _json_scratch_buffer(nullptr),
      _json_scratch_retry_ms(0),
#endif
      _identity(identity),
      _cached_has_connected_slots(false),
      _last_memory_check(0), _skipped_publishes(0),
      _last_no_broker_log(0), _queue_disconnected_since(0),
      _last_config_warning(0),
      _dispatcher(nullptr), _radio(nullptr), _board(nullptr), _ms(nullptr),
#ifdef WITH_SNMP
      _snmp_agent(nullptr),
#endif
      _last_slot_reconnect_ms(0), _guard_armed_by_slot(-1), _guard_armer_first_setup(false),
      _link_up_ms(0), _bounce_waiting_mask(0)
#ifdef ESP_PLATFORM
      , _packet_queue_handle(nullptr), _mqtt_task_handle(nullptr),
        _packet_queue_storage(nullptr)
#else
      , _queue_head(0), _queue_tail(0)
#endif
      // Cooperative lifecycle: _lifecycle_ops must be constructed before
      // _lifecycle (declaration order guarantees this) so the reference binds.
      // Seed with the worst-case (max runtime slots) budget; end() recomputes the
      // slot-scaled timeout before each stop via setStopTimeoutMs().
      , _lifecycle_ops(this), _lifecycle(_lifecycle_ops, mqttStopTimeoutForSlots(RUNTIME_MQTT_SLOTS))
{
  // Initialize default values
  strncpy(_origin, "MeshCore-Repeater", sizeof(_origin) - 1);
  strncpy(_iata, "XXX", sizeof(_iata) - 1);
  strncpy(_device_id, "DEVICE_ID_PLACEHOLDER", sizeof(_device_id) - 1);
  strncpy(_firmware_version, "unknown", sizeof(_firmware_version) - 1);
  strncpy(_board_model, "unknown", sizeof(_board_model) - 1);
  strncpy(_build_date, "unknown", sizeof(_build_date) - 1);
  _status_enabled = true;
  _packets_enabled = true;
  _raw_enabled = false;
  _rx_enabled = true;
  _tx_mode = 0;

  // Initialize all slots to empty/disabled state
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    memset(&_slots[i], 0, sizeof(MQTTSlot));
    _slots[i].enabled = false;
    _slots[i].client = nullptr;
    _slots[i].preset = nullptr;
    // auth_token == nullptr after memset above — allocated on first token creation
    _slots[i].connected = false;
    noteSlotConnected(i, false);
    _slots[i].initial_connect_done = false;
    _slots[i].token_expires_at = 0;
    _slots[i].last_token_renewal = 0;
    _slots[i].reconnect_backoff = 0;
    _slots[i].max_backoff_failures = 0;
    _slots[i].circuit_breaker_tripped = false;
    _slots[i].link_retry_pending = false;
    _slots[i].link_caused_outage = false;
    _slots[i].last_reconnect_attempt = 0;
    _slots[i].last_log_time = 0;
    _slots[i].port = 1883;
    _slots[i].client_state = ClientState::Absent;
    _slots[i].generation = 0;
    _slots[i].applied_config = MqttEffectiveConfig();
    _slots[i].allocated_buffer_size = 0;
    _slot_reconfigure_pending[i] = false;
    _slot_force_jwt_mint[i] = false;
    _status_publish_pending[i] = false;
    _slot_attempt_pending[i] = false;
    _slot_disconnect_owed[i] = false;
  }

  // Reset CLI-requested forced NTP sync handshake (bridge object is reused across restarts)
  _ntp_force_requested = false;
  _ntp_force_done = false;
  _ntp_force_result = false;

  // Reset CLI-requested NTP diagnostic handshake
  _ntp_diag_request_id.store(0, std::memory_order_relaxed);
  _ntp_diag_running_id.store(0, std::memory_order_relaxed);
  _ntp_diag_completed_id.store(0, std::memory_order_relaxed);
  _ntp_diag_seq.store(0, std::memory_order_relaxed);
  _ntp_diag_started_ms.store(0, std::memory_order_relaxed);
  _ntp_diag_completed_ms.store(0, std::memory_order_relaxed);
  _ntp_diag_count = 0;

#if defined(WITH_MQTT_NEIGHBORS)
  // Neighbors publish handoff (buffer allocated in begin() after PSRAM probe).
  // std::atomic has no value-initializing default ctor pre-C++20, so set them here.
  _neighbors_json_buffer = nullptr;
  _neighbors_publish_len = 0;
  _neighbors_publish_slots = 0;
  _neighbors_publish_pending.store(false, std::memory_order_relaxed);
  _neighbors_last_result.store(NBR_RESULT_NONE, std::memory_order_relaxed);
  _neighbors_phase.store(NBR_SCHEDULED, std::memory_order_relaxed);
  _neighbors_secs_until_next.store(0, std::memory_order_relaxed);
#endif

#if defined(WITH_REPEATER_POLL)
  _poll_ctl_box = nullptr;
  _poll_ctl_state.store(mesh_poll::CONTROL_IDLE, std::memory_order_relaxed);
  _poll_session = nullptr;
  _poll_ctl_seen_ms = 0;
  _poll_session_started_ms = 0;
  for (PollPublishBox* box : {&_poll_claim, &_poll_reading}) {
    box->buf = nullptr;
    box->len = 0;
    box->slot = 0;
    box->type = MSG_POLLING;
    box->automatic = false;
    box->host[0] = '\0';
    box->generation = 0;
    box->state.store(mesh_poll::CLAIM_NONE, std::memory_order_relaxed);
    box->session = 0;
  }
  memset(_poll_slot_broker, 0, sizeof(_poll_slot_broker));
  _poll_slot_seq.store(0, std::memory_order_relaxed);
  _poll_used.store(false, std::memory_order_relaxed);
#endif

  // Initialize JWT username
  _jwt_username[0] = '\0';

  // Initialize packet queue (FreeRTOS queue will be created in begin())
  #ifdef ESP_PLATFORM
  // Queue and mutex will be created in begin()
  #else
  // Initialize circular buffer for non-ESP32 platforms
  memset(_packet_queue, 0, sizeof(_packet_queue));
#if defined(BOARD_HAS_PSRAM)
  for (int i = 0; i < MAX_QUEUE_SIZE; i++) {
    _packet_queue[i].has_raw_data = false;
  }
#endif
  #endif

  // Non-PSRAM boards keep the raw cache inline for the bridge lifetime.
  // PSRAM boards allocate their runtime buffers in begin(), after PSRAM has
  // been probed/initialized, and release them in end().
  #if !defined(BOARD_HAS_PSRAM)
  memset(_last_raw_data, 0, sizeof(_last_raw_data));
  #endif
  // The shared JSON document needs no setup here: its pools are allocated lazily on
  // the first publish through _json_allocator and released by releaseRuntimeBuffers().
}

void MQTTBridge::allocateRuntimeBuffers() {
  #if defined(BOARD_HAS_PSRAM)
  // Keep each allocation independent. A nullptr is retained on failure. Publish
  // paths retry the JSON scratch buffer slowly; the next begin() retries either.
  _last_raw_data = static_cast<uint8_t*>(MQTTRuntimeBufferLifecycle::allocateIfMissing(
      _last_raw_data, LAST_RAW_DATA_SIZE, psram_malloc));
  _json_scratch_buffer = static_cast<char*>(MQTTRuntimeBufferLifecycle::allocateIfMissing(
      _json_scratch_buffer, PUBLISH_JSON_BUFFER_SIZE, psram_malloc));
  MQTT_DEBUG_PRINTLN("Runtime buffers: raw=%s json=%s",
      _last_raw_data ? "PSRAM" : "unavailable",
      _json_scratch_buffer ? "PSRAM" : "unavailable");
  #endif

  // The neighbors JSON buffer is NOT allocated here — requestPublishNeighbors()
  // allocates it on first use, so a node with mqtt.neighbors off never pays its
  // 4 KB. mqtt.neighbors is read live with no bridge restart, so gating on the
  // pref here would leave a runtime enable with no buffer.
}

void MQTTBridge::retryPublishScratchIfMissing() {
#if defined(BOARD_HAS_PSRAM)
  if (_json_scratch_buffer != nullptr) return;
  const unsigned long now = millis();
  // A lasting shortage must not allocate on every packet.
  if (_json_scratch_retry_ms != 0 && now - _json_scratch_retry_ms < 10000UL) return;
  _json_scratch_retry_ms = now == 0 ? 1 : now;
  _json_scratch_buffer = static_cast<char*>(MQTTRuntimeBufferLifecycle::allocateIfMissing(
      _json_scratch_buffer, PUBLISH_JSON_BUFFER_SIZE, psram_malloc));
  if (_json_scratch_buffer != nullptr) {
    MQTT_DEBUG_PRINTLN("Runtime buffers: json=PSRAM (retry)");
  }
#endif
}

void MQTTBridge::releaseRuntimeBuffers() {
  #if defined(BOARD_HAS_PSRAM)
  _last_raw_data = static_cast<uint8_t*>(MQTTRuntimeBufferLifecycle::release(
      _last_raw_data, psram_free));
  _json_scratch_buffer = static_cast<char*>(MQTTRuntimeBufferLifecycle::release(
      _json_scratch_buffer, psram_free));
  _json_scratch_retry_ms = 0;
  #endif

  // Drop the shared document's pools with the buffers. clear() destroys every pool
  // and resets the list to its inline array; the next publish reallocates. Holding
  // 4 KB of pool across a stopped bridge is pure overhead.
  _json_scratch_doc.clear();

#if defined(WITH_MQTT_NEIGHBORS)
  // Paired with the lazy allocation in requestPublishNeighbors(); no-op if never used.
  _neighbors_json_buffer = static_cast<char*>(MQTTRuntimeBufferLifecycle::release(
      _neighbors_json_buffer, psram_free));
  _neighbors_publish_len = 0;
  _neighbors_publish_pending.store(false, std::memory_order_release);
#endif

#if defined(WITH_REPEATER_POLL)
  // The request may hold a private key; the session task never points here.
  if (_poll_ctl_box) memset(_poll_ctl_box, 0, sizeof(*_poll_ctl_box));
  _poll_ctl_box = static_cast<PollControlBox*>(MQTTRuntimeBufferLifecycle::release(
      _poll_ctl_box, psram_free));
  _poll_ctl_state.store(mesh_poll::CONTROL_IDLE, std::memory_order_release);
  _poll_ctl_seen_ms = 0;
  releasePollPublish(_poll_claim);
  releasePollPublish(_poll_reading);
#endif

  // Never pair a newly allocated raw buffer with metadata from a prior bridge
  // run. This also makes non-PSRAM restarts discard their stale raw cache.
  _last_raw_len = 0;
  _last_snr = 0;
  _last_rssi = 0;
  _last_raw_timestamp = 0;
}

// ---------------------------------------------------------------------------
// begin()
// ---------------------------------------------------------------------------
void MQTTBridge::begin() {
  MQTT_DEBUG_PRINTLN("Initializing MQTT Bridge...");

  // Idempotent start (Phase 5): a second begin() on an already-running bridge
  // would re-run allocation and re-create the task, leaking the previous
  // queue/task. Guard here instead of relying on caller discipline.
  if (_initialized) {
    MQTT_DEBUG_PRINTLN("MQTT Bridge already running - begin() ignored");
    return;
  }

  // A stop that never acknowledged leaves its task possibly still running and
  // everything it can reach still owned. Starting on top of that is the failure
  // F01 describes: a new start is not proof the previous clients stopped. Check
  // once for a late acknowledgement (which releases and clears this), then
  // refuse. Recovery is the task finishing, or a reboot.
  pollLateStopAck();
  if (!_lifecycle.mayRestart()) {
    MQTT_DEBUG_PRINTLN("MQTT Bridge start refused: previous stop unproven (%s) - waiting for the task to acknowledge",
                       MQTTLifecycle::stateName(_lifecycle.state()));
    return;
  }

  // PSRAM diagnostic - helps debug memory fragmentation on boards with external RAM
  #ifdef BOARD_HAS_PSRAM
  {
    bool psram_available = psramFound();
    size_t psram_size = 0;
    size_t psram_free = 0;
    if (psram_available) {
      psram_size = ESP.getPsramSize();
      psram_free = ESP.getFreePsram();
    }
    MQTT_DEBUG_PRINTLN("PSRAM: found=%s, size=%u, free=%u",
      psram_available ? "YES" : "NO", psram_size, psram_free);
    if (!psram_available) {
      MQTT_DEBUG_PRINTLN("PSRAM: board has PSRAM flag but psramFound()=false. "
        "Trying explicit psramInit()...");
      bool init_result = psramInit();
      MQTT_DEBUG_PRINTLN("PSRAM: psramInit() returned %s", init_result ? "true" : "false");
      if (init_result) {
        psram_size = ESP.getPsramSize();
        psram_free = ESP.getFreePsram();
        MQTT_DEBUG_PRINTLN("PSRAM: after init - size=%u, free=%u", psram_size, psram_free);
      }
    }
    // Log internal heap for comparison
    MQTT_DEBUG_PRINTLN("PSRAM: internal_free=%u, internal_max_alloc=%u",
      heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
      heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  }
  #else
  MQTT_DEBUG_PRINTLN("PSRAM: not configured for this board (no BOARD_HAS_PSRAM)");
  #endif

  #ifdef MQTT_TLS_OUT_RECORD_LEN
  MQTT_DEBUG_PRINTLN("TLS outbound record: %d bytes (reduced)", MQTT_TLS_OUT_RECORD_LEN);
  #endif

  // Install the TLS allocator before the bridge task exists, so no TLS session depends on NTP ordering.
  installTlsAllocatorOnce();

  // Limit active slots based on available memory (see getMaxActiveSlots()).
  _max_active_slots = getMaxActiveSlots();
  MQTT_DEBUG_PRINTLN("Max active slots: %d", _max_active_slots);

  // Ethernet needs no credentials; Wi-Fi preserves the existing SSID gate.
  if (!isNetworkConfigValid(_obs)) {
    MQTT_DEBUG_PRINTLN("MQTT Bridge initialization skipped - %s is not configured",
                       _network->mediumName());
    return;
  }

  // These are begin()/end()-scoped on PSRAM targets. Allocation happens after
  // the PSRAM probe above so a late psramInit() has taken effect.
  allocateRuntimeBuffers();

  refreshOriginFromPrefs();

  strncpy(_iata, _obs->mqtt_iata, sizeof(_iata) - 1);
  _iata[sizeof(_iata) - 1] = '\0';

  StrHelper::stripSurroundingQuotes(_iata, sizeof(_iata));

  // Convert IATA code to uppercase (IATA codes are conventionally uppercase)
  for (int i = 0; _iata[i]; i++) {
    _iata[i] = toupper(_iata[i]);
  }

  // Initial snapshot of the publish toggles. NOTE: the publish hot paths read
  // these live from _obs->mqtt_* (status/packets/raw/rx/tx) so a CLI/web `set`
  // takes effect without a bridge restart; these members are kept only for
  // startup logging/back-compat and are not the source of truth.
  _status_enabled = _obs->mqtt_status_enabled;
  _packets_enabled = _obs->mqtt_packets_enabled;
  _raw_enabled = _obs->mqtt_raw_enabled;
  _rx_enabled = _obs->mqtt_rx_enabled;
  _tx_mode = _obs->mqtt_tx_enabled;  // 0=off, 1=all, 2=advert
  // Set status interval to 5 minutes (300000 ms), or use preference if set and valid
  if (_obs->mqtt_status_interval >= 1000 && _obs->mqtt_status_interval <= 3600000) {
    _status_interval = _obs->mqtt_status_interval;
  } else {
    // Invalid or uninitialized value - fix it in preferences and use default
    _obs->mqtt_status_interval = 300000; // Fix the preference value
    _status_interval = 300000; // 5 minutes default
  }

  // Check for configuration mismatch: bridge.source=tx but mqtt.tx=off
  checkConfigurationMismatch();

  MQTT_DEBUG_PRINTLN("Config: Origin=%s, IATA=%s, Device=%s", _origin, _iata, _device_id);

  // Apply slot presets from preferences
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    const char* preset_name = _obs->mqtt_slot_preset[i];
    copySlotIata(i);
    if (preset_name[0] != '\0' && strcmp(preset_name, MQTT_PRESET_NONE) != 0) {
      if (strcmp(preset_name, MQTT_PRESET_CUSTOM) == 0) {
        // Custom broker: copy host/port/username/password from prefs
        _slots[i].preset = nullptr;
        strncpy(_slots[i].host, _obs->mqtt_slot_host[i], sizeof(_slots[i].host) - 1);
        _slots[i].host[sizeof(_slots[i].host) - 1] = '\0';
        if (strlen(_slots[i].host) == 0) {
          MQTT_DEBUG_PRINTLN("MQTT%d: custom preset has no server configured, disabling", i + 1);
          _slots[i].enabled = false;
          continue;
        }
        _slots[i].enabled = true;
        _slots[i].port = _obs->mqtt_slot_port[i];
        strncpy(_slots[i].username, _obs->mqtt_slot_username[i], sizeof(_slots[i].username) - 1);
        _slots[i].username[sizeof(_slots[i].username) - 1] = '\0';
        strncpy(_slots[i].password, _obs->mqtt_slot_password[i], sizeof(_slots[i].password) - 1);
        _slots[i].password[sizeof(_slots[i].password) - 1] = '\0';
        strncpy(_slots[i].audience, _obs->mqtt_slot_audience[i], sizeof(_slots[i].audience) - 1);
        _slots[i].audience[sizeof(_slots[i].audience) - 1] = '\0';
      } else {
        const MQTTPresetDef* preset = findMQTTPreset(preset_name);
        if (preset) {
          _slots[i].enabled = true;
          _slots[i].preset = preset;
          if (mqttPresetNeedsSlotCredentials(preset)) {
            strncpy(_slots[i].username, _obs->mqtt_slot_username[i], sizeof(_slots[i].username) - 1);
            _slots[i].username[sizeof(_slots[i].username) - 1] = '\0';
            strncpy(_slots[i].password, _obs->mqtt_slot_password[i], sizeof(_slots[i].password) - 1);
            _slots[i].password[sizeof(_slots[i].password) - 1] = '\0';
          }
        } else {
          MQTT_DEBUG_PRINTLN("MQTT%d: unknown preset '%s', disabling", i + 1, preset_name);
          _slots[i].enabled = false;
        }
      }
    } else {
      // Prefs say this slot is off. Without this the slot keeps whatever the previous
      // begin() left in RAM, so a restart resurrects a broker the operator disabled and
      // reconnects to it with the old credentials. teardownSlot() deliberately preserves
      // enabled/preset, and the constructor only clears them once, so nothing else does.
      // Config fields only: the client belongs to destroySlotClients() and the token
      // buffer to releaseSlotAuthToken(), and clearing either here would strand a pointer
      // esp-mqtt still holds.
      _slots[i].enabled = false;
      _slots[i].preset = nullptr;
      _slots[i].host[0] = '\0';
      _slots[i].username[0] = '\0';
      _slots[i].password[0] = '\0';
      _slots[i].audience[0] = '\0';
      _slots[i].port = 0;
    }
  }

  // Log slot configuration
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].enabled) {
      if (_slots[i].preset) {
        MQTT_DEBUG_PRINTLN("MQTT%d: preset=%s", i + 1, _slots[i].preset->name);
      } else {
        MQTT_DEBUG_PRINTLN("MQTT%d: custom=%s:%d", i + 1, _slots[i].host, _slots[i].port);
      }
    } else {
      MQTT_DEBUG_PRINTLN("MQTT%d: none", i + 1);
    }
  }

#if defined(WITH_REPEATER_POLL)
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) publishPollSlotBroker(i);
#endif

  #ifdef ESP_PLATFORM
  // Create FreeRTOS queue; use PSRAM storage when available
  #ifdef BOARD_HAS_PSRAM
  _packet_queue_storage = (uint8_t*)psram_malloc(MAX_QUEUE_SIZE * sizeof(QueuedPacket));
  if (_packet_queue_storage != nullptr) {
    _packet_queue_handle = xQueueCreateStatic(MAX_QUEUE_SIZE, sizeof(QueuedPacket), _packet_queue_storage, &_packet_queue_struct);
  } else {
    _packet_queue_handle = nullptr;
  }
  #else
  // Non-PSRAM: use inline class-member storage with static queue creation.
  // Eliminates a separate heap allocation, reducing startup fragmentation.
  _packet_queue_storage = _packet_queue_inline;
  _packet_queue_handle = xQueueCreateStatic(MAX_QUEUE_SIZE, sizeof(QueuedPacket),
                                             _packet_queue_storage, &_packet_queue_struct);
  #endif
  if (_packet_queue_handle == nullptr) {
    _packet_queue_handle = xQueueCreate(MAX_QUEUE_SIZE, sizeof(QueuedPacket));
  }
  if (_packet_queue_handle == nullptr) {
    MQTT_DEBUG_PRINTLN("Failed to create packet queue!");
    #if defined(BOARD_HAS_PSRAM)
    psram_free(_packet_queue_storage);
    #endif
    _packet_queue_storage = nullptr;
    releaseRuntimeBuffers();
    return;
  }

  // Create FreeRTOS task for MQTT/WiFi processing on Core 0
  #ifndef MQTT_TASK_CORE
  #define MQTT_TASK_CORE 0
  #endif
  #ifndef MQTT_TASK_STACK_SIZE
  #define MQTT_TASK_STACK_SIZE 8192
  #endif
  #ifndef MQTT_TASK_PRIORITY
  #define MQTT_TASK_PRIORITY 1
  #endif

  // Task stack: dynamic allocation (internal RAM). A PSRAM-backed stack was tried and
  // reverted — it resets some boards (e.g. Heltec V4) when the task runs from PSRAM.
  _mqtt_task_handle = nullptr;
  // Clear the cooperative-stop handshake before the new task starts reading it.
  // deliverStop() leaves _stop_requested latched true after a stop cycle, so a
  // restart must reset it or the fresh task would self-terminate immediately.
  _stop_requested.store(false, std::memory_order_relaxed);
  _stop_acked.store(false, std::memory_order_relaxed);
  _teardown_complete.store(false, std::memory_order_relaxed);
  BaseType_t create_result = xTaskCreatePinnedToCore(
    mqttTask,
    "MQTTBridge",
    MQTT_TASK_STACK_SIZE,
    this,
    MQTT_TASK_PRIORITY,
    &_mqtt_task_handle,
    MQTT_TASK_CORE
  );
  if (create_result != pdPASS) _mqtt_task_handle = nullptr;
  if (_mqtt_task_handle == nullptr) {
    MQTT_DEBUG_PRINTLN("Failed to create MQTT task!");
    vQueueDelete(_packet_queue_handle);
    _packet_queue_handle = nullptr;
    #if defined(BOARD_HAS_PSRAM)
    psram_free(_packet_queue_storage);
    #endif
    _packet_queue_storage = nullptr;
    releaseRuntimeBuffers();
    return;
  }

  MQTT_DEBUG_PRINTLN("MQTT task created on Core %d", MQTT_TASK_CORE);
  #else
  // Non-ESP32: initialize the selected network directly (no task).
  _network->begin(_obs->wifi_ssid, _obs->wifi_password);

  // NOTE: Slot setup deferred until after NTP sync in loop()
  #endif

  // MQTT client objects are NOT allocated here. setupSlot() creates one on a slot's
  // first setup, so unconfigured and capped-off slots never cost their ~1.3 KB of
  // internal DRAM. Once created a client lives for the bridge's lifetime, so the
  // reconfigure/reconnect paths still reuse the same mbedTLS context instead of
  // churning ~40 KB of internal heap per cycle.

  // Sync the lifecycle Coordinator to Running now that all resources exist and
  // the task is created. Driven only on the success path: the failure rollbacks
  // above already free what they acquired and leave the bridge Stopped, so we
  // must not also fire the state machine's release effect there (double free).
  // A fresh start also clears any dirty-stop latch (re-enabling OTA flashing).
  _lifecycle.requestStart();    // Stopped -> Starting (startTask() is a no-op here)
  _lifecycle.onTaskStarted();   // Starting -> Running

  _breaker_probe_min.store(_obs->mqtt_breaker_probe_min, std::memory_order_relaxed);
  _initialized = true;
  s_mqtt_bridge_instance = this;
  MQTT_DEBUG_PRINTLN("MQTT Bridge initialized");
}

void MQTTBridge::setBreakerProbeMinutes(uint8_t minutes) {
  if (s_mqtt_bridge_instance != nullptr) {
    s_mqtt_bridge_instance->_breaker_probe_min.store(minutes, std::memory_order_relaxed);
  }
}

// ---------------------------------------------------------------------------
// end()
// ---------------------------------------------------------------------------
void MQTTBridge::end() {
  MQTT_DEBUG_PRINTLN("Stopping MQTT Bridge...");

  // Idempotent stop: nothing to tear down if we never started (or already stopped).
  if (!_initialized) {
    MQTT_DEBUG_PRINTLN("MQTT Bridge already stopped - end() ignored");
    return;
  }

  // Stop new diagnostic reads through the singleton before teardown begins.
  s_mqtt_bridge_instance = nullptr;

  // A pending diagnostic cannot outlive the task that services it. Drop the
  // request and mark any in-flight probe as no longer running, so a later read
  // (or the next run) does not wait on a probe that will never complete.
  _ntp_diag_request_id.store(0, std::memory_order_release);
  _ntp_diag_running_id.store(0, std::memory_order_release);

  // Size the stop timeout to the work about to happen: each enabled slot's
  // mbedTLS/wss client takes ~5-6 s to disconnect + destroy, sequentially (Phase
  // 0 hardware characterization). A flat bound force-killed healthy multi-slot
  // nodes and withheld OTA; the slot-scaled budget lets a normal teardown ack
  // cleanly. Count enabled slots (the ones that connect); a disabled slot's
  // client destroys quickly. Must run BEFORE requestStop() arms the window.
  int stop_slots = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].enabled) stop_slots++;
  }
  _lifecycle.setStopTimeoutMs(mqttStopTimeoutForSlots(stop_slots));
  MQTT_DEBUG_PRINTLN("MQTT stop: %d enabled slot(s), timeout %lu ms",
                     stop_slots, (unsigned long)_lifecycle.stopTimeoutMs());

  // Cooperative shutdown (Phase 5). Request the stop, then let the lifecycle
  // Coordinator drive it. On ESP32 the MQTT task (Core 0) tears down its own
  // clients where the mbedTLS contexts live and acknowledges via _stop_acked;
  // the queue/buffer release happens inside LifecycleOps::releaseResources()
  // once the Coordinator reaches Stopped (clean ack OR the reviewed timeout
  // fallback). This replaces the former blind vTaskDelete that could kill the
  // task mid-mbedTLS and then free client buffers on a corrupted heap.
  _lifecycle.requestStop();  // Running -> StopRequested; deliverStop() sets _stop_requested

#ifdef ESP_PLATFORM
  // Wait (bounded) for the task to acknowledge. tick() synthesizes the timeout
  // if the task never acks. Checking the ack first each iteration means a stop
  // that completes right as the timeout expires is still treated as clean.
  while (_lifecycle.isStopInProgress()) {
    if (_stop_acked.load(std::memory_order_acquire)) {
      _lifecycle.onTaskStopped();   // -> Stopped (proven): releaseResources()
      break;
    }
    _lifecycle.tick();              // may fire StopTimedOut -> StopUnproven: releases NOTHING
    if (!_lifecycle.isStopInProgress()) break;
    vTaskDelay(pdMS_TO_TICKS(20));
  }
#else
  // Non-ESP32: the bridge runs cooperatively in loop(); there is no separate
  // task to signal. Drive straight to a clean Stopped and let releaseResources()
  // perform the (unchanged) synchronous teardown.
  _stop_acked = true;
  _lifecycle.onTaskStopped();
#endif

  // Timezone is inline class storage (_timezone_storage) — nothing to delete.
  // The shared JSON document's pools were freed by releaseRuntimeBuffers() above.
  // Not running either way, so diagnostics and publishing stop. What differs is
  // ownership: after an unproven stop the task may still be alive and every
  // resource it can reach is deliberately still allocated (nothing was freed
  // above). begin() refuses until the task acknowledges, so _initialized == false
  // cannot be turned into a second task over the same state.
  _initialized = false;
  _slots_setup_done = false;  // Reset so deferred setup runs again on next begin()
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) _slot_reconfigure_pending[i] = false;
  s_stop_unproven = _lifecycle.isStopUnproven();
  if (_lifecycle.isStopUnproven()) {
    MQTT_DEBUG_PRINTLN("MQTT Bridge stop UNPROVEN after %lu ms: task did not acknowledge. "
                       "Nothing released, OTA blocked; restart waits for its late ack (reboot if it never comes).",
                       (unsigned long)_lifecycle.stopTimeoutMs());
  } else {
    MQTT_DEBUG_PRINTLN("MQTT Bridge stopped (clean)");
    // Let deferred task cleanup finish before any caller allocates again.
    vTaskDelay(pdMS_TO_TICKS(MQTT_POST_STOP_SETTLE_MS));
  }
}

// A stop whose deadline passed unproven is not necessarily wedged forever: the
// MQTT task may simply have been slow (a blackholed WSS broker can hold
// esp_mqtt_client_stop() well past the budget). Its acknowledgement means the
// same thing whenever it arrives — teardown finished and the task is about to
// stop executing — so honour it late: release the resources that were withheld
// and let the bridge be restartable again. Called from begin() (the moment it
// matters) and from the diagnostics path, both on the loop task.
void MQTTBridge::pollLateStopAck() {
  if (!_lifecycle.isStopUnproven()) return;
#ifdef ESP_PLATFORM
  if (!_stop_acked.load(std::memory_order_acquire)) return;
  MQTT_DEBUG_PRINTLN("MQTT task acknowledged its stop late - releasing withheld resources");
  _lifecycle.onTaskStopped();   // StopUnproven -> Stopped: releaseResources()
  vTaskDelay(pdMS_TO_TICKS(MQTT_POST_STOP_SETTLE_MS));
  s_stop_unproven = false;
#endif
}

// ---------------------------------------------------------------------------
// LifecycleOps — binds MQTTLifecycle::Ops (the pure, host-tested spec) to the
// FreeRTOS / PsychicMqttClient runtime. Every method runs on the loop task
// (Core 1): the Coordinator that calls them is driven only from begin()/end().
// ---------------------------------------------------------------------------
uint32_t MQTTBridge::LifecycleOps::nowMs() {
  return (uint32_t)millis();
}

void MQTTBridge::LifecycleOps::startTask() {
  // No-op: begin() owns task/queue/buffer creation and its rollback paths. The
  // Coordinator is synced to Running there via requestStart()/onTaskStarted().
}

void MQTTBridge::LifecycleOps::deliverStop() {
  // Clear the completion flags before raising the request, so the task cannot
  // observe a stale ack from a previous cycle. Release on the request store
  // publishes those clears to the MQTT task.
  _b->_stop_acked.store(false, std::memory_order_relaxed);
  _b->_teardown_complete.store(false, std::memory_order_relaxed);
  _b->_stop_requested.store(true, std::memory_order_release);
}

void MQTTBridge::LifecycleOps::releaseResources() {
  MQTTBridge* b = _b;
#ifdef ESP_PLATFORM
  // This effect now fires ONLY after an acknowledged stop — timely or late (see
  // MQTTLifecycle: StopTimedOut leads to StopUnproven, which releases nothing).
  // So there is no force-kill branch here any more, and there must not be one:
  // the task published the ack from its trampoline immediately before
  // vTaskDelete(nullptr), after destroying its own clients on Core 0. Deleting
  // that task from here, or tearing its clients down a second time, was the
  // reviewed use-after-free (F01, soak blocker #20).
  //
  // The MQTT task self-terminates; FreeRTOS reclaims its stack/TCB in the idle
  // task. We only drop our handle reference.
  b->_mqtt_task_handle = nullptr;

  // Drain and delete the FreeRTOS packet queue (value-copied packets, no
  // external pointers to clean up). Safe on Core 1: not a TLS resource.
  if (b->_packet_queue_handle != nullptr) {
    QueuedPacket queued;
    while (xQueueReceive(b->_packet_queue_handle, &queued, 0) == pdTRUE) {
      b->_queue_count--;
    }
    vQueueDelete(b->_packet_queue_handle);
    b->_packet_queue_handle = nullptr;
  }
  #if defined(BOARD_HAS_PSRAM)
  psram_free(b->_packet_queue_storage);
  #endif
  b->_packet_queue_storage = nullptr;
#else
  // Non-ESP32 circular buffer + synchronous client teardown (unchanged behavior).
  for (int i = 0; i < b->_queue_count; i++) {
    int index = (b->_queue_head + i) % MAX_QUEUE_SIZE;
    memset(&b->_packet_queue[index], 0, sizeof(QueuedPacket));
  }
  b->_queue_count = 0;
  b->_queue_head = 0;
  b->_queue_tail = 0;
  memset(b->_packet_queue, 0, sizeof(b->_packet_queue));
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) b->teardownSlot(i);
  b->destroySlotClients();
#endif

  b->releaseRuntimeBuffers();
}

void MQTTBridge::LifecycleOps::onStopComplete(bool clean) {
  MQTT_DEBUG_PRINTLN("MQTT stop %s", clean
                     ? "acknowledged (clean)"
                     : "TIMED OUT (dirty; OTA flashing withheld)");
}

// ---------------------------------------------------------------------------
// FreeRTOS task entry point
// ---------------------------------------------------------------------------
#ifdef ESP_PLATFORM
void MQTTBridge::mqttTask(void* parameter) {
  MQTTBridge* bridge = static_cast<MQTTBridge*>(parameter);
  if (bridge) {
    bridge->mqttTaskLoop();
    // Last act before ceasing to execute: publish the stop acknowledgement, but
    // only if the loop actually completed its ordered teardown. An unexpected
    // return (mqttTaskLoop() has no other exit) must not tell the owner it is
    // safe to free the queue, the buffers and the clients.
    if (bridge->_teardown_complete.load(std::memory_order_acquire)) {
      bridge->_stop_acked.store(true, std::memory_order_release);
    }
  }
  vTaskDelete(nullptr);
}

void MQTTBridge::initializeNetworkInTask() {
  MQTT_DEBUG_PRINTLN("Initializing %s network in MQTT task...", _network->mediumName());

  _network->setWifiTxPower(_obs->wifi_tx_power);
  // begin() is idempotent and deliberately leaves an already-up link alone.
  // MQTT end()/begin() cycles therefore keep the transport alive for OTA and do
  // not race the first DNS lookup after a bridge restart.
  if (!_network->begin(_obs->wifi_ssid, _obs->wifi_password)) {
    MQTT_DEBUG_PRINTLN("%s network initialization failed", _network->mediumName());
  } else if (_network->isConnected() && !_ntp_synced && !_ntp_sync_pending) {
    _ntp_sync_pending = true;
  }

  // NOTE: Slot setup is deferred until after NTP sync in mqttTaskLoop().
  // JWT-auth slots need valid timestamps for token creation, and connecting
  // before NTP sync just wastes heap on TLS handshakes that will be rejected.

  MQTT_DEBUG_PRINTLN("%s network initialization started in task", _network->mediumName());
}

// ---------------------------------------------------------------------------
// mqttTaskLoop() - main loop running on Core 0
// ---------------------------------------------------------------------------
void MQTTBridge::mqttTaskLoop() {
  // Initialize the selected physical network first.
  initializeNetworkInTask();

  // Wait a bit for WiFi to start connecting
  vTaskDelay(pdMS_TO_TICKS(1000));

  // Treat the first post-settle sample as an edge. A fast Wi-Fi association
  // may complete during the delay above, before the task has sampled state;
  // initializing from the live value would then defer NTP until its retry.
  bool network_was_connected = false;
  unsigned long last_ntp_attempt = 0;

  // Main task loop
  #ifdef MQTT_MEMORY_DEBUG
  static unsigned long last_agent_log = 0;
  #endif
  while (true) {
    // Cooperative stop (Phase 5). end() on the loop task (Core 1) set this flag.
    // Tear down our own clients HERE on Core 0 — where the mbedTLS/transport
    // state lives — instead of letting Core 1 free them after a blind
    // vTaskDelete. Acknowledge LAST so end() only frees the queue/buffers once
    // this teardown has completed, then self-terminate via the mqttTask()
    // trampoline (vTaskDelete(nullptr)).
    if (_stop_requested.load(std::memory_order_acquire)) {
      MQTT_DEBUG_PRINTLN("MQTT task: cooperative stop - tearing down clients on Core 0");
#if defined(WITH_REPEATER_POLL)
      // End a running session first so its TLS working set is not competing with teardown.
      stopPollControl();
#endif
      // Drop queued reconfigures so shutdown does not start a handshake.
      for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
        _slot_reconfigure_pending[i] = false;
        teardownSlot(i);
      }
      destroySlotClients();

      // The acknowledgement means "every client is destroyed, nothing I own is
      // still running". One client whose esp_mqtt_client_stop() never completed
      // makes that false — destroySlotClients() deliberately skipped it and its
      // SDK task may still be executing — so the ack must be WITHHELD, whatever
      // the other slots did. Publishing it anyway would tell the owner to free
      // the queue and buffers and allow a restart while that task lives, which
      // is the ownership ambiguity this whole contract exists to remove.
      MqttClientState states[RUNTIME_MQTT_SLOTS];
      for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) states[i] = _slots[i].client_state;
      if (!mqttStopMayBeAcknowledged(states, RUNTIME_MQTT_SLOTS)) {
        for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
          if (!mqttClientStateIsProvenStopped(states[i])) {
            MQTT_DEBUG_PRINTLN("MQTT%d stop unproven (%s) - withholding the bridge stop ack",
                               i + 1, mqttClientStateName(states[i]));
          }
        }
        // Leave _teardown_complete false: the trampoline publishes no ack, the
        // owner's stop times out into StopUnproven, and nothing is released or
        // restarted for the rest of this boot.
        return;
      }

#if defined(WITH_REPEATER_POLL)
      // Orphaned workers still own TLS resources, so they delay the same stop ack.
      if (s_poll_session_alive.load(std::memory_order_acquire)) {
        MQTT_DEBUG_PRINTLN("MQTT control worker still alive - withholding the bridge stop ack");
        while (s_poll_session_alive.load(std::memory_order_acquire)) {
          vTaskDelay(pdMS_TO_TICKS(10));
        }
        MQTT_DEBUG_PRINTLN("MQTT control worker stopped - bridge stop ack may proceed");
      }
#endif

      // Record that the ordered teardown finished, but do NOT publish the ack
      // here: the owner treats the ack as permission to free everything this
      // task can reach, and between this point and vTaskDelete(nullptr) the task
      // is still executing. mqttTask() publishes it as its last act.
      _teardown_complete.store(true, std::memory_order_release);
      return;
    }

    #ifdef MQTT_MEMORY_DEBUG
    // #region agent log
    unsigned long now_loop = millis();
    if (now_loop - last_agent_log >= 60000) {
      last_agent_log = now_loop;
      size_t free_h = ESP.getFreeHeap();
      size_t max_alloc = ESP.getMaxAllocHeap();
      unsigned long internal_f = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
      unsigned long spiram_f = 0;
      #ifdef BOARD_HAS_PSRAM
      spiram_f = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
      #endif
      agentLogHeap("MQTTBridge.cpp:mqttTaskLoop", "mqtt_loop_60s", "H5", free_h, max_alloc, internal_f, spiram_f);
    }
    // #endregion
    #endif

    unsigned long now = millis();

    // Periodic heap + publish-health snapshot. Gated behind MQTT_MEMORY_DEBUG (a
    // dedicated diagnostics flag, NOT enabled on production or plain MQTT_DEBUG builds)
    // so it stays off by default — the same data is available on demand via the
    // `get mqtt.stats` CLI command (formatMqttStatsReply / logMemoryStatus()).
    #ifdef MQTT_MEMORY_DEBUG
    static unsigned long last_mem_log = 0;
    if (now - last_mem_log >= 30000) {
      last_mem_log = now;
      logMemoryStatus();
    }
    #endif

    handleNetworkConnection(now);

    // Schedule once per link-up edge. Failed syncs are owned by the 30-second
    // retry below; re-arming here on every loop would make a blocked NTP path
    // run the multi-second sync sequence back-to-back forever.
    const bool network_connected = _network->isConnected();
    _ntp_sync_pending = NetworkPolicy::ntpPendingAfterConnectivitySample(
        _ntp_synced, _ntp_sync_pending, network_was_connected,
        network_connected);
    network_was_connected = network_connected;
    if (_ntp_sync_pending && network_connected) {
      _ntp_sync_pending = false;
      last_ntp_attempt = now;
      syncTimeWithNTP();
    }

    // Retry NTP every 30s if initial sync failed (slots can't start without valid time)
    if (NetworkPolicy::ntpRetryDue(
            _ntp_synced, network_connected, (uint32_t)now,
            (uint32_t)last_ntp_attempt)) {
      last_ntp_attempt = now;
      syncTimeWithNTP();
    }

    // Process a CLI-requested forced NTP sync (queued from Core 1). Running it here
    // keeps all NTP I/O on Core 0; requestForcedNtpSync() blocks the CLI thread until
    // we publish the outcome below.
    if (_ntp_force_requested) {
      _ntp_force_requested = false;
      // primary_only: validate just the server that was set, so a typo fails fast.
      bool ok = syncTimeWithNTP(/*force=*/true, /*primary_only=*/true,
                                /*attempts_per_server=*/2, /*allow_step_back=*/true);
      _ntp_force_result = ok;
      _ntp_force_done = true;  // set last so the waiter sees a consistent result
    }

    // Service a CLI-requested NTP connectivity diagnostic (queued from Core 1).
    // Probe-only — never touches the system clock. The reader does not wait: it
    // returns immediately and picks up the snapshot on its next read.
    {
      const uint32_t wanted = _ntp_diag_request_id.load(std::memory_order_acquire);
      if (wanted != 0 && wanted != _ntp_diag_completed_id.load(std::memory_order_relaxed)) {
        // Publish the start time before the id so a reader that sees the id also
        // sees the time.
        _ntp_diag_started_ms.store((uint32_t)millis(), std::memory_order_relaxed);
        _ntp_diag_running_id.store(wanted, std::memory_order_release);
        runNtpDiagProbe(wanted);
        _ntp_diag_running_id.store(0, std::memory_order_release);
      }
    }

    // Deferred slot setup: wait until NTP is synced so JWT tokens get valid timestamps.
    // Slots themselves start in maintainSlotConnections(), one per pass.
    if (_ntp_synced && !_slots_setup_done) {
      MQTT_DEBUG_PRINTLN("NTP synced, setting up MQTT slots (max %d active)...", _max_active_slots);
      beginDeferredSlotSetup();
    }

    // One queued reconfigure per pass. A multi-slot save must not handshake them all at once.
    applyPendingSlotReconfigures();

    // Publish on-connect status for slots whose onConnect callback fired since
    // the last loop. Raised on the esp-mqtt event task, consumed here on the
    // bridge task so the shared status doc/buffer/origin are only ever touched
    // from Core 0 (see the onConnect handler / A2). Clear before publishing so a
    // reconnect during the publish re-arms for the next loop rather than being
    // lost; publishStatusToSlot() re-checks slot.connected and no-ops if dropped.
    for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
      if (_status_publish_pending[i]) {
        _status_publish_pending[i] = false;
        publishStatusToSlot(i);
      }
    }

    // Erase a reported flash core dump here, at shallow stack depth, not inside a publish.
    CrashReport::service();

    // Sample this task's stack headroom about once a second for `get mqtt.stacks`.
    static uint32_t last_stack_sample_ms = 0;
    if ((uint32_t)(millis() - last_stack_sample_ms) >= 1000) {
      last_stack_sample_ms = millis();
      _stack_free_bridge.store((uint32_t)uxTaskGetStackHighWaterMark(nullptr), std::memory_order_relaxed);
    }

    // Maintain slot connections (token renewal, reconnect with backoff)
    maintainSlotConnections();

    // Process packet queue
    processPacketQueue();

#if defined(WITH_MQTT_NEIGHBORS)
    // Consume a pending neighbors snapshot handed over by the mesh (Core 1).
    // The pending flag stays raised across the whole publish so a second
    // request is rejected until this one completes (see requestPublishNeighbors).
    if (_neighbors_publish_pending.load(std::memory_order_acquire)) {
      bool ok = publishNeighbors();
      _neighbors_last_result.store(ok ? NBR_RESULT_OK : NBR_RESULT_FAIL,
                                   std::memory_order_relaxed);
      // MQTT_DEBUG_PRINTLN concatenates its format as a string literal, so the
      // argument must be a literal, not a ternary expression.
      if (ok) {
        MQTT_DEBUG_PRINTLN("Neighbors published");
      } else {
        MQTT_DEBUG_PRINTLN("Neighbors publish failed");
      }
      _neighbors_publish_pending.store(false, std::memory_order_release);
    }
#endif

#if defined(WITH_REPEATER_POLL)
    if (_poll_used.load(std::memory_order_acquire)) {
      servicePollControl();
      servicePollClaim();
      servicePollReading();
    }
#endif

#ifdef WITH_SNMP
    // SNMP agent loop — process incoming UDP requests
    if (_snmp_agent) {
      if (!_snmp_agent->isRunning() && _network->isConnected() && _obs->snmp_enabled) {
        _snmp_agent->begin(_obs->snmp_community);
        MQTT_DEBUG_PRINTLN("SNMP agent started on port 161 (community: %s)", _obs->snmp_community);
      }
      if (_snmp_agent->isRunning()) {
        // Update MQTT stats from this core
        int connected = 0;
        for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
          if (_slots[i].enabled && _slots[i].connected) connected++;
        }
        _snmp_agent->updateMQTTStats(connected, _queue_count, _skipped_publishes);
        _snmp_agent->loop();
      }
    }
#endif

    // Periodic configuration check (throttled to avoid spam)
    checkConfigurationMismatch();

    // Periodic NTP refresh (every hour): a validated probe, one attempt per
    // server. Blocks this task for about one probe timeout per server that does
    // not answer (see refreshNTP()).
    if (_network->isConnected() && now - _last_ntp_sync > 3600000) {
      refreshNTP();
    }

    // Forget day-old evidence so a millis() wrap cannot make it look fresh again.
    if (ntpEvidenceAgeMs() != kNoNtpEvidence && ntpEvidenceAgeMs() > 24UL * 3600UL * 1000UL) {
      _ntp_reply_ms.store(0, std::memory_order_relaxed);
    }
    // While every slot is down, keep the self-heal reachability evidence no older
    // than the probe interval; the hourly refresh alone can leave it stale.
    if (_ntp_synced && _network->isConnected() && connectedSlotCount() == 0 &&
        !_stop_requested.load(std::memory_order_acquire) &&
        (uint32_t)((uint32_t)millis() - _last_reachability_probe_ms) >= kReachabilityProbeIntervalMs &&
        ntpEvidenceAgeMs() >= kReachabilityProbeIntervalMs) {
      _last_reachability_probe_ms = (uint32_t)millis();
      probeNtpReachability();
    }

    portENTER_CRITICAL(&_ack_mux);
    const uint32_t ack_now = millis();
    for (auto& ack : _acks) {
      if (_obs->mqtt_status_enabled) ack.tick(ack_now);
      else ack.resetSession();
    }
    portEXIT_CRITICAL(&_ack_mux);

    // Publish status updates (handle millis() overflow correctly).
    // Read the toggle live from prefs (like mqtt.packets/rx/tx below) so a
    // CLI/web `set mqtt.status` change applies without a bridge restart.
    if (_obs->mqtt_status_enabled) {
      bool has_destinations = _cached_has_connected_slots;

      // Early exit if no destinations - skip all the expensive logic below
      if (!has_destinations) {
        if (_last_status_retry != 0) {
          _last_status_retry = 0;
        }
      } else {
        bool should_publish = false;

        // First, check if we need to respect retry interval (prevents spam when publish keeps failing)
        if (_last_status_retry != 0) {
          unsigned long retry_elapsed = (now >= _last_status_retry) ?
                                       (now - _last_status_retry) :
                                       (ULONG_MAX - _last_status_retry + now + 1);
          if (retry_elapsed < STATUS_RETRY_INTERVAL) {
            should_publish = false;
          } else {
            should_publish = true;
          }
        } else {
          if (_last_status_publish == 0) {
            should_publish = true;
          } else {
            unsigned long elapsed = (now >= _last_status_publish) ?
                                   (now - _last_status_publish) :
                                   (ULONG_MAX - _last_status_publish + now + 1);
            should_publish = (elapsed >= _status_interval);
          }
        }

        if (should_publish) {
          if (_last_status_publish != 0) {
            unsigned long elapsed = (now >= _last_status_publish) ?
                                   (now - _last_status_publish) :
                                   (ULONG_MAX - _last_status_publish + now + 1);
            MQTT_DEBUG_PRINTLN("Status publish timer expired (elapsed: %lu ms, interval: %lu ms)", elapsed, _status_interval);
          } else {
            MQTT_DEBUG_PRINTLN("Status publish attempt (first publish or retry)");
          }

          _last_status_retry = now;
          if (publishStatus()) {
            _last_status_publish = now;
            _last_status_retry = 0;
            MQTT_DEBUG_PRINTLN("Status published successfully, next publish in %lu ms", _status_interval);
          } else {
            MQTT_DEBUG_PRINTLN("Status publish failed, will retry in %lu ms", STATUS_RETRY_INTERVAL);
          }
        }
      }
    }

    // Update cached connection status periodically (every 5 seconds)
    // This ensures cache stays accurate even if callbacks miss updates
    static unsigned long last_slot_status_update = 0;
    if (now - last_slot_status_update > 5000) {
      updateCachedConnectionStatus();
      last_slot_status_update = now;
    }

    // Adaptive delay: 5 ms when packets are queued, 50 ms when idle.
    // The previous "status approaching" check (widening to 5 ms for 10 s before each status
    // publish) caused 2 000 unnecessary wakeups per interval; the 50 ms idle tick catches
    // the status deadline with at most 50 ms of extra latency, which is irrelevant at a
    // 5-minute interval.
    vTaskDelay(pdMS_TO_TICKS(_queue_count > 0 ? 5 : 50));
  }
}
#endif

// ---------------------------------------------------------------------------
// Slot management
// ---------------------------------------------------------------------------

// Allocate this slot's PsychicMqttClient and register its persistent callbacks.
// Called from setupSlot(), i.e. only for a slot that is enabled, within the active
// cap, and ready to connect — a client is ~1.3 KB of internal DRAM and does nothing
// at all until setupSlot() runs (the reconnect ladder is gated on
// initial_connect_done), so slots that are unconfigured or capped off never get one.
//
// Once created the object lives until destroySlotClients(): reconfiguring a slot
// (preset change, JWT renewal, reconnect) reuses it, so the mbedTLS context and its
// ~40 KB of internal-heap buffers are allocated once instead of every reconfigure.
// That context is created by connect(), not by this constructor, so deferring the
// allocation to first use costs nothing beyond the object itself.
bool MQTTBridge::ensureSlotClient(int index) {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return false;
  MQTTSlot& slot = _slots[index];
  if (slot.client != nullptr) return true;

  // nothrow: this framework builds with C++ exceptions enabled, so a plain new would
  // throw on exhaustion and panic the node. A slot that cannot get a client should
  // degrade to the "no client" diag state instead.
  slot.client = new (std::nothrow) PsychicMqttClient();
  if (slot.client == nullptr) {
    MQTT_DEBUG_PRINTLN("MQTT%d: out of memory allocating client", index + 1);
    return false;
  }
  slot.client_state = ClientState::Configured;
  // The SDK allocates its buffers in esp_mqtt_client_init() (inside the first
  // connect()) from the size set before it, and never resizes them. Record what
  // this client will therefore own, so a later config that needs more capacity
  // is recognised as needing a new client rather than silently truncating.
  slot.allocated_buffer_size = kMqttClientBufferSize;
  slot.client->setAutoReconnect(false);  // we handle reconnect with our own backoff

  slot.client->onConnect([this, index](bool sessionPresent) {
    noteSlotTaskStack(index);
    // A CONNECT started before this slot was disabled or reconfigured can still
    // complete afterwards. Accepting it marked a slot connected that the
    // operator had switched off, scheduled its status publish, and published
    // through the old session (F04). The bridge task owns client_state, so it
    // is the authority on whether this event was asked for.
    const ClientState st = _slots[index].client_state;
    if (!_slots[index].enabled || !(st == ClientState::Starting || st == ClientState::Disconnected)) {
      MQTT_DEBUG_PRINTLN("MQTT%d ignoring late CONNECTED (state=%s, gen=%lu, enabled=%d)",
                         index + 1, clientStateName(st),
                         (unsigned long)_slots[index].generation, (int)_slots[index].enabled);
      _slot_attempt_pending[index] = false;  // still the end of that attempt
      return;
    }
    MQTT_DEBUG_PRINTLN("MQTT%d connected", index + 1);
    _slot_attempt_pending[index] = false;
    _slots[index].client_state = ClientState::Connected;
    _slots[index].connected = true;
#ifdef ESP_PLATFORM
    _network->noteNetworkProof();
#endif
    noteSlotConnected(index, true);
    _slot_force_jwt_mint[index] = false;
    // NOTE: reconnect_backoff / max_backoff_failures are NOT reset here.
    // A CONNACK alone doesn't prove the link is healthy — a broker that
    // accepts and then drops within seconds would reset the ladder every
    // cycle and retry at the 10 s rung forever, and each retry is a full
    // TLS session alloc/free (~40 KB of internal-heap churn, a known
    // fragmentation driver). The ladder is instead cleared by
    // maintainSlotConnection() once the connection has stayed up for
    // BACKOFF_STABLE_RESET_MS, so flapping endpoints keep their earned
    // backoff level. The breaker itself does clear now: while connected
    // the diag/status must not claim the slot gave up, and the next
    // disconnect should be governed by the (still-elevated) ladder.
    _slots[index].connected_at_ms = millis();
    _slots[index].circuit_breaker_tripped = false;
    _slots[index].link_retry_pending = false;
    // After connected=true: a reader that sees the new count also sees connected.
    __atomic_fetch_add(&_slots[index].connect_count, 1U, __ATOMIC_RELEASE);
    _slots[index].last_tls_err = 0;
    _slots[index].last_tls_stack_err = 0;
    _slots[index].last_sock_errno = 0;
    _slots[index].last_connack_code = 0;
    _slots[index].last_error_time = 0;
    _slots[index].current_outage_started_ms = 0;  // clear current-outage timer for AlertReporter
    updateCachedConnectionStatus();  // bool store — safe from this (esp-mqtt) task
    // This callback runs on the client's esp-mqtt event task, not the bridge
    // task. Do NOT build/publish status here: publishStatusToSlot() writes the
    // shared _json_scratch_doc/_json_scratch_buffer/_origin that the periodic
    // publishStatus() uses on the bridge task, and two slots' callbacks could
    // race each other over them. Marshal the publish onto the bridge task via a
    // per-slot flag (see mqttTaskLoop consumer / A2).
    _status_publish_pending[index] = true;
  });
  slot.client->onPublish([this, index](int id) {
    portENTER_CRITICAL(&_ack_mux);
    _acks[index].acknowledged(id, millis());
    portEXIT_CRITICAL(&_ack_mux);
  });

  slot.client->onDisconnect([this, index](bool sessionPresent) {
    noteSlotTaskStack(index);
    MQTT_DEBUG_PRINTLN("MQTT%d disconnected", index + 1);
    // Ended an attempt that never reached onConnect. A deliberate stop clears the flag
    // first; a bounced live session is still marked connected until this handler runs,
    // so its late DISCONNECTED after a timed-out softDisconnect() is not counted either.
    if (_slot_attempt_pending[index] && !_slots[index].connected) {
      _slot_attempt_pending[index] = false;
      _slots[index].connect_failures++;
    }
    // Only a live client's disconnect is news. One arriving for a client we
    // already stopped (or quarantined) must not resurrect its state.
    if (clientStateIsLive(_slots[index].client_state)) {
      _slots[index].client_state = ClientState::Disconnected;
    }
    _slots[index].disconnect_count++;
    if (_slots[index].first_disconnect_time == 0) {
      _slots[index].first_disconnect_time = millis();
    }
    if (_slots[index].current_outage_started_ms == 0) {
      _slots[index].current_outage_started_ms = millis();
    }
    _slots[index].connected = false;
    noteSlotConnected(index, false);
    _slots[index].connected_at_ms = 0;  // stability clock only runs while connected
    updateCachedConnectionStatus();
    // Last: a reconnect admitted while this handler runs must still see the event as owed.
    _slot_disconnect_owed[index] = false;
    _recovery[index].disconnected();
  });
  slot.client->onError([this, index](esp_mqtt_error_codes error) {
    noteSlotTaskStack(index);
#ifdef ESP_PLATFORM
    if (error.error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
      // Connect failures are not proof: a cached or literal address times out on a dead link too.
      if (error.esp_tls_last_esp_err == MQTTErrorLabels::kTlsCannotResolveHostname) {
        _network->noteResolveFailure(false);
      }
    }
#endif
    _slots[index].last_tls_err = error.esp_tls_last_esp_err;
    _slots[index].last_tls_stack_err = error.esp_tls_stack_err;
    _slots[index].last_sock_errno = error.esp_transport_sock_errno;
    _slots[index].last_error_time = millis();
    // Cleared on any other error type so the diag describes the latest failure
    // rather than pairing a fresh transport error with an old refusal.
    _slots[index].last_connack_code =
        (error.error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED)
            ? (uint8_t)error.connect_return_code : 0;
    if (error.error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
      _slot_force_jwt_mint[index] = true;
      // Broker rejected the MQTT CONNECT itself — not a transport failure.
      // return code: 1=protocol, 2=client-id rejected, 3=server unavailable,
      // 4=bad username/password, 5=not authorized. Codes 3/4/5 point at a
      // server-side lockout or auth problem rather than the network.
      MQTT_DEBUG_PRINTLN("MQTT%d connection refused by broker (return code=%d)",
        index + 1, (int)error.connect_return_code);
    } else if (error.esp_tls_last_esp_err != 0 || error.esp_tls_stack_err != 0 || error.esp_transport_sock_errno != 0) {
      MQTT_DEBUG_PRINTLN("MQTT%d error: tls=%d, tls_stack=%d, sock=%d, type=%d",
        index + 1, error.esp_tls_last_esp_err, error.esp_tls_stack_err,
        error.esp_transport_sock_errno, error.error_type);
    } else {
      MQTT_DEBUG_PRINTLN("MQTT%d error: type=%d", index + 1, error.error_type);
    }
  });
  return true;
}

// Allocate this slot's JWT token buffer. Called only from createSlotAuthToken(), the
// sole writer, so a slot on a non-JWT preset (or no preset at all) never allocates.
//
// PSRAM where the board has it (psram_malloc falls back to internal DRAM otherwise),
// which is what moves the token off internal heap for slots that DO use JWT. Safe
// because the only readers are CPU copies on the bridge task: JWTHelper memcpy's the
// token in here, and esp-mqtt copies it out of _mqtt_cfg into its own internal-DRAM
// storage when connect() applies the config. No DMA, no ISR, and no cache-disabled
// window -- unlike the PSRAM task stack that reset Heltec V4 boards.
bool MQTTBridge::ensureSlotAuthToken(int index) {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return false;
  MQTTSlot& slot = _slots[index];
  const bool fresh = (slot.auth_token == nullptr);
  slot.auth_token = static_cast<char*>(MQTTRuntimeBufferLifecycle::allocateIfMissing(
      slot.auth_token, AUTH_TOKEN_SIZE, psram_malloc));
  if (slot.auth_token == nullptr) {
    MQTT_DEBUG_PRINTLN("MQTT%d: out of memory allocating auth token", index + 1);
    return false;
  }
  // Initialise only a newly allocated buffer. Clearing on every call would discard a
  // valid token at the start of each renewal, so a renewal that then failed inside
  // JWTHelper would leave the slot with an empty password where it previously kept
  // working credentials (JWTHelper writes the token only on success).
  if (fresh) slot.auth_token[0] = '\0';
  return true;
}

// Safe only once this slot's client is gone: setCredentials() gave the client this
// pointer, and esp-mqtt re-reads it from _mqtt_cfg on any later connect() that
// re-applies a dirtied config. See the MQTTSlot::auth_token comment.
void MQTTBridge::releaseSlotAuthToken(int index) {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return;
  MQTTSlot& slot = _slots[index];
  slot.auth_token = static_cast<char*>(
      MQTTRuntimeBufferLifecycle::release(slot.auth_token, psram_free));
  slot.token_expires_at = 0;
  slot.applied_token_expires_at = 0;
  slot.last_token_renewal = 0;
}

void MQTTBridge::destroySlotClients() {
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    MQTTSlot& slot = _slots[i];
    if (slot.client == nullptr) {
      releaseSlotAuthToken(i);
      continue;
    }

    if (slot.client_state == ClientState::Quarantined) {
      // A previous stop failed, so this client's SDK task was never joined.
      // Deleting it now is the use-after-free F01 is about, and freeing its
      // token would pull the buffer out from under a config the task may still
      // read. Leak both, deliberately, until the node reboots.
      MQTT_DEBUG_PRINTLN("MQTT%d client quarantined - not destroyed, token retained", i + 1);
      continue;
    }

    if (clientStateIsLive(slot.client_state)) {
      stopSlotClient(i);
      if (slot.client_state == ClientState::Quarantined) {
        MQTT_DEBUG_PRINTLN("MQTT%d not destroyed: stop unproven during shutdown", i + 1);
        continue;
      }
      #ifdef ESP_PLATFORM
      vTaskDelay(pdMS_TO_TICKS(50));
      #else
      delay(50);
      #endif
    }

    delete slot.client;
    slot.client = nullptr;
    slot.client_state = ClientState::Absent;
    _slot_disconnect_owed[i] = false;
    slot.generation++;
    // Only now is the token unreachable from the client's stored config, and a
    // token without a client would otherwise leak.
    releaseSlotAuthToken(i);
  }
}

int MQTTBridge::activatedSlotCount() const { return activatedSlotCountExcluding(-1); }

int MQTTBridge::activatedSlotCountExcluding(int skip) const {
  int n = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (i == skip) continue;
    const MQTTSlot& s = _slots[i];
    // Two ways to hold a position, and the cap must respect both. The original
    // one is the configuration view: enabled and through a successful setup.
    // The second is the resource view: a client that has been started still
    // owns a task, a socket and an mbedTLS context — which is what the cap
    // actually protects — and a quarantined one owns them for the rest of the
    // boot. `initial_connect_done` alone missed those, because teardown clears
    // it, so a board could oversubscribe past _max_active_slots.
    const bool holds_config_position = s.enabled && s.initial_connect_done;
    const bool holds_resources = s.client != nullptr &&
        (clientStateIsLive(s.client_state) || s.client_state == ClientState::Quarantined);
    if (holds_config_position || holds_resources) n++;
  }
  return n;
}

bool MQTTBridge::canActivateSlot(int index) const {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return false;
  // Count what the OTHER slots hold. A slot being set up or reconfigured must
  // not count itself out of its own position — and it can now hold resources
  // while being reconfigured, because a reconfigure keeps the esp-mqtt task
  // alive (TeardownReason::Reconfigure). Asking "is there room for this slot"
  // rather than "is there room for one more" is also what makes the count safe
  // to base on live resources instead of on initial_connect_done, which
  // teardown clears.
  return activatedSlotCountExcluding(index) < _max_active_slots;
}

// Returns true only when the slot reached connect(). A false result leaves the slot
// enabled but not activated, so it holds no active-slot position and
// maintainSlotConnections() will retry it — the allocation failures below are transient
// memory conditions, not permanent misconfiguration.
bool MQTTBridge::setupSlot(int index) {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return false;
  MQTTSlot& slot = _slots[index];
#if defined(WITH_REPEATER_POLL)
  if (s_poll_tls_alive.load(std::memory_order_acquire)) return false;
#endif

  if (!slot.enabled) {
    teardownSlot(index);
    return false;
  }

  // Every failure below is a real attempt, so stamp it. The deferred-setup gate
  // treats 0 (the constructor value, and teardownSlot()) as "never attempted" and
  // would otherwise run again on the next pass. The reconnect ladder does not read
  // this field until initial_connect_done, so the stamp cannot move reconnect timing.

  // First setup for this slot allocates its persistent client; later ones reuse it.
  if (!ensureSlotClient(index)) {
    MQTT_DEBUG_PRINTLN("MQTT%d: client allocation failed - will retry", index + 1);
    slot.last_reconnect_attempt = millis();
    return false;
  }

  // Reconfigure path: if we're re-applying (e.g. after a preset change), stop
  // the existing connection cleanly first. The client object is reused, but its
  // mbedTLS context is NOT — closing the transport destroys the TLS session,
  // record buffers, and peer certificate, and the next connect() reallocates
  // them. setCredentials / setServer below overwrite the config fields in place
  // before connect() restarts the ESP-IDF client.
  if (slot.initial_connect_done) {
    // Same rule as applySlotPreset(): a handshake in flight against the previous
    // endpoint must not survive the new configuration, and only a stop can
    // cancel one. One helper so the two paths cannot drift apart.
    if (clientStateIsLive(slot.client_state)) {
      closeLiveClientForReconfigure(index);
      slot.generation++;
      if (slot.client_state == ClientState::Quarantined) {
        MQTT_DEBUG_PRINTLN("MQTT%d: cannot re-apply, stop unproven", index + 1);
        slot.last_reconnect_attempt = millis();
        return false;
      }
    }
    // The config fields are NOT cleared here any more. Two reasons: this block
    // only ran when initial_connect_done was set, which teardownSlot() clears
    // first, so live reconfiguration always skipped it (F02); and nulling a
    // wrapper pointer cannot clear an SDK-held string anyway, because IDF's
    // esp_mqtt_set_if_config() treats NULL as "leave unchanged". Every owned
    // field is written unconditionally below instead, with absent credentials
    // written as "" — which does clear them.
    if (slot.auth_token) slot.auth_token[0] = '\0';
    slot.connected = false;
    noteSlotConnected(index, false);
    slot.token_expires_at = 0;
    slot.applied_token_expires_at = 0;
    slot.last_token_renewal = 0;
    slot.last_reconnect_attempt = 0;
    // Ladder reset happens after the new configuration commits, below.
    // The refusal that set this belonged to the credentials being cleared here.
    _slot_force_jwt_mint[index] = false;
  }

  bool uses_jwt = (slot.preset && slot.preset->auth_type == MQTT_AUTH_JWT) || slot.audience[0] != '\0';
  optimizeMqttClientConfig(slot.client, uses_jwt);  // sets keepalive (45s PSRAM, 75s non-PSRAM)
  #ifndef MQTT_FORCE_KEEPALIVE_45
  #if defined(BOARD_HAS_PSRAM)
  if (slot.preset && slot.preset->keepalive > 0) {
    slot.client->setKeepAlive(slot.preset->keepalive);  // preset overrides default
  }
  #else
  // Non-PSRAM: keep the longer 75s default to reduce TLS churn.
  // Preset keepalive (55s) is more aggressive than needed behind Cloudflare.
  #endif
  #endif

  // What this slot should be configured with. Decided first, in full, and
  // applied in one place below: field-by-field application interleaved with
  // decisions is what let a stale credential survive a reconfigure (F02).
  // Every pointer here must outlive the client — esp-mqtt stores the pointer
  // and re-reads it whenever a later connect() re-applies the config — so these
  // are preset literals in flash, or slot/bridge members, never locals.
  const char* cfg_uri = nullptr;
  MqttAuth cfg_auth = MqttAuth::None;
  const char* cfg_user = nullptr;
  const char* cfg_pass = nullptr;
  MqttTrust cfg_trust = MqttTrust::Plaintext;
  const char* cfg_pem = nullptr;

  if (slot.preset) {
    // Preset-based slot
    cfg_uri = slot.preset->server_url;
    if (slot.preset->ca_cert) {
      cfg_trust = MqttTrust::PemCert;
      cfg_pem = slot.preset->ca_cert;
    }

    // A JWT slot with no usable token would connect unauthenticated and be rejected.
    // Stay unactivated instead, so the retry path tries again — the failure is either
    // a transient token-buffer allocation or a JWTHelper error, not a config problem.
    if (slot.preset->auth_type == MQTT_AUTH_JWT) {
      if (!createSlotAuthToken(index) || !slot.auth_token || slot.auth_token[0] == '\0') {
        MQTT_DEBUG_PRINTLN("MQTT%d: no usable JWT token - will retry", index + 1);
        slot.last_reconnect_attempt = millis();
        return false;
      }
      cfg_auth = MqttAuth::Jwt;
      cfg_user = _jwt_username;
      cfg_pass = slot.auth_token;
    } else if (slot.preset->auth_type == MQTT_AUTH_USERPASS) {
      const char* user = nullptr;
      const char* pass = slot.preset->userpass_password
                             ? slot.preset->userpass_password
                             : slot.password;
      if (mqttPresetUsesDevicePubkeyUsername(slot.preset)) {
        user = _device_id;  // never send "{pubkey}" literally
      } else if (slot.preset->userpass_username) {
        user = slot.preset->userpass_username;
      } else if (slot.username[0] != '\0') {
        user = slot.username;
      }
      if (user && user[0] != '\0' && pass && pass[0] != '\0') {
        cfg_auth = MqttAuth::UserPass;
        cfg_user = user;
        cfg_pass = pass;
      }
    }
  } else {
    // Custom broker slot — build persistent URI
    // If host already has a scheme (mqtt://, mqtts://, ws://, wss://), preserve the full URI
    // (including optional path/query) and only inject :port when the authority has no explicit port.
    // Otherwise, infer protocol from port number.
    bool has_scheme = (strncmp(slot.host, "mqtt://", 7) == 0 ||
                       strncmp(slot.host, "mqtts://", 8) == 0 ||
                       strncmp(slot.host, "ws://", 5) == 0 ||
                       strncmp(slot.host, "wss://", 6) == 0);
    if (has_scheme) {
      const char* authority = strstr(slot.host, "://");
      authority = authority ? authority + 3 : slot.host;
      const char* path = strchr(authority, '/');
      const char* authority_end = path ? path : slot.host + strlen(slot.host);
      bool has_explicit_port = false;

      // Detect host:port in URI authority (IPv6 literals in [addr]:port are supported).
      if (authority < authority_end) {
        if (*authority == '[') {
          const char* close = (const char*)memchr(authority, ']', authority_end - authority);
          if (close && (close + 1) < authority_end && *(close + 1) == ':') {
            has_explicit_port = true;
          }
        } else {
          const char* colon = (const char*)memchr(authority, ':', authority_end - authority);
          if (colon != nullptr) {
            has_explicit_port = true;
          }
        }
      }

      if (has_explicit_port || slot.port == 0) {
        snprintf(slot.broker_uri, sizeof(slot.broker_uri), "%s", slot.host);
      } else {
        const size_t authority_len = (size_t)(authority_end - slot.host);
        snprintf(slot.broker_uri, sizeof(slot.broker_uri), "%.*s:%u%s",
                 (int)authority_len,
                 slot.host,
                 (unsigned)slot.port,
                 path ? path : "");
      }
    } else {
      const char* proto = "mqtt";
      if (slot.port == 8883) {
        proto = "mqtts";
      } else if (slot.port == 443) {
        proto = "wss";
      }
      snprintf(slot.broker_uri, sizeof(slot.broker_uri), "%s://%s:%d", proto, slot.host, slot.port);
    }
    cfg_uri = slot.broker_uri;
    MQTT_DEBUG_PRINTLN("MQTT%d custom broker URI: %s (host='%s', port=%u)",
      index + 1, slot.broker_uri, slot.host, (unsigned)slot.port);

    // Custom TLS/WSS slots need a CA bundle for server verification.
    // The bundle is loaded into the global s_crt_bundle exactly once to avoid
    // a use-after-free race: connect() launches an async FreeRTOS task, and
    // calling setCACertBundle() again from a later slot would free the global
    // crts array while a prior slot's TLS handshake may still be reading it.
    const bool needs_tls = mqttTransportIsEncrypted(mqttTransportFromUri(slot.broker_uri));
    if (needs_tls) {
      if (!s_ca_bundle_loaded) {
        size_t bundle_len = 0;
        if (rootca_crt_bundle_start != nullptr &&
            rootca_crt_bundle_end != nullptr &&
            rootca_crt_bundle_end > rootca_crt_bundle_start) {
          bundle_len = static_cast<size_t>(rootca_crt_bundle_end - rootca_crt_bundle_start);
        }

        if (bundle_len > 0) {
          MQTT_DEBUG_PRINTLN("MQTT global CA bundle init: embedded bundle (%u bytes)",
            (unsigned)bundle_len);
          // Load the bundle into the global s_crt_bundle via this client. The
          // load is global and one-shot (calling it again would free the crts
          // array while another slot's handshake may still be reading it); the
          // per-client attach pointer is set uniformly in the apply step below.
          slot.client->setCACertBundle(rootca_crt_bundle_start, bundle_len);
          s_ca_bundle_loaded = true;
        } else {
          MQTT_DEBUG_PRINTLN("MQTT%d TLS: no embedded cert bundle available", index + 1);
        }
      } else {
        // Global bundle already loaded — just attach the callback for this client.
        slot.client->attachArduinoCACertBundle(true);
      }
      MQTT_DEBUG_PRINTLN("MQTT%d TLS verify: CA bundle %s", index + 1,
        s_ca_bundle_loaded ? "active" : "unavailable");
      if (s_ca_bundle_loaded) cfg_trust = MqttTrust::Bundle;
    } else {
      MQTT_DEBUG_PRINTLN("MQTT%d custom broker uses non-TLS transport", index + 1);
    }

    // Custom slot authentication: JWT if audience is set, else username/password
    if (slot.audience[0] != '\0') {
      // JWT auth for custom slot — same rule as the preset JWT path above.
      if (!createSlotAuthToken(index) || !slot.auth_token || slot.auth_token[0] == '\0') {
        MQTT_DEBUG_PRINTLN("MQTT%d: no usable JWT token - will retry", index + 1);
        slot.last_reconnect_attempt = millis();
        return false;
      }
      cfg_auth = MqttAuth::Jwt;
      cfg_user = _jwt_username;
      cfg_pass = slot.auth_token;
      MQTT_DEBUG_PRINTLN("MQTT%d custom broker using JWT auth (audience: %s)", index + 1, slot.audience);
    } else if (slot.username[0] != '\0') {
      cfg_auth = MqttAuth::UserPass;
      cfg_user = slot.username;
      cfg_pass = slot.password;
    }
    // No else: an anonymous endpoint gets empty credentials written to it, so
    // whatever the previous configuration left in the SDK is overwritten. This
    // exact transition (JWT preset -> anonymous custom) was observed sending
    // the old v1_<pubkey> username to the new broker.
  }

  // Activation is now conditional on the client actually starting. A failed
  // esp_mqtt_set_config()/esp_mqtt_client_start() used to be invisible: the slot
  // was marked activated, so it consumed one of the scarce active-slot
  // positions, the reconnect ladder (which is gated on activation) governed it,
  // and nothing retried the setup. Leaving it unactivated hands it to the
  // existing deferred-setup retry in maintainSlotConnections() instead.
  // --- one apply, every field ------------------------------------------------
  MqttEffectiveConfig desired;
  // Keepalive is recorded as 0: optimizeMqttClientConfig() owns it, it is
  // rewritten on every apply, and it plays no part in the recreate decision.
  if (!mqttBuildEffectiveConfig(cfg_uri, cfg_auth, cfg_user, cfg_pass, cfg_trust, cfg_pem,
                                kMqttClientBufferSize, 0, &desired)) {
    MQTT_DEBUG_PRINTLN("MQTT%d: unusable broker URI '%s' - not connecting", index + 1,
                       cfg_uri ? cfg_uri : "(none)");
    slot.last_reconnect_attempt = millis();
    return false;
  }

  // Recreate only where a field cannot be overwritten: a transport (scheme)
  // change, a trust-policy or CA change, or growth past the allocated buffer
  // capacity. Everything else — credentials, auth mode, an endpoint move within
  // one scheme — is reconfigured in place, because a client create/destroy cycle
  // on the reconnect/renewal path is the documented fragmentation driver.
  const MqttRecreateDecision decision =
      mqttConfigRecreateDecision(slot.applied_config, desired, slot.allocated_buffer_size);
  if (decision.recreate) {
    MQTT_DEBUG_PRINTLN("MQTT%d recreating client (%s)", index + 1, decision.reason);
    if (!recreateSlotClient(index)) {
      slot.last_reconnect_attempt = millis();
      return false;
    }
  }

  // Write every owned field, in one place, whether or not it changed. Absent
  // credentials are written as "" rather than left alone: NULL means "leave
  // unchanged" to esp_mqtt_set_config(), while an empty string clears the
  // stored value and leaves the CONNECT's username flag clear.
  // cfg_uri points at storage the slot owns (slot.broker_uri) or at flash
  // (preset->server_url), and esp-mqtt keeps the pointer, so it must still hold
  // what `desired` was built from. This caught a real bug: an earlier version of
  // recreateSlotClient() ran the full slot teardown, which cleared broker_uri
  // out from under the configuration that had already been decided, and the SDK
  // was then handed an empty URI.
  if (cfg_uri == nullptr || strcmp(cfg_uri, desired.uri) != 0) {
    MQTT_DEBUG_PRINTLN("MQTT%d: broker URI changed under the config apply - not connecting",
                       index + 1);
    slot.last_reconnect_attempt = millis();
    return false;
  }
  slot.client->setServer(cfg_uri);
  if (desired.trust == MqttTrust::PemCert) {
    slot.client->setCACert(desired.pem);
    slot.client->attachArduinoCACertBundle(false);
  } else if (desired.trust == MqttTrust::Bundle) {
    slot.client->attachArduinoCACertBundle(true);
  } else {
    slot.client->attachArduinoCACertBundle(false);
  }
  slot.client->setCredentials(mqttFieldOrEmpty(desired.username),
                              mqttFieldOrEmpty(desired.password));

  // Commit the configuration as its own transaction, and record it as applied
  // the moment it commits — not after the client starts. The SDK really does
  // hold this configuration once set_config/init returns OK, so a start that
  // fails afterwards must not leave the bridge believing the PREVIOUS config is
  // applied: the next recreate-or-reuse decision would compare against it and
  // could reuse a client whose trust policy is not the one it thinks.
  const esp_err_t config_result = slot.client->applyConfig();
  if (config_result != ESP_OK) {
    MQTT_DEBUG_PRINTLN("MQTT%d config transaction failed (%s) - will retry", index + 1,
                       esp_err_to_name(config_result));
    slot.last_reconnect_attempt = millis();
    return false;
  }
  slot.applied_config = desired;

  // The new endpoint's history starts here, now that the configuration it
  // belongs to is committed. Resetting the ladder in teardownSlot() cleared it
  // before there was any replacement config — so a reconfigure that then failed
  // to commit lost the backoff state that still applied to the old endpoint.
  slot.reconnect_backoff = 0;
  slot.max_backoff_failures = 0;
  slot.circuit_breaker_tripped = false;
  slot.link_retry_pending = false;
  slot.link_caused_outage = false;

  // Start or reconnect according to what the SDK client actually is, not what
  // the network is doing. esp_mqtt_client_start() fails on an already-started
  // client, so a reconfigure that kept the task (TeardownReason::Reconfigure)
  // has to reconnect instead — and with connect()'s result now honoured, using
  // the wrong one would leave the slot permanently unactivated.
  const esp_err_t connect_result = reconnectSlotClient(index);
  if (connect_result != ESP_OK) {
    MQTT_DEBUG_PRINTLN("MQTT%d start failed (%s) - will retry", index + 1,
                       esp_err_to_name(connect_result));
    slot.last_reconnect_attempt = millis();
    return false;
  }
  // reconnectSlotClient() moved the state to Starting and bumped the generation.
  // applied_config was recorded at the commit above; activation records that the
  // client also started.
  slot.initial_connect_done = true;
  return true;
}

// Destroy and re-create this slot's client, for the configuration changes that
// cannot be applied to a live SDK client (see mqttConfigRecreateDecision).
//
// The stop must be PROVEN before the object is freed: a client whose
// esp_mqtt_client_stop() did not return OK still has a task, and deleting it
// then is the use-after-free F01 is about. Such a client is quarantined and this
// returns false — the slot stays unactivated and its resources are retained
// until the node reboots, rather than being freed under a live task.
bool MQTTBridge::recreateSlotClient(int index) {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return false;
  MQTTSlot& slot = _slots[index];
  if (slot.client == nullptr) return ensureSlotClient(index);

  // Stop the client only. NOT teardownSlot(): that is the "this slot is going
  // away" path, and it clears the very state the in-flight setup is holding —
  // broker_uri (which cfg_uri points at), the token just minted for this
  // configuration, and both expiries. Recreation swaps the client object under
  // a configuration that has already been decided; it must not disturb it.
  if (clientStateIsLive(slot.client_state)) {
    stopSlotClient(index);
    slot.generation++;
    #ifdef ESP_PLATFORM
    vTaskDelay(pdMS_TO_TICKS(50));
    #else
    delay(50);
    #endif
  }
  if (slot.client_state == ClientState::Quarantined) {
    MQTT_DEBUG_PRINTLN("MQTT%d cannot recreate: previous stop unproven", index + 1);
    return false;
  }
  slot.connected = false;
  noteSlotConnected(index, false);

  delete slot.client;
  slot.client = nullptr;
  slot.client_state = ClientState::Absent;
  slot.applied_config = MqttEffectiveConfig();   // nothing is applied to a client that does not exist
  slot.allocated_buffer_size = 0;
  // The token buffer survives: the new client is configured from it below, and
  // its lifetime is the slot's, not the client's (see MQTTSlot::auth_token).
  return ensureSlotClient(index);
}

// Disconnect the slot's MQTT client and clear per-connection state, but leave
// the client object alive so a subsequent setupSlot() can reuse its mbedTLS
// context. This is called both on reconfigure (preset change) and at shutdown;
// destruction of the underlying client happens once in destroySlotClients().
// Close a live client for a reconfigure: cheap where that is safe, a real stop
// where it is not.
//
// softDisconnect() cannot cancel a connection that has not completed.
// esp_mqtt_client_disconnect() acts on a live session, and the wrapper returns
// ESP_OK immediately when the client is not connected — so for a client
// mid-DNS/TLS/CONNECT nothing is closed and nothing is cancelled. That attempt
// would run to completion against the OLD endpoint and deliver its CONNECTED
// event after the new configuration was applied, indistinguishable from the new
// attempt's (F04): esp-mqtt gives events no generation of their own, and the
// callbacks are registered once per client, so there is nothing in the event to
// tell them apart. The only way to separate them is to make sure the old
// attempt is dead first, which means stopping the client and joining its task.
//
// That costs a stop/start cycle, but only when an operator reconfigures a slot
// *while it is connecting*. A Connected client still takes the cheap route,
// which is where the fragmentation argument actually applies.
void MQTTBridge::closeLiveClientForReconfigure(int index) {
  MQTTSlot& slot = _slots[index];
  if (mqttClientStateHasAttemptInFlight(slot.client_state)) {
    MQTT_DEBUG_PRINTLN("MQTT%d reconfigure during connect - stopping to cancel the attempt",
                       index + 1);
    stopSlotClient(index);
    return;
  }
  const esp_err_t r = softDisconnectSlot(index);
  if (r != ESP_OK) {
    MQTT_DEBUG_PRINTLN("MQTT%d reconfigure: transport did not close cleanly (%s)",
                       index + 1, esp_err_to_name(r));
  }
  slot.client_state = ClientState::Disconnected;
}

// Soft disconnect that records a DISCONNECTED the SDK still owes after a timeout.
esp_err_t MQTTBridge::softDisconnectSlot(int index, unsigned long timeout_ms) {
  // Set before the call: the event can land while it waits.
  _slot_disconnect_owed[index] = true;
  const esp_err_t r = _slots[index].client->softDisconnect(timeout_ms);
  // ESP_OK can also mean the wrapper saw an error first; the handler clearing connected is the proof.
  if (r != ESP_ERR_TIMEOUT && !_slots[index].connected) _slot_disconnect_owed[index] = false;
  return r;
}

// The old route is already gone, so a link transition waits far less for the
// DISCONNECTED event than an ordinary teardown does.
static constexpr unsigned long kNetworkTransitionDisconnectMs = 2000;

// Close a slot's transport because the route under it changed.
//
// Deliberately NOT the reconfigure path, even though both close a live client.
// A reconfigure gives the slot a new endpoint and new credentials, so an
// in-flight attempt that completes afterwards reports a connection to the OLD
// broker under the new configuration, and cancelling it is worth a real stop
// (F04). A link transition changes neither: the attempt is aimed at the same
// broker with the same credentials, so if it completes it is credited to the
// endpoint it actually reached. It is stale only in that its socket sits on a
// route that is going away, and the ordinary DISCONNECTED path handles that.
//
// So an attempt in flight is left alone here. Stopping it would mean calling
// esp_mqtt_client_stop(), which waits on the SDK's API mutex and its task's
// stopped event with no bound (see stopSlotClient()) — the client task notices
// only when it returns from whatever transport call it is in, up to
// network_timeout_ms for a TLS connect. During teardown that is contained by
// the bridge's StopUnproven timeout; during a transition nothing contains it,
// so paying it serially for up to six slots would freeze the sole MQTT worker
// far past the bound this path advertises, and would block the bridge's own
// stop handshake behind it. A routine Wi-Fi flap must not cost that.
//
// A connected client takes the cheap bounded path, and the esp-mqtt task stays,
// which is what keeps a flap from recreating every slot's task and
// refragmenting internal heap. Nothing here touches a client that is not live,
// so a Quarantined one (its SDK task was never joined) is left alone, as it
// must be for the rest of the boot.
void MQTTBridge::closeLiveClientForLinkTransition(int index) {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return;
  MQTTSlot& slot = _slots[index];
  if (slot.client == nullptr || !clientStateIsLive(slot.client_state)) return;

  if (mqttClientStateHasAttemptInFlight(slot.client_state)) {
    MQTT_DEBUG_PRINTLN("MQTT%d link transition during connect - leaving the attempt to resolve",
                       index + 1);
    return;
  }

  MQTT_DEBUG_PRINTLN("MQTT%d disconnecting for link transition", index + 1);
  const esp_err_t r = softDisconnectSlot(index, kNetworkTransitionDisconnectMs);
  if (r != ESP_OK) {
    MQTT_DEBUG_PRINTLN("MQTT%d link transition: transport did not close cleanly (%s)",
                       index + 1, esp_err_to_name(r));
  }
  slot.client_state = ClientState::Disconnected;
}

// Stop a live client and record whether the stop was proven. ESP_ERR_TIMEOUT
// means no DISCONNECTED event arrived but esp_mqtt_client_stop() itself
// returned OK, so the SDK task is joined and the object is safe to reuse; any
// other error means it was NOT joined, and that client is out of service for
// the rest of the boot.
void MQTTBridge::stopSlotClient(int index) {
  MQTTSlot& slot = _slots[index];
  _slot_attempt_pending[index] = false;
  _slot_disconnect_owed[index] = false;
  const esp_err_t r = slot.client->disconnect();

  // What the SDK's results actually mean here (mqtt_client.h documents
  // esp_mqtt_client_stop as "ESP_OK on success, ESP_ERR_INVALID_ARG on wrong
  // initialization, ESP_FAIL if client is in invalid state"):
  //
  //   ESP_OK          the SDK task was joined.
  //   ESP_ERR_TIMEOUT our own wrapper's code for "no DISCONNECTED event, but
  //                   the stop itself returned OK" — the task is still joined.
  //   ESP_FAIL        the client was not started. There was no task to join,
  //                   which is the safest state of all. Treating this as a
  //                   failure quarantined perfectly healthy clients — observed
  //                   on hardware when a reconfigure landed on a slot whose
  //                   connect attempt had already failed.
  //
  // The case that genuinely cannot be proven is a stop that never RETURNS: the
  // SDK waits on its API mutex and the task's stopped event without a bound.
  // That does not surface here at all — it hangs this task, which is exactly
  // what the bridge-level stop timeout (StopUnproven) exists to contain. So
  // with IDF 4.4's contract the branch below should be unreachable; it stays
  // because acting on an unexpected result by not touching the client again is
  // the only safe response if that ever changes.
  if (r == ESP_OK || r == ESP_ERR_TIMEOUT || r == ESP_FAIL) {
    if (r == ESP_FAIL) {
      MQTT_DEBUG_PRINTLN("MQTT%d stop: client was not started (nothing to join)", index + 1);
    }
    slot.client_state = ClientState::Stopped;
    return;
  }
  MQTT_DEBUG_PRINTLN("MQTT%d stop returned %s - client quarantined for this boot",
                     index + 1, esp_err_to_name(r));
  slot.client_state = ClientState::Quarantined;
}

void MQTTBridge::teardownSlot(int index, TeardownReason reason) {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return;
  _recovery[index].cancel();
  MQTTSlot& slot = _slots[index];

  // Gated on the SDK lifecycle state, not on connectivity: a client resolving
  // DNS, negotiating TLS or waiting after a failed CONNECT reports
  // not-connected, and the old `connected()` gate left exactly those running —
  // free to complete their handshake against an endpoint the operator had
  // already replaced or switched off (F04).
  if (slot.client && clientStateIsLive(slot.client_state)) {
    if (reason == TeardownReason::Reconfigure) {
      closeLiveClientForReconfigure(index);
    } else {
      stopSlotClient(index);
    }
    slot.generation++;
    #ifdef ESP_PLATFORM
    vTaskDelay(pdMS_TO_TICKS(50));
    #else
    delay(50);
    #endif
  }

  // Invalidate the token but keep the buffer: the client survives teardown and still
  // holds this pointer in its config (see MQTTSlot::auth_token).
  if (slot.auth_token) slot.auth_token[0] = '\0';
  slot.connected = false;
  noteSlotConnected(index, false);
  slot.initial_connect_done = false;
  slot.broker_uri[0] = '\0';
  slot.token_expires_at = 0;
  slot.applied_token_expires_at = 0;
  slot.last_token_renewal = 0;
  // The owed bounce belonged to the credentials being cleared here.
  slot.clock_bounce_owed = false;
  slot.bounce_waiting = false;
  // The reconnect ladder is deliberately NOT cleared here. It describes the
  // endpoint this slot has been failing against, and that history still applies
  // until a replacement configuration actually commits — setupSlot() clears it
  // there. Clearing it on teardown meant a reconfigure that never committed
  // (bad URI, failed config transaction) also forgave a tripped breaker.
  slot.last_reconnect_attempt = 0;
  slot.last_log_time = 0;
  slot.last_deferred_log_ms = 0;
  // The refusal that set this belonged to the credentials being cleared here.
  _slot_force_jwt_mint[index] = false;
}

// A stopped client needs connect(): reconnect() is a documented no-op on one, so reaching
// it here would strand the slot. The producer is a failed esp_mqtt_client_start(), which
// leaves _started false while initial_connect_done stays set. Not a link transition,
// which only disconnects the session and keeps the client task.
esp_err_t MQTTBridge::reconnectSlotClient(int index) {
#if defined(WITH_REPEATER_POLL)
  if (s_poll_tls_alive.load(std::memory_order_acquire)) return ESP_ERR_INVALID_STATE;
#endif
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return ESP_ERR_INVALID_ARG;
  MQTTSlot& slot = _slots[index];
  if (slot.client == nullptr) return ESP_ERR_INVALID_STATE;

  if (slot.client_state == ClientState::Quarantined) {
    // Its SDK task was never joined; touching it again is exactly what F01
    // forbids.
    return ESP_ERR_INVALID_STATE;
  }

  esp_err_t r;
  // A normal retry or token renewal also satisfies a queued request.
  _recovery[index].cancel();
  const bool was_pending = _slot_attempt_pending[index];
  const bool starting = !slot.client->isStarted();
  _slot_attempt_pending[index] = true;
  if (starting) {
    MQTT_DEBUG_PRINTLN("MQTT%d start (client was stopped)", index + 1);
    r = slot.client->connect();
  } else {
    r = slot.client->reconnect();
  }
  if (r == ESP_OK) {
    slot.client_state = ClientState::Starting;
    slot.generation++;
    // The attempt carries whatever credential is configured right now, so this
    // is the point at which a freshly minted token becomes the one in use.
    slot.applied_token_expires_at = slot.token_expires_at;
  } else {
    // A failed start leaves nothing in flight; a rejected reconnect leaves the prior one.
    _slot_attempt_pending[index] = starting ? false : was_pending;
    // A failed start (buffer/task allocation, config) means no attempt could begin.
    // reconnect() on a started client returns ESP_FAIL while one is already in
    // progress, which is not a failure (seen on hardware after a reconfigure).
    if (starting) slot.start_failures++;
  }
  return r;
}


void MQTTBridge::beginDeferredSlotSetup() {
  _slots_setup_done = true;
  _guard_armed_by_slot = -1;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (!_slots[i].initial_connect_done) continue;
    // A slot is already up and nothing recorded its handshake. Hold the next one.
    if (_last_slot_reconnect_ms == 0) _last_slot_reconnect_ms = millis();
    return;
  }
  // Nothing is up, so a leftover guard must not hold the first handshake.
  _last_slot_reconnect_ms = 0;
}

// One probe outside the slot's retry schedule. Keep the persistent client,
// counters and earned backoff. Only a real CONNACK can clear a tripped breaker.
bool MQTTBridge::recoverSlot(int index, bool jwt) {
  MQTTSlot& slot = _slots[index];
  if (slot.connected || _stop_requested.load() || _slot_reconfigure_pending[index] || !_network->isConnected())
    return false;
  if (jwt && !createSlotAuthToken(index)) {
    MQTT_DEBUG_PRINTLN("MQTT%d recovery: token mint failed", index + 1);
    return false;
  }
  if (jwt) slot.client->setCredentials(_jwt_username, slot.auth_token);
  const esp_err_t result = reconnectSlotClient(index);
  MQTT_DEBUG_PRINTLN("MQTT%d recovery: %s", index + 1, esp_err_to_name(result));
  return result == ESP_OK;
}

void MQTTBridge::maintainSlotConnections() {
#if defined(WITH_REPEATER_POLL)
  if (s_poll_tls_alive.load(std::memory_order_acquire)) return;
#endif
  // Renewal and reconnect need an identity and a link; a first setup needs only the link.
  const bool link_up = _network->isConnected();
  const bool can_maintain = _identity != nullptr && link_up;
  if (!can_maintain && !_slots_setup_done) return;

  unsigned long now_millis = millis();
  unsigned long current_time = time(nullptr);
  bool time_synced = (current_time >= 1000000000); // After year 2001

  // JWT tokens require valid timestamps
  unsigned long clock_sec = current_time;
  bool can_do_jwt = MQTTConnectionPolicy::jwtClockAvailable(
      _ntp_synced, static_cast<uint32_t>(clock_sec));

  // Never take two healthy sessions down together for operator requests.
  int recovering = -1;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_recovery[i].awaitingReconnect()) recovering = i;
  }

  // Only allow one reconnect attempt per maintenance cycle to avoid
  // multiple simultaneous TLS handshakes blocking the network stack.
  // Time-based guard: hold reconnects for up to 15 s after any slot started a handshake,
  // so it (and its Core-0-expensive completion events) can finish first. A first setup or
  // a backoff reconnect may follow sooner once that handshake is known to be over.
  bool reconnect_attempted_this_cycle = MQTTConnectionPolicy::reconnectGuardActive(
      static_cast<uint32_t>(now_millis), static_cast<uint32_t>(_last_slot_reconnect_ms));
  // Only allow one full teardown+setup per cycle to limit heap fragmentation
  // when multiple slots fail simultaneously
  bool teardown_attempted_this_cycle = false;

  // At most one deferred setup retry per cycle: a successful one ends in connect(), so
  // this shares the "no simultaneous TLS handshakes" rule the reconnect guard enforces.
  bool setup_retry_this_cycle = false;

  // Slots whose renewal or owed bounce waits this pass; ordinary retries yield to them next pass.
  uint8_t waiting_seen = 0;

  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    MQTTSlot& slot = _slots[i];
    if (!slot.enabled) {
      _recovery[i].poll(MQTTSlotRecovery::State::Inactive, false, false, now_millis);
      continue;
    }
    const bool slot_jwt = (slot.preset && slot.preset->auth_type == MQTT_AUTH_JWT) ||
                          (!slot.preset && slot.audience[0] != '\0');
    const bool busy = !_slots_setup_done || !slot.initial_connect_done || !slot.client ||
        _slot_attempt_pending[i] || _slot_disconnect_owed[i] || _slot_reconfigure_pending[i] ||
        slot.link_retry_pending || slot.clock_bounce_owed || slot.bounce_waiting ||
        (slot_jwt && !can_do_jwt) || _stop_requested.load() || !isSlotReady(i);
    const auto available = MQTTSlotRecovery::availability(slot.enabled, can_maintain, slot.client_state, busy);
    const bool allowed = (recovering < 0 || recovering == i) && !reconnect_attempted_this_cycle &&
        !MQTTConnectionPolicy::yieldsToWaitingBounce(_bounce_waiting_mask, i);
    using Action = MQTTSlotRecovery::Action;
    const Action action = _recovery[i].poll(available, slot.connected, allowed, now_millis);
    if (action == Action::Wait) continue;
    if (action == Action::Disconnect) {
      // Keep the esp-mqtt client task. The callback signals
      // completion, so other brokers can still drain packets in the meantime.
      if (slot.client->requestSoftDisconnect() == ESP_OK) {
        recovering = i;
      } else {
        _recovery[i].cancel();
        MQTT_DEBUG_PRINTLN("MQTT%d recovery: disconnect rejected", i + 1);
      }
      continue;
    }
    if (action == Action::Reconnect) {
      if (recoverSlot(i, slot_jwt)) {
        slot.last_reconnect_attempt = now_millis;
        _last_slot_reconnect_ms = now_millis;
        _guard_armed_by_slot = -1;
        reconnect_attempted_this_cycle = true;
      }
      continue;
    }

    if (slot_jwt && !can_do_jwt) {
      continue;
    }

    // Not activated yet: the startup sweep and a failed setupSlot both land here.
    // One attempt per pass. The first is immediate; a failure waits out the retry
    // interval; a success arms the cross-slot guard so the next slot waits.
    if (!_slots[i].initial_connect_done) {
      if (!_slots_setup_done) continue;
      const bool first_attempt = _slots[i].last_reconnect_attempt == 0;
      // A client made with the link down cannot connect and would arm the guard for nothing.
      if (!link_up) continue;
      // Retries also keep the identity gate.
      if (!first_attempt && !can_maintain) continue;

      // A ready lower slot still waiting on its first setup has not taken a seat yet.
      bool lower_pending = false;
      for (int j = 0; j < i; j++) {
        if (!_slots[j].enabled || _slots[j].initial_connect_done) continue;
        if (_slots[j].last_reconnect_attempt != 0) continue;
        if (!isSlotReady(j)) continue;
        lower_pending = true;
        break;
      }

      // Cap accounting matches the inline sweep, once lower slots have settled.
      if (!lower_pending && first_attempt && _slots[i].last_deferred_log_ms == 0 &&
          !canActivateSlot(i)) {
        MQTT_DEBUG_PRINTLN("MQTT%d skipped: max active slots (%d) reached", i + 1, _max_active_slots);
        _slots[i].enabled = false;
#if defined(WITH_REPEATER_POLL)
        publishPollSlotBroker(i);
#endif
        continue;
      }

      char reason[80];
      if (!isSlotReady(i, reason, sizeof(reason))) {
        if (!lower_pending && _slots[i].last_deferred_log_ms == 0) {
          MQTT_DEBUG_PRINTLN("MQTT%d not ready - run '%s' to connect", i + 1, reason);
          _slots[i].last_deferred_log_ms = now_millis != 0 ? now_millis : 1;
        }
        continue;
      }
      if (!canActivateSlot(i)) continue;

      // A first setup may follow another first setup once that one's handshake is over.
      const int armer = _guard_armed_by_slot;
      const bool armed_by_first_setup = armer >= 0 && armer < RUNTIME_MQTT_SLOTS &&
          _guard_armer_first_setup;
      const bool guard_released = armed_by_first_setup &&
          MQTTConnectionPolicy::firstSetupGuardReleased(
              static_cast<uint32_t>(now_millis),
              static_cast<uint32_t>(_last_slot_reconnect_ms),
              first_attempt, true,
              MQTTConnectionPolicy::firstSetupHandshakeDone(
                  _slots[armer].enabled, _slots[armer].client != nullptr,
                  _slot_attempt_pending[armer], _status_publish_pending[armer]));

      if (MQTTConnectionPolicy::deferredSlotSetupDue(
              static_cast<uint32_t>(now_millis),
              static_cast<uint32_t>(_slots[i].last_reconnect_attempt),
              static_cast<uint32_t>(SLOT_SETUP_RETRY_INTERVAL),
              static_cast<uint32_t>(_last_slot_reconnect_ms),
              setup_retry_this_cycle, guard_released)) {
        _slots[i].last_deferred_log_ms = 0;
        _slots[i].last_reconnect_attempt = now_millis;
        setup_retry_this_cycle = true;
        if (first_attempt) {
          MQTT_DEBUG_PRINTLN("MQTT%d setup (int_heap=%d)", i + 1,
                             (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        } else {
          MQTT_DEBUG_PRINTLN("MQTT%d retrying deferred setup (int_heap=%d)", i + 1,
                             (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        }
        if (setupSlot(i)) {
          // A successful setup ends in connect(), so it spends this cycle's single
          // handshake allowance as well as arming the 15 s cross-slot guard. Without
          // the local flag, a disconnected slot later in this same pass would start a
          // second concurrent TLS handshake — the contention the guard exists to
          // prevent, and most damaging here because a failed allocation is why we are
          // retrying at all. A failed setup launches nothing and so spends only
          // setup_retry_this_cycle.
          _last_slot_reconnect_ms = now_millis;
          _guard_armed_by_slot = first_attempt ? static_cast<int8_t>(i) : -1;
          _guard_armer_first_setup = first_attempt;
          reconnect_attempted_this_cycle = true;
        }
      }
      continue;
    }
    if (!can_maintain || !_slots[i].client) continue;

    maintainSlotConnection(i, now_millis, current_time, time_synced, reconnect_attempted_this_cycle, teardown_attempted_this_cycle);
    if (_slots[i].bounce_waiting) waiting_seen |= static_cast<uint8_t>(1U << i);
  }
  // Only slots maintained this pass count, so a skipped slot cannot hold the others back.
  _bounce_waiting_mask = waiting_seen;
}

void MQTTBridge::maintainSlotConnection(int index, unsigned long now_millis, unsigned long current_time, bool time_synced, bool& reconnect_attempted, bool& teardown_attempted) {
  MQTTSlot& slot = _slots[index];

  // Up may re-arm the flag after onConnect cleared it; a live connection never keeps it.
  if (slot.connected) slot.link_retry_pending = false;

  // Forgive past failures only after the connection has proven stable.
  // 2 minutes covers at least one keepalive round-trip (keepalive is 75 s),
  // so a link that can't survive a single keepalive period never resets the
  // ladder. Flapping endpoints therefore stay at their earned backoff rung
  // (worst case the 300 s rung / breaker probes) instead of
  // hammering full TLS handshakes at the 10 s rung — see the onConnect
  // handler in ensureSlotClient() for why this doesn't happen on CONNACK.
  if (slot.connected &&
      (slot.reconnect_backoff != 0 || slot.max_backoff_failures != 0) &&
      MQTTConnectionPolicy::stableConnection(static_cast<uint32_t>(now_millis),
                                             static_cast<uint32_t>(slot.connected_at_ms))) {
    MQTT_DEBUG_PRINTLN("MQTT%d stable for %lus - clearing reconnect backoff (was level %d)",
        index + 1, (now_millis - slot.connected_at_ms) / 1000UL, slot.reconnect_backoff);
    slot.reconnect_backoff = 0;
    slot.max_backoff_failures = 0;
  }

  // JWT token renewal (for preset JWT slots and custom slots with audience set)
  bool slot_uses_jwt = (slot.preset && slot.preset->auth_type == MQTT_AUTH_JWT) ||
                       (!slot.preset && slot.audience[0] != '\0');
  if (slot_uses_jwt) {
    const bool broker_enforces_exp = mqttPresetEnforcesTokenExp(slot.preset);
    // Renew (and below, reconnect) this many seconds before the token's exp
    // claim. Scaled to the slot's token lifetime — see renewalBufferSecs()
    // for why a flat 60 s lost the renewal race against brokers that enforce
    // exp on live sessions (waev's 55-minute tokens).
    const unsigned long renewal_buffer = MQTTConnectionPolicy::renewalBufferSecs(
        static_cast<uint32_t>(slotTokenLifetime(index)));
    // Set again below only if this pass waits, so it never outlives the wait.
    const bool was_waiting = slot.bounce_waiting;
    slot.bounce_waiting = false;

    // A corrected-clock token was staged by syncTimeWithNTP(); its reconnect takes a guard turn.
    if (slot.clock_bounce_owed) {
      const bool connected_now = slot.client->connected();
      const MQTTConnectionPolicy::OwedBounceStep step = MQTTConnectionPolicy::owedBounceStep(
          slot.token_expires_at != 0 && slot.applied_token_expires_at == slot.token_expires_at,
          connected_now, broker_enforces_exp,
          MQTTConnectionPolicy::bounceHandshakeAllowed(
              reconnect_attempted, static_cast<uint32_t>(now_millis),
              static_cast<uint32_t>(_last_slot_reconnect_ms)));
      if (step == MQTTConnectionPolicy::OwedBounceStep::Wait) {
        if (!was_waiting) {
          MQTT_DEBUG_PRINTLN("MQTT%d corrected-clock reconnect waiting for the handshake guard",
                             index + 1);
        }
        slot.bounce_waiting = true;
        return;  // session untouched; the guard clears on a later pass
      }
      slot.clock_bounce_owed = false;
      if (step == MQTTConnectionPolicy::OwedBounceStep::Settled) {
        // A broker that ignores exp keeps the session; the staged token is settled.
        slot.applied_token_expires_at = slot.token_expires_at;
      } else {
        // The staged token may have aged into the renewal buffer or expired while it waited.
        if (MQTTConnectionPolicy::owedDispatchNeedsMint(
                time_synced, slot.auth_token && slot.auth_token[0] != '\0',
                static_cast<uint32_t>(current_time), static_cast<uint32_t>(slot.token_expires_at),
                static_cast<uint32_t>(renewal_buffer))) {
          // Same throttle stamp as a renewal, so a failed mint is retried once a minute.
          slot.last_token_renewal = now_millis;
          if (!createSlotAuthToken(index)) {
            // Applied expiry is still stale, so the renewal path retries under the guard.
            MQTT_DEBUG_PRINTLN("MQTT%d corrected-clock token refresh failed - left to renewal",
                               index + 1);
            return;
          }
          slot.client->setCredentials(_jwt_username, slot.auth_token);
          MQTT_DEBUG_PRINTLN("MQTT%d corrected-clock token aged while queued, re-minted", index + 1);
        }
        if (step == MQTTConnectionPolicy::OwedBounceStep::Bounce) {
          MQTT_DEBUG_PRINTLN("MQTT%d bouncing for the corrected-clock token", index + 1);
          const esp_err_t soft = softDisconnectSlot(index);
          if (soft != ESP_OK) {
            MQTT_DEBUG_PRINTLN("MQTT%d soft disconnect did not complete (%s)", index + 1,
                               esp_err_to_name(soft));
          }
        } else {
          MQTT_DEBUG_PRINTLN("MQTT%d reconnecting with the corrected-clock token", index + 1);
        }
        // Via the helper, so the re-created token is recorded as applied.
        const esp_err_t rc = reconnectSlotClient(index);
        if (rc != ESP_OK) {
          // The renewal below stays due on the old applied expiry and retries under the guard.
          MQTT_DEBUG_PRINTLN("MQTT%d corrected-clock reconnect failed (%s)", index + 1,
                             esp_err_to_name(rc));
          return;
        }
        // This handshake is the link-recovery attempt; a later retry is an ordinary one.
        slot.link_retry_pending = false;
        slot.link_caused_outage = false;
        reconnect_attempted = true;
        _last_slot_reconnect_ms = now_millis;
        _guard_armed_by_slot = -1;
        return;
      }
    }

    // Against the APPLIED expiry — the credential the live connection is using —
    // not the one sitting in the token buffer. Minting updates the buffer's
    // expiry immediately, so reading that here meant a renewal whose bounce
    // failed looked complete: the next pass saw a fresh future expiry, decided
    // no renewal was due, and never retried the bounce. The connection stayed on
    // the old credential until the broker enforced exp (F06).
    bool token_needs_renewal = MQTTConnectionPolicy::tokenNeedsRenewal(
        time_synced, static_cast<uint32_t>(current_time),
        static_cast<uint32_t>(slot.applied_token_expires_at),
        static_cast<uint32_t>(renewal_buffer));

    // Throttle renewal attempts to once per minute
    bool can_attempt_renewal = MQTTConnectionPolicy::renewalAttemptAllowed(
        static_cast<uint32_t>(now_millis), static_cast<uint32_t>(slot.last_token_renewal));

    const unsigned long old_token_expires_at = slot.applied_token_expires_at;

    // Bounce the connection while WE control the timing whenever the old
    // token is inside the renewal buffer — waiting for the broker to
    // enforce exp mid-session means a FIN plus a trip through the backoff
    // ladder instead of one clean reconnect. Same buffer as the renewal
    // trigger above, so a renewal implies a proactive reconnect.
    const bool old_token_expired_or_imminent = !time_synced ||
                                        (old_token_expires_at == 0) ||
                                        (current_time >= old_token_expires_at) ||
                                        (time_synced && old_token_expires_at >= 1000000000 &&
                                         current_time >= (old_token_expires_at - renewal_buffer));

    // Only bounce for exp if this broker actually enforces it. A broker that
    // leaves live sessions alone past expiry needs the fresh token at the next
    // reconnect, not now, and the bounce's re-handshake is where contiguity goes.
    const bool exp_forces_bounce = old_token_expired_or_imminent && broker_enforces_exp;
    const bool connected_now = slot.client->connected();
    const MQTTConnectionPolicy::RenewalStep renewal_step = MQTTConnectionPolicy::renewalStep(
        token_needs_renewal, can_attempt_renewal,
        MQTTConnectionPolicy::renewalBounceNeeded(old_token_expired_or_imminent,
                                                  broker_enforces_exp, connected_now),
        MQTTConnectionPolicy::bounceHandshakeAllowed(
            reconnect_attempted, static_cast<uint32_t>(now_millis),
            static_cast<uint32_t>(_last_slot_reconnect_ms)));

    if (renewal_step == MQTTConnectionPolicy::RenewalStep::Wait) {
      // Decided before minting or disconnecting, so the live session keeps publishing.
      if (!was_waiting) {
        MQTT_DEBUG_PRINTLN("MQTT%d token renewal waiting for the handshake guard", index + 1);
      }
      slot.bounce_waiting = true;
      return;
    }

    if (renewal_step != MQTTConnectionPolicy::RenewalStep::None) {
      slot.last_token_renewal = now_millis;

      if (createSlotAuthToken(index)) {
        MQTT_DEBUG_PRINTLN("MQTT%d token renewed", index + 1);

        if (!exp_forces_bounce && old_token_expired_or_imminent && connected_now) {
          MQTT_DEBUG_PRINTLN("MQTT%d token renewed, no bounce (broker does not enforce exp)",
              index + 1);
          // This broker does not act on exp, so the live session's older
          // credential is not a problem and the renewal is complete. Recording
          // it stops the renewal from staying due and re-attempting every
          // minute for the rest of the token's life.
          slot.applied_token_expires_at = slot.token_expires_at;
        }
        if (renewal_step == MQTTConnectionPolicy::RenewalStep::Bounce) {
          // Disconnect + reconnect with fresh credentials, reusing existing client
          // to avoid internal heap leak/fragmentation from destroy/create cycles
          MQTT_DEBUG_PRINTLN("MQTT%d token renewal: reconnecting with fresh credentials", index + 1);
          MQTT_TRACE_HEAP("renewal:before-bounce", index);
          if (slot.client->isStarted()) {
            // Keep the esp-mqtt task alive across the handshake. disconnect()
            // would stop it, returning its 6 KiB stack into the hole the two
            // 16 KiB mbedTLS record buffers just vacated — which is what walks
            // the largest free block down 16 KiB at a time on non-PSRAM boards.
            const esp_err_t soft = softDisconnectSlot(index);
            if (soft != ESP_OK) {
              MQTT_DEBUG_PRINTLN("MQTT%d renewal: soft disconnect did not complete (%s)",
                                 index + 1, esp_err_to_name(soft));
            }
            MQTT_TRACE_HEAP("renewal:after-disconnect", index);
          }
          slot.client->setCredentials(_jwt_username, slot.auth_token);
          MQTT_TRACE_HEAP("renewal:after-credentials", index);
          // Via the helper: it starts a stopped client, refuses a quarantined one,
          // and on success records the fresh token as the one in use, which is
          // what keeps the renewal from coming due again a minute later.
          const esp_err_t bounce_result = reconnectSlotClient(index);
          if (bounce_result != ESP_OK) {
            // The fresh token is in the buffer but did not reach the
            // connection: the config transaction failed, or the client would
            // not start. Recording this as a completed renewal would leave the
            // live session on the old credential until the broker enforced exp,
            // with the next renewal not due for a whole token lifetime. Re-arm
            // the renewal instead so the next maintenance pass retries the
            // bounce, and leave the reconnect ladder alone — this is a local
            // failure, not a broker fault.
            // Leave applied_token_expires_at pointing at the OLD credential:
            // that is still what the connection is using, so the renewal stays
            // due and the next pass retries the bounce (paced by the one-a-
            // minute renewal throttle). The freshly minted token stays in the
            // buffer and will be used by that retry, or by the next reconnect.
            MQTT_DEBUG_PRINTLN("MQTT%d renewal bounce failed (%s) - still due, retrying",
                               index + 1, esp_err_to_name(bounce_result));
            return;
          }
          MQTT_TRACE_HEAP("renewal:after-reconnect", index);
          // This handshake is the link-recovery attempt; a later retry is an ordinary one.
          slot.link_retry_pending = false;
          slot.link_caused_outage = false;
          reconnect_attempted = true;
          _last_slot_reconnect_ms = now_millis;
          _guard_armed_by_slot = -1;
          MQTT_DEBUG_PRINTLN("MQTT%d int_heap=%d at token renewal reconnect", index + 1,
              (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
          MQTT_DEBUG_PRINTLN("  radio_state=%d, last_rx=%lums ago",
              _radio ? _radio->getRadioState() : -1,
              (_radio && _radio->getLastRecvMillis() > 0) ? (_ms->getMillis() - _radio->getLastRecvMillis()) : 0);
        } else {
          // Token renewed but old one still valid — just update credentials for next reconnect
          slot.client->setCredentials(_jwt_username, slot.auth_token);
          // Staged for the next reconnect, and the credential in use is still
          // valid, so the renewal decision is settled for this token.
          slot.applied_token_expires_at = slot.token_expires_at;
        }
      } else {
        MQTT_DEBUG_PRINTLN("MQTT%d token renewal failed", index + 1);
        slot.token_expires_at = 0;
        slot.applied_token_expires_at = 0;
      }
      return; // Token renewal handled connect; skip backoff logic below
    }
  }

  // Phase 4 (MQTT memory-defrag): the MIN_TLS_HEAP preflight was a workaround
  // for the fragmentation caused by per-reconnect mbedTLS allocations. With
  // persistent clients (Phase 1), the mbedTLS context is allocated once at
  // startup and the preflight is no longer necessary.

  const auto prepareJwtReconnect = [&](bool force_mint, int backoff_level) {
    const bool has_token = slot.auth_token && slot.auth_token[0] != '\0';
    const unsigned long expires_at = slot.token_expires_at;
    const bool remaining_known = time_synced &&
        expires_at >= MQTTConnectionPolicy::kMinimumValidEpoch;
    const unsigned long remaining_secs = current_time < expires_at
        ? expires_at - current_time
        : 0;
    const bool force_mint_after_refusal = _slot_force_jwt_mint[index];
    force_mint = force_mint || force_mint_after_refusal;
    // Same buffer the renewal path uses, so a reconnect never keeps a token that
    // the next maintenance pass would renew (and bounce) seconds later.
    const uint32_t renewal_buffer_secs = MQTTConnectionPolicy::renewalBufferSecs(
        static_cast<uint32_t>(slotTokenLifetime(index)));
    const bool reuse_token = MQTTConnectionPolicy::canReuseJwtForReconnect(
        time_synced, has_token, force_mint, static_cast<uint32_t>(current_time),
        static_cast<uint32_t>(expires_at), renewal_buffer_secs);
    const char* mint_reason = "none";
    if (!reuse_token) {
      if (backoff_level < 0) {
        mint_reason = "circuit-breaker-probe";
      } else if (force_mint_after_refusal) {
        mint_reason = "connection-refused";
      } else if (!time_synced) {
        mint_reason = "clock-unsynced";
      } else if (!has_token) {
        mint_reason = "empty-token";
      } else if (expires_at < MQTTConnectionPolicy::kMinimumValidEpoch) {
        mint_reason = "invalid-expiry";
      } else if (current_time >= expires_at) {
        mint_reason = "expired";
      } else if (remaining_secs <= MQTTConnectionPolicy::kJwtReconnectSafetyMarginSecs) {
        mint_reason = "safety-margin";  // too little left to outlast the handshake
      } else if (remaining_secs <= renewal_buffer_secs) {
        mint_reason = "renewal-due";    // the renewal path wants this token now
      } else {
        mint_reason = "renewal-imminent";  // it will, within the handshake margin
      }
    }
    const char* mint_result = reuse_token ? "REUSED" : "FAILED";
    if (!reuse_token && createSlotAuthToken(index)) {
      slot.client->setCredentials(_jwt_username, slot.auth_token);
      mint_result = "OK";
    }
    char remaining_text[24];
    if (remaining_known) {
      snprintf(remaining_text, sizeof(remaining_text), "%lus", remaining_secs);
    } else {
      strncpy(remaining_text, "unknown", sizeof(remaining_text));
    }
    if (backoff_level >= 0) {
      MQTT_DEBUG_PRINTLN("MQTT%d JWT reconnect backoff=%d token=%s mint_reason=%s result=%s remaining=%s",
          index + 1, backoff_level, reuse_token ? "REUSE" : "MINT", mint_reason,
          mint_result, remaining_text);
    } else {
      MQTT_DEBUG_PRINTLN("MQTT%d JWT circuit-breaker probe token=%s mint_reason=%s result=%s remaining=%s",
          index + 1, reuse_token ? "REUSE" : "MINT", mint_reason, mint_result,
          remaining_text);
    }
  };

  // Periodic probe for circuit-breaker-tripped slots (recovery from transient outages)
  // Attempts a single reconnect every mqtt.breaker.interval minutes (default 30)
  const uint32_t probe_ms = MQTTConnectionPolicy::breakerProbeMs(
      _breaker_probe_min.load(std::memory_order_relaxed));
  const bool yield_to_bounce =
      MQTTConnectionPolicy::yieldsToWaitingBounce(_bounce_waiting_mask, index);
  // Guard as it stood before this attempt, restored if the attempt launches nothing.
  const unsigned long guard_ms_before = _last_slot_reconnect_ms;
  const int8_t guard_armer_before = _guard_armed_by_slot;
  const bool guard_first_setup_before = _guard_armer_first_setup;
  if (slot.circuit_breaker_tripped && !reconnect_attempted && !yield_to_bounce) {
    unsigned long probe_elapsed = MQTTConnectionPolicy::elapsedMs(
        static_cast<uint32_t>(now_millis), static_cast<uint32_t>(slot.last_reconnect_attempt));
    if (MQTTConnectionPolicy::circuitBreakerProbeDue(
            static_cast<uint32_t>(now_millis), static_cast<uint32_t>(slot.last_reconnect_attempt),
            probe_ms)) {
      slot.last_reconnect_attempt = now_millis;
      reconnect_attempted = true;
      _last_slot_reconnect_ms = now_millis;
      _guard_armed_by_slot = -1;
      MQTT_DEBUG_PRINTLN("MQTT%d circuit breaker probe (attempting single reconnect after %lu ms, int_heap=%d)", index + 1, probe_elapsed,
          (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
      MQTT_DEBUG_PRINTLN("  radio_state=%d, last_rx=%lums ago",
          _radio ? _radio->getRadioState() : -1,
          (_radio && _radio->getLastRecvMillis() > 0) ? (_ms->getMillis() - _radio->getLastRecvMillis()) : 0);
      if (slot_uses_jwt) {
        prepareJwtReconnect(true, -1);
      }
      // Via the helper: reconnect() is a no-op on a client whose start failed,
      // which would probe forever without ever starting it.
      if (reconnectSlotClient(index) != ESP_OK) {
        // No handshake started; the pass flag stays set, the guard reverts.
        _last_slot_reconnect_ms = guard_ms_before;
        _guard_armed_by_slot = guard_armer_before;
        _guard_armer_first_setup = guard_first_setup_before;
      }
      // If the connect callback fires and sets slot.connected = true,
      // it will clear circuit_breaker_tripped via the onConnect handler
    }
  }

  // Reconnect with exponential backoff (for disconnected slots that already have valid config)
  // Only one reconnect per maintenance cycle to prevent TLS handshakes from blocking other slots.
  // A handshake launched in this pass re-stamps the guard, so the release cannot let a second one through.
  const int armer = _guard_armed_by_slot;
  const bool guard_released = reconnect_attempted && armer >= 0 && armer < RUNTIME_MQTT_SLOTS &&
      MQTTConnectionPolicy::reconnectGuardReleased(
          static_cast<uint32_t>(now_millis), static_cast<uint32_t>(_last_slot_reconnect_ms), true,
          MQTTConnectionPolicy::firstSetupHandshakeDone(
              _slots[armer].enabled, _slots[armer].client != nullptr,
              _slot_attempt_pending[armer], _status_publish_pending[armer]));
  if (!slot.connected && slot.initial_connect_done && !slot.circuit_breaker_tripped &&
      !yield_to_bounce && (!reconnect_attempted || guard_released)) {
    if (MQTTConnectionPolicy::reconnectDue(
            static_cast<uint32_t>(now_millis), static_cast<uint32_t>(slot.last_reconnect_attempt),
            slot.reconnect_backoff, static_cast<uint8_t>(index))) {
      slot.last_reconnect_attempt = now_millis;
      const uint8_t backoff_before = slot.reconnect_backoff;
      const uint8_t failures_before = slot.max_backoff_failures;
      const bool breaker_before = slot.circuit_breaker_tripped;
      // A connect since the flag was armed means this retry no longer follows link recovery.
      const bool link_retry = slot.link_retry_pending &&
          __atomic_load_n(&slot.connect_count, __ATOMIC_ACQUIRE) == slot.link_retry_connects;
      slot.link_retry_pending = false;
      const bool link_caused = link_retry && slot.link_caused_outage;
      slot.link_caused_outage = false;
      MQTTConnectionPolicy::BackoffAdvance advance = link_retry
          ? MQTTConnectionPolicy::advanceBackoffForLinkRecovery(
                slot.reconnect_backoff, slot.max_backoff_failures, link_caused)
          : MQTTConnectionPolicy::advanceBackoff(
                slot.reconnect_backoff, slot.max_backoff_failures);
      slot.reconnect_backoff = advance.reconnect_backoff;
      slot.max_backoff_failures = advance.max_backoff_failures;
      slot.circuit_breaker_tripped = advance.circuit_breaker_tripped;
      if (!advance.should_reconnect) {
        MQTT_DEBUG_PRINTLN("MQTT%d circuit breaker tripped after %d failures at max backoff - stopping reconnect attempts. Reconfigure slot to retry.", index + 1, slot.max_backoff_failures);
        return;
      }
      MQTT_DEBUG_PRINTLN("MQTT%d reconnecting (backoff level %d, failures at max: %d%s, int_heap=%d)", index + 1, slot.reconnect_backoff, slot.max_backoff_failures,
          link_caused ? ", link outage: held" : "",
          (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
      MQTT_DEBUG_PRINTLN("  radio_state=%d, last_rx=%lums ago",
          _radio ? _radio->getRadioState() : -1,
          (_radio && _radio->getLastRecvMillis() > 0) ? (_ms->getMillis() - _radio->getLastRecvMillis()) : 0);
      reconnect_attempted = true;
      _last_slot_reconnect_ms = now_millis;
      // Issued over an attempt still in flight or a DISCONNECTED still owed, the pending flag
      // can be cleared by that older event, so it proves nothing about this one: keep the full guard.
      _guard_armed_by_slot = MQTTConnectionPolicy::reconnectArmsEarlyRelease(
          _slot_attempt_pending[index], _slot_disconnect_owed[index]) ? static_cast<int8_t>(index) : -1;
      _guard_armer_first_setup = false;
      if (slot_uses_jwt) {
        prepareJwtReconnect(false, slot.reconnect_backoff);
      } else {
        // Non-JWT slots — lightweight reconnect on existing client.
        MQTT_DEBUG_PRINTLN("MQTT%d reconnect (non-JWT, backoff %d)", index + 1, slot.reconnect_backoff);
      }
      // Via the helper: reconnect() is a no-op on a client whose start failed,
      // which would back off forever without ever starting it.
      const esp_err_t r = reconnectSlotClient(index);
      if (r != ESP_OK) {
        // A local failure — uninitialised client, or a config transaction that
        // did not commit — is not a broker fault. The ladder and the breaker
        // exist to bound broker/network faults, so roll back the advance made
        // above; the retry interval still paces the next attempt.
        MQTT_DEBUG_PRINTLN("MQTT%d reconnect not accepted locally (%s) - backoff unchanged",
                           index + 1, esp_err_to_name(r));
        slot.reconnect_backoff = backoff_before;
        slot.max_backoff_failures = failures_before;
        slot.circuit_breaker_tripped = breaker_before;
        slot.link_retry_pending = link_retry;
        slot.link_caused_outage = link_caused;
        // No handshake started, so the guard reverts to the last real one; the pass flag stays set.
        _last_slot_reconnect_ms = guard_ms_before;
        _guard_armed_by_slot = guard_armer_before;
        _guard_armer_first_setup = guard_first_setup_before;
      }
    }
  }
}

// Effective JWT lifetime for a slot: the preset's token_lifetime (or the 24 h
// default for custom/audience slots), minus the per-slot expiry stagger that
// keeps multiple JWT slots from renewing/reconnecting simultaneously. This is
// the exact value createSlotAuthToken() puts in the token's exp claim, so the
// renewal scheduling in maintainSlotConnection() can be derived from it.
unsigned long MQTTBridge::slotTokenLifetime(int index) const {
  const MQTTSlot& slot = _slots[index];
  unsigned long base_lifetime = MQTTConnectionPolicy::kDefaultJwtLifetimeSecs;
  if (slot.preset && slot.preset->auth_type == MQTT_AUTH_JWT && slot.preset->token_lifetime > 0) {
    base_lifetime = slot.preset->token_lifetime;
  }
  return MQTTConnectionPolicy::jwtLifetimeSecs(
      static_cast<uint32_t>(base_lifetime), static_cast<uint8_t>(index));
}

// How early (seconds before the token's exp claim) to renew the token AND
// proactively bounce the connection with fresh credentials. exp and the
// renewal schedule are locked together (both derive from slotTokenLifetime),
// so this buffer is the ONLY margin between "device re-authenticates" and
// "broker enforces exp and FIN-closes the session mid-stream" — shortening a
// preset's token_lifetime moves both times together and cannot widen it.
// The old flat 60 s lost that race whenever the device clock ran slow, or a
// single renewal attempt failed (the 60 s renewal throttle then ate the whole
// margin) — observed on the waev preset, whose 55-minute tokens are the only
// ones short enough for brokers to enforce exp against a live session.
// lifetime/10 with a 60 s floor and 300 s cap: 24 h tokens renew 5 min early
// (unchanged in practice), waev renews ~5 min early with ~5 throttled retry
// windows, and degenerate short lifetimes still renew inside their validity.
bool MQTTBridge::createSlotAuthToken(int index) {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return false;
  MQTTSlot& slot = _slots[index];
  if (!_identity) return false;

  // Determine JWT audience: preset takes priority, then custom slot audience field
  const char* audience = nullptr;
  if (slot.preset && slot.preset->auth_type == MQTT_AUTH_JWT) {
    audience = slot.preset->jwt_audience;
  } else if (slot.audience[0] != '\0') {
    audience = slot.audience;
  }
  if (!audience || audience[0] == '\0') return false;

  // This slot is confirmed JWT, so it needs the token buffer. Allocated on first use
  // and kept thereafter; every caller already treats false as "no usable token".
  if (!ensureSlotAuthToken(index)) return false;

  // Ensure JWT username is set
  if (_jwt_username[0] == '\0') {
    char public_key_hex[65];
    mesh::Utils::toHex(public_key_hex, _identity->pub_key, PUB_KEY_SIZE);
    snprintf(_jwt_username, sizeof(_jwt_username), "v1_%s", public_key_hex);
  }

  // Prepare owner key
  const char* owner_key = nullptr;
  char owner_key_uppercase[65];
  if (_obs->mqtt_owner_public_key[0] != '\0') {
    strncpy(owner_key_uppercase, _obs->mqtt_owner_public_key, sizeof(owner_key_uppercase) - 1);
    owner_key_uppercase[sizeof(owner_key_uppercase) - 1] = '\0';
    for (int i = 0; owner_key_uppercase[i]; i++) {
      owner_key_uppercase[i] = toupper(owner_key_uppercase[i]);
    }
    owner_key = owner_key_uppercase;
  }

  char client_version[64];
  getClientVersion(client_version, sizeof(client_version));
  const char* email = (_obs->mqtt_email[0] != '\0') ? _obs->mqtt_email : nullptr;

  unsigned long current_time = time(nullptr);
  unsigned long expires_in = slotTokenLifetime(index);  // preset/default lifetime minus per-slot stagger
  bool time_synced = (current_time >= 1000000000);

  if (JWTHelper::createAuthToken(
      *_identity, audience,
      0, expires_in, slot.auth_token, AUTH_TOKEN_SIZE,
      owner_key, client_version, email)) {
    slot.token_expires_at = time_synced ? (current_time + expires_in) : 0;
    return true;
  }

  slot.token_expires_at = 0;
  return false;
}

// Keep the SDK return code so each status path retains its existing success
// criteria. Never hold the diagnostic lock across an SDK call.
int MQTTBridge::enqueueStatus(int index, const char* topic, const char* payload, int len, bool retained) {
  portENTER_CRITICAL(&_ack_mux);
  _acks[index].begin(millis());
  portEXIT_CRITICAL(&_ack_mux);
  int result = _slots[index].client->publish(topic, 1, retained, payload, len, true);
  portENTER_CRITICAL(&_ack_mux);
  _acks[index].finish(result, millis());
  portEXIT_CRITICAL(&_ack_mux);
  return result;
}

bool MQTTBridge::publishToSlot(int index, const char* topic, const char* payload, size_t payload_len, bool retained, uint8_t qos) {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return false;
  MQTTSlot& slot = _slots[index];
  if (!slot.client || !slot.connected) {
    unsigned long now = millis();
    if (now - slot.last_log_time > SLOT_LOG_INTERVAL) {
      slot.last_log_time = now;
      MQTT_DEBUG_PRINTLN("MQTT%d not connected - skipping publish", index + 1);
    }
    return false;
  }

  // Publish path by QoS:
  //  - QoS 0 (high-rate packets/raw): SYNCHRONOUS (async=false → esp_mqtt_client_publish),
  //    which writes straight to the socket. The async/outbox path drains only one queued
  //    item per esp-mqtt task loop (~1 msg/s/conn, gated by the 1s poll_read), so under
  //    even light packet load the outbox pins at its cap and drops ~20-30%. A synchronous
  //    write bypasses that drain ceiling entirely and does not store in the outbox. It can
  //    block the (Core-0, prio-1) MQTT task on a stalled socket, but only up to
  //    network_timeout_ms (lowered in optimizeMqttClientConfig); mesh RX (Core 1) and the
  //    WiFi/TCP stack (higher-prio system tasks) are unaffected, and a failed write flips
  //    the slot to disconnected so subsequent packets skip it.
  //  - QoS 1 (low-rate retained status): async, so it keeps the durable outbox + retransmit.
  //
  // Return convention: QoS 0 sync publish returns msg_id == 0 on success (no PUBACK
  // tracking). Negative values (-1 write/failure) are the only actual failures; the queue
  // retry/drop path below handles them.
  int result = qos == 1
      ? enqueueStatus(index, topic, payload, (int)payload_len, retained)
      : slot.client->publish(topic, qos, retained, payload, (int)payload_len, qos > 0);
  if (result < 0) {
    // QoS0 packet/raw publishes are best-effort and may be retried from the
    // bridge queue; avoid logging transient first-attempt failures here.
    if (qos > 0) {
      static unsigned long last_fail_log = 0;
      unsigned long now = millis();
      if (now - last_fail_log > 60000) {
        MQTT_DEBUG_PRINTLN("MQTT%d publish failed (result=%d qos=%u)", index + 1, result, (unsigned)qos);
        last_fail_log = now;
      }
    }
    return false;
  }
  return true;
}

bool MQTTBridge::publishToAllSlots(const char* topic, const char* payload, size_t payload_len, bool retained, uint8_t qos) {
  bool published = false;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].enabled && _slots[i].client && _slots[i].connected) {
      if (publishToSlot(i, topic, payload, payload_len, retained, qos)) {
        published = true;
      }
    }
  }
  return published;
}

// ---------------------------------------------------------------------------
// Topic building - resolves the correct topic for a given slot and message type.
// Presets use hardcoded topic logic; custom slots support user-defined templates.
// ---------------------------------------------------------------------------
bool MQTTBridge::substituteTopicTemplate(const char* tmpl, MQTTMessageType type, int slot_index, char* buf, size_t buf_size) {
  return mqttBuildPublicationTopic(MQTT_ROUTE_CUSTOM, (int)type, tmpl,
                                   slotIata(slot_index), _device_id, _obs->mqtt_slot_token[slot_index],
                                   buf, buf_size);
}

bool MQTTBridge::buildTopicForSlot(int index, MQTTMessageType type, char* topic_buf, size_t buf_size) {
  static_assert(
      static_cast<int>(MSG_STATUS) == MQTT_PUBLICATION_STATUS &&
      static_cast<int>(MSG_PACKETS) == MQTT_PUBLICATION_PACKETS &&
      static_cast<int>(MSG_RAW) == MQTT_PUBLICATION_RAW &&
      static_cast<int>(MSG_NEIGHBORS) == MQTT_PUBLICATION_NEIGHBORS &&
      static_cast<int>(MSG_POLLING) == MQTT_PUBLICATION_POLLING &&
      static_cast<int>(MSG_BATTERY) == MQTT_PUBLICATION_BATTERY &&
      static_cast<int>(MSG_TELEMETRY) == MQTT_PUBLICATION_TELEMETRY &&
      static_cast<int>(MSG_POLLKEY) == MQTT_PUBLICATION_POLLKEY,
      "topic router enum drift");

  if (!mqttTopicSlotIndexValid(index, RUNTIME_MQTT_SLOTS)) return false;
  const MQTTSlot& slot = _slots[index];

  // Preset slots: use hardcoded topic logic
  if (slot.preset) {
    MQTTTopicRouteStyle style = (slot.preset->topic_style == MQTT_TOPIC_MESHRANK)
        ? MQTT_ROUTE_MESHRANK : MQTT_ROUTE_MESHCORE;
    return mqttBuildPublicationTopic(style, (int)type, nullptr,
                                     slotIata(index), _device_id, _obs->mqtt_slot_token[index],
                                     topic_buf, buf_size);
  }

  // Custom slots: use topic template if set, otherwise default meshcore format
  if (_obs->mqtt_slot_topic[index][0] != '\0') {
    return substituteTopicTemplate(_obs->mqtt_slot_topic[index], type, index, topic_buf, buf_size);
  }
  // Default: meshcore format
  return mqttBuildPublicationTopic(MQTT_ROUTE_MESHCORE, (int)type, nullptr,
                                   slotIata(index), _device_id, _obs->mqtt_slot_token[index],
                                   topic_buf, buf_size);
}

#ifdef ESP_PLATFORM
// Short token for the reset that booted this image. Same code `get pwrmgt.bootreason` reads.
static const char* resetReasonToken(uint32_t reason) {
  switch (reason) {
    case ESP_RST_POWERON:   return "poweron";
    case ESP_RST_EXT:       return "ext";
    case ESP_RST_SW:        return "sw";
    case ESP_RST_PANIC:     return "panic";
    case ESP_RST_INT_WDT:   return "int_wdt";
    case ESP_RST_TASK_WDT:  return "task_wdt";
    case ESP_RST_WDT:       return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT:  return "brownout";
    case ESP_RST_SDIO:      return "sdio";
    case ESP_RST_UNKNOWN:
    default:                return "unknown";
  }
}

// Fixed for this boot, so the first status publish resolves it and later ones reuse it.
static const char* cachedResetReason(mesh::MainBoard* board) {
  static const char* token = nullptr;
  if (token == nullptr) {
    uint32_t reason = board ? board->getResetReason()
                            : static_cast<uint32_t>(esp_reset_reason());
    token = resetReasonToken(reason);
  }
  return token;
}
#else
static const char* cachedResetReason(mesh::MainBoard* board) {
  (void)board;
  return nullptr;
}
#endif

#ifdef ESP_PLATFORM
// Last self-heal reboot from the RTC record; a cleared or invalid record reports none.
static const char* selfHealCause() {
  const MQTTSelfHealPolicy::RtcRecord rec = ObserverSelfHealRtc::load();
  return ObserverSelfHealRtc::lastCount(rec) > 0
             ? MQTTSelfHealPolicy::causeToken(ObserverSelfHealRtc::lastCause(rec)) : nullptr;
}
static int selfHealCount() { return ObserverSelfHealRtc::lastCount(ObserverSelfHealRtc::load()); }
#else
static const char* selfHealCause() { return nullptr; }
static int selfHealCount() { return 0; }
#endif

void MQTTBridge::publishStatusToSlot(int index) {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return;
  MQTTSlot& slot = _slots[index];
  if (!slot.client || !slot.connected) return;
  // `set mqtt.status off` disables status messages, on-connect ones included
  // (MQTT_IMPLEMENTATION.md: "Enable/disable status messages"). Read live from
  // prefs like the periodic path, and checked here rather than at the pending
  // flag so the setting that counts is the one in force when we publish.
  if (!_obs->mqtt_status_enabled) return;
  // A disabled slot can still hold a connection that was established before it
  // was switched off (teardown only stops a client reporting connected), and
  // its callback arms this publish. Do not speak for a slot the operator
  // turned off.
  if (!slot.enabled) return;

  refreshOriginFromPrefs();

  // Build per-slot topic (handles IATA check for meshcore, token check for meshrank)
  char status_topic[128];
  if (!buildTopicForSlot(index, MSG_STATUS, status_topic, sizeof(status_topic))) {
    return;  // Slot is missing required topic configuration
  }

  // Reuse pre-allocated buffer to avoid heap alloc/free churn under memory pressure.
  // _json_scratch_doc/_json_scratch_buffer/_origin are shared with publishStatus() and
  // with the packet/raw paths; every one of them runs only on the bridge task (this
  // function is reached solely via the _status_publish_pending consumer in
  // mqttTaskLoop, never from the onConnect callback thread — see A2), so the accesses
  // are serialized and need no mutex.
  // Retry a missed scratch allocation slowly, then skip while it stays null.
  retryPublishScratchIfMissing();
  char* json_buffer = _json_scratch_buffer;
  if (json_buffer == nullptr) return;

  char origin_id[65];
  char timestamp[40];
  char radio_info[64];

  // Status timestamp: UTC with explicit +00:00 offset, same as packet/raw JSON
  // `timestamp` (system clock is UTC — SNTP offset 0; prefs Timezone is separate).
  struct timeval now_tv;
  gettimeofday(&now_tv, nullptr);
  MQTTMessageBuilder::formatIsoTimestampForMqtt(now_tv.tv_sec, now_tv.tv_usec, _timezone, timestamp, sizeof(timestamp));

  float radio_freq = 0, radio_bw = 0;
  uint8_t radio_sf = 0, radio_cr = 0;
  _host->getObserverRadioParams(radio_freq, radio_bw, radio_sf, radio_cr);
  snprintf(radio_info, sizeof(radio_info), "%.6f,%.1f,%d,%d",
           radio_freq, radio_bw, radio_sf, radio_cr);

  strncpy(origin_id, _device_id, sizeof(origin_id) - 1);
  origin_id[sizeof(origin_id) - 1] = '\0';

  char client_version[64];
  getClientVersion(client_version, sizeof(client_version));

  // Collect stats on-demand if sources are available
  int battery_mv = -1;
  int uptime_secs = -1;
  int errors = -1;
  int noise_floor = -999;
  int tx_air_secs = -1;
  int rx_air_secs = -1;
  int recv_errors = -1;
  int packets_sent = -1;
  int packets_received = -1;

  if (_board) battery_mv = _board->getBattMilliVolts();
  if (_ms) uptime_secs = _ms->getMillis() / 1000;
  if (_dispatcher) {
    errors = _dispatcher->getErrFlags();
    tx_air_secs = _dispatcher->getTotalAirTime() / 1000;
    rx_air_secs = _dispatcher->getReceiveAirTime() / 1000;
    packets_sent = (int)(_dispatcher->getNumSentFlood() + _dispatcher->getNumSentDirect());
    packets_received = (int)(_dispatcher->getNumRecvFlood() + _dispatcher->getNumRecvDirect());
  }
  if (_radio) {
    noise_floor = (int16_t)_radio->getNoiseFloor();
    recv_errors = (int)_radio->getPacketsRecvErrors();
  }

  // Internal heap free (for diagnosing repeater hangs from internal heap exhaustion)
  int internal_heap_free = (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  int heap_min = (int)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);

  // The crash fragment sits in the scratch tail past the status JSON, so it costs no stack.
  char* crash_json = json_buffer + STATUS_JSON_BUFFER_SIZE;
  CrashReport::formatJson(crash_json, STATUS_CRASH_FRAGMENT_SIZE);
  bool crash_included = false;

  int len = MQTTMessageBuilder::buildStatusMessage(
    _json_scratch_doc,
    _origin, origin_id, _board_model, _firmware_version, radio_info,
    client_version, "online", timestamp, json_buffer, STATUS_JSON_BUFFER_SIZE,
    battery_mv, uptime_secs, errors, _queue_count, noise_floor,
    tx_air_secs, rx_air_secs, recv_errors, internal_heap_free,
    packets_sent, packets_received,
    _host->isObserverForwarding() ? "on" : "off",
    collectConnHealth(),
    heap_min, cachedResetReason(_board),
    crash_json, &crash_included,
    selfHealCause(), selfHealCount(),
    _host->getObserverRole()
  );

  if (len > 0) {
    // Honor the preset's retain policy, matching publishStatus() — brokers that
    // set allow_retain=false (e.g. waev) reject retained publishes, so this
    // on-connect status must not force retain=true. Custom slots default to
    // non-retained here too, keeping both status paths consistent.
    bool use_retain = slot.preset ? slot.preset->allow_retain : false;
    int result = enqueueStatus(index, status_topic, json_buffer, len, use_retain);
    if (result <= 0) {
      MQTT_DEBUG_PRINTLN("MQTT%d status publish failed", index + 1);
    } else {
      MQTT_DEBUG_PRINTLN("MQTT%d status queued (on connect)", index + 1);
      if (crash_included) CrashReport::notePublished();
    }
  }
}

MQTTConnHealth MQTTBridge::collectConnHealth() const {
  MQTTConnHealth health;
  health.slots_up = 0;
  health.slots_total = 0;

  const unsigned long now = millis();
  unsigned long worst_outage_ms = 0;
  bool any_outage_timed = false;
  uint32_t connect_failures = 0;
  int breaker_slots = 0;

  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    const MQTTSlot& slot = _slots[i];
    // Summed before the skip so disabling a slot never makes the total go backwards.
    connect_failures += slot.connect_failures + slot.start_failures;
    // Unconfigured slots and slots waiting on a token/IATA/credential are not outages.
    if (!slot.enabled || !isSlotReady(i)) continue;
    health.slots_total++;
    if (slot.circuit_breaker_tripped) breaker_slots++;
    if (slot.connected) {
      health.slots_up++;
      continue;
    }
    // The outage clock starts at a slot's first DISCONNECTED, so a slot that has not yet
    // finished its first attempt has no start time. It still counts against slots_up,
    // which is why that pair — not this duration — is the signal to alert on.
    if (slot.current_outage_started_ms != 0) {
      const unsigned long outage_ms = now - slot.current_outage_started_ms;  // wrap-safe under 49.7 days
      if (!any_outage_timed || outage_ms > worst_outage_ms) {
        worst_outage_ms = outage_ms;
        any_outage_timed = true;
      }
    }
  }

  if (any_outage_timed) {
    health.worst_outage_secs = static_cast<int>(worst_outage_ms / 1000UL);
  }
  // Clamp: the payload field is int, and these are lifetime counters.
  health.connect_failures = connect_failures > static_cast<uint32_t>(INT32_MAX)
                                ? INT32_MAX
                                : static_cast<int>(connect_failures);
  health.slots_breaker = breaker_slots;
  health.heap_largest = static_cast<int>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  return health;
}

void MQTTBridge::updateCachedConnectionStatus() {
  bool any_connected = false;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].enabled && _slots[i].connected) {
      any_connected = true;
      break;
    }
  }
  _cached_has_connected_slots = any_connected;
}

bool MQTTBridge::isAnySlotConnected() {
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].enabled && _slots[i].connected) {
      return true;
    }
  }
  return false;
}

bool MQTTBridge::pendingReconfigureConnects(int index) const {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS || !_obs) return false;
  const char* name = _obs->mqtt_slot_preset[index];
  if (!name || name[0] == '\0' || strcmp(name, MQTT_PRESET_NONE) == 0) return false;
  // A full cap tears the slot down and does not call setupSlot.
  if (!canActivateSlot(index)) return false;
  if (strcmp(name, MQTT_PRESET_CUSTOM) == 0) {
    return customEndpointComplete(_obs->mqtt_slot_host[index], _obs->mqtt_slot_port[index]);
  }
  const MQTTPresetDef* preset = findMQTTPreset(name);
  if (!preset) return false;
  if (preset->topic_style == MQTT_TOPIC_MESHRANK &&
      _obs->mqtt_slot_token[index][0] == '\0') {
    return false;
  }
  if (mqttPresetNeedsSlotUsername(preset) &&
      _obs->mqtt_slot_username[index][0] == '\0') {
    return false;
  }
  if (mqttPresetNeedsSlotPassword(preset) &&
      _obs->mqtt_slot_password[index][0] == '\0') {
    return false;
  }
  if (preset->topic_style == MQTT_TOPIC_MESHCORE) {
    // applySlotPreset copies the prefs IATA before the ready check.
    const char* pref = mqttSlotIata(_obs->mqtt_iata, _obs->mqtt_slot_iata[index]);
    const bool pref_ok = pref && pref[0] != '\0' && strcmp(pref, "XXX") != 0;
    if (!isSlotIATAValid(index) && !pref_ok) return false;
  }
  return true;
}

void MQTTBridge::applyPendingSlotReconfigures() {
  const unsigned long now_ms = millis();
  bool applied_this_pass = false;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (!_slot_reconfigure_pending[i]) continue;
    const bool opens = pendingReconfigureConnects(i);
#if defined(WITH_REPEATER_POLL)
    if (opens && s_poll_tls_alive.load(std::memory_order_acquire)) continue;
#endif
    if (!MQTTConnectionPolicy::slotReconfigureDue(
            true, opens,
            static_cast<uint32_t>(now_ms),
            static_cast<uint32_t>(_last_slot_reconnect_ms),
            applied_this_pass)) {
      continue; // stays pending for a later pass
    }
    _slot_reconfigure_pending[i] = false;
    MQTT_DEBUG_PRINTLN("Applying deferred reconfigure for MQTT%d (preset: %s)",
                       i + 1, _obs->mqtt_slot_preset[i]);
    const bool started = applySlotPreset(i, _obs->mqtt_slot_preset[i]);
    applied_this_pass = true;
    // Stamp from what the apply did, since prefs may have changed since the prediction.
    if (started) {
      _last_slot_reconnect_ms = millis();
      _guard_armed_by_slot = -1;
    }
  }
}

void MQTTBridge::setSlotPreset(int slot_index, const char* preset_name) {
  if (slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) return;

  // On ESP32, teardown/setup involves TLS and must run on the MQTT task (Core 0).
  // Set a flag so the MQTT task picks it up on its next loop iteration.
  #ifdef ESP_PLATFORM
  if (_mqtt_task_handle != nullptr) {
    // Already pending still applies once; a second request just updates prefs.
    _slot_reconfigure_pending[slot_index] = true;
    MQTT_DEBUG_PRINTLN("MQTT%d reconfigure queued (preset: %s)", slot_index + 1, preset_name);
    return;
  }
  #endif

  // Non-ESP32 or bridge not yet started: apply directly
  applySlotPreset(slot_index, preset_name);
}

bool MQTTBridge::applySlotPreset(int slot_index, const char* preset_name) {
  if (slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) return false;
#if defined(WITH_REPEATER_POLL)
  // Publish the broker snapshot on every return, including the early ones.
  const auto note_broker = [this, slot_index]() { publishPollSlotBroker(slot_index); };
  struct PollBrokerNote {
    decltype(note_broker)* fn;
    ~PollBrokerNote() { (*fn)(); }
  } note{&note_broker};
#endif
  MQTTSlot& slot = _slots[slot_index];

  const bool disabling = (strcmp(preset_name, MQTT_PRESET_NONE) == 0 || preset_name[0] == '\0');
  // Selecting `none` must actually stop the client: clearing the bridge flags
  // used to leave its task and transport running until full shutdown, and an
  // in-flight handshake could still complete and mark the disabled slot
  // connected (F04). Every other case keeps the task and only closes the
  // transport.
  teardownSlot(slot_index, disabling ? TeardownReason::Disable : TeardownReason::Reconfigure);
  // Only queued after a successful save, so the worker never publishes under an
  // edit that is still pending or later rolled back.
  copySlotIata(slot_index);

  if (disabling) {
    slot.enabled = false;
    slot.preset = nullptr;
    return false;
  }

  if (strcmp(preset_name, MQTT_PRESET_CUSTOM) == 0) {
    slot.preset = nullptr;
    // Re-sync every custom field from prefs (same copy begin() does at startup)
    // so a CLI/web edit to the host, port, credentials, or JWT audience is
    // actually picked up on reconfigure. Previously this branch reused the
    // stale slot fields, so e.g. changing mqttN.server or mqttN.username had no
    // effect on the live connection. Token and topic are read live from _obs in
    // setupSlot()/buildTopicForSlot(), so they don't need copying here.
    strncpy(slot.host, _obs->mqtt_slot_host[slot_index], sizeof(slot.host) - 1);
    slot.host[sizeof(slot.host) - 1] = '\0';
    slot.port = _obs->mqtt_slot_port[slot_index];
    strncpy(slot.username, _obs->mqtt_slot_username[slot_index], sizeof(slot.username) - 1);
    slot.username[sizeof(slot.username) - 1] = '\0';
    strncpy(slot.password, _obs->mqtt_slot_password[slot_index], sizeof(slot.password) - 1);
    slot.password[sizeof(slot.password) - 1] = '\0';
    strncpy(slot.audience, _obs->mqtt_slot_audience[slot_index], sizeof(slot.audience) - 1);
    slot.audience[sizeof(slot.audience) - 1] = '\0';
    slot.enabled = (slot.host[0] != '\0');
    if (_initialized && slot.enabled && customEndpointComplete(slot.host, slot.port)) {
      // Same cap startup applies. teardownSlot() above already released this slot's own
      // position, so reconfiguring a live slot still passes.
      if (!canActivateSlot(slot_index)) {
        MQTT_DEBUG_PRINTLN("MQTT%d skipped: max active slots (%d) reached", slot_index + 1, _max_active_slots);
        slot.enabled = false;
        return false;
      }
      return setupSlot(slot_index);
    }
    return false;
  }

  const MQTTPresetDef* preset = findMQTTPreset(preset_name);
  if (preset) {
    slot.enabled = true;
    slot.preset = preset;
    if (mqttPresetNeedsSlotCredentials(preset)) {
      strncpy(slot.username, _obs->mqtt_slot_username[slot_index], sizeof(slot.username) - 1);
      slot.username[sizeof(slot.username) - 1] = '\0';
      strncpy(slot.password, _obs->mqtt_slot_password[slot_index], sizeof(slot.password) - 1);
      slot.password[sizeof(slot.password) - 1] = '\0';
    }
    if (_initialized) {
      char reason[80];
      if (!isSlotReady(slot_index, reason, sizeof(reason))) {
        MQTT_DEBUG_PRINTLN("MQTT%d (%s) not ready - run '%s' to connect", slot_index + 1, preset_name, reason);
        return false;
      }
      // Same cap startup applies. Without this a live reconfigure could raise a
      // non-PSRAM board to three concurrent TLS sessions against a cap of two.
      if (!canActivateSlot(slot_index)) {
        MQTT_DEBUG_PRINTLN("MQTT%d skipped: max active slots (%d) reached", slot_index + 1, _max_active_slots);
        slot.enabled = false;
        return false;
      }
      return setupSlot(slot_index);
    }
  }
  return false;
}

void MQTTBridge::setSlotCustomBroker(int slot_index, const char* host, uint16_t port,
                                      const char* username, const char* password) {
  if (slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) return;
  MQTTSlot& slot = _slots[slot_index];

  strncpy(slot.host, host ? host : "", sizeof(slot.host) - 1);
  slot.host[sizeof(slot.host) - 1] = '\0';
  slot.port = port;
  strncpy(slot.username, username ? username : "", sizeof(slot.username) - 1);
  slot.username[sizeof(slot.username) - 1] = '\0';
  strncpy(slot.password, password ? password : "", sizeof(slot.password) - 1);
  slot.password[sizeof(slot.password) - 1] = '\0';
#if defined(WITH_REPEATER_POLL)
  publishPollSlotBroker(slot_index);
#endif
}

// ---------------------------------------------------------------------------
// WiFi connection handling
// ---------------------------------------------------------------------------

void MQTTBridge::checkConfigurationMismatch() {
  // Warn if packets are enabled but both rx and tx are off — nothing will be published
  if (_obs->mqtt_packets_enabled && !_obs->mqtt_rx_enabled && _obs->mqtt_tx_enabled == 0) {
    unsigned long now = millis();
    if (_last_config_warning == 0 || (now - _last_config_warning > CONFIG_WARNING_INTERVAL)) {
      MQTT_DEBUG_PRINTLN("MQTT: Both mqtt.rx and mqtt.tx are off - no packets will be published. Run 'set mqtt.rx on' or 'set mqtt.tx on' to fix.");
      _last_config_warning = now;
    }
  } else {
    _last_config_warning = 0;
  }
}

bool MQTTBridge::handleNetworkConnection(unsigned long now) {
  const NetworkMedium previous_medium = _network->medium();
  _network->updateWifiCredentials(_obs->wifi_ssid, _obs->wifi_password);
  // A live broker session proves the path works; esp-mqtt drops it within a keepalive if it does not.
  if (_cached_has_connected_slots) _network->noteNetworkProof();
  const NetworkTransition transition =
      _network->maintain((uint32_t)now, _obs->wifi_power_save);
  const NetworkMedium selected_medium = _network->medium();

  if (transition == NetworkTransition::Down) {
    MQTT_DEBUG_PRINTLN("Network: %s link down", NetworkPolicy::mediumName(previous_medium));
  } else if (transition == NetworkTransition::Up) {
    MQTT_DEBUG_PRINTLN("Network: %s link up (%s, IP %s)",
                       NetworkPolicy::mediumName(selected_medium),
                       _network->statusName(), _network->localIP().toString().c_str());
  } else if (transition == NetworkTransition::Switched) {
    MQTT_DEBUG_PRINTLN("Network: switched %s -> %s (%s, IP %s)",
                       NetworkPolicy::mediumName(previous_medium),
                       NetworkPolicy::mediumName(selected_medium),
                       _network->statusName(), _network->localIP().toString().c_str());
  }

  const NetworkPolicy::MQTTTransitionActions actions =
      NetworkPolicy::mqttActions(transition);
  if (transition != NetworkTransition::None) {
    for (auto& recovery : _recovery) recovery.cancel();
  }
  if (actions.disconnect_started_slots) {
    for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
      // Before the close below, which would make every session look like it ended here.
      _slots[i].link_caused_outage = MQTTConnectionPolicy::outageCausedByLink(
          static_cast<uint32_t>(now), static_cast<uint32_t>(_link_up_ms), _slots[i].connected,
          static_cast<uint32_t>(_slots[i].current_outage_started_ms));
      closeLiveClientForLinkTransition(i);
      _slots[i].connected = false;
      noteSlotConnected(i, false);
      _slots[i].connected_at_ms = 0;
    }
    updateCachedConnectionStatus();
  }

  if (actions.retry_disconnected_slots_now) {
    _link_up_ms = now;
    const uint32_t probe_ms = MQTTConnectionPolicy::breakerProbeMs(
      _breaker_probe_min.load(std::memory_order_relaxed));
    // Link recovery gets one immediate attempt without forgiving broker
    // failures earned on the same route. A medium switch is a new connection
    // epoch, so only that transition clears the old route's ladder/breaker.
    for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
      // Sampled before the connected check so an onConnect racing this loop
      // invalidates the flag armed below.
      const uint32_t connects = __atomic_load_n(&_slots[i].connect_count, __ATOMIC_ACQUIRE);
      if (_slots[i].enabled && _slots[i].initial_connect_done && !_slots[i].connected) {
        if (actions.reset_reconnect_backoff) {
          _slots[i].reconnect_backoff = 0;
          _slots[i].max_backoff_failures = 0;
          _slots[i].circuit_breaker_tripped = false;
        }
        _slots[i].link_retry_pending = !_slots[i].circuit_breaker_tripped;
        _slots[i].link_retry_connects = connects;
        _slots[i].last_reconnect_attempt = MQTTConnectionPolicy::immediateRetryLastAttempt(
            static_cast<uint32_t>(now), _slots[i].circuit_breaker_tripped,
            _slots[i].reconnect_backoff, static_cast<uint8_t>(i), probe_ms);
      }
    }
    _last_slot_reconnect_ms = now - MQTTConnectionPolicy::kReconnectGuardMs;
    _guard_armed_by_slot = -1;
  }
  return actions.retry_disconnected_slots_now;
}

bool MQTTBridge::isReady() const {
  return _initialized && isNetworkConfigValid(_obs);
}

const char* MQTTBridge::slotIata(int index) const {
  if (!mqttTopicSlotIndexValid(index, RUNTIME_MQTT_SLOTS)) return _iata;
  return mqttSlotIata(_iata, _slots[index].iata);
}

void MQTTBridge::copySlotIata(int index) {
  strncpy(_slots[index].iata, _obs->mqtt_slot_iata[index], sizeof(_slots[index].iata) - 1);
  _slots[index].iata[sizeof(_slots[index].iata) - 1] = '\0';
}

bool MQTTBridge::isSlotIATAValid(int index) const {
  const char* iata = slotIata(index);
  return iata[0] != '\0' && strcmp(iata, "XXX") != 0;
}

bool MQTTBridge::isSlotReady(int index, char* reason_buf, size_t reason_size) const {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return false;
  const MQTTSlot& slot = _slots[index];

  if (!slot.enabled) return true;  // disabled slots are "ready" (nothing to do)

  if (slot.preset) {
    if (slot.preset->topic_style == MQTT_TOPIC_MESHRANK) {
      if (_obs->mqtt_slot_token[index][0] == '\0') {
        if (reason_buf) snprintf(reason_buf, reason_size, "set mqtt%d.token <your_token>", index + 1);
        return false;
      }
    } else if (slot.preset->topic_style == MQTT_TOPIC_MESHCORE) {
      if (!isSlotIATAValid(index)) {
        if (reason_buf) snprintf(reason_buf, reason_size, "set mqtt.iata <airport_code>");
        return false;
      }
    }
    if (mqttPresetNeedsSlotUsername(slot.preset) &&
        _obs->mqtt_slot_username[index][0] == '\0') {
      if (reason_buf) snprintf(reason_buf, reason_size, "set mqtt%d.username <user>", index + 1);
      return false;
    }
    if (mqttPresetNeedsSlotPassword(slot.preset) &&
        _obs->mqtt_slot_password[index][0] == '\0') {
      if (reason_buf) snprintf(reason_buf, reason_size, "set mqtt%d.password <pass>", index + 1);
      return false;
    }
  } else {
    // Custom slot without a topic template uses meshcore format, needs IATA
    if (_obs->mqtt_slot_topic[index][0] == '\0' && !isSlotIATAValid(index)) {
      if (reason_buf) snprintf(reason_buf, reason_size, "set mqtt.iata <airport_code> or set mqtt%d.topic <template>", index + 1);
      return false;
    }
  }

  return true;
}

// ---------------------------------------------------------------------------
// loop() - non-ESP32 main loop (ESP32 uses mqttTaskLoop via FreeRTOS task)
// ---------------------------------------------------------------------------
void MQTTBridge::loop() {
  if (!_initialized) return;

  #ifdef ESP_PLATFORM
  // On ESP32, loop() is a no-op - all processing happens in the FreeRTOS task
  return;
  #else
  unsigned long now = millis();
  if (handleNetworkConnection(now) && !_ntp_synced) {
    syncTimeWithNTP();
  }
  if (_ntp_sync_pending && _network->isConnected()) {
    _ntp_sync_pending = false;
    syncTimeWithNTP();
  }

  // Deferred slot setup after NTP sync (non-ESP32 path). One slot per
  // maintainSlotConnections() pass, same as the ESP32 task.
  if (_ntp_synced && !_slots_setup_done) {
    beginDeferredSlotSetup();
  }

  // One queued reconfigure per pass, same rule as the ESP32 task.
  applyPendingSlotReconfigures();

  // Maintain slot connections (token renewal, reconnect with backoff)
  maintainSlotConnections();

  // Process packet queue
  processPacketQueue();

  // Periodic configuration check (throttled to avoid spam)
  checkConfigurationMismatch();

  // Periodic NTP refresh (every hour) — lightweight, non-blocking.
  if (_network->isConnected() && millis() - _last_ntp_sync > 3600000) {
    refreshNTP();
  }

  // Publish status updates (handle millis() overflow correctly).
  // Read the toggle live from prefs so a CLI/web `set mqtt.status` change
  // applies without a bridge restart.
  if (_obs->mqtt_status_enabled) {
    bool has_destinations = _cached_has_connected_slots;

    if (has_destinations) {
      unsigned long now = millis();
      bool should_publish = false;

      if (_last_status_retry != 0) {
        unsigned long retry_elapsed = (now >= _last_status_retry) ?
                                     (now - _last_status_retry) :
                                     (ULONG_MAX - _last_status_retry + now + 1);
        if (retry_elapsed >= STATUS_RETRY_INTERVAL) {
          should_publish = true;
        }
      } else {
        if (_last_status_publish == 0) {
          should_publish = true;
        } else {
          unsigned long elapsed = (now >= _last_status_publish) ?
                               (now - _last_status_publish) :
                               (ULONG_MAX - _last_status_publish + now + 1);
          should_publish = (elapsed >= _status_interval);
        }
      }

      if (should_publish) {
        if (_last_status_publish != 0) {
          unsigned long elapsed = (now >= _last_status_publish) ?
                                 (now - _last_status_publish) :
                                 (ULONG_MAX - _last_status_publish + now + 1);
          MQTT_DEBUG_PRINTLN("Status publish timer expired (elapsed: %lu ms, interval: %lu ms)", elapsed, _status_interval);
        } else {
          MQTT_DEBUG_PRINTLN("Status publish attempt (first publish or retry)");
        }

        _last_status_retry = now;
        if (publishStatus()) {
          _last_status_publish = now;
          _last_status_retry = 0;
          MQTT_DEBUG_PRINTLN("Status published successfully, next publish in %lu ms", _status_interval);
        } else {
          MQTT_DEBUG_PRINTLN("Status publish failed, will retry in %lu ms", STATUS_RETRY_INTERVAL);
        }
      }
    } else {
      if (_last_status_retry != 0) {
        _last_status_retry = 0;
      }
    }

    // Phase 4 (MQTT memory-defrag): the "recreate on prolonged status failure"
    // path and the periodic runCriticalMemoryCheckAndRecovery() call have been
    // removed. They were both symptoms of the heap churn introduced by
    // delete/new cycles of the MQTT client; with persistent clients the
    // allocator stays healthy and these recovery hooks aren't required.
  }
  #endif
}

// ---------------------------------------------------------------------------
// Packet handling
// ---------------------------------------------------------------------------

void MQTTBridge::onPacketReceived(mesh::Packet *packet) {
  if (!_initialized || !_obs->mqtt_packets_enabled || !_obs->mqtt_rx_enabled) return;

  // Drop before the queue copy when no configured slot allows this payload
  // type. A QueuedPacket carries the packet plus up to 256 bytes of raw radio
  // data and crosses to Core 0, so filtering here (not at publish time) is
  // what actually saves the queue slot and the memcpy. This also subsumes the
  // older "is any slot configured at all?" pre-check.
  bool filtered = false;
  if (!shouldQueuePacketType(packet->getPayloadType(), filtered)) {
    if (filtered) _filtered_packets++;
    return;
  }

  // Opt-in: drop adverts that fail verification (RF corruption that passed the
  // LoRa CRC). Runs here, where Mesh::onRecvPacket already verifies on this stack.
  if (_obs->mqtt_advert_verify && packet->getPayloadType() == PAYLOAD_TYPE_ADVERT) {
    uint8_t message[AdvertSignature::kMaxMessageLen];
    const uint8_t* sig = nullptr;
    int msg_len = AdvertSignature::buildMessage(packet->payload, packet->payload_len, message, &sig);
    if (msg_len < 0 || !mesh::Identity(packet->payload).verify(sig, message, msg_len)) {
      _bad_sig_adverts++;
      return;
    }
  }

  // Queue packet for transmission
  queuePacket(packet, false);
}

void MQTTBridge::sendPacket(mesh::Packet *packet) {
  uint8_t tx_mode = _obs->mqtt_tx_enabled;  // Read live from prefs (no restart needed)
  if (!_initialized || !_obs->mqtt_packets_enabled || tx_mode == 0) return;

  // Advert mode: only queue self-originated advert packets
  if (tx_mode == 2) {
    if (packet->getPayloadType() != PAYLOAD_TYPE_ADVERT) return;
    if (packet->payload_len < PUB_KEY_SIZE) return;
    // Advert payload starts with advertiser's 32-byte public key — compare to our identity
    if (!_identity || memcmp(_identity->pub_key, packet->payload, PUB_KEY_SIZE) != 0) return;
  }

  // Same pre-queue filter gate as the RX path.
  bool filtered = false;
  if (!shouldQueuePacketType(packet->getPayloadType(), filtered)) {
    if (filtered) _filtered_packets++;
    return;
  }

  // Queue packet for transmission
  queuePacket(packet, true);
}

void MQTTBridge::processPacketQueue() {
  #ifdef ESP_PLATFORM
  // Use FreeRTOS queue
  if (_packet_queue_handle == nullptr) {
    return;
  }

  // Update queue count from actual queue state
  _queue_count = uxQueueMessagesWaiting(_packet_queue_handle);

  if (_queue_count == 0) {
    _queue_disconnected_since = 0;
    return;
  }

  // Use cached connection status to avoid redundant checks
  bool has_connected_slots = _cached_has_connected_slots;

  if (!has_connected_slots) {
    if (_queue_count > 0) {
      unsigned long now = millis();
      if (now - _last_no_broker_log > NO_BROKER_LOG_INTERVAL) {
        MQTT_DEBUG_PRINTLN("Queue has %d packets but no slots connected", _queue_count);
        _last_no_broker_log = now;
      }
      // Flush stale packets after extended disconnect
      if (_queue_disconnected_since == 0) {
        _queue_disconnected_since = now;
      } else if (MQTTPacketQueuePolicy::shouldFlushDisconnected(
                     static_cast<uint32_t>(now),
                     static_cast<uint32_t>(_queue_disconnected_since))) {
        QueuedPacket discard;
        while (xQueueReceive(_packet_queue_handle, &discard, 0) == pdTRUE) {}
        _queue_count = 0;
        MQTT_DEBUG_PRINTLN("Flushed stale packet queue after %lu ms disconnected", now - _queue_disconnected_since);
        _queue_disconnected_since = now;
      }
    }
    return;
  }

  _queue_disconnected_since = 0;
  _last_no_broker_log = 0;

  // Adaptive drain: burst-process when queue has backlog, gentle otherwise
  int processed = 0;
  const MQTTPacketQueuePolicy::DrainBudget drain_budget =
      MQTTPacketQueuePolicy::drainBudget(static_cast<size_t>(_queue_count));
  unsigned long loop_start_time = millis();
  #ifdef MQTT_DIAG_VERBOSE
  static unsigned long last_retry_schedule_log = 0;
  #endif

  while (processed < drain_budget.max_packets) {
    if (!MQTTPacketQueuePolicy::drainTimeAvailable(
            static_cast<uint32_t>(millis()),
            static_cast<uint32_t>(loop_start_time),
            drain_budget.max_time_ms)) {
      break;
    }

    QueuedPacket queued;
    // Try to receive from queue (non-blocking)
    if (xQueueReceive(_packet_queue_handle, &queued, 0) != pdTRUE) {
      break;  // No more packets
    }

    unsigned long now_ms = millis();
    if (!MQTTPacketQueuePolicy::retryReady(
            static_cast<uint32_t>(now_ms),
            static_cast<uint32_t>(queued.next_retry_ms),
            queued.retry_attempts)) {
      // Not ready yet; put it back and stop draining this cycle.
      xQueueSend(_packet_queue_handle, &queued, 0);
      break;
    }

    // Update Core 0-owned last-raw-data for publishStatus() — no mutex needed since
    // _last_raw_data is now written only here (Core 0) and read only by publishStatus() (Core 0).
    if (!queued.is_tx && queued.has_raw_data && _last_raw_data) {
      memcpy(_last_raw_data, queued.raw_data, queued.raw_len);
      _last_raw_len       = queued.raw_len;
      _last_snr           = queued.snr;
      _last_rssi          = queued.rssi;
      _last_raw_timestamp = millis();
    }

    bool packet_eligible = false;
    bool packet_published = publishPacket(&queued.packet_copy, queued.is_tx,
                                          packet_eligible,
                                          queued.has_raw_data ? queued.raw_data : nullptr,
                                          queued.has_raw_data ? queued.raw_len  : 0,
                                          queued.snr, queued.rssi);
    taskYIELD();  // allow higher-priority tasks to run between packet publishes

    // Publish raw if enabled (live from prefs so `set mqtt.raw` applies without
    // a bridge restart)
    bool raw_eligible = false;
    bool raw_published = false;
    if (_obs->mqtt_raw_enabled) {
      raw_published = publishRaw(&queued.packet_copy, raw_eligible);
    }

    // Decide intentional completion once across the entire queue item. An
    // ineligible raw path (for example, MeshRank, which does not take raw)
    // must not hide a failed eligible structured publish.
    const bool queue_complete = MQTTPacketFilter::publishComplete(
        packet_eligible || raw_eligible,
        MQTTPacketQueuePolicy::queuedPacketPublished(packet_published, raw_published));
    const MQTTPacketQueuePolicy::RetryDecision retry =
        MQTTPacketQueuePolicy::retryDecision(
            queue_complete, queued.retry_attempts,
            static_cast<uint32_t>(now_ms));
    if (retry.action == MQTTPacketQueuePolicy::RetryAction::Schedule) {
      queued.retry_attempts = retry.retry_attempts;
      queued.next_retry_ms = retry.next_retry_ms;
      #ifdef MQTT_DIAG_VERBOSE
      if (now_ms - last_retry_schedule_log > 5000UL) {
        unsigned long age_ms = queued.timestamp > 0
            ? MQTTPacketQueuePolicy::elapsedMs(static_cast<uint32_t>(now_ms),
                                               static_cast<uint32_t>(queued.timestamp))
            : 0;
        MQTT_DEBUG_PRINTLN("Retry scheduled: attempt=%u/%u delay=%lu age=%lu q=%u pkt_type=%u packet_ok=%d raw_ok=%d",
          (unsigned)queued.retry_attempts, (unsigned)MQTTPacketQueuePolicy::kMaxQos0RetryAttempts,
          (unsigned long)retry.delay_ms, age_ms, (unsigned)uxQueueMessagesWaiting(_packet_queue_handle),
          (unsigned)queued.packet_copy.getPayloadType(), packet_published ? 1 : 0, raw_published ? 1 : 0);
        last_retry_schedule_log = now_ms;
      }
      #endif
      if (xQueueSend(_packet_queue_handle, &queued, 0) != pdTRUE) {
        MQTT_DEBUG_PRINTLN("Retry requeue failed, dropping packet (attempt=%u)", queued.retry_attempts);
      }
    } else if (retry.action == MQTTPacketQueuePolicy::RetryAction::Drop) {
      // Intentional: QoS0 best-effort packets are dropped silently in normal
      // builds; detailed exhaustion logs are only emitted in verbose mode.
      #ifdef MQTT_DIAG_VERBOSE
      static unsigned long last_retry_drop_log = 0;
      if (now_ms - last_retry_drop_log > 60000UL) {
        unsigned long age_ms = queued.timestamp > 0
            ? MQTTPacketQueuePolicy::elapsedMs(static_cast<uint32_t>(now_ms),
                                               static_cast<uint32_t>(queued.timestamp))
            : 0;
        MQTT_DEBUG_PRINTLN("Packet dropped after retry exhaustion (attempts=%u age=%lu pkt_type=%u packet_ok=%d raw_ok=%d)",
          queued.retry_attempts, age_ms, (unsigned)queued.packet_copy.getPayloadType(),
          packet_published ? 1 : 0, raw_published ? 1 : 0);
        last_retry_drop_log = now_ms;
      }
      #endif
    }

    _queue_count = uxQueueMessagesWaiting(_packet_queue_handle);
    processed++;
  }
  #else
  // Non-ESP32: Use circular buffer
  if (_queue_count == 0) {
    _queue_disconnected_since = 0;
    return;
  }

  bool has_connected_slots = _cached_has_connected_slots;

  if (!has_connected_slots) {
    if (_queue_count > 0) {
      unsigned long now = millis();
      if (now - _last_no_broker_log > NO_BROKER_LOG_INTERVAL) {
        MQTT_DEBUG_PRINTLN("Queue has %d packets but no slots connected", _queue_count);
        _last_no_broker_log = now;
      }
      if (_queue_disconnected_since == 0) {
        _queue_disconnected_since = now;
      } else if (MQTTPacketQueuePolicy::shouldFlushDisconnected(
                     static_cast<uint32_t>(now),
                     static_cast<uint32_t>(_queue_disconnected_since))) {
        while (_queue_count > 0) {
          dequeuePacket();
        }
        MQTT_DEBUG_PRINTLN("Flushed stale packet queue after %lu ms disconnected",
                           now - _queue_disconnected_since);
        _queue_disconnected_since = now;
      }
    }
    return;
  }

  _queue_disconnected_since = 0;
  _last_no_broker_log = 0;

  // Adaptive drain: burst-process when queue has backlog, gentle otherwise
  int processed = 0;
  const MQTTPacketQueuePolicy::DrainBudget drain_budget =
      MQTTPacketQueuePolicy::drainBudget(static_cast<size_t>(_queue_count));
  unsigned long loop_start_time = millis();
  #ifdef MQTT_DIAG_VERBOSE
  static unsigned long last_retry_schedule_log = 0;
  #endif

  while (_queue_count > 0 && processed < drain_budget.max_packets) {
    if (!MQTTPacketQueuePolicy::drainTimeAvailable(
            static_cast<uint32_t>(millis()),
            static_cast<uint32_t>(loop_start_time),
            drain_budget.max_time_ms)) {
      break;
    }

    QueuedPacket& queued = _packet_queue[_queue_head];
    unsigned long now_ms = millis();
    if (!MQTTPacketQueuePolicy::retryReady(
            static_cast<uint32_t>(now_ms),
            static_cast<uint32_t>(queued.next_retry_ms),
            queued.retry_attempts)) {
      break;
    }

    if (!queued.is_tx && queued.has_raw_data && _last_raw_data) {
      memcpy(_last_raw_data, queued.raw_data, queued.raw_len);
      _last_raw_len       = queued.raw_len;
      _last_snr           = queued.snr;
      _last_rssi          = queued.rssi;
      _last_raw_timestamp = millis();
    }

    bool packet_eligible = false;
    bool packet_published = publishPacket(&queued.packet_copy, queued.is_tx,
                                          packet_eligible,
                                          queued.has_raw_data ? queued.raw_data : nullptr,
                                          queued.has_raw_data ? queued.raw_len  : 0,
                                          queued.snr, queued.rssi);
    // No taskYIELD() on non-ESP32 platforms (non-FreeRTOS, cooperative scheduling not needed)

    // Live from prefs so `set mqtt.raw` applies without a bridge restart.
    bool raw_eligible = false;
    bool raw_published = false;
    if (_obs->mqtt_raw_enabled) {
      raw_published = publishRaw(&queued.packet_copy, raw_eligible);
    }

    // Decide intentional completion once across the entire queue item. An
    // ineligible raw path (for example, MeshRank, which does not take raw)
    // must not hide a failed eligible structured publish.
    const bool queue_complete = MQTTPacketFilter::publishComplete(
        packet_eligible || raw_eligible,
        MQTTPacketQueuePolicy::queuedPacketPublished(packet_published, raw_published));
    const MQTTPacketQueuePolicy::RetryDecision retry =
        MQTTPacketQueuePolicy::retryDecision(
            queue_complete, queued.retry_attempts,
            static_cast<uint32_t>(now_ms));
    if (retry.action == MQTTPacketQueuePolicy::RetryAction::Schedule) {
      queued.retry_attempts = retry.retry_attempts;
      queued.next_retry_ms = retry.next_retry_ms;
      #ifdef MQTT_DIAG_VERBOSE
      if (now_ms - last_retry_schedule_log > 5000UL) {
        unsigned long age_ms = queued.timestamp > 0
            ? MQTTPacketQueuePolicy::elapsedMs(static_cast<uint32_t>(now_ms),
                                               static_cast<uint32_t>(queued.timestamp))
            : 0;
        MQTT_DEBUG_PRINTLN("Retry scheduled: attempt=%u/%u delay=%lu age=%lu q=%d pkt_type=%u packet_ok=%d raw_ok=%d",
          (unsigned)queued.retry_attempts, (unsigned)MQTTPacketQueuePolicy::kMaxQos0RetryAttempts,
          (unsigned long)retry.delay_ms, age_ms, _queue_count,
          (unsigned)queued.packet_copy.getPayloadType(), packet_published ? 1 : 0, raw_published ? 1 : 0);
        last_retry_schedule_log = now_ms;
      }
      #endif
      break;  // keep packet at head for delayed retry
    } else if (retry.action == MQTTPacketQueuePolicy::RetryAction::Drop) {
      // Intentional: QoS0 best-effort packets are dropped silently in normal
      // builds; detailed exhaustion logs are only emitted in verbose mode.
      #ifdef MQTT_DIAG_VERBOSE
      static unsigned long last_retry_drop_log = 0;
      if (now_ms - last_retry_drop_log > 60000UL) {
        unsigned long age_ms = queued.timestamp > 0
            ? MQTTPacketQueuePolicy::elapsedMs(static_cast<uint32_t>(now_ms),
                                               static_cast<uint32_t>(queued.timestamp))
            : 0;
        MQTT_DEBUG_PRINTLN("Packet dropped after retry exhaustion (attempts=%u age=%lu pkt_type=%u packet_ok=%d raw_ok=%d)",
          queued.retry_attempts, age_ms, (unsigned)queued.packet_copy.getPayloadType(),
          packet_published ? 1 : 0, raw_published ? 1 : 0);
        last_retry_drop_log = now_ms;
      }
      #endif
    }

    dequeuePacket();
    processed++;
  }
  #endif
}

// ---------------------------------------------------------------------------
// Publishing
// ---------------------------------------------------------------------------

// Which slots will actually take this payload type, resolved in two stages so
// the cheap test runs first: the filter/enabled check costs a bit test, while
// the topic build costs an snprintf. Both are far cheaper than the ~2 KB JSON
// serialisation they gate, so this must complete before a caller builds a
// message — a slot that cannot form a topic (MeshRank raw, or a meshcore
// preset with no IATA set) would otherwise pay for a document nobody receives.
//
// A slot's connection state is deliberately not consulted: a configured but
// disconnected broker is still a target, so the packet stays on the queue for
// the existing bounded retry rather than being dropped as complete.
uint8_t MQTTBridge::eligiblePacketSlots(uint8_t packet_type, MQTTMessageType type) {
  static_assert(RUNTIME_MQTT_SLOTS <= 8, "eligible slot mask must fit in uint8_t");
  // Per-slot filters cover packet traffic only. Status and neighbors are
  // documented as never filtered, so refuse those publication types here
  // rather than silently applying a packet mask if a caller is added later.
  if (!_obs || (type != MSG_PACKETS && type != MSG_RAW)) return 0;

  uint8_t eligible_slots = 0;
  char topic[128];
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; ++i) {
    // Configuration is the gate, not client allocation: a slot whose client has not
    // been created yet (setupSlot() runs only after NTP sync) is still a target, so
    // the packet stays queued for the bounded retry per the note above.
    const bool slot_enabled = _slots[i].enabled;
    // Load once so a live CLI/WebConfig update cannot split this packet's
    // decision across two different masks.
    const uint16_t filter_mask = _obs->mqtt_slot_packet_filter[i];
    if (!MQTTPacketFilter::slotCandidate(slot_enabled, filter_mask, packet_type)) continue;

    const bool topic_supported = buildTopicForSlot(i, type, topic, sizeof(topic));
    if (MQTTPacketFilter::slotEligible(slot_enabled, topic_supported,
                                       filter_mask, packet_type)) {
      eligible_slots |= static_cast<uint8_t>(1u << i);
    }
  }
  return eligible_slots;
}

// Conservative pre-queue gate: the OR of every configured slot's mask. Runs on
// Core 1 in the radio callback, so it must stay cheap — a packet no broker
// wants is rejected before it is copied into the queue at all. `filtered`
// separates "a broker is configured but none wants this type" (worth counting)
// from "no broker configured at all" (the pre-existing silent drop).
bool MQTTBridge::shouldQueuePacketType(uint8_t packet_type, bool& filtered) {
  filtered = false;
  if (!_obs) return false;

  uint16_t masks[RUNTIME_MQTT_SLOTS];
  bool enabled[RUNTIME_MQTT_SLOTS];
  bool any_enabled = false;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; ++i) {
    masks[i] = _obs->mqtt_slot_packet_filter[i];
    // Configured, not allocated — see eligiblePacketSlots(). Gating on the client
    // here would silently drop every packet received before the post-NTP-sync slot
    // setup, which is exactly the window the queue exists to cover.
    enabled[i] = _slots[i].enabled;
    any_enabled = any_enabled || enabled[i];
  }
  if (!any_enabled) return false;

  if (MQTTPacketFilter::allows(
          MQTTPacketFilter::enabledUnion(masks, enabled, RUNTIME_MQTT_SLOTS),
          packet_type)) {
    return true;
  }
  filtered = true;
  return false;
}

bool MQTTBridge::publishStatus() {
  if (!_cached_has_connected_slots) {
    return false;
  }

  refreshOriginFromPrefs();

  // Reuse pre-allocated buffer to avoid heap alloc/free churn under memory pressure.
  // _json_scratch_buffer and _last_raw_data are both Core 0-owned; no mutex needed.
  // Retry a missed scratch allocation slowly, then skip while it stays null.
  retryPublishScratchIfMissing();
  char* json_buffer = _json_scratch_buffer;
  if (json_buffer == nullptr) return false;
  char origin_id[65];
  char timestamp[40];
  char radio_info[64];

  // Status timestamp: UTC with explicit +00:00 offset, same as packet/raw JSON
  // `timestamp` (system clock is UTC — SNTP offset 0; prefs Timezone is separate).
  struct timeval now_tv;
  gettimeofday(&now_tv, nullptr);
  MQTTMessageBuilder::formatIsoTimestampForMqtt(now_tv.tv_sec, now_tv.tv_usec, _timezone, timestamp, sizeof(timestamp));

  float radio_freq = 0, radio_bw = 0;
  uint8_t radio_sf = 0, radio_cr = 0;
  _host->getObserverRadioParams(radio_freq, radio_bw, radio_sf, radio_cr);
  snprintf(radio_info, sizeof(radio_info), "%.6f,%.1f,%d,%d",
           radio_freq, radio_bw, radio_sf, radio_cr);

  strncpy(origin_id, _device_id, sizeof(origin_id) - 1);
  origin_id[sizeof(origin_id) - 1] = '\0';

  char client_version[64];
  getClientVersion(client_version, sizeof(client_version));

  // Collect stats on-demand if sources are available
  int battery_mv = -1;
  int uptime_secs = -1;
  int errors = -1;
  int noise_floor = -999;
  int tx_air_secs = -1;
  int rx_air_secs = -1;
  int recv_errors = -1;
  int packets_sent = -1;
  int packets_received = -1;

  if (_board) battery_mv = _board->getBattMilliVolts();
  if (_ms) uptime_secs = _ms->getMillis() / 1000;
  if (_dispatcher) {
    errors = _dispatcher->getErrFlags();
    tx_air_secs = _dispatcher->getTotalAirTime() / 1000;
    rx_air_secs = _dispatcher->getReceiveAirTime() / 1000;
    packets_sent = (int)(_dispatcher->getNumSentFlood() + _dispatcher->getNumSentDirect());
    packets_received = (int)(_dispatcher->getNumRecvFlood() + _dispatcher->getNumRecvDirect());
  }
  if (_radio) {
    noise_floor = (int16_t)_radio->getNoiseFloor();
    recv_errors = (int)_radio->getPacketsRecvErrors();
  }

  // Internal heap free (for diagnosing repeater hangs from internal heap exhaustion)
  int internal_heap_free = (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  int heap_min = (int)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);

  // The crash fragment sits in the scratch tail past the status JSON, so it costs no stack.
  char* crash_json = json_buffer + STATUS_JSON_BUFFER_SIZE;
  CrashReport::formatJson(crash_json, STATUS_CRASH_FRAGMENT_SIZE);
  bool crash_included = false;

  int len = MQTTMessageBuilder::buildStatusMessage(
    _json_scratch_doc,
    _origin, origin_id, _board_model, _firmware_version, radio_info,
    client_version, "online", timestamp, json_buffer, STATUS_JSON_BUFFER_SIZE,
    battery_mv, uptime_secs, errors, _queue_count, noise_floor,
    tx_air_secs, rx_air_secs, recv_errors, internal_heap_free,
    packets_sent, packets_received,
    _host->isObserverForwarding() ? "on" : "off",
    collectConnHealth(),
    heap_min, cachedResetReason(_board),
    crash_json, &crash_included,
    selfHealCause(), selfHealCount(),
    _host->getObserverRole()
  );

  if (len > 0) {
    bool published = false;
    bool any_slot_wants_status = false;
    char topic[128];
    for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
      if (_slots[i].enabled && _slots[i].client && _slots[i].connected) {
        if (buildTopicForSlot(i, MSG_STATUS, topic, sizeof(topic))) {
          any_slot_wants_status = true;
          bool use_retain = _slots[i].preset ? _slots[i].preset->allow_retain : false;
          if (publishToSlot(i, topic, json_buffer, (size_t)len, use_retain, 1)) {
            published = true;
          }
        }
      }
    }
    if (published && crash_included) CrashReport::notePublished();
    // If no connected slot accepts status topics, treat as success to avoid
    // infinite retry loops
    if (published || !any_slot_wants_status) {
      if (published) MQTT_DEBUG_PRINTLN("Status published");
      return true;
    }
  }

  return false;
}

bool MQTTBridge::publishPacket(mesh::Packet* packet, bool is_tx,
                                bool& has_eligible_target,
                                const uint8_t* raw_data, int raw_len,
                                float snr, float rssi) {
  has_eligible_target = false;
  if (!packet) return false;

  const uint8_t packet_type = packet->getPayloadType();
  const uint8_t eligible_slots = eligiblePacketSlots(packet_type, MSG_PACKETS);
  has_eligible_target = eligible_slots != 0;
  // Filtered out everywhere, or no slot can form a packets topic: intentionally
  // complete, and nothing below (JSON build included) is worth paying for.
  if (!has_eligible_target) return false;

  refreshOriginFromPrefs();

  // Memory pressure check: Skip publishes when there's not enough contiguous
  // heap for the publish itself (JSON buffer + esp-mqtt outbox frame + WiFi TX
  // path). Headroom only — NOT an mbedTLS preflight: persistent clients keep
  // their TLS contexts allocated for the bridge lifetime, so the old ~52 KB
  // "reserve space for reconnect" guard is obsolete post Phase 1. Publish
  // payload is capped at PUBLISH_JSON_BUFFER_SIZE (2 KB); 8 KB is a safe
  // ceiling including esp-mqtt frame overhead and transient TCP buffers.
  #ifdef ESP32
  #if defined(BOARD_HAS_PSRAM)
  static const size_t PUBLISH_SKIP_MAX_ALLOC_THRESHOLD = 16000;
  #else
  static const size_t PUBLISH_SKIP_MAX_ALLOC_THRESHOLD = 8000;
  #endif
  unsigned long now = millis();
  // Re-sample max-alloc at most once per interval and cache the verdict.
  // getMaxAllocHeap() walks the heap free-list, so it must not run per packet.
  // The previous code only advanced _last_memory_check on the healthy path, so
  // under sustained pressure the guard stayed open and it walked the heap on
  // EVERY packet — the opposite of throttling (A15). Caching the verdict keeps
  // the "skip publishes while memory is low" protection but pays for the walk
  // only once per interval; _last_memory_check is now advanced on both paths.
  if (now - _last_memory_check > 5000) {
    _last_memory_check = now;
    size_t max_alloc = ESP.getMaxAllocHeap();
    _memory_pressure = (max_alloc < PUBLISH_SKIP_MAX_ALLOC_THRESHOLD);
    if (_memory_pressure) {
      MQTT_DEBUG_PRINTLN("MQTT: memory pressure, skipping publishes (Max alloc: %d, threshold: %d, skipped: %d)",
                         (int)max_alloc, (int)PUBLISH_SKIP_MAX_ALLOC_THRESHOLD, _skipped_publishes);
    }
  }
  if (_memory_pressure) {
    _skipped_publishes++;
    return false;
  }
  #endif

  // Retry a missed scratch allocation slowly, then count the skip while it stays null.
  retryPublishScratchIfMissing();
  char* active_buffer = _json_scratch_buffer;
  const size_t active_buffer_size = PUBLISH_JSON_BUFFER_SIZE;
  if (active_buffer == nullptr) {
    _skipped_publishes++;
    return false;
  }
  char origin_id[65];

  strncpy(origin_id, _device_id, sizeof(origin_id) - 1);
  origin_id[sizeof(origin_id) - 1] = '\0';

  // Firmware rebroadcast "score" for this packet — only meaningful for RX packets
  // (depends on receive SNR). Recomputed here exactly as Dispatcher::checkRecv() does,
  // via the radio's packetScore(snr, len); NaN signals "omit" (tx, or no radio).
  // buildPacketMessage scales it x1000 to match the integer in the serial RX log.

  // Build packet message using raw radio data if provided
  int len;
  if (raw_data && raw_len > 0) {
    float score = (_radio && !is_tx) ? _radio->packetScore(snr, raw_len) : NAN;
    len = MQTTMessageBuilder::buildPacketJSONFromRaw(
      _json_scratch_doc,
      raw_data, raw_len, packet, is_tx, _origin, origin_id,
      snr, rssi, score, _timezone, active_buffer, active_buffer_size
    );
  } else if (!is_tx && _last_raw_data && _last_raw_len > 0 && (millis() - _last_raw_timestamp) < 1000) {
    float score = _radio ? _radio->packetScore(_last_snr, _last_raw_len) : NAN;
    len = MQTTMessageBuilder::buildPacketJSONFromRaw(
      _json_scratch_doc,
      _last_raw_data, _last_raw_len, packet, is_tx, _origin, origin_id,
      _last_snr, _last_rssi, score, _timezone, active_buffer, active_buffer_size
    );
  } else {
    // Reconstruct wire-format bytes from packet (same as MQTTMessageBuilder::packetToHex).
    // Reached when the queued item carried no captured raw frame, so the "raw" hex field
    // is re-serialized rather than dropped. Guarded on the packet's own length fields
    // as well as the destination, for the reasons in canSerializePacket().
    uint8_t reconstructed[MQTTMessageBuilder::WIRE_SCRATCH_SIZE];
    uint8_t rlen = 0;
    if (MQTTMessageBuilder::canSerializePacket(packet, sizeof(reconstructed))) {
      rlen = packet->writeTo(reconstructed);
    }
    if (rlen > 0) {
      float score = (_radio && !is_tx) ? _radio->packetScore(snr, rlen) : NAN;
      len = MQTTMessageBuilder::buildPacketJSONFromRaw(
        _json_scratch_doc,
        reconstructed, rlen, packet, is_tx, _origin, origin_id,
        snr, rssi, score, _timezone, active_buffer, active_buffer_size
      );
    } else {
      len = MQTTMessageBuilder::buildPacketJSON(
        _json_scratch_doc,
        packet, is_tx, _origin, origin_id, _timezone, active_buffer, active_buffer_size
      );
    }
  }

  if (len > 0) {
    bool published = false;
    char topic[128];
    for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
      // Eligibility already proved this slot's topic builds; rebuilding it is
      // one snprintf, cheaper than carrying a RUNTIME_MQTT_SLOTS x 128 topic
      // cache on the MQTT task's 8 KB stack alongside the JSON buffer.
      if ((eligible_slots & static_cast<uint8_t>(1u << i)) != 0 &&
          _slots[i].enabled && _slots[i].client && _slots[i].connected) {
        if (buildTopicForSlot(i, MSG_PACKETS, topic, sizeof(topic))) {
          if (publishToSlot(i, topic, active_buffer, (size_t)len, false)) {
            published = true;
          }
        }
      }
    }
    return published;
  } else {
    if (packet_type == 4 || packet_type == 9) {
      MQTT_DEBUG_PRINTLN("Failed to build packet JSON for type=%d (len=%d), packet not published", packet_type, len);
    }
  }
  return false;
}

bool MQTTBridge::publishRaw(mesh::Packet* packet, bool& has_eligible_target) {
  has_eligible_target = false;
  if (!packet) return false;

  const uint8_t packet_type = packet->getPayloadType();
  const uint8_t eligible_slots = eligiblePacketSlots(packet_type, MSG_RAW);
  has_eligible_target = eligible_slots != 0;
  // Filtered out everywhere, or no slot has a raw topic (MeshRank does not take
  // raw): intentionally complete, and no JSON is built.
  if (!has_eligible_target) return false;

  refreshOriginFromPrefs();

  // Retry a missed scratch allocation slowly, then count the skip while it stays null.
  retryPublishScratchIfMissing();
  char* active_buffer = _json_scratch_buffer;
  const size_t active_buffer_size = PUBLISH_JSON_BUFFER_SIZE;
  if (active_buffer == nullptr) {
    _skipped_publishes++;
    return false;
  }
  char origin_id[65];

  strncpy(origin_id, _device_id, sizeof(origin_id) - 1);
  origin_id[sizeof(origin_id) - 1] = '\0';

  int len = MQTTMessageBuilder::buildRawJSON(
    _json_scratch_doc,
    packet, _origin, origin_id, _timezone, active_buffer, active_buffer_size
  );

  if (len > 0) {
    bool published = false;
    char topic[128];
    for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
      if ((eligible_slots & static_cast<uint8_t>(1u << i)) != 0 &&
          _slots[i].enabled && _slots[i].client && _slots[i].connected) {
        if (buildTopicForSlot(i, MSG_RAW, topic, sizeof(topic))) {
          if (publishToSlot(i, topic, active_buffer, (size_t)len, false)) {
            published = true;
          }
        }
      }
    }
    return published;
  }
  return false;
}

#if defined(WITH_MQTT_NEIGHBORS)
// ---------------------------------------------------------------------------
// Periodic neighbors publication
// ---------------------------------------------------------------------------

void MQTTBridge::setNeighborsSchedule(NeighborsPhase phase, uint32_t secs_until_next) {
  _neighbors_phase.store((uint8_t)phase, std::memory_order_relaxed);
  _neighbors_secs_until_next.store(secs_until_next, std::memory_order_relaxed);
}

void MQTTBridge::requestPublishNeighbors(const char* json, size_t len, uint8_t slot_mask) {
  if (!json || len == 0) return;
  // Drop a new snapshot while one is still being published (Core 0 clears the
  // flag when done). Acquire pairs with the task loop's release store.
  if (_neighbors_publish_pending.load(std::memory_order_acquire)) return;
  // Allocating here means a stopped bridge must not: a discovery started before the
  // stop can finish after it, and releaseRuntimeBuffers() has already run, so the
  // allocation would be retained with no task left to consume it. isRunning() is the
  // same flag end() guards on.
  if (!isRunning()) return;
  // Allocated on first use so a node with neighbors off never pays the 4 KB.
  // Cross-core safe: the release store below publishes this pointer, and the task
  // loop only reads it after the matching acquire load.
  _neighbors_json_buffer = static_cast<char*>(MQTTRuntimeBufferLifecycle::allocateIfMissing(
      _neighbors_json_buffer, NEIGHBORS_JSON_BUFFER_SIZE, psram_malloc));
  if (!_neighbors_json_buffer) {
    MQTT_DEBUG_PRINTLN("Neighbors buffer unavailable, dropping snapshot");
    return;
  }
  if (len >= NEIGHBORS_JSON_BUFFER_SIZE) {
    len = NEIGHBORS_JSON_BUFFER_SIZE - 1;
  }
  memcpy(_neighbors_json_buffer, json, len);
  _neighbors_json_buffer[len] = '\0';
  _neighbors_publish_len = len;
  _neighbors_publish_slots = slot_mask;
  _neighbors_publish_pending.store(true, std::memory_order_release);
}

bool MQTTBridge::publishNeighbors() {
  if (!_neighbors_json_buffer || _neighbors_publish_len == 0) return false;
  if (!_cached_has_connected_slots) return false;

  refreshOriginFromPrefs();

  bool published = false;
  char topic[128];
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].enabled && _slots[i].client && _slots[i].connected) {
      if (!(_neighbors_publish_slots & (1u << i))) continue;
      // Slots that cannot form a neighbors topic are skipped here.
      if (buildTopicForSlot(i, MSG_NEIGHBORS, topic, sizeof(topic))) {
        // Neighbor snapshots are periodically refreshed. Publish synchronously
        // at QoS 0 to avoid the QoS 1 outbox, retaining where the broker allows.
        bool use_retain = _slots[i].preset ? _slots[i].preset->allow_retain : false;
        if (publishToSlot(i, topic, _neighbors_json_buffer, _neighbors_publish_len, use_retain, 0)) {
          published = true;
          MQTT_DEBUG_PRINTLN("MQTT%d neighbors published", i + 1);
        }
      }
    }
  }
  return published;
}
#endif  // WITH_MQTT_NEIGHBORS

#if defined(WITH_REPEATER_POLL)
// ---------------------------------------------------------------------------
// CoreScope control session and claim publication
// ---------------------------------------------------------------------------

#if defined(MQTT_DEBUG)
  #define POLL_BRIDGE_LOG(F, ...) do { if (Serial.availableForWrite() > 0) { Serial.printf("POLL: " F "\n", ##__VA_ARGS__); } } while (0)
#else
  #define POLL_BRIDGE_LOG(...) do {} while (0)
#endif

// A session stuck in DNS past its budget is abandoned, not waited on.
static const uint32_t POLL_SESSION_GRACE_MS = 3000;
// Preconditions that never come true end the request with started = false.
static const uint32_t POLL_CONTROL_WAIT_MS = 120000;
// mbedTLS runs the handshake on the calling task. Arduino's loopTask does
// HTTPS in 8 KB; the extra 2 KB covers the session's own frames.
static const uint32_t POLL_SESSION_STACK = 10240;

enum PollSessionState : uint8_t { POLL_SESSION_RUNNING = 0, POLL_SESSION_DONE, POLL_SESSION_ORPHANED };

struct MQTTPollSession {
  mesh_poll::ControlRequest req;
  mesh_poll::ControlResult res;
  std::atomic<uint8_t> state;   // PollSessionState
  std::atomic<bool> abort;
  bool tls_ready;
  uint32_t stack_free;
};

static void freePollSession(MQTTPollSession* s) {
  // Request and result both may hold private keys.
  volatile uint8_t* p = reinterpret_cast<volatile uint8_t*>(s);
  for (size_t i = 0; i < sizeof(*s); i++) p[i] = 0;
  psram_free(s);
}

static void pollSessionTask(void* arg) {
  MQTTPollSession* s = static_cast<MQTTPollSession*>(arg);
  mesh_poll::ControlEnv env;
  env.abort = &s->abort;
  env.tls_bundle_ready = s->tls_ready;
  mesh_poll::runControlSession(s->req, s->res, env);
  memset(s->req.reg_body, 0, sizeof(s->req.reg_body));
  s->stack_free = (uint32_t)uxTaskGetStackHighWaterMark(nullptr);
  uint8_t expected = POLL_SESSION_RUNNING;
  if (!s->state.compare_exchange_strong(expected, POLL_SESSION_DONE, std::memory_order_acq_rel)) {
    // The bridge stopped or gave up on this session; nobody else frees it.
    freePollSession(s);
  }
  if (s_poll_tls_alive.exchange(false, std::memory_order_acq_rel)) {
    POLL_BRIDGE_LOG("control TLS guard released");
  }
  s_poll_session_alive.store(false, std::memory_order_release);
  vTaskDelete(nullptr);
}

bool MQTTBridge::requestPollControl(const mesh_poll::ControlRequest& req) {
  if (_poll_ctl_state.load(std::memory_order_acquire) != mesh_poll::CONTROL_IDLE) return false;
  // Same rule as requestPublishNeighbors: a stopped bridge must not allocate.
  if (!isRunning()) return false;
  _poll_ctl_box = static_cast<PollControlBox*>(MQTTRuntimeBufferLifecycle::allocateIfMissing(
      _poll_ctl_box, sizeof(PollControlBox), psram_malloc));
  if (!_poll_ctl_box) return false;
  memcpy(&_poll_ctl_box->req, &req, sizeof(req));
  _poll_ctl_box->req.url[sizeof(_poll_ctl_box->req.url) - 1] = '\0';
  _poll_ctl_state.store(mesh_poll::CONTROL_REQUESTED, std::memory_order_release);
  _poll_used.store(true, std::memory_order_release);
  return true;
}

bool MQTTBridge::takePollControlResult(mesh_poll::ControlResult& out) {
  if (_poll_ctl_state.load(std::memory_order_acquire) != mesh_poll::CONTROL_DONE) return false;
  memcpy(&out, &_poll_ctl_box->res, sizeof(out));
  mesh_poll::wipeControlResult(_poll_ctl_box->res);
  _poll_ctl_state.store(mesh_poll::CONTROL_IDLE, std::memory_order_release);
  return true;
}

static bool pollNormalizedHost(const char* broker, char* out, size_t cap) {
  const char* start = nullptr;
  size_t len = 0;
  if (!broker || !out || cap == 0) return false;
  if (!mqttBrokerHostSpan(broker, &start, &len) || len + 1 > cap) return false;
  memcpy(out, start, len);
  out[len] = '\0';
  return true;
}

void MQTTBridge::publishPollSlotBroker(int index) {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return;
  const MQTTSlot& slot = _slots[index];
  const char* broker = slot.preset ? slot.preset->server_url : slot.host;
  PollSlotBroker next;
  next.enabled = slot.enabled;
  next.broker[0] = '\0';
  if (broker) {
    strncpy(next.broker, broker, sizeof(next.broker) - 1);
    next.broker[sizeof(next.broker) - 1] = '\0';
  }
  next.generation = 0;
  _poll_slot_seq.fetch_add(1, std::memory_order_acq_rel);
#ifdef ESP_PLATFORM
  portENTER_CRITICAL(&_poll_slot_mux);
#endif
  next.generation = _poll_slot_broker[index].generation + 1;
  _poll_slot_broker[index] = next;
#ifdef ESP_PLATFORM
  portEXIT_CRITICAL(&_poll_slot_mux);
#endif
  _poll_slot_seq.fetch_add(1, std::memory_order_acq_rel);
}

bool MQTTBridge::copyPollSlotBrokers(PollSlotBroker* out) const {
  for (int attempt = 0; attempt < 8; attempt++) {
    const uint32_t seq = _poll_slot_seq.load(std::memory_order_acquire);
    if (seq & 1u) {
#ifdef ESP_PLATFORM
      taskYIELD();
#endif
      continue;
    }
#ifdef ESP_PLATFORM
    portENTER_CRITICAL(&_poll_slot_mux);
#endif
    memcpy(out, _poll_slot_broker, sizeof(_poll_slot_broker));
#ifdef ESP_PLATFORM
    portEXIT_CRITICAL(&_poll_slot_mux);
#endif
    if (_poll_slot_seq.load(std::memory_order_acquire) == seq) return true;
  }
  return false;
}

bool MQTTBridge::queuePollPublish(PollPublishBox& box, const char* json, size_t len, size_t cap,
                                  uint8_t slot, uint8_t type, bool automatic, const char* host,
                                  uint32_t generation, uint32_t session) {
  // A cut publication would be invalid JSON, so an oversized one is refused whole.
  if (!json || len == 0 || len > cap) return false;
  if (slot < 1 || slot > RUNTIME_MQTT_SLOTS) return false;
  const uint8_t busy = box.state.load(std::memory_order_acquire);
  if (busy == mesh_poll::CLAIM_PENDING || busy == mesh_poll::CLAIM_SENDING) return false;
  if (!isRunning()) return false;
  box.buf = static_cast<char*>(MQTTRuntimeBufferLifecycle::allocateIfMissing(
      box.buf, cap + 1, psram_malloc));
  if (!box.buf) return false;
  memcpy(box.buf, json, len);
  box.buf[len] = '\0';
  box.len = len;
  box.slot = slot;
  box.type = type;
  box.automatic = automatic;
  box.generation = automatic ? generation : 0;
  box.host[0] = '\0';
  if (automatic && host) {
    strncpy(box.host, host, sizeof(box.host) - 1);
    box.host[sizeof(box.host) - 1] = '\0';
  }
  box.session = session;
  box.state.store(mesh_poll::CLAIM_PENDING, std::memory_order_release);
  _poll_used.store(true, std::memory_order_release);
  return true;
}

uint8_t MQTTBridge::takePollPublishResult(PollPublishBox& box) {
  uint8_t s = box.state.load(std::memory_order_acquire);
  if (s == mesh_poll::CLAIM_SENDING) return mesh_poll::CLAIM_PENDING;
  if (s != mesh_poll::CLAIM_PUBLISHED && s != mesh_poll::CLAIM_FAILED && s != mesh_poll::CLAIM_WRONG_HOST) return s;
  // The MQTT task writes only while PENDING, so this cannot lose a newer answer.
  box.state.store(mesh_poll::CLAIM_NONE, std::memory_order_release);
  return s;
}

// MQTT task. An automatic slot must still name the broker it was matched to.
MQTTBridge::PollSendResult MQTTBridge::sendPollPublish(PollPublishBox& box) {
  const int i = (int)box.slot - 1;
  if (i < 0 || i >= RUNTIME_MQTT_SLOTS) return PollSendResult::Failed;
  if (box.automatic) {
    char current[kMQTTPollHostSize];
    current[0] = '\0';
    const char* broker = _slots[i].preset ? _slots[i].preset->server_url : _slots[i].host;
    if (!pollNormalizedHost(broker, current, sizeof(current))) current[0] = '\0';
    uint32_t gen = 0;
#ifdef ESP_PLATFORM
    portENTER_CRITICAL(&_poll_slot_mux);
#endif
    gen = _poll_slot_broker[i].generation;
#ifdef ESP_PLATFORM
    portEXIT_CRITICAL(&_poll_slot_mux);
#endif
    if (mesh_poll::authorizePublish(false, box.generation, gen, box.host, current) != mesh_poll::PUBLISH_SEND) {
      return PollSendResult::WrongHost;
    }
  }
  if (!_slots[i].enabled || !_slots[i].client || !_slots[i].connected) return PollSendResult::Failed;
  char topic[128];
  // The router refuses the polling topics on presets that do not take them.
  if (!buildTopicForSlot(i, static_cast<MQTTMessageType>(box.type), topic, sizeof(topic))) {
    return PollSendResult::Failed;
  }
  // The observer/polling-key binding is retained so an analyzer that subscribes later still finds it.
  const bool retained = box.type == MSG_POLLKEY;
  if (retained) {
    // A custom template without {type} would leave the binding as the retained message of the status topic.
    char status[128];
    if (buildTopicForSlot(i, MSG_STATUS, status, sizeof(status)) && strcmp(status, topic) == 0) {
      return PollSendResult::SharedTopic;
    }
  }
  if (box.session != 0 && __atomic_load_n(&_slots[i].connect_count, __ATOMIC_ACQUIRE) != box.session) {
    return PollSendResult::OtherSession;
  }
  if (!publishToSlot(i, topic, box.buf, box.len, retained, 1)) return PollSendResult::Failed;
  return PollSendResult::Published;
}

void MQTTBridge::releasePollPublish(PollPublishBox& box) {
  box.buf = static_cast<char*>(MQTTRuntimeBufferLifecycle::release(box.buf, psram_free));
  box.len = 0;
  box.automatic = false;
  box.host[0] = '\0';
  box.generation = 0;
  box.state.store(mesh_poll::CLAIM_NONE, std::memory_order_release);
}

bool MQTTBridge::requestPublishPollClaim(const char* json, size_t len, uint8_t slot, bool automatic,
                                         const char* host, uint32_t generation) {
  return queuePollPublish(_poll_claim, json, len, mesh_poll::kClaimJsonMax, slot, MSG_POLLING, automatic,
                          host, generation);
}

uint8_t MQTTBridge::takePollClaimResult() {
  return takePollPublishResult(_poll_claim);
}

void MQTTBridge::servicePollClaim() {
  if (_poll_claim.state.load(std::memory_order_acquire) != mesh_poll::CLAIM_PENDING) return;
  const PollSendResult r = sendPollPublish(_poll_claim);
  if (r == PollSendResult::Published) {
    POLL_BRIDGE_LOG("claim queued on MQTT%d (%u bytes)", _poll_claim.slot, (unsigned)_poll_claim.len);
  } else if (r == PollSendResult::WrongHost) {
    POLL_BRIDGE_LOG("claim refused: MQTT%d broker changed", _poll_claim.slot);
  } else {
    POLL_BRIDGE_LOG("claim not published on MQTT%d", _poll_claim.slot);
  }
  const uint8_t state = r == PollSendResult::Published ? (uint8_t)mesh_poll::CLAIM_PUBLISHED
                        : r == PollSendResult::WrongHost ? (uint8_t)mesh_poll::CLAIM_WRONG_HOST
                                                         : (uint8_t)mesh_poll::CLAIM_FAILED;
  _poll_claim.state.store(state, std::memory_order_release);
}

bool MQTTBridge::requestPublishPollReading(const char* json, size_t len, uint8_t slot, uint8_t kind,
                                           bool automatic, const char* host, uint32_t generation,
                                           uint32_t session) {
  const int type = mqttPollReadingPublication(kind);
  if (type < 0) return false;
  return queuePollPublish(_poll_reading, json, len, kMQTTPollReadingJsonMax, slot, (uint8_t)type, automatic,
                          host, generation, session);
}

uint8_t MQTTBridge::takePollReadingResult() {
  return takePollPublishResult(_poll_reading);
}

bool MQTTBridge::cancelPollReading() {
  uint8_t expected = mesh_poll::CLAIM_PENDING;
  if (_poll_reading.state.compare_exchange_strong(expected, mesh_poll::CLAIM_FAILED, std::memory_order_acq_rel)) {
    POLL_BRIDGE_LOG("queued reading dropped");
    return true;
  }
  return expected != mesh_poll::CLAIM_SENDING;
}

uint32_t MQTTBridge::pollSlotSession(uint8_t slot) const {
  if (slot < 1 || slot > RUNTIME_MQTT_SLOTS) return 0;
  return __atomic_load_n(&_slots[slot - 1].connect_count, __ATOMIC_ACQUIRE);
}

void MQTTBridge::servicePollReading() {
  // Taking the box first means a cancel from the mesh loop either lands before this or not at all.
  uint8_t expected = mesh_poll::CLAIM_PENDING;
  if (!_poll_reading.state.compare_exchange_strong(expected, mesh_poll::CLAIM_SENDING, std::memory_order_acq_rel)) return;
  const PollSendResult r = sendPollPublish(_poll_reading);
  if (r == PollSendResult::Published) {
    POLL_BRIDGE_LOG("reading queued on MQTT%d (%u bytes)", _poll_reading.slot, (unsigned)_poll_reading.len);
  } else if (r == PollSendResult::WrongHost) {
    POLL_BRIDGE_LOG("reading refused: MQTT%d broker changed", _poll_reading.slot);
  } else if (r == PollSendResult::OtherSession) {
    POLL_BRIDGE_LOG("reading held: MQTT%d reconnected since it was filed", _poll_reading.slot);
  } else if (r == PollSendResult::SharedTopic) {
    POLL_BRIDGE_LOG("polling key not retained: MQTT%d topic has no {type}", _poll_reading.slot);
  } else {
    POLL_BRIDGE_LOG("reading not published on MQTT%d", _poll_reading.slot);
  }
  // Nothing can retain the binding on a shared topic, so it counts as done rather than failing forever.
  const uint8_t state = r == PollSendResult::Published || r == PollSendResult::SharedTopic ? (uint8_t)mesh_poll::CLAIM_PUBLISHED
                        : r == PollSendResult::WrongHost ? (uint8_t)mesh_poll::CLAIM_WRONG_HOST
                                                         : (uint8_t)mesh_poll::CLAIM_FAILED;
  _poll_reading.state.store(state, std::memory_order_release);
}

// Mesh loop. Matches the broker snapshot, not the live slot fields.
uint8_t MQTTBridge::findPollSlotForHosts(const char hosts[][64], uint8_t count, char* matched_host,
                                         uint32_t* matched_gen) {
  if (matched_host) matched_host[0] = '\0';
  if (matched_gen) *matched_gen = 0;
  if (!_obs) return 0;
  static_assert(RUNTIME_MQTT_SLOTS <= MQTT_PREFS_SLOT_COUNT, "slot prefs must cover every runtime slot");
  static_assert(kMQTTPollHostSize == 64, "matched host is copied into a 64-byte buffer");
  PollSlotBroker view[RUNTIME_MQTT_SLOTS];
  if (!copyPollSlotBrokers(view)) return 0;
  MQTTPollSlotHost slots[RUNTIME_MQTT_SLOTS];
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    slots[i].enabled = view[i].enabled;
    slots[i].broker = view[i].broker;
  }
  const uint8_t slot = mqttPollSlotForHosts(hosts, count, slots, RUNTIME_MQTT_SLOTS);
  if (slot == 0) return 0;
  if (matched_gen) *matched_gen = view[slot - 1].generation;
  if (matched_host && !pollNormalizedHost(view[slot - 1].broker, matched_host, kMQTTPollHostSize)) {
    if (matched_gen) *matched_gen = 0;
    return 0;
  }
  return slot;
}

void MQTTBridge::finishPollControl(bool started, uint8_t timed_out_want, uint8_t not_started) {
  memset(_poll_ctl_box->req.reg_body, 0, sizeof(_poll_ctl_box->req.reg_body));
  mesh_poll::ControlResult& r = _poll_ctl_box->res;
  memset(&r, 0, sizeof(r));
  r.started = started;
  r.not_started = started ? 0 : not_started;
  r.finished_at = (uint32_t)time(nullptr);
  mesh_poll::policyDefaults(r.policy);
  // Without an encrypted mode known to the loop the session sent no key request to time out.
  const uint8_t key_wants = mesh_poll::WANT_REGISTER | mesh_poll::WANT_SHARED_KEY;
  if (!mesh_poll::keyExchangeAllowed(_poll_ctl_box->req.mode) && (timed_out_want & key_wants)) {
    r.keys_skipped = true;
    timed_out_want &= (uint8_t)~key_wants;
  }
  if (timed_out_want & mesh_poll::WANT_OWNERS) r.owners_status = mesh_poll::CTL_ERR_TIMEOUT;
  if (timed_out_want & mesh_poll::WANT_POLICY) r.policy_status = mesh_poll::CTL_ERR_TIMEOUT;
  if (timed_out_want & mesh_poll::WANT_REGISTER) r.reg_status = mesh_poll::CTL_ERR_TIMEOUT;
  if (timed_out_want & mesh_poll::WANT_SHARED_KEY) r.shared_status = mesh_poll::CTL_ERR_TIMEOUT;
  _poll_ctl_state.store(mesh_poll::CONTROL_DONE, std::memory_order_release);
}

// The configured transport; a custom slot's broker_uri is built only at its first setup.
bool MQTTBridge::slotConfiguredTls(const MQTTSlot& s) {
  if (s.preset) return s.preset->server_url && mqttTransportIsEncrypted(mqttTransportFromUri(s.preset->server_url));
  if (s.broker_uri[0]) return mqttTransportIsEncrypted(mqttTransportFromUri(s.broker_uri));
  if (strstr(s.host, "://")) return mqttTransportIsEncrypted(mqttTransportFromUri(s.host));
  return s.port == 8883 || s.port == 443;
}

uint8_t MQTTBridge::tlsSlotsInUse(uint8_t* starting) const {
  uint8_t n = 0;
  *starting = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    const MQTTSlot& s = _slots[i];
    // Same two positions activatedSlotCountExcluding() counts.
    const bool resources = s.client != nullptr &&
        (clientStateIsLive(s.client_state) || s.client_state == ClientState::Quarantined);
    const bool held = (s.enabled && s.initial_connect_done) || resources;
    // A retained client keeps the transport it started with, whatever the slot is set to now.
    const bool tls = slotConfiguredTls(s) ||
        (resources && mqttTransportIsEncrypted(s.applied_config.transport));
    if (!tls) continue;
    if (held) n++;
    else if (s.enabled && canActivateSlot(i) && isSlotReady(i)) (*starting)++;
  }
  return n;
}

void MQTTBridge::servicePollControl() {
  const uint32_t now = millis();

  if (_poll_session) {
    MQTTPollSession* s = _poll_session;
    bool done = s->state.load(std::memory_order_acquire) == POLL_SESSION_DONE;
    if (!done && (uint32_t)(now - _poll_session_started_ms) >=
                     mesh_poll::kControlBudgetMs + POLL_SESSION_GRACE_MS) {
      s->abort.store(true, std::memory_order_release);
      // Read before the swap: once orphaned, the task may free its copy at any moment.
      uint8_t want = s->req.want;
      if (s->req.reg_body_len == 0) want &= (uint8_t)~mesh_poll::WANT_REGISTER;
      uint8_t expected = POLL_SESSION_RUNNING;
      if (s->state.compare_exchange_strong(expected, POLL_SESSION_ORPHANED,
                                           std::memory_order_acq_rel)) {
        // The task frees its copy when it gets out; report what was asked as timed out.
        POLL_BRIDGE_LOG("control session overran its budget, abandoned");
        _poll_session = nullptr;
        finishPollControl(true, want);
      } else {
        done = true;
      }
    }
    if (done) {
      memcpy(&_poll_ctl_box->res, &s->res, sizeof(s->res));
      _poll_ctl_box->res.finished_at = (uint32_t)time(nullptr);
      POLL_BRIDGE_LOG("control session task exited, stack free %u of %u",
                      (unsigned)s->stack_free, (unsigned)POLL_SESSION_STACK);
      freePollSession(s);
      _poll_session = nullptr;
      _poll_ctl_state.store(mesh_poll::CONTROL_DONE, std::memory_order_release);
    }
  }

  if (_poll_session) return;
  if (_poll_ctl_state.load(std::memory_order_acquire) != mesh_poll::CONTROL_REQUESTED) {
    _poll_ctl_seen_ms = 0;
    return;
  }
  if (_poll_ctl_seen_ms == 0) _poll_ctl_seen_ms = now ? now : 1;

  // Filed before the poll settings changed: retire it now instead of letting it wait out the guards.
  if (_poll_ctl_box->req.epoch != mesh_poll::controlEpoch()) {
    POLL_BRIDGE_LOG("control session not started: poll settings changed");
    _poll_ctl_seen_ms = 0;
    finishPollControl(false);
    return;
  }

  const bool tls = strncasecmp(_poll_ctl_box->req.url, "https://", 8) == 0;
#if !defined(BOARD_HAS_PSRAM)
  // Measured on a Heltec V3: beside two TLS slots the handshake left 2-5 KB of heap
  // and cost packet uploads. That will not clear by waiting, so refuse at once.
  uint8_t tls_starting = 0;
  if (tls) {
    const uint8_t in_use = tlsSlotsInUse(&tls_starting);
    if (in_use > mesh_poll::kNoPsramTlsSlotsForHttps) {
      POLL_BRIDGE_LOG("control session not started: %u TLS broker slots in use (no PSRAM, max %u)",
                      (unsigned)in_use, (unsigned)mesh_poll::kNoPsramTlsSlotsForHttps);
      _poll_ctl_seen_ms = 0;
      finishPollControl(false, 0, mesh_poll::NOT_STARTED_TLS_SLOTS);
      return;
    }
  }
#endif
  const char* wait = nullptr;
  if (!_network->isConnected()) {
    wait = "link down";
  } else if (!_ntp_synced) {
    wait = "clock not synced";
  } else if (s_poll_session_alive.load(std::memory_order_acquire)) {
    wait = "previous session still exiting";
#if !defined(BOARD_HAS_PSRAM)
  } else if (tls_starting != 0) {
    // Slots start one per pass after NTP: count them once they hold their positions.
    wait = "TLS broker slot still starting";
#endif
  } else if (tls && (!MQTTConnectionPolicy::bounceHandshakeAllowed(
                         false, now, static_cast<uint32_t>(_last_slot_reconnect_ms)) ||
                     _bounce_waiting_mask != 0)) {
    // Same test a token-renewal bounce makes before it opens a handshake.
    wait = "handshake guard busy";
  }
  if (wait) {
    if ((uint32_t)(now - _poll_ctl_seen_ms) >= POLL_CONTROL_WAIT_MS) {
      POLL_BRIDGE_LOG("control session not started: %s", wait);
      _poll_ctl_seen_ms = 0;
#if !defined(BOARD_HAS_PSRAM)
      finishPollControl(false, 0, tls_starting != 0 ? mesh_poll::NOT_STARTED_TLS_SLOTS : mesh_poll::NOT_STARTED_WAIT);
#else
      finishPollControl(false);
#endif
    }
    return;
  }

  MQTTPollSession* s = static_cast<MQTTPollSession*>(psram_calloc(1, sizeof(MQTTPollSession)));
  if (!s) {
    POLL_BRIDGE_LOG("control session not started: no memory");
    _poll_ctl_seen_ms = 0;
    finishPollControl(false);
    return;
  }
  new (&s->state) std::atomic<uint8_t>(POLL_SESSION_RUNNING);
  new (&s->abort) std::atomic<bool>(false);
  memcpy(&s->req, &_poll_ctl_box->req, sizeof(s->req));
  memset(_poll_ctl_box->req.reg_body, 0, sizeof(_poll_ctl_box->req.reg_body));

  if (tls) {
#if ESP_IDF_VERSION_MAJOR < 5
    // Loaded once for every TLS user, exactly as setupSlot() does; a reload
    // would free the table under a slot's handshake.
    if (!s_ca_bundle_loaded && rootca_crt_bundle_start != nullptr &&
        rootca_crt_bundle_end != nullptr && rootca_crt_bundle_end > rootca_crt_bundle_start) {
      arduino_esp_crt_bundle_set(rootca_crt_bundle_start);
      s_ca_bundle_loaded = true;
    }
    s->tls_ready = s_ca_bundle_loaded;
#else
    s->tls_ready = false;
#endif
    // Arm the cross-slot guard the way a renewal bounce does.
    _last_slot_reconnect_ms = now;
    _guard_armed_by_slot = -1;
    s_poll_tls_alive.store(true, std::memory_order_release);
    POLL_BRIDGE_LOG("control TLS guard acquired");
  }

  s_poll_session_alive.store(true, std::memory_order_release);
  _poll_ctl_state.store(mesh_poll::CONTROL_RUNNING, std::memory_order_release);
  TaskHandle_t handle = nullptr;
  // Idle priority: a multi-second TLS step then time-slices with IDLE0, which
  // feeds the task watchdog, and yields to every MQTT task.
  if (xTaskCreatePinnedToCore(pollSessionTask, "PollCtl", POLL_SESSION_STACK, s,
                              tskIDLE_PRIORITY, &handle, MQTT_TASK_CORE) != pdPASS) {
    s_poll_tls_alive.store(false, std::memory_order_release);
    s_poll_session_alive.store(false, std::memory_order_release);
    freePollSession(s);
    POLL_BRIDGE_LOG("control session not started: task create failed");
    _poll_ctl_seen_ms = 0;
    finishPollControl(false);
    return;
  }
  _poll_session = s;
  _poll_session_started_ms = now;
  _poll_ctl_seen_ms = 0;
}

void MQTTBridge::stopPollControl() {
  MQTTPollSession* s = _poll_session;
  if (!s) return;
  _poll_session = nullptr;
  s->abort.store(true, std::memory_order_release);
  // The abort is seen within a read poll; DNS, connect and a TLS handshake step are not interruptible.
  for (int i = 0; i < 100 && s->state.load(std::memory_order_acquire) != POLL_SESSION_DONE; i++) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  uint8_t expected = POLL_SESSION_RUNNING;
  if (!s->state.compare_exchange_strong(expected, POLL_SESSION_ORPHANED,
                                        std::memory_order_acq_rel)) {
    freePollSession(s);   // it finished
  }
}

#if defined(POLL_TEST_CONTROL_CLI)
MQTTBridge* MQTTBridge::pollBenchInstance() {
  MQTTBridge* b = s_mqtt_bridge_instance;
  return (b && b->_initialized) ? b : nullptr;
}
#endif
#endif  // WITH_REPEATER_POLL

// ---------------------------------------------------------------------------
// Queue management
// ---------------------------------------------------------------------------

void MQTTBridge::queuePacket(mesh::Packet* packet, bool is_tx) {
  #ifdef ESP_PLATFORM
  // Use FreeRTOS queue for thread-safe operation
  if (_packet_queue_handle == nullptr) {
    return;
  }

  QueuedPacket queued;
  memset(&queued, 0, sizeof(QueuedPacket));

  queued.packet_copy = *packet;  // full value copy — safe from Dispatcher free
  queued.timestamp = millis();
  queued.is_tx = is_tx;
  queued.snr = 0.0f;
  queued.rssi = 0.0f;

  // Consume staged raw data (written by storeRawRadioData() on Core 1, same call sequence).
  // No mutex needed — both sites run on Core 1 before xQueueSend() crosses the core boundary.
  if (!is_tx && _staged_raw_valid) {
    if (_staged_raw_len <= (int)sizeof(queued.raw_data)) {
      memcpy(queued.raw_data, _staged_raw, _staged_raw_len);
      queued.raw_len    = (uint8_t)_staged_raw_len;
      queued.has_raw_data = true;
    }
    queued.snr          = _staged_snr;
    queued.rssi         = _staged_rssi;
    _staged_raw_valid   = false;  // consumed; cleared before xQueueSend
  } else if (is_tx) {
    // For TX packets, snapshot the exact serialized wire bytes at enqueue time so
    // publishPacket() can use the direct raw-data path (not reconstruction fallback).
    uint8_t tx_len = packet->writeTo(queued.raw_data);
    if (tx_len > 0) {
      queued.raw_len = tx_len;
      queued.has_raw_data = true;
    }
  }

  // Try to send to queue (non-blocking)
  if (xQueueSend(_packet_queue_handle, &queued, 0) != pdTRUE) {
    const MQTTPacketQueuePolicy::EnqueueAction action =
        MQTTPacketQueuePolicy::enqueueAction(
            static_cast<size_t>(uxQueueMessagesWaiting(_packet_queue_handle)),
            static_cast<size_t>(MAX_QUEUE_SIZE));
    QueuedPacket oldest;
    if (action == MQTTPacketQueuePolicy::EnqueueAction::EvictOldestThenEnqueue &&
        xQueueReceive(_packet_queue_handle, &oldest, 0) == pdTRUE) {
      MQTT_DEBUG_PRINTLN("Queue full, dropping oldest packet reference");
    } else if (action == MQTTPacketQueuePolicy::EnqueueAction::Reject) {
      MQTT_DEBUG_PRINTLN("Queue has no capacity");
      return;
    } else if (action == MQTTPacketQueuePolicy::EnqueueAction::EvictOldestThenEnqueue) {
      MQTT_DEBUG_PRINTLN("Queue full and cannot remove oldest packet");
      return;
    }
    // If the consumer made room after the failed send, retry without evicting.
    if (xQueueSend(_packet_queue_handle, &queued, 0) != pdTRUE) {
      MQTT_DEBUG_PRINTLN("Failed to queue packet after overflow handling");
      return;
    }
  }

  UBaseType_t queue_messages = uxQueueMessagesWaiting(_packet_queue_handle);
  _queue_count = queue_messages;
  #else
  // Non-ESP32: Use circular buffer
  const MQTTPacketQueuePolicy::EnqueueAction action =
      MQTTPacketQueuePolicy::enqueueAction(
          static_cast<size_t>(_queue_count), static_cast<size_t>(MAX_QUEUE_SIZE));
  if (action == MQTTPacketQueuePolicy::EnqueueAction::EvictOldestThenEnqueue) {
    MQTT_DEBUG_PRINTLN("Queue full, dropping oldest packet (queue size: %d)", _queue_count);
    dequeuePacket();
  } else if (action == MQTTPacketQueuePolicy::EnqueueAction::Reject) {
    return;
  }

  QueuedPacket& queued = _packet_queue[_queue_tail];
  memset(&queued, 0, sizeof(QueuedPacket));

  queued.packet_copy = *packet;  // full value copy — safe from Dispatcher free
  queued.timestamp = millis();
  queued.is_tx = is_tx;
  queued.snr = 0.0f;
  queued.rssi = 0.0f;

  if (!is_tx && _staged_raw_valid) {
    if (_staged_raw_len <= (int)sizeof(queued.raw_data)) {
      memcpy(queued.raw_data, _staged_raw, _staged_raw_len);
      queued.raw_len    = (uint8_t)_staged_raw_len;
      queued.has_raw_data = true;
    }
    queued.snr          = _staged_snr;
    queued.rssi         = _staged_rssi;
    _staged_raw_valid   = false;
  } else if (is_tx) {
    // Mirror ESP32 path: persist serialized TX bytes directly in queue entry.
    uint8_t tx_len = packet->writeTo(queued.raw_data);
    if (tx_len > 0) {
      queued.raw_len = tx_len;
      queued.has_raw_data = true;
    }
  }

  _queue_tail = (_queue_tail + 1) % MAX_QUEUE_SIZE;
  _queue_count++;
  #endif
}

void MQTTBridge::dequeuePacket() {
  #ifdef ESP_PLATFORM
  // On ESP32, dequeuePacket() is not used - we use FreeRTOS queue operations directly
  return;
  #else
  if (_queue_count == 0) return;

  QueuedPacket& dequeued = _packet_queue[_queue_head];
  memset(&dequeued, 0, sizeof(QueuedPacket));
  dequeued.has_raw_data = false;

  _queue_head = (_queue_head + 1) % MAX_QUEUE_SIZE;
  _queue_count--;
  #endif
}

// ---------------------------------------------------------------------------
// Raw radio data storage
// ---------------------------------------------------------------------------

void MQTTBridge::storeRawRadioData(const uint8_t* raw_data, int len, float snr, float rssi) {
  // Writes into the Core 1-only staging area. No mutex needed: this function and
  // queuePacket() are both called from Core 1 in guaranteed sequence for each packet.
  if (len > 0 && len <= (int)LAST_RAW_DATA_SIZE) {
    memcpy(_staged_raw, raw_data, len);
    _staged_raw_len   = len;
    _staged_snr       = snr;
    _staged_rssi      = rssi;
    _staged_raw_valid = true;
    MQTT_DEBUG_PRINTLN("Stored raw radio data: %d bytes, SNR=%.1f, RSSI=%.1f", len, snr, rssi);
  }
}

// ---------------------------------------------------------------------------
// NTP time sync
// ---------------------------------------------------------------------------

// One validated probe per server limits the time spent on an hourly refresh.
void MQTTBridge::refreshNTP() {
  syncTimeWithNTP(/*force=*/true, /*primary_only=*/false, /*attempts_per_server=*/1);
}

// One validated NTP exchange with one named server, on a fresh ephemeral socket.
//
// Replaces NTPClient, which accepted any datagram that arrived on its fixed
// local port 1337 as time — no length, mode, stratum, leap or request/response
// check — and fed it straight into the system clock, the RTC and JWT issuance
// (F07). Everything that makes a reply trustworthy is checked here or in
// NtpValidation; a rejected reply leaves the clock alone and the loop keeps
// listening until the deadline, so an early bogus datagram cannot cancel the
// real answer.
//
// Returns false with *why set to a short reason for the diagnostic. The socket
// is opened and closed inside this call: no listener outlives the probe, and
// each server gets its own local port, so no reply can be credited to the wrong
// name (F08).
bool MQTTBridge::probeNtpServer(const char* server, uint32_t min_epoch,
                                uint32_t* epoch_out, const char** why) {
  if (!server || server[0] == '\0') { if (why) *why = "no server"; return false; }

  bool have_expected_ip = false;
  IPAddress expected_ip;
  #ifdef ESP_PLATFORM
  // Authoritative, not advisory. WiFiUDP leaves remote_ip/remote_port at the
  // previous destination when a name fails to resolve, so sending anyway asks
  // whichever server resolved last and credits its genuine reply to this name.
  // Observed on d4: `set mqtt.ntp bogus.invalid` reported success with a correct
  // epoch, answered by the pool address left over from boot. Resolution goes
  // through the link so it follows whichever esp_netif is selected.
  if (!_network->resolveHost(server, expected_ip)) {
    _network->noteResolveFailure(true);
    if (why) *why = kNtpDnsFailedReason;
    return false;
  }
  have_expected_ip = true;
  #endif

  // Ephemeral local port: nothing to aim unsolicited traffic at between probes.
  if (!_ntp_udp.begin(0)) {
    if (why) *why = "no socket";
    return false;
  }

  NtpValidation::Nonce nonce;
  #ifdef ESP_PLATFORM
  nonce.seconds = esp_random();
  nonce.fraction = esp_random();
  #else
  nonce.seconds = (uint32_t)millis() * 2654435761UL;
  nonce.fraction = (uint32_t)random(0, 0x7FFFFFFF);
  #endif

  uint8_t packet[NtpValidation::kPacketSize];
  NtpValidation::buildRequest(packet, nonce);

  bool sent;
  if (have_expected_ip) {
    sent = _ntp_udp.beginPacket(expected_ip, kNtpPort) != 0;
  } else {
    sent = _ntp_udp.beginPacket(server, kNtpPort) != 0;
  }
  if (sent) {
    _ntp_udp.write(packet, sizeof(packet));
    sent = _ntp_udp.endPacket() != 0;
  }
  if (!sent) {
    _ntp_udp.stop();
    if (why) *why = "send failed";
    return false;
  }

  NtpSyncPolicy::ProbeSession probe;
  const unsigned long started = millis();
  while (millis() - started < kNtpProbeTimeoutMs) {
    delay(10);
    int len = _ntp_udp.parsePacket();
    if (len <= 0) continue;

    uint8_t reply[NtpValidation::kPacketSize];
    const int read_len = _ntp_udp.read(reply, sizeof(reply));
    // Discard any tail: WiFiUDP::parsePacket() refuses to read the next datagram
    // while an unread one is still buffered, so an oversized reply would
    // otherwise block the rest of this wait.
    _ntp_udp.flush();
    const bool ip_matches = have_expected_ip && _ntp_udp.remoteIP() == expected_ip;
    const auto& r = probe.feed(reply, read_len, have_expected_ip, ip_matches,
                              _ntp_udp.remotePort(), kNtpPort, nonce, min_epoch, kNtpMaxValidEpoch);
    if (r.accepted) {
#ifdef ESP_PLATFORM
      _network->noteNetworkProof();
#endif
      if (epoch_out) *epoch_out = r.epoch;
      const uint32_t stamp = (uint32_t)millis();
      _ntp_reply_ms.store(stamp ? stamp : 1, std::memory_order_relaxed);
      break;
    }
    // Keep waiting: a rejected datagram must not consume this server's chance.
  }

  if (why) *why = probe.result().why;
  _ntp_udp.stop();
  return probe.result().accepted;
}

bool MQTTBridge::syncTimeWithNTP(bool force, bool primary_only, int attempts_per_server,
                                 bool allow_step_back) {
  if (!_network->isConnected()) {
    MQTT_DEBUG_PRINTLN("Cannot sync time - %s not connected", _network->mediumName());
    return false;
  }

  unsigned long now = millis();
  if (!force && _ntp_synced && (now - _last_ntp_sync) < 5000) {
    return false;
  }

  static bool sync_in_progress = false;
  if (sync_in_progress) {
    return false;
  }
  sync_in_progress = true;

  MQTT_DEBUG_PRINTLN("Syncing time with NTP...");

  const char* servers[kMaxNtpServers];
  int server_count = 0;
  if (primary_only) {
    // Validation path (e.g. set mqtt.ntp): test only the configured primary so a
    // typo fails fast instead of walking the entire fallback list.
    servers[0] = effectiveNtpPrimary(_obs);
    server_count = 1;
  } else {
    server_count = fillNtpServerList(_obs, servers);
  }

  // No lwIP SNTP fallback: the prebuilt SDK has SNTP_CHECK_RESPONSE=0, so it skips source and origin checks.
  struct ClockPort {
    mesh::RTCClock* rtc;

    bool hasRtc() const { return rtc != nullptr; }
    uint32_t rtcNow() const { return rtc->getCurrentTime(); }
    unsigned long systemNow() const { return (unsigned long)time(nullptr); }

    // JWT iat reads libc, and an RTC chip build never writes libc, so set it here.
    void setSystem(unsigned long epoch) const {
      struct timeval accepted;
      accepted.tv_sec = (time_t)epoch;
      accepted.tv_usec = 0;
      settimeofday(&accepted, nullptr);

      // UTC without configTime(), which would start an unvalidated SNTP poller.
      setenv("TZ", "UTC0", 1);
      tzset();
    }

    void setRtc(uint32_t epoch) const { rtc->setCurrentTime(epoch); }
  } clock{_rtc};

  const auto result = NtpClockSync::sync(
      servers, server_count, attempts_per_server, primary_only, allow_step_back,
      kNtpMinValidEpoch,
      [this](const char* server, uint32_t* epoch) {
        const char* why = nullptr;
        if (probeNtpServer(server, kNtpMinValidEpoch, epoch, &why)) {
          return NtpSyncPolicy::ProbeOutcome::Accepted;
        }
        MQTT_DEBUG_PRINTLN("NTP: %s rejected (%s)", server, why ? why : "no reply");
        return why == kNtpDnsFailedReason ? NtpSyncPolicy::ProbeOutcome::DnsFailed
                                         : NtpSyncPolicy::ProbeOutcome::Rejected;
      },
      [](const char* server, int attempt, int max_attempts) {
        MQTT_DEBUG_PRINTLN("NTP retry %d/%d on %s...", attempt, max_attempts, server);
        delay(1000);
      },
      clock, _ntp_validated_once,
      [](const NtpClockSync::Result& decision) {
        if (decision.clamped) {
          MQTT_DEBUG_PRINTLN("NTP backward step clamped: current=%lu proposed=%lu applied=%lu",
              (unsigned long)decision.current, (unsigned long)decision.proposed, decision.applied);
        }
        if (decision.source == NtpClockSync::Source::Rtc ||
            decision.source == NtpClockSync::Source::System) {
          MQTT_DEBUG_PRINTLN("No NTP server answered; continuing on the existing %s: %lu",
              decision.source == NtpClockSync::Source::Rtc ? "RTC" : "system clock",
              decision.applied);
        }
      });

  if (result.ok) {
    // The poller trusts only a server-validated clock, never the RTC/system fallback.
    if (result.source == NtpClockSync::Source::Server) {
      s_ntp_time_applied.store(true, std::memory_order_release);
    }
    bool was_ntp_synced = _ntp_synced;
    _ntp_synced = true;
    _last_ntp_sync = millis();
    sync_in_progress = false;

    MQTT_DEBUG_PRINTLN("Time synced: %lu (via %s)", result.applied,
        result.source == NtpClockSync::Source::Server ? servers[result.server_index] : "existing clock");

    // If slots are already set up and the time jumped significantly (e.g., SNTP
    // initially returned stale RTC time, then a later sync corrected it), re-issue
    // credentials for every JWT slot the correction left holding an expired token.
    if (_slots_setup_done && was_ntp_synced) {
      unsigned long current_time = (unsigned long)time(nullptr);
      // Every slot, not _max_active_slots: that is a count of positions, never an
      // index bound. Which indices hold those positions is not contiguous — a slot can
      // fail isSlotReady() or its setup and be passed over, leaving a higher index
      // activated — so bounding by the cap silently skipped an activated slot and left
      // it holding a JWT issued against the pre-correction clock. The guard below
      // already excludes disabled, non-JWT, and clientless slots.
      for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
        bool slot_jwt = (_slots[i].preset && _slots[i].preset->auth_type == MQTT_AUTH_JWT) ||
                        (!_slots[i].preset && _slots[i].audience[0] != '\0');
        if (_slots[i].enabled && slot_jwt && _slots[i].client) {
          // Token created before NTP corrected the clock — refresh credentials
          // in place and reconnect the persistent client. No teardown needed.
          if (_slots[i].token_expires_at > 0 && current_time > _slots[i].token_expires_at) {
            MQTT_DEBUG_PRINTLN("MQTT%d token stale after time correction, re-creating", i + 1);
            const MQTTConnectionPolicy::StaleTokenAction action =
                MQTTConnectionPolicy::classifyStaleToken(
                    createSlotAuthToken(i), _slots[i].client->connected(),
                    mqttPresetEnforcesTokenExp(_slots[i].preset));
            if (action == MQTTConnectionPolicy::StaleTokenAction::Defer) {
              MQTT_DEBUG_PRINTLN("MQTT%d token refresh failed after time correction, "
                  "deferring to the reconnect ladder", i + 1);
              continue;
            }
            // Staged only; the queued reconnect in maintainSlotConnection() applies it.
            _slots[i].client->setCredentials(_jwt_username, _slots[i].auth_token);
            if (action == MQTTConnectionPolicy::StaleTokenAction::Reconnect ||
                action == MQTTConnectionPolicy::StaleTokenAction::Bounce) {
              // Each reconnect opens a handshake, so maintainSlotConnection() runs them one per guard window.
              _slots[i].clock_bounce_owed = true;
              MQTT_DEBUG_PRINTLN("MQTT%d corrected-clock token staged, reconnect queued", i + 1);
            } else {
              MQTT_DEBUG_PRINTLN("MQTT%d token re-created, no bounce (broker does not enforce exp)",
                  i + 1);
              // As in the renewal path: this broker ignores exp, so the renewal is settled.
              _slots[i].applied_token_expires_at = _slots[i].token_expires_at;
            }
          }
        }
      }
    }

    // Set timezone from string (with DST support) — only if changed.
    // Reuses the inline _timezone_storage via setRules() instead of
    // deleting/newing a Timezone, which was a per-change heap alloc pair.
    static char last_timezone[64] = "";
    if (strcmp(_obs->timezone_string, last_timezone) != 0) {
      TimeChangeRule dst_rule, std_rule;
      if (!timezoneRulesFromString(_obs->timezone_string, dst_rule, std_rule)) {
        TimeChangeRule utc = {"UTC", Last, Sun, Mar, 0, 0};
        dst_rule = utc;
        std_rule = utc;
      }
      _timezone_storage.setRules(dst_rule, std_rule);
      strncpy(last_timezone, _obs->timezone_string, sizeof(last_timezone) - 1);
      last_timezone[sizeof(last_timezone) - 1] = '\0';
    }

    return true;
  }

  MQTT_DEBUG_PRINTLN("NTP sync failed");
  sync_in_progress = false;
  return false;
}

bool MQTTBridge::requestForcedNtpSync(uint32_t timeout_ms) {
  if (!isRunning()) return false;

  // Publish the request to the MQTT task. Clear the completion flags before
  // raising _ntp_force_requested so the task can't observe a stale result.
  _ntp_force_done = false;
  _ntp_force_result = false;
  _ntp_force_requested = true;

  // Fire-and-forget: callers on the Arduino loop task (web config batch, and
  // the CLI which shares that task) must not block up to 30 s polling the MQTT
  // task — that stalls mesh/radio forwarding, portal DNS, and reboot timers.
  // The task still performs the sync; the result is observable via
  // `get mqtt.ntp.diag`. Blocking callers pass a non-zero timeout.
  if (timeout_ms == 0) return true;

  unsigned long start = millis();
  while (!_ntp_force_done) {
    if (millis() - start >= timeout_ms) {
      MQTT_DEBUG_PRINTLN("Forced NTP sync timed out waiting for MQTT task");
      return false;  // task still running; result is ignored when it eventually completes
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  return _ntp_force_result;
}

// Runs on the MQTT task (Core 0). Probes the next server in the list; a validated
// reply refreshes _ntp_reply_ms. Never touches the clock or the RTC.
void MQTTBridge::probeNtpReachability() {
  #ifdef ESP_PLATFORM
  if (_stop_requested.load(std::memory_order_acquire)) return;
  #endif
  const char* servers[kMaxNtpServers];
  const int count = fillNtpServerList(_obs, servers);
  if (count <= 0) return;
  // One server per round bounds the stall to a single lookup and probe.
  const int i = _reachability_server_idx % count;
  _reachability_server_idx = (uint8_t)((i + 1) % count);
  uint32_t epoch = 0;
  const char* why = nullptr;
  if (!probeNtpServer(servers[i], kNtpMinValidEpoch, &epoch, &why)) {
    MQTT_DEBUG_PRINTLN("NTP reachability probe: %s %s", servers[i], why ? why : "no reply");
  }
}

bool MQTTBridge::ntpTimeApplied() { return s_ntp_time_applied.load(std::memory_order_acquire); }

uint32_t MQTTBridge::ntpEvidenceAgeMs() const {
  const uint32_t stamp = _ntp_reply_ms.load(std::memory_order_relaxed);
  if (stamp == 0) return kNoNtpEvidence;
  return (uint32_t)millis() - stamp;
}

bool MQTTBridge::anyClientQuarantined() const {
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].client_state == ClientState::Quarantined) return true;
  }
  return false;
}

uint8_t MQTTBridge::enabledSlotCount() const {
  uint8_t n = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].enabled) n++;
  }
  return n;
}

uint8_t MQTTBridge::candidateSlotCount() const {
  uint8_t n = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].enabled && _slots[i].last_connack_code == 0 && isSlotReady(i)) n++;
  }
  return n;
}

// Runs on the MQTT task (Core 0). Probes every configured NTP server for connectivity
// and records the time each reports. Deliberately does NOT call configTime() or update
// the RTC — this is a read-only diagnostic and must leave the system clock untouched.
void MQTTBridge::runNtpDiagProbe(uint32_t probe_id) {
  const char* servers[kMaxNtpServers];
  const int count = fillNtpServerList(_obs, servers);

  // Probe into a local table so a reader can still copy the previous snapshot
  // while this probe runs.
  NtpDiagResult results[kMaxNtpServers];
  bool completed = true;
  int probed = 0;
  for (int i = 0; i < count; i++) {
    // Do not make a cooperative stop wait out the remaining probes.
    #ifdef ESP_PLATFORM
    if (_stop_requested.load(std::memory_order_acquire)) {
      completed = false;
      break;
    }
    #endif
    // Same validated probe the real sync uses, so the diagnostic answers the
    // question an operator is actually asking: would this server be trusted?
    uint32_t epoch = 0;
    const char* why = nullptr;
    bool ok = probeNtpServer(servers[i], kNtpMinValidEpoch, &epoch, &why);
    NtpDiagResult& r = results[i];
    strncpy(r.server, servers[i], sizeof(r.server) - 1);
    r.server[sizeof(r.server) - 1] = '\0';
    r.ok = ok;
    r.epoch = ok ? epoch : 0;
    r.why = why;   // static literal from NtpValidation/probeNtpServer
    probed++;
  }

  // A probe cut short by a stop is not a result: keep the previous snapshot intact.
  if (!completed) return;

  // Odd while writing, even when the table is complete. Readers still compare
  // the sequence. The table copy itself is a short critical section.
  _ntp_diag_seq.fetch_add(1, std::memory_order_acq_rel);   // -> odd: writing
  const uint32_t completed_ms = (uint32_t)millis();
#ifdef ESP_PLATFORM
  portENTER_CRITICAL(&_ntp_diag_mux);
#endif
  if (probed > 0) {
    memcpy(_ntp_diag_results, results, (size_t)probed * sizeof(NtpDiagResult));
  }
  _ntp_diag_count = probed;
#ifdef ESP_PLATFORM
  portEXIT_CRITICAL(&_ntp_diag_mux);
#endif
  _ntp_diag_completed_ms.store(completed_ms, std::memory_order_relaxed);
  _ntp_diag_completed_id.store(probe_id, std::memory_order_release);
  _ntp_diag_seq.fetch_add(1, std::memory_order_acq_rel);   // -> even: readable

  uint32_t report_id = probe_id;
  if (_ntp_diag_report_id.compare_exchange_strong(report_id, 0, std::memory_order_acq_rel)) {
    char label[40];
    NtpDiagPolicy::formatSnapshotLabel(label, sizeof(label), probe_id, 0);
    printNtpDiagTable(label, results, probed);
    int ok = 0;
    for (int i = 0; i < probed; i++) ok += results[i].ok ? 1 : 0;
    Serial.printf("  -> > NTP diag %s: %d/%d OK\r\n", label, ok, probed);
  }
}

// Copies the published snapshot, or reports that one is being written. See the
// sequence counter in runNtpDiagProbe().
bool MQTTBridge::copyNtpDiagSnapshot(NtpDiagResult* out, int* count_out,
                                     uint32_t* completed_id_out, uint32_t* age_ms_out) const {
  for (int attempt = 0; attempt < 3; attempt++) {
    const uint32_t seq_before = _ntp_diag_seq.load(std::memory_order_acquire);
    if (seq_before & 1u) {
      #ifdef ESP_PLATFORM
      vTaskDelay(pdMS_TO_TICKS(20));
      #endif
      continue;   // a probe is publishing right now
    }
    int n = 0;
#ifdef ESP_PLATFORM
    portENTER_CRITICAL(&_ntp_diag_mux);
#endif
    n = _ntp_diag_count;
    if (n > kMaxNtpServers) n = kMaxNtpServers;
    if (n < 0) n = 0;
    if (n > 0) memcpy(out, _ntp_diag_results, (size_t)n * sizeof(NtpDiagResult));
#ifdef ESP_PLATFORM
    portEXIT_CRITICAL(&_ntp_diag_mux);
#endif
    const uint32_t id = _ntp_diag_completed_id.load(std::memory_order_relaxed);
    const uint32_t completed_ms = _ntp_diag_completed_ms.load(std::memory_order_relaxed);
    if (_ntp_diag_seq.load(std::memory_order_acquire) != seq_before) continue;   // torn: retry
    *count_out = n;
    *completed_id_out = id;
    *age_ms_out = (uint32_t)millis() - completed_ms;
    return true;
  }
  return false;
}

// Reports the last completed probe and requests a fresh one when that snapshot
// is missing or stale; returns without waiting for the probe.
bool MQTTBridge::ntpDiag(char* reply, size_t reply_size, bool verbose, bool serial_follow) {
  if (!isRunning() || _stop_requested.load(std::memory_order_acquire) ||
      reply == nullptr || reply_size == 0) {
    return false;
  }

  NtpDiagResult snapshot[kMaxNtpServers];
  int count = 0;
  uint32_t completed_id = 0;
  uint32_t age_ms = 0;
  const bool have_snapshot =
      copyNtpDiagSnapshot(snapshot, &count, &completed_id, &age_ms) && completed_id != 0;

  const uint32_t running = _ntp_diag_running_id.load(std::memory_order_acquire);
  const uint32_t requested = _ntp_diag_request_id.load(std::memory_order_relaxed);
  const auto request = NtpDiagPolicy::decideRequest(
      running, completed_id, have_snapshot, age_ms, kNtpDiagRefreshMs, requested);
  if (request.started_probe) {
    _ntp_diag_request_id.store(request.requested, std::memory_order_release);
  }

  char snapshot_label[40] = "";
  if (have_snapshot) {
    NtpDiagPolicy::formatSnapshotLabel(snapshot_label, sizeof(snapshot_label), completed_id, age_ms);
  }

  uint32_t running_age_ms = 0;
  if (request.running != 0) {
    running_age_ms = (uint32_t)millis() - _ntp_diag_started_ms.load(std::memory_order_relaxed);
  }
  char probe_note[64] = "";
  NtpDiagPolicy::formatProbeNote(probe_note, sizeof(probe_note), request, running_age_ms);

  // A serial reader with a probe started or running gets that probe's table printed when it ends.
  if (verbose && serial_follow && (request.running != 0 || request.started_probe)) {
    const uint32_t id = request.running != 0 ? request.running : request.requested;
    _ntp_diag_report_id.store(id, std::memory_order_release);
    // Finished before the request was registered: answer from the fresh snapshot instead.
    uint32_t expected = id;
    if (_ntp_diag_completed_id.load(std::memory_order_acquire) == id &&
        _ntp_diag_report_id.compare_exchange_strong(expected, 0, std::memory_order_acq_rel)) {
      return ntpDiag(reply, reply_size, verbose, false);
    }
    snprintf(reply, reply_size, "> NTP diag: %s; result follows", probe_note);
    return true;
  }
  if (have_snapshot && verbose) {
    // Detailed table to the serial console; reply carries a short summary (the operator
    // sees the table above the "-> <reply>" line). Mirrors the dumpLogFile() convention.
    printNtpDiagTable(snapshot_label, snapshot, count);
  }
  NtpDiagPolicy::formatReply(reply, reply_size, have_snapshot, verbose,
                            snapshot_label, probe_note, snapshot, count);
  return true;
}

// ---------------------------------------------------------------------------
// Timezone helper
// ---------------------------------------------------------------------------

// Populates dst_out and std_out with the DST/standard TimeChangeRules for the
// given timezone string. Returns true on match, false on unknown strings. Zero
// heap allocation — the caller then passes these into Timezone::setRules() on
// an existing Timezone object.
bool MQTTBridge::timezoneRulesFromString(const char* tz_string, TimeChangeRule& dst_out, TimeChangeRule& std_out) {
  // GCC refuses to implicitly build a TimeChangeRule temporary from a bare
  // braced-init-list on the right-hand side of operator= (the aggregate has a
  // char[6] member). Name the type explicitly so a proper temporary is formed.
  // North America
  if (strcmp(tz_string, "America/Los_Angeles") == 0 || strcmp(tz_string, "America/Vancouver") == 0) {
    std_out = TimeChangeRule{"PST", First, Sun, Nov, 2, -480};
    dst_out = TimeChangeRule{"PDT", Second, Sun, Mar, 2, -420};
    return true;
  } else if (strcmp(tz_string, "America/Denver") == 0) {
    std_out = TimeChangeRule{"MST", First, Sun, Nov, 2, -420};
    dst_out = TimeChangeRule{"MDT", Second, Sun, Mar, 2, -360};
    return true;
  } else if (strcmp(tz_string, "America/Chicago") == 0) {
    std_out = TimeChangeRule{"CST", First, Sun, Nov, 2, -360};
    dst_out = TimeChangeRule{"CDT", Second, Sun, Mar, 2, -300};
    return true;
  } else if (strcmp(tz_string, "America/New_York") == 0 || strcmp(tz_string, "America/Toronto") == 0) {
    std_out = TimeChangeRule{"EST", First, Sun, Nov, 2, -300};
    dst_out = TimeChangeRule{"EDT", Second, Sun, Mar, 2, -240};
    return true;
  } else if (strcmp(tz_string, "America/Anchorage") == 0) {
    std_out = TimeChangeRule{"AKST", First, Sun, Nov, 2, -540};
    dst_out = TimeChangeRule{"AKDT", Second, Sun, Mar, 2, -480};
    return true;
  } else if (strcmp(tz_string, "Pacific/Honolulu") == 0) {
    TimeChangeRule hst = {"HST", Last, Sun, Oct, 2, -600};
    dst_out = hst; std_out = hst;
    return true;

  // Europe
  } else if (strcmp(tz_string, "Europe/London") == 0) {
    std_out = TimeChangeRule{"GMT", Last, Sun, Oct, 2, 0};
    dst_out = TimeChangeRule{"BST", Last, Sun, Mar, 1, 60};
    return true;
  } else if (strcmp(tz_string, "Europe/Paris") == 0 || strcmp(tz_string, "Europe/Berlin") == 0) {
    std_out = TimeChangeRule{"CET", Last, Sun, Oct, 3, 60};
    dst_out = TimeChangeRule{"CEST", Last, Sun, Mar, 2, 120};
    return true;
  } else if (strcmp(tz_string, "Europe/Moscow") == 0) {
    TimeChangeRule msk = {"MSK", Last, Sun, Oct, 3, 180};
    dst_out = msk; std_out = msk;
    return true;

  // Asia
  } else if (strcmp(tz_string, "Asia/Tokyo") == 0) {
    TimeChangeRule jst = {"JST", Last, Sun, Oct, 2, 540};
    dst_out = jst; std_out = jst;
    return true;
  } else if (strcmp(tz_string, "Asia/Shanghai") == 0 || strcmp(tz_string, "Asia/Hong_Kong") == 0) {
    TimeChangeRule cst = {"CST", Last, Sun, Oct, 2, 480};
    dst_out = cst; std_out = cst;
    return true;
  } else if (strcmp(tz_string, "Asia/Kolkata") == 0) {
    TimeChangeRule ist = {"IST", Last, Sun, Oct, 2, 330};
    dst_out = ist; std_out = ist;
    return true;
  } else if (strcmp(tz_string, "Asia/Dubai") == 0) {
    TimeChangeRule gst = {"GST", Last, Sun, Oct, 2, 240};
    dst_out = gst; std_out = gst;
    return true;

  // Australia
  } else if (strcmp(tz_string, "Australia/Sydney") == 0 || strcmp(tz_string, "Australia/Melbourne") == 0) {
    std_out = TimeChangeRule{"AEST", First, Sun, Apr, 3, 600};
    dst_out = TimeChangeRule{"AEDT", First, Sun, Oct, 2, 660};
    return true;
  } else if (strcmp(tz_string, "Australia/Perth") == 0) {
    TimeChangeRule awst = {"AWST", Last, Sun, Oct, 2, 480};
    dst_out = awst; std_out = awst;
    return true;

  // Timezone abbreviations (with DST handling)
  } else if (strcmp(tz_string, "PDT") == 0 || strcmp(tz_string, "PST") == 0) {
    std_out = TimeChangeRule{"PST", First, Sun, Nov, 2, -480};
    dst_out = TimeChangeRule{"PDT", Second, Sun, Mar, 2, -420};
    return true;
  } else if (strcmp(tz_string, "MDT") == 0 || strcmp(tz_string, "MST") == 0) {
    std_out = TimeChangeRule{"MST", First, Sun, Nov, 2, -420};
    dst_out = TimeChangeRule{"MDT", Second, Sun, Mar, 2, -360};
    return true;
  } else if (strcmp(tz_string, "CDT") == 0 || strcmp(tz_string, "CST") == 0) {
    std_out = TimeChangeRule{"CST", First, Sun, Nov, 2, -360};
    dst_out = TimeChangeRule{"CDT", Second, Sun, Mar, 2, -300};
    return true;
  } else if (strcmp(tz_string, "EDT") == 0 || strcmp(tz_string, "EST") == 0) {
    std_out = TimeChangeRule{"EST", First, Sun, Nov, 2, -300};
    dst_out = TimeChangeRule{"EDT", Second, Sun, Mar, 2, -240};
    return true;
  } else if (strcmp(tz_string, "BST") == 0 || strcmp(tz_string, "GMT") == 0) {
    std_out = TimeChangeRule{"GMT", Last, Sun, Oct, 2, 0};
    dst_out = TimeChangeRule{"BST", Last, Sun, Mar, 1, 60};
    return true;
  } else if (strcmp(tz_string, "CEST") == 0 || strcmp(tz_string, "CET") == 0) {
    std_out = TimeChangeRule{"CET", Last, Sun, Oct, 3, 60};
    dst_out = TimeChangeRule{"CEST", Last, Sun, Mar, 2, 120};
    return true;

  // UTC and simple offsets
  } else if (strcmp(tz_string, "UTC") == 0) {
    TimeChangeRule utc = {"UTC", Last, Sun, Mar, 0, 0};
    dst_out = utc; std_out = utc;
    return true;
  } else if (strncmp(tz_string, "UTC", 3) == 0) {
    int offset = atoi(tz_string + 3);
    TimeChangeRule utc_offset = {"UTC", Last, Sun, Mar, 0, offset * 60};
    dst_out = utc_offset; std_out = utc_offset;
    return true;
  } else if (strncmp(tz_string, "GMT", 3) == 0) {
    int offset = atoi(tz_string + 3);
    TimeChangeRule gmt_offset = {"GMT", Last, Sun, Mar, 0, offset * 60};
    dst_out = gmt_offset; std_out = gmt_offset;
    return true;
  } else if (tz_string[0] == '+' || tz_string[0] == '-') {
    int offset = atoi(tz_string);
    TimeChangeRule offset_tz = {"TZ", Last, Sun, Mar, 0, offset * 60};
    dst_out = offset_tz; std_out = offset_tz;
    return true;
  } else {
    MQTT_DEBUG_PRINTLN("Unknown timezone: %s", tz_string);
    return false;
  }
}

// ---------------------------------------------------------------------------
// Utility methods
// ---------------------------------------------------------------------------

void MQTTBridge::getClientVersion(char* buffer, size_t buffer_size) const {
  if (!buffer || buffer_size == 0) {
    return;
  }
  snprintf(buffer, buffer_size, "meshcore/%s", _firmware_version);
}

void MQTTBridge::optimizeMqttClientConfig(PsychicMqttClient* client, bool needs_large_buffer) {
  if (!client) return;

  // Cloudflare closes WebSocket connections after 100s idle (non-configurable).
#if defined(BOARD_HAS_PSRAM)
  client->setKeepAlive(45);
#else
  // Non-PSRAM: use a longer keepalive to reduce TLS teardown/reconnect churn.
  // 75s is safe behind Cloudflare (100s idle timeout, 25s margin).
  client->setKeepAlive(75);
#endif

  // QoS 1 retransmit timeout for unacked PUBLISHes (status messages). esp-mqtt's
  // 1000 ms default resends a byte-identical duplicate every second whenever the
  // broker's PUBACK takes >1s — on a congested or recovering uplink this floods
  // subscribers with exact copies of one /status message (observed 6 copies ~1s
  // apart after an ISP outage; brokers may drop the session as spam). 15s allows
  // one retry before the outbox entry expires (esp-mqtt outbox expiry is 30s),
  // preserving at-least-once delivery while capping duplicates at one.
  client->setMessageRetransmitTimeout(15000);

  // Buffer sizing: 896 is the minimum safe size for a JWT CONNECT (frame plus a
  // 768-byte token). Every client gets it, on every board.
  //
  // Non-PSRAM boards used to get 512 for non-JWT slots, which made the *desired*
  // size a per-slot variable while the *allocated* size was fixed at client init
  // — IDF 4.4 allocates the MQTT buffers in esp_mqtt_client_init() and
  // esp_mqtt_set_config() does not resize them, and the wrapper's own reassembly
  // buffer is likewise allocated once (F03). A slot reconfigured from non-JWT to
  // JWT therefore kept 512-byte buffers and its valid CONNECT could not fit,
  // with no error that named the cause. Sizing every client for the largest
  // CONNECT it might ever have to send removes the transition entirely.
  //
  // The cost is 384 bytes per client on a non-PSRAM board (at most 2 active
  // slots there), against a handshake that needs 16 KB of *contiguous* internal
  // DRAM — noise, and it buys the removal of a recreate case.
  static const int MQTT_CLIENT_BUFFER_SIZE = kMqttClientBufferSize;
  (void)needs_large_buffer;   // kept: callers still express the intent

  client->setBufferSize(MQTT_CLIENT_BUFFER_SIZE);

  // Bound how long a synchronous QoS0 publish (see publishToSlot) can block the MQTT
  // task on a stalled/half-open socket before esp-mqtt aborts the write. Default is 10s;
  // 3.5s lets a first stall resolve fast (write fails → slot flips to disconnected →
  // subsequent packets skip it) without holding up publishing to the other slots. Mesh
  // RX (Core 1) and the WiFi/TCP stack are unaffected by this block regardless.
  // It also bounds the TCP connect; lwIP resends a lost SYN 2.5-3.0 s after the first.
  client->setNetworkTimeout(3500);

  // Dormant safety net: cap the esp-mqtt outbox for any residual async QoS0 path. QoS0
  // packets now publish synchronously (store=false, no outbox), so this normally never
  // engages, but it bounds internal-heap growth if a QoS0 message ever takes the async
  // path. Non-PSRAM (outbox on internal heap) gets the tighter cap.
#if defined(BOARD_HAS_PSRAM)
  client->setOutboxLimit(16384);
#else
  client->setOutboxLimit(8192);
#endif

  // Access ESP-IDF config to optimize additional settings
  esp_mqtt_client_config_t* config = client->getMqttConfig();
  if (config) {
    #if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
      // Keep the output buffer (used to build the CONNECT/PUBLISH frames) in lockstep
      // with the input buffer. setBufferSize() above only sets buffer.size, so out_size
      // must be set here. The previous conditional only ever shrank out_size or set it
      // from 0 — when a slot was reconfigured from a small non-JWT buffer (512) up to
      // the JWT buffer (896), out_size stayed at 512 and the JWT CONNECT frame (username
      // + ~537-768B token) overflowed it, producing esp-mqtt "Connect message cannot be
      // created". Always matching MQTT_CLIENT_BUFFER_SIZE fixes the grow case.
      config->buffer.out_size = MQTT_CLIENT_BUFFER_SIZE;
    #endif
  }
}

void MQTTBridge::logMemoryStatus() {
  // QoS0 packets now publish synchronously, so the outbox stays ~0 and is only a sanity
  // check (a non-zero total would mean the QoS1 status path is backing up or the dormant
  // async cap engaged). The live signal is per-slot publish health: ok = cumulative
  // accepted writes, err = cumulative failures (socket error / network_timeout on a
  // stalled link). A rising err on a slot means that broker's uplink is dropping packets;
  // ok climbing with err flat is healthy delivery.
  char pub_detail[200];
  size_t pos = 0;
  size_t outbox_total = 0;
  pub_detail[0] = '\0';
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].client) {
      outbox_total += _slots[i].client->getOutboxSize();
      if (_slots[i].enabled) {
        pos += snprintf(pub_detail + pos, sizeof(pub_detail) - pos, "%ss%d=%lu/%lu",
                        pos ? " " : "", i + 1,
                        _slots[i].client->getPublishOk(),
                        _slots[i].client->getPublishErr());
        if (pos >= sizeof(pub_detail)) break;
      }
    }
  }
  MQTT_DEBUG_PRINTLN("Memory: Free=%d, Max=%d, Queue=%d/%d, Outbox=%u | pub(ok/err) %s",
                     ESP.getFreeHeap(), ESP.getMaxAllocHeap(), _queue_count, MAX_QUEUE_SIZE,
                     (unsigned)outbox_total, pub_detail);
}

// ---------------------------------------------------------------------------
// Setters and accessors
// ---------------------------------------------------------------------------

void MQTTBridge::setOrigin(const char* origin) {
  strncpy(_origin, origin, sizeof(_origin) - 1);
  _origin[sizeof(_origin) - 1] = '\0';
}

void MQTTBridge::setIATA(const char* iata) {
  strncpy(_iata, iata, sizeof(_iata) - 1);
  _iata[sizeof(_iata) - 1] = '\0';
  for (int i = 0; _iata[i]; i++) {
    _iata[i] = toupper(_iata[i]);
  }
}

void MQTTBridge::setDeviceID(const char* device_id) {
  // A new identity (key import) needs a new v1_<pubkey> JWT username; it is
  // rebuilt lazily from the identity when empty. Called while the bridge is stopped.
  if (strncmp(_device_id, device_id, sizeof(_device_id) - 1) != 0) _jwt_username[0] = '\0';
  strncpy(_device_id, device_id, sizeof(_device_id) - 1);
  _device_id[sizeof(_device_id) - 1] = '\0';
  MQTT_DEBUG_PRINTLN("Device ID set to: %s", _device_id);
}

void MQTTBridge::setFirmwareVersion(const char* firmware_version) {
  strncpy(_firmware_version, firmware_version, sizeof(_firmware_version) - 1);
  _firmware_version[sizeof(_firmware_version) - 1] = '\0';
}

void MQTTBridge::setBoardModel(const char* board_model) {
  strncpy(_board_model, board_model, sizeof(_board_model) - 1);
  _board_model[sizeof(_board_model) - 1] = '\0';
}

void MQTTBridge::setBuildDate(const char* build_date) {
  strncpy(_build_date, build_date, sizeof(_build_date) - 1);
  _build_date[sizeof(_build_date) - 1] = '\0';
}

void MQTTBridge::setMessageTypes(bool status, bool packets, bool raw) {
  _status_enabled = status;
  _packets_enabled = packets;
  _raw_enabled = raw;
}

int MQTTBridge::getConnectedBrokers() const {
  int count = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].enabled && _slots[i].connected) {
      count++;
    }
  }
  return count;
}

int MQTTBridge::getQueueSize() const {
  #ifdef ESP_PLATFORM
  if (_packet_queue_handle != nullptr) {
    return uxQueueMessagesWaiting(_packet_queue_handle);
  }
  return 0;
  #else
  return _queue_count;
  #endif
}

void MQTTBridge::setStatsSources(mesh::Dispatcher* dispatcher, mesh::Radio* radio,
                                  mesh::MainBoard* board, mesh::MillisecondClock* ms) {
  _dispatcher = dispatcher;
  _radio = radio;
  _board = board;
  _ms = ms;
}

#endif
