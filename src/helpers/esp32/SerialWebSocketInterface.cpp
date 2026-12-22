#if defined(ESP32) && defined(ENABLE_COMPANION_WS)

#include "SerialWebSocketInterface.h"
#include <ESPAsyncWebServer.h>
#include <WiFi.h>
#ifdef NETWORK_PREFER_ETHERNET
#include <helpers/NetworkLink.h>
#endif

#if COMPANION_WS_DEBUG
  #define WS_LOG(F, ...) Serial.printf("WS: " F "\n", ##__VA_ARGS__)
#else
  #define WS_LOG(...) {}
#endif

namespace {
using Guard = std::lock_guard<std::recursive_mutex>;
constexpr char linkEpoch[] = "companion-link";

// ESPAsyncWebServer echoes the entire protocol header.
bool exactProtocol(AsyncWebServerRequest* request) {
  bool found = false;
  for (const auto& header : request->getHeaders()) {
    if (!header.name().equalsIgnoreCase("Sec-WebSocket-Protocol")) continue;
    if (found || header.value() != "meshcore-companion-v1") return false;
    found = true;
  }
  return found;
}
}

SerialWebSocketInterface::SerialWebSocketInterface() = default;

void SerialWebSocketInterface::begin(AsyncWebServer& server, const char* path, Authorizer authorize, void* ctx) {
  if (_socket) return;
  _socket = new AsyncWebSocket(path);
  WiFi.onEvent([this](WiFiEvent_t event, WiFiEventInfo_t info) {
#ifdef NETWORK_PREFER_ETHERNET
    // Arduino delivers Ethernet events here too. Ignore the idle/fallback
    // interface, notably the STA disconnect when Ethernet takes over.
    const auto selected = activeNetworkLink().medium();
    if (selected == NetworkMedium::Ethernet) {
      if (event == ARDUINO_EVENT_ETH_DISCONNECTED || event == ARDUINO_EVENT_ETH_STOP ||
          (event == ARDUINO_EVENT_ETH_GOT_IP && info.got_ip.ip_changed)) invalidateLink();
      return;
    }
    if (selected != NetworkMedium::WiFi) return;
    if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP && info.got_ip.ip_changed) invalidateLink();
#endif
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED || event == ARDUINO_EVENT_WIFI_STA_LOST_IP ||
        event == ARDUINO_EVENT_WIFI_STA_STOP) invalidateLink();
  });
  _socket->handleHandshake([this, authorize, ctx](AsyncWebServerRequest* request) {
    if (!authorize || !exactProtocol(request) || request->header("Sec-WebSocket-Version") != "13") {
      WS_LOG("reject: protocol/version");
      return false;
    }
    {
      Guard guard(_lock);
      if (!isEnabled()) {
        WS_LOG("reject: disabled");
        return false;
      }
      request->setAttribute(linkEpoch, (long)_linkEpoch);
    }
    bool ok = authorize(ctx, request);
    WS_LOG("handshake %s", ok ? "accepted" : "reject: auth");
    return ok;
  });
  _socket->onEvent([this](AsyncWebSocket* socket, AsyncWebSocketClient* client, AwsEventType event,
                          void* arg, uint8_t* data, size_t len) {
    Guard guard(_lock);
    const uint32_t id = client->id();
    if (event == WS_EVT_CONNECT) {
      auto* request = static_cast<AsyncWebServerRequest*>(arg);
      if (!isEnabled() || !request || request->getAttribute(linkEpoch, -1L) != (long)_linkEpoch) {
        WS_LOG("connect %u closed 1001 (link changed)", id);
        client->close(1001);
        return;
      }
      if (_clientId || _closingId) {
        WS_LOG("connect %u busy (client %u closing %u)", id, _clientId, _closingId);
        client->close(4001, "busy");
        return;
      }

      _clientId = id;
      WS_LOG("connect %u", id);
      _frames.transition();
      client->setCloseClientOnQueueFull(false);
      // A phone that leaves Wi-Fi sends no FIN. Free its slot after about 40 s.
      client->client()->setKeepAlive(10000, 3);
      // WS_EVT_DISCONNECT runs in the destructor, too late to protect a concurrent send.
      client->client()->onDisconnect([this, socket, id](void*, AsyncClient* tcp) {
        {
          Guard guard(_lock);
          WS_LOG("tcp disconnect %u", id);
          if (_clientId == id) detach();
          if (_closingId == id) _closingId = 0;
        }
        // Mirror the library's disconnect handler on the single AsyncTCP task.
        for (auto& peer : socket->getClients()) {
          if (peer.id() != id) continue;
          peer._onDisconnect();
          break;
        }
        delete tcp;
      });
    } else if (id == _clientId) {
      if (event == WS_EVT_DISCONNECT) detach();
      if (event == WS_EVT_DATA) {
        uint16_t code = receive(arg, data, len);
        if (code) {
          detach();
          client->close(code, code == 1013 ? "queue full" : nullptr);
        }
      }
    }
  });
  server.addHandler(_socket);
}

void SerialWebSocketInterface::enable() {
  _enabled = true;
}

void SerialWebSocketInterface::disable() {
  Guard guard(_lock);
  _enabled = false;
  invalidateLink();
}

void SerialWebSocketInterface::invalidateLink() {
  Guard guard(_lock);
  ++_linkEpoch;
  detach(1001);
}

bool SerialWebSocketInterface::isConnected() const {
  Guard guard(_lock);
  return _clientId != 0;
}

uint32_t SerialWebSocketInterface::connectionGeneration() const {
  Guard guard(_lock);
  return _frames.generation;
}

void SerialWebSocketInterface::onSessionBusy() {
  Guard guard(_lock);
  detach(4001);
}

void SerialWebSocketInterface::detach(uint16_t code) {
  if (!_clientId) return;
  if (code) {
    _closingId = _clientId;
    _closeCode = code;
  }
  _clientId = 0;
  _frames.transition();
  _assembling = false;
  _offset = 0;
}

uint16_t SerialWebSocketInterface::receive(const void* arg, const uint8_t* data, size_t len) {
  const auto& info = *static_cast<const AwsFrameInfo*>(arg);
  if (info.opcode == WS_TEXT) return 1003;
  if (info.index != _offset || info.index > info.len || len > info.len - info.index) return 1002;

  // The TCP chunk index restarts at zero for each WebSocket continuation.
  if (info.index == 0) {
    if (info.opcode != (_assembling ? WS_CONTINUATION : WS_BINARY)) return 1002;
    if (info.len > MAX_FRAME_SIZE - _frames.used()) return 1009;
    _assembling = true;
  }
  if (!_frames.append(data, len)) return 1009;
  _offset += len;
  if (_offset != info.len) return 0;
  _offset = 0;
  if (!info.final) return 0;
  if (!_frames.used()) return 1003;
  _assembling = false;
  return _frames.finish() ? 0 : 1013;
}

size_t SerialWebSocketInterface::checkRecvFrame(uint8_t dest[]) {
  Guard guard(_lock);
  return _frames.read(dest);
}

size_t SerialWebSocketInterface::writeFrame(const uint8_t src[], size_t len) {
  Guard guard(_lock);
  return _clientId && _frames.write(src, len) ? len : 0;
}

bool SerialWebSocketInterface::isWriteBusy() const {
  Guard guard(_lock);
  return _frames.send.full();
}

void SerialWebSocketInterface::loop() {
  uint32_t id;
  {
    Guard guard(_lock);
    id = _closingId ? _closingId : _clientId;
    if (!id) return;
  }
  // CONNECT holds the server lock before taking ours. Look up first and revalidate under ours.
  auto* client = _socket->client(id);
  Guard guard(_lock);
  if (id == _closingId) {
    _closingId = 0;
    if (client) client->close(_closeCode, _closeCode == 4001 ? "busy" : nullptr);
    return;
  }
  if (id != _clientId) return;
  if (!client) return detach();
  while (const auto* frame = _frames.send.front()) {
    if (!client->canSend() || client->queueLen() >= COMPANION_WS_QUEUE_SIZE ||
        !client->binary(frame->buf, frame->len)) break;
    _frames.send.pop();
  }
}

#endif
