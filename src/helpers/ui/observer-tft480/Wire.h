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

inline void wire(Canvas& c, const WireLog& log, Bucket filter = All) {
  const auto& m = c.metrics;
  const int left = m.margin, right = m.width-m.margin;
  const int act = left + (m.small() ? 80 : 100), type = act + (m.small() ? 36 : 56);
  const int hop = right - (m.small() ? 16 : 32);
  const int rssi = hop - (m.small() ? 36 : 64), snr = rssi - (m.small() ? 48 : 56);
  int y = m.header + m.inset();
  if (c.chrome) {
    c.text(left, y, muted, "TIME");
    c.text(act, y, muted, "ACT");
    c.text(type, y, muted, "PAYLOAD");
    c.text(snr+16, y, muted, "SNR");
    c.text(rssi, y, muted, "RSSI");
    c.text(hop+(m.small() ? 8 : 0), y, muted, m.small() ? "H" : "HOP");
    c.box(left, m.wireTop()-1, m.bodyWidth(), 1, edge);
  }
  int age = 0;
  int matches = 0;
  for (int i = 0; i <= WireLog::capacity; ++i) {
    int row = m.wireTop()+i*m.wireRow();
    y = row + (m.wireRow()-16)/2;
    while (age < log.count && filter != All && bucket(log.rows[log.index(age)].type) != filter) ++age;
    bool found = age < log.count;
    const PacketRow& r = log.rows[log.index(age)];
    uint32_t sig = found ? r.seconds : 0;
    char buf[32] = {};
    if (found) {
      ++matches;
      ++age;
      sig = (sig ^ (r.local<<24 | r.type<<16 | r.hops<<8 | uint8_t(r.snrQ4))) * 16777619u;
      sig = (sig ^ uint16_t(r.rssi)) * 16777619u + uint32_t(r.action) + 2;
    } else if (filter != All && i == matches + (matches < WireLog::capacity ? 1 : 0)) {
      if (matches) snprintf(buf, sizeof(buf), "%d %s IN LAST %d", matches, abbreviation(filter), log.count);
      else snprintf(buf, sizeof(buf), "NO %s IN LAST %d", abbreviation(filter), log.count);
      sig = DisplayFrameSignature::append(muted, buf);
    } else if (filter == All && !matches && i == 3) {
      strcpy(buf, "WAITING FOR PACKETS");
      sig = 1;
    }
    if (!c.changed({left, row, m.bodyWidth(), m.wireRow()}, sig)) continue;
    c.box(left, row, m.bodyWidth(), m.wireRow(), found && i%2 ? bezel : black);
    if (!found) {
      if (*buf) c.text(m.width/2-4*int(strlen(buf)), y, muted, buf);
      continue;
    }
    uint32_t t = r.seconds;
    snprintf(buf, sizeof(buf), "%s%02lu:%02lu:%02lu", r.local ? "" : "+",
             (unsigned long)(r.local ? t/3600%24 : t/3600),
             (unsigned long)(t/60%60), (unsigned long)(t%60));
    c.plainField(left, y, (act-left)/8, muted, buf);
    if (r.action == Action::Forward) c.text(act, y, blue, "FWD");
    else if (r.action == Action::Duplicate) c.text(act, y, salmon, "DROP");
    else c.text(act, y, green, "RX");
    c.plainField(type, y, (snr-type)/8, white, payload(r.type));
    snprintf(buf, sizeof(buf), "%+.1f", r.snrQ4/4.0);
    c.plainField(snr, y, 5, white, buf, true);
    snprintf(buf, sizeof(buf), "%d", r.rssi);
    c.plainField(rssi, y, 4, white, buf, true);
    snprintf(buf, sizeof(buf), "%u", r.hops);
    c.plainField(hop, y, 2, white, buf, true);
  }
}
}  // namespace tft480
