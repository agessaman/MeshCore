#pragma once
#include "Canvas.h"
#include "History.h"

namespace tft480 {
inline void uptime(char* buf, size_t size, uint32_t seconds) {
  snprintf(buf, size, "%luh %02lum", (unsigned long)(seconds / 3600), (unsigned long)(seconds / 60 % 60));
}

constexpr Color mixColors[All] = {green, 0xFEC7, 0x64BF, salmon, 0xE6FF, blue, 0xFB58, muted};
constexpr Bucket stackOrder[All] = {TracePacket, Group, Other, TextMessage, Advert, Request, Ack, Path};
constexpr Color pens[] = {green, blue, salmon};

inline void mixLegend(Canvas& c, const PacketMix& window) {
  const auto& m = c.metrics;
  const auto groups = m.mixGroups();
  for (int j = 0; j < All; ++j) {
    Bucket type = stackOrder[j];
    unsigned long count = window.counts[type];
    char number[12], percent[8];
    if (count >= 1000000) snprintf(number, sizeof(number), "%luM", count/1000000);
    else if (count >= 10000) snprintf(number, sizeof(number), "%luk", count/1000);
    else snprintf(number, sizeof(number), "%lu", count);
    if (count && 100*count < window.total) strcpy(percent, "<1%");
    else snprintf(percent, sizeof(percent), "%lu%%", window.total ? (100*count+window.total/2)/window.total : 0ul);
    int x = groups.start(j%m.mixColumns());
    int y = m.mixTop(j/m.mixColumns());
    const int end = x + groups.span;
    const int offset = m.vertical() ? m.legendLabelOffset() : m.small() ? 0 : 10;
    if (offset) {
      int width = m.vertical() ? m.legendSwatchWidth()-2 : 5;
      if (type == Other) c.stipple({x, y+4, width, 10}, muted);
      else c.box(x, y+4, width, 10, mixColors[type]);
    }
    c.text(x+offset, y, mixColors[type], abbreviation(type));
    c.plainField(end-68, y, 4, white, number, true);
    c.plainField(end-32, y, 4, muted, percent, true);
  }
}

// Keep the domains identical when switching cadence. The one-minute series
// samples the same rolling counters every fourth endpoint, newest first.
struct Plot {
  const Metrics& m;
  bool air, mix;
  int stride, capacity, samples, count, pen;
  uint32_t peak, signature;
  PacketMix totals;

  Plot(const Metrics& metrics, const Controls& s, const History& h)
      : m(metrics), air(s.tab == 1), mix(!air && s.mix),
        stride(!mix && s.detail ? 1 : 4), capacity(s.minutes*4/stride),
        samples(h.size() > 0 ? h.size()-1 : 0),
        pen(m.small() ? (stride == 1 ? 3 : 2) : stride == 1 ? 2 : s.minutes == 60 ? 1 : 0),
        peak(air ? 10 : 5), signature(DisplayFrameSignature::INITIAL) {
    mixIn(capacity);
    mixIn(mix);
    // During warm-up show the latest partial reading alone. Once a
    // rolling minute exists, never join short windows to full ones.
    if (!mix && samples > 0) samples = samples > 4 ? samples-3 : 1;
    if (samples > capacity*stride) samples = capacity*stride;
    count = (samples+stride-1)/stride;
    mixIn(count);
    for (int i = 0; i < samples; i += mix ? 4 : 1) {
      if (mix) {
        auto bar = h.mix(i, 4);
        if (bar.total > peak) peak = bar.total;
        totals.total += bar.total;
        for (int j = 0; j < All; ++j) {
          totals.counts[j] += bar.counts[j];
          mixIn(bar.counts[j]);
        }
      } else {
        Window v = h.window(i, 4);
        for (int j = 0; j < channels(); ++j) {
          uint32_t value = reading(v, j);
          if (value > peak) peak = value;
          if (i%stride == 0) mixIn(value);
        }
      }
    }
    mixIn(peak);
  }

  void mixIn(uint32_t value) { signature = (signature ^ value)*16777619u; }
  int channels() const { return air ? 2 : 3; }
  uint32_t reading(const Window& v, int j) const {
    return air ? (j ? v.txPermille : v.rxPermille) : (j == 0 ? v.rx : j == 1 ? v.fwd : v.drop);
  }
  int x16(int i) const {
    return m.right()*16 - (i*(m.right()-m.left())*16+(capacity-1)/2)/(capacity-1);
  }
  int y16(uint32_t value) const {
    return m.bottom(mix)*16 - int((uint64_t(value)*(m.bottom(mix)-m.top())*16+peak/2)/peak);
  }
  int index(int x) const {
    if (x < 0 || x >= m.right() || !count || mix) return 0;
    int width = m.right()-m.left();
    int i = ((m.right()-x)*(capacity-1)+width/2)/width;
    return i >= count ? count-1 : i;
  }

  void bars(Canvas& c, const History& h) const {
    auto boundary = [&](int i) {
      return m.right() - (i*(m.right()-m.left())+capacity/2)/capacity;
    };
    for (int i = 0; i < count; ++i) {
      auto bar = h.mix(i*4, 4);
      int x = boundary(i+1), width = boundary(i)-x-1;
      int heights[All] = {};
      int rounded = 0, extra = -1;
      uint32_t sum = 0;
      // Round cumulative boundaries first. Charge separators and invisible
      // classes to the tallest remaining segments, preserving the total.
      for (Bucket type : stackOrder) {
        if (!bar.counts[type]) continue;
        sum += bar.counts[type];
        int next = int((uint64_t(sum)*(m.bottom(true)-m.top())+peak/2)/peak);
        heights[type] = next-rounded;
        rounded = next;
        ++extra;
        if (!heights[type]) {
          heights[type] = 1;
          ++extra;
        }
      }
      while (extra-- > 0) {
        Bucket largest = stackOrder[0];
        for (Bucket type : stackOrder)
          if (heights[type] > heights[largest]) largest = type;
        // Below 2*n-1 pixels only the minimum visible stack fits.
        if (heights[largest] <= 1) break;
        --heights[largest];
      }
      int y = m.bottom(true);
      for (Bucket type : stackOrder) {
        int height = heights[type];
        if (!height) continue;
        y -= height;
        if (type == Other) c.stipple({x, y, width, height}, muted);
        else c.box(x, y, width, height, mixColors[type]);
        --y;
      }
    }
  }

  void traces(Canvas& c, const History& h) const {
    // One look-ahead identifies isolated reversals. Keep the advancing
    // history window on the stack, independent of the number of samples.
    if (count < 2) return;
    Window from = h.window((count-1)*stride, 4);
    Window to = h.window((count-2)*stride, 4);
    bool crest[3] = {};
    for (int i = count-2; i >= 0; --i) {
      Window next = i ? h.window((i-1)*stride, 4) : to;
      for (int j = 0; j < channels(); ++j) {
        int a = y16(reading(from, j)), b = y16(reading(to, j)), d = y16(reading(next, j));
        int flags = (pen<<4) | j;
        if (i == count-2) flags |= NewPath;
        if (crest[j]) flags |= ReverseStart;
        crest[j] = (a < b && d < b) || (a > b && d > b);
        if (crest[j]) flags |= ReverseEnd;
        c.trace(x16(i+1), a, x16(i), b, pens[j], flags);
      }
      from = to;
      to = next;
    }
  }

  void draw(Canvas& c, const History& h) const {
    int bottom = m.bottom(mix);
    c.line(m.left(), bottom, m.right(), bottom, rgb(0x215148));
    for (int i = 0; i <= 4; ++i) {
      int x = m.left()+(i*(m.right()-m.left())+2)/4;
      c.box(x, bottom+1, 1, 3, rgb(0x504849));
    }
    if (!count) c.text(m.width/2-92, (m.top()+bottom)/2-8, muted, "COLLECTING FIRST SAMPLE");
    else if (mix) bars(c, h);
    else traces(c, h);
  }

  void cursor(Canvas& c, int at, const Window& v, bool repaint) const {
    if (mix || !count) {
      c.cursor({}, true, -1);
      return;
    }
    int x = (x16(at)+8)/16;
    int dir = x > m.width/2 ? -1 : 1;
    Cursor cursor;
    cursor.parts[0] = {x, m.header, 1, m.plot().h};
    constexpr int widths[] = {64, 52, 42, 32};
    int stroke = widths[pen];
    int radius[] = {stroke*3/2, stroke*17/20, stroke*17/20};
    int xx[3], yy[3];
    for (int j = 0; j < channels(); ++j) {
      xx[j] = x;
      yy[j] = y16(reading(v, j));
      for (int k = 0; k < j; ++k) {
        if (xx[k] == xx[j] && yy[k]-yy[j] < 13*16 && yy[j]-yy[k] < 13*16) {
          xx[j] += dir*14;
          k = -1;
        }
      }
      // Include the antialias fringe and the horizontal leader.
      int pad = (radius[j]+stroke/2+8+15)/16;
      int left = dir < 0 ? xx[j] : x;
      cursor.parts[j+1] = {left-pad, (yy[j]+8)/16-pad, 2*pad+dir*(xx[j]-x), 2*pad};
    }
    if (!c.cursor(cursor, repaint, at)) return;
    for (int y = m.top()-4; y < m.bottom(false); y += 8)
      c.box(x, y, 1, 3, rgb(0x94868d));
    for (int j = 0; j < channels(); ++j)
      if (xx[j] != x) c.line(x, (yy[j]+8)/16, xx[j], (yy[j]+8)/16, pens[j]);
    for (int j = 0; j < channels(); ++j)
      c.ring(x16(at)+(xx[j]-x)*16, yy[j], radius[j], stroke, pens[j]);
  }
};

inline uint32_t windowTenths(const Window& current) { return (current.elapsedMs+50)/100; }

inline void traceLegend(Canvas& c, const Plot& p, const Window& current) {
  auto& m = c.metrics;
  const char* names[] = {"RX", p.air ? "TX" : "FWD", "DUP"};
  const auto groups = m.legends(p.channels());
  for (int j = 0; j < p.channels(); ++j) {
    int x = m.vertical() ? m.margin : groups.start(j);
    // Capitals and digits occupy bitmap rows 4..13 at either scale.
    int mid = m.traceMid(j);
    if (j && !m.vertical()) c.box((groups.end(j-1)+x)/2, mid-5*m.dataScale, 1, 10*m.dataScale, divider);
    int label = x + m.legendLabelOffset();
    c.trace((x+m.dataScale)*16, mid*16, (x+m.legendSwatchWidth())*16, mid*16,
            pens[j], NewPath | (m.small() ? 48 : 16) | j);
    c.text(label, mid-9, pens[j], names[j]);
    char value[20];
    uint32_t n = p.reading(current, j);
    if (!p.count) strcpy(value, "--");
    else if (p.air) snprintf(value, sizeof(value), "%lu.%lu%%", (unsigned long)n/10, (unsigned long)n%10);
    else snprintf(value, sizeof(value), "%lu", (unsigned long)n);
    int scale = !m.small() && (m.vertical() || p.air || strlen(value) <= 4) ? 2 : 1;
    int start = label+32;
    int right = m.vertical() ? m.bodyRight() : groups.end(j);
    if (int(strlen(value))*8*scale > right-start) scale = 1;
    int cells = (right-start)/(8*scale);
    c.field(right-cells*8*scale, mid-9*scale, cells, white, value, true, scale, false);
  }
  // Airtime is calculated over the measured interval. Show that interval
  // in the third reading slot, including short windows during warm-up.
  if (m.vertical() && p.air) {
    const int mid = m.traceMid(2);
    char duration[16] = "--";
    if (p.count) {
      const unsigned long tenths = windowTenths(current);
      snprintf(duration, sizeof(duration), "%lu.%lus", tenths/10, tenths%10);
    }
    c.text(m.margin+m.legendLabelOffset(), mid-9, muted, "WINDOW");
    c.plainField(m.bodyRight()-8*8, mid-9, 8, muted, duration, true);
  }
}

inline void graphFooter(Canvas& c, const Controls& s, const Plot& p, const History& h,
                        uint32_t seconds, const char* node, int at) {
  const auto& m = c.metrics;
  const bool inspect = s.inspectX >= 0 && p.count && !p.mix;
  char center[40] = {}, left[61] = {}, right[28] = {};
  if (inspect) {
    unsigned long age = h.window(0, at*p.stride).elapsedMs/1000;
    strcpy(left, "INSPECT");
    if (age) snprintf(center, sizeof(center), "-%lum %02lus", age/60, age%60);
    else strcpy(center, "NOW");
    strcpy(right, p.air ? "UTIL" : "PACKETS");
  } else if (p.air) {
    strcpy(right, m.small() ? "OBSERVER" : "REPEATER / OBSERVER");
    const int cells = m.vertical() ? 2*(m.bodyWidth()/16) : m.bodyWidth()/8-int(strlen(right))-2;
    copyCells(left, cells, node);
  } else {
    auto hour = h.window(0, 240);
    char up[20], span[14];
    uptime(up, sizeof(up), seconds);
    unsigned long duration = hour.elapsedMs/1000;
    if (duration < 60) snprintf(span, sizeof(span), "%lus", duration);
    else if (duration == 3600) strcpy(span, "1h");
    else snprintf(span, sizeof(span), "%lum", duration/60);
    if (m.small() && seconds >= 1000*86400)
      snprintf(left, sizeof(left), "UP %lud", (unsigned long)seconds/86400);
    else if (m.small() && seconds >= 100*3600)
      snprintf(left, sizeof(left), "UP %lud%02luh", (unsigned long)seconds/86400, (unsigned long)seconds/3600%24);
    else snprintf(left, sizeof(left), "UP %s", up);
    snprintf(center, sizeof(center), "PKT/%s %lu", span, (unsigned long)hour.rx);
    snprintf(right, sizeof(right), "CRC/%s %lu", span, (unsigned long)hour.crc);
    // At the largest counts, state the shared coverage once instead of
    // clipping either counter. Uptime remains available in Status.
    const size_t limit = m.small() ? 13 : 18;
    if (strlen(center) > limit || strlen(right) > limit) {
      snprintf(left, sizeof(left), "LAST %s", span);
      snprintf(center, sizeof(center), "RX %lu", (unsigned long)hour.rx);
      snprintf(right, sizeof(right), "CRC %lu", (unsigned long)hour.crc);
    }
  }
  auto sig = DisplayFrameSignature::append(DisplayFrameSignature::INITIAL, left);
  sig = DisplayFrameSignature::append(DisplayFrameSignature::append(sig, center), right);
  Rect bounds = {m.margin, m.footer(), m.bodyWidth(), m.vertical() ? m.row+16 : 16};
  if (!c.changed(bounds, sig)) return;
  if (!c.chrome) c.box(bounds.x, bounds.y, bounds.w, bounds.h, black);
  if (m.vertical()) {
    const int half = m.bodyWidth()/16;
    c.text(m.margin, m.footer(), muted, left);
    if (center[0]) c.plainField(m.margin, m.footer()+m.row, half, white, center);
    if (!inspect && p.air) c.plainField(m.margin, m.footer()+m.row, 2*half, muted, right);
    else c.plainField(m.bodyRight()-half*8, m.footer()+m.row, half, muted, right, true);
    return;
  }
  if (m.small() && !inspect && !p.air) {
    // 38 cells. The longer CRC prefix needs one more cell at UINT32_MAX.
    const int endCells = strlen(right) > 13 ? 14 : 13;
    const int last = m.bodyRight()-8*endCells;
    c.plainField(m.margin, m.footer(), 23-endCells, muted, left);
    c.plainField(last-14*8, m.footer(), 13, white, center, true);
    c.plainField(last, m.footer(), endCells, muted, right, true);
    return;
  }
  if (!inspect && p.air) c.text(m.margin, m.footer(), muted, left);
  else c.plainField(m.margin, m.footer(), m.bodyWidth()/24, muted, left);
  int n = int(strlen(center)), limit = m.bodyWidth()/24;
  if (n > limit) n = limit;
  if (n) c.plainField(m.width/2-4*n, m.footer(), n, white, center);
  int cells = !inspect && p.air ? int(strlen(right)) : limit;
  c.plainField(m.width-m.margin-8*cells, m.footer(), cells, muted, right, true);
}

inline void graph(Canvas& c, const Controls& s, const History& history, uint32_t seconds,
                  const char* node) {
  const auto& m = c.metrics;
  Plot p(m, s, history);
  int at = p.index(s.inspectX);
  Window current = history.window(at*p.stride, 4);
  char buf[48], scale[24], step[20];
  unsigned long seen = (current.elapsedMs+500)/1000;
  const int cells = m.vertical() ? (m.selector().x-m.margin-4)/8 : m.small() ? 16 : 28;
  const bool partial = seen && seen != 60;
  if (p.air)
    snprintf(scale, sizeof(scale), "0-%lu.%lu%%", (unsigned long)p.peak/10, (unsigned long)p.peak%10);
  else if (partial)
    snprintf(scale, sizeof(scale), "0-%lu PKT", (unsigned long)p.peak);
  else
    snprintf(scale, sizeof(scale), "0-%lu%s", (unsigned long)p.peak, m.small() || m.vertical() ? "/MIN" : " PKT/MIN");

  // A 15-second step still reports a rolling minute. Keep the cadence
  // separate from the unit, including in the compact header.
  if (m.vertical()) {
    // The dedicated Airtime row shows the measurement window.
    if (partial && !p.air) snprintf(step, sizeof(step), " %luS", seen);
    else strcpy(step, p.stride == 1 ? " 15S" : "");
    if (strlen(scale)+strlen(step) > size_t(cells)+2 && !p.air)
      snprintf(scale, sizeof(scale), "0-%lu%s", (unsigned long)p.peak, partial ? "P" : "/M");
    const char* start = strlen(scale)+strlen(step) > size_t(cells) ? scale+2 : scale;
    snprintf(buf, sizeof(buf), "%s%s", start, step);
  } else {
    if (partial) snprintf(step, sizeof(step), m.small() ? "%luS" : "%lu S OBSERVED", seen);
    else strcpy(step, p.stride == 1 ? (m.small() ? "15S" : "15 S STEPS") : (m.small() ? "1M" : "1 MIN BINS"));
    if (m.small() && !p.air && !partial && p.stride != 1)
      snprintf(buf, sizeof(buf), "0-%lu PKT/MIN", (unsigned long)p.peak);
    else
      snprintf(buf, sizeof(buf), m.small() ? "%s  %s" : "%s  /  %s", scale, step);
    if (strlen(buf) > size_t(cells)) {
      if (partial) snprintf(step, sizeof(step), "%luS", seen);
      snprintf(buf, sizeof(buf), "%s %s", scale, step);
    }
  }
  c.field(m.margin, m.subtitle(), cells, muted, buf, false, 1, true, headerBg);

  const Rect plot = m.plot(p.mix);
  bool repaint = c.changed(plot, p.signature);
  if (repaint) {
    if (!c.chrome) c.box(plot.x, plot.y, plot.w, plot.h, black);
    p.draw(c, history);
  }
  p.cursor(c, at, current, repaint);

  uint32_t sig = DisplayFrameSignature::INITIAL;
  if (p.mix) for (auto count : p.totals.counts) sig = (sig ^ count)*16777619u;
  else for (int j = 0; j < p.channels(); ++j) sig = (sig ^ p.reading(current, j))*16777619u;
  if (m.vertical() && p.air) sig = (sig ^ windowTenths(current))*16777619u;
  sig = (sig ^ (p.mix ? 1u : p.count ? 2u : 0u))*16777619u;
  Rect legend = {plot.x, plot.y+plot.h, plot.w, 0};
  legend.h = m.footer()-m.inset()-legend.y;
  if (c.changed(legend, sig)) {
    if (!c.chrome) c.box(legend.x, legend.y, legend.w, legend.h, black);
    if (p.mix) mixLegend(c, p.totals);
    else traceLegend(c, p, current);
  }
  if (c.chrome) c.box(m.margin, m.footer()-m.inset(), m.bodyWidth(), 1, divider);
  graphFooter(c, s, p, history, seconds, node, at);
}
}  // namespace tft480
