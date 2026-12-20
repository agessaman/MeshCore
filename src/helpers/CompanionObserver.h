#pragma once

// MQTT observer hosted by the companion radio firmware. Wraps ObserverConfig
// (/mqtt.json + observer CLI) and MQTTBridge behind a header that pulls in
// neither, so companion translation units never see the repeater's NodePrefs.

#ifdef WITH_MQTT_BRIDGE

#include <Mesh.h>
#include <helpers/ObserverConfig.h>
#include <helpers/bridges/MQTTBridgeHost.h>
#include <helpers/bridges/ObserverBridgeControl.h>

class MQTTBridge;

// Companion services the observer needs beyond MQTTBridgeHost.
class CompanionObserverHost : public MQTTBridgeHost {
public:
  virtual void saveObserverNodePrefs() = 0;                  // persists ota_channel ("ota_ch")
  virtual void drainObserverOutbound(uint32_t timeout_ms) = 0;  // flush queued TX before an OTA
};

class CompanionObserver : public ObserverCallbacks {
public:
  // ota_channel lives in the companion's /prefs.json under the repeater's key, so
  // `ota branch` survives reflashing between the two roles.
  CompanionObserver(mesh::MainBoard& board, CompanionObserverHost& host, uint8_t* ota_channel,
                    const char* firmware_version, const char* build_date);

  // Load /mqtt.json. When it has no WiFi SSID, adopt the companion's own WiFi
  // credentials once so an existing WiFi companion keeps its network.
  void loadPrefs(FILESYSTEM* fs, const char* import_ssid, const char* import_pwd);
  // Start the network link and the bridge. Call after loadPrefs().
  void begin(mesh::Dispatcher* dispatcher, mesh::Radio* radio, mesh::MillisecondClock* ms,
             mesh::PacketManager* mgr, mesh::RTCClock* rtc, mesh::LocalIdentity* identity);
  void loop();

  void onPacketRx(mesh::Packet* pkt);
  void onPacketTx(mesh::Packet* pkt);
  void onRawRx(const uint8_t* raw, int len, float snr, float rssi);

  // Observer CLI (get/set mqtt.*, wifi.*, timezone, ...). Returns true when the
  // command was recognized; `reply` must hold at least 161 bytes. sender_timestamp
  // is 0 for local consoles (USB, app) and the sender's clock for remote admin.
  bool handleCommand(uint32_t sender_timestamp, const char* command, char* reply);

  const MQTTPrefs* prefs() const { return _config.prefs(); }
  bool configHeld() const { return _config.isHeld(); }
  bool isBridgeRunning() const;
  int queueSize() const;
  // Slots currently connected / configured, for the UI. -1 when not running.
  int connectedSlots() const;
  int configuredSlots() const;

  // ObserverCallbacks
  const char* getObserverNodeName() override { return _host.getObserverNodeName(); }
  void saveNodePrefs() override { _host.saveObserverNodePrefs(); }
  bool beginDeferredOtaUpdate() override;
  bool isDeferredOtaUpdatePending() override { return _bridge_ctl.otaPending(_ota_update_at); }
  bool saveObserverPrefs() override;
  const char* getFirmwareVer() override { return _firmware_version; }
  void restartBridge() override;
  void restartBridgeSlot(int slot) override;
  bool syncMqttNtp() override;
  bool isMqttBridgeRunning() override { return isBridgeRunning(); }
  bool runMqttNtpDiag(char* reply, size_t reply_size, bool verbose) override;

  // ObserverBridgeControl host. The bridge is always wanted on a companion.
  struct BridgeIntent { bool bridge_enabled; };
  MQTTBridge* newBridge();
  void prepareBridgeStart(MQTTBridge* b, bool restart);
  void setAlertBridge(MQTTBridge*) { }
  const BridgeIntent* getNodePrefs() const { return &_bridge_intent; }
  MQTTPrefs* getObserverPrefs() { return _config.prefs(); }
  void rebootForSelfHeal() { }   // unreachable: self-heal is compiled out
  bool isOtaInProgress();
  void drainOutbound(uint32_t timeout_ms) { _host.drainObserverOutbound(timeout_ms); }
  bool flashFromManifest(char* reply);
  void otaAlert(const char* msg) { (void)msg; }   // no mesh alert channel on companions

private:
  mesh::MainBoard& _board;
  CompanionObserverHost& _host;
  const char* _firmware_version;
  const char* _build_date;
  uint8_t* _ota_channel;
  unsigned long _ota_update_at = 0;   // deferred `ota update` fire time (0 = none)
  uint8_t _ota_update_channel = 0;    // channel `ota update` checked; `ota branch` cannot retarget it
  ObserverConfig _config;
  FILESYSTEM* _fs = nullptr;
  MQTTBridge* _bridge = nullptr;
  mesh::Dispatcher* _dispatcher = nullptr;
  mesh::Radio* _radio = nullptr;
  mesh::MillisecondClock* _ms = nullptr;
  mesh::PacketManager* _mgr = nullptr;
  mesh::RTCClock* _rtc = nullptr;
  mesh::LocalIdentity* _identity = nullptr;
  const BridgeIntent _bridge_intent{true};
  // Same start/restart/late-ack sequencing as the repeater; self-heal compiled out.
  ObserverBridgeControl<MQTTBridge, ObserverBridgeSerialLog, ObserverSelfHealDisabledPlatform> _bridge_ctl;
};

#endif  // WITH_MQTT_BRIDGE
