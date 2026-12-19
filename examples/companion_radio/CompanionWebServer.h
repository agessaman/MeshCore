#pragma once

#if defined(ESP32) && defined(ENABLE_COMPANION_WS)

#if defined(ENABLE_PRIVATE_KEY_IMPORT) || defined(ENABLE_PRIVATE_KEY_EXPORT)
#error "ENABLE_COMPANION_WS requires removing private key import and export flags"
#endif
#ifndef ENABLE_WIFI_INTERFACE
#error "ENABLE_COMPANION_WS requires ENABLE_WIFI_INTERFACE"
#endif
#ifndef COMPANION_HTTP_PORT
#define COMPANION_HTTP_PORT 80
#endif
#ifndef COMPANION_WS_PORT
#define COMPANION_WS_PORT 8765
#endif

#include <ESPAsyncWebServer.h>
#include <helpers/esp32/SerialWebSocketInterface.h>
#include <mutex>
#include "CompanionWebPassword.h"

class CompanionWebServer {
public:
  CompanionWebServer();
  void begin(const char* version);
  void loop(const char* nodeName);
  bool handleCommand(const char* command, char* reply);
  SerialWebSocketInterface& interface() { return _ws; }

private:
  SerialWebSocketInterface _ws;
  AsyncWebServer _http, _wsServer;
  std::mutex _mutex;
  CompanionWebAuth _auth;
  CompanionWebPassword _password{"/spiffs/web_auth", "/spiffs/web_auth.tmp", "/spiffs/web_auth.bak"};
  char _node[32] = {};
  const char* _version = nullptr;
  uint32_t _lastCheck = 0;

  bool savePassword(const char* password, bool announce);
  void login(AsyncWebServerRequest* request);
  void logout(AsyncWebServerRequest* request);
  void session(AsyncWebServerRequest* request, bool issueTicket);
  static bool authorize(void* ctx, AsyncWebServerRequest* request);
};

extern CompanionWebServer companion_web;

#endif
