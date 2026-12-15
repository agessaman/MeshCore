#pragma once
#include "Graph.h"

namespace tft480 {
struct Broker {
  const char* name = nullptr;
  const char* state = "DOWN";
  uint32_t published = 0;
};

struct Status {
  bool fault = false, synced = false, wifi = false;
  int floor = 0, sf = 0, rssi = 0, neighbors = 0;
  float freq = 0, bw = 0;
  uint32_t heapKB = 0, psramKB = 0, seconds = 0;
  const char* ssid = "";
  const char* ip = "";
  const char* version = "";
  Broker slots[6];
};

inline void status(Canvas& c, const Status& s) {
  char buf[96], up[20];
  c.text(16, 50, muted, "RADIO");
  c.text(68, 50, s.fault ? salmon : green, s.fault ? "FAULT" : "OK");
  snprintf(buf, sizeof(buf), "%d dBm   %.3f MHz   BW %.2f   SF%d", s.floor, s.freq, s.bw, s.sf);
  c.field(116, 50, 44, white, buf, true);

  c.text(16, 68, muted, "WIFI");
  c.field(68, 68, 18, s.wifi ? white : salmon, s.wifi ? s.ssid : "OFFLINE");
  if (s.wifi) {
    snprintf(buf, sizeof(buf), "%d dBm  %s", s.rssi, s.ip);
    c.field(216, 68, 31, white, buf, true);
  }
  c.box(15, 87, 450, 1, violet);
  int y = 91;
  for (int i = 0; i < 6; ++i) {
    const Broker& b = s.slots[i];
    if (!b.name) continue;
    snprintf(buf, sizeof(buf), "MQTT %d", i+1);
    c.text(16, y, muted, buf);
    c.field(80, y, 22, white, b.name);
    Color color = !strcmp(b.state, "UP") ? green : !strcmp(b.state, "BACKOFF") ? blue : salmon;
    c.field(270, y, 7, color, b.state);
    snprintf(buf, sizeof(buf), "PUB %lu", (unsigned long)b.published);
    c.field(344, y, 15, muted, buf, true);
    y += 18;
  }
  if (y == 91) c.text(16, y, muted, "NO MQTT SLOTS CONFIGURED");
  c.box(15, 200, 450, 1, violet);
  c.text(16, 205, muted, "NTP");
  c.text(52, 205, s.synced ? green : salmon, s.synced ? "SYNC" : "WAIT");
  snprintf(buf, sizeof(buf), "HEAP %luK  PSRAM %luK  NEIGHBORS %d",
           (unsigned long)s.heapKB, (unsigned long)s.psramKB, s.neighbors);
  c.field(104, 205, 45, white, buf, true);
  uptime(up, sizeof(up), s.seconds);
  snprintf(buf, sizeof(buf), "UP %s", up);
  c.field(16, 226, 19, white, buf);
  c.field(184, 226, 35, muted, s.version, true);
}
}  // namespace tft480
