#pragma once
#include "Wire.h"
#include "WirePayload.h"
#include <Utils.h>

namespace tft480 {
// Section ends are exclusive offsets in the original, pre-routing frame.
// Both the strip and the hex view use these same boundaries.
struct WireLayout {
  const WireFrame& raw;
  int descriptor, count, width, data;
  bool transport, direct, trace;
  static constexpr int sections = 5;

  explicit WireLayout(const WireFrame& frame) : raw(frame) {
    int route = raw.bytes[0] & PH_ROUTE_MASK;
    transport = route == ROUTE_TYPE_TRANSPORT_FLOOD || route == ROUTE_TYPE_TRANSPORT_DIRECT;
    direct = route == ROUTE_TYPE_DIRECT || route == ROUTE_TYPE_TRANSPORT_DIRECT;
    descriptor = transport ? 5 : 1;
    count = raw.bytes[descriptor] & 63;
    width = 1 + (raw.bytes[descriptor] >> 6);
    data = descriptor + 1 + count*width;
    trace = ((raw.bytes[0] >> PH_TYPE_SHIFT) & PH_TYPE_MASK) == PAYLOAD_TYPE_TRACE;
  }
  // Mesh::onRecvPacket accepts a direct TRACE with single-byte SNR entries.
  bool unsupportedTrace() const { return trace && (!direct || width != 1); }
  int end(int i) const {
    return i == 0 ? 1 : i == 1 ? descriptor : i == 2 ? descriptor+1 : i == 3 ? data : raw.size;
  }
  int length(int i) const { return end(i) - (i ? end(i-1) : 0); }
  Color color(int i) const {
    static const Color colors[] = {salmon, rgb(0xbbabff), green, amber, blue};
    return colors[i];
  }
  Color byteColor(int offset) const {
    int i = 0;
    while (i < sections-1 && offset >= end(i)) ++i;
    return color(i);
  }
};

inline void wireLegend(Canvas& c, const WireLayout& layout, int y, bool summary) {
  const auto& m = c.metrics;
  const char* names[] = {"HDR", "TRN", "LEN", "PATH", "DATA"};
  const auto columns = m.columns(layout.sections, 0);
  for (int i = 0; i < layout.sections; ++i) {
    if (!layout.length(i)) continue;
    int x = columns.start(i);
    char buf[12];
    if (summary && !m.vertical()) {
      snprintf(buf, sizeof(buf), "%s %d", names[i], layout.length(i));
      c.text(x, y, layout.color(i), buf);
    } else {
      c.text(x, y, layout.color(i), names[i]);
      if (summary) {
        snprintf(buf, sizeof(buf), "%d B", layout.length(i));
        c.text(x, y+20, white, buf);
      }
    }
  }
}

inline void wireBytes(Canvas& c, const WireLayout& layout, int page, int pages) {
  const auto& m = c.metrics;
  const auto& raw = layout.raw;
  const int columns = m.vertical() ? 8 : 16;
  const int pitch = m.vertical() ? 32 : 25;
  const int top = m.vertical() ? 82 : 76;
  const int start = (page-1)*WireFrame::pageSize;
  const int limit = start + WireFrame::pageSize;
  const int end = raw.size < limit ? raw.size : limit;
  const int y = m.vertical() ? 58 : 55;
  char buf[24];
  snprintf(buf, sizeof(buf), "HEX   /   %u B", raw.size);
  c.text(m.margin, y, soft, buf);
  snprintf(buf, sizeof(buf), "PAGE %d/%d", page, pages);
  c.plainField(m.bodyRight()-80, y, 10, white, buf, true);
  c.box(m.margin, top-3, m.bodyWidth(), 1, divider);
  for (int i = start; i < end; ++i) {
    int col = (i-start)%columns;
    int rowY = top + (i-start)/columns*m.row;
    if (!col) {
      const uint8_t offset = i;
      mesh::Utils::toHex(buf, &offset, 1);
      c.text(m.margin, rowY, soft, buf);
    }
    int x = m.bodyRight()-16-(columns-1-col)*pitch-(col < columns/2 ? 8 : 0);
    mesh::Utils::toHex(buf, raw.bytes+i, 1);
    c.text(x, rowY, layout.byteColor(i), buf);
  }
  int keyY = m.vertical() ? 391 : 228;
  c.box(m.margin, keyY-5, m.bodyWidth(), 1, divider);
  wireLegend(c, layout, keyY, false);
  if (!m.vertical()) {
    snprintf(buf, sizeof(buf), "%02X-%02X", start, end-1);
    c.plainField(m.bodyRight()-40, keyY, 5, muted, buf, true);
  }
}

// Fit only complete hop IDs or TRACE measurements. A trailing ellipsis
// means the full sequence continues in BYTES.
inline void wirePath(Canvas& c, const WireLayout& layout, int y, int cells) {
  const auto& m = c.metrics;
  const bool trace = layout.trace;
  char buf[61];
  if (layout.unsupportedTrace()) {
    c.text(m.margin, y, muted, "RAW PATH");
    c.text(m.margin, y+(m.vertical() ? 22 : 18), amber, "SEE BYTES");
    return;
  }
  const char* heading = trace ? "HOP SNR dB" : layout.direct ? "PATH LEFT" : "PATH SEEN";
  c.text(m.margin, y, muted, heading);
  if (trace) snprintf(buf, sizeof(buf), "%d SAMPLE%s", layout.count, layout.count == 1 ? "" : "S");
  else if (layout.count)
    snprintf(buf, sizeof(buf), "%d HASH%s  /  %d B EACH", layout.count,
             layout.count == 1 ? "" : "ES", layout.width);
  else strcpy(buf, "0 B");
  c.plainField(m.bodyRight()-22*8, y, 22, muted, buf, true);
  int pos = 0;
  if (!layout.count) {
    strcpy(buf, trace ? "NO SAMPLES" : layout.direct ? "NO HOPS LEFT" : "NO RELAYS RECORDED");
  }
  for (int i = 0; i < layout.count; ++i) {
    char step[12];
    const auto* p = layout.raw.bytes + layout.descriptor+1 + i*layout.width;
    if (trace) snprintf(step, sizeof(step), "%+.2f", int8_t(*p)/4.0);
    else mesh::Utils::toHex(step, p, layout.width);
    int n = int(strlen(step));
    if (pos + (i ? 3 : 0) + n + (i+1 < layout.count ? 4 : 0) > cells) {
      strcpy(buf+pos, " ...");
      break;
    }
    if (i) { memcpy(buf+pos, " > ", 3); pos += 3; }
    memcpy(buf+pos, step, n+1);
    pos += n;
  }
  c.text(m.margin, y+(m.vertical() ? 22 : 18), amber, buf);
}

inline void wireSummary(Canvas& c, const WireLayout& layout, const PacketRow& row) {
  const auto& m = c.metrics;
  const bool tall = m.vertical();
  const int left = m.margin, right = m.bodyRight();
  const auto& raw = layout.raw;
  char buf[24];
  c.text(left, 58, white, payload(row.type), 2);
  snprintf(buf, sizeof(buf), "%s%s", layout.direct ? "DIRECT" : "FLOOD",
           layout.transport ? " + TRN" : "");
  c.plainField(right-12*8, 66, 12, green, buf, true);

  const int signal = tall ? 111 : 99;
  c.box(left, signal-6, m.bodyWidth(), 1, divider);
  auto reading = [&](int x, const char* name, const char* unit) {
    c.text(x, signal+1, muted, name);
    c.text(x, signal+18, white, buf, 2);
    c.text(x+16*strlen(buf)+5, signal+28, muted, unit);
  };
  snprintf(buf, sizeof(buf), "%d", row.rssi);
  reading(left, "RSSI", "dBm");
  snprintf(buf, sizeof(buf), "%+.2f", row.snrQ4/4.0);
  reading(left+(tall ? 154 : 150), "SNR", "dB");
  if (!tall) {
    snprintf(buf, sizeof(buf), "%u", raw.size);
    reading(left+318, "FRAME", "B");
  }

  int pathY = tall ? 185 : 155;
  c.box(left, pathY-6, m.bodyWidth(), 1, divider);
  auto info = wirePayload(layout.unsupportedTrace() ? PAYLOAD_TYPE_RAW_CUSTOM : row.type,
                          raw.bytes+layout.data, raw.size-layout.data);
  int infoCells = strlen(info.text);
  if (infoCells > 26) infoCells = 26;
  wirePath(c, layout, pathY, m.bodyWidth()/8 - (tall ? 0 : infoCells+2));
  if (tall) {
    c.box(left, 237, m.bodyWidth(), 1, divider);
    c.text(left, 245, muted, info.label);
    c.plainField(left, 267, m.bodyWidth()/8, white, info.text);
    c.text(left, 306, muted, "FRAME");
    snprintf(buf, sizeof(buf), "%u BYTES", raw.size);
    c.plainField(right-80, 306, 10, white, buf, true);
  } else {
    c.plainField(right-infoCells*8, pathY+18, infoCells,
                 row.type == PAYLOAD_TYPE_ADVERT ? white : blue, info.text, true);
  }

  // A dense strip has no room for gaps. Alternate ink to retain a cell per byte.
  const int strip = tall ? 329 : 210;
  const bool gap = m.bodyWidth() >= 2*raw.size;
  for (int i = 0; i < raw.size; ++i) {
    int x = i*m.bodyWidth()/raw.size;
    int next = (i+1)*m.bodyWidth()/raw.size;
    Color ink = layout.byteColor(i);
    if (!gap && i%2) ink = blend(ink, black, 58);
    c.box(left+x, strip, next-x-(gap ? 1 : 0), tall ? 19 : 13, ink);
  }
  wireLegend(c, layout, strip+(tall ? 26 : 16), true);
}

inline void wireInspector(Canvas& c, const Controls& s, const WireMonitor& monitor) {
  const auto& m = c.metrics;
  const auto& row = monitor.visible.rows[s.wireSlot];
  const auto& raw = monitor.archive->visible[s.wireSlot];
  if (c.chrome) {
    char buf[24];
    wireTime(buf, sizeof(buf), row, m.vertical());
    c.text(m.margin, m.subtitle(), muted, buf);
    const auto action = wireAction(row.action);
    int x = m.margin + (m.vertical() ? 11 : 13)*8;
    c.text(x, m.subtitle(), action.color, action.label);
    if (!m.vertical() && row.action != Action::Received) c.text(x+40, m.subtitle(), soft, "/ RX FRAME");
  }
  // The selected frame is immutable until LIST. Health and brightness
  // refreshes need only their own fields. The hex grid consumes one region.
  Rect body = {m.margin, m.header, m.bodyWidth(), m.keyTop()-m.header-m.inset()};
  if (!c.changed(body, s.wirePage)) return;
  if (!c.chrome) c.box(body.x, body.y, body.w, body.h, black);
  WireLayout layout(raw);
  if (s.wirePage) wireBytes(c, layout, s.wirePage, s.wirePages);
  else wireSummary(c, layout, row);
}
}  // namespace tft480
