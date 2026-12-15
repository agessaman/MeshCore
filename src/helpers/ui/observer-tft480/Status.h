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

// The pilot and the text on the glass must agree. A fault on any slot
// takes priority over a retry on an earlier one.
struct Report {
  Health severity;
  const char* message;
  int slot;
};

inline Report report(const Status& s) {
  if (s.fault) return {Health::Fault, "RADIO FAULT", 0};
  if (!s.wifi) return {Health::Fault, "WIFI OFFLINE", 0};
  int retry = 0;
  bool configured = false;
  for (int i = 0; i < 6; ++i) {
    const auto& b = s.slots[i];
    if (!b.name) continue;
    configured = true;
    if (!strcmp(b.state, "DOWN")) return {Health::Fault, "DOWN", i+1};
    if (!retry && !strcmp(b.state, "BACKOFF")) retry = i+1;
  }
  if (retry) return {Health::Degraded, "RETRY", retry};
  if (s.rssi <= -85) return {Health::Degraded, "WEAK WIFI", 0};
  if (!s.synced) return {Health::Degraded, "NTP WAIT", 0};
  return {Health::Healthy, configured ? "MQTT OK" : "NO BROKERS", 0};
}

inline Health health(const Status& s) { return report(s).severity; }

inline void outage(char* buf, size_t size, unsigned long seconds) {
  if (seconds >= 86400) snprintf(buf, size, "%lud", seconds/86400);
  else if (seconds >= 3600) snprintf(buf, size, "%luh%02lu", seconds/3600, seconds/60%60);
  else snprintf(buf, size, "%lum%02lu", seconds/60, seconds%60);
}

// Each row belongs to a physical configuration slot. The taller panel
// gives each broker a second line for its name. The 240px panel reserves
// the line for the slot, full state and unabridged publication count.
inline void brokerSlots(Canvas& c, const Status& s, int top, int pitch) {
  const auto& m = c.metrics;
  const bool small = m.small(), portrait = m.vertical();
  const int stateX = portrait ? m.margin+(small ? 56 : 80) : small ? 152 : 272;
  const int cells = small ? 11 : 14;
  char buf[32];
  for (int i = 0; i < 6; ++i) {
    const Broker& b = s.slots[i];
    const int y = top+i*pitch;
    snprintf(buf, sizeof(buf), small ? "MQ%d" : "MQTT %d", i+1);
    c.field(m.margin, y, small ? 3 : 6, b.name ? muted : soft, buf);
    if (!portrait)
      c.field(small ? 40 : 96, y, small ? 13 : 21, b.name ? white : soft, b.name ? b.name : "-");
    else if (!small)
      c.field(m.margin, y+m.row, m.bodyWidth()/8, b.name ? white : soft, b.name ? b.name : "-");
    const char* label = b.name ? b.state : portrait && small ? "-" : "";
    const bool connected = !strcmp(label, "UP");
    const Color state = !b.name ? soft : connected ? green : !strcmp(label, "BACKOFF") ? amber : salmon;
    c.field(stateX, y, 7, state, label);
    if (!b.name) buf[0] = 0;
    else if (connected) snprintf(buf, sizeof(buf), small ? "P%lu" : "PUB %lu", (unsigned long)b.published);
    else if (b.outageKnown) outage(buf, sizeof(buf), b.outageSeconds);
    else strcpy(buf, "--");
    c.field(m.bodyRight()-cells*8, y, cells, connected ? white : state, buf, true);
  }
}

inline void portraitStatus(Canvas& c, const Status& s) {
  const auto& m = c.metrics;
  const int left = m.margin, right = m.bodyRight();
  const int top = m.header+2*m.inset(), pitch = m.small() ? m.row : 2*m.row;
  const int brokers = top+4*m.row+8, footer = brokers+6*pitch+8;
  char buf[64], up[20];
  snprintf(buf, sizeof(buf), "%.3f MHz", s.freq);
  c.field(left, top, 12, s.fault ? salmon : green, buf);
  snprintf(buf, sizeof(buf), "FLOOR %d dBm", s.floor);
  c.field(right-14*8, top, 14, white, buf, true);
  snprintf(buf, sizeof(buf), "BW %.2f   SF%d", s.bw, s.sf);
  c.field(left, top+m.row, 17, white, buf);
  snprintf(buf, sizeof(buf), m.small() ? "NBR %d" : "%d NEIGHBORS", s.neighbors);
  const int cells = m.small() ? 10 : 16;
  c.field(right-cells*8, top+m.row, cells, muted, buf, true);

  const int wifi = top+2*m.row;
  if (c.chrome) c.text(left, wifi, white, "WIFI");
  c.field(left+40, wifi, m.bodyWidth()/8-5, s.wifi ? white : salmon, s.wifi ? s.ssid : "OFFLINE");
  c.field(left, wifi+m.row, 15, muted, s.wifi ? s.ip : "");
  snprintf(buf, sizeof(buf), m.small() ? "RSSI %ddBm" : "RSSI %d dBm", s.rssi);
  const int rssi = m.small() ? 12 : 14;
  c.field(right-rssi*8, wifi+m.row, rssi, s.wifi && s.rssi <= -85 ? amber : muted, s.wifi ? buf : "", true);

  if (c.chrome) {
    c.box(left, brokers-5, m.bodyWidth(), 1, divider);
    c.box(left, footer-5, m.bodyWidth(), 1, divider);
  }
  brokerSlots(c, s, brokers, pitch);
  snprintf(buf, sizeof(buf), "HEAP %luK", (unsigned long)s.heapKB);
  c.field(left, footer, 12, muted, buf);
  snprintf(buf, sizeof(buf), "PSRAM %luK", (unsigned long)s.psramKB);
  c.field(right-14*8, footer, 14, muted, buf, true);
  uptime(up, sizeof(up), s.seconds);
  snprintf(buf, sizeof(buf), "UP %s", up);
  c.field(left, footer+m.row, 15, white, buf);
  c.field(left, footer+2*m.row, m.bodyWidth()/8, muted, s.version);
}

inline void status(Canvas& c, const Status& s) {
  const auto& m = c.metrics;
  const bool small = m.small();
  const int left = m.margin, right = m.bodyRight(), middle = m.statusColumn();
  char buf[64], up[20];
  const Report alert = report(s);
  snprintf(buf, sizeof(buf), small ? "RF %s NTP %s" : "RADIO %s  /  NTP %s",
           s.fault ? (small ? "ERR" : "FAULT") : "OK", s.synced ? "SYNC" : "WAIT");
  c.field(left, m.subtitle(), small ? 16 : 27, muted, buf, false, 1, true, headerBg);
  const Color color = alert.severity == Health::Fault ? salmon :
                      alert.severity == Health::Degraded ? amber : green;
  if (alert.slot) snprintf(buf, sizeof(buf), "MQTT %d %s", alert.slot, alert.message);
  const int alertCells = m.vertical() ? 12 : small ? 19 : 26;
  const int alertY = m.vertical() ? m.titleTop()+9*(m.dataScale-1) :
                     small ? m.subtitle() : m.action().y + m.action().h/2 - 9;
  c.field(right-8*alertCells, alertY, alertCells, color,
          alert.slot ? buf : alert.message, true, 1, true, headerBg);
  if (m.vertical()) return portraitStatus(c, s);

  int y = small ? 42 : 61;
  snprintf(buf, sizeof(buf), "%.3f MHz", s.freq);
  c.field(left, y, small ? 12 : 16, s.fault ? salmon : green, buf);
  snprintf(buf, sizeof(buf), small ? "BW%.2f SF%d" : "BW %.2f   SF%d", s.bw, s.sf);
  c.field(middle, y, small ? 13 : 18, white, buf);
  snprintf(buf, sizeof(buf), small ? "%ddBm" : "FLOOR %d dBm", s.floor);
  c.field(small ? 240 : 336, y, small ? 9 : 16, white, buf, true);

  y = small ? 58 : 84;
  if (c.chrome) c.text(left, y, white, small ? "WF" : "WIFI");
  c.field(small ? 32 : 64, y, small ? 10 : 14, s.wifi ? white : salmon, s.wifi ? s.ssid : "OFFLINE");
  c.field(middle, y, 15, muted, s.wifi ? s.ip : "");
  snprintf(buf, sizeof(buf), small ? "%ddBm" : "RSSI %d dBm", s.rssi);
  c.field(small ? 248 : 336, y, small ? 8 : 16, s.wifi && s.rssi <= -85 ? amber : muted, s.wifi ? buf : "", true);

  if (c.chrome) c.box(left, small ? 75 : 107, m.bodyWidth(), 1, divider);
  brokerSlots(c, s, small ? 76 : 110, small ? 16 : 17);

  if (c.chrome) c.box(left, small ? 173 : 213, m.bodyWidth(), 1, divider);
  y = small ? 176 : 216;
  snprintf(buf, sizeof(buf), "HEAP %luK", (unsigned long)s.heapKB);
  c.field(left, y, small ? 11 : 16, muted, buf);
  snprintf(buf, sizeof(buf), "PSRAM %luK", (unsigned long)s.psramKB);
  c.field(middle, y, small ? 13 : 16, muted, buf);
  snprintf(buf, sizeof(buf), small ? "NBR %d" : "%d NEIGHBORS", s.neighbors);
  c.field(small ? 232 : 336, y, small ? 10 : 16, muted, buf, true);

  uptime(up, sizeof(up), s.seconds);
  snprintf(buf, sizeof(buf), "UP %s", up);
  y = small ? m.titleTop() : m.footer();
  const Color bg = small ? headerBg : black;
  c.field(small ? 80 : left, y, 15, white, buf, false, 1, true, bg);
  c.field(small ? 208 : 144, y, small ? 13 : 40, muted, s.version, true, 1, true, bg);
}
}  // namespace tft480
