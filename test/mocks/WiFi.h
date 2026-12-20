#pragma once

#include <deque>
#include <functional>
#include <memory>
#include <vector>

struct WiFiClient {
  struct Peer {
    std::deque<uint8_t> input;
    std::vector<uint8_t> output;
    bool connected = true;
  };
  std::shared_ptr<Peer> peer;
  explicit operator bool() const { return connected(); }
  bool connected() const { return peer && peer->connected; }
  void stop() { if (peer) peer->connected = false; }
  int available() const { return peer->input.size(); }
  int read(uint8_t* data, size_t len) {
    size_t n = 0;
    while (n < len && available()) {
      data[n++] = peer->input.front();
      peer->input.pop_front();
    }
    return n;
  }
  size_t readBytes(uint8_t* data, size_t len) { return read(data, len); }
  void write(const uint8_t* data, size_t len) {
    peer->output.insert(peer->output.end(), data, data + len);
  }
};

struct WiFiServer {
  static inline WiFiClient next;
  void begin(int) {}
  WiFiClient available() {
    WiFiClient client = next;
    next = {};
    return client;
  }
};

enum WiFiEvent_t {
  ARDUINO_EVENT_WIFI_STA_DISCONNECTED, ARDUINO_EVENT_WIFI_STA_LOST_IP, ARDUINO_EVENT_WIFI_STA_STOP,
  ARDUINO_EVENT_WIFI_STA_GOT_IP, ARDUINO_EVENT_ETH_DISCONNECTED, ARDUINO_EVENT_ETH_STOP, ARDUINO_EVENT_ETH_GOT_IP
};
struct WiFiEventInfo_t {
  struct { bool ip_changed; } got_ip;
};
struct MockWiFi {
  using Callback = std::function<void(WiFiEvent_t, WiFiEventInfo_t)>;
  Callback notify;
  void onEvent(Callback handler) { notify = handler; }
};
inline MockWiFi WiFi;
