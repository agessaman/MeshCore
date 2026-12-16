#pragma once

#include <Arduino.h>
#include <Mesh.h>
#include <RTClib.h>
#include <CayenneLPP.h>
#include <target.h>

#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
  #include <InternalFileSystem.h>
#elif defined(RP2040_PLATFORM)
  #include <LittleFS.h>
#elif defined(ESP32)
  #include <SPIFFS.h>
  using File = fs::File;
#endif

#ifdef WITH_RS232_BRIDGE
#include "helpers/bridges/RS232Bridge.h"
#define WITH_BRIDGE
#endif

#ifdef WITH_ESPNOW_BRIDGE
#include "helpers/bridges/ESPNowBridge.h"
#define WITH_BRIDGE
#endif

#ifdef WITH_MQTT_BRIDGE
#include "helpers/bridges/MQTTBridge.h"
#include "helpers/bridges/ObserverBridgeControl.h"
#define WITH_BRIDGE
#include "helpers/esp32/WebConfigServer.h"   // defines WITH_WEBCONFIG on ESP32
#endif

#ifdef WITH_SNMP
#include "helpers/SNMPAgent.h"
#endif

#ifdef DISPLAY_ACTIVITY_DASHBOARD
#include <helpers/RadioActivityWindow.h>
#endif

#include <helpers/AdvertDataHelpers.h>
#include <helpers/AlertReporter.h>
#include <helpers/ArduinoHelpers.h>
#include <helpers/ClientACL.h>
#include <helpers/CliAwaitPolicy.h>
#include <helpers/ReplyEchoGuard.h>
#include <helpers/CommonCLI.h>
#include <helpers/IdentityStore.h>
#include <helpers/SimpleMeshTables.h>
#include <helpers/StaticPoolPacketManager.h>
#include <helpers/StatsFormatHelper.h>
#include <helpers/TxtDataHelpers.h>
#include <helpers/RegionMap.h>
#include <helpers/RoutingPolicy.h>
#include "RateLimiter.h"
#include "RepeaterPoller.h"


struct RepeaterStats {
  uint16_t batt_milli_volts;
  uint16_t curr_tx_queue_len;
  int16_t  noise_floor;
  int16_t  last_rssi;
  uint32_t n_packets_recv;
  uint32_t n_packets_sent;
  uint32_t total_air_time_secs;
  uint32_t total_up_time_secs;
  uint32_t n_sent_flood, n_sent_direct;
  uint32_t n_recv_flood, n_recv_direct;
  uint16_t err_events;                // was 'n_full_events'
  int16_t  last_snr;   // x 4
  uint16_t n_direct_dups, n_flood_dups;
  uint32_t total_rx_air_time_secs;
  uint32_t n_recv_errors;
};

struct NeighbourInfo {
  mesh::Identity id;
  uint32_t advert_timestamp;
  uint32_t heard_timestamp;
  int8_t snr; // multiplied by 4, user should divide to get float value
};

#ifndef FIRMWARE_BUILD_DATE
  #define FIRMWARE_BUILD_DATE   "3 Dec 2026"
#endif

#ifndef FIRMWARE_VERSION
  #define FIRMWARE_VERSION   "v1.19.0"
#endif

#define PACKET_LOG_FILE  "/packet_log"

class MyMesh : public mesh::Mesh, public CommonCLICallbacks
#ifdef WITH_MQTT_BRIDGE
  , public MQTTBridgeHost
#endif
#ifdef WITH_WEBCONFIG
    , public WebConfigServer::Callbacks
#endif
#ifdef WITH_REPEATER_POLL
    , public RepeaterPollHost
#endif
{
  FILESYSTEM* _fs;
  uint32_t last_millis;
  uint64_t uptime_millis;
  unsigned long next_local_advert, next_flood_advert;
  bool _logging;
#ifdef DISPLAY_ACTIVITY_DASHBOARD
  RadioActivityWindow _activity;   // rolling RF receive window, for the TFT dashboard
#endif
  NodePrefs _prefs;
  ClientACL  acl;
  ReplyEchoGuard _reply_echo;
#if defined(WITH_MQTT_BRIDGE) && defined(ESP_PLATFORM)
  // One remote CLI reply held until its background job (ping / ota check) ends.
  struct PendingCliReply {
    bool active = false;
    const char* poll = nullptr;
    mesh::Identity id;
    uint8_t secret[PUB_KEY_SIZE];
    uint8_t out_path[MAX_PATH_SIZE];
    uint8_t out_path_len = 0;
    uint8_t path_hash_size = 0;
    uint32_t sender_timestamp = 0;
    uint32_t started_ms = 0;
    uint32_t last_poll_ms = 0;
    char prefix[3];
    uint8_t prefix_len = 0;
  } _pending_cli;
  void pollPendingCliReply();
#endif
  void sendCliReply(const mesh::Identity& id, const uint8_t* secret, const uint8_t* out_path,
                    uint8_t out_path_len, uint32_t sender_timestamp, const char* text,
                    uint8_t path_hash_size);
  CommonCLI _cli;
  uint8_t reply_data[MAX_PACKET_PAYLOAD];
  uint8_t reply_path[MAX_PATH_SIZE];
  uint8_t reply_path_len;
  TransportKeyStore key_store;
  RegionMap region_map, temp_map;
  RegionEntry* load_stack[8];
  RegionEntry* recv_pkt_region;
  TransportKey default_scope;
  uint32_t last_read_time;   // millis() of the last sensor read
  RateLimiter discover_limiter, anon_limiter;
  uint32_t pending_discover_tag;
  unsigned long pending_discover_until;
  bool region_load_active;
  unsigned long dirty_contacts_expiry;
#if MAX_NEIGHBOURS
  NeighbourInfo neighbours[MAX_NEIGHBOURS];
#endif
  CayenneLPP telemetry;
  unsigned long set_radio_at, revert_radio_at;
  unsigned long _ota_update_at = 0;  // deferred `ota update` fire time (0 = none scheduled)
  uint8_t _ota_update_channel = 0;   // channel `ota update` checked; a later `ota branch` cannot retarget it
  float pending_freq;
  float pending_bw;
  uint8_t pending_sf;
  uint8_t pending_cr;
  int  matching_peer_indexes[MAX_CLIENTS];
#if defined(WITH_RS232_BRIDGE)
  RS232Bridge bridge;
#elif defined(WITH_ESPNOW_BRIDGE)
  ESPNowBridge bridge;
#elif defined(WITH_MQTT_BRIDGE)
  MQTTBridge* bridge;
  ObserverBridgeControl<MQTTBridge> _bridge_ctl;
#endif
#ifdef WITH_SNMP
  MeshSNMPAgent _snmp_agent;
#endif
#ifdef WITH_MQTT_BRIDGE
  AlertReporter _alerter;
#endif
#ifdef WITH_WEBCONFIG
  WebConfigServer* _webconfig = NULL;  // heap-allocated while running, freed on stop
#endif

#if defined(WITH_MQTT_NEIGHBORS)
  // Neighbor-scope discovery: a snapshot of the neighbor table overlaid with an
  // anon-regions query per neighbor, published to the MQTT neighbors topic once
  // every neighbor has responded or timed out.
  enum NeighborDiscoverStatus : uint8_t {
    ND_UNSENT = 0,
    ND_QUEUED = 1,
    ND_PENDING = 2,
    ND_RESPONDED = 3,
    ND_TIMEOUT = 4,
    ND_SEND_FAILED = 5,
  };
  struct NeighborDiscoverEntry {
    mesh::Identity id;       // immutable snapshot: neighbour table can change mid-pass
    uint32_t heard_timestamp;
    int8_t snr;              // multiplied by 4
    uint32_t tag;            // anon-regions request tag we're waiting on
    char scopes[96];         // scope names from the response
    uint8_t status;          // NeighborDiscoverStatus
  };
  NeighborDiscoverEntry neighbor_discover[MAX_NEIGHBOURS];
  uint8_t neighbor_discover_count;
  uint8_t neighbor_discover_next;            // newest-first entry currently being queried
  uint8_t neighbor_discover_publish_count;    // completed prefix that fits the JSON buffer
  uint8_t neighbor_discover_queried_count;    // requests confirmed transmitted
  size_t neighbor_discover_json_size;
  bool neighbor_discover_truncated;
  bool neighbor_discover_active;          // scope-query phase in flight
  bool neighbor_table_refresh_active;     // zero-hop table refresh (stage 1) in flight
  bool neighbor_table_refresh_periodic;   // that refresh was kicked by the periodic timer
  bool neighbor_discover_periodic;       // scope pass came from the periodic cycle
  unsigned long neighbor_discover_until;  // current queue or response deadline
  mesh::Packet* neighbor_discover_request; // request awaiting TX completion
  unsigned long next_neighbors_publish;   // periodic publish deadline (0 = fire ASAP)
  char self_scopes_buf[96];
  char self_default_scope_buf[31];
  char neighbor_discover_origin[32];

  mesh::Packet* sendAnonRegionsReq(const mesh::Identity& target, uint32_t& tag);
  bool cancelNeighborDiscoverRequest();
  uint32_t neighborDiscoverQueryTimeoutMs() const;
  bool completeNeighborDiscoverEntry();
  void resetNeighborDiscoverJsonBudget();
  bool neighborDiscoverReady(char* reply);
  bool startNeighborDiscover(char* reply, bool periodic);
  void loopNeighborDiscover();
  void finishNeighborDiscover();
  void clearNeighborDiscoverState();
  void abortNeighborDiscover();
  bool handleNeighborDiscoverResponse(int overlay_idx, const uint8_t* data, size_t len);
  void touchNeighbourHeard(const mesh::Identity& id, uint32_t heard_timestamp);
  void getLocalScopes(char* buf, size_t len);
  // Overlay peer indices are offset by this base so onPeerDataRecv can tell a
  // discovery response apart from a normal ACL-client index.
  static const int NEIGHBOR_DISCOVER_PEER_BASE = 1000;
  static const unsigned long NEIGHBOR_DISCOVER_QUEUE_TIMEOUT_MS = 29000;
  static const int NEIGHBOR_DISCOVER_MIN_FREE_PACKETS = 5;
#endif

#ifdef WITH_REPEATER_POLL
  RepeaterPoller _poller;
  int16_t _poll_rx_rssi = 0;   // RSSI logRxRaw saw for the packet logRx is about to hand the poller
  bool pollDiscoveryActive() const;
#endif

  void putNeighbour(const mesh::Identity& id, uint32_t timestamp, float snr);
  uint8_t handleLoginReq(const mesh::Identity& sender, const uint8_t* secret, uint32_t sender_timestamp, const uint8_t* data, bool is_flood);
  uint8_t handleAnonRegionsReq(const mesh::Identity& sender, uint32_t sender_timestamp, const uint8_t* data);
  uint8_t handleAnonOwnerReq(const mesh::Identity& sender, uint32_t sender_timestamp, const uint8_t* data);
  uint8_t handleAnonClockReq(const mesh::Identity& sender, uint32_t sender_timestamp, const uint8_t* data);
  int handleRequest(ClientInfo* sender, uint32_t sender_timestamp, uint8_t* payload, size_t payload_len);
  int handleRequest(ClientInfo *sender, uint32_t sender_timestamp, uint8_t req_type, uint8_t *payload, size_t payload_len);
  mesh::Packet* createSelfAdvert();

  File openAppend(const char* fname);
  bool isLooped(const mesh::Packet* packet, const uint8_t max_counters[]);
  bool telemHasChanged(ClientInfo* c);

protected:
  float getAirtimeBudgetFactor() const override {
    return _prefs.airtime_factor;
  }

  bool getCADEnabled() const override {
    return _prefs.cad_enabled;
  }

  bool allowPacketForward(const mesh::Packet* packet) override;
  const char* getLogDateTime() override;
  void logRxRaw(float snr, float rssi, const uint8_t raw[], int len) override;

  void logRx(mesh::Packet* pkt, int len, float score) override;
  void logTx(mesh::Packet* pkt, int len) override;
  void logTxFail(mesh::Packet* pkt, int len) override;
  int calcRxDelay(float score, uint32_t air_time) const override;

  uint32_t getRetransmitDelay(const mesh::Packet* packet) override;
  uint32_t getDirectRetransmitDelay(const mesh::Packet* packet) override;

  int getInterferenceThreshold() const override {
    return _prefs.interference_threshold;
  }
  int getAGCResetInterval() const override {
    return ((int)_prefs.agc_reset_interval) * 4000;   // milliseconds
  }
#ifdef WITH_MQTT_BRIDGE
  uint32_t getRadioWatchdogMillis() const override {
    return ((uint32_t)_cli.getObserverPrefs()->radio_watchdog_minutes) * 60000UL;
  }
#endif
  uint8_t getExtraAckTransmitCount() const override {
    return _prefs.multi_acks;
  }

#if ENV_INCLUDE_GPS == 1
  void applyGpsPrefs() {
    if (sensors.getSettingByKey("gps_interval") != nullptr) {
      // gps_interval was introduced only for EnvironmentSensorManager
      // and has little interest ... kept only as a legacy
      char interval[11];
      snprintf(interval, sizeof(interval), "%lu", (unsigned long)_prefs.gps_interval);
      sensors.setSettingValue("gps_interval", interval);
    }
    _prefs.getGpsPrefs()->apply(sensors);
  }
#endif

  mesh::DispatcherAction onRecvPacket(mesh::Packet* pkt) override;

  void onAnonDataRecv(mesh::Packet* packet, const uint8_t* secret, const mesh::Identity& sender, uint8_t* data, size_t len) override;
  int searchPeersByHash(const uint8_t* hash) override;
  void getPeerSharedSecret(uint8_t* dest_secret, int peer_idx) override;
  void onAdvertRecv(mesh::Packet* packet, const mesh::Identity& id, uint32_t timestamp, const uint8_t* app_data, size_t app_data_len);
  void onPeerDataRecv(mesh::Packet* packet, uint8_t type, int sender_idx, const uint8_t* secret, uint8_t* data, size_t len) override;
  bool onPeerPathRecv(mesh::Packet* packet, int sender_idx, const uint8_t* secret, uint8_t* path, uint8_t path_len, uint8_t extra_type, uint8_t* extra, uint8_t extra_len) override;
  void onControlDataRecv(mesh::Packet* packet) override;

  void sendFloodReply(mesh::Packet* packet, unsigned long delay_millis, uint8_t path_hash_size);

  // Build the DHCP hostname from the current node name and hand it to the
  // link (Wi-Fi and Ethernet), so the router's lease list shows the node name.
  void applyNetworkHostname(const char* when);

public:
  MyMesh(mesh::MainBoard& board, mesh::Radio& radio, mesh::MillisecondClock& ms, mesh::RNG& rng, mesh::RTCClock& rtc, mesh::MeshTables& tables);

  void begin(FILESYSTEM* fs);

  // CommonCLICallbacks: `set name` has just rewritten node_name.
  void onNodeNameChanged() override {
#if defined(WITH_MQTT_BRIDGE) && defined(ESP_PLATFORM)
    applyNetworkHostname(" (renamed)");
#endif
  }
  void sendNodeDiscoverReq();
  const char* getFirmwareVer() override { return FIRMWARE_VERSION; }
  const char* getBuildDate() override { return FIRMWARE_BUILD_DATE; }
  const char* getRole() override { return "repeater"; }
  const char* getNodeName() { return _prefs.node_name; }
  NodePrefs* getNodePrefs() {
    return &_prefs;
  }
  bool isHiddenNode() const {
    return _prefs.advert_interval == 0 && _prefs.flood_advert_interval == 0;
  }

#ifdef DISPLAY_ACTIVITY_DASHBOARD
  RadioActivityWindow* getActivityWindow() { return &_activity; }
#endif

#ifdef WITH_MQTT_BRIDGE
  MQTTPrefs* getObserverPrefs() { return _cli.getObserverPrefs(); }
#endif

  void savePrefs() override {
    _cli.savePrefs(_fs);
  }
#ifdef WITH_MQTT_BRIDGE
  bool saveObserverPrefs() override {
    return _cli.saveObserverPrefs(_fs);
  }
#endif

  void sendFloodScoped(const TransportKey& scope, mesh::Packet* pkt, uint32_t delay_millis, uint8_t path_hash_size);

  // CommonCLICallbacks
  void applyTempRadioParams(float freq, float bw, uint8_t sf, uint8_t cr, int timeout_mins) override;

#ifdef WITH_MQTT_BRIDGE
  void onAlertConfigChanged() override { _alerter.onConfigChanged(); }
  bool sendAlertText(const char* text) override { return _alerter.sendText(text); }
#endif
  bool resolveAlertScope(TransportKey& dest) override;
  bool formatFileSystem() override;
  void sendSelfAdvertisement(int delay_millis, bool flood) override;
  void updateAdvertTimer() override;
  void updateFloodAdvertTimer() override;

  void setLoggingOn(bool enable) override { _logging = enable; }

  void eraseLogFile() override {
    _fs->remove(PACKET_LOG_FILE);
  }

  void dumpLogFile() override;
  void setTxPower(int8_t power_dbm) override;
  void formatNeighborsReply(char *reply) override;
  void removeNeighbor(const uint8_t* pubkey, int key_len) override;
  void formatStatsReply(char *reply) override;
  void formatRadioStatsReply(char *reply) override;
  void formatRadioDiagReply(char *reply) override;
  void formatPacketStatsReply(char *reply) override;
  void startRegionsLoad() override;
  bool saveRegions() override;
  void onDefaultRegionChanged(const RegionEntry* r) override;

  mesh::LocalIdentity& getSelfId() override { return self_id; }

#ifdef WITH_MQTT_BRIDGE
  // MQTTBridgeHost
  const char* getObserverNodeName() const override { return _prefs.node_name; }
  void getObserverRadioParams(float& freq, float& bw, uint8_t& sf, uint8_t& cr) const override {
    freq = _prefs.freq; bw = _prefs.bw; sf = _prefs.sf; cr = _prefs.cr;
  }
  bool isObserverForwarding() const override { return !_prefs.disable_fwd; }
  const char* getObserverRole() const override { return "repeater"; }
#endif

  void saveIdentity(const mesh::LocalIdentity& new_id) override;
  void clearStats() override;

  void handleCommand(uint32_t sender_timestamp, char* command, char* reply);
  void loop();

#if defined(WITH_BRIDGE)
  void setBridgeState(bool enable) override { _bridge_ctl.setState(*this, bridge, enable); }
  void restartBridge() override { _bridge_ctl.restart(*this, bridge); }
  void restartBridgeSlot(int slot) override { _bridge_ctl.restartSlot(*this, bridge, slot); }

  // ObserverBridgeControl hooks
  MQTTBridge* newBridge() { return new MQTTBridge(this, _cli.getObserverPrefs(), _mgr, getRTCClock(), &self_id); }
  void prepareBridgeStart(MQTTBridge* b, bool restart);
  void setAlertBridge(MQTTBridge* b) { _alerter.setBridge(b); }
  bool flashFromManifest(char* reply);
  bool isDeferredOtaUpdatePending() override { return _bridge_ctl.otaPending(_ota_update_at); }
  void rebootForSelfHeal() {
#ifdef WITH_REPEATER_POLL
    _poller.flush();
#endif
    _cli.getBoard()->reboot();
  }
  bool isOtaInProgress() {
    return _ota_update_at != 0 || _cli.getBoard()->isOTAPortalOpen() ||
           _cli.getBoard()->isOTAUpdateInProgress();
  }

#if defined(WITH_MQTT_BRIDGE)
  // Broadcast a key OTA milestone (start/fail only) on the configured alert
  // channel, in addition to the Serial log — so an operator who triggered
  // `ota update` via remote management still gets feedback that lands well after
  // the command's reply window. Respects the `alert on/off` master switch and
  // rides the configured alert scope (sendChannel -> resolveAlertScope); a no-op
  // when alerts are off or no channel is set. Deliberately NOT wired to routine
  // slot connect/disconnect — those remain in AlertReporter's fault logic.
  void otaAlert(const char* msg) {
    auto* obs = _cli.getObserverPrefs();
    if (obs && obs->alert_enabled) _alerter.sendText(msg);
  }

  // Best-effort flush of the outbound packet queue before an OTA teardown that
  // blocks the loop until reboot. The START alert (otaAlert) and the CLI reply
  // are queued fire-and-forget (delay 0 / CLI_REPLY_DELAY_MILLIS); once
  // setBridgeState(false) + otaFromManifest() run they spin the loop task until
  // the chip reboots, so anything still in the send queue at that point is
  // silently lost — the observed "OTA update starting never arrives" case on a
  // busy / duty-limited channel where the packet can't win a TX slot inside the
  // 2.5 s window. Pump the mesh loop so already-queued packets get their airtime,
  // bounded by timeout_ms so a jammed or budget-exhausted channel can't stall the
  // update. Respects duty cycle / CAD: it only drains what is queued, it does not
  // force a transmit. Returns instantly on a healthy node (queue already empty).
  void drainOutbound(uint32_t timeout_ms) {
    unsigned long start = millis();
    while (hasOutbound() || _mgr->getOutboundCount(millis()) > 0) {
      if (millis() - start >= timeout_ms) break;
      mesh::Mesh::loop();  // base dispatcher only — drives RX + checkSend()/TX
      delay(1);            // yield to the radio ISR / other FreeRTOS tasks
    }
  }
#endif

  // Schedule the pull-OTA flash to run from loop() in ~2.5 s, leaving time for the
  // "Beginning update..." CLI reply (CLI_REPLY_DELAY_MILLIS = 600 ms) to transmit
  // before the flash blocks the loop and reboots.
  bool beginDeferredOtaUpdate() override {
    _ota_update_at = millis() + 2500;
    if (_ota_update_at == 0) _ota_update_at = 1;  // 0 means "none"
    _ota_update_channel = _prefs.ota_channel;
#if defined(WITH_MQTT_BRIDGE)
    // Broadcast START now, while the loop still runs (the 2.5 s reply window):
    // the deferred flash blocks the loop and, on success, reboots — so a start
    // alert queued at fire time could never transmit. See otaAlert().
    otaAlert("OTA update starting");
#endif
    return true;
  }

  int getQueueSize() override {
    return bridge ? bridge->getQueueSize() : 0;
  }

  bool isMqttBridgeRunning() override {
    return bridge && bridge->isRunning();
  }

  bool syncMqttNtp() override {
    if (!bridge || !bridge->isRunning()) return false;
    // Queue the sync onto the MQTT task (Core 0) without blocking: this runs on
    // the Arduino loop task (serial CLI and the web config batch both drain
    // here), and blocking up to 30 s would stall mesh/radio forwarding. Returns
    // true once queued; verify with `get mqtt.ntp.diag`.
    return bridge->requestForcedNtpSync(0);
  }

  bool runMqttNtpDiag(char* reply, size_t reply_size, bool verbose) override {
    if (!bridge || !bridge->isRunning()) return false;
    return bridge->ntpDiag(reply, reply_size, verbose, verbose);
  }
#endif

#ifdef WITH_WEBCONFIG
  // CommonCLICallbacks: `start webconfig [ap]` / `stop webconfig`
  bool startWebConfig(bool force_ap, char* reply) override;
  bool stopWebConfig(char* reply) override;

  // WebConfigServer::Callbacks - all invoked from tick() on the loop task
  void execCommand(char* cmd, char* reply) override {
    handleCommand(0, cmd, reply);
  }
  void rebootNow() override {
#ifdef WITH_REPEATER_POLL
    _poller.flush();
#endif
    _cli.getBoard()->reboot();
  }
  void onConfigBatchStart() override { _bridge_ctl.beginConfigBatch(); }
  void onConfigBatchEnd() override { _bridge_ctl.endConfigBatch(*this, bridge, RUNTIME_MQTT_SLOTS); }
  bool onInitialSetupComplete() override {
    // The password command does not report its save; make it durable first.
    if (!_cli.savePrefs(_fs)) return false;
    MQTTPrefs* obs = _cli.getObserverPrefs();
    obs->network_setup_complete = 1;
    if (_cli.saveObserverPrefs(_fs)) return true;
    obs->network_setup_complete = 0;
    return false;
  }
  void buildStatsJson(char* buf, size_t buf_size) override;
#endif

#ifdef WITH_REPEATER_POLL
  // CommonCLICallbacks
  bool supportsRepeaterPoll() override { return true; }
  bool ensureRepeaterPollKey(bool local) override { return _poller.ensureKeyFor(local); }
  void onRepeaterPollSettingsChanged() override { _poller.settingsChanged(); }
  int resolveRepeaterPollPrefix(const char* hex, uint8_t* pub_out) override { return pollResolveNeighborPrefix(hex, pub_out); }
  bool repeaterPollRoomFor(const uint8_t* pub) override { return _poller.roomFor(pub); }
  void appendRepeaterPollStatus(char* reply, size_t reply_size) override;
  bool repeaterPollControlPending() override { return _poller.controlPending(); }

  // RepeaterPollHost
  mesh::Packet* pollObtainPacket() override;
  mesh::Packet* pollCreateLogin(const mesh::LocalIdentity& poll_id, const mesh::Identity& target,
                                const uint8_t* secret, const uint8_t* plain, size_t len) override;
  bool pollSendDirect(mesh::Packet* pkt) override;
  bool pollCancelQueued(const mesh::Packet* pkt) override;
  bool pollIsTransmitting(const mesh::Packet* pkt) override { return isCurrentOutbound(pkt); }
  void pollReleasePacket(mesh::Packet* pkt) override { releasePacket(pkt); }
  bool pollNeighbor(const uint8_t* pub, uint32_t* heard_at, int8_t* snr_x4) override;
  int pollResolveNeighborPrefix(const char* hex, uint8_t* pub_out) override;
  uint32_t pollNow() override { return getRTCClock()->getCurrentTime(); }
  uint32_t pollNowUnique() override { return getRTCClock()->getCurrentTimeUnique(); }
  bool pollNtpSeen() override;
  mesh::RNG* pollRng() override { return getRNG(); }
  uint32_t pollReplyWindowMs() override;
  bool pollDiscoveryBusy() override { return pollDiscoveryActive(); }
  uint8_t pollNodeHash() override { return self_id.pub_key[0]; }
  void pollReadSettings(PollSettings& out) override;
  void pollEnvelopeSecret(uint8_t* out, const uint8_t* epk) override { self_id.calcSharedSecret(out, epk); }
  void pollNodePub(uint8_t* out) override { memcpy(out, self_id.pub_key, PUB_KEY_SIZE); }
  const char* pollNodeName() override { return _prefs.node_name; }
  const char* pollFirmwareVersion() override { return FIRMWARE_VERSION; }
  void pollSignWithNodeKey(uint8_t* sig, const uint8_t* msg, size_t len) override { self_id.sign(sig, msg, (int)len); }
  bool pollRequestControl(const mesh_poll::ControlRequest& req) override { return bridge && bridge->requestPollControl(req); }
  uint32_t pollControlEpoch() override;
  void pollInvalidateControl() override;
  bool pollTakeControlResult(mesh_poll::ControlResult& out) override { return bridge && bridge->takePollControlResult(out); }
  bool pollRequestClaim(const char* json, size_t len, uint8_t slot, bool automatic,
                        const char* host, uint32_t generation) override {
    return bridge && bridge->requestPublishPollClaim(json, len, slot, automatic, host, generation);
  }
  void pollDiscardPassword(const uint8_t* pub) override;
  uint8_t pollTakeClaimResult() override { return bridge ? bridge->takePollClaimResult() : (uint8_t)mesh_poll::CLAIM_NONE; }
  bool pollRequestReading(const char* json, size_t len, uint8_t slot, uint8_t kind, bool automatic,
                          const char* host, uint32_t generation, uint32_t session) override {
    return bridge && bridge->requestPublishPollReading(json, len, slot, kind, automatic, host, generation, session);
  }
  uint8_t pollTakeReadingResult() override { return bridge ? bridge->takePollReadingResult() : (uint8_t)mesh_poll::CLAIM_NONE; }
  bool pollCancelReading() override { return !bridge || bridge->cancelPollReading(); }
  uint32_t pollSlotSession(uint8_t slot) override { return bridge ? bridge->pollSlotSession(slot) : 0; }
  uint8_t pollSlotForHosts(const char hosts[][mesh_poll::kPolicyHostLen], uint8_t count, char* matched_host,
                           uint32_t* matched_gen) override {
    return bridge ? bridge->findPollSlotForHosts(hosts, count, matched_host, matched_gen) : 0;
  }
#endif

  // To check if there is pending work
  bool hasPendingWork() const;

  bool setRxBoostedGain(bool enable) override;

  #if defined(USE_LR2021)
  virtual bool configSideDetectors(const uint8_t sideDetSFs[], uint8_t num, float bw) override;
  #endif

};
