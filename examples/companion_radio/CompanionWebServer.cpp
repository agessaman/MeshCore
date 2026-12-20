#if defined(ESP32) && defined(ENABLE_COMPANION_WS)

#include "CompanionWebServer.h"
#include "CompanionWebRequest.h"
#include <ArduinoJson.h>
#include <memory>
#include <WiFi.h>
#include <esp_random.h>
#ifdef WITH_MQTT_BRIDGE
#include <helpers/NetworkLink.h>
#endif
#ifdef NETWORK_PREFER_ETHERNET
#include <bootloader_random.h>
#include <mbedtls/hmac_drbg.h>
#include <mbedtls/platform_util.h>
#endif

#if defined(ENABLE_COMPANION_WEB_UI) && __has_include("CompanionWebUiAsset.h")
#include "CompanionWebUiAsset.h"
#define HAS_COMPANION_WEB_ASSET 1
#else
#define HAS_COMPANION_WEB_ASSET 0
#endif
#ifndef COMPANION_WS_ALLOWED_ORIGIN
#define COMPANION_WS_ALLOWED_ORIGIN nullptr
#endif
#ifndef COMPANION_WS_ALLOW_ANY_ORIGIN
#define COMPANION_WS_ALLOW_ANY_ORIGIN 0
#endif

using Token = CompanionWebAuth::Token;
using Result = CompanionWebAuth::Result;
using CompanionWebRequest::uniqueHeader;
using Lock = std::lock_guard<std::mutex>;
static const char WS_PATH[] = "/companion";
static const char OK_JSON[] = "{\"ok\":true}";

CompanionWebServer companion_web;

CompanionWebListener::CompanionWebListener(uint16_t port) : AsyncServer(port), routes(port) {
  setNoDelay(true);
  onClient([](void* ctx, AsyncClient* client) {
    client->setRxTimeout(3);
    if (!new (std::nothrow) AsyncWebServerRequest(static_cast<AsyncWebServer*>(ctx), client)) {
      client->abort();
      delete client;
    }
  }, &routes);
}

void CompanionWebListener::listen(uint32_t address) {
  if (_address != address) {
    _running = false;
    end();
    _address = address;
    _reported = false;
  }
  if (!address || status() == LISTEN) return;
  ip_addr_set_ip4_u32_val(_addr, address);
  begin();
  _running = status() == LISTEN;
  if (!_running && !_reported) Serial.printf("Companion listen failed on port %u\n", _port);
  _reported = !_running;
}

#ifdef NETWORK_PREFER_ETHERNET
// Ethernet-only boots have no continuous RF entropy. Seed once before the
// board initializes ADC or RF, then use the same DRBG for passwords, cookies
// and tickets. No radio mode changes or network credentials are needed.
static mbedtls_hmac_drbg_context webDrbg;

void CompanionWebServer::seedRandom() {
  uint8_t seed[48];
  bootloader_random_enable();
  esp_fill_random(seed, sizeof(seed));
  bootloader_random_disable();
  mbedtls_hmac_drbg_init(&webDrbg);
  const int err = mbedtls_hmac_drbg_seed_buf(&webDrbg,
      mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), seed, sizeof(seed));
  mbedtls_platform_zeroize(seed, sizeof(seed));
  if (err) abort();  // never issue a credential from an unseeded generator
}

// All calls after begin() are serialized by the web server mutex.
static uint32_t webRandom() {
  uint32_t value;
  if (mbedtls_hmac_drbg_random(&webDrbg, (uint8_t*)&value, sizeof(value))) abort();
  return value;
}
#else
static constexpr auto webRandom = esp_random;
#endif

CompanionWebServer::CompanionWebServer()
    : _http(COMPANION_HTTP_PORT), _wsServer(COMPANION_WS_PORT), _auth(webRandom) {}

bool CompanionWebServer::generatePassword(char (&password)[13]) {
#ifndef NETWORK_PREFER_ETHERNET
  // Enable RF entropy even when the station has no configured SSID.
  bool startRadio = WiFi.getMode() == WIFI_MODE_NULL;
#ifdef WITH_MQTT_BRIDGE
  if (startRadio) return false;
#else
  if (startRadio && !WiFi.mode(WIFI_MODE_STA)) return false;
#endif
#endif
  static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  for (size_t i = 0; i < 12; ++i) password[i] = alphabet[webRandom() % (sizeof(alphabet) - 1)];
  password[12] = 0;
#if !defined(WITH_MQTT_BRIDGE) && !defined(NETWORK_PREFER_ETHERNET)
  if (startRadio) WiFi.mode(WIFI_MODE_NULL);
#endif
  return true;
}

void CompanionWebServer::provision() {
#if defined(WITH_MQTT_BRIDGE) && !defined(NETWORK_PREFER_ETHERNET)
  if (WiFi.getMode() == WIFI_MODE_NULL) return;
#endif
  _provision = false;
  char generated[13];
  if (generatePassword(generated)) _password.save(generated, true);
  if (!_password.value()[0]) Serial.println("Web password unavailable. Use web.password reset.");
  else Serial.printf("Web password: %s\n", _password.value());
}

void CompanionWebServer::closeRevokedSocket() {
  if (_ws.isEnabled() && _auth.socketRevoked(_ws.connectionGeneration())) {
    _ws.disable();
    _ws.enable();
  }
}

bool CompanionWebServer::handleCommand(const char* command, char* reply) {
#ifdef ENABLE_COMPANION_WEB_UI
  if (!strcmp(command, "wifi.setup")) {
    requestWifiSetup(reply);
    return true;
  }
#endif
  if (strcmp(command, "get web.password") == 0) {
    Lock lock(_mutex);
    sprintf(reply, "> %s", _password.value()[0] ? _password.value() : "(unavailable)");
    return true;
  }

  char generated[13];
  const char* password;
  bool reset = strcmp(command, "web.password reset") == 0;
  if (reset) {
    Lock lock(_mutex);
    if (!generatePassword(generated)) {
      strcpy(reply, "Error: password generation failed");
      return true;
    }
    password = generated;
  } else if (strncmp(command, "set web.password ", 17) == 0) {
    password = command + 17;
    size_t len = strlen(password);
    if (len < 8 || len > CompanionWebAuth::MaxPassword) {
      strcpy(reply, "Error: web.password must be 8-64 characters");
      return true;
    }
  } else {
    return false;
  }
  {
    Lock lock(_mutex);
    _provision = false;
    bool saved = _password.save(password, reset);
    _auth.reset();
    closeRevokedSocket();
    if (!saved) {
      strcpy(reply, "Error: cannot save web.password");
      return true;
    }
  }
  strcpy(reply, "> web.password updated");
  return true;
}

void CompanionWebServer::sendJson(AsyncWebServerRequest* request, int status, const String& json, const String& cookie) {
  auto* response = request->beginResponse(status, "application/json", json);
  response->addHeader("Cache-Control", "no-store");
  if (cookie.length()) response->addHeader("Set-Cookie", cookie);
  request->send(response);
}

static NetworkPolicy::Endpoint webEndpoint() {
#ifdef WITH_MQTT_BRIDGE
  auto link = activeNetworkLink().endpoint();
#else
  NetworkPolicy::Endpoint link{NetworkMedium::WiFi, (uint32_t)WiFi.localIP(), 0};
  if (WiFi.status() != WL_CONNECTED) link.address = 0;
#endif
  const bool stationOnly = link.medium == NetworkMedium::WiFi && WiFi.getMode() == WIFI_MODE_STA;
  link.address = CompanionWebRequest::listenerAddress(link, stationOnly);
  return link;
}

void CompanionWebServer::checkRequest(AsyncWebServerRequest* request, ArMiddlewareNext next, bool ws) {
  const uint32_t address = webEndpoint().address;
  if (!address || (uint32_t)request->client()->localIP() != address) return request->send(421);
#ifdef WITH_MQTT_BRIDGE
  const char* hostname = activeNetworkLink().hostname();
#else
  const char* hostname = WiFi.getHostname();
#endif
  const auto& headers = request->getHeaders();
  char mdns[70] = {};
#ifdef ENABLE_ESP_MDNS
  {
    Lock lock(_mutex);
    CompanionWebRequest::buildMdnsName(_node, mdns);
  }
  strcat(mdns, ".local");
#endif
  bool upgrade = ws && request->isWebSocketUpgrade();
  int status = CompanionWebRequest::check(uniqueHeader(headers, "Host"), IPAddress(address).toString().c_str(), mdns,
      hostname, ws ? COMPANION_WS_PORT : COMPANION_HTTP_PORT, COMPANION_HTTP_PORT,
      request->method() == HTTP_POST, upgrade, uniqueHeader(headers, "Origin"),
      uniqueHeader(headers, "Sec-WebSocket-Protocol"), COMPANION_WS_ALLOWED_ORIGIN, COMPANION_WS_ALLOW_ANY_ORIGIN);
  if (status) {
#if COMPANION_WS_DEBUG
    if (ws) Serial.printf("WS: request check %d origin=%s host=%s\n", status,
                          request->header("Origin").c_str(), request->header("Host").c_str());
#endif
    return sendJson(request, status, "{\"ok\":false,\"error\":\"invalid_request\"}");
  }
  if (!ws) {
    status = CompanionWebRequest::availability(request->url().c_str(), HAS_COMPANION_WEB_ASSET,
                                                 _wsServer.running() && _ws.isEnabled());
    if (status == 503) return sendJson(request, status, "{\"ok\":false,\"error\":\"ws_unavailable\"}");
    if (status) return request->send(status);
  }
  // The transport's handler middleware may remove the protocol header.
  if (upgrade) request->setAttribute("checked", true);
  next();
}

void CompanionWebServer::login(AsyncWebServerRequest* request) {
  const auto* param = request->contentType() == "application/x-www-form-urlencoded"
                      ? request->getParam("password", true) : nullptr;
  Token id;
  unsigned retry;
  Result result;
  bool available;
  {
    Lock lock(_mutex);
    result = _auth.login(millis(), _password.value(), param ? param->value().c_str() : "",
                         param ? param->value().length() : 0, id, retry);
    if (result == Result::Ok && _password.announce() && !_password.save(_password.value(), false)) {
      _auth.reset();
    }
    available = _password.value()[0];
    closeRevokedSocket();
  }
  if (!available) {
    sendJson(request, 503, "{\"ok\":false,\"error\":\"password_unavailable\"}");
  } else if (result == Result::Ok) {
    sendJson(request, 200, OK_JSON, String("mc_session=") + id + "; Path=/; HttpOnly; SameSite=Strict");
  } else if (result == Result::Full) {
    sendJson(request, 429, "{\"ok\":false,\"error\":\"sessions_full\"}");
  } else if (result == Result::Locked) {
    sendJson(request, 429, String("{\"ok\":false,\"error\":\"locked\",\"retry_s\":") + retry + "}");
  } else {
    sendJson(request, 401, "{\"ok\":false,\"error\":\"bad_password\"}");
  }
}

void CompanionWebServer::logout(AsyncWebServerRequest* request) {
  Token id;
  if (CompanionWebAuth::cookie(request->header("Cookie").c_str(), id)) {
    Lock lock(_mutex);
    _auth.logout(id);
    closeRevokedSocket();
  }
  sendJson(request, 200, OK_JSON, "mc_session=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0");
}

void CompanionWebServer::session(AsyncWebServerRequest* request, bool issueTicket) {
  Token id, ticket;
  char node[sizeof(_node)];
  Result result = Result::Denied;
  if (CompanionWebAuth::cookie(request->header("Cookie").c_str(), id)) {
    Lock lock(_mutex);
    result = _auth.session(millis(), id, issueTicket ? &ticket : nullptr);
    closeRevokedSocket();
    memcpy(node, _node, sizeof(node));
  }
  if (result == Result::Full) return sendJson(request, 429, "{\"ok\":false,\"error\":\"tickets_full\"}");
  if (result != Result::Ok) {
    sendJson(request, 401, "{\"ok\":false,\"error\":\"unauthorized\"}");
    return;
  }
  JsonDocument doc;
  doc["ok"] = true;
  if (issueTicket) {
    doc["ticket"] = ticket;
    doc["ttl_s"] = CompanionWebAuth::TicketSeconds;
  } else {
    doc["ws_port"] = COMPANION_WS_PORT;
    doc["ws_path"] = WS_PATH;
    doc["fw"] = _version;
    doc["node"] = node;
  }
  String json;
  serializeJson(doc, json);
  sendJson(request, 200, json);
}

// The request releases its disconnect handler just after CONNECT, or calls it on abort.
struct CompanionWebServer::Upgrade {
  CompanionWebServer* server = nullptr;
  Token owner;

  ~Upgrade() {
    if (!server) return;
    Lock lock(server->_mutex);
    if (!server->_ws.isConnected()) return;
    server->_auth.expire(millis());
    server->_auth.bindSocket(owner, server->_ws.connectionGeneration());
    server->closeRevokedSocket();
  }
};

bool CompanionWebServer::authorize(void* ctx, AsyncWebServerRequest* request) {
  auto* self = static_cast<CompanionWebServer*>(ctx);
  const auto* ticket = request->getParam("t");
  if (!request->hasAttribute("checked") || !ticket || ticket->value().length() != 32 ||
      request->header("Sec-WebSocket-Version") != "13") {
#if COMPANION_WS_DEBUG
    Serial.printf("WS: auth precheck failed checked=%d ticket=%d origin=%s host=%s\n",
                  request->hasAttribute("checked"), ticket ? 1 : 0,
                  request->header("Origin").c_str(), request->header("Host").c_str());
#endif
    return false;
  }
  auto upgrade = std::make_shared<Upgrade>();
  {
    Lock lock(self->_mutex);
    bool ok = self->_auth.consume(millis(), ticket->value().c_str(), upgrade->owner);
    self->closeRevokedSocket();
    if (!ok) {
#if COMPANION_WS_DEBUG
      Serial.println("WS: ticket rejected (unknown, used or expired)");
#endif
      return false;
    }
  }
  upgrade->server = self;
  request->onDisconnect([upgrade]() { upgrade->server = nullptr; });
  return true;
}

#if HAS_COMPANION_WEB_ASSET
static void serveUi(AsyncWebServerRequest* request) {
  auto* response = request->header("If-None-Match") == COMPANION_WEB_UI_ETAG
      ? request->beginResponse(304)
      : request->beginResponse(200, "text/html", COMPANION_WEB_UI_GZ, COMPANION_WEB_UI_GZ_LEN);
  response->addHeader("Content-Encoding", "gzip");
  response->addHeader("ETag", COMPANION_WEB_UI_ETAG);
  response->addHeader("Cache-Control", "no-cache");
  request->send(response);
}
#endif

void CompanionWebServer::begin(const char* version) {
  _provision = _password.load() == CompanionWebPassword::Load::Missing;
  if (_provision) provision();
  else if (!_password.value()[0]) Serial.println("Web password unavailable. Use web.password reset.");
  else if (_password.announce()) Serial.printf("Web password: %s\n", _password.value());

#ifdef ENABLE_COMPANION_WEB_UI
  if (_setup) return startWifiSetup();
#endif
  _version = version;
  _http.routes.addMiddleware([this](AsyncWebServerRequest* r, ArMiddlewareNext next) { checkRequest(r, next, false); });
  _wsServer.routes.addMiddleware([this](AsyncWebServerRequest* r, ArMiddlewareNext next) { checkRequest(r, next, true); });
#if HAS_COMPANION_WEB_ASSET
  _http.routes.on("/", HTTP_GET, serveUi);
#endif
  _http.routes.on("/api/login", HTTP_POST, [this](AsyncWebServerRequest* r) { login(r); });
  _http.routes.on("/api/logout", HTTP_POST, [this](AsyncWebServerRequest* r) { logout(r); });
  _http.routes.on(CompanionWebRequest::SessionPath, HTTP_GET, [this](AsyncWebServerRequest* r) { session(r, false); });
  _http.routes.on(CompanionWebRequest::TicketPath, HTTP_POST, [this](AsyncWebServerRequest* r) { session(r, true); });
  _ws.begin(_wsServer.routes, WS_PATH, &authorize, this);
}

void CompanionWebServer::loop(const char* nodeName) {
#ifdef ENABLE_COMPANION_WEB_UI
  if (_setup) return loopWifiSetup();
  if (_setupRequestedAt && millis() - _setupRequestedAt >= 10000) ESP.restart();
#endif
  uint32_t now = millis();
  if (now - _lastCheck < 1000) return;
  _lastCheck = now;
  {
    Lock lock(_mutex);
    if (_provision) provision();
    _auth.expire(millis());
    closeRevokedSocket();
    strlcpy(_node, nodeName, sizeof(_node));
  }
  const auto next = webEndpoint();
  if (_endpoint.address && next != _endpoint) _ws.invalidateLink();
  _endpoint = next;
  _wsServer.listen(next.address);
  _http.listen(next.address);
}

#endif
