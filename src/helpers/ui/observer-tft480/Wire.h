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
  static constexpr int capacity = 14;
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

inline void wire(Canvas& c, const WireLog& log, Bucket filter = All, bool hold = false) {
  const auto& m = c.metrics;
  const bool small = m.small(), portrait = m.vertical();
  const int left = m.margin;
  const int act = m.wireAction(), type = m.wirePayload();
  const int snr = m.wireSnrEnd(), hop = m.bodyRight();
  const int rssi = portrait ? m.bodyRight() : m.wireRssiEnd();
  if (c.chrome) {
    int y = (m.header + m.wireTop())/2 - 9;
    c.text(left, y, muted, "TIME");
    c.text(act, y, muted, "ACT");
    c.text(type, y, muted, "PAYLOAD");
    if (!portrait) c.text(snr-(small ? 56 : 48), y, muted, "SNR dB");
    if (portrait && small) c.text(rssi-32, y, muted, "RSSI");
    else c.text(rssi-(small ? 52 : 64), y, muted, "RSSI dBm");
    if (!portrait) c.text(hop-(small ? 8 : 24), y, muted, small ? "H" : "HOP");
    c.box(left, m.wireTop()-1, m.bodyWidth(), 1, divider);
  }

  // Filter the displayed snapshot. Older packets in the taller profile's
  // ring must not fill gaps in a shorter window.
  const int rows = m.wireRows();
  const int count = log.count < rows ? log.count : rows;
  const PacketRow* visible[WireLog::capacity];
  int matches = 0;
  for (int age = 0; age < count; ++age) {
    const auto& row = log.rows[log.index(age)];
    if (filter == All || bucket(row.type) == filter) visible[matches++] = &row;
  }
  char buf[32];
  snprintf(buf, sizeof(buf), portrait ? "%s %d/%d" : small ? "%s / %d OF %d" : "%s  /  %d OF %d PACKETS",
           hold ? "HELD" : "LIVE", matches, count);
  c.field(left, m.subtitle(), portrait ? 10 : small ? 16 : 27, hold ? amber : muted,
          buf, false, 1, true, headerBg);

  const int mark = left - (small ? 5 : 7);
  for (int i = 0; i < rows; ++i) {
    const PacketRow* row = i < matches ? visible[i] : nullptr;
    uint32_t sig = 0;
    buf[0] = 0;
    if (row) {
      // Mix time separately so a one-second change cannot cancel a one-step SNR change.
      sig = (DisplayFrameSignature::INITIAL ^ row->seconds) * 16777619u;
      sig = (sig ^ (row->local<<24 | row->type<<16 | row->hops<<8 | uint8_t(row->snrQ4))) * 16777619u;
      sig = (sig ^ (uint32_t(row->action)<<16 | uint16_t(row->rssi))) * 16777619u;
    } else if (!matches && i == rows/2) {
      if (!count) strcpy(buf, hold ? "NO PACKETS HELD" : "WAITING FOR PACKETS");
      else snprintf(buf, sizeof(buf), "NO %s IN LAST %d", abbreviation(filter), count);
      sig = DisplayFrameSignature::append(muted, buf);
    }
    // Include the leading action marker in the row's damage rectangle.
    const Rect bounds = {mark, m.wireTop()+i*m.wireRow(), m.width-left-mark, m.wireRow()};
    if (!c.changed(bounds, sig)) continue;
    if (!c.chrome) c.box(bounds.x, bounds.y, bounds.w, bounds.h, black);
    const int y = bounds.y + (bounds.h-16)/2;
    if (!row) {
      if (*buf) c.text(m.width/2-4*int(strlen(buf)), y, muted, buf);
      continue;
    }
    const bool fwd = row->action == Action::Forward;
    const bool dup = row->action == Action::Duplicate;
    const Color color = fwd ? blue : dup ? salmon : green;
    if (!i) c.box(mark, y+2, 2, 14, color);
    const unsigned long t = row->seconds;
    const unsigned long hours = t/3600;
    if (row->local) snprintf(buf, sizeof(buf), "%02lu:%02lu:%02lu", hours%24, t/60%60, t%60);
    else if (hours < (small ? 100ul : 10000ul)) snprintf(buf, sizeof(buf), "+%02lu:%02lu:%02lu", hours, t/60%60, t%60);
    else if (hours < 10000) snprintf(buf, sizeof(buf), "+%luh%02lum", hours, t/60%60);
    else snprintf(buf, sizeof(buf), "+%luh", hours);
    c.text(left, y, muted, buf);
    c.text(act, y, color, fwd ? "FWD" : dup ? "DUP" : "RX");
    c.text(type, y, white, payload(row->type));
    if (!portrait) {
      snprintf(buf, sizeof(buf), "%+.1f", row->snrQ4/4.0);
      c.plainField(snr-40, y, 5, white, buf, true);
    }
    snprintf(buf, sizeof(buf), "%d", row->rssi);
    c.plainField(rssi-32, y, 4, white, buf, true);
    if (portrait) continue;
    snprintf(buf, sizeof(buf), "%u", row->hops);
    c.plainField(hop-16, y, 2, white, buf, true);
  }
}
}  // namespace tft480
