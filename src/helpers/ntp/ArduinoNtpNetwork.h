#pragma once

#include <Arduino.h>
#include <Udp.h>
#include "NtpClient.h"

// NtpNetwork over an Arduino UDP socket.
//   ESP32:            WiFiUDP (works over Wi-Fi and Ethernet), lwIP async DNS.
//   nRF52 + RAK13800: EthernetUDP, the W5100S library's DNS client.
#if defined(ESP_PLATFORM)
  #include <WiFiUdp.h>
  typedef WiFiUDP NtpUdp;
#elif defined(NRF52_PLATFORM) && defined(ETHERNET_ENABLED)
  #include <RAK13800_W5100S.h>
  typedef EthernetUDP NtpUdp;
#else
  #error "ArduinoNtpNetwork supports ESP32 and nRF52 with RAK13800 Ethernet"
#endif

class ArduinoNtpNetwork : public NtpNetwork {
  UDP& _udp;

public:
  explicit ArduinoNtpNetwork(UDP& udp) : _udp(udp) {}

  Lookup resolve(const char* host, uint32_t& ip) override;
  bool open(uint16_t local_port) override { return _udp.begin(local_port) == 1; }
  bool send(uint32_t ip, uint16_t port, const uint8_t* data, size_t len) override;
  int receive(uint8_t* buf, size_t cap, uint32_t& ip, uint16_t& port) override;
  void close() override { _udp.stop(); }
  void random(uint8_t* buf, size_t len) override;
  void setSystemTime(uint32_t epoch, bool allow_backward) override;
};
