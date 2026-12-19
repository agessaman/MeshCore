#pragma once

#include <deque>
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
