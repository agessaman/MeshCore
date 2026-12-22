#pragma once

#include <functional>
#include <list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

enum AwsEventType { WS_EVT_CONNECT, WS_EVT_DISCONNECT, WS_EVT_DATA };
enum { WS_CONTINUATION, WS_TEXT, WS_BINARY };
struct AwsFrameInfo {
  int opcode;
  bool final;
  uint64_t index, len;
};

struct AsyncWebServerRequest {
  struct Header {
    std::string protocol;
    Header name() const { return *this; }
    bool equalsIgnoreCase(const char* name) const { return !strcmp(name, "Sec-WebSocket-Protocol"); }
    std::string value() const { return protocol; }
  };
  std::vector<Header> headers = {{"meshcore-companion-v1"}};
  long epoch = -1;
  const auto& getHeaders() const { return headers; }
  std::string header(const char*) { return "13"; }
  void setAttribute(const char*, long value) { epoch = value; }
  long getAttribute(const char*, long) { return epoch; }
};

struct AsyncClient {
  using Handler = std::function<void(void*, AsyncClient*)>;
  Handler disconnect;
  uint32_t keepAliveMs = 0;
  uint8_t keepAliveCount = 0;
  void onDisconnect(Handler handler) { disconnect = handler; }
  void setKeepAlive(uint32_t ms, uint8_t count) {
    keepAliveMs = ms;
    keepAliveCount = count;
  }
};

struct AsyncWebSocket;
struct AsyncWebSocketClient {
  AsyncWebSocket* server;
  uint32_t number;
  std::unique_ptr<AsyncClient> tcp{new AsyncClient()};
  uint16_t code = 0;
  bool closeWhenFull = true;
  std::vector<std::vector<uint8_t>> sent;

  AsyncWebSocketClient(AsyncWebSocket* owner, uint32_t id) : server(owner), number(id) {}
  uint32_t id() const { return number; }
  AsyncClient* client() { return tcp.get(); }
  void setCloseClientOnQueueFull(bool close) { closeWhenFull = close; }
  void close(uint16_t value, const char* = nullptr) { code = value; }
  bool canSend() { return sent.size() < 32; }
  size_t queueLen() { return sent.size(); }
  bool binary(const uint8_t* data, size_t len) {
    sent.emplace_back(data, data + len);
    return true;
  }
  void _onDisconnect();
};

struct AsyncWebSocket {
  std::list<AsyncWebSocketClient> clients;
  std::function<bool(AsyncWebServerRequest*)> handshake;
  std::function<void(AsyncWebSocket*, AsyncWebSocketClient*, AwsEventType, void*, uint8_t*, size_t)> event;
  std::function<void()> afterLookup;

  explicit AsyncWebSocket(const char*) {}
  void handleHandshake(decltype(handshake) fn) { handshake = fn; }
  void onEvent(decltype(event) fn) { event = fn; }
  auto& getClients() { return clients; }
  AsyncWebSocketClient* client(uint32_t id) {
    for (auto& c : clients) {
      if (c.id() != id || c.code) continue;
      auto* result = &c;
      if (auto fn = std::exchange(afterLookup, {})) fn();
      return result;
    }
    return nullptr;
  }
  AsyncWebSocketClient& connect(uint32_t id, AsyncWebServerRequest& request) {
    clients.emplace_back(this, id);
    event(this, &clients.back(), WS_EVT_CONNECT, &request, nullptr, 0);
    return clients.back();
  }
  void disconnect(AsyncWebSocketClient& c) {
    if (auto fn = c.tcp->disconnect) fn(nullptr, c.tcp.release());
    else c._onDisconnect();
  }
};

inline void AsyncWebSocketClient::_onDisconnect() {
  for (auto it = server->clients.begin(); it != server->clients.end(); ++it) {
    if (&*it != this) continue;
    server->event(server, this, WS_EVT_DISCONNECT, nullptr, nullptr, 0);
    server->clients.erase(it);
    return;
  }
}

struct AsyncWebServer {
  std::unique_ptr<AsyncWebSocket> socket;
  void addHandler(AsyncWebSocket* handler) { socket.reset(handler); }
};
