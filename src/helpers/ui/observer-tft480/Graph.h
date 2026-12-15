#pragma once
#include "Canvas.h"
#include "History.h"

namespace tft480 {
inline void uptime(char* buf, size_t size, uint32_t seconds) {
  snprintf(buf, size, "%luh %02lum", (unsigned long)(seconds / 3600), (unsigned long)(seconds / 60 % 60));
}

constexpr Color mixColors[All] = {green, 0xFEC7, 0x64BF, salmon, 0xE6FF, blue, 0xFB58, muted};

constexpr Bucket stackOrder[All] = {TracePacket, Group, Other, TextMessage, Advert, Request, Ack, Path};

inline void mixLegend(Canvas& c, const PacketMix& window) {
  const auto& m = c.metrics;
  int columns = m.vertical() ? 2 : m.small() ? 3 : 4;
  for (int j = 0; j < All; ++j) {
    Bucket type = stackOrder[j];
    uint32_t count = window.counts[type];
    unsigned share = window.total ? (100*count + window.total/2)/window.total : 0;
    char buf[32], number[12];
    if (count >= 1000000) snprintf(number, sizeof(number), "%luM", (unsigned long)(count/1000000));
    else if (count >= 10000) snprintf(number, sizeof(number), "%luk", (unsigned long)(count/1000));
    else snprintf(number, sizeof(number), "%lu", (unsigned long)count);
    const char* format = m.small() ? (share == 100 ? "%s%4s %3u%%" : "%s %3s %2u%%") : "%s %4s %3u%%";
    snprintf(buf, sizeof(buf), format, abbreviation(type), number, share);
    int x = m.margin + (j%columns)*m.bodyWidth()/columns;
    c.text(x, m.mixLegend() + (j/columns)*m.row, mixColors[type], buf);
  }
}

inline void graph(Canvas& c, const Controls& s, const History& history, uint32_t seconds,
                  const char* node) {
  const bool air = s.tab == 1;
  const bool mix = !air && s.mix;
  const int points = s.minutes*4;
  int n = history.size()-1;
  if (n > points) n = points;
  Color colors[] = {green, blue, salmon};
  const char* names[] = {"RX", air ? "TX" : "FWD", "DROP"};
  uint32_t peak = air ? 10 : 5;
  char buf[64];
  uint32_t signature = points*2 + mix;
  PacketMix window;
  // Four samples per disjoint minute keeps even the densest hour at
  // 60 x 8 fills and leaves the vertical scale in packets per minute.
  for (int i = 0; i < n; i += mix ? 4 : 1) {
    if (mix) {
      auto bar = history.mix(i, 4);
      if (bar.total > peak) peak = bar.total;
      window.total += bar.total;
      for (int j = 0; j < All; ++j) {
        window.counts[j] += bar.counts[j];
        signature = (signature ^ bar.counts[j]) * 16777619u;
      }
      continue;
    }
    Window v = history.window(i, 4);
    signature = (signature ^ (air ? v.rxPermille : v.rx)) * 16777619u;
    signature = (signature ^ (air ? v.txPermille : v.fwd)) * 16777619u;
    if (!air) signature = (signature ^ v.drop) * 16777619u;
    if (air) {
      if (v.rxPermille > peak) peak = v.rxPermille;
      if (v.txPermille > peak) peak = v.txPermille;
    } else {
      if (v.rx > peak) peak = v.rx;
      if (v.fwd > peak) peak = v.fwd;
      if (v.drop > peak) peak = v.drop;
    }
  }
  const auto& m = c.metrics;
  const Rect plot = m.plot(mix, air);
  const int left = plot.x+2, right = plot.x+plot.w-7;
  const int top = plot.y+6, bottom = plot.y+plot.h-6;
  if (air) snprintf(buf, sizeof(buf), "0 - %.1f%%", peak/10.0);
  else snprintf(buf, sizeof(buf), "0 - %lu PKT/MIN", (unsigned long)peak);
  c.field(m.margin, m.header+m.inset(), 23, muted, buf);
  if (!air && !m.vertical()) c.field(right-108, m.header+m.inset(), 8, muted, mix ? "" : "LAST MIN");
  if (c.chrome) c.text(right-24, m.header+m.inset(), muted, "NOW");
  if (c.changed(plot, signature)) {
    if (!c.chrome) c.box(plot.x, plot.y, plot.w, plot.h, black);
    for (int i = 0; i <= 4; ++i) {
      int y = top+i*(bottom-top)/4, x = left+i*(right-left)/4;
      c.line(left, y, right, y, bezel);
      c.line(x, top, x, bottom, bezel);
    }
    for (int y = top-3; y <= bottom; y += 8) c.box(right, y, 1, 4, muted);
    if (n <= 0) c.text(m.width/2-92, (top+bottom)/2-8, muted, "COLLECTING FIRST SAMPLE");
    if (mix) {
      for (int i = 0; i < n; i += 4) {
        auto bar = history.mix(i, 4);
        int x = right - (i+4)*(right-left)/points;
        int width = right - i*(right-left)/points - x - 1;
        int remaining = 0;
        for (auto count : bar.counts) if (count) ++remaining;
        // Reserve a pixel per nonempty category and one per separator.
        int height = bar.total*(bottom-top)/peak;
        if (height < 2*remaining-1) height = 2*remaining-1;
        if (height) c.box(x, bottom-height, width, height, black);
        int y = bottom;
        uint32_t sum = 0;
        for (Bucket type : stackOrder) {
          if (!bar.counts[type]) continue;
          sum += bar.counts[type];
          --remaining;
          int next = bottom - sum*height/bar.total;
          if (next < bottom-height+2*remaining) next = bottom-height+2*remaining;
          if (next >= y) next = y-1;
          if (type == Other) c.stipple({x, next, width, y-next}, muted);
          else c.box(x, next, width, y-next, mixColors[type]);
          y = next-1;
        }
      }
    } else {
      int last[3] = {}, prevX = 0;
      for (int i = n-1; i >= 0; --i) {
        Window v = history.window(i, 4);
        uint32_t values[] = {air ? v.rxPermille : v.rx, air ? v.txPermille : v.fwd, v.drop};
        int x = right - i*(right-left)/points;
        for (int j = 0; j < (air ? 2 : 3); ++j) {
          int y = bottom - values[j]*(bottom-top)/peak;
          if (prevX) c.trace(prevX, last[j], x, y, colors[j], j == 1 ? 5 : j == 2 ? 2 : 0);
          last[j] = y;
        }
        prevX = x;
      }
      for (int j = 0; j < (air ? 2 : 3); ++j) {
        if (n > 0) {
          c.dot(right, last[j], 5, colors[j]);
          c.dot(right, last[j], 2, black);
        }
      }
    }
  }
  Window current = history.window(0, 4);
  uint32_t legendSig = mix ? 1 : n > 0 ? 2 : 0;
  if (mix) {
    for (auto count : window.counts) legendSig = (legendSig ^ count) * 16777619u;
  } else {
    legendSig = (legendSig ^ (air ? current.rxPermille : current.rx)) * 16777619u;
    legendSig = (legendSig ^ (air ? current.txPermille : current.fwd)) * 16777619u;
    if (!air) legendSig = (legendSig ^ current.drop) * 16777619u;
  }
  // Include the gap so the two layouts partition exactly the same area.
  Rect legend = {m.margin, plot.y+plot.h, m.bodyWidth(), 0};
  legend.h = m.footer()-m.inset()-legend.y;
  if (c.changed(legend, legendSig)) {
    if (!c.chrome) c.box(legend.x, legend.y, legend.w, legend.h, black);
    if (mix) mixLegend(c, window);
    else {
      for (int j = 0; j < (air ? 2 : 3); ++j) {
        int x = m.margin + (m.vertical() ? 0 : j*m.bodyWidth()/(air ? 2 : 3));
        int y = m.legend(air) + (m.vertical() ? j*m.row*m.dataScale : 0);
        int baseline = y+7*(m.dataScale-1);
        c.text(x, baseline, colors[j], names[j]);
        if (m.vertical()) {
          int start = x+44;
          c.trace(start, baseline+7, start+32, baseline+7, colors[j], j == 1 ? 5 : j == 2 ? 2 : 0);
          if (!j) c.text(start+44, baseline, muted, "LAST MIN");
        }
        if (n <= 0) strcpy(buf, "--");
        else if (air) snprintf(buf, sizeof(buf), "%.1f%%", (j ? current.txPermille : current.rxPermille)/10.0);
        else snprintf(buf, sizeof(buf), "%lu", (unsigned long)(j == 0 ? current.rx : j == 1 ? current.fwd : current.drop));
        int cells = air ? 7 : 6;
        int valueX = m.vertical() ? m.width-m.margin-cells*8*m.dataScale : x+(m.small() ? 36 : 46);
        c.field(valueX, y, cells, white, buf, m.vertical(), m.dataScale, false);
      }
    }
  }
  if (c.chrome) c.box(m.margin, m.footer()-m.inset(), m.bodyWidth(), 1, divider);
  if (air) {
    if (m.vertical()) {
      c.field(m.margin, m.footer(), m.bodyWidth()/8, white, node);
      if (c.chrome) c.text(m.margin, m.footer()+m.row, muted, "REPEATER / OBSERVER");
      return;
    }
    c.field(m.margin, m.footer(), m.bodyWidth()/8-21, white, node);
    if (c.chrome) c.text(m.width-m.margin-19*8, m.footer(), muted, "REPEATER / OBSERVER");
  } else {
    char up[20];
    uptime(up, sizeof(up), seconds);
    Window hour = history.window(0, 240);
    snprintf(buf, sizeof(buf), "UP %s", up);
    if (m.vertical()) {
      c.field(m.margin, m.footer(), m.bodyWidth()/8, muted, buf);
      int half = m.bodyWidth()/16;
      snprintf(buf, sizeof(buf), "PKT/1H %lu", (unsigned long)hour.rx);
      c.field(m.margin, m.footer()+m.row, half, white, buf);
      snprintf(buf, sizeof(buf), "CRC/1H %lu", (unsigned long)hour.crc);
      c.field(m.width-m.margin-half*8, m.footer()+m.row, half, muted, buf, true);
      return;
    }
    int col = m.bodyWidth()/3;
    c.field(m.margin, m.footer(), col/8, muted, buf);
    snprintf(buf, sizeof(buf), "PKT/1H %lu", (unsigned long)hour.rx);
    c.field(m.margin+col, m.footer(), col/8, white, buf);
    snprintf(buf, sizeof(buf), "CRC/1H %lu", (unsigned long)hour.crc);
    c.field(m.margin+2*col, m.footer(), col/8, muted, buf, true);
  }
}
}  // namespace tft480
