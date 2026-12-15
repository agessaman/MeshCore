#pragma once
#include "Canvas.h"

namespace tft480 {
enum class Action { Received, Forward, Duplicate };
struct PacketRow {
  const void* key;
  uint32_t seconds;
  bool local;
  uint8_t type;
  uint8_t hops;
  int8_t snrQ4;
  int16_t rssi;
  Action action;
};

// Both hooks run on the mesh loop. A flood can sit in the delayed queue,
// so pair its routing decision by packet identity, never by newest row.
struct WireLog {
  static constexpr int capacity = 7;
  PacketRow rows[capacity] = {};
  int head = 0, count = 0;
  bool dirty = false;

  int index(int age) const { return (head + capacity - age) % capacity; }
  void push(PacketRow row) {
    head = (head + 1) % capacity;
    rows[head] = row;
    if (count < capacity) ++count;
    dirty = true;
  }
  void resolve(const void* key, Action action) {
    for (int i = 0; i < count; ++i) {
      PacketRow& r = rows[index(i)];
      if (r.key != key) continue;
      r.key = nullptr;
      r.action = action;
      dirty = true;
      break;
    }
  }
};

inline const char* payload(uint8_t type) {
  static const char* names[] = {"REQ", "RESPONSE", "TXT_MSG", "ACK", "ADVERT", "GRP_TXT",
      "GRP_DATA", "ANON_REQ", "PATH", "TRACE", "MULTIPART", "CONTROL", "?", "?", "?", "RAW"};
  return type < 16 ? names[type] : "?";
}

inline void wire(Canvas& c, const WireLog& log) {
  c.text(18, 53, muted, "TIME");
  c.text(116, 53, muted, "ACT");
  c.text(178, 53, muted, "PAYLOAD");
  c.text(310, 53, muted, "SNR");
  c.text(366, 53, muted, "RSSI");
  c.text(430, 53, muted, "HOP");
  c.box(16, 73, 448, 1, edge);
  if (!log.count) c.text(156, 145, muted, "WAITING FOR PACKETS");
  for (int i = 0; i < log.count; ++i) {
    const PacketRow& r = log.rows[log.index(i)];
    int y = 81 + i*24;
    if (i%2) c.box(10, y-4, 460, 24, bezel);
    char buf[24];
    uint32_t t = r.seconds;
    snprintf(buf, sizeof(buf), "%s%02lu:%02lu:%02lu", r.local ? "" : "+",
             (unsigned long)(r.local ? t/3600%24 : t/3600),
             (unsigned long)(t/60%60), (unsigned long)(t%60));
    c.field(18, y, 12, muted, buf);
    if (r.action == Action::Forward) c.text(116, y, blue, "FWD");
    else if (r.action == Action::Duplicate) c.text(116, y, salmon, "DROP");
    else c.text(116, y, green, "RX");
    c.text(178, y, white, payload(r.type));
    snprintf(buf, sizeof(buf), "%+.1f", r.snrQ4/4.0);
    c.field(278, y, 7, white, buf, true);
    snprintf(buf, sizeof(buf), "%d", r.rssi);
    c.field(350, y, 6, white, buf, true);
    snprintf(buf, sizeof(buf), "%u", r.hops);
    c.field(430, y, 3, white, buf, true);
  }
}
}  // namespace tft480
