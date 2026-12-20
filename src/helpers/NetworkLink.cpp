#include "NetworkLink.h"

#if defined(ESP_PLATFORM)

#include "LinkStallPolicy.h"
#include "MQTTConnectionPolicy.h"
#include "WifiPowerSavePolicy.h"
#include "WifiTxPowerPolicy.h"

#include <atomic>
#include <climits>
#include <cstring>
#include <mutex>

#if defined(NETWORK_ETHERNET_ONLY)
#include <ETH.h>
#include <target.h>
#else
#include <WiFi.h>
#include <esp_wifi.h>
#endif
#include <esp_netif.h>
#include <lwip/dns.h>

#if defined(NETWORK_PREFER_ETHERNET)
#include "ethernet/ch390/CH390Config.h"

// Arduino-ESP32's built-in ETH implementation calls this before bringing up
// Ethernet. It creates the shared Arduino network event group/task used by
// WiFiGenericClass::hostByName(), even when no Wi-Fi interface is started.
// ESP32-CH390 initializes esp_netif directly and omits this Arduino layer.
extern void tcpipInit();
#endif

// Same "MQTT: " prefix as MQTT_DEBUG_PRINTLN so existing log greps keep matching.
#if defined(MQTT_DEBUG)
  #define NETWORK_DEBUG_PRINTLN(F, ...) do { if (Serial.availableForWrite() > 0) { Serial.printf("MQTT: " F "\n", ##__VA_ARGS__); } } while (0)
#else
  #define NETWORK_DEBUG_PRINTLN(...) do {} while (0)
#endif

namespace {

// Trailing empty slots are dropped to keep remote replies short; "-" marks an
// empty slot before a populated one, or a list with nothing in it.
static void formatDnsList(char* out, size_t out_size, const ip_addr_t* servers, int count) {
  int last = count - 1;
  while (last >= 0 && ip_addr_isany_val(servers[last])) last--;
  out[0] = '\0';
  if (last < 0) {
    snprintf(out, out_size, "-");
    return;
  }
  for (int i = 0; i <= last; i++) {
    size_t len = strlen(out);
    if (i > 0 && len + 1 < out_size) {
      out[len++] = ',';
      out[len] = '\0';
    }
    if (len + 1 >= out_size) return;
    if (ip_addr_isany_val(servers[i])) {
      snprintf(out + len, out_size - len, "-");
    } else {
      ipaddr_ntoa_r(&servers[i], out + len, (int)(out_size - len));
    }
  }
}

static esp_err_t readDnsServersOnTcpipThread(void* ctx) {
  ip_addr_t* servers = static_cast<ip_addr_t*>(ctx);
  for (int i = 0; i < DNS_MAX_SERVERS; i++) {
    const ip_addr_t* server = dns_getserver(i);
    servers[i] = (server != nullptr) ? *server : *IP_ADDR_ANY;
  }
  return ESP_OK;
}

// lwIP's server list is global, so this is what every socket resolves through.
static void formatCurrentDnsServers(char* out, size_t out_size) {
  ip_addr_t servers[DNS_MAX_SERVERS] = {};
  esp_netif_tcpip_exec(readDnsServersOnTcpipThread, servers);
  formatDnsList(out, out_size, servers, DNS_MAX_SERVERS);
}

class NetworkLinkBase : public NetworkLink {
 protected:
  std::atomic<uint64_t> _outage_bits{AlertFaultPolicy::packOutageSnapshot({false, 0, 0})};
  std::atomic<unsigned long> _connected_at{0};
  std::atomic<unsigned long> _last_disconnect_time{0};
  std::atomic<uint8_t> _last_disconnect_reason{0};
  bool _status_initialized = false;
  bool _last_connected = false;
  unsigned long _last_status_check = 0;
  static constexpr int kDnsServers = DNS_MAX_SERVERS;
  // Only ever touched on the lwIP thread (see snapshotDns()), so no atomics.
  ip_addr_t _dns_snapshot[kDnsServers] = {};
  bool _dns_captured = false;

  AlertFaultPolicy::OutageSnapshot outage() const {
    return AlertFaultPolicy::unpackOutageSnapshot(
        _outage_bits.load(std::memory_order_acquire));
  }

  void setOutage(AlertFaultPolicy::OutageSnapshot snapshot) {
    _outage_bits.store(AlertFaultPolicy::packOutageSnapshot(snapshot),
                       std::memory_order_release);
  }

  void noteConnected(unsigned long now_ms) {
    if (_connected_at.load(std::memory_order_relaxed) == 0) {
      _connected_at.store(now_ms, std::memory_order_relaxed);
    }
    setOutage(AlertFaultPolicy::applyWifiGotIp(outage()));
  }

  void noteDisconnected(unsigned long now_ms, uint8_t reason) {
    _last_disconnect_reason.store(reason, std::memory_order_relaxed);
    _last_disconnect_time.store(now_ms, std::memory_order_relaxed);
    setOutage(AlertFaultPolicy::applyWifiDisconnectEvent(
        (uint32_t)now_ms, reason, outage()));
  }


 public:
  unsigned long connectedAtMillis() const override {
    return _connected_at.load(std::memory_order_relaxed);
  }

  uint8_t lastDisconnectReason() const override {
    return _last_disconnect_reason.load(std::memory_order_relaxed);
  }

  unsigned long lastDisconnectTime() const override {
    return _last_disconnect_time.load(std::memory_order_relaxed);
  }

  AlertFaultPolicy::OutageSnapshot outageSnapshot() const override {
    return outage();
  }

 private:
  // Remember the resolver this link's DHCP lease installed, so switching back
  // to it can put that resolver back.
  //
  // lwIP keeps ONE global server list, not one per interface: a DHCP lease on
  // any medium calls dns_setserver() and overwrites whatever the other medium
  // had. IDF 4.4 has no per-interface retention either — esp_netif_get_dns_info()
  // reads the same globals — so the medium that leased last owns DNS for every
  // socket. Without this, an Ethernet node that falls back to Wi-Fi and then
  // fails back keeps asking the Wi-Fi network's DNS server. When the two are on
  // different subnets that server is unreachable from Ethernet, and the node
  // reads as connected while every broker and NTP hostname fails to resolve,
  // until Ethernet's own DHCP renewal happens to fix it hours later.
  //
  // Both halves run through esp_netif_tcpip_exec() because lwIP's DNS functions
  // belong to the TCP/IP thread, and these are called from the Arduino event
  // task (Ethernet GOT_IP) and the MQTT task (Wi-Fi edge, and select()). That
  // also serializes the snapshot itself, so it needs no atomics. Neither caller
  // is the TCP/IP thread, so the call cannot deadlock on itself.
  //
  // The whole ip_addr_t is kept, not an IPv4 word: these builds compile lwIP
  // with IPv6 on, and reinterpreting a v6 server as v4 would install four
  // meaningless bytes as a resolver. (RDNSS is disabled here, so a v6 server
  // should never appear — storing the tagged value means it stays correct if
  // that ever changes.)
  static esp_err_t snapshotDnsOnTcpipThread(void* ctx) {
    NetworkLinkBase* self = static_cast<NetworkLinkBase*>(ctx);
    bool any = false;
    for (int i = 0; i < kDnsServers; i++) {
      const ip_addr_t* server = dns_getserver(i);
      self->_dns_snapshot[i] = (server != nullptr) ? *server : *IP_ADDR_ANY;
      if (!ip_addr_isany_val(self->_dns_snapshot[i])) any = true;
    }
    // A lease that carried no resolver at all (static configuration, or a
    // server that offered none) must not be remembered as "this medium's DNS is
    // nothing" — restoring that would wipe a working resolver for no gain.
    if (any) self->_dns_captured = true;
    return ESP_OK;
  }

  static esp_err_t restoreDnsOnTcpipThread(void* ctx) {
    NetworkLinkBase* self = static_cast<NetworkLinkBase*>(ctx);
    if (!self->_dns_captured) return ESP_OK;
    // Every slot is written, empty ones included: returning to a network with
    // one server must not leave the other medium's second server behind as a
    // fallback that only fails slowly.
    for (int i = 0; i < kDnsServers; i++) {
      dns_setserver(i, &self->_dns_snapshot[i]);
    }
    return ESP_OK;
  }

 public:
  void snapshotDns() { esp_netif_tcpip_exec(snapshotDnsOnTcpipThread, this); }

  // "none" until this medium has held a lease that carried a resolver.
  void formatLeaseDns(char* out, size_t out_size) const {
    struct Copy {
      const NetworkLinkBase* self;
      ip_addr_t servers[kDnsServers];
      bool captured;
    } copy = {this, {}, false};
    esp_netif_tcpip_exec([](void* ctx) -> esp_err_t {
      Copy* c = static_cast<Copy*>(ctx);
      c->captured = c->self->_dns_captured;
      for (int i = 0; i < kDnsServers; i++) c->servers[i] = c->self->_dns_snapshot[i];
      return ESP_OK;
    }, &copy);
    if (!copy.captured) {
      snprintf(out, out_size, "none");
      return;
    }
    formatDnsList(out, out_size, copy.servers, kDnsServers);
  }

  void formatDnsFor(char* reply, size_t reply_size, IPAddress gateway) const {
    char current[64];
    char lease[64];
    formatCurrentDnsServers(current, sizeof(current));
    formatLeaseDns(lease, sizeof(lease));
    snprintf(reply, reply_size, "> dns:%s gw:%s lease:%s",
             current, gateway.toString().c_str(), lease);
  }

  // A medium that has never held a lease with a resolver leaves the current one
  // alone rather than blanking it.
  void restoreDns() { esp_netif_tcpip_exec(restoreDnsOnTcpipThread, this); }

};

#ifndef NETWORK_ETHERNET_ONLY
class WiFiNetworkLink final : public NetworkLinkBase {
  bool _event_registered = false;
  char _hostname[32] = {};
  char _ssid[33] = {};
  char _password[65] = {};
  unsigned long _last_reconnect_attempt = 0;
  uint8_t _reconnect_backoff_attempt = 0;
  // Set by the WiFi event task, consumed by maintain().
  std::atomic<bool> _prompt_reconnect_pending{false};
  std::atomic<bool> _prompt_reconnect_used{false};  // one per outage
  // The CLI (loop task), maintain() (MQTT task) and the WiFi event task all
  // apply; the lock keeps a delayed apply from restoring an older value.
  std::mutex _tx_power_mutex;
  uint8_t _tx_power_stored = WifiTxPowerPolicy::kBoardDefault;

  mutable portMUX_TYPE _stall_mux = portMUX_INITIALIZER_UNLOCKED;
  LinkStallPolicy::State _stall;
  bool _stall_has_ip = false;
  bool _stall_reconnect_pending = false;
  std::mutex _stall_switch_mutex;
  uint8_t _stall_switch_locks = 0;

  void setStallLinkState(bool has_ip) {
    portENTER_CRITICAL(&_stall_mux);
    if (has_ip != _stall_has_ip) LinkStallPolicy::noteLinkUp(_stall);
    _stall_has_ip = has_ip;
    portEXIT_CRITICAL(&_stall_mux);
  }

  bool startStallRecovery(uint32_t now_ms) {
    std::lock_guard<std::mutex> lock(_stall_switch_mutex);
    const bool connected = isConnected();
    portENTER_CRITICAL(&_stall_mux);
    const uint32_t now = millis();
    const bool due = LinkStallPolicy::recoveryDue(
        _stall, now, connected && _stall_has_ip, _stall_switch_locks != 0);
    const auto previous = _stall;
    if (due) LinkStallPolicy::noteRecovery(_stall, now);
    const uint32_t backoff = LinkStallPolicy::recoveryBackoffMs(_stall);
    portEXIT_CRITICAL(&_stall_mux);

    if (!due) return false;
    _stall_reconnect_pending = WiFi.disconnect();
    _last_reconnect_attempt = now_ms;
    NETWORK_DEBUG_PRINTLN("WiFi stall recovery: failures=%u window=%lus next=%lus",
                          (unsigned)previous.failures,
                          (unsigned long)((uint32_t)(now - previous.first_failure_ms) / 1000),
                          (unsigned long)(backoff / 1000));
    return _stall_reconnect_pending;
  }

#ifdef MQTT_WIFI_TX_POWER
  static constexpr int32_t kBuildTxPowerQdbm = (int32_t)MQTT_WIFI_TX_POWER;
#else
  static constexpr int32_t kBuildTxPowerQdbm = WifiTxPowerPolicy::kFallbackQdbm;
#endif

  static int8_t readTxPower() {
    if (WiFi.getMode() == WIFI_MODE_NULL) return -1;
    int8_t qdbm = -1;
    return esp_wifi_get_max_tx_power(&qdbm) == ESP_OK ? qdbm : -1;
  }

  // Called directly rather than through WiFi.setTxPower(): wifi_power_t differs
  // between Arduino-ESP32 2.x and 3.x, and the readback is the only record of
  // what the chip actually quantized the request to.
  int8_t applyTxPowerLocked() {
    if (WiFi.getMode() == WIFI_MODE_NULL) return WifiTxPowerPolicy::kNotRunning;
    const int8_t requested =
        WifiTxPowerPolicy::qdbmFor(_tx_power_stored, kBuildTxPowerQdbm);
    const esp_err_t set_result = esp_wifi_set_max_tx_power(requested);
    const int8_t applied = readTxPower();
    NETWORK_DEBUG_PRINTLN("WiFi TX power: requested %d, applied %d qdBm (err=%d)",
                          (int)requested, (int)applied, (int)set_result);
    // A failed set leaves the old cap, which the readback would pass off as
    // the new one.
    return set_result == ESP_OK ? applied : WifiTxPowerPolicy::kApplyFailed;
  }

  int8_t applyTxPower() {
    std::lock_guard<std::mutex> lock(_tx_power_mutex);
    return applyTxPowerLocked();
  }

  // One mapping for startup, reconnect and CLI (see WifiPowerSavePolicy). The
  // stored default is `none`; `min` means MIN_MODEM here exactly as the CLI
  // says it does. Mapping the stored value locally is what let a node set to
  // `min` silently run with power save off after its first reconnect.
  void applyPowerPrefs(uint8_t wifi_power_save) {
    static_assert((int)WifiPowerSavePolicy::kModeNone == (int)WIFI_PS_NONE, "wifi_ps_type_t drift");
    static_assert((int)WifiPowerSavePolicy::kModeMinModem == (int)WIFI_PS_MIN_MODEM, "wifi_ps_type_t drift");
    static_assert((int)WifiPowerSavePolicy::kModeMaxModem == (int)WIFI_PS_MAX_MODEM, "wifi_ps_type_t drift");
    esp_wifi_set_ps((wifi_ps_type_t)WifiPowerSavePolicy::modeFor(wifi_power_save));
    // Read back rather than logging what we asked for: this is the only place
    // the mode is observable on a running node, and the setting used to change
    // meaning between the CLI and this path.
    wifi_ps_type_t applied = WIFI_PS_NONE;
    esp_wifi_get_ps(&applied);
    NETWORK_DEBUG_PRINTLN("WiFi power save: %s (mode=%d)",
                          WifiPowerSavePolicy::nameFor(wifi_power_save), (int)applied);
    // Kept after association as well as at start: some Arduino/IDF versions
    // reset the cap when the station (re)starts or the country is applied.
    applyTxPower();
  }

 public:
  const char* mediumName() const override { return "wifi"; }
  NetworkMedium medium() const override { return NetworkMedium::WiFi; }

  void lockSwitching() override {
    std::lock_guard<std::mutex> lock(_stall_switch_mutex);
    if (_stall_switch_locks < UINT8_MAX) ++_stall_switch_locks;
  }

  void unlockSwitching() override {
    std::lock_guard<std::mutex> lock(_stall_switch_mutex);
    if (_stall_switch_locks > 0) --_stall_switch_locks;
  }

  void noteResolveFailure(bool corroborates) override {
    portENTER_CRITICAL(&_stall_mux);
    if (_stall_has_ip) LinkStallPolicy::noteFailure(_stall, millis(), corroborates);
    portEXIT_CRITICAL(&_stall_mux);
  }

  void noteNetworkProof() override {
    portENTER_CRITICAL(&_stall_mux);
    if (_stall_has_ip) LinkStallPolicy::noteProof(_stall);
    portEXIT_CRITICAL(&_stall_mux);
  }

#ifdef TEST_LINK_STALL
  bool testLinkStall() override {
    if (!isConnected()) return false;
    return esp_netif_tcpip_exec([](void*) -> esp_err_t {
      ip_addr_t blackhole;
      IP_ADDR4(&blackhole, 192, 0, 2, 1);
      dns_setserver(0, &blackhole);
      for (int i = 1; i < DNS_MAX_SERVERS; ++i) dns_setserver(i, IP_ADDR_ANY);
      return ESP_OK;
    }, nullptr) == ESP_OK;
  }
#endif

  int8_t setWifiTxPower(uint8_t stored) override {
    std::lock_guard<std::mutex> lock(_tx_power_mutex);
    _tx_power_stored = stored;
    return applyTxPowerLocked();
  }
  int8_t reapplyWifiTxPower() override { return applyTxPower(); }
  int8_t appliedWifiTxPower() const override { return readTxPower(); }
  bool prepareWifiForAp() override {
    const bool started = WiFi.getMode() == WIFI_MODE_NULL && WiFi.mode(WIFI_STA);
    applyTxPower();
    return started;
  }
  const char* statusName() const override {
    switch (WiFi.status()) {
      case WL_CONNECTED: return "connected";
      case WL_NO_SSID_AVAIL: return "no_ssid";
      case WL_CONNECT_FAILED: return "connect_failed";
      case WL_CONNECTION_LOST: return "connection_lost";
      case WL_DISCONNECTED: return "disconnected";
      case 255: return "not_started";
      default: return "unknown";
    }
  }
  int statusCode() const override { return (int)WiFi.status(); }

  bool configValid(const char* wifi_ssid) const override {
    return wifi_ssid && wifi_ssid[0] != '\0';
  }

  const char* hostname() const override { return _hostname; }

  void setHostname(const char* hostname) override {
    strncpy(_hostname, hostname ? hostname : "", sizeof(_hostname) - 1);
    _hostname[sizeof(_hostname) - 1] = '\0';
  }

  void updateWifiCredentials(const char* wifi_ssid, const char* wifi_password) override {
    strncpy(_ssid, wifi_ssid ? wifi_ssid : "", sizeof(_ssid) - 1);
    _ssid[sizeof(_ssid) - 1] = '\0';
    strncpy(_password, wifi_password ? wifi_password : "", sizeof(_password) - 1);
    _password[sizeof(_password) - 1] = '\0';
  }

  bool begin(const char* wifi_ssid, const char* wifi_password) override {
    if (!configValid(wifi_ssid)) return false;
    updateWifiCredentials(wifi_ssid, wifi_password);

    // Arduino-ESP32 applies this stored value when it creates the STA netif.
    // It must be set before WiFi.mode()/begin() for the first DHCP exchange.
    if (_hostname[0] != '\0') WiFi.setHostname(_hostname);
    WiFi.mode(WIFI_STA);
    // WiFi.mode() returns early when the STA is already up (e.g. after a WebConfig AP),
    // and the cached name is only copied at STA start; set it on the live netif too.
    if (_hostname[0] != '\0') {
      esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
      if (sta) esp_netif_set_hostname(sta, _hostname);
    }
    WiFi.setAutoReconnect(true);
    // Scan every channel and join the strongest AP; the default takes the first one found.
    WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
    WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
    // Before WiFi.begin() so association and the handshake honor the cap too.
    applyTxPower();

    static_assert(MQTTConnectionPolicy::kWifiReasonAssocLeave == WIFI_REASON_ASSOC_LEAVE, "wifi reason drift");
    if (!_event_registered) {
      WiFi.onEvent([this](WiFiEvent_t event, WiFiEventInfo_t info) {
        switch (event) {
          // Applied from the event task as well as maintain(): its 10 s
          // sampling misses a quick auto-reconnect, and association may
          // reset the cap. GOT_IP repeats it in case CONNECTED raced it.
          case ARDUINO_EVENT_WIFI_STA_CONNECTED:
            setStallLinkState(false);
            applyTxPower();
            break;
          case ARDUINO_EVENT_WIFI_STA_GOT_IP:
            setStallLinkState(true);
            applyTxPower();
            NETWORK_DEBUG_PRINTLN("WiFi connected: %s (AP %s, ch %d, %d dBm)",
                IPAddress(info.got_ip.ip_info.ip.addr).toString().c_str(),
                WiFi.BSSIDstr().c_str(), (int)WiFi.channel(), (int)WiFi.RSSI());
            noteConnected(millis());
            _reconnect_backoff_attempt = 0;
            _prompt_reconnect_pending.store(false, std::memory_order_relaxed);
            _prompt_reconnect_used.store(false, std::memory_order_relaxed);
            break;
          case ARDUINO_EVENT_WIFI_STA_LOST_IP:
            setStallLinkState(false);
            break;
          case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
            setStallLinkState(false);
            noteDisconnected(millis(), info.wifi_sta_disconnected.reason);
            NETWORK_DEBUG_PRINTLN("WiFi disconnected: reason %d",
                                  info.wifi_sta_disconnected.reason);
            if (MQTTConnectionPolicy::wifiPromptReconnectWanted(info.wifi_sta_disconnected.reason) &&
                !_prompt_reconnect_used.exchange(true, std::memory_order_relaxed)) {
              _prompt_reconnect_pending.store(true, std::memory_order_relaxed);
            }
            break;
          default:
            break;
        }
      });
      _event_registered = true;
    }

    // Preserve the existing restart behavior: MQTT stop leaves the station up,
    // and begin() must not force a disconnect that races the first DNS lookup.
    if (!isConnected()) {
      WiFi.begin(_ssid, _password);
    } else {
      setStallLinkState(true);
      noteConnected(millis());
    }
    return true;
  }

  NetworkTransition maintain(uint32_t now_ms, uint8_t wifi_power_save) override {
    const bool connected = isConnected();
    if (connected && connectedAtMillis() == 0) noteConnected(now_ms);

    if (!_status_initialized) {
      _last_connected = connected;
      _status_initialized = true;
      setOutage(AlertFaultPolicy::applyWifiStatus(
          now_ms, connected, outage(), false));
      // Already associated when the link started (end()/begin() leaves STA up):
      // there is no connect transition below to carry the setting, so apply it
      // here or the node keeps running whatever mode was set before.
      if (connected) {
        applyPowerPrefs(wifi_power_save);
        snapshotDns();
      }
    }

    // The WiFi stack does not retry after this disconnect reason, so do it here, once per outage.
    if (_prompt_reconnect_pending.load(std::memory_order_relaxed) &&
        (uint32_t)(now_ms - _last_disconnect_time.load(std::memory_order_relaxed)) >=
            MQTTConnectionPolicy::kWifiPromptReconnectDelayMs) {
      _prompt_reconnect_pending.store(false, std::memory_order_relaxed);
      if (!connected && _ssid[0] != '\0' && WiFi.getAutoReconnect()) {
        NETWORK_DEBUG_PRINTLN("WiFi reconnecting: reason %d is not retried by the WiFi stack",
                              (int)_last_disconnect_reason.load(std::memory_order_relaxed));
        _last_reconnect_attempt = now_ms;
        WiFi.disconnect();
        WiFi.begin(_ssid, _password);
      }
    }

    if (_stall_reconnect_pending && connected &&
        (uint32_t)(now_ms - _last_reconnect_attempt) >=
            MQTTConnectionPolicy::kWifiPromptReconnectDelayMs) {
      _stall_reconnect_pending = false;
    }
    if (_stall_reconnect_pending) {
      if (connected) return NetworkTransition::None;
      // Let the bridge see the down edge before starting the new association.
      if (!_last_connected) {
        _stall_reconnect_pending = false;
        _last_reconnect_attempt = now_ms;
        if (_ssid[0] != '\0') WiFi.begin(_ssid, _password);
        return NetworkTransition::None;
      }
    } else if (connected && _last_connected && _ssid[0] != '\0' &&
               startStallRecovery(now_ms)) {
      return NetworkTransition::None;
    }

    // Report the up edge at once: a poll-delayed one lands mid slot startup and stalls the next slot.
    const bool up_edge = connected && !_last_connected;
    if (!up_edge && !_stall_reconnect_pending &&
        (uint32_t)(now_ms - _last_status_check) <= 10000) {
      if (connected && outage().down) noteConnected(now_ms);
      return NetworkTransition::None;
    }
    _last_status_check = now_ms;

    if (connected) {
      const bool transitioned = !_last_connected;
      if (transitioned) {
        setOutage(AlertFaultPolicy::applyWifiStatus(
            now_ms, true, outage(), true));
        _connected_at.store(now_ms, std::memory_order_relaxed);
        _reconnect_backoff_attempt = 0;
        applyPowerPrefs(wifi_power_save);
        snapshotDns();
      }
      _last_connected = true;
      return transitioned ? NetworkTransition::Up : NetworkTransition::None;
    }

    AlertFaultPolicy::OutageSnapshot snapshot = AlertFaultPolicy::applyWifiStatus(
        now_ms, false, outage(), true);
    setOutage(snapshot);
    const bool transitioned = _last_connected;
    if (transitioned) {
      _connected_at.store(0, std::memory_order_relaxed);
    } else if (snapshot.down && _ssid[0] != '\0' && MQTTConnectionPolicy::wifiReconnectDue(
                   now_ms, snapshot.started_ms, (uint32_t)_last_reconnect_attempt,
                   _reconnect_backoff_attempt)) {
      _last_reconnect_attempt = now_ms;
      _reconnect_backoff_attempt =
          MQTTConnectionPolicy::nextWifiBackoffAttempt(_reconnect_backoff_attempt);
      WiFi.disconnect();
      WiFi.begin(_ssid, _password);
    }
    _last_connected = false;
    return transitioned ? NetworkTransition::Down : NetworkTransition::None;
  }

  bool isConnected() const override { return WiFi.status() == WL_CONNECTED; }
  IPAddress localIP() const override { return WiFi.localIP(); }
  int rssi() const override { return isConnected() ? WiFi.RSSI() : INT_MIN; }
  bool resolveHost(const char* hostname, IPAddress& address) const override {
    return WiFi.hostByName(hostname, address);
  }
  void formatDiagnostics(char* reply, size_t reply_size) const override {
    portENTER_CRITICAL(&_stall_mux);
    const uint32_t recoveries = _stall.recoveries;
    const uint32_t last_recovery = _stall.last_recovery_ms;
    portEXIT_CRITICAL(&_stall_mux);

    char age[18] = {};
    if (recoveries != 0) {
      snprintf(age, sizeof(age), "/%lus ago",
               (unsigned long)((uint32_t)(millis() - last_recovery) / 1000));
    }
    snprintf(reply, reply_size,
             "> why:ethernet-not-enabled selected:wifi\n"
             "wifi:state:%s ip:%s stall:%lu%s",
             statusName(),
             localIP().toString().c_str(), (unsigned long)recoveries, age);
  }
  void formatDns(char* reply, size_t reply_size) const override {
    formatDnsFor(reply, reply_size, WiFi.gatewayIP());
  }
  IPAddress gatewayIP() const override { return WiFi.gatewayIP(); }
};

#endif

#if defined(NETWORK_PREFER_ETHERNET) || defined(NETWORK_ETHERNET_ONLY)
class EthernetNetworkLink final : public NetworkLinkBase {
 public:
  enum class EventState : uint8_t {
    None,
    Started,
    LinkDown,
    LinkUp,
    GotIp,
    Stopped,
  };

 private:
  std::atomic<bool> _started{false};
  bool _event_registered = false;
  char _hostname[32] = {};
  std::atomic<uint8_t> _event_state{static_cast<uint8_t>(EventState::None)};

 public:
  const char* mediumName() const override { return "ethernet"; }
  NetworkMedium medium() const override { return NetworkMedium::Ethernet; }
  const char* statusName() const override {
    return isConnected() ? "connected" : "disconnected";
  }
  int statusCode() const override { return isConnected() ? 1 : 0; }
  bool configValid(const char*) const override { return true; }

  const char* hostname() const override { return _hostname; }

  void setHostname(const char* hostname) override {
    strncpy(_hostname, hostname ? hostname : "", sizeof(_hostname) - 1);
    _hostname[sizeof(_hostname) - 1] = '\0';
  }

  bool begin(const char*, const char*) override {
    if (_started.load(std::memory_order_acquire)) return true;
#ifdef NETWORK_ETHERNET_ONLY
    if (!_event_registered) {
      Network.onEvent([this](arduino_event_id_t event, arduino_event_info_t) {
#else
    // DNS and WiFiClientSecure are transport-neutral sockets in this Arduino
    // core, but their hostname path still uses WiFiGeneric's event group.
    // Initialize that shared runtime without enabling or associating Wi-Fi.
    tcpipInit();
    if (!_event_registered) {
      WiFi.onEvent([this](WiFiEvent_t event, WiFiEventInfo_t) {
#endif
        switch (event) {
          case ARDUINO_EVENT_ETH_START:
            _event_state.store(static_cast<uint8_t>(EventState::Started),
                               std::memory_order_relaxed);
            break;
          case ARDUINO_EVENT_ETH_CONNECTED:
            _event_state.store(static_cast<uint8_t>(EventState::LinkUp),
                               std::memory_order_relaxed);
            break;
          case ARDUINO_EVENT_ETH_GOT_IP:
            _event_state.store(static_cast<uint8_t>(EventState::GotIp),
                               std::memory_order_relaxed);
            noteConnected(millis());
            // Taken here rather than at the maintain() edge: this is the moment
            // the lease installed the resolver, before a Wi-Fi fallback lease
            // can overwrite it.
            snapshotDns();
            break;
          case ARDUINO_EVENT_ETH_DISCONNECTED:
            _event_state.store(static_cast<uint8_t>(EventState::LinkDown),
                               std::memory_order_relaxed);
            // Ethernet has no 802.11 reason code; zero means unavailable.
            noteDisconnected(millis(), 0);
            _connected_at.store(0, std::memory_order_relaxed);
            break;
          case ARDUINO_EVENT_ETH_STOP:
            _event_state.store(static_cast<uint8_t>(EventState::Stopped),
                               std::memory_order_relaxed);
            break;
          default:
            break;
        }
      });
      _event_registered = true;
    }
    _event_state.store(static_cast<uint8_t>(EventState::None),
                       std::memory_order_relaxed);
#ifdef NETWORK_ETHERNET_ONLY
    const bool started = board.startEthernet(_hostname);
#else
    const bool started = beginConfiguredCH390(_hostname);
#endif
    _started.store(started, std::memory_order_release);
    if (started && isConnected()) noteConnected(millis());
    return started;
  }

#ifdef NETWORK_ETHERNET_ONLY
  // Boot owns link startup so first-run WebConfig can use the DHCP lease.
  bool isAutomatic() const override { return true; }
  bool bootstrap(const char*, const char*, uint32_t wait_ms) override {
    if (!begin(nullptr, nullptr)) return false;
    const uint32_t start = millis();
    while (!isConnected() && millis() - start < wait_ms) delay(50);
    return isConnected();
  }
#else
  bool restart() {
    CH390.end();
    _started.store(false, std::memory_order_release);
    // Preserve status/outage history across attempts. maintain() observes the
    // resulting edge in this same task iteration, so a retry cannot reset a
    // prolonged-down alert timer or hide a previously connected transition.
    return begin(nullptr, nullptr);
  }
#endif

  NetworkTransition maintain(uint32_t now_ms, uint8_t) override {
    const bool connected = isConnected();
    if (!_status_initialized) {
      _last_connected = connected;
      _status_initialized = true;
      setOutage(AlertFaultPolicy::applyWifiStatus(
          now_ms, connected, outage(), false));
      if (connected) {
        noteConnected(now_ms);
        snapshotDns();
      }
      return NetworkTransition::None;
    }

    if (connected == _last_connected) {
      if (connected && outage().down) noteConnected(now_ms);
      return NetworkTransition::None;
    }

    _last_connected = connected;
    if (connected) {
      _connected_at.store(now_ms, std::memory_order_relaxed);
      setOutage(AlertFaultPolicy::applyWifiStatus(
          now_ms, true, outage(), true));
      snapshotDns();
      return NetworkTransition::Up;
    }

    const bool outage_was_down = outage().down;
    _connected_at.store(0, std::memory_order_relaxed);
    AlertFaultPolicy::OutageSnapshot snapshot = AlertFaultPolicy::applyWifiStatus(
        now_ms, false, outage(), true);
    setOutage(snapshot);
    if (!outage_was_down) {
      _last_disconnect_time.store(now_ms, std::memory_order_relaxed);
    }
    return NetworkTransition::Down;
  }

#ifdef NETWORK_ETHERNET_ONLY
  bool isConnected() const override {
    return _started.load(std::memory_order_acquire) && ETH.connected() && ETH.hasIP();
  }
  IPAddress localIP() const override { return ETH.localIP(); }
  IPAddress gatewayIP() const override { return ETH.gatewayIP(); }
  bool resolveHost(const char* hostname, IPAddress& address) const override {
    return Network.hostByName(hostname, address) == 1;
  }
#else
  bool isConnected() const override {
    // The driver checks for a cached IP only. A disconnect can precede
    // expiry of that lease, so honor the physical down event immediately.
    const EventState state = eventState();
    return _started.load(std::memory_order_acquire) &&
           state != EventState::LinkDown && state != EventState::Stopped && CH390.isConnected();
  }
  IPAddress localIP() const override { return CH390.localIP(); }
  IPAddress gatewayIP() const override { return CH390.gatewayIP(); }
  bool resolveHost(const char* hostname, IPAddress& address) const override {
    // Arduino's hostByName is a thin wrapper over the process-wide lwIP resolver;
    // DNS follows the selected esp_netif even though this entry point is named WiFi.
    return WiFi.hostByName(hostname, address);
  }
#endif
  int rssi() const override { return INT_MIN; }
  void formatDiagnostics(char* reply, size_t reply_size) const override {
    snprintf(reply, reply_size, "> ethernet:%s ip=%s",
             statusName(), localIP().toString().c_str());
  }
  void formatDns(char* reply, size_t reply_size) const override {
    formatDnsFor(reply, reply_size, gatewayIP());
  }
#if defined(NETWORK_PREFER_ETHERNET)

  EventState eventState() const {
    return static_cast<EventState>(
        _event_state.load(std::memory_order_relaxed));
  }
  bool started() const { return _started.load(std::memory_order_acquire); }
  bool sampleLink(bool& known) const {
    known = false;
    if (!_started.load(std::memory_order_acquire)) return false;

    // IEEE 802.3 BMSR link status is latch-low. Read it twice so the second
    // value is the current carrier state rather than a remembered link flap.
    (void)CH390.readPHY(0x01);
    const uint32_t bmsr = CH390.readPHY(0x01) & 0xffffu;
    if (bmsr != 0 && bmsr != 0xffffu) {
      known = true;
      return (bmsr & (1u << 2)) != 0;
    }

    // A failed/unsupported direct PHY read can still use the driver's events.
    const EventState state = eventState();
    known = state == EventState::LinkDown || state == EventState::LinkUp ||
            state == EventState::GotIp || state == EventState::Stopped;
    return state == EventState::LinkUp || state == EventState::GotIp;
  }
  bool linkUp() const {
    bool known = false;
    return sampleLink(known);
  }
  const char* eventName() const {
    switch (eventState()) {
      case EventState::None: return "none";
      case EventState::Started: return "started";
      case EventState::LinkDown: return "link-down";
      case EventState::LinkUp: return "link-up";
      case EventState::GotIp: return "got-ip";
      case EventState::Stopped: return "stopped";
    }
    return "unknown";
  }
#endif
};
#endif

#if defined(NETWORK_PREFER_ETHERNET)
class AutomaticNetworkLink final : public NetworkLink {
  NetworkPolicy::Endpoint _previous_endpoint{};  // MQTT task only
  EthernetNetworkLink _ethernet;
  WiFiNetworkLink _wifi;
  std::atomic<NetworkMedium> _selected{NetworkMedium::None};
  std::atomic<bool> _ethernet_started{false};
  std::atomic<bool> _wifi_started{false};
  char _wifi_ssid[33] = {};
  char _wifi_password[65] = {};
  std::atomic<uint32_t> _ethernet_stable_since{0};
  std::atomic<uint32_t> _selected_down_since{0};
  std::atomic<uint32_t> _last_ethernet_init_attempt{0};
  std::atomic<uint8_t> _ethernet_retry_attempt{0};
  std::atomic<uint32_t> _ethernet_no_ip_since{0};
  std::atomic<uint8_t> _switch_locks{0};
  std::atomic<bool> _switch_in_progress{false};
  std::atomic<bool> _ethernet_seen{false};  // held a lease at least once this boot

  // Ethernet is the primary for alerts once it has carried traffic, or when it
  // is the only configured medium; a Wi-Fi-only install keeps Wi-Fi alerts.
  bool ethernetIsAlertPrimary() const {
    return _ethernet_seen.load(std::memory_order_acquire) || !wifiConfigured();
  }

  NetworkLink& selectedInterface(NetworkMedium selected) {
    return selected == NetworkMedium::Ethernet
        ? static_cast<NetworkLink&>(_ethernet)
        : static_cast<NetworkLink&>(_wifi);
  }
  const NetworkLink& selectedInterface(NetworkMedium selected) const {
    return selected == NetworkMedium::Ethernet
        ? static_cast<const NetworkLink&>(_ethernet)
        : static_cast<const NetworkLink&>(_wifi);
  }

  bool wifiConfigured() const { return _wifi_ssid[0] != '\0'; }

  void rememberWifi(const char* ssid, const char* password) {
    strncpy(_wifi_ssid, ssid ? ssid : "", sizeof(_wifi_ssid) - 1);
    _wifi_ssid[sizeof(_wifi_ssid) - 1] = '\0';
    strncpy(_wifi_password, password ? password : "", sizeof(_wifi_password) - 1);
    _wifi_password[sizeof(_wifi_password) - 1] = '\0';
  }

  void startWifiFallback() {
    if (_wifi_started.load(std::memory_order_acquire) || !wifiConfigured()) return;
    _wifi_started.store(_wifi.begin(_wifi_ssid, _wifi_password),
                        std::memory_order_release);
  }

  // Lock and mutation each publish one flag then read the other; seq_cst keeps
  // both sides from missing each other.
  bool beginUnlockedMutation() {
    bool expected = false;
    if (!_switch_in_progress.compare_exchange_strong(expected, true)) {
      return false;
    }
    if (_switch_locks.load() != 0) {
      _switch_in_progress.store(false, std::memory_order_release);
      return false;
    }
    return true;
  }

  void endUnlockedMutation() {
    _switch_in_progress.store(false, std::memory_order_release);
  }

  bool selectIfUnlocked(NetworkMedium medium) {
    if (!beginUnlockedMutation()) return false;
    select(medium);
    endUnlockedMutation();
    return true;
  }

  void startWifiFallbackIfUnlocked() {
    if (!beginUnlockedMutation()) return;
    startWifiFallback();
    endUnlockedMutation();
  }

  void select(NetworkMedium medium) {
    if (medium == NetworkMedium::Ethernet) {
      // ESP-IDF gives Wi-Fi a higher default-route priority than Ethernet.
      // Keep only the selected STA associated so sockets cannot silently stay
      // on Wi-Fi after the manager has declared Ethernet active.
      WiFi.setAutoReconnect(false);
      WiFi.disconnect(false, false);
      _wifi_started.store(false, std::memory_order_release);
    }
    _selected_down_since.store(0, std::memory_order_relaxed);
    _selected.store(medium, std::memory_order_release);
    // Put back the resolver this medium leased. lwIP's server list is global,
    // so whichever medium leased last still owns it here (see snapshotDns()).
    if (medium == NetworkMedium::Ethernet) {
      _ethernet.restoreDns();
    } else if (medium == NetworkMedium::WiFi) {
      _wifi.restoreDns();
    }
  }

  bool startOrRetryEthernet(uint32_t now_ms, bool restart) {
    const bool started = restart ? _ethernet.restart()
                                 : _ethernet.begin(nullptr, nullptr);
    _last_ethernet_init_attempt.store(now_ms, std::memory_order_relaxed);
    _ethernet_started.store(started, std::memory_order_release);
    if (started) {
      _ethernet_retry_attempt.store(0, std::memory_order_relaxed);
    } else {
      uint8_t attempt = _ethernet_retry_attempt.load(std::memory_order_relaxed);
      if (attempt != UINT8_MAX) ++attempt;
      _ethernet_retry_attempt.store(attempt, std::memory_order_relaxed);
    }
    return started;
  }

 public:
  const char* mediumName() const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    if (selected == NetworkMedium::Ethernet) return "ethernet";
    if (selected == NetworkMedium::WiFi) return "wifi";
    return "none";
  }
  NetworkMedium medium() const override {
    return _selected.load(std::memory_order_acquire);
  }
  const char* statusName() const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    return selected == NetworkMedium::None ? "not_selected"
                                            : selectedInterface(selected).statusName();
  }
  int statusCode() const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    return selected == NetworkMedium::None ? 0
                                           : selectedInterface(selected).statusCode();
  }
  bool configValid(const char* wifi_ssid) const override {
    // Hardware availability and stored credentials are configuration. Current
    // link/DHCP state is runtime state and must not permanently suppress the
    // MQTT task that monitors for a late cable or lease.
    (void)wifi_ssid;
    return true;
  }
  bool isAutomatic() const override { return true; }

  void updateWifiCredentials(const char* wifi_ssid, const char* wifi_password) override {
    rememberWifi(wifi_ssid, wifi_password);
    _wifi.updateWifiCredentials(_wifi_ssid, _wifi_password);
  }

  const char* hostname() const override { return _ethernet.hostname(); }

  void setHostname(const char* hostname) override {
    // Whichever medium wins now or during a later failover presents the same
    // stable DHCP identity to the LAN.
    _ethernet.setHostname(hostname);
    _wifi.setHostname(hostname);
  }

  // The fallback STA and the setup AP share one radio, so the cap goes to the
  // Wi-Fi link whichever medium is selected.
  int8_t setWifiTxPower(uint8_t stored) override { return _wifi.setWifiTxPower(stored); }
  int8_t reapplyWifiTxPower() override { return _wifi.reapplyWifiTxPower(); }
  int8_t appliedWifiTxPower() const override { return _wifi.appliedWifiTxPower(); }
  bool prepareWifiForAp() override { return _wifi.prepareWifiForAp(); }

  bool begin(const char* wifi_ssid, const char* wifi_password) override {
    rememberWifi(wifi_ssid, wifi_password);
    if (!_ethernet_started.load(std::memory_order_acquire)) {
      const uint32_t now_ms = millis();
      const uint8_t attempt =
          _ethernet_retry_attempt.load(std::memory_order_relaxed);
      if (NetworkPolicy::ethernetInitRetryDue(
              attempt, now_ms,
              _last_ethernet_init_attempt.load(std::memory_order_relaxed)) &&
          beginUnlockedMutation()) {
        startOrRetryEthernet(now_ms, attempt != 0);
        endUnlockedMutation();
      }
    }
    // bootstrap() owns the initial choice. MQTT begin() is intentionally
    // idempotent and cannot demote a boot-selected Ethernet link because of a
    // momentary status sample between tasks.
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    if (selected == NetworkMedium::None) {
      if (_ethernet.isConnected()) {
        select(NetworkMedium::Ethernet);
      } else if (wifiConfigured()) {
        startWifiFallback();
        _selected.store(NetworkMedium::WiFi, std::memory_order_release);
      }
    } else if (selected == NetworkMedium::WiFi) {
      startWifiFallback();
    }
    return _ethernet_started.load(std::memory_order_acquire) ||
           _wifi_started.load(std::memory_order_acquire);
  }

  bool bootstrap(const char* wifi_ssid, const char* wifi_password,
                 uint32_t wait_ms) override {
    rememberWifi(wifi_ssid, wifi_password);
    if (!_ethernet_started.load(std::memory_order_acquire)) {
      startOrRetryEthernet(millis(), false);
    }

    const uint32_t started_at = millis();
    for (;;) {
      bool link_known = false;
      const bool link_up = _ethernet.sampleLink(link_known);
      if (!NetworkPolicy::ethernetBootProbePending(
              _ethernet_started.load(std::memory_order_acquire),
              _ethernet.isConnected(), link_known, link_up,
              (uint32_t)(millis() - started_at), wait_ms)) {
        break;
      }
      delay(25);
    }

    if (_ethernet.isConnected()) _ethernet_seen.store(true, std::memory_order_release);
    const NetworkMedium initial = NetworkPolicy::bootSelection(
        _ethernet.isConnected(), wifiConfigured());
    if (initial == NetworkMedium::Ethernet) {
      select(initial);
    } else {
      startWifiFallback();
      _selected.store(initial, std::memory_order_release);
    }
    return initial != NetworkMedium::None;
  }

  NetworkTransition maintain(uint32_t now_ms, uint8_t wifi_power_save) override {
    const NetworkTransition reported = maintainLinks(now_ms, wifi_power_save);
    const auto next = currentEndpoint();
    const auto transition = next.transitionFrom(_previous_endpoint, reported);
    _previous_endpoint = next;
    return transition;
  }

 private:
  NetworkTransition maintainLinks(uint32_t now_ms, uint8_t wifi_power_save) {
    bool ethernet_started = _ethernet_started.load(std::memory_order_acquire);
    const bool switching_locked =
        _switch_locks.load(std::memory_order_acquire) != 0;
    const bool ethernet_stopped =
        ethernet_started &&
        _ethernet.eventState() == EthernetNetworkLink::EventState::Stopped;
    if (ethernet_stopped) {
      _ethernet_started.store(false, std::memory_order_release);
      ethernet_started = false;
      if (_ethernet_retry_attempt.load(std::memory_order_relaxed) == 0) {
        _ethernet_retry_attempt.store(1, std::memory_order_relaxed);
        _last_ethernet_init_attempt.store(now_ms, std::memory_order_relaxed);
      }
    }
    const EthernetNetworkLink::EventState ethernet_event =
        _ethernet.eventState();
    const bool ethernet_link_up =
        ethernet_event == EthernetNetworkLink::EventState::LinkUp ||
        ethernet_event == EthernetNetworkLink::EventState::GotIp;
    if (ethernet_started && ethernet_link_up && !_ethernet.isConnected()) {
      if (_ethernet_no_ip_since.load(std::memory_order_relaxed) == 0) {
        uint32_t started_at = now_ms;
        if (started_at == 0) started_at = 1;
        _ethernet_no_ip_since.store(started_at, std::memory_order_relaxed);
      }
    } else {
      _ethernet_no_ip_since.store(0, std::memory_order_relaxed);
    }
    // Restarts rebuild the CH390 netif, so they take the same mutation gate as
    // a route switch: an OTA/WebConfig lock taken after the sample above wins.
    if (!switching_locked && NetworkPolicy::ethernetNoIpRecoveryDue(
            ethernet_started, ethernet_link_up, _ethernet.isConnected(),
            now_ms, _ethernet_no_ip_since.load(std::memory_order_relaxed)) &&
        beginUnlockedMutation()) {
      ethernet_started = startOrRetryEthernet(now_ms, true);
      _ethernet_no_ip_since.store(0, std::memory_order_relaxed);
      endUnlockedMutation();
    }
    if (!ethernet_started && !switching_locked) {
      const uint8_t attempt =
          _ethernet_retry_attempt.load(std::memory_order_relaxed);
      if (NetworkPolicy::ethernetInitRetryDue(
              attempt, now_ms,
              _last_ethernet_init_attempt.load(std::memory_order_relaxed)) &&
          beginUnlockedMutation()) {
        ethernet_started = startOrRetryEthernet(now_ms, true);
        endUnlockedMutation();
      }
    }

    const NetworkTransition ethernet_transition =
        _ethernet.maintain(now_ms, wifi_power_save);
    if (_ethernet.isConnected()) _ethernet_seen.store(true, std::memory_order_release);
    const bool wifi_started = _wifi_started.load(std::memory_order_acquire);
    const NetworkTransition wifi_transition = wifi_started
        ? _wifi.maintain(now_ms, wifi_power_save)
        : NetworkTransition::None;

    // Ethernet may recover while a Wi-Fi fallback is still associating. In
    // that sequence the selected enum never changes, but Wi-Fi would win
    // ESP-IDF's default-route priority once it came up. Tear the unused STA
    // down even without a selection edge, and force MQTT to reconnect if it
    // had already become reachable.
    NetworkMedium selected = _selected.load(std::memory_order_acquire);
    if (selected == NetworkMedium::Ethernet && _ethernet.isConnected() &&
        wifi_started) {
      const bool wifi_had_route = _wifi.isConnected();
      if (selectIfUnlocked(NetworkMedium::Ethernet) && wifi_had_route) {
        return NetworkTransition::Switched;
      }
    }

    if (_ethernet.isConnected()) {
      if (_ethernet_stable_since.load(std::memory_order_relaxed) == 0) {
        _ethernet_stable_since.store(now_ms, std::memory_order_relaxed);
      }
    } else {
      _ethernet_stable_since.store(0, std::memory_order_relaxed);
    }

    const bool selected_connected = isConnected();
    if (!selected_connected) {
      if (_selected_down_since.load(std::memory_order_relaxed) == 0) {
        _selected_down_since.store(now_ms, std::memory_order_relaxed);
      }
    } else {
      _selected_down_since.store(0, std::memory_order_relaxed);
    }

    const uint32_t selected_down_since =
        _selected_down_since.load(std::memory_order_relaxed);
    const uint32_t selected_down_ms = selected_down_since == 0
        ? 0 : (uint32_t)(now_ms - selected_down_since);
    selected = _selected.load(std::memory_order_acquire);
    if (selected == NetworkMedium::Ethernet && !_ethernet.isConnected() &&
        selected_down_ms >= NetworkPolicy::kEthernetDownGraceMs) {
      startWifiFallbackIfUnlocked();
    }

    const uint32_t ethernet_stable_since =
        _ethernet_stable_since.load(std::memory_order_relaxed);
    const uint32_t ethernet_stable_ms = ethernet_stable_since == 0
        ? 0 : (uint32_t)(now_ms - ethernet_stable_since);
    const bool selection_locked =
        _switch_locks.load(std::memory_order_acquire) != 0;
    const NetworkPolicy::AutomaticSelectionInput input = {
        selected, _ethernet.isConnected(),
        _wifi_started.load(std::memory_order_acquire) && _wifi.isConnected(),
        wifiConfigured(), selection_locked,
        ethernet_stable_ms, selected_down_ms};
    const NetworkMedium next = NetworkPolicy::automaticSelection(input);

    if (next != selected) {
      if (selectIfUnlocked(next)) {
        return selected == NetworkMedium::None ? NetworkTransition::Up
                                               : NetworkTransition::Switched;
      }
    }

    if (selected == NetworkMedium::Ethernet) return ethernet_transition;
    if (selected == NetworkMedium::WiFi) return wifi_transition;
    return NetworkTransition::None;
  }

 public:
  void lockSwitching() override {
    uint8_t value = _switch_locks.load(std::memory_order_relaxed);
    while (value != UINT8_MAX && !_switch_locks.compare_exchange_weak(
               value, static_cast<uint8_t>(value + 1))) {}
    while (_switch_in_progress.load()) delay(1);
  }
  void unlockSwitching() override {
    uint8_t value = _switch_locks.load(std::memory_order_relaxed);
    while (value != 0 && !_switch_locks.compare_exchange_weak(
               value, static_cast<uint8_t>(value - 1),
               std::memory_order_relaxed, std::memory_order_relaxed)) {}
  }

  bool isConnected() const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    return selected != NetworkMedium::None &&
           selectedInterface(selected).isConnected();
  }
  IPAddress localIP() const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    return selected == NetworkMedium::None ? IPAddress()
                                           : selectedInterface(selected).localIP();
  }
  IPAddress gatewayIP() const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    return gatewayIP(selected);
  }
  int rssi() const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    return selected == NetworkMedium::None ? INT_MIN
                                           : selectedInterface(selected).rssi();
  }
  bool resolveHost(const char* hostname, IPAddress& address) const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    return selected != NetworkMedium::None &&
           selectedInterface(selected).resolveHost(hostname, address);
  }
  void formatDiagnostics(char* reply, size_t reply_size) const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    const bool ethernet_started =
        _ethernet_started.load(std::memory_order_acquire);
    const bool wifi_started = _wifi_started.load(std::memory_order_acquire);
    const bool ethernet_connected = _ethernet.isConnected();
    bool ethernet_link_known = false;
    bool ethernet_link_up = _ethernet.sampleLink(ethernet_link_known);
    ethernet_link_known = ethernet_link_known || ethernet_connected;
    ethernet_link_up = ethernet_link_up || ethernet_connected;
    const bool switching_locked =
        _switch_locks.load(std::memory_order_acquire) != 0;
    const uint32_t now_ms = millis();
    const uint32_t ethernet_stable_since =
        _ethernet_stable_since.load(std::memory_order_relaxed);
    const uint32_t ethernet_stable_ms = ethernet_stable_since == 0
        ? 0 : (uint32_t)(now_ms - ethernet_stable_since);
    const uint8_t retry_attempt =
        _ethernet_retry_attempt.load(std::memory_order_relaxed);
    const uint32_t retry_delay =
        NetworkPolicy::ethernetInitRetryDelayMs(retry_attempt);
    const uint32_t since_attempt = (uint32_t)(
        now_ms - _last_ethernet_init_attempt.load(std::memory_order_relaxed));
    const uint32_t retry_in = !ethernet_started && retry_delay > since_attempt
        ? retry_delay - since_attempt : 0;
    const NetworkDiagnosticReason reason =
        NetworkPolicy::automaticDiagnosticReason(
            ethernet_started, ethernet_link_known, ethernet_link_up,
            ethernet_connected, selected, switching_locked,
            ethernet_stable_ms);
    snprintf(reply, reply_size,
             "> why:%s selected:%s lock:%s\n"
             "eth:init:%s retry:%u/%lums evt:%s link:%s ip:%s\n"
             "wifi:cfg:%s started:%s link:%s",
             NetworkPolicy::diagnosticReasonName(reason),
             NetworkPolicy::mediumName(selected),
             switching_locked ? "yes" : "no",
             ethernet_started ? "ok" : "failed", retry_attempt,
             (unsigned long)retry_in, _ethernet.eventName(),
             ethernet_link_known ? (ethernet_link_up ? "up" : "down")
                                 : "unknown",
             _ethernet.localIP().toString().c_str(),
             wifiConfigured() ? "yes" : "no", wifi_started ? "yes" : "no",
             (wifi_started && _wifi.isConnected()) ? "up" : "down");
  }
  IPAddress gatewayIP(NetworkMedium selected) const {
    return selected == NetworkMedium::None ? IPAddress()
                                           : selectedInterface(selected).gatewayIP();
  }
  void formatDns(char* reply, size_t reply_size) const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    char current[64];
    char eth_lease[64];
    char wifi_lease[64];
    formatCurrentDnsServers(current, sizeof(current));
    _ethernet.formatLeaseDns(eth_lease, sizeof(eth_lease));
    _wifi.formatLeaseDns(wifi_lease, sizeof(wifi_lease));
    const IPAddress gateway = gatewayIP(selected);
    snprintf(reply, reply_size,
             "> dns:%s selected:%s gw:%s\neth-lease:%s wifi-lease:%s",
             current, NetworkPolicy::mediumName(selected),
             gateway.toString().c_str(), eth_lease, wifi_lease);
  }
  unsigned long connectedAtMillis() const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    return selected == NetworkMedium::None
        ? 0 : selectedInterface(selected).connectedAtMillis();
  }
  uint8_t lastDisconnectReason() const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    return selected == NetworkMedium::None
        ? 0 : selectedInterface(selected).lastDisconnectReason();
  }
  unsigned long lastDisconnectTime() const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    return selected == NetworkMedium::None
        ? 0 : selectedInterface(selected).lastDisconnectTime();
  }
  AlertFaultPolicy::OutageSnapshot outageSnapshot() const override {
    const NetworkMedium selected = _selected.load(std::memory_order_acquire);
    return selected == NetworkMedium::None
        ? AlertFaultPolicy::OutageSnapshot{false, 0, 0}
        : selectedInterface(selected).outageSnapshot();
  }
  NetworkMedium alertMedium() const override {
    return ethernetIsAlertPrimary() ? NetworkMedium::Ethernet : NetworkMedium::WiFi;
  }
  AlertFaultPolicy::OutageSnapshot alertOutageSnapshot() const override {
    return ethernetIsAlertPrimary() ? _ethernet.outageSnapshot() : _wifi.outageSnapshot();
  }
};
#endif

}  // namespace

NetworkLink& activeNetworkLink() {
#if defined(NETWORK_ETHERNET_ONLY)
  static EthernetNetworkLink network;
#elif defined(NETWORK_PREFER_ETHERNET)
  static AutomaticNetworkLink network;
#else
  static WiFiNetworkLink network;
#endif
  return network;
}
#endif
