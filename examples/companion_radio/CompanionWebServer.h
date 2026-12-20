#pragma once

#if defined(ESP32) && defined(ENABLE_COMPANION_WS)

#if defined(ENABLE_PRIVATE_KEY_IMPORT) || defined(ENABLE_PRIVATE_KEY_EXPORT)
#error "ENABLE_COMPANION_WS requires removing private key import and export flags"
#endif
#ifndef ENABLE_WIFI_INTERFACE
#error "ENABLE_COMPANION_WS requires ENABLE_WIFI_INTERFACE"
#endif

#include <helpers/NetworkPolicy.h>
#include <helpers/esp32/TcpListenerPorts.h>
#include <ESPAsyncWebServer.h>
#include <helpers/esp32/SerialWebSocketInterface.h>
#include <atomic>
#include <mutex>
#include "CompanionWebPassword.h"

// AsyncWebServer only exposes wildcard binding, which would include the setup AP.
class CompanionWebListener : private AsyncServer {
public:
  explicit CompanionWebListener(uint16_t port);
  void listen(uint32_t address);
  bool running() const { return _running; }
  AsyncWebServer routes;

private:
  std::atomic<bool> _running{false};
  uint32_t _address = 0;
  bool _reported = false;
};

class CompanionWebServer {
public:
  CompanionWebServer();
#ifdef NETWORK_PREFER_ETHERNET
  static void seedRandom();
#endif
#ifdef ENABLE_COMPANION_WEB_UI
  bool selectWifiSetup();
  bool inWifiSetup() const { return _setup != nullptr; }
#ifdef DISPLAY_CLASS
  void showWifiSetup(class DisplayDriver& display);
#endif
#endif
  void begin(const char* version);
  bool linkUp() const { return _endpoint.address != 0; }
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
  NetworkPolicy::Endpoint _endpoint{};
  uint32_t _lastCheck = 0;
  bool _provision = false;

#ifdef ENABLE_COMPANION_WEB_UI
  struct Setup;
  Setup* _setup = nullptr;
  uint32_t _setupRequestedAt = 0;
  void requestWifiSetup(char* reply);
  void startWifiSetup();
  void loopWifiSetup();
  void setupRequest(AsyncWebServerRequest* request);
#endif
  static bool generatePassword(char (&password)[13]);
  static void sendJson(AsyncWebServerRequest* request, int status, const String& json, const String& cookie = "");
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
