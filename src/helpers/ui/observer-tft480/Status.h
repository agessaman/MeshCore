#pragma once
#include "Graph.h"

namespace tft480 {
struct Broker {
  const char* name = nullptr;
  const char* state = "DOWN";
  uint32_t published = 0, outageSeconds = 0;
  bool outageKnown = false;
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

inline Health health(const Status& s) {
  if (s.fault || !s.wifi) return Health::Fault;
  bool degraded = !s.synced || s.rssi <= -85;
  for (const auto& b : s.slots) {
    if (!b.name) continue;
    if (!strcmp(b.state, "DOWN")) return Health::Fault;
    if (!strcmp(b.state, "BACKOFF")) degraded = true;
  }
  return degraded ? Health::Degraded : Health::Healthy;
}

inline void outage(char* buf, size_t size, unsigned long seconds) {
  if (seconds >= 86400) snprintf(buf, size, "%lud", seconds/86400);
  else if (seconds >= 3600) snprintf(buf, size, "%luh%02lu", seconds/3600, seconds/60%60);
  else snprintf(buf, size, "%lum%02lu", seconds/60, seconds%60);
}

inline void status(Canvas& c, const Status& s) {
  const auto& m = c.metrics;
  const bool small = m.small();
  const int left = m.margin, right = m.width-left;
  const int data = left+(small ? 24 : 52);
  int y = m.header+(small ? 1 : m.inset());
  char buf[96], up[20];
  if (c.chrome) c.text(left, y, muted, small ? "RF" : "RADIO");
  c.field(data, y, 5, s.fault ? salmon : green, s.fault ? "FAULT" : "OK");
  char bandwidth[16];
  snprintf(bandwidth, sizeof(bandwidth), small && s.bw == int(s.bw) ? "%.0f" : "%.2f", s.bw);
  snprintf(buf, sizeof(buf), small ? "%ddBm %.3f BW%s SF%d" : "%d dBm   %.3f MHz   BW %s   SF%d",
           s.floor, s.freq, bandwidth, s.sf);
  int radioCells = (right-data-44)/8;
  c.field(right-radioCells*8, y, radioCells, white, buf, true);
  y += m.row;
  if (c.chrome) c.text(left, y, muted, small ? "WF" : "WIFI");
  int ssidCells = small ? 14 : 18;
  c.field(data, y, ssidCells, s.wifi ? white : salmon, s.wifi ? s.ssid : "OFFLINE");
  {
    snprintf(buf, sizeof(buf), small ? "%d %s" : "%d dBm  %s", s.rssi, s.ip);
    int cells = (right-data)/8-ssidCells;
    c.field(right-cells*8, y, cells, white, s.wifi ? buf : "", true);
  }
  y += m.row + (small ? 2 : 5);
  if (c.chrome) c.box(left, y-1, m.bodyWidth(), 1, divider);
  int first = y;
  int name = data+(small ? 0 : 12), state = small ? left+96 : right-194;
  int slot = 0;
  for (int row = 0; row < 6; ++row, y += m.row) {
    while (slot < 6 && !s.slots[slot].name) ++slot;
    const Broker* b = slot < 6 ? &s.slots[slot++] : nullptr;
    snprintf(buf, sizeof(buf), small ? "MQ%d" : "MQTT %d", slot);
    c.field(left, y, ((small ? state : name)-left)/8, muted, b ? buf : small && !row ? "NO BROKERS" : "");
    if (!small) c.field(name, y, (state-name)/8-1, white, b ? b->name : row == 0 ? "NO BROKERS" : "");
    const char* label = b ? b->state : "";
    bool connected = !strcmp(label, "UP");
    Color color = connected ? green : !strcmp(label, "BACKOFF") ? amber : salmon;
    c.field(state, y, 7, color, label);
    if (b && connected)
      snprintf(buf, sizeof(buf), small ? "P%lu" : "PUB %lu", (unsigned long)b->published);
    else if (b && b->outageKnown) outage(buf, sizeof(buf), b->outageSeconds);
    else strcpy(buf, "--");
    int cells = small ? 11 : 15;
    c.field(right-cells*8, y, cells, muted, b ? buf : "", true);
  }
  y = first+6*m.row+(small ? 2 : 6);
  if (c.chrome) c.box(left, y-1, m.bodyWidth(), 1, divider);
  if (c.chrome) c.text(left, y, muted, "NTP");
  c.field(left+32, y, 4, s.synced ? green : amber, s.synced ? "SYNC" : "WAIT");
  snprintf(buf, sizeof(buf), small ? "HEAP %luK PSRAM %luK NBR %d" : "HEAP %luK  PSRAM %luK  NEIGHBORS %d",
           (unsigned long)s.heapKB, (unsigned long)s.psramKB, s.neighbors);
  c.field(left+72, y, (m.bodyWidth()-72)/8, white, buf, true);
  y = small ? m.header/2-7 : y+m.row;
  uptime(up, sizeof(up), s.seconds);
  snprintf(buf, sizeof(buf), "UP %s", up);
  int start = small ? left+80 : left;
  c.field(start, y, 14, white, buf, false, 1, true, small ? bezel : black);
  c.field(start+120, y, (right-start-120)/8, muted, s.version, true, 1, true, small ? bezel : black);
}
}  // namespace tft480
