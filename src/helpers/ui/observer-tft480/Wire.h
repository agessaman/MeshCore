#pragma once
#include "Canvas.h"
#include <Packet.h>

namespace tft480 {
enum class Action { Received, Forward, Duplicate };
struct WireAction { const char* label; Color color; };

inline WireAction wireAction(Action action) {
  if (action == Action::Forward) return {"FWD", blue};
  if (action == Action::Duplicate) return {"DUP", salmon};
  return {"RX", green};
}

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

// Hit testing and drawing use exactly the same newest-first window. Filter
// *after* clipping to the current orientation, never backfill from older rows.
struct WireRows {
  int count, matches = 0;
  int slots[WireLog::capacity];
  WireRows(const WireLog& log, Bucket filter, const Metrics& m) {
    count = log.count < m.wireRows() ? log.count : m.wireRows();
    for (int age = 0; age < count; ++age) {
      int slot = log.index(age);
      if (filter == All || bucket(log.rows[slot].type) == filter) slots[matches++] = slot;
    }
  }
  int hit(int x, int y, const Metrics& m) const {
    if (x < 0 || x >= m.width || y < m.wireTop()) return -1;
    int i = (y-m.wireTop())/m.wireRow();
    return i < matches ? slots[i] : -1;
  }
};

struct WireFrame {
  static constexpr int pageSize = 128;
  uint8_t size;
  uint8_t bytes[MAX_TRANS_UNIT];
};

struct WireArchive {
  WireFrame live[WireLog::capacity], visible[WireLog::capacity];
  static_assert(6 + MAX_PATH_SIZE + MAX_PACKET_PAYLOAD <= MAX_TRANS_UNIT,
                "Capture must hold the largest parsed transport frame");
};

struct WireMonitor {
  WireLog live, visible;
  WireArchive* archive = nullptr;  // one allocation in PSRAM, optional
  uint8_t pending = 0;
  enum class Press : uint8_t { Idle, Control, Blocked, Row, Drag };
  Press press = Press::Idle;
  int highlight = -1;

  void receive(const mesh::Packet& pkt, uint32_t seconds, bool local, int16_t rssi) {
    live.push({&pkt, seconds, local, pkt.getPayloadType(), pkt.getPathHashCount(),
               pkt._snr, rssi, Action::Received});
    // Only parsed packets reach logRx. Capture before routing can consume or
    // append hops. The row key is only for matching the later routing decision.
    if (archive) {
      auto& raw = archive->live[live.head];
      raw.size = pkt.writeTo(raw.bytes);
      if (pending < WireLog::capacity) ++pending;
    }
  }

  bool tracking() const { return press == Press::Row || press == Press::Drag; }
  bool ownsTouch() const { return tracking() || press == Press::Blocked; }

  bool followsLive(const Controls& s) const {
    return !s.hold && !tracking() && !s.inspecting();
  }

  void refresh(const Controls& s) {
    if (!followsLive(s) || !live.dirty) return;
    visible = live;
    // Arrivals occupy consecutive slots. A delayed routing decision changes
    // metadata only. After a long hold, catch up at most one full ring.
    while (pending) {
      int slot = live.index(--pending);
      const auto& src = archive->live[slot];
      auto& dst = archive->visible[slot];
      dst.size = src.size;
      memcpy(dst.bytes, src.bytes, src.size);
    }
    live.dirty = false;
  }

  void cancel() {
    if (tracking()) press = Press::Blocked;
    highlight = -1;
  }

  // Freeze the displayed snapshot at first contact, before debounce. Only
  // a confirmed tap may commit on release, even if new packets wrap the ring.
  bool touch(Controls& s, const Metrics& m, int x, int y, bool down,
             bool tap, bool touchedOrReleasing, bool ready) {
    if (!down) {
      if (touchedOrReleasing) return false;  // ignore a missed sample until debounced release
      press = Press::Idle;
      if (highlight < 0) return false;
      int bytes = archive->visible[highlight].size;
      if (bytes) {
        s.wireSlot = highlight;
        s.wirePage = 0;
        s.wirePages = (bytes+WireFrame::pageSize-1)/WireFrame::pageSize;
      }
      highlight = -1;
      return true;
    }
    if (press == Press::Idle) {
      press = Press::Control;
      // During DMA the old row can still be visible even if the new filter
      // leaves that slot empty. Consume the press through release.
      if (!touchedOrReleasing && archive && !m.small() && s.tab == 2 && !s.inspecting() &&
          y >= m.wireTop() && y < m.keyTop()) {
        if (!ready) press = Press::Blocked;
        else if (WireRows(visible, s.filter, m).hit(x, y, m) >= 0) press = Press::Row;
      }
    }
    if (tap && press == Press::Row) press = Press::Drag;
    if (press != Press::Drag) return false;
    int next = WireRows(visible, s.filter, m).hit(x, y, m);
    if (next == highlight) return false;
    highlight = next;
    return true;
  }
};

inline void wireTime(char* buf, size_t size, const PacketRow& row, bool compact) {
  const unsigned long t = row.seconds;
  const unsigned long hours = t/3600;
  if (row.local) snprintf(buf, size, "%02lu:%02lu:%02lu", hours%24, t/60%60, t%60);
  else if (hours < (compact ? 100ul : 10000ul))
    snprintf(buf, size, "+%02lu:%02lu:%02lu", hours, t/60%60, t%60);
  else if (hours < 10000) snprintf(buf, size, "+%luh%02lum", hours, t/60%60);
  else snprintf(buf, size, "+%luh", hours);
}

inline void wire(Canvas& c, const WireLog& log, Bucket filter = All, bool hold = false,
                 int highlight = -1) {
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

  const WireRows window(log, filter, m);
  const int rows = m.wireRows(), matches = window.matches, count = window.count;
  char buf[32];
  snprintf(buf, sizeof(buf), portrait ? "%s %d/%d" : small ? "%s / %d OF %d" : "%s  /  %d OF %d PACKETS",
           hold ? "HELD" : "LIVE", matches, count);
  c.field(left, m.subtitle(), portrait ? 10 : small ? 16 : 27, hold ? amber : muted,
          buf, false, 1, true, headerBg);

  const int mark = left - (small ? 5 : 7);
  for (int i = 0; i < rows; ++i) {
    const PacketRow* row = i < matches ? &log.rows[window.slots[i]] : nullptr;
    const bool selected = row && window.slots[i] == highlight;
    uint32_t sig = 0;
    buf[0] = 0;
    if (row) {
      // Mix time separately so a one-second change cannot cancel a one-step SNR change.
      sig = (DisplayFrameSignature::INITIAL ^ row->seconds) * 16777619u;
      sig = (sig ^ (row->local<<24 | row->type<<16 | row->hops<<8 | uint8_t(row->snrQ4))) * 16777619u;
      sig = (sig ^ (uint32_t(row->action)<<16 | uint16_t(row->rssi))) * 16777619u;
      if (selected) sig ^= 0x80000000u;
    } else if (!matches && i == rows/2) {
      if (!count) strcpy(buf, hold ? "NO PACKETS HELD" : "WAITING FOR PACKETS");
      else snprintf(buf, sizeof(buf), "NO %s IN LAST %d", abbreviation(filter), count);
      sig = DisplayFrameSignature::append(muted, buf);
    }
    // Include the leading action marker in the row's damage rectangle.
    const Rect bounds = {mark, m.wireTop()+i*m.wireRow(), m.width-left-mark, m.wireRow()};
    if (!c.changed(bounds, sig)) continue;
    if (selected || !c.chrome)
      c.box(bounds.x, bounds.y, bounds.w, bounds.h, selected ? rgb(0x163733) : black);
    const int y = bounds.y + (bounds.h-16)/2;
    if (!row) {
      if (*buf) c.text(m.width/2-4*int(strlen(buf)), y, muted, buf);
      continue;
    }
    const auto action = wireAction(row->action);
    if (!i || selected) c.box(mark, y+2, 2, 14, selected ? green : action.color);
    wireTime(buf, sizeof(buf), *row, small);
    c.text(left, y, muted, buf);
    c.text(act, y, action.color, action.label);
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
