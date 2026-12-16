#pragma once

#include "MeshCore.h"
#include "helpers/bridges/BridgeBase.h"
#include "helpers/bridges/MQTTBridgeHost.h"
#include "helpers/NetworkLink.h"
#include <PsychicMqttClient.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <Timezone.h>
#include "helpers/JWTHelper.h"
#include "helpers/MQTTPacketFilter.h"
#include "helpers/MQTTPayloadBuilder.h"   // MQTTConnHealth
#include "helpers/MQTTPresets.h"
#include "helpers/MQTTPresetPolicy.h"
#include "helpers/MQTTLifecycle.h"
#include "helpers/MQTTStatusAck.h"
#include "helpers/MQTTSlotRecovery.h"
#include "helpers/AlertFaultPolicy.h"
#include "helpers/MQTTEffectiveConfig.h"
#include "helpers/MQTTClientState.h"
#include "helpers/MQTTConnectionPolicy.h"
#include "helpers/poll/PollBuild.h"
#if defined(WITH_REPEATER_POLL)
#include "helpers/poll/PollControlTypes.h"
#include "helpers/MQTTPollRouting.h"
struct MQTTPollSession;   // the session task's own copy (MQTTBridge.cpp)
#endif
#include "helpers/NtpDiagPolicy.h"
#include <atomic>

#ifdef WITH_SNMP
class MeshSNMPAgent;  // Forward declaration
#endif

#ifdef ESP_PLATFORM
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#endif

#if defined(MQTT_DEBUG) && defined(ARDUINO)
  #include <Arduino.h>
  // USB CDC-aware debug macros: only print if Serial is ready (non-blocking check)
  // Serial.availableForWrite() returns bytes available in write buffer (>0 means ready)
  // This prevents hangs when USB CDC isn't ready yet (e.g., ESP32-S3 native USB)
  #define MQTT_DEBUG_PRINT(F, ...) do { if (Serial.availableForWrite() > 0) { Serial.printf("MQTT: " F, ##__VA_ARGS__); } } while(0)
  #define MQTT_DEBUG_PRINTLN(F, ...) do { if (Serial.availableForWrite() > 0) { Serial.printf("MQTT: " F "\n", ##__VA_ARGS__); } } while(0)
#else
  #define MQTT_DEBUG_PRINT(...) {}
  #define MQTT_DEBUG_PRINTLN(...) {}
#endif

// Largest-free-block trace around the reconnect lifecycle. On non-PSRAM boards the
// mbedTLS record buffers are two 16 KiB internal-DRAM blocks, so what matters is the
// largest contiguous block, not the free total — a soak can show flat free heap while
// max_alloc walks down. Costs two heap_caps calls per reconnect, so it stays on.
#if defined(MQTT_DEBUG) && defined(ARDUINO) && defined(ESP32)
  #define MQTT_TRACE_HEAP(point, idx) \
    MQTT_DEBUG_PRINTLN("HEAPTRACE slot=%d %s free=%u max=%u", (int)(idx) + 1, point, \
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), \
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL))
#else
  #define MQTT_TRACE_HEAP(point, idx) do {} while(0)
#endif

#ifdef WITH_MQTT_BRIDGE

// Periodic neighbors publication keys off the mesh neighbor cache (sized by
// MAX_NEIGHBOURS) and needs a persistent JSON buffer plus a second transient one
// while the mesh builds the table. PSRAM boards get it automatically; non-PSRAM
// boards must opt in per variant with MQTT_NEIGHBORS_WITHOUT_PSRAM, which spends
// internal DRAM the TLS stack also needs (see NEIGHBORS_JSON_BUFFER_SIZE). Every
// neighbors-specific member, method, and code block here is gated on
// WITH_MQTT_NEIGHBORS.
#if defined(MAX_NEIGHBOURS) && MAX_NEIGHBOURS > 0 && \
    (defined(BOARD_HAS_PSRAM) || defined(MQTT_NEIGHBORS_WITHOUT_PSRAM))
#define WITH_MQTT_NEIGHBORS 1
#endif

/**
 * @brief Bridge implementation using MQTT protocol for packet transport
 *
 * This bridge enables mesh packet transport over MQTT, allowing repeaters to
 * uplink packet data to multiple MQTT brokers for monitoring and analysis.
 *
 * Features:
 * - Up to 6 configurable MQTT connection slots (5 active with PSRAM, 2 without)
 * - Built-in presets for LetsMesh Analyzer (US/EU), MeshMapper, MeshRank, Waev, CascadiaMesh
 * - Custom broker support with username/password auth
 * - JWT authentication with Ed25519 device signing
 * - Automatic reconnection with exponential backoff
 * - JSON message formatting for status, packets, and raw data
 * - Packet queuing during connection issues
 *
 * Configuration:
 * - Define WITH_MQTT_BRIDGE to enable this bridge
 * - Configure slots via: set mqtt1.preset <name>, set mqtt2.preset <name>, etc.
 * - Available presets: analyzer-us, analyzer-eu, meshmapper, custom, none
 */
class MQTTBridge : public BridgeBase {
public:
  // Max NTP servers in a try-list: 1 custom primary + the built-in fallbacks.
  static const int kMaxNtpServers = 6;

private:
  static const size_t AUTH_TOKEN_SIZE = 768;

  // Every client gets buffers sized for a JWT CONNECT (frame + 768-byte token),
  // on every board: the SDK fixes the allocation at client init and does not
  // resize it, so a per-slot size made the desired and allocated capacities
  // disagree (F03).
  static const uint16_t kMqttClientBufferSize = 896;

  // NTP acceptance bounds. A reply outside them is rejected outright rather
  // than allowed to set the clock, the RTC and every JWT minted afterwards.
  static const uint16_t kNtpPort = 123;
  static const uint32_t kNtpProbeTimeoutMs = 1000;
  static const uint32_t kNtpMinValidEpoch = 1767225600UL;  // 2026-01-01 UTC
  static const uint32_t kNtpMaxValidEpoch = 4102444800UL;  // 2100-01-01 UTC

  // Per-slot SDK client state and the shutdown contract live in
  // MQTTClientState.h so both are host-testable; ClientState is an alias so the
  // bridge code reads naturally.
  using ClientState = MqttClientState;
  static const char* clientStateName(ClientState s) { return mqttClientStateName(s); }
  static bool clientStateIsLive(ClientState s) { return mqttClientStateIsLive(s); }

  // Connection slot - each slot holds one MQTT connection
  struct MQTTSlot {
    PsychicMqttClient* client;
    ClientState client_state;
    // What this client was last successfully configured with, and the buffer
    // capacity it actually owns (the SDK fixes that at client init). Together
    // they answer "can the next configuration be applied in place?" — the
    // question `initial_connect_done` was standing in for, wrongly.
    MqttEffectiveConfig applied_config;
    uint16_t allocated_buffer_size;
    // Bumped on every start/stop. Only used for diagnostics and log lines: the
    // accept/reject decision for a late callback is made on client_state, which
    // the bridge task owns.
    uint32_t generation;
    const MQTTPresetDef* preset;    // Points to MQTT_PRESETS[] entry, nullptr for custom/none
    bool enabled;                   // true when preset is not "none"
    bool connected;                 // Updated in callbacks
    bool initial_connect_done;      // True after first connect() call

    // JWT auth state (used by preset JWT slots and custom slots with audience set).
    // nullptr until this slot first creates a token, so a slot that is unconfigured,
    // capped off, or on a non-JWT preset never pays for AUTH_TOKEN_SIZE; slots that do
    // use JWT keep their buffer in PSRAM where the board has it. Allocated by
    // ensureSlotAuthToken() and then held for the client's lifetime -- never freed per
    // reconnect (alloc/free churn is a fragmentation source) and never freed on
    // teardown, because setCredentials() hands this exact pointer to the client and
    // esp-mqtt re-reads it whenever a later connect() re-applies a dirtied config.
    // Freed only alongside the client in destroySlotClients().
    char* auth_token;               // nullptr or empty string = no valid token
    // Two expiries, deliberately. token_expires_at describes the token in the
    // buffer (minting updates it immediately); applied_token_expires_at
    // describes the credential the CONNECTION is actually using, and only
    // advances when a connect/reconnect has carried it. The renewal decision
    // reads the applied one, so a renewal whose bounce failed stays due and is
    // retried instead of looking complete (F06).
    unsigned long token_expires_at;
    unsigned long applied_token_expires_at;
    unsigned long last_token_renewal;

    // Custom broker settings (only used when preset_name is "custom")
    char host[64];
    uint16_t port;
    char username[32];
    char password[64];
    char audience[64];              // JWT audience for custom JWT slots (empty = username/password)
    char iata[8];                   // mqttN.iata as last applied; topics read this, not _obs
    char broker_uri[128];           // Persistent URI for custom slots (avoids dangling pointer)

    // Reconnect backoff
    uint8_t reconnect_backoff;      // 0..4 index into backoff table
    uint8_t max_backoff_failures;   // consecutive failures at max backoff level
    bool circuit_breaker_tripped;   // true = stop reconnecting until reconfigured
    bool link_retry_pending;        // next reconnect follows link recovery; it cannot trip the breaker
    bool link_caused_outage;        // bridge task: last link-down edge blamed this slot's outage on the link
    bool clock_bounce_owed;         // bridge task: corrected-clock token staged, reconnect waits for the guard
    bool bounce_waiting;            // bridge task: its renewal or owed bounce waited for the guard last pass
    uint32_t connect_count;         // onConnect callbacks since boot (release/acquire with connected)
    uint32_t link_retry_connects;   // connect_count when link_retry_pending was armed
    unsigned long connected_at_ms;  // millis() of last successful connect (0 = not connected);
                                    // gates the stability-based backoff reset in maintenance
    unsigned long last_reconnect_attempt;
    unsigned long last_log_time;    // Throttle disconnect log messages
    unsigned long last_deferred_log_ms; // Throttle "connect deferred" log spam (Phase 1)

    // Last error (stored for CLI diagnostics — serial-free debugging)
    int32_t last_tls_err;           // esp_tls_last_esp_err (0 = no error)
    int32_t last_tls_stack_err;     // mbedTLS stack error
    int last_sock_errno;            // socket errno
    // CONNACK return code from the last broker refusal (0 = none). A refusal is
    // not a transport failure, and without this the diag shows a slot with wrong
    // credentials as an unexplained disconnect.
    uint8_t last_connack_code;
    unsigned long last_error_time;  // millis() of last error
    uint32_t disconnect_count;      // Number of disconnect callbacks since boot
    // Attempts that ended without ever reaching onConnect. Distinct from
    // disconnect_count (which also counts dropped live sessions) and from the
    // publish error counter, which cannot move at all while a slot is down.
    uint32_t connect_failures;
    // connect() calls on a stopped client that returned an error, so no attempt
    // started and no event will arrive. Written only by the bridge task; reported
    // summed with connect_failures.
    uint32_t start_failures;
    unsigned long first_disconnect_time; // millis() of first disconnect after boot

    // Current-outage timer (used by AlertReporter to fire faults after a sustained
    // outage). Reset to 0 on each successful connect, set to millis() on first
    // disconnect-after-connect. first_disconnect_time is intentionally separate
    // so the existing 'mqttN.diag' "first_disc" semantics don't change.
    unsigned long current_outage_started_ms;
  };

  MQTTSlot _slots[RUNTIME_MQTT_SLOTS];
  MQTTSlotRecovery _recovery[RUNTIME_MQTT_SLOTS];
  bool recoverSlot(int index, bool jwt);
  portMUX_TYPE _ack_mux = portMUX_INITIALIZER_UNLOCKED;
  MQTTStatusAck _acks[RUNTIME_MQTT_SLOTS];

  // JWT username shared across all JWT-auth slots (same device identity)
  char _jwt_username[70];  // Format: v1_{UPPERCASE_PUBLIC_KEY}

  // Message configuration
  char _origin[32];
  char _iata[8];
  char _device_id[65];  // Device public key (hex string)
  char _firmware_version[64];  // Firmware version string
  char _board_model[64];  // Board model string
  char _build_date[32];  // Build date string
  bool _status_enabled;
  bool _packets_enabled;
  bool _raw_enabled;
  bool _rx_enabled;
  uint8_t _tx_mode;  // 0=off, 1=all TX, 2=self-advert only
  unsigned long _last_status_publish;
  unsigned long _status_interval;

  // Packet queue for offline scenarios
  // NOTE: We store a full copy of the packet (not a pointer) because the
  // Dispatcher frees packets back to the static pool immediately after logRx()
  // returns. Storing only a pointer would be a use-after-free.
  struct QueuedPacket {
    mesh::Packet packet_copy;  // ~258 bytes, full value copy
    unsigned long timestamp;
    unsigned long next_retry_ms;  // Earliest millis() when a failed send may be retried
    uint8_t retry_attempts;       // Bounded resend attempts for transient QoS0 publish failures
    bool is_tx;
    float snr;
    float rssi;
    // Raw radio bytes embedded at enqueue time (Core 1), never shared across cores.
    // On non-PSRAM boards the queue is smaller (6 items) to offset the per-item cost.
    uint8_t raw_data[256];
    uint8_t raw_len;
    bool has_raw_data;
  };

  #if defined(BOARD_HAS_PSRAM)
  static const int MAX_QUEUE_SIZE = 50;
  #else
  // Reduced from 10: raw_data[256] adds ~256 bytes/item; 6×543 ≈ 3.3 KB vs old 10×282 ≈ 2.8 KB.
  // Net increase is <500 bytes; _last_raw_data (256 bytes) is eliminated to offset further.
  static const int MAX_QUEUE_SIZE = 6;
  #endif

  // FreeRTOS queue for thread-safe packet queuing
  #ifdef ESP_PLATFORM
  QueueHandle_t _packet_queue_handle;
  TaskHandle_t _mqtt_task_handle;
  // Packet queue storage: PSRAM heap on PSRAM boards, inline array on non-PSRAM boards.
  // Using xQueueCreateStatic with inline storage eliminates a separate heap allocation.
  uint8_t* _packet_queue_storage;
  StaticQueue_t _packet_queue_struct;
  #if !defined(BOARD_HAS_PSRAM)
  uint8_t _packet_queue_inline[MAX_QUEUE_SIZE * sizeof(QueuedPacket)];
  #endif
  #else
  // Fallback to circular buffer for non-ESP32 platforms
  QueuedPacket _packet_queue[MAX_QUEUE_SIZE];
  int _queue_head;
  int _queue_tail;
  #endif
  int _queue_count;  // Protected by queue operations or mutex

  // NTP time sync. The socket is opened per probe and closed again (see
  // probeNtpServer); nothing listens between syncs.
  WiFiUDP _ntp_udp;
  unsigned long _last_ntp_sync;
  bool _ntp_synced;
  bool _ntp_validated_once;
  bool _ntp_sync_pending;  // Flag to trigger NTP sync from loop() instead of event handler
  bool _slots_setup_done;  // Deferred: slots set up after NTP sync
  int _max_active_slots;   // Runtime limit: 5 with PSRAM, 2 without

  // Pending slot reconfigure: set from CLI (Core 1), processed by MQTT task (Core 0)
  volatile bool _slot_reconfigure_pending[RUNTIME_MQTT_SLOTS];

  // A broker refusal can invalidate an otherwise clock-valid JWT. The esp-mqtt
  // callback sets this and the bridge loop consumes it; byte access is atomic.
  volatile bool _slot_force_jwt_mint[RUNTIME_MQTT_SLOTS];

  // Pending on-connect status publish: set from the onConnect callback (which
  // runs on the esp-mqtt event task, NOT this bridge task), consumed by the MQTT
  // task (Core 0). publishStatusToSlot() touches the shared status doc/buffer/
  // origin that publishStatus() also uses, so it must run only on the bridge
  // task — the callback just raises this flag. Same idiom as
  // _slot_reconfigure_pending; a single-byte volatile store/load is atomic.
  volatile bool _status_publish_pending[RUNTIME_MQTT_SLOTS];

  // Set by the bridge task before connect()/reconnect(), so a failure the event task
  // delivers before that call returns is still seen; cleared by the attempt's outcome
  // (including an ignored late CONNECTED) or a deliberate stop.
  volatile bool _slot_attempt_pending[RUNTIME_MQTT_SLOTS];

  // Set by the bridge task while a soft-disconnected session's DISCONNECTED is still to
  // come; cleared at the end of that event's handler or by a deliberate stop.
  volatile bool _slot_disconnect_owed[RUNTIME_MQTT_SLOTS];

  // CLI-requested forced NTP sync, marshalled onto the MQTT task (Core 0).
  // All NTP I/O must run on Core 0; the CLI thread
  // (Core 1) sets _ntp_force_requested and blocks in requestForcedNtpSync()
  // until the task publishes the outcome via _ntp_force_result/_ntp_force_done.
  // Single-requester assumption: CLI commands are serialized, so at most one
  // forced sync is outstanding at a time.
  volatile bool _ntp_force_requested;
  volatile bool _ntp_force_done;
  volatile bool _ntp_force_result;

  // CLI-requested NTP connectivity diagnostic. Probe-only: it records each server's
  // reported time but never sets the system clock or the RTC. A read reports the last
  // completed probe and asks the MQTT task (Core 0) for a fresh one when the snapshot is
  // missing or stale, so the caller never waits. _ntp_diag_seq is odd while the task
  // publishes. The table copy is a short critical section.
  std::atomic<uint32_t> _ntp_diag_request_id{0};    // bumped by a reader wanting fresh results
  std::atomic<uint32_t> _ntp_diag_report_id{0};     // probe whose table a serial reader is waiting for
  std::atomic<uint32_t> _ntp_diag_running_id{0};    // id the MQTT task is probing for (0 = idle)
  std::atomic<uint32_t> _ntp_diag_completed_id{0};  // id the published snapshot belongs to
  std::atomic<uint32_t> _ntp_diag_seq{0};           // odd while the snapshot is being written
  std::atomic<uint32_t> _ntp_diag_started_ms{0};    // when the running probe began
  std::atomic<uint32_t> _ntp_diag_completed_ms{0};  // when the snapshot was published
  using NtpDiagResult = NtpDiagPolicy::NtpDiagResult;
  NtpDiagResult _ntp_diag_results[kMaxNtpServers];
  int _ntp_diag_count;
#ifdef ESP_PLATFORM
  // Snapshot memcpy only. Network probes stay outside this lock.
  mutable portMUX_TYPE _ntp_diag_mux = portMUX_INITIALIZER_UNLOCKED;
#endif
  // How stale a snapshot may be before a read asks for a fresh probe.
  static const uint32_t kNtpDiagRefreshMs = 30000;

  // millis() of the last NTP reply that passed validation (0 = none); any probe sets it.
  std::atomic<uint32_t> _ntp_reply_ms{0};
  // Bridge-task-only: last reachability probe made while no slot was connected.
  uint32_t _last_reachability_probe_ms = 0;
  static const uint32_t kReachabilityProbeIntervalMs = 20UL * 60UL * 1000UL;
  uint8_t _reachability_server_idx = 0;  // bridge-task-only: next server, one per round

  // Bit i set while slot i is connected; one atomic word so a reader never sees a torn scan.
  std::atomic<uint8_t> _connected_mask{0};
  static_assert(RUNTIME_MQTT_SLOTS <= 8, "_connected_mask holds one bit per slot");
  void noteSlotConnected(int index, bool up) {
    portENTER_CRITICAL(&_ack_mux);
    _acks[index].resetSession();
    portEXIT_CRITICAL(&_ack_mux);
    const uint8_t bit = (uint8_t)(1u << index);
    if (up) _connected_mask.fetch_or(bit, std::memory_order_release);
    else _connected_mask.fetch_and((uint8_t)~bit, std::memory_order_release);
  }

  // Cooperative-shutdown handshake. The loop task (Core 1) raises
  // _stop_requested through the lifecycle Coordinator; the MQTT task (Core 0)
  // sees it, tears down its own clients on Core 0 (where the mbedTLS contexts
  // live), records _teardown_complete, and publishes _stop_acked from the task
  // trampoline immediately before vTaskDelete(nullptr). end() waits for that ack
  // before anything is freed.
  //
  // std::atomic, not volatile: this is a two-flag release/acquire handshake
  // across cores, and the owner acts on it by freeing memory the other task can
  // reach. `volatile` orders nothing and was the soak campaign's blocker #20.
  // Publishing the ack from the trampoline is what makes it mean "this task is
  // about to cease executing" rather than "teardown returned"; _teardown_complete
  // gates it so an unexpected return from mqttTaskLoop() cannot claim a clean stop.
  std::atomic<bool> _stop_requested{false};
  std::atomic<bool> _stop_acked{false};
  std::atomic<bool> _teardown_complete{false};

  // Timezone handling.
  // _timezone_storage is inline class storage (zero heap) that is reconfigured
  // via setRules() whenever the preferred timezone string changes. _timezone
  // is a stable alias pointer to &_timezone_storage so existing call sites
  // that accept a Timezone* keep working without modification.
  Timezone _timezone_storage;
  Timezone* _timezone;

  // Core 1-only staging: written by storeRawRadioData(), consumed by queuePacket().
  // No mutex needed — both call sites run on Core 1 in guaranteed sequence.
  static const size_t LAST_RAW_DATA_SIZE = 256;
  uint8_t _staged_raw[LAST_RAW_DATA_SIZE];
  int     _staged_raw_len   = 0;
  float   _staged_snr       = 0.0f;
  float   _staged_rssi      = 0.0f;
  bool    _staged_raw_valid = false;

  // Core 0-owned copy of the most recent raw data — written only by processPacketQueue()
  // on Core 0, read only by publishStatus() on Core 0. No mutex required.
  // On PSRAM boards: heap pointer into PSRAM. On non-PSRAM: inline array in class object.
  static const size_t LAST_RAW_DATA_SIZE_MEMBER = 256;  // mirrors LAST_RAW_DATA_SIZE
  #if defined(BOARD_HAS_PSRAM)
  uint8_t* _last_raw_data;
  #else
  uint8_t  _last_raw_data[LAST_RAW_DATA_SIZE_MEMBER];
  #endif
  int _last_raw_len;
  float _last_snr;
  float _last_rssi;
  unsigned long _last_raw_timestamp;

  // One JSON serialization buffer shared by every publish path — packet, raw, and
  // status all serialize on the bridge task (Core 0), so they are never in flight at
  // the same time and a second buffer bought nothing. Reused rather than reallocated
  // per publish (no alloc/free churn). On PSRAM boards: heap pointer into PSRAM to save
  // internal heap. On non-PSRAM: inline in the class object so the allocation doesn't
  // interleave with large TLS buffers at startup.
  static const size_t PUBLISH_JSON_BUFFER_SIZE = 2048;
  // Status keeps its own smaller ceiling: raising it changes which oversized status
  // documents get published instead of dropped. 768 left only 6 bytes spare at the real
  // field maxima (_origin[32] of quotes, which isValidName permits and JSON doubles, plus
  // _device_id[65], _board_model[64], _firmware_version[64] and a 63-byte client version):
  // measured 762/768 before the connection-health fields existed. Overflow is silent —
  // serializeComplete() returns 0 and the bridge publishes only len>0, so status stops
  // entirely. Raised to 1024: no extra RAM while status serializes into the shared scratch
  // buffer, but +256 B of bridge-task stack in the fallback used if the PSRAM allocation
  // failed. See the worst-case test in test_mqtt_payload_builder.
  // Raised to 1152 for the self-heal fields, which left 20 bytes at the maxima; the
  // status build has no stack fallback any more, so this costs no RAM.
  // 1280 keeps a maximum-width crash field on that same payload.
  static const size_t STATUS_JSON_BUFFER_SIZE = 1280;
  static_assert(STATUS_JSON_BUFFER_SIZE <= PUBLISH_JSON_BUFFER_SIZE,
                "status payloads serialize into the shared publish buffer");
  // The status `crash` fragment is formatted into the scratch tail past the status JSON.
  static const size_t STATUS_CRASH_FRAGMENT_SIZE = 160;
  static_assert(STATUS_JSON_BUFFER_SIZE + STATUS_CRASH_FRAGMENT_SIZE <= PUBLISH_JSON_BUFFER_SIZE,
                "crash fragment must fit in the scratch tail");
  #if defined(BOARD_HAS_PSRAM)
  char* _json_scratch_buffer;
  unsigned long _json_scratch_retry_ms;  // 0 = eligible; else millis() of the last try
  #else
  char _json_scratch_buffer[PUBLISH_JSON_BUFFER_SIZE];
  #endif

#if defined(WITH_MQTT_NEIGHBORS)
  // Persistent PSRAM copy of the neighbors-table JSON. The mesh (Core 1) builds
  // the payload into its own transient buffer, hands it here via
  // requestPublishNeighbors(), and the MQTT task (Core 0) publishes this copy.
  // Allocated in allocateRuntimeBuffers()/freed in releaseRuntimeBuffers() like
  // the other PSRAM buffers (nullptr if the allocation failed).
  char* _neighbors_json_buffer;
  size_t _neighbors_publish_len;
  // Release/acquire handoff from the mesh loop (Core 1) to the MQTT task (Core 0).
  // A second snapshot is dropped while the current one is still publishing.
  std::atomic<bool> _neighbors_publish_pending;
  // Slots the snapshot goes to (bit i = slot i), chosen by the mesh from prefs
  // so the MQTT task never reads them. Published by the same release store.
  uint8_t _neighbors_publish_slots;
  // Written by the MQTT task (Core 0), read by the CLI (Core 1) for `get mqtt.status`.
  enum NeighborsResult : uint8_t { NBR_RESULT_NONE, NBR_RESULT_OK, NBR_RESULT_FAIL };
  std::atomic<uint8_t> _neighbors_last_result;
  // Written by the mesh loop (Core 1), read by the CLI (Core 1). Cached schedule
  // summary so the wrap-safe millis math stays on the mesh side that owns the timer.
  std::atomic<uint8_t> _neighbors_phase;
  std::atomic<uint32_t> _neighbors_secs_until_next;
#endif

#if defined(WITH_REPEATER_POLL)
  // CoreScope control mailbox. The mesh loop fills _poll_ctl_box->req and takes
  // ->res; the MQTT task runs the session on a short-lived task of its own so a
  // slow server never stalls packet publishing. Allocated on first request.
  struct PollControlBox {
    mesh_poll::ControlRequest req;
    mesh_poll::ControlResult res;
  };
  PollControlBox* _poll_ctl_box;
  std::atomic<uint8_t> _poll_ctl_state;    // mesh_poll::ControlMailbox
  MQTTPollSession* _poll_session;            // MQTT task only; the session in flight
  uint32_t _poll_ctl_seen_ms;              // MQTT task: first pass that saw REQUESTED, 0 = none
  uint32_t _poll_session_started_ms;       // MQTT task
  // One poll publication handed to the MQTT task: same pattern as the neighbors
  // snapshot, one slot, QoS 1. The mesh loop writes the fields only while not PENDING.
  struct PollPublishBox {
    char* buf;                    // allocated on first use, cap + 1 bytes
    size_t len;
    uint8_t slot;                 // 1-based
    uint8_t type;                 // MQTTMessageType
    bool automatic;               // false when the operator set poll.slot
    char host[kMQTTPollHostSize]; // broker that automatic selection matched
    uint32_t generation;          // snapshot generation that match was read from
    std::atomic<uint8_t> state;   // mesh_poll::ClaimPublish
    uint32_t session;             // slot session it must go out on, 0 = any
  };
  PollPublishBox _poll_claim;
  PollPublishBox _poll_reading;   // separate box so a claim and a reading never wait on each other
  // Set once the mesh first uses either hand-off, so a node with polling off
  // pays one atomic load per bridge pass and nothing else.
  std::atomic<bool> _poll_used;
  // Mesh-visible broker copy. MQTT task publishes it; seqlock plus critical section, like NTP diag.
  struct PollSlotBroker {
    bool enabled;
    char broker[kMQTTPollHostSize];
    uint32_t generation;
  };
  PollSlotBroker _poll_slot_broker[RUNTIME_MQTT_SLOTS];
  std::atomic<uint32_t> _poll_slot_seq;
#ifdef ESP_PLATFORM
  mutable portMUX_TYPE _poll_slot_mux = portMUX_INITIALIZER_UNLOCKED;
#endif
  void publishPollSlotBroker(int index);
  bool copyPollSlotBrokers(PollSlotBroker* out) const;
  void servicePollControl();
  void servicePollClaim();
  void servicePollReading();
  enum class PollSendResult : uint8_t { Failed, Published, WrongHost, SharedTopic, OtherSession };
  bool queuePollPublish(PollPublishBox& box, const char* json, size_t len, size_t cap,
                        uint8_t slot, uint8_t type, bool automatic, const char* host,
                        uint32_t generation, uint32_t session = 0);
  PollSendResult sendPollPublish(PollPublishBox& box);
  static uint8_t takePollPublishResult(PollPublishBox& box);
  static void releasePollPublish(PollPublishBox& box);
  void finishPollControl(bool started, uint8_t timed_out_want = 0, uint8_t not_started = 0);
  // TLS broker slots holding a position; *starting counts enabled ones that could still take one (MQTT task).
  uint8_t tlsSlotsInUse(uint8_t* starting) const;
  static bool slotConfiguredTls(const MQTTSlot& s);
  void stopPollControl();
#endif

  // Routes the shared document's pools to PSRAM where the board has it, matching the
  // neighbors document's allocator in MyMesh.cpp. ArduinoJson's default allocator is
  // plain malloc(), which puts every per-publish pool block in internal DRAM next to
  // the mbedTLS working set. A block is ARDUINOJSON_POOL_CAPACITY slots: these targets
  // are 32-bit, so ARDUINOJSON_SLOT_ID_SIZE is 2 and that resolves to 128 slots =
  // 1024 bytes per block, not the 4096 quoted near NEIGHBORS_DOC_POOL_BUDGET below
  // (which describes a 64-bit configuration; its own byte measurements still stand).
  struct JsonScratchAllocator : ArduinoJson::Allocator {
    void* allocate(size_t size) override;
    void deallocate(void* ptr) override;
    void* reallocate(void* ptr, size_t new_size) override;
  };
  JsonScratchAllocator _json_allocator;

  // Shared by the packet/raw/status builders, like _json_scratch_buffer above.
  // Declared after _json_allocator so the allocator is constructed first.
  // This was a StaticJsonDocument<N> described as an inline pool; under ArduinoJson 7
  // that is a deprecated empty subclass of JsonDocument whose template argument only
  // feeds capacity(), so the object is 64 bytes and every pool comes from the allocator.
  JsonDocument _json_scratch_doc{&_json_allocator};

  // Memory pressure monitoring (per-publish skip; see publishPacket()).
  // The broader fragmentation-recovery machinery was removed in Phase 4 of
  // the MQTT memory-defrag work — persistent MQTT clients no longer churn
  // the heap, so gray-zone / critical-restart trackers are unnecessary.
  unsigned long _last_memory_check;
  bool _memory_pressure = false;  // Cached max-alloc verdict; re-sampled at most once per interval in publishPacket() so the heap walk isn't paid per-packet under pressure
  int _skipped_publishes;  // Exposed via SNMP; count of publishes skipped when max_alloc is too low
  // Packets rejected by the per-slot filters before reaching the queue. Written
  // on Core 1 (radio callbacks), read on Core 0 for `mqtt.stats`; a torn read of
  // a diagnostic counter is harmless, so no atomic is warranted.
  unsigned long _filtered_packets = 0;
  unsigned long _bad_sig_adverts = 0;  // RX adverts dropped by mqtt.advert.verify

  // Status publish retry tracking
  unsigned long _last_status_retry;  // Track last retry attempt (separate from successful publish)
  static const unsigned long STATUS_RETRY_INTERVAL = 30000; // Retry every 30 seconds if failed

  // Device identity for JWT token creation
  mesh::LocalIdentity *_identity;

  // Cached connection status (updated in callbacks to avoid redundant checks)
  bool _cached_has_connected_slots;

  // Queue staleness tracking
  unsigned long _queue_disconnected_since;  // 0 = has connected slots

#ifdef WITH_SNMP
  MeshSNMPAgent* _snmp_agent;
#endif

  // Throttle logging
  unsigned long _last_no_broker_log;
  static const unsigned long NO_BROKER_LOG_INTERVAL = 30000; // Log every 30 seconds max
  static const unsigned long SLOT_LOG_INTERVAL = 30000; // Log every 30 seconds max
  // Retry cadence for a slot whose setup failed on an allocation. Deliberately slower
  // than the first backoff rung: the failure means internal heap is exhausted, and a
  // retry that succeeds immediately launches a TLS handshake.
  static const unsigned long SLOT_SETUP_RETRY_INTERVAL = 60000;
  unsigned long _last_config_warning; // Throttle configuration mismatch warnings
  static const unsigned long CONFIG_WARNING_INTERVAL = 300000; // Log every 5 minutes max

  unsigned long _last_slot_reconnect_ms;   // guards against concurrent TLS handshakes (15 s, less once the armer is done)
  int8_t _guard_armed_by_slot;             // slot whose first setup or reconnect armed that guard; -1 = anything else
  bool _guard_armer_first_setup;           // that handshake was a first setup
  unsigned long _link_up_ms;               // bridge task: millis() of the last link up edge, 0 = none seen
  uint8_t _bounce_waiting_mask;            // bridge task: slots whose bounce waited last pass; others yield to them
  // Breaker probe minutes in effect; seeded from prefs at begin(), updated by the CLI after a save.
  std::atomic<uint8_t> _breaker_probe_min{MQTTConnectionPolicy::kBreakerProbeDefaultMinutes};
  // Free-stack bytes each task last measured for itself; 0 = no sample yet.
  std::atomic<uint32_t> _stack_free_bridge{0};
  std::atomic<uint32_t> _stack_free_slot[RUNTIME_MQTT_SLOTS] = {};
  void noteSlotTaskStack(int index);

  // Optional pointers for collecting stats internally (set by mesh if available)
  mesh::Dispatcher* _dispatcher;  // For air times and errors
  mesh::Radio* _radio;             // For noise floor
  mesh::MainBoard* _board;         // For battery voltage
  mesh::MillisecondClock* _ms;    // For uptime

  // Topic building
  enum MQTTMessageType { MSG_STATUS, MSG_PACKETS, MSG_RAW, MSG_NEIGHBORS, MSG_POLLING, MSG_BATTERY, MSG_TELEMETRY, MSG_POLLKEY };
  bool buildTopicForSlot(int index, MQTTMessageType type, char* topic_buf, size_t buf_size);
  bool substituteTopicTemplate(const char* tmpl, MQTTMessageType type, int slot_index, char* buf, size_t buf_size);
  uint8_t eligiblePacketSlots(uint8_t packet_type, MQTTMessageType type);
  bool shouldQueuePacketType(uint8_t packet_type, bool& filtered);

  // Internal methods - slot management
  // Lifetime model (Phase 1 of MQTT memory-defrag):
  // - ensureSlotClient() allocates this slot's PsychicMqttClient and registers its
  //   persistent callbacks. Called from setupSlot() on a slot's first setup, so an
  //   unconfigured or capped-off slot never pays for a client it cannot use.
  // - destroySlotClients() disconnects and deletes each client. Runs once in end().
  // - setupSlot() ensures the client exists, then configures it (server,
  //   credentials, CA) and calls connect(). Safe to call again to reconfigure.
  // - teardownSlot() only disconnects — it never deletes the client. Leaves
  //   the mbedTLS/transport state ready for a subsequent setupSlot().
  // This avoids delete/new cycles that shed ~40 KB of mbedTLS buffers per
  // reconfigure and fragment the internal heap on non-PSRAM boards.
  bool ensureSlotClient(int index);    // Allocate this slot's persistent client + callbacks on first use
  // Stop, destroy and re-allocate this slot's client. Only for configuration
  // changes that cannot be applied to a live client, and only after the stop is
  // proven — false means the client is quarantined and must not be reused.
  bool recreateSlotClient(int index);
  bool ensureSlotAuthToken(int index); // Allocate this slot's JWT token buffer on first token creation
  void releaseSlotAuthToken(int index);// Free the token buffer (only with the client — see MQTTSlot)
  // No force variant: the only caller that ever passed one was the dirty-stop
  // fallback, and that fallback is gone (F01). A client whose stop cannot be
  // proven is now left alone rather than force-stopped and deleted under a
  // possibly-live SDK task.
  void destroySlotClients();  // Delete all persistent clients (shutdown only)
  bool setupSlot(int index);           // Configure and connect the slot; false = not activated
  // Single definition of "this slot holds one of the _max_active_slots positions":
  // it is enabled and has been through a successful setupSlot(). Startup, the
  // setup-retry path, and live reconfigure all gate on these so the cap cannot be
  // exceeded by one route while another enforces it.
  int activatedSlotCount() const;
  // Positions held by every slot except `skip` (-1 for none). canActivateSlot()
  // excludes the candidate so a live reconfigure cannot fail its own cap check.
  int activatedSlotCountExcluding(int skip) const;
  bool canActivateSlot(int index) const;
  // force as in destroySlotClients(): skip the unbounded wait, dirty-stop path only.
  // Why a slot is being torn down. The distinction is not cosmetic:
  //  - Reconfigure: the slot is about to connect somewhere else, so the
  //    transport must close (or an in-flight handshake could complete against
  //    the OLD endpoint) but the esp-mqtt task should stay. Stopping it returns
  //    its 6 KiB stack into the hole the two 16 KiB mbedTLS record buffers just
  //    vacated, which is the fork's documented internal-heap fragmentation
  //    driver; softDisconnect() avoids exactly that.
  //  - Disable: the slot is going away, so the task and its transport must go
  //    with it. Here the stop IS the point.
  enum class TeardownReason : uint8_t { Reconfigure, Disable };
  void teardownSlot(int index, TeardownReason reason = TeardownReason::Disable);
  // Close a live client for a reconfigure: softDisconnect where that is enough,
  // a real stop where an in-flight connection attempt has to be cancelled.
  void closeLiveClientForReconfigure(int index);
  // Close a live client because the route changed under it: bounded where that
  // is enough, a real stop where an in-flight attempt has to be cancelled.
  void closeLiveClientForLinkTransition(int index);
  esp_err_t softDisconnectSlot(int index, unsigned long timeout_ms = 5000);
  // Stop a live client, recording Stopped (proven) or Quarantined (not joined).
  void stopSlotClient(int index);
  // Reconnect a slot, starting it instead when the client is stopped (reconnect() is a
  // no-op on a stopped client). See the definition.
  // ESP_OK when the reconnect/start was accepted by the SDK. A local failure
  // (uninitialised client, failed config transaction) is not a broker fault and
  // must not advance this slot's backoff ladder — see maintainSlotConnection().
  esp_err_t reconnectSlotClient(int index);
  void beginDeferredSlotSetup();       // Arm one-slot setup after NTP; clear a stale guard if none are up
  bool pendingReconfigureConnects(int index) const; // predicts a connect so the request waits for the guard
  void applyPendingSlotReconfigures(); // Apply at most one queued reconfigure; connecting ones honor the guard
  void maintainSlotConnections();      // Maintain all slot connections (token renewal, reconnect)
  void maintainSlotConnection(int index, unsigned long now_millis, unsigned long current_time, bool time_synced, bool& reconnect_attempted, bool& teardown_attempted);
  bool createSlotAuthToken(int index); // Create/renew JWT token for a slot
  unsigned long slotTokenLifetime(int index) const; // effective JWT lifetime (preset/default minus slot stagger), seconds
  // payload_len is the serialized length the builder already returned. Every caller
  // knows it, and passing it avoids re-scanning up to 2 KB of JSON per destination
  // slot (and up to NEIGHBORS_JSON_BUFFER_SIZE per neighbor snapshot).
  int enqueueStatus(int index, const char* topic, const char* payload, int len, bool retained);
  bool publishToSlot(int index, const char* topic, const char* payload, size_t payload_len, bool retained = false, uint8_t qos = 0);
  bool publishToAllSlots(const char* topic, const char* payload, size_t payload_len, bool retained = false, uint8_t qos = 0);
  void publishStatusToSlot(int index);
  // Snapshot of slot connection health for the status payload. A slot that cannot
  // reach its broker cannot report its own outage, so every healthy slot carries
  // this on its status publication.
  MQTTConnHealth collectConnHealth() const;
  void updateCachedConnectionStatus();

  void processPacketQueue();
  bool publishStatus();  // Returns true if status was successfully published
  bool handleNetworkConnection(unsigned long now);

  // FreeRTOS task function (runs on Core 0)
  #ifdef ESP_PLATFORM
  static void mqttTask(void* parameter);
  void mqttTaskLoop();  // Main loop for MQTT task
  void initializeNetworkInTask();  // Selected-link initialization moved to task
  #endif
  bool publishPacket(mesh::Packet* packet, bool is_tx, bool& has_eligible_target,
                     const uint8_t* raw_data = nullptr, int raw_len = 0,
                     float snr = 0.0f, float rssi = 0.0f);
  bool publishRaw(mesh::Packet* packet, bool& has_eligible_target);
#if defined(WITH_MQTT_NEIGHBORS)
  // Publishes the pending _neighbors_json_buffer to the neighbors topic of each
  // connected slot it is meant for. Runs on the MQTT task (Core 0) only.
  bool publishNeighbors();
#endif
  void queuePacket(mesh::Packet* packet, bool is_tx);
  void dequeuePacket();
  bool isAnySlotConnected();
  void refreshNTP();  // Lightweight periodic NTP refresh (non-blocking)
  void runNtpDiagProbe(uint32_t probe_id);  // Probe every server for connectivity; never sets the clock. Core 0 only.
  // Probe one server per call, rotating, to keep reachability evidence fresh; never sets the clock. Core 0 only.
  void probeNtpReachability();
  // Copies the published diag snapshot on the caller's task. False when the task
  // was publishing throughout the attempt.
  bool copyNtpDiagSnapshot(NtpDiagResult* out, int* count_out,
                           uint32_t* completed_id_out, uint32_t* age_ms_out) const;
  // One validated NTP exchange with one server on a fresh ephemeral socket.
  // Core 0 only; never touches the clock. *why receives a static reason literal.
  bool probeNtpServer(const char* server, uint32_t min_epoch,
                      uint32_t* epoch_out, const char** why);
  // Populates dst_out/std_out with TimeChangeRules for the given IANA or
  // abbreviation string. Returns false if the string is not recognized
  // (callers should fall back to UTC). Zero-allocation.
  static bool timezoneRulesFromString(const char* tz_string, TimeChangeRule& dst_out, TimeChangeRule& std_out);
  void checkConfigurationMismatch();
  // Region code for one slot's MeshCore topics: mqttN.iata, else mqtt.iata.
  const char* slotIata(int index) const;
  bool isSlotIATAValid(int index) const;
  void copySlotIata(int index);
  bool isSlotReady(int index, char* reason_buf = nullptr, size_t reason_size = 0) const;

  void optimizeMqttClientConfig(PsychicMqttClient* client, bool needs_large_buffer = false);
  void getClientVersion(char* buffer, size_t buffer_size) const;
  void logMemoryStatus();
  void refreshOriginFromPrefs();
  // begin()/end()-scoped PSRAM buffers. Each allocation is independent, so a
  // transient heap shortage costs only the publishes that need the missing one.
  void allocateRuntimeBuffers();
  void releaseRuntimeBuffers();
  // PSRAM only: the inline non-PSRAM buffer cannot be null.
  void retryPublishScratchIfMissing();

  // --- Cooperative lifecycle (Phase 5) ---------------------------------------
  // The pure state machine, bounded stop timeout, and OTA barrier live in
  // src/helpers/MQTTLifecycle.h and are host-tested by test/test_mqtt_lifecycle/.
  // This nested Ops binds that spec to FreeRTOS/PsychicMqttClient. The
  // Coordinator is owned and driven ONLY by the loop task (Core 1) from
  // begin()/end(); the MQTT task (Core 0) communicates solely through the
  // _stop_requested/_stop_acked flags above. Methods are defined in the .cpp.
  class LifecycleOps : public MQTTLifecycle::Ops {
   public:
    explicit LifecycleOps(MQTTBridge* bridge) : _b(bridge) {}
    uint32_t nowMs() override;
    void startTask() override;
    void deliverStop() override;
    void releaseResources() override;
    void onStopComplete(bool clean) override;
   private:
    MQTTBridge* _b;
  };
  LifecycleOps _lifecycle_ops;
  MQTTLifecycle::Coordinator _lifecycle;

  // Observer config (MQTT/WiFi/timezone/SNMP/alert), persisted to /mqtt.json.
  // _host supplies the node fields (name, radio params, forwarding, role); the
  // BridgeBase NodePrefs pointer is unused (null) for this bridge.
  MQTTPrefs* _obs = nullptr;
  MQTTBridgeHost* _host = nullptr;
  NetworkLink* _network = nullptr;

public:
  MQTTBridge(MQTTBridgeHost *host, MQTTPrefs *obs, mesh::PacketManager *mgr, mesh::RTCClock *rtc, mesh::LocalIdentity *identity);

  void begin() override;
  void end() override;
  void loop() override;
  void onPacketReceived(mesh::Packet *packet) override;
  void sendPacket(mesh::Packet *packet) override;

  /**
   * Configure a slot with a preset name. Call this when the user runs
   * "set mqttN.preset <name>". Handles teardown of old connection and
   * setup of new one.
   *
   * @param slot_index Slot index (0 to RUNTIME_MQTT_SLOTS-1)
   * @param preset_name Preset name: "analyzer-us", "analyzer-eu", "nz-analyzer", "meshmapper", "custom", "none"
   */
  void setSlotPreset(int slot_index, const char* preset_name);
  bool applySlotPreset(int slot_index, const char* preset_name); // true when a connection attempt started

  /**
   * Configure custom broker settings for a slot. Only applies when the
   * slot's preset is "custom".
   *
   * @param slot_index Slot index (0 to RUNTIME_MQTT_SLOTS-1)
   * @param host Broker hostname
   * @param port Broker port
   * @param username MQTT username (empty for anonymous)
   * @param password MQTT password (empty for anonymous)
   */
  void setSlotCustomBroker(int slot_index, const char* host, uint16_t port,
                           const char* username, const char* password);

  void setOrigin(const char* origin);
  void setIATA(const char* iata);
  void setDeviceID(const char* device_id);
  void setFirmwareVersion(const char* firmware_version);
  void setBoardModel(const char* board_model);
  void setBuildDate(const char* build_date);
  void storeRawRadioData(const uint8_t* raw_data, int len, float snr, float rssi);
  void setMessageTypes(bool status, bool packets, bool raw);

#if defined(WITH_MQTT_NEIGHBORS)
  // Single source of truth for the neighbors JSON size, used by both the bridge's
  // persistent buffer and the mesh's transient build buffer.
  #if defined(BOARD_HAS_PSRAM)
  static const size_t NEIGHBORS_JSON_BUFFER_SIZE = 10240;
  #else
  // Without PSRAM all three neighbors allocations (persistent buffer, transient
  // build buffer, ArduinoJson pool) come out of internal DRAM, which each TLS
  // slot also needs ~40 KB of. A quarter-size buffer keeps the peak near 13 KB
  // instead of ~35 KB; the builder drops the tail and sets "truncated" once the
  // next entry will not fit, so the table degrades instead of failing.
  static const size_t NEIGHBORS_JSON_BUFFER_SIZE = 4096;
  #endif

  // The ArduinoJson pool is NOT bounded by the text buffer: v7 hands out pool
  // blocks in fixed 4096-byte chunks, so a table that just fits the text buffer
  // can still need well over it in pool. Budgeting the pool at the text size
  // starves it, and a starved pool sets doc.overflowed() — which drops the whole
  // publish instead of truncating. Measured need is 12541 B for 50 entries and
  // 4286 B for 21, so allow a spare block over each.
  #if defined(BOARD_HAS_PSRAM)
  static const size_t NEIGHBORS_DOC_POOL_BUDGET = 16384;
  #else
  static const size_t NEIGHBORS_DOC_POOL_BUDGET = 12288;
  #endif

  // Entries per publish. One 4096-byte pool block holds 21, so staying under
  // that keeps the non-PSRAM pool to a single block (~4.3 KB rather than
  // ~8.4 KB) and the whole publish peak near 13 KB of internal DRAM. PSRAM
  // boards are limited only by the text buffer and the neighbour cache.
  #if defined(BOARD_HAS_PSRAM)
  static const int NEIGHBORS_MAX_PUBLISH_ENTRIES = MAX_NEIGHBOURS;
  #else
  static const int NEIGHBORS_MAX_PUBLISH_ENTRIES = 20;
  #endif

  // Called by the mesh (Core 1) once a neighbor-discovery pass has built the
  // table JSON. Copies it into the persistent PSRAM buffer and raises the
  // publish-pending flag for the MQTT task; a request is dropped if one is
  // already in flight or the buffer is unavailable. slot_mask comes from
  // mqttNeighborsSlotMask(); bit i sends to slot i.
  void requestPublishNeighbors(const char* json, size_t len, uint8_t slot_mask);

  // Periodic-neighbors schedule, reported by the mesh loop for `get mqtt.status`.
  // The mesh owns the timer; the bridge only caches the summary so the wrap-safe
  // millis math stays on the side that already has those helpers.
  enum NeighborsPhase : uint8_t {
    NBR_SCHEDULED,  // waiting for the next publish; secs_until_next is valid
    NBR_ACTIVE,     // zero-hop refresh or scope queries in flight
    NBR_DUE,        // publish is due, waiting on the bridge/WiFi to come up
  };
  void setNeighborsSchedule(NeighborsPhase phase, uint32_t secs_until_next);
#endif

#if defined(WITH_REPEATER_POLL)
  // Mesh loop only; none of these block. requestPollControl is refused while a
  // session is requested, running or its result is still untaken.
  bool requestPollControl(const mesh_poll::ControlRequest& req);
  bool takePollControlResult(mesh_poll::ControlResult& out);
  // slot is 1-based. automatic carries the matched host; an operator slot does not.
  bool requestPublishPollClaim(const char* json, size_t len, uint8_t slot, bool automatic,
                               const char* host, uint32_t generation);
  uint8_t takePollClaimResult();   // mesh_poll::ClaimPublish; a final answer is returned once
  // One reading at a time, beside the claim; kind is an MQTTPollReadingKind.
  // A nonzero session holds it to that MQTT session of the slot (the one its polling-key binding went to).
  bool requestPublishPollReading(const char* json, size_t len, uint8_t slot, uint8_t kind,
                                 bool automatic, const char* host, uint32_t generation, uint32_t session = 0);
  uint8_t takePollReadingResult(); // mesh_poll::ClaimPublish; a final answer is returned once
  // Drops the queued reading unless the MQTT task already took it; true when dropped or nothing was queued.
  bool cancelPollReading();
  // Sessions the slot's client has opened since boot (1-based slot; 0 when out of range).
  uint32_t pollSlotSession(uint8_t slot) const;
  // 1-based slot whose broker matches, or 0. Optional outs receive that host and generation.
  uint8_t findPollSlotForHosts(const char hosts[][64], uint8_t count, char* matched_host,
                               uint32_t* matched_gen);
#if defined(POLL_TEST_CONTROL_CLI)
  // Bench only: the running bridge, for `get poll.ctl`.
  static MQTTBridge* pollBenchInstance();
#endif
#endif

  int getConnectedBrokers() const;
  int getQueueSize() const;
  bool isReady() const;
  /** True only after a CLEAN cooperative stop — end() received the MQTT task's
   *  acknowledgment within the timeout. A timed-out/forced stop returns false so
   *  OTA flashing is withheld until a clean start/stop cycle. Mirrors
   *  MQTTLifecycle::mayBeginFlash(); read on the loop task (Core 1). */
  bool canFlashAfterStop() const { return _lifecycle.mayBeginFlash(); }
  // True when a stop passed its deadline without the MQTT task acknowledging:
  // the bridge is down, nothing was released, and it will not restart until the
  // task acknowledges late (pollLateStopAck) or the node reboots.
  bool isStopUnproven() const { return _lifecycle.isStopUnproven(); }
  // The unproven stop has since been acknowledged, so begin() will release the
  // withheld resources and start. Loop task only.
  bool stopAcknowledgedLate() const;
  // Honours a stop acknowledgement that arrived after the deadline: releases the
  // withheld resources and makes the bridge restartable. Loop task only.
  void pollLateStopAck();
  // Survives end() clearing the diagnostic singleton, so `get mqtt.status` can
  // still explain why a stopped bridge will not come back without a reboot.
  static bool stopUnprovenLatched();

  // Self-heal sampling from the loop task: plain reads of state the bridge task owns.
  static const uint32_t kNoNtpEvidence = UINT32_MAX;
  // ms since the last validated NTP reply, or kNoNtpEvidence.
  uint32_t ntpEvidenceAgeMs() const;
  // A validated NTP reply's time was written to the RTC this boot; reachability probes and the fallback clock do not count.
  static bool ntpTimeApplied();
  bool anyClientQuarantined() const;
  bool isNetworkUp() const { return _network && _network->isConnected(); }
  uint8_t enabledSlotCount() const;
  // Enabled, configured slots whose last failure was not a broker refusal.
  uint8_t candidateSlotCount() const;
  // One atomic load, not a scan, so a sample cannot miss a slot that was always up.
  uint8_t connectedSlotCount() const {
    return (uint8_t)__builtin_popcount(_connected_mask.load(std::memory_order_acquire));
  }

  static unsigned long getWifiConnectedAtMillis();

  /**
   * Current alert-network outage snapshot for AlertReporter: down, started_ms,
   * and the initiating disconnect reason. Ethernet-preferred builds continue
   * tracking Ethernet after a Wi-Fi fallback. Distinct from
   * getLastWifiDisconnectTime() /
   * getLastWifiDisconnectReason(), which follow the most recent ESP-IDF
   * DISCONNECTED event and are overwritten by STA-backoff WiFi.disconnect()
   * (reason 8 / ASSOC_LEAVE).
   */
  AlertFaultPolicy::OutageSnapshot getNetworkOutageSnapshot() const {
    return _network ? _network->alertOutageSnapshot()
                    : AlertFaultPolicy::OutageSnapshot{false, 0, 0};
  }
  NetworkMedium getNetworkAlertMedium() const {
    return _network ? _network->alertMedium() : NetworkMedium::None;
  }

  /**
   * Per-slot outage accessors used by AlertReporter to detect prolonged
   * MQTT broker outages. Indices are 0..RUNTIME_MQTT_SLOTS-1.
   *
   * - getSlotCurrentOutageStartMs(): millis() of the current outage start
   *   (0 when the slot is connected). Reset on each reconnect.
   * - isSlotEnabledAndAttempted(): true when the slot is enabled (preset
   *   != "none") and has reached at least one connect attempt — i.e. it is
   *   meaningful to alarm on its connection state.
   * - getSlotPresetName(): preset name for friendly status text. Returns
   *   "custom"/"none"/preset->name; never null.
   */
  unsigned long getSlotCurrentOutageStartMs(int slot_index) const;
  bool isSlotEnabledAndAttempted(int slot_index) const;
  const char* getSlotPresetName(int slot_index) const;
  static int getRuntimeSlotCount() { return RUNTIME_MQTT_SLOTS; }
  /** Max slots that can be connected at once: 5 with PSRAM, 2 without (each
   *  WSS/TLS connection needs ~40KB for mbedTLS buffers). This is the number of
   *  usefully-configurable servers; RUNTIME_MQTT_SLOTS carries a spare for
   *  reconfiguration. Safe to call before begin(). */
  static int getMaxActiveSlots();
  /** Resolved origin for MQTT JSON: node_name when mqtt_origin is empty, else mqtt_origin (with quote stripping). */
  static void getEffectiveMqttOrigin(const char* node_name, const MQTTPrefs* obs, char* buf, size_t buf_size);
  static const char* effectiveNtpPrimary(const MQTTPrefs* obs);
  /** Sync system clock via NTP. force=true bypasses the 5s post-sync rate limit.
   *  primary_only=true tests just the effective primary server (no fallback walk) so a
   *  mistyped hostname fails fast instead of blocking through the whole fallback list.
   *  Performs blocking NTP I/O and must only be called from the MQTT task (Core 0).
   *  Other tasks (e.g. the CLI on Core 1) must use requestForcedNtpSync() instead. */
  bool syncTimeWithNTP(bool force = false, bool primary_only = false,
                       int attempts_per_server = 2, bool allow_step_back = false);
  /** Request a forced NTP sync from another task (e.g. CLI on Core 1). Marshals the
   *  work onto the MQTT task so all NTP I/O stays on Core 0, then blocks up to
   *  timeout_ms for the result. Returns true if the sync succeeded, false on failure,
   *  timeout, or if the bridge is not running. */
  bool requestForcedNtpSync(uint32_t timeout_ms = 30000);
  /** Probe every configured NTP server (custom primary + built-in fallbacks) for
   *  connectivity and report each server's reported time WITHOUT touching the system
   *  clock. Marshals the probe onto the MQTT task (Core 0), then formats on the caller's
   *  thread. verbose=true prints a detailed table to the serial console and leaves a short
   *  summary in reply; verbose=false fills reply with a compact "<server> ok|fail" list
   *  (for LoRa). Returns false if the bridge is not running. */
  // serial_follow: answer "result follows" while a probe runs and print its table when it ends.
  bool ntpDiag(char* reply, size_t reply_size, bool verbose, bool serial_follow = false);
  static void formatMqttStatusReply(char* buf, size_t bufsize, const MQTTPrefs* obs);
  /** On-demand publish-health + heap snapshot for `get mqtt.stats` (per-slot ok/err,
   *  outbox size, free/max heap, queue depth). */
  static void formatMqttStatsReply(char* buf, size_t bufsize);
  /** Free-stack bytes per task for `get mqtt.stacks`. */
  static void formatMqttStacksReply(char* buf, size_t bufsize);
  /** Apply a saved mqtt.breaker.interval to the running bridge. */
  static void setBreakerProbeMinutes(uint8_t minutes);
  /** Structured per-slot snapshot for the webconfig stats endpoint. Same state
   *  logic as formatMqttStatusReply, same cross-task read semantics. Returns
   *  false when the bridge is not running, the index is out of range, or the
   *  slot is unconfigured (skip it). */
  struct SlotStatusSnapshot {
    const char* name;    // preset name or "custom"
    const char* state;   // "inactive" | "wait" | "ok" | "fail" | "disc"
    unsigned long publish_ok;
    unsigned long publish_err;
    // Raw packet-type allowlist. Kept as the mask rather than canonical text so
    // the 1 KB stats JSON stays compact; the portal renders it.
    uint16_t filter_mask;
  };
  static bool getSlotStatusSnapshot(int slot_index, SlotStatusSnapshot* out);
  /** Enabled and connected slot counts from flags only (never touches a slot's
   *  client, which the MQTT task may delete), so safe to poll from a UI loop.
   *  Returns false when the bridge is not running. */
  static bool getSlotCounts(int* connected, int* enabled);
  /** True when the selected network is configured and at least one MQTT slot can run. */
  static bool isConfigValid(const MQTTPrefs* obs);
  static void requestSlotRecovery(int index, char* reply, size_t size);
  static void formatSlotDiagReply(char* buf, size_t bufsize, int slot_index);
  static uint8_t getLastWifiDisconnectReason();
  static unsigned long getLastWifiDisconnectTime();
  static const char* wifiReasonStr(uint8_t reason);
  static const char* tlsErrorStr(int32_t err);

  void setStatsSources(mesh::Dispatcher* dispatcher, mesh::Radio* radio,
                       mesh::MainBoard* board, mesh::MillisecondClock* ms);

#ifdef WITH_SNMP
  void setSNMPAgent(MeshSNMPAgent* agent) { _snmp_agent = agent; }
#endif
};

#endif
