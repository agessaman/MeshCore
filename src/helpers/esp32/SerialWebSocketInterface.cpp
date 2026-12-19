#if defined(ESP32) && defined(ENABLE_COMPANION_WS)

#include "SerialWebSocketInterface.h"
#include <ESPAsyncWebServer.h>

namespace {
using Guard = std::lock_guard<std::recursive_mutex>;
constexpr char protocolHeader[] = "Sec-WebSocket-Protocol";
constexpr char protocol[] = "meshcore-companion-v1";

bool offersProtocol(const char* list) {
  while (*list) {
    list += strspn(list, " \t,");
    size_t len = strcspn(list, ",");
    const char* end = list + len;
    while (len && (list[len - 1] == ' ' || list[len - 1] == '\t')) --len;
    if (len == sizeof(protocol) - 1 && !memcmp(list, protocol, len)) return true;
    list = end;
  }
  return false;
}

// ESPAsyncWebServer echoes the whole offer by default.
void selectProtocol(AsyncWebServerRequest* request, ArMiddlewareNext next) {
  bool offered = false;
  for (const auto& header : request->getHeaders()) {
    if (header.name().equalsIgnoreCase(protocolHeader) && offersProtocol(header.value().c_str())) {
      offered = true;
      break;
    }
  }
  request->removeHeader(protocolHeader);
  next();
  auto* response = request->getResponse();
  if (offered && response && response->code() == 101) response->addHeader(protocolHeader, protocol);
}
}

SerialWebSocketInterface::SerialWebSocketInterface() = default;

void SerialWebSocketInterface::begin(AsyncWebServer& server, const char* path, Authorizer authorize, void* ctx) {
  auto* ws = new AsyncWebSocket(path);
  ws->handleHandshake([this, authorize, ctx](AsyncWebServerRequest* request) {
    return isEnabled() && authorize && authorize(ctx, request);
  });
  ws->addMiddleware(selectProtocol);
  ws->onEvent([this](AsyncWebSocket*, AsyncWebSocketClient* client, AwsEventType event,
                     void* arg, uint8_t* data, size_t len) {
    Guard guard(_lock);
    if (event == WS_EVT_CONNECT) {
      if (_client || !isEnabled()) {
        client->close(4001, "busy");
        return;
      }
      _client = client;
      ++_generation;
    } else if (client == _client) {
      if (event == WS_EVT_DISCONNECT) disconnect();
      if (event == WS_EVT_DATA) receive(arg, data, len);
    }
  });
  server.addHandler(ws);
}

void SerialWebSocketInterface::enable() {
  _enabled = true;
}

void SerialWebSocketInterface::disable() {
  Guard guard(_lock);
  _enabled = false;
  disconnect(1001);
}

bool SerialWebSocketInterface::isConnected() const {
  Guard guard(_lock);
  return _client && _client->status() == WS_CONNECTED;
}

uint32_t SerialWebSocketInterface::connectionGeneration() const {
  Guard guard(_lock);
  return _generation;
}

void SerialWebSocketInterface::onSessionBusy() {
  Guard guard(_lock);
  disconnect(4001, "busy");
}

void SerialWebSocketInterface::disconnect(uint16_t code, const char* reason) {
  if (!_client) return;
  auto* client = _client;
  _client = nullptr;
  ++_generation;
#ifdef COMPANION_EXCLUSIVE_SESSION
  _receivedFrame = false;
#endif
  _recv.clear();
  _send.clear();
  _assembling = false;
  _used = _offset = 0;
  if (code) client->close(code, reason);
}

void SerialWebSocketInterface::receive(const void* arg, const uint8_t* data, size_t len) {
  const auto& info = *static_cast<const AwsFrameInfo*>(arg);
  if (info.opcode == WS_TEXT) return disconnect(1003);

  // The TCP chunk index restarts at zero for each WebSocket continuation.
  if (info.index == 0) {
    if (info.opcode != (_assembling ? WS_CONTINUATION : WS_BINARY)) return disconnect(1002);
    if (info.len > MAX_FRAME_SIZE - _used) return disconnect(1009);
    _assembling = true;
  }
  if (!_assembling || info.index != _offset || info.index > info.len || len > info.len - info.index) {
    return disconnect(1002);
  }
  if (len > MAX_FRAME_SIZE - _used) return disconnect(1009);
  if (len) memcpy(_message + _used, data, len);
  _used += len;
  _offset += len;
  if (_offset != info.len) return;
  _offset = 0;
  if (!info.final) return;
  if (!_used) return disconnect(1003);
  if (!_recv.push(_message, _used)) return disconnect(1013, "queue full");
  _used = 0;
  _assembling = false;
}

size_t SerialWebSocketInterface::checkRecvFrame(uint8_t dest[]) {
  Guard guard(_lock);
  const size_t len = _recv.pop(dest);
#ifdef COMPANION_EXCLUSIVE_SESSION
  if (len) _receivedFrame = true;
#endif
  return len;
}

size_t SerialWebSocketInterface::writeFrame(const uint8_t src[], size_t len) {
  Guard guard(_lock);
#ifdef COMPANION_EXCLUSIVE_SESSION
  // A reconnect may occur after the manager checks the owner generation.
  if (!_receivedFrame) return 0;
#endif
  if (!_client || _client->status() != WS_CONNECTED) return 0;
  return _send.push(src, len) ? len : 0;
}

bool SerialWebSocketInterface::canSend() const {
  return _client && _client->status() == WS_CONNECTED && _client->canSend() &&
         _client->queueLen() < COMPANION_WS_QUEUE_SIZE;
}

bool SerialWebSocketInterface::isWriteBusy() const {
  Guard guard(_lock);
  return _client && (_send.full() || !canSend());
}

void SerialWebSocketInterface::loop() {
  Guard guard(_lock);
  while (const auto* frame = _send.front()) {
    if (!canSend() || !_client->binary(frame->buf, frame->len)) break;
    _send.pop();
  }
}

#endif
