#pragma once

// Companion frames over a WebSocket: one binary message per frame (see docs/companion_web.md).

#if defined(ESP32) && defined(ENABLE_COMPANION_WS)

#include "../BaseSerialInterface.h"
#include "../CompanionPeerFrames.h"
#include <atomic>
#include <mutex>

class AsyncWebServer;
class AsyncWebSocket;
class AsyncWebServerRequest;

#ifndef COMPANION_WS_QUEUE_SIZE
  #define COMPANION_WS_QUEUE_SIZE 8
#endif

class SerialWebSocketInterface : public BaseSerialInterface {
public:
  // The handshake runs on the AsyncTCP task and rejects failures with HTTP 401.
  typedef bool (*Authorizer)(void* ctx, AsyncWebServerRequest* request);

  SerialWebSocketInterface();

  // The caller owns the server and starts the listener.
  void begin(AsyncWebServer& server, const char* path, Authorizer authorize, void* ctx);

  // Discard peer and pending upgrades when the selected medium or its address changes.
  void invalidateLink();

  // BaseSerialInterface
  void enable() override;
  void disable() override;
  bool isEnabled() const override { return _enabled; }
  bool isConnected() const override;
  void loop() override;
  bool isWriteBusy() const override;
  size_t writeFrame(const uint8_t src[], size_t len) override;
  size_t checkRecvFrame(uint8_t dest[]) override;
  uint32_t connectionGeneration() const override;
  void onSessionBusy() override;   // another transport owns the session: close with 4001

private:
  std::atomic<bool> _enabled{false};
  mutable std::recursive_mutex _lock;
  AsyncWebSocket* _socket = nullptr;
  uint32_t _clientId = 0;
  uint32_t _closingId = 0;
  uint16_t _closeCode = 0;
  uint32_t _linkEpoch = 0;
  CompanionPeerFrames<COMPANION_WS_QUEUE_SIZE> _frames;
  size_t _offset = 0;
  bool _assembling = false;

  void detach(uint16_t code = 0);
  uint16_t receive(const void* arg, const uint8_t* data, size_t len);
};

#endif
