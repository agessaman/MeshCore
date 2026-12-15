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
  const auto& m = c.metrics;
  const bool small = m.small();
  const int left = m.margin, right = m.width-left;
  const int data = left+(small ? 48 : 52);
  int y = m.header+m.inset();
  char buf[96], up[20];
  c.text(left, y, muted, "RADIO");
  c.text(data, y, s.fault ? salmon : green, s.fault ? "FAULT" : "OK");
  snprintf(buf, sizeof(buf), small ? "%ddB %.3f BW%.2f SF%d" : "%d dBm   %.3f MHz   BW %.2f   SF%d",
           s.floor, s.freq, s.bw, s.sf);
  int radioCells = (right-data-44)/8;
  c.field(right-radioCells*8, y, radioCells, white, buf, true);
  y += m.row;
  c.text(left, y, muted, "WIFI");
  int ssidCells = small ? 11 : 18;
  c.field(data, y, ssidCells, s.wifi ? white : salmon, s.wifi ? s.ssid : "OFFLINE");
  if (s.wifi) {
    snprintf(buf, sizeof(buf), small ? "%d %s" : "%d dBm  %s", s.rssi, s.ip);
    int cells = (right-data)/8-ssidCells;
    c.field(right-cells*8, y, cells, white, buf, true);
  }
  y += m.row + (small ? 1 : 5);
  c.box(left, y-1, m.bodyWidth(), 1, violet);
  int first = y;
  int name = data+(small ? 0 : 12), state = right-(small ? 152 : 194);
  for (int i = 0; i < 6; ++i) {
    const Broker& b = s.slots[i];
    if (!b.name) continue;
    snprintf(buf, sizeof(buf), small ? "MQ%d" : "MQTT %d", i+1);
    c.text(left, y, muted, buf);
    c.field(name, y, (state-name)/8-1, white, b.name);
    Color color = !strcmp(b.state, "UP") ? green : !strcmp(b.state, "BACKOFF") ? blue : salmon;
    c.field(state, y, 7, color, b.state);
    snprintf(buf, sizeof(buf), small ? "P%lu" : "PUB %lu", (unsigned long)b.published);
    int cells = small ? 11 : 15;
    c.field(right-cells*8, y, cells, muted, buf, true);
    y += m.row;
  }
  if (y == first) c.text(left, y, muted, "NO MQTT SLOTS CONFIGURED");
  y = first+6*m.row+(small ? 1 : 6);
  c.box(left, y-1, m.bodyWidth(), 1, violet);
  c.text(left, y, muted, "NTP");
  c.text(left+32, y, s.synced ? green : salmon, s.synced ? "SYNC" : "WAIT");
  snprintf(buf, sizeof(buf), small ? "HEAP %luK PSRAM %luK N %d" : "HEAP %luK  PSRAM %luK  NEIGHBORS %d",
           (unsigned long)s.heapKB, (unsigned long)s.psramKB, s.neighbors);
  c.field(left+80, y, (m.bodyWidth()-80)/8, white, buf, true);
  y += m.row;
  uptime(up, sizeof(up), s.seconds);
  snprintf(buf, sizeof(buf), "UP %s", up);
  c.field(left, y, 16, white, buf);
  c.field(left+136, y, (m.bodyWidth()-136)/8, muted, s.version, true);
}
}  // namespace tft480
