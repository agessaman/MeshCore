#if defined(ESP32) && defined(ENABLE_COMPANION_WS)

#include "CompanionWebServer.h"
#include <ArduinoJson.h>
#include <SPIFFS.h>
#include <WiFi.h>
#include <esp_random.h>

#if defined(ENABLE_COMPANION_WEB_UI) && __has_include("CompanionWebUiAsset.h")
#include "CompanionWebUiAsset.h"
#define HAS_COMPANION_WEB_ASSET
#endif
#ifndef COMPANION_WS_ALLOWED_ORIGIN
#define COMPANION_WS_ALLOWED_ORIGIN nullptr
#endif
#ifndef COMPANION_WS_ALLOW_ANY_ORIGIN
#define COMPANION_WS_ALLOW_ANY_ORIGIN 0
#endif

using Token = CompanionWebAuth::Token;
using Lock = std::lock_guard<std::mutex>;
static const char WS_PATH[] = "/companion";
static const char OK_JSON[] = "{\"ok\":true}";

CompanionWebServer companion_web;

CompanionWebServer::CompanionWebServer()
    : _http(COMPANION_HTTP_PORT), _wsServer(COMPANION_WS_PORT), _auth(esp_random) {}

static bool generatePassword(char (&password)[13]) {
  // Enable RF entropy even when the station has no configured SSID.
  bool startRadio = WiFi.getMode() == WIFI_MODE_NULL;
  if (startRadio && !WiFi.mode(WIFI_MODE_STA)) return false;
  static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  for (size_t i = 0; i < 12; ++i) password[i] = alphabet[esp_random() % (sizeof(alphabet) - 1)];
  password[12] = 0;
  if (startRadio) WiFi.mode(WIFI_MODE_NULL);
  return true;
}

bool CompanionWebServer::savePassword(const char* password, bool announce) {
  bool saved = _password.save(password, announce);
  _auth.reset();
  if (_ws.isEnabled()) {
    _ws.disable();
    _ws.enable();
  }
  return saved;
}

bool CompanionWebServer::handleCommand(const char* command, char* reply) {
  if (strcmp(command, "get web.password") == 0) {
    Lock lock(_mutex);
    sprintf(reply, "> %s", _password.value()[0] ? _password.value() : "(unavailable)");
    return true;
  }

  char generated[13];
  const char* password;
  bool reset = strcmp(command, "web.password reset") == 0;
  if (reset) {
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
    if (!savePassword(password, reset)) {
      strcpy(reply, "Error: cannot save web.password");
      return true;
    }
  }
  strcpy(reply, "> web.password updated");
  return true;
}

static void sendJson(AsyncWebServerRequest* request, int status, const String& json, const String& cookie = "") {
  auto* response = request->beginResponse(status, "application/json", json);
  response->addHeader("Cache-Control", "no-store");
  if (cookie.length()) response->addHeader("Set-Cookie", cookie);
  request->send(response);
}

void CompanionWebServer::login(AsyncWebServerRequest* request) {
  const auto* param = request->contentType() == "application/x-www-form-urlencoded"
                      ? request->getParam("password", true) : nullptr;
  Token id;
  unsigned retry;
  bool ok;
  {
    Lock lock(_mutex);
    ok = _auth.login(millis(), _password.value(), param ? param->value().c_str() : "",
                     param ? param->value().length() : 0, id, retry);
    if (ok && _password.announce() && !_password.save(_password.value(), false)) {
      _auth.reset();
      ok = false;
    }
  }
  if (ok) {
    sendJson(request, 200, OK_JSON, String("mc_session=") + id + "; Path=/; HttpOnly; SameSite=Strict");
  } else if (retry) {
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
  }
  sendJson(request, 200, OK_JSON, "mc_session=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0");
}

void CompanionWebServer::session(AsyncWebServerRequest* request, bool issueTicket) {
  Token id, ticket;
  char node[sizeof(_node)];
  bool valid = false;
  if (CompanionWebAuth::cookie(request->header("Cookie").c_str(), id)) {
    Lock lock(_mutex);
    valid = _auth.session(millis(), id, issueTicket ? &ticket : nullptr);
    memcpy(node, _node, sizeof(node));
  }
  if (!valid) {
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

bool CompanionWebServer::authorize(void* ctx, AsyncWebServerRequest* request) {
  auto* self = static_cast<CompanionWebServer*>(ctx);
  const auto* ticket = request->getParam("t");
  if (!ticket || ticket->value().length() != 32 ||
      !CompanionWebAuth::allowedOrigin(request->header("Origin").c_str(), request->host().c_str(),
                                       COMPANION_HTTP_PORT, COMPANION_WS_ALLOWED_ORIGIN,
                                       COMPANION_WS_ALLOW_ANY_ORIGIN)) return false;
  Lock lock(self->_mutex);
  return self->_auth.consume(millis(), ticket->value().c_str());
}

static void serveUi(AsyncWebServerRequest* request) {
#ifdef HAS_COMPANION_WEB_ASSET
  auto* response = request->header("If-None-Match") == COMPANION_WEB_UI_ETAG
      ? request->beginResponse(304)
      : request->beginResponse(200, "text/html", COMPANION_WEB_UI_GZ, COMPANION_WEB_UI_GZ_LEN);
  response->addHeader("Content-Encoding", "gzip");
  response->addHeader("ETag", COMPANION_WEB_UI_ETAG);
  response->addHeader("Cache-Control", "no-cache");
  request->send(response);
#else
  request->send(200, "text/plain", "web UI not built in");
#endif
}

void CompanionWebServer::begin(const char* version) {
  if (_password.load() == CompanionWebPassword::Load::Missing) {
    char generated[13];
    if (generatePassword(generated)) _password.save(generated, true);
  }
  if (!_password.value()[0]) Serial.println("Web password unavailable. Use web.password reset.");
  else if (_password.announce()) Serial.printf("Web password: %s\n", _password.value());

  _version = version;
  _http.on("/", HTTP_GET, serveUi);
  _http.on("/api/login", HTTP_POST, [this](AsyncWebServerRequest* r) { login(r); });
  _http.on("/api/logout", HTTP_POST, [this](AsyncWebServerRequest* r) { logout(r); });
  _http.on("/api/session", HTTP_GET, [this](AsyncWebServerRequest* r) { session(r, false); });
  _http.on("/api/ws-ticket", HTTP_POST, [this](AsyncWebServerRequest* r) { session(r, true); });
  _ws.begin(_wsServer, WS_PATH, &authorize, this);
}

void CompanionWebServer::loop(const char* nodeName) {
  uint32_t now = millis();
  if (now - _lastCheck < 1000) return;
  _lastCheck = now;
  {
    Lock lock(_mutex);
    _auth.expire(millis());
    strlcpy(_node, nodeName, sizeof(_node));
  }
  // Wildcard listeners stay bound when the station loses and regains its address.
  if (WiFi.status() != WL_CONNECTED || !(uint32_t)WiFi.localIP()) return;
  if (_wsServer.state() == CLOSED) _wsServer.begin();
  if (_http.state() == CLOSED) _http.begin();
}

#endif
