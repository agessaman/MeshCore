#if defined(ESP32) && defined(ENABLE_COMPANION_WS) && defined(ENABLE_COMPANION_WEB_UI)

#include "MyMesh.h"
#include "CompanionWebServer.h"
#include "CompanionWebRequest.h"
#include "CompanionWifiSetup.h"
#include "CompanionWifiSetupAsset.h"
#include <ArduinoJson.h>
#include <WiFi.h>
#include <lwip/sockets.h>
#ifdef WITH_MQTT_BRIDGE
#include <helpers/NetworkHostname.h>
#include <helpers/NetworkLink.h>
#endif
#ifdef DISPLAY_CLASS
#include <helpers/ui/DisplayDriver.h>
#endif

using Lock = std::lock_guard<std::mutex>;
using State = CompanionWifiSetup::State;
using CompanionWebRequest::uniqueHeader;

// Survive only the software restart requested from a local console. This lets
// the existing network owners start from a clean boot in both directions.
static RTC_NOINIT_ATTR struct {
  uint32_t magic;
  char key[13];
} request;
static constexpr uint32_t setupMagic = 0x57494649;

struct CompanionWebServer::Setup {
  CompanionWebListener http{80};
  int dns = -1;
  IPAddress address;
  char ssid[16] = {};
  char key[13] = {};
  bool temporary = false;
  uint32_t started = 0;
  CompanionWifiSetup trial;
  bool scanRequested = true, scanning = false;
  String networks;
  String joined;
};

#ifdef WITH_MQTT_BRIDGE
static constexpr size_t maxSsid = sizeof(MQTTPrefs::wifi_ssid) - 1;
#else
static constexpr size_t maxSsid = sizeof(NodePrefs::wifi_ssid) - 1;
#endif

bool MyMesh::saveSetupWifi(const CompanionWifiSetup& trial) {
#ifdef WITH_MQTT_BRIDGE
  return trial.saveObserver(_observer);
#else
  return trial.saveCompanion(_prefs, [&]() { return _store->saveSetupPrefs(_prefs); });
#endif
}

static void setupName(char* name) {
  const auto* key = the_mesh.self_id.pub_key;
  sprintf(name, "MeshCore-%02X%02X", key[0], key[1]);
}

void CompanionWebServer::requestWifiSetup(char* reply) {
  Lock lock(_mutex);
  if (_setup) {
    sprintf(reply, "> %s key %s http://%s/", _setup->ssid, _setup->key, _setup->address.toString().c_str());
    return;
  }
#ifdef WITH_MQTT_BRIDGE
  if (the_mesh.getObserver().configHeld()) {
    strcpy(reply, "Error: cannot update /mqtt.json");
    return;
  }
#endif
  if (!_setupRequestedAt) {
    if (!generatePassword(request.key)) {
      strcpy(reply, "Error: cannot generate setup key");
      return;
    }
    request.magic = setupMagic;
    _setupRequestedAt = millis();
  }
  char name[16];
  setupName(name);
  sprintf(reply, "> Restarting in 10 seconds. Join %s with key %s", name, request.key);
}

bool CompanionWebServer::selectWifiSetup() {
  const bool requested = esp_reset_reason() == ESP_RST_SW && request.magic == setupMagic &&
                         strnlen(request.key, sizeof(request.key)) == 12;
  request.magic = 0;
#ifdef NETWORK_PREFER_ETHERNET
  const bool ethernetFirst = true;
#else
  const bool ethernetFirst = false;
#endif
#ifdef WITH_MQTT_BRIDGE
  const auto& observer = the_mesh.getObserver();
  if (observer.configHeld()) return false;
  const bool enabled = true;
  const bool configured = observer.prefs()->wifi_ssid[0];
#else
  const auto* prefs = the_mesh.getNodePrefs();
  const bool enabled = prefs->wifi_enabled;
  const bool configured = prefs->getWifiSSID()[0];
#endif
  if (!CompanionWifiSetup::enter(requested, configured, enabled, ethernetFirst)) return false;

  // Trial credentials and the temporary AP key must never be written to NVS.
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
#ifdef WITH_MQTT_BRIDGE
  char hostname[NetworkHostname::kBufferSize];
  NetworkHostname::build(hostname, sizeof(hostname), the_mesh.getNodeName(), the_mesh.self_id.pub_key, PUB_KEY_SIZE);
  WiFi.setHostname(hostname);
  activeNetworkLink().setWifiTxPower(observer.prefs()->wifi_tx_power);
  activeNetworkLink().prepareWifiForAp();
#endif
  // The station also supplies RF entropy for first-boot web provisioning.
  if (!WiFi.mode(WIFI_STA)) return false;
  _setup = new Setup;
  _setup->temporary = requested;
  setupName(_setup->ssid);
  if (requested) memcpy(_setup->key, request.key, sizeof(request.key));
  else generatePassword(_setup->key);
  memset(request.key, 0, sizeof(request.key));
  return true;
}

void CompanionWebServer::startWifiSetup() {
  auto& s = *_setup;
  s.started = millis();
  if (!s.key[0] || !WiFi.softAP(s.ssid, s.key, 1, false, 2)) {
    WiFi.mode(WIFI_OFF);
    Serial.println("Wi-Fi setup AP failed. Reboot to retry.");
    return;
  }
#ifdef WITH_MQTT_BRIDGE
  activeNetworkLink().reapplyWifiTxPower();
#endif
  delay(100);  // let the AP netif acquire its address
  s.address = WiFi.softAPIP();
  if (!s.address) {
    Serial.println("Wi-Fi setup AP has no address. Reboot to retry.");
    return;
  }
  s.http.routes.onNotFound([this](AsyncWebServerRequest* r) { setupRequest(r); });
  s.http.listen(s.address);
  // Arduino 2.x DNSServer binds all interfaces. Keep wildcard DNS on the AP
  // address even while the station is connected to the LAN.
  sockaddr_in local = {};
  local.sin_family = AF_INET;
  local.sin_port = htons(53);
  local.sin_addr.s_addr = s.address;
  s.dns = socket(AF_INET, SOCK_DGRAM, 0);
  if (s.dns < 0 || bind(s.dns, (sockaddr*)&local, sizeof(local))) {
    if (s.dns >= 0) close(s.dns);
    s.dns = -1;
    Serial.println("Setup DNS unavailable. Use the IP address.");
  }
  Serial.printf("Wi-Fi setup: %s key %s http://%s/\n", s.ssid, s.key, s.address.toString().c_str());
}

#ifdef DISPLAY_CLASS
void CompanionWebServer::showWifiSetup(DisplayDriver& display) {
  display.startFrame();
  display.setTextSize(1);
  const int x = display.width() / 2;
  display.drawTextCentered(x, 0, _setup->ssid);
  char line[24];
  snprintf(line, sizeof(line), "Key %s", _setup->key);
  display.drawTextCentered(x, 15, line);
  if (_password.announce()) {
    snprintf(line, sizeof(line), "Web %s", _password.value());
    display.drawTextCentered(x, 30, line);
  }
  display.drawTextCentered(x, 45, _setup->address.toString().c_str());
  display.endFrame();
}
#endif

static CompanionWifiSetup::Field field(AsyncWebServerRequest* r, const char* name) {
  const auto* p = r->getParam(name, true);
  if (!p) return {nullptr, 0};
  return {p->value().c_str(), p->value().length()};
}

void CompanionWebServer::setupRequest(AsyncWebServerRequest* r) {
  auto& s = *_setup;
  const auto& headers = r->getHeaders();
  bool post = r->method() == HTTP_POST;
  if (r->client()->localIP() != s.address) return r->send(421);
  if (!post && r->method() != HTTP_GET) return r->send(405);
  String ip = s.address.toString();
  int status = CompanionWebRequest::check(uniqueHeader(headers, "Host"), ip.c_str(), nullptr, nullptr,
      80, 80, post, false, uniqueHeader(headers, "Origin"), nullptr);
  // Captive probes can use any hostname. Never serve the form or API there.
  if (!post && (status || (r->url() != "/" && r->url() != "/status"))) {
    return r->redirect("http://" + ip + "/");
  }
  if (status) return r->send(status);
  if (!post && r->url() == "/") {
    auto* response = r->beginResponse(200, "text/html", COMPANION_WIFI_SETUP_GZ, COMPANION_WIFI_SETUP_GZ_LEN);
    response->addHeader("Content-Encoding", "gzip");
    response->addHeader("Cache-Control", "no-store");
    response->addHeader("X-Frame-Options", "DENY");
    return r->send(response);
  }

  String body = "{}";
  {
    Lock lock(_mutex);
    auto& trial = s.trial;
    if (!post) {
      status = 200;
      if (trial.state() == State::Joined) body = s.joined;
      else if (trial.busy()) body = "{\"state\":\"joining\"}";
      else {
        const char* state = trial.state() == State::Failed ? "failed" :
                            trial.state() == State::SaveFailed ? "save_failed" : "ready";
        body = String("{\"state\":\"") + state + "\",\"limit\":" + maxSsid +
               ",\"networks\":" + (s.scanRequested || s.scanning ? "null" : s.networks) + "}";
      }
    } else if (r->url() == "/scan" && !trial.busy()) {
      s.scanRequested = !s.scanning;
      status = 202;
    } else if (r->url() == "/save" && r->contentType() == "application/x-www-form-urlencoded") {
      unsigned retry = 0;
      status = trial.submit(millis(), _auth, _password.value(), field(r, "web"), field(r, "ssid"),
                            field(r, "password"), maxSsid, retry);
      if (retry) body = String("{\"retry_s\":") + retry + "}";
    } else status = 400;
  }
  sendJson(r, status, body);
}

static void captiveDns(int dns, IPAddress address) {
  sockaddr_in client;
  socklen_t len = sizeof(client);
  uint8_t packet[300];
  int n = recvfrom(dns, packet, sizeof(packet), MSG_DONTWAIT, (sockaddr*)&client, &len);
  if (n < 1) return;
  const uint8_t ip[] = {address[0], address[1], address[2], address[3]};
  size_t size = captiveDnsReply(packet, n, ip);
  if (size) sendto(dns, packet, size, 0, (sockaddr*)&client, len);
}

static String scanResults(int count) {
  JsonDocument doc;
  auto list = doc.to<JsonArray>();
  for (int i = 0; i < count && i < 16; ++i) {
    String ssid = WiFi.SSID(i);
    if (!ssid.length()) continue;
    auto item = list.add<JsonObject>();
    item["ssid"] = ssid;
    item["rssi"] = WiFi.RSSI(i);
    item["secure"] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
  }
  WiFi.scanDelete();
  String result;
  serializeJson(doc, result);
  return result;
}

void CompanionWebServer::loopWifiSetup() {
  auto& s = *_setup;
  auto& trial = s.trial;
  const uint32_t now = millis();
  if (now - _lastCheck < 10) return;
  _lastCheck = now;
  if (s.dns >= 0) captiveDns(s.dns, s.address);
  Lock lock(_mutex);
  if (trial.shouldRestart(now, s.temporary, s.started)) ESP.restart();
  if (!s.address) return;
  if (s.scanRequested && !trial.busy()) {
    s.scanRequested = false;
    s.scanning = WiFi.scanNetworks(true) == WIFI_SCAN_RUNNING;
    if (!s.scanning) s.networks = "[]";
  }
  if (s.scanning) {
    int count = WiFi.scanComplete();
    if (count == WIFI_SCAN_RUNNING) return;
    s.networks = scanResults(count);
    s.scanning = false;
  }
  if (trial.state() == State::Pending) {
    trial.startJoin(millis());
    WiFi.begin(trial.ssid(), trial.password());
    return;
  }
  if (trial.state() != State::Joining) return;
  IPAddress ip = WiFi.localIP();
  const bool connected = WiFi.status() == WL_CONNECTED && ip && WiFi.SSID() == trial.ssid();
  trial.poll(millis(), _auth, connected, [&]() { return the_mesh.saveSetupWifi(trial); });
  if (trial.state() == State::Joining) return;
  if (trial.state() != State::Joined) {
    WiFi.disconnect();
    return;
  }
  JsonDocument result;
  result["state"] = "joined";
  result["ip"] = ip.toString();
  result["port"] = COMPANION_HTTP_PORT;
#ifdef ENABLE_ESP_MDNS
  char name[64];
  CompanionWebRequest::buildMdnsName(the_mesh.getNodeName(), name);
  result["mdns"] = String(name) + ".local";
#endif
  serializeJson(result, s.joined);
  Serial.printf("Wi-Fi joined at %s. Restarting in 30 seconds.\n", ip.toString().c_str());
}

#endif
