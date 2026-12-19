#pragma once

// Companion frames over a WebSocket: one binary message per frame (see docs/companion_web.md).

#if defined(ESP32) && defined(ENABLE_COMPANION_WS)

#include "../BaseSerialInterface.h"
#include "../FrameQueue.h"
#include <atomic>
#include <mutex>

class AsyncWebServer;
class AsyncWebSocketClient;
class AsyncWebServerRequest;

#ifndef COMPANION_WS_QUEUE_SIZE
  #define COMPANION_WS_QUEUE_SIZE 8
#endif

class SerialWebSocketInterface : public BaseSerialInterface {
public:
  // Called from the handshake (AsyncTCP task); return false to reject it with 401/403.
  // Must be thread-safe with respect to the HTTP server that issues tickets.
  typedef bool (*Authorizer)(void* ctx, AsyncWebServerRequest* request);

  SerialWebSocketInterface();

  // Registers the WebSocket handler at `path` on `server`. The caller owns the server and
  // calls server.begin(); this class never touches Wi-Fi.
  void begin(AsyncWebServer& server, const char* path, Authorizer authorize, void* ctx);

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
  // The disconnect callback takes the same lock before the library frees the client.
  AsyncWebSocketClient* _client = nullptr;
  uint32_t _generation = 0;
  FrameQueue<COMPANION_WS_QUEUE_SIZE> _recv;
  FrameQueue<COMPANION_WS_QUEUE_SIZE> _send;
  uint8_t _message[MAX_FRAME_SIZE];
  size_t _used = 0;
  size_t _offset = 0;
  bool _assembling = false;
#ifdef COMPANION_EXCLUSIVE_SESSION
  bool _receivedFrame = false;
#endif

  bool canSend() const;
  void disconnect(uint16_t code = 0, const char* reason = nullptr);
  void receive(const void* arg, const uint8_t* data, size_t len);
};

#endif
