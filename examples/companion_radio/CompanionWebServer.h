#pragma once

#if defined(ESP32) && defined(ENABLE_COMPANION_WS)

#if defined(ENABLE_PRIVATE_KEY_IMPORT) || defined(ENABLE_PRIVATE_KEY_EXPORT)
#error "ENABLE_COMPANION_WS requires removing private key import and export flags"
#endif
#ifndef ENABLE_WIFI_INTERFACE
#error "ENABLE_COMPANION_WS requires ENABLE_WIFI_INTERFACE"
#endif
#ifndef COMPANION_HTTP_PORT
#ifdef WITH_MQTT_BRIDGE
#define COMPANION_HTTP_PORT 8080
#else
#define COMPANION_HTTP_PORT 80
#endif
#endif
#ifndef COMPANION_WS_PORT
#define COMPANION_WS_PORT 8765
#endif
#if defined(WITH_MQTT_BRIDGE) && (COMPANION_HTTP_PORT == 80 || COMPANION_WS_PORT == 80)
#error "Port 80 is reserved for observer configuration and OTA"
#endif
static_assert(COMPANION_HTTP_PORT > 0 && COMPANION_HTTP_PORT <= 65535 &&
              COMPANION_WS_PORT > 0 && COMPANION_WS_PORT <= 65535 &&
              COMPANION_HTTP_PORT != COMPANION_WS_PORT, "Invalid companion listener ports");

#include <ESPAsyncWebServer.h>
#include <helpers/esp32/SerialWebSocketInterface.h>
#include <atomic>
#include <mutex>
#include "CompanionWebPassword.h"

// AsyncWebServer only exposes wildcard binding, which would include the setup AP.
class CompanionWebListener : private AsyncServer {
public:
  explicit CompanionWebListener(uint16_t port);
  void listen(uint32_t station);
  bool running() const { return _running; }
  AsyncWebServer routes;

private:
  std::atomic<bool> _running{false};
  uint32_t _station = 0;
  bool _reported = false;
};

class CompanionWebServer {
public:
  CompanionWebServer();
  void begin(const char* version);
  void loop(const char* nodeName);
  bool handleCommand(const char* command, char* reply);
  SerialWebSocketInterface& interface() { return _ws; }

private:
  SerialWebSocketInterface _ws;
  CompanionWebListener _http, _wsServer;
  std::mutex _mutex;
  CompanionWebAuth _auth;
  CompanionWebPassword _password{"/spiffs/web_auth", "/spiffs/web_auth.tmp", "/spiffs/web_auth.bak"};
  char _node[32] = {};
  const char* _version = nullptr;
  uint32_t _lastCheck = 0;
  bool _provision = false;

  struct Upgrade;
  void provision();
  void closeRevokedSocket();
  void checkRequest(AsyncWebServerRequest* request, ArMiddlewareNext next, bool ws);
  void login(AsyncWebServerRequest* request);
  void logout(AsyncWebServerRequest* request);
  void session(AsyncWebServerRequest* request, bool issueTicket);
  static bool authorize(void* ctx, AsyncWebServerRequest* request);
};

extern CompanionWebServer companion_web;

#endif
