#include <gtest/gtest.h>
#include <helpers/ui/observer-tft480/RenderPlan.h>
#include <helpers/ui/observer-tft480/Status.h>
#include <helpers/ui/observer-tft480/Wire.h>
#include <helpers/ui/observer-tft480/WireInspector.h>
#include <helpers/ui/observer-dashboard/TouchTapDetector.h>
#include <vector>
#include <string>

using namespace tft480;

const Metrics profiles[] = {Metrics::wide(), Metrics::compact(), Metrics::portrait(), Metrics::compactPortrait()};

struct Bounds : Canvas {
  struct Label { int x, y, w, h; std::string value; };
  std::vector<Label> labels;

  std::vector<Rect> buttons, keys;
  void keyBand(int x, int row, int rows) override {
    if (!row) keys.push_back({x, metrics.keyTop(), metrics.keyWidth(), metrics.keys});
    EXPECT_GE(row, 0);
    EXPECT_LE(row+rows, metrics.keys);
  }
  void box(int x, int y, int w, int h, Color, int radius) override {
    if (radius == 0 && y == metrics.action().y && w == metrics.action().w) buttons.push_back({x,y,w,h});
    EXPECT_GE(x, 0);
    EXPECT_GE(y, 0);
    EXPECT_LE(x+w, metrics.width);
    EXPECT_LE(y+h, metrics.height);
  }
  void dot(int x, int y, int r, Color col) override {
    box(x-r, y-r, r*2+1, r*2+1, col, 0);
  }
  void line(int x, int y, int x2, int y2, Color col) override {
    dot(x,y,0,col);
    dot(x2,y2,0,col);
  }
  void text(int x, int y, Color, const char* value, int scale) override {
    int w = 0, h = 16*scale;
    for (const char* p = value; *p; ++p) w += (uint8_t(*p) >= 128 ? 16 : 8)*scale;
    EXPECT_GE(x, metrics.inset());
    EXPECT_LE(x+w, metrics.width-metrics.inset()) << value;
    // A 2x title uses its own blank rows as the top inset.
    if (y == 0) {
      EXPECT_EQ(scale, 2);
      for (const char* p = value; *p; ++p) {
        EXPECT_EQ(glyphRows[*p-32][0], 0);
        EXPECT_EQ(glyphRows[*p-32][1], 0);
      }
    } else EXPECT_GE(y, 5);
    EXPECT_LE(y+h, y < metrics.header ? metrics.header : y < metrics.keyTop() ? metrics.keyTop()-metrics.inset() : metrics.height);
    for (const auto& l : labels)
      EXPECT_TRUE(x+w <= l.x || y+h <= l.y || x >= l.x+l.w || y >= l.y+l.h)
          << value << " overlaps " << l.value;
    labels.push_back({x,y,w,h,value});
  }
};

TEST(TFT480, TouchAndButton) {
  Controls s;
  EXPECT_EQ(s.tap(400, 270, false), Controls::Wake);
  EXPECT_EQ(s.tab, 0);
  s.tap(400, 10, true);
  EXPECT_EQ(s.minutes, 60);
  s.tap(250, 270, true);
  EXPECT_EQ(s.tab, 2);
  s.tap(400, 30, true);
  EXPECT_TRUE(s.hold);
  s.cycle();
  EXPECT_EQ(s.tap(400, 10, true), Controls::Ignore);
  s.cycle();
  EXPECT_EQ(s.tab, 0);
  auto m = Metrics::wide();
  s.tap(40, 280, true, m, 100);
  EXPECT_FALSE(s.held(899, true, 40, 280, m));
  EXPECT_TRUE(s.held(900, true, 40, 280, m));
  EXPECT_TRUE(s.dim);
  EXPECT_FALSE(s.held(1800, true, 40, 280, m));
  s.tap(40, 280, true, m, 2000);
  EXPECT_TRUE(s.held(2800, true, 40, 280, m));
  EXPECT_EQ(s.hint, Controls::Sleep);
  EXPECT_EQ(s.tap(400, 270, false), Controls::Wake);
  EXPECT_FALSE(s.dim);
  EXPECT_FALSE(s.held(3800, true, 400, 270, m));
  EXPECT_EQ(s.tap(-1, 281, true), Controls::Ignore);
}

TEST(TFT480, HeaderAndKeycapAlignment) {
  for (auto m : profiles) {
    for (int tab = 0; tab < 4; ++tab) for (bool active : {false, true}) {
      Controls s;
      s.tab = tab;
      s.dim = s.mix = s.hold = active;
      s.minutes = active ? 60 : 20;
      s.filter = active ? Request : All;
      Bounds c;
      c.metrics = m;
      frame(c, s);
      auto title = c.labels.at(4);
      ASSERT_EQ(c.buttons.size()+5, c.labels.size());
      EXPECT_EQ(c.buttons.size(), tab == 3 ? 0u : tab == 1 ? 1u : 2u);
      const char* mixTitle = m.vertical() ? "MIX" : "PACKET MIX";
      const char* wireTitle = m.vertical() ? "WIRE" : "WIRE MONITOR";
      EXPECT_EQ(title.value, tab == 0 ? (active ? mixTitle : "TRAFFIC") :
                             tab == 1 ? "AIRTIME" : tab == 2 ? wireTitle : "STATUS");
      EXPECT_EQ(title.x, m.margin);
      EXPECT_EQ(title.h, 16*m.dataScale);
      EXPECT_EQ(title.y+title.h, m.small() ? 21 : 32);
      if (!c.buttons.empty()) EXPECT_LE(title.x+title.w, c.buttons.front().x-6);
      for (size_t i = 0; i < c.buttons.size(); ++i) {
        auto r = c.buttons[i];
        auto l = c.labels[5+i];
        EXPECT_EQ(r.h, m.small() ? 30 : 40);
        EXPECT_TRUE(Metrics::hit(r, r.x-6, r.y-6));
        EXPECT_TRUE(Metrics::hit(r, r.x+r.w+5, r.y+r.h+5));
        if (i) EXPECT_GE(r.x, c.buttons[i-1].x+c.buttons[i-1].w+12);
        int pad = m.small() ? 3 : 4;
        EXPECT_GE(l.x-r.x, pad) << l.value;
        EXPECT_GE(r.x+r.w-l.x-l.w, pad) << l.value;
        EXPECT_NEAR(l.x+l.w/2.0, r.x+r.w/2.0, 1);
        EXPECT_EQ(l.y+9, r.y+r.h/2);
        EXPECT_GE(l.y, r.y);
        EXPECT_LE(l.y+l.h, r.y+r.h);
      }
      ASSERT_EQ(c.keys.size(), 4u);
      for (int i = 0; i < 4; ++i) {
        auto r = c.keys[i];
        auto l = c.labels[i];
        int center = r.x + r.w/2;
        int offset = m.small() ? 12 : 16;
        EXPECT_EQ(l.x, m.keyLabelX(i));
        EXPECT_EQ(l.x+l.w/2, m.vertical() ? center-offset : r.x + (m.small() ? 23 : 35));
        EXPECT_EQ(l.y+9, m.lampY());
        EXPECT_EQ(l.value, std::to_string(i+1));
        EXPECT_EQ(l.w, 8);
        EXPECT_EQ(m.lampX(i), m.vertical() ? center+offset : r.x + (m.small() ? 56 : 85));
        EXPECT_GE(l.y, r.y);
        EXPECT_LE(l.y+l.h, r.y+r.h);
        EXPECT_GE(l.x, r.x+4);
        EXPECT_LE(l.x+l.w, r.x+r.w/2-4);
      }
    }
  }
}

TEST(TFT480, SelectorAndWireFilterCycle) {
  for (auto m : profiles) {
    Controls s;
    s.tap(m.selector().x+10, 12, true, m);
    EXPECT_TRUE(s.mix);
    s.tap(m.action().x+10, 12, true, m);
    EXPECT_EQ(s.minutes, 60);
    s.tap(m.selector().x+10, 12, true, m);
    EXPECT_FALSE(s.mix);
    s.tab = 2;
    s.hold = true;
    WireLog log;
    for (int type : {0, 4, 1, 7}) log.push({nullptr, 0, true, uint8_t(type), 1, 0, -90, Action::Received});
    for (int j = 0; j <= All; ++j) {
      s.tap(m.selector().x+10, 12, true, m);
      EXPECT_EQ(s.filter, Bucket(j));
      EXPECT_TRUE(s.hold);
      Bounds c;
      c.metrics = m;
      wire(c, log, s.filter, s.hold);
      int rows = j == All ? 4 : j == Request ? 3 : j == Advert ? 1 : 0;
      unsigned columns = m.vertical() ? 4 : 6;
      ASSERT_EQ(c.labels.size(), columns*(1+rows) + 1 + (rows == 0));
      if (j == Request) {
        EXPECT_EQ(c.labels.at(columns+3).value, "ANON_REQ");
        EXPECT_EQ(c.labels.at(columns).value, m.vertical() ? "HELD 3/4" :
                  m.small() ? "HELD / 3 OF 4" : "HELD  /  3 OF 4 PACKETS");
      }
      if (j == Group) EXPECT_EQ(c.labels.back().value, "NO GRP IN LAST 4");
    }
  }
}

TEST(TFT480, FullFilteredLogLeavesRoomForSummary) {
  WireLog log;
  for (int i = 0; i < WireLog::capacity; ++i)
    log.push({nullptr, 1234, true, 0, 4, 8, -100, Action::Received});
  for (auto m : profiles) {
    Bounds c;
    c.metrics = m;
    wire(c, log, Request);
    unsigned columns = m.vertical() ? 4 : 6;
    EXPECT_EQ(m.wireRows(), m.vertical() ? (m.small() ? 10 : 14) : 7);
    ASSERT_EQ(c.labels.size(), columns*(1+m.wireRows()) + 1);
    if (m.vertical()) {
      EXPECT_EQ(c.labels.at(columns).value, m.small() ? "LIVE 10/10" : "LIVE 14/14");
      continue;
    }
    ASSERT_EQ(c.labels.at(6).value, m.small() ? "LIVE / 7 OF 7" : "LIVE  /  7 OF 7 PACKETS");
    auto snr = c.labels.at(10);
    auto rssi = c.labels.at(11);
    EXPECT_GE(rssi.x-snr.x-snr.w, 8);
  }
}

TEST(TFT480, WireFilterUsesOnlyVisibleSnapshotAfterRotation) {
  WireLog log;
  log.push({nullptr, 0, true, 0, 1, 0, -90, Action::Received});
  for (int i = 1; i <= 10; ++i)
    log.push({nullptr, uint32_t(i), true, 4, 1, 0, -90, Action::Received});
  for (auto m : profiles) {
    Bounds c;
    c.metrics = m;
    wire(c, log, Request, true);
    if (m.wireRows() > 10) {
      EXPECT_EQ(c.labels.at(4).value, "HELD 1/11");
      EXPECT_EQ(c.labels.at(7).value, "REQ");
    } else {
      EXPECT_EQ(c.labels.back().value, "NO REQ IN LAST " + std::to_string(m.wireRows()));
    }
  }
}

TEST(TFT480, CompactStatusKeepsUnitsAndCounts) {
  Bounds c;
  c.metrics = Metrics::compact();
  Status s;
  s.floor = -118;
  s.sf = 12;
  s.bw = 500;
  s.freq = 910.525;
  s.heapKB = 320;
  s.psramKB = 8192;
  s.neighbors = 31;
  s.slots[4] = {"broker.local", "DOWN", 0, 252, true};
  status(c, s);
  std::string text;
  for (const auto& label : c.labels) text += label.value + " ";
  EXPECT_EQ(text.find('~'), std::string::npos);
  EXPECT_NE(text.find("-118dBm"), std::string::npos);
  EXPECT_NE(text.find("MQ5 broker.local DOWN 4m12"), std::string::npos);
  EXPECT_NE(text.find("PSRAM 8192K NBR 31"), std::string::npos);
}

TEST(TFT480, MixLegendAndPartialRedraw) {
  for (auto m : profiles) {
    History h;
    Totals t;
    h.sample(0, t);
    for (int i = 1; i <= 240; ++i) {
      for (int type : {0, 2, 3, 4, 5, 6, 8, 9}) h.received(type);
      t.rx += 8;
      h.sample(i*15000, t);
    }
    Controls s;
    s.mix = true;
    s.minutes = 60;
    RenderPlan plan;
    plan.metrics = m;
    auto draw = [&] {
      plan.start(s.tab);
      frame(plan, s);
      graph(plan, s, h, 60, "");
      ASSERT_TRUE(plan.valid());
    };
    draw();
    Bounds c;
    c.metrics = m;
    while (plan.pending()) plan.replayOne(c);
    int entries = 0;
    std::string entry;
    for (auto& l : c.labels) {
      if (l.y < m.mixLegend() || l.y >= m.footer()) continue;
      EXPECT_LE(l.x+l.w, m.width-m.margin);
      EXPECT_LE(l.y+l.h, m.footer()-m.inset());
      entry += l.value + " ";
      if (l.value.back() != '%') continue;
      EXPECT_EQ(entry.substr(0,3), abbreviation(stackOrder[entries]));
      unsigned count = 0, share = 0;
      ASSERT_EQ(sscanf(entry.c_str(), "%*3s %u %u%%", &count, &share), 2);
      EXPECT_EQ(count, 240u);
      EXPECT_EQ(share, 13u);
      ++entries;
      entry.clear();
    }
    EXPECT_EQ(entries, All);
    draw();
    EXPECT_EQ(plan.regions(), 0);
    for (int i = 0; i < 8; ++i) h.received(4);
    t.rx += 8;
    h.sample(241*15000, t);
    draw();
    ASSERT_EQ(plan.regions(), 2);
    EXPECT_EQ(plan.region(0).y, m.plot(true).y);
    EXPECT_EQ(plan.region(1).y, m.mixLegend());
    EXPECT_EQ(plan.region(1).y+plan.region(1).h, m.footer()-m.inset());
    PacketMix large;
    large.total = large.counts[Group] = 9999;
    Bounds full;
    full.metrics = m;
    mixLegend(full, large);
    EXPECT_EQ(full.labels[4].value, "9999");
    EXPECT_EQ(full.labels[5].value, "100%");
  }
}

TEST(TFT480, FrameBounds) {
  Controls s;
  for (; s.tab < 4; ++s.tab) {
    Bounds c;
    frame(c, s);
    c.field(10, 56, 6, white, "WiFi\n123456");
    EXPECT_EQ(c.labels.back().value, "WiFi?~");
  }
}

TEST(TFT480, PayloadBucketsAndMixAcrossRingWrap) {
  Bucket expected[] = {Request, Request, TextMessage, Ack, Advert, Group, Other, Request,
                       Path, TracePacket, Other, Other, Other, Other, Other, Other};
  for (int i = 0; i < 16; ++i) EXPECT_EQ(bucket(i), expected[i]);
  EXPECT_EQ(bucket(255), Other);
  History h;
  Totals t;
  h.sample(0, t);
  for (int i = 1; i <= 260; ++i) {
    h.received(4);
    h.sample(i*15000-500, t);
    h.received(i <= 20 ? 2 : i <= 180 ? 7 : 3);
    t.rx += 2;
    h.sample(i*15000, t);
  }
  auto hour = h.mix(0, 240);
  EXPECT_EQ(hour.total, h.window(0, 240).rx);
  EXPECT_EQ(hour.counts[Advert], 240u);
  EXPECT_EQ(hour.counts[Request], 160u);
  EXPECT_EQ(hour.counts[TextMessage], 0u);
  EXPECT_EQ(h.mix(0, 80).counts[Ack], 80u);
  EXPECT_EQ(h.mix(78, 4).counts[Request], 2u);
  EXPECT_EQ(h.mix(239, 4).total, 8u);
  h.sample(270*15000, t);
  EXPECT_EQ(h.mix(0, 240).total, 0u);
}

TEST(TFT480, RollingWindowsAcrossMillisWrap) {
  History h;
  Totals t;
  uint32_t now = 0xfffffff0;
  for (int i = 0; i < 260; ++i) {
    h.sample(now, t);
    h.sample(now + 500, t);
    t.rx += 4;
    t.fwd += 1;
    t.drop += 2;
    t.rxMs += 1500;
    t.txMs += 150;
    now += 15000;
  }
  EXPECT_EQ(h.size(), 244);
  EXPECT_EQ(h.window(0, 240).rx, 960u);
  auto minute = h.window(0, 4);
  EXPECT_EQ(minute.rx, 16u);
  EXPECT_EQ(minute.fwd, 4u);
  EXPECT_EQ(minute.drop, 8u);
  EXPECT_EQ(minute.rxPermille, 100u);
  EXPECT_EQ(minute.txPermille, 10u);
  for (int tab : {0, 1}) {
    Controls s;
    s.tab = tab;
    for (int minutes : {20, 60}) {
      s.minutes = minutes;
      Bounds c;
      frame(c, s);
      graph(c, s, h, UINT32_MAX, "Ridgeline North station with very long name");
    }
  }
}

TEST(TFT480, WireWrapDelayedDecisionAndHold) {
  WireLog log;
  constexpr int size = WireLog::capacity+2;
  int keys[size] = {};
  for (int i = 0; i < size; ++i)
    log.push({keys+i, 123456, false, 10, 63, -128, -130, Action::Received});
  EXPECT_EQ(log.count, WireLog::capacity);
  auto frozen = log;
  log.resolve(keys+size-3, Action::Forward);
  log.resolve(keys, Action::Duplicate);
  EXPECT_EQ(log.rows[log.index(2)].action, Action::Forward);
  EXPECT_EQ(frozen.rows[frozen.index(2)].action, Action::Received);
  EXPECT_EQ(log.rows[log.index(0)].action, Action::Received);
  EXPECT_STREQ(payload(4), "ADVERT");
  EXPECT_STREQ(payload(255), "?");
  Bounds c;
  Controls s;
  s.tab = 2;
  s.hold = true;
  frame(c, s);
  wire(c, frozen, s.filter, s.hold);
}

TEST(TFT480, AllBrokerSlotsAndLongFields) {
  for (auto m : profiles) {
    Bounds c;
    c.metrics = m;
    Controls controls;
    controls.tab = 3;
    controls.dim = true;
    frame(c, controls);
    Status s;
    s.version = s.ssid = "Long strings stay within their respective fields";
    s.wifi = s.fault = true;
    s.rssi = -120;
    s.ip = "255.255.255.255";
    s.floor = -128;
    s.sf = 12;
    s.bw = 500;
    s.freq = 923.125;
    s.seconds = UINT32_MAX;
    s.neighbors = 50;
    s.heapKB = 320;
    s.psramKB = 2048;
    for (auto& b : s.slots) {
      b.name = s.version;
      b.state = "BACKOFF";
      b.published = UINT32_MAX;
    }
    status(c, s);
  }
}

TEST(TFT480, CompactLayoutAndHitTargets) {
  Controls controls;
  for (auto m : profiles) for (int i = 0; i < 4; ++i) {
    Bounds c;
    c.metrics = m;
    controls.tap(i*m.keyWidth()+m.keyWidth()/2, m.keyTop()+12, true, m);
    ASSERT_EQ(controls.tab, i);
    frame(c, controls);
    if (i < 2) graph(c, controls, History{}, UINT32_MAX, "A long station name fits");
    if (i == 2) {
      WireLog log;
      for (int j = 0; j < m.wireRows(); ++j) log.push({nullptr, 0, false, 10, 63, -128, -130, Action::Duplicate});
      wire(c, log);
    }
    if (i == 3) {
      Status s;
      for (auto& slot : s.slots) {
        slot.name = "mqtt.example.com";
        slot.state = "BACKOFF";
        slot.published = UINT32_MAX;
      }
      status(c, s);
    }
  }
}

TEST(TFT480, ContentSignaturesExcludeUnchangedChromeAndLabels) {
  RenderPlan plan;
  Controls controls;
  controls.tab = 3;
  Status s;
  s.slots[1].name = "broker.local";
  s.slots[1].state = "UP";
  auto draw = [&] {
    plan.start(controls.tab);
    frame(plan, controls);
    status(plan, s);
    ASSERT_TRUE(plan.valid());
  };
  draw();
  EXPECT_TRUE(plan.chrome);
  draw();
  EXPECT_FALSE(plan.pending());
  EXPECT_EQ(plan.regions(), 0);
  s.slots[1].published = 42;
  draw();
  ASSERT_EQ(plan.regions(), 1);
  EXPECT_EQ(plan.region(0).h, 16);
  Bounds c;
  while (plan.pending()) plan.replayOne(c);
  ASSERT_EQ(c.labels.size(), 1u);
  EXPECT_EQ(c.labels.front().value, "PUB 42");
  controls.show(Controls::Dim, 10);
  draw();
  ASSERT_EQ(plan.regions(), 1);
  EXPECT_LT(plan.region(0).y, plan.metrics.header);
}

TEST(TFT480, FullHistoryFitsAndPlotCanChangeAlone) {
  RenderPlan plan;
  Controls s;
  s.minutes = 60;
  s.detail = true;  // Exercise all 239 segments of all three series.
  History h;
  Totals t;
  auto draw = [&] {
    plan.start(s.tab);
    frame(plan, s);
    graph(plan, s, h, 60, "Node");
    ASSERT_TRUE(plan.valid());
  };
  for (int i = 0; i <= 243; ++i) {
    if (i == 100 || i == 200) t.rx += 10;
    h.sample(i*15000, t);
  }
  draw();
  Bounds c;
  while (plan.pending()) plan.replayOne(c);
  draw();
  EXPECT_FALSE(plan.pending());
  h.sample(244*15000, t);
  draw();
  ASSERT_EQ(plan.regions(), 1);
  auto r = plan.region(0);
  EXPECT_EQ(r.y, plan.metrics.plot().y);
  EXPECT_EQ(r.h, plan.metrics.plot().h);
  EXPECT_LT(r.w, plan.metrics.width);
}

TEST(TFT480, RowChangesAndTileCoverage) {
  for (auto metrics : profiles) {
    RenderPlan plan;
    plan.metrics = metrics;
    Controls controls;
    controls.tab = 2;
    WireLog log;
    int key = 0;
    log.push({&key, 5, false, 4, 3, -14, -101, Action::Received});
    auto draw = [&] {
      plan.start(controls.tab);
      frame(plan, controls);
      wire(plan, log);
      ASSERT_TRUE(plan.valid());
    };
    draw();
    EXPECT_EQ(plan.region(0).w, metrics.width);
    draw();
    EXPECT_FALSE(plan.pending());
    log.resolve(&key, Action::Forward);
    draw();
    ASSERT_EQ(plan.regions(), 1);
    auto bounds = plan.region(0);
    EXPECT_EQ(bounds.y, metrics.wireTop());
    EXPECT_EQ(bounds.h, metrics.wireRow());
    int row = 0;
    while (row < bounds.h) {
      Rect tile = plan.tile(0, row, 1280);
      ASSERT_GT(tile.h, 0);
      EXPECT_EQ(tile.y, bounds.y+row);
      EXPECT_EQ(tile.x, bounds.x);
      EXPECT_EQ(tile.w, bounds.w);
      EXPECT_LE(tile.w*tile.h, 1280);
      row += tile.h;
    }
    EXPECT_EQ(row, bounds.h);
    controls.tab = 3;
    plan.start(controls.tab);
    EXPECT_TRUE(plan.chrome);
  }
}

TEST(TFT480, HealthAndBlinkDamage) {
  Status s;
  EXPECT_EQ(health(s), Health::Fault);
  s.wifi = true;
  EXPECT_EQ(health(s), Health::Degraded);
  s.synced = true;
  EXPECT_EQ(health(s), Health::Healthy);
  s.rssi = -85;
  EXPECT_EQ(health(s), Health::Degraded);
  s.rssi = -60;
  s.slots[2].name = "test";
  s.slots[2].state = "BACKOFF";
  EXPECT_EQ(health(s), Health::Degraded);
  s.slots[5].name = "offline";
  EXPECT_EQ(health(s), Health::Fault);
  s.slots[5].state = "UP";
  s.fault = true;
  EXPECT_EQ(health(s), Health::Fault);
  for (int tab = 0; tab < 4; ++tab) {
    EXPECT_EQ(statusLed(tab, Health::Healthy, false), tab == 3 ? Led::Red : Led::Off);
    EXPECT_EQ(statusLed(tab, Health::Degraded, false), Led::Amber);
    EXPECT_EQ(statusLed(tab, Health::Fault, true), Led::Red);
    EXPECT_EQ(statusLed(tab, Health::Fault, false), Led::Off);
    RenderPlan plan;
    Controls controls;
    controls.tab = tab;
    plan.start(tab);
    frame(plan, controls, Health::Fault);
    plan.start(tab);
    keyLed(plan, 3, Led::Off);
    ASSERT_EQ(plan.regions(), 1);
    EXPECT_EQ(plan.region(0).w, 15);
    EXPECT_EQ(plan.region(0).h, 15);
    plan.start(tab);
    frame(plan, controls, Health::Fault, false);
    EXPECT_EQ(plan.regions(), 0);
  }
}

TEST(TFT480, OutageUnits) {
  char buf[16];
  outage(buf, sizeof(buf), 252);
  EXPECT_STREQ(buf, "4m12");
  outage(buf, sizeof(buf), 7500);
  EXPECT_STREQ(buf, "2h05");
  outage(buf, sizeof(buf), 259200);
  EXPECT_STREQ(buf, "3d");
}

TEST(TFT480, PortraitFullHistoryWithHintFitsRenderPlan) {
  History h;
  Totals t;
  for (int i = 0; i <= 243; ++i) {
    t.rx += 10;
    t.fwd += 3;
    t.drop += 2;
    h.sample(i*15000, t);
  }
  Controls controls;
  controls.minutes = 60;
  controls.show(Controls::Bright, 0);
  for (auto m : {Metrics::portrait(), Metrics::compactPortrait()}) for (bool detail : {false, true}) {
    controls.detail = detail;
    RenderPlan plan;
    plan.orient(m);
    plan.start(0);
    frame(plan, controls);
    graph(plan, controls, h, 3600, "Test");
    ASSERT_TRUE(plan.valid());
    Bounds c;
    c.metrics = m;
    while (plan.pending()) plan.replayOne(c);
    EXPECT_EQ(c.labels.at(4).value, "BRIGHT");
    for (const auto& label : c.labels) EXPECT_EQ(label.value.find('~'), std::string::npos);
  }
}

TEST(TFT480, RotationForcesFullFrameAndRebuildsSignatures) {
  struct Repaint : Bounds {
    int cleared = 0, keyRows[4] = {};
    void keyBand(int x, int row, int rows) override {
      Bounds::keyBand(x, row, rows);
      ASSERT_GE(x, 0);
      ASSERT_LT(x, metrics.width);
      EXPECT_EQ(x % metrics.keyWidth(), 0);
      int& nextRow = keyRows[x / metrics.keyWidth()];
      EXPECT_EQ(row, nextRow);
      nextRow += rows;
    }
    void box(int x, int y, int w, int h, Color color, int radius) override {
      if (x == 0 && y == cleared && w == metrics.width && color == bezel && !radius)
        cleared += h;
      Bounds::box(x, y, w, h, color, radius);
    }
  };
  RenderPlan plan;
  Controls controls;
  for (int q : {0, 1, 3, 2, 0}) {
    auto m = Metrics::forRotation(q);
    plan.orient(m);
    for (bool fresh : {true, false}) {
      plan.start(0);
      frame(plan, controls);
      graph(plan, controls, History{}, 0, "");
      ASSERT_TRUE(plan.valid());
      EXPECT_EQ(plan.chrome, fresh);
      ASSERT_EQ(plan.regions(), fresh ? 1 : 0);
      if (!fresh) continue;
      EXPECT_EQ(plan.region(0).w, q & 1 ? 320 : 480);
      EXPECT_EQ(plan.region(0).h, q & 1 ? 480 : 320);
      Repaint c;
      c.metrics = m;
      while (plan.pending()) plan.replayOne(c);
      EXPECT_EQ(c.cleared, m.keyTop());
      ASSERT_EQ(c.keys.size(), 4u);
      for (int rows : c.keyRows) EXPECT_EQ(rows, m.keys);
    }
  }
}

TEST(TFT480, CalibratedTouchCornersAcrossQuarterTurns) {
  // Model LovyanGFX Panel_Device::setCalibrate and convertRawXY at the
  // calibration endpoints. Odd touch offsets swap the affine extents.
  for (int base : {1, 3, 5, 7}) for (int offset = 0; offset < 8; ++offset) {
    for (int rawX : {200, 3900}) for (int rawY : {200, 3900}) {
      int expectedX = 0, expectedY = 0;
      for (int q = 0; q < 4; ++q) {
        int panel = Metrics::panelRotation(base, q);
        EXPECT_EQ(panel & 4, base & 4);
        EXPECT_EQ(panel & 3, (base+q)%4);
        int r = ((panel+offset)&3) | ((panel^offset)&4);
        auto m = Metrics::forRotation(q);
        int x = (rawX-200)*(offset&1 ? 479 : 319)/3700;
        int y = (rawY-200)*(offset&1 ? 319 : 479)/3700;
        if (r&1) std::swap(x, y);
        if (r&2) x = m.width-1-x;
        if (0x96 & (1<<r)) y = m.height-1-y;
        if (q) {
          EXPECT_EQ(x, expectedX);
          EXPECT_EQ(y, expectedY);
        }
        bool mirrored = (base^offset)&4;
        expectedX = mirrored ? m.height-1-y : y;
        expectedY = mirrored ? x : m.width-1-x;
      }
    }
  }
}

TEST(TFT480, CadenceAndTouchInspection) {
  History h;
  Totals t;
  for (int i = 0; i <= 243; ++i) {
    t.rx += i%5;
    h.sample(i*15000, t);
  }
  for (auto m : profiles) for (int minutes : {20, 60}) {
    Controls s;
    s.minutes = minutes;
    Plot rate(m, s, h);
    EXPECT_EQ(rate.count, minutes);
    EXPECT_EQ(rate.stride, 4);
    EXPECT_EQ(rate.x16(0), m.right()*16);
    EXPECT_EQ(rate.x16(rate.count-1), m.left()*16);
    EXPECT_EQ(s.tap(m.margin, 25, true, m), Controls::Update);
    EXPECT_TRUE(s.detail);
    Plot detail(m, s, h);
    EXPECT_EQ(detail.count, 4*minutes);
    EXPECT_EQ(detail.peak, rate.peak);
    int unreachable = 0;
    for (int i = 0; i < detail.count; ++i) {
      int x = (detail.x16(i)+8)/16;
      int snapped = detail.index(x);
      if (m.small() && m.vertical() && minutes == 60) {
        if (snapped != i) ++unreachable;
        // Adjacent quarter-minute samples can share one physical pixel.
        EXPECT_EQ((detail.x16(snapped)+8)/16, x);
      } else {
        EXPECT_EQ(snapped, i);
      }
    }
    EXPECT_EQ(unreachable, m.small() && m.vertical() && minutes == 60 ? 27 : 0);
    EXPECT_EQ(s.tap(0, m.top(), true, m), Controls::Update);
    EXPECT_EQ(s.inspectX, m.left());
    EXPECT_TRUE(s.drag(true, m.width, m));
    EXPECT_EQ(s.inspectX, m.right());
    EXPECT_TRUE(s.drag(false, 0, m));
    EXPECT_EQ(s.inspectX, -1);
    for (int tab : {0, 1}) {
      Controls trace;
      trace.tab = tab;
      int edge = m.legend();
      EXPECT_EQ(trace.tap(m.left(), edge-1, true, m), Controls::Update);
      EXPECT_EQ(trace.inspectX, m.left());
      EXPECT_EQ(trace.tap(m.left(), edge, true, m), Controls::Ignore);
      EXPECT_EQ(trace.inspectX, -1);
    }
    // The last two rows of the wide header hit padding overlap the plot.
    int bottom = m.action().y + m.action().h + 5;
    EXPECT_EQ(s.tap(m.action().x, bottom, true, m), Controls::Update);
    EXPECT_NE(s.minutes, minutes);
    EXPECT_EQ(s.inspectX, -1);
    s.tap(m.selector().x, bottom, true, m);
    EXPECT_TRUE(s.mix);
    EXPECT_EQ(Plot(m, s, h).stride, 4);
    EXPECT_EQ(s.tap(m.margin, m.top(), true, m), Controls::Ignore);
  }
}

TEST(TFT480, ConstantRateHasNoRampAtOldestDetailPoint) {
  Controls s;
  s.minutes = 60;
  s.detail = true;
  History h;
  Totals t;
  auto m = Metrics::wide();
  for (int i = 0; i <= 260; ++i) {
    t.rx += 5;
    h.sample(i*15000, t);
    if (i < 4) continue;
    Plot p(m, s, h);
    ASSERT_EQ(p.count, std::min(i-3, 240));
    auto oldest = h.window(p.count-1, 4);
    EXPECT_EQ(oldest.elapsedMs, 60000u);
    EXPECT_EQ(oldest.rx, 20u);
  }
}

TEST(TFT480, ActualCoverageAndGap) {
  History h;
  Totals t;
  h.sample(0, t);
  t.rx = 3;
  h.sample(20000, t);
  EXPECT_EQ(h.window(0,4).elapsedMs, 20000u);
  Controls s;
  Bounds c;
  graph(c, s, h, 20, "Station");
  EXPECT_EQ(c.labels.front().value, "0-5 PKT  /  20 S OBSERVED");
  EXPECT_EQ(c.labels[c.labels.size()-2].value, "PKT/20s 3");
  h.sample(50001, t);
  EXPECT_EQ(Plot(c.metrics, s, h).count, 0);
  EXPECT_EQ(h.window(0,4).elapsedMs, 0u);
}

TEST(TFT480, WireSecondsAndSNRDoNotCancel) {
  WireLog log;
  log.push({nullptr, 4, false, 4, 1, 0, -100, Action::Duplicate});
  RenderPlan plan;
  plan.start(2);
  wire(plan, log);
  auto& row = log.rows[log.index(0)];
  row.seconds = 5;
  row.snrQ4 = 1;
  plan.start(2);
  wire(plan, log);
  ASSERT_EQ(plan.regions(), 1);
  Bounds out;
  while (plan.pending()) plan.replayOne(out);
  EXPECT_EQ(out.labels.at(1).value, "DUP");
  EXPECT_EQ(out.labels.at(3).value, "+0.2");
}

TEST(TFT480, TrafficHourAndDenseMixRespectBudget) {
  for (auto m : profiles) {
    History h;
    Totals t;
    h.sample(0, t);
    for (int i = 1; i <= 243; ++i) {
      for (int type : {4, 5, 2, 3, 8, 0, 9}) h.received(type);
      for (int j = 0; j < 50; ++j) h.received(6);
      t.rx += 57;
      t.fwd += i%6;
      t.drop += i%5;
      t.rxMs += (i%10)*125;
      t.txMs += (i%7)*50;
      h.sample(i*15000, t);
    }
    Controls s;
    s.minutes = 60;
    s.detail = true;
    for (int tab : {0, 1}) for (bool mix : {false, true}) {
      if (tab && mix) continue;
      s.tab = tab;
      s.mix = mix;
      RenderPlan plan;
      plan.metrics = m;
      plan.start(s.tab);
      frame(plan, s, Health::Degraded);
      graph(plan, s, h, 3600, "Station");
      ASSERT_TRUE(plan.valid());
      Bounds out;
      out.metrics = m;
      while (plan.pending()) plan.replayOne(out);
      plan.start(s.tab);
      frame(plan, s, Health::Degraded);
      graph(plan, s, h, 3600, "Station");
      EXPECT_FALSE(plan.pending());
      EXPECT_EQ(plan.regions(), 0);
    }
  }
}

TEST(TFT480, MixRoundsSharedBoundariesAndReportsTinyClasses) {
  History h;
  Totals t;
  h.sample(0, t);
  for (int i = 1; i <= 8; ++i) {
    if (i == 1) h.received(4);
    if (i > 4) for (int j = 0; j < 100; ++j) h.received(5);
    h.sample(i*15000, t);
  }
  Controls s;
  s.mix = true;
  Bounds c;
  Plot plot(c.metrics, s, h);
  EXPECT_EQ(plot.peak, 400u);
  EXPECT_EQ(plot.totals.total, 401u);
  EXPECT_EQ(plot.y16(1)/16, c.metrics.bottom(true)-1);
  mixLegend(c, plot.totals);
  EXPECT_EQ(c.labels.at(4*3+2).value, "<1%");
}

// Pixel-level check for the PSRAM cursor cache. Render only the primitives
// used by the dashboard and compare each update with a fresh frame.
struct Display : Canvas {
  std::vector<Color> buffer, saved;
  int segments = 0;
  Display(Metrics m) : buffer(m.width*m.height), saved(stripPixels) { metrics = m; }
  void pixel(int x, int y, Color col, uint8_t coverage) override {
    auto& value = buffer.at(y*metrics.width+x);
    value = blend(value, col, coverage);
  }
  void box(int x, int y, int w, int h, Color col, int) override {
    for (int j = y; j < y+h; ++j)
      for (int i = x; i < x+w; ++i) pixel(i, j, col, 255);
  }
  void dot(int x, int y, int radius, Color col) override {
    for (int j = -radius; j <= radius; ++j)
      for (int i = -radius; i <= radius; ++i)
        if (i*i+j*j <= radius*radius) pixel(x+i, y+j, col, 255);
  }
  void line(int x, int y, int x2, int y2, Color col) override {
    ASSERT_EQ(y, y2);
    if (x2 < x) std::swap(x, x2);
    box(x, y, x2-x+1, 1, col, 0);
  }
  void trace(int x, int y, int x2, int y2, Color col, int flags) override {
    if (y < metrics.legend()*16) ++segments;
    Canvas::trace(x, y, x2, y2, col, flags);
  }
  void backdrop(Rect r, bool save, int offset) override {
    for (int j = 0; j < r.h; ++j)
      for (int i = 0; i < r.w; ++i) {
        auto& src = buffer.at((r.y+j)*metrics.width+r.x+i);
        auto& dst = saved.at(offset+j*r.w+i);
        if (save) dst = src;
        else src = dst;
      }
  }
};

TEST(TFT480, MixPreservesTinySegmentsGapsAndStipple) {
  for (auto m : profiles) {
    History h;
    h.sample(0, {});
    for (int type : {9, 5, 6, 2, 4, 0, 3, 8}) h.received(type);
    for (int i = 0; i < 392; ++i) h.received(4);
    h.sample(15000, {});
    Controls s;
    s.mix = true;
    s.minutes = 60;
    Display out(m);
    RenderPlan plan;
    plan.orient(m);
    plan.start(0);
    frame(plan, s);
    graph(plan, s, h, 15, "");
    ASSERT_TRUE(plan.valid());
    while (plan.pending()) plan.replayOne(out);
    int y = m.bottom(true);
    for (Bucket type : stackOrder) {
      if (y != m.bottom(true)) {
        --y;
        for (int x : {m.right()-3, m.right()-2}) EXPECT_EQ(out.buffer[y*m.width+x], black);
      }
      int height = type == Advert ? m.bottom(true)-m.top()-14 : 1;
      while (height--) {
        --y;
        for (int x : {m.right()-3, m.right()-2})
          EXPECT_EQ(out.buffer[y*m.width+x], type == Other && ((x+y)&1) ? black : mixColors[type]);
      }
    }
    EXPECT_EQ(y, m.top());
  }
}

TEST(TFT480, LegendMatchesFreshAcrossFirstSampleAndGap) {
  for (auto m : profiles) for (int tab : {0, 1}) {
    Controls s;
    s.tab = tab;
    RenderPlan plan;
    plan.orient(m);
    Display out(m);
    History h;
    Totals totals;
    for (unsigned now : {0u, 15000u, 60000u, 75000u}) {
      totals.rx += 2;
      totals.rxMs += 30;  // 2 per mille over 15 seconds.
      h.sample(now, totals);
      plan.start(tab);
      frame(plan, s);
      graph(plan, s, h, now/1000, "Station");
      ASSERT_TRUE(plan.valid());
      while (plan.pending()) plan.replayOne(out);
      Display fresh(m);
      frame(fresh, s);
      graph(fresh, s, h, now/1000, "Station");
      EXPECT_TRUE(out.buffer == fresh.buffer) << tab << " at " << now;
    }
  }
}

TEST(TFT480, InspectRestoresPlotWithoutReplayingTraces) {
  History h;
  Totals t;
  h.sample(0, t);
  for (int i = 1; i <= 243; ++i) {
    t.rx += (i/5)%12;
    t.fwd += (i/16)%3;
    t.drop += (i/8)%2;
    t.rxMs += (i/10)%12 * 130;
    h.received(i%12);
    h.sample(i*15000, t);
  }
  for (auto m : profiles) {
    RenderPlan plan;
    plan.metrics = m;
    Display out(m);
    Controls s;
    auto draw = [&](int x, bool moved) {
      s.inspectX = x;
      out.segments = 0;
      plan.start(s.tab);
      frame(plan, s);
      graph(plan, s, h, 3600, "Station");
      ASSERT_TRUE(plan.valid());
      auto before = out.buffer;
      while (plan.pending()) plan.replayOne(out);
      if (moved) EXPECT_EQ(out.segments, 0);
      int plotPixels = 0;
      for (int i = 0; i < plan.regions(); ++i) {
        auto r = plan.region(i);
        if (r.y >= m.header && r.y < m.legend()) plotPixels += r.w*r.h;
        ASSERT_GE(r.x, 0);
        ASSERT_LE(r.x+r.w, m.width);
        ASSERT_LE(r.y+r.h, m.height);
        if (moved && r.h == m.plot().h) EXPECT_EQ(r.w, 1);
        for (int j = r.y; j < r.y+r.h; ++j)
          memcpy(&before[j*m.width+r.x], &out.buffer[j*m.width+r.x], r.w*sizeof(Color));
      }
      if (moved) EXPECT_LE(plotPixels, 2*Canvas::stripPixels);
      EXPECT_TRUE(before == out.buffer) << "Changed pixels outside dirty rectangles";
      Display fresh(m);
      frame(fresh, s);
      graph(fresh, s, h, 3600, "Station");
      EXPECT_TRUE(fresh.buffer == out.buffer) << "at " << x << " width " << m.width;
    };
    for (int tab : {0, 1}) for (int minutes : {20, 60}) for (bool detail : {false, true}) {
      s.tab = tab;
      s.minutes = minutes;
      s.detail = detail;
      draw(-1, false);
      for (int x : {m.left(), m.left()+4, m.width/2-11, m.width/2+16, m.right(), -1})
        draw(x, true);
      if (!tab) {
        s.mix = true;
        draw(-1, false);
        s.mix = false;
        draw(-1, false);
        EXPECT_FALSE(plan.chrome);
        draw(m.width/2, true);
      }
    }
  }
}

TEST(TFT480, CursorBudgetWithThreeCoincidentReadings) {
  History h;
  for (int i = 0; i < 90; ++i) h.sample(i*15000, {});
  for (auto m : {Metrics::wide(), Metrics::portrait()}) {
    Controls s;
    RenderPlan plan;
    plan.orient(m);
    Display out(m);
    for (int x : {m.left(), m.right()}) {
      s.inspectX = x;
      plan.start(0);
      frame(plan, s);
      graph(plan, s, h, 1400, "");
      ASSERT_TRUE(plan.valid());
      while (plan.pending()) plan.replayOne(out);
      Display fresh(m);
      frame(fresh, s);
      graph(fresh, s, h, 1400, "");
      EXPECT_TRUE(fresh.buffer == out.buffer);
      if (x == m.left()) continue;
      int pixels = 0;
      for (int i = 0; i < plan.regions(); ++i) {
        Rect r = plan.region(i);
        if (r.y >= m.header && r.y < m.legend()) pixels += r.w*r.h;
      }
      EXPECT_EQ(pixels, 2*(m.plot().h + 18*18 + 26*12 + 40*12));
    }
  }
}

TEST(TFT480, PortraitChartHasOneFixedViewport) {
  History h;
  Totals t;
  h.sample(0, t);
  for (int i = 1; i <= 240; ++i) {
    t.rx += 2;
    t.rxMs += 800;
    h.received(4);
    h.received(5);
    h.sample(i*15000, t);
  }
  for (auto m : {Metrics::portrait(), Metrics::compactPortrait()}) {
    const int seam = m.small() ? 166 : 262;
    const int axis = seam-(m.small() ? 7 : 9);
    for (int mode : {0, 1, 2}) for (int minutes : {20, 60}) for (bool detail : {false, true}) {
      Controls s;
      s.tab = mode == 1;
      s.mix = mode == 2;
      s.minutes = minutes;
      s.detail = detail;
      Plot p(m, s, h);
      auto area = m.plot(p.mix);
      EXPECT_EQ(area.x, m.margin/2);
      EXPECT_EQ(area.w, m.width-m.margin);
      EXPECT_EQ(area.y, m.header);
      EXPECT_EQ(area.y+area.h, seam);
      EXPECT_EQ(p.y16(0), 16*axis);
      EXPECT_EQ(p.y16(p.peak), 16*m.top());
      EXPECT_EQ(m.mixLegend(), seam);
      EXPECT_EQ(m.legend(), seam);
      EXPECT_LE(area.h, 210);
      EXPECT_EQ(s.tap(m.left(), seam-1, true, m), p.mix ? Controls::Ignore : Controls::Update);
      EXPECT_EQ(s.tap(m.left(), seam, true, m), Controls::Ignore);
    }
  }
}

TEST(TFT480, PortraitLegendUsesFixedRowsAndUpdatesWindowWithoutTraffic) {
  for (auto m : {Metrics::portrait(), Metrics::compactPortrait()}) {
    Bounds b;
    b.metrics = m;
    mixLegend(b, PacketMix{});
    ASSERT_EQ(b.labels.size(), 24u);
    for (int i = 0; i < 8; ++i) {
      const auto& label = b.labels[i*3];
      const auto& count = b.labels[i*3+1];
      const auto& share = b.labels[i*3+2];
      EXPECT_EQ(label.y, m.legend()+(m.small() ? 16 : 27)*(i/2)+(m.small() ? 0 : 5));
      EXPECT_EQ(label.y, count.y);
      EXPECT_EQ(label.y, share.y);
      EXPECT_EQ(label.x, m.mixGroups().start(i%2)+m.legendLabelOffset());
      EXPECT_EQ(share.x+share.w, m.mixGroups().end(i%2));
      EXPECT_EQ(count.x+count.w, m.mixGroups().end(i%2)-36);
    }
    Controls s;
    s.tab = 1;
    History h;
    Totals t;
    h.sample(0, t);
    RenderPlan plan;
    plan.orient(m);
    for (unsigned now : {0u, 15000u, 30000u, 45000u, 60000u}) {
      if (now) h.sample(now, t);
      plan.start(s.tab);
      frame(plan, s);
      graph(plan, s, h, 60, "Station");
      ASSERT_TRUE(plan.valid());
      b.labels.clear();
      while (plan.pending()) plan.replayOne(b);
      const auto duration = now ? std::to_string(now/1000)+".0s" : "--";
      int seen = 0;
      for (const auto& l : b.labels) {
        if (l.y < m.legend() || l.y >= m.footer()) continue;
        ASSERT_LT(seen, 6);
        EXPECT_EQ(l.y+9*(l.h/16), m.traceMid(seen/2));
        if (seen == 5) EXPECT_EQ(l.value, duration);
        ++seen;
      }
      EXPECT_EQ(seen, 6);
    }
  }
}

TEST(TFT480, CenteredScaleAndLegendRails) {
  for (auto m : profiles) {
    EXPECT_EQ(m.left() + m.right(), m.width);
    EXPECT_EQ((m.right() - m.left()) % 4, 0);
    History h;
    Totals t;
    h.sample(0, t);
    t.rx = 267;
    t.rxMs = 15000;
    t.txMs = 1140;
    h.sample(15000, t);
    for (int tab : {0, 1}) {
      Controls s;
      s.tab = tab;
      Plot p(m, s, h);
      Bounds b;
      b.metrics = m;
      traceLegend(b, p, h.window(0, 4));
      const bool duration = m.vertical() && p.air;
      ASSERT_EQ(b.labels.size(), 2u*p.channels() + (duration ? 2 : 0));
      if (duration) {
        EXPECT_EQ(b.labels[4].value, "WINDOW");
        EXPECT_EQ(b.labels[5].value, "15.0s");
        EXPECT_EQ(b.labels[4].x, b.labels.front().x);
        EXPECT_EQ(b.labels[5].x+b.labels[5].w, m.bodyRight());
        EXPECT_EQ(b.labels[5].y+9, m.traceMid(2));
      }
      int pitch = b.labels[2].x - b.labels[0].x;
      for (int i = 0; i < p.channels(); ++i) {
        const auto& label = b.labels[2*i];
        const auto& value = b.labels[2*i+1];
        // Ink in the 8x16 bitmap capitals and digits spans rows 4 through 13.
        EXPECT_EQ(label.y + 9, value.y + 9*(value.h/16));
        if (m.vertical()) {
          EXPECT_EQ(pitch, 0);
          EXPECT_GE(value.y, m.legend());
          if (i) EXPECT_GT(label.y, b.labels[2*i-2].y);
        }
        EXPECT_EQ(label.x, b.labels.front().x + pitch*i);
        EXPECT_GE(value.x - (label.x + label.w), 8);
        EXPECT_EQ(value.x+value.w, m.width-m.margin-(p.channels()-1-i)*pitch);
      }
    }
  }
}

TEST(TFT480, LongWireRowsAndStatusColumns) {
  for (auto m : profiles) {
    WireLog log;
    log.push({nullptr, (m.small() ? 100u : 10000u)*3600-1, false, 10, 63, -128, -127, Action::Duplicate});
    Bounds b;
    b.metrics = m;
    wire(b, log);
    size_t columns = m.vertical() ? 4 : 6;
    ASSERT_EQ(b.labels.size(), 2*columns+1);
    for (size_t i = columns+2; i < b.labels.size(); ++i)
      EXPECT_GE(b.labels[i].x - b.labels[i-1].x - b.labels[i-1].w, 8) << b.labels[i].value;
    EXPECT_EQ(b.labels.back().x+b.labels.back().w, m.width-m.margin);
    EXPECT_EQ(b.labels.back().value, m.vertical() ? "-127" : "63");

    Status s;
    s.synced = s.wifi = true;
    s.ssid = "NETWORK";
    s.ip = "255.255.255.255";
    s.slots[5] = {"Broker", "UP", UINT32_MAX};
    Bounds out;
    out.metrics = m;
    status(out, s);
    int anchors = 0;
    bool fullCounter = false;
    for (auto& l : out.labels) {
      if (l.value == s.ip || l.value.find("BW") == 0 || l.value.find("PSRAM") == 0) {
        if (!m.vertical()) {
          EXPECT_EQ(l.x, m.small() ? 120 : 184);
        } else if (l.value.find("PSRAM") == 0) {
          EXPECT_EQ(l.x+l.w, m.bodyRight());
        } else {
          EXPECT_EQ(l.x, m.margin);
        }
        ++anchors;
      }
      if (l.value == (m.small() ? "P4294967295" : "PUB 4294967295")) {
        EXPECT_EQ(l.x+l.w, m.width-m.margin);
        fullCounter = true;
      }
    }
    EXPECT_EQ(anchors, 3);
    EXPECT_TRUE(fullCounter);
  }
}

TEST(TFT480, CompactFooterHoldsFiveDigitCounters) {
  Bounds out;
  out.metrics = Metrics::compact();
  History h;
  Totals t;
  h.sample(0, t);
  for (int i = 1; i <= 240; ++i) {
    t.rx += 51;
    t.crc += 42;
    h.sample(i*15010, t);
  }
  Controls s;
  graph(out, s, h, 3602, "Station");
  auto n = out.labels.size();
  ASSERT_GE(n, 3u);
  EXPECT_EQ(out.labels[n-2].value, "PKT/60m 12240");
  EXPECT_EQ(out.labels[n-1].value, "CRC/60m 10080");
}

TEST(TFT480, CompactScaleSeparatesUnitAndCadence) {
  History h;
  Totals t;
  h.sample(0, t);
  t.rx = 12345;
  h.sample(17000, t);
  for (auto m : {Metrics::wide(), Metrics::compact()}) {
    Controls s;
    Bounds out;
    out.metrics = m;
    graph(out, s, h, UINT32_MAX, "Station");
    EXPECT_NE(out.labels[0].value.find("12345"), std::string::npos);
    EXPECT_NE(out.labels[0].value.find("17"), std::string::npos);
    for (auto& l : out.labels) EXPECT_EQ(l.value.find('~'), std::string::npos);
  }
  for (int i = 2; i <= 5; ++i) h.sample(2000+i*15000, t);
  Controls s;
  s.detail = true;
  s.inspectX = Metrics::compact().right();
  Bounds out;
  out.metrics = Metrics::compact();
  graph(out, s, h, 77, "Station");
  EXPECT_EQ(out.labels.front().value, "0-12345/MIN  15S");
  EXPECT_EQ(out.labels[out.labels.size()-2].value, "NOW");
}

TEST(TFT480, CompactFullWidthFooterUsesSharedInterval) {
  History h;
  Totals t;
  h.sample(0, t);
  t.rx = t.crc = UINT32_MAX;
  h.sample(15000, t);
  Controls s;
  Bounds out;
  out.metrics = Metrics::compact();
  Plot p(out.metrics, s, h);
  graphFooter(out, s, p, h, UINT32_MAX, "Station", 0);
  ASSERT_EQ(out.labels.size(), 3u);
  EXPECT_EQ(out.labels[0].value, "LAST 15s");
  EXPECT_EQ(out.labels[1].value, "RX 4294967295");
  EXPECT_EQ(out.labels[2].value, "CRC 4294967295");
}

TEST(TFT480, WirePinsReceivedBytesAcrossReuseAndRotation) {
  WireArchive archive = {};
  WireMonitor monitor;
  monitor.archive = &archive;
  Controls s;
  s.tab = 2;
  s.filter = Request;
  auto m = Metrics::portrait();
  mesh::Packet pkt;
  const uint8_t bytes[] = {3, 0x90, 0x48, 0, 0, 0x42, 7, 44, 248, 137, 15, 226};
  ASSERT_TRUE(pkt.readFrom(bytes, sizeof(bytes)));
  pkt._snr = -19;
  monitor.receive(pkt, 12, true, -111);
  monitor.live.resolve(&pkt, Action::Forward);
  pkt.header = (PAYLOAD_TYPE_ADVERT << 2) | ROUTE_TYPE_FLOOD;
  pkt.path_len = 0;
  pkt.payload[0] = 99;
  for (int i = 0; i < 13; ++i) monitor.receive(pkt, i+13, true, -100);
  monitor.refresh(s);
  int y = m.wireTop()+12;
  auto press = [&](bool accepted) { monitor.touch(s, m, 30, y, true, accepted, accepted, true); };
  press(false);
  for (int i = 0; i < 17; ++i) monitor.receive(pkt, i+30, true, -101);
  monitor.refresh(s);  // a health refresh during debounce
  press(true);
  EXPECT_FALSE(s.inspecting());
  monitor.touch(s, m, 0, 0, false, false, true, false); // intermittent missed sample
  ASSERT_TRUE(monitor.touch(s, m, 0, 0, false, false, false, false));
  ASSERT_TRUE(s.inspecting());
  monitor.refresh(s);
  auto& raw = archive.visible[s.wireSlot];
  ASSERT_EQ(raw.size, sizeof(bytes));
  EXPECT_EQ(memcmp(raw.bytes, bytes, raw.size), 0);
  EXPECT_EQ(monitor.visible.rows[s.wireSlot].action, Action::Forward);
  EXPECT_EQ(monitor.visible.rows[s.wireSlot].snrQ4, -19);
  m = Metrics::wide();
  s.tap(m.selector().x, 12, true, m);
  EXPECT_EQ(s.wirePage, 1);
  s.tap(m.selector().x, 12, true, m);
  EXPECT_EQ(s.wirePage, 0);
  s.tap(m.action().x, 12, true, m);
  EXPECT_FALSE(s.inspecting());
  EXPECT_EQ(s.filter, Request);
  EXPECT_FALSE(s.hold);
  monitor.refresh(s);
  EXPECT_EQ(monitor.visible.rows[monitor.visible.head].seconds, 46u);
}

TEST(TFT480, WireSnapshotCopiesOnlyNewFramesThroughWrap) {
  WireArchive archive = {};
  WireMonitor monitor;
  monitor.archive = &archive;
  Controls s;
  s.tab = 2;
  mesh::Packet pkt;
  pkt.header = ROUTE_TYPE_FLOOD;
  pkt._snr = 0;
  pkt.payload_len = 1;
  auto receive = [&](int id) {
    pkt.payload[0] = id;
    monitor.receive(pkt, id, true, -90);
    monitor.refresh(s);
  };
  // Sentinels outside a short frame and in an unchanged live slot detect
  // fixed-size copies and unnecessary re-copying on routing decisions.
  memset(archive.visible, 0xaa, sizeof(archive.visible));
  receive(1);
  int first = monitor.visible.head;
  EXPECT_EQ(archive.visible[first].bytes[3], 0xaa);
  archive.live[first].bytes[2] = 0xff;
  monitor.live.resolve(&pkt, Action::Duplicate);
  monitor.refresh(s);
  EXPECT_EQ(monitor.visible.rows[first].action, Action::Duplicate);
  EXPECT_EQ(archive.visible[first].bytes[2], 1);
  receive(2);
  EXPECT_EQ(archive.visible[first].bytes[2], 1);
  s.hold = true;
  for (int i = 3; i <= 40; ++i) receive(i);
  EXPECT_EQ(archive.visible[first].bytes[2], 1);
  s.hold = false;
  monitor.refresh(s);
  for (int age = 0; age < WireLog::capacity; ++age) {
    int slot = monitor.visible.index(age);
    EXPECT_EQ(archive.visible[slot].size, 3);
    EXPECT_EQ(archive.visible[slot].bytes[2], 40-age);
    EXPECT_EQ(monitor.visible.rows[slot].seconds, 40-age);
  }
}

TEST(TFT480, WireSlidePinsFilteredHeldRowAndPages) {
  for (auto m : {Metrics::wide(), Metrics::portrait()}) {
    WireArchive archive = {};
    WireMonitor monitor;
    monitor.archive = &archive;
    Controls s;
    s.tab = 2;
    s.filter = Request;
    mesh::Packet pkt;
    pkt._snr = 12;
    pkt.payload_len = 144;
    memset(pkt.payload, 0, pkt.payload_len);
    for (int i = 0; i < 4; ++i) {
      pkt.header = ((i % 2 ? PAYLOAD_TYPE_ADVERT : PAYLOAD_TYPE_REQ) << 2) | ROUTE_TYPE_DIRECT;
      monitor.receive(pkt, 10+i, true, -81);
    }
    monitor.refresh(s);
    s.tap(m.action().x, 12, true, m);
    ASSERT_TRUE(s.hold);
    int y = m.wireTop()+1;
    monitor.touch(s, m, 20, y, true, false, false, true);
    ASSERT_TRUE(monitor.touch(s, m, 20, y, true, true, true, true));
    EXPECT_EQ(monitor.highlight, monitor.visible.index(1));
    ASSERT_TRUE(monitor.touch(s, m, 20, y+m.wireRow(), true, false, true, false));
    EXPECT_EQ(monitor.highlight, monitor.visible.index(3));
    monitor.receive(pkt, 14, true, -82);
    ASSERT_TRUE(monitor.touch(s, m, 0, 0, false, false, false, false));
    ASSERT_TRUE(s.inspecting());
    EXPECT_EQ(monitor.visible.rows[s.wireSlot].seconds, 10u);
    for (int page : {1, 2, 0}) {
      s.tap(m.selector().x, 12, true, m);
      EXPECT_EQ(s.wirePage, page);
    }
    s.tap(2*m.keyWidth()+10, m.keyTop()+10, true, m);
    EXPECT_TRUE(s.inspecting());
    EXPECT_TRUE(s.releaseKey());
    EXPECT_FALSE(s.inspecting());
    EXPECT_EQ(s.filter, Request);
    EXPECT_TRUE(s.hold);
    monitor.refresh(s);
    EXPECT_EQ(monitor.visible.count, 4);
  }
}

TEST(TFT480, WireIgnoresEmptyRowsCancelledGesturesAndRapidSecondTap) {
  auto m = Metrics::wide();
  Controls s;
  s.tab = 2;
  WireArchive archive = {};
  WireMonitor monitor;
  monitor.archive = &archive;
  monitor.visible.push({nullptr, 5, true, 4, 0, 0, -100, Action::Received});
  int y = m.wireTop();
  for (int outside : {y-1, y+m.wireRow(), m.keyTop()}) {
    monitor.touch(s, m, 20, outside, true, false, false, true);
    EXPECT_FALSE(monitor.tracking());
    monitor.touch(s, m, 0, 0, false, false, false, true);
  }
  monitor.touch(s, m, 20, y, true, false, false, false);  // list transfer
  monitor.touch(s, m, 20, y, true, false, false, true);
  EXPECT_FALSE(monitor.tracking());
  monitor.touch(s, m, 0, 0, false, false, false, true);
  TouchTapDetector taps;
  auto poll = [&](uint32_t now, int rowY) {
    bool down = rowY >= 0;
    bool tap = taps.update(now, down);
    return monitor.touch(s, m, 20, rowY, down, tap, taps.isTouchedOrReleasing(now), true);
  };
  poll(0, y);
  EXPECT_TRUE(poll(90, y));
  EXPECT_FALSE(poll(120, -1));  // one missed sample
  EXPECT_GE(monitor.highlight, 0);
  EXPECT_TRUE(poll(150, y-1));   // slide off
  poll(180, -1);
  poll(270, -1);
  EXPECT_FALSE(s.inspecting());
  poll(300, y);
  EXPECT_FALSE(poll(390, y));   // stable but suppressed by the 400 ms guard
  ASSERT_TRUE(taps.isTouched());
  poll(420, -1);
  poll(510, -1);
  EXPECT_FALSE(s.inspecting());
  EXPECT_TRUE(monitor.followsLive(s));
  poll(600, y);
  EXPECT_TRUE(poll(690, y));
  monitor.cancel();             // rotation while pressed
  poll(720, -1);
  poll(810, -1);
  EXPECT_FALSE(s.inspecting());
  EXPECT_TRUE(monitor.followsLive(s));
}

TEST(TFT480, WirePreservesFirstContactUntilDebouncedRelease) {
  auto m = Metrics::wide();
  Controls s;
  s.tab = 2;
  WireArchive archive = {};
  WireMonitor monitor;
  monitor.archive = &archive;
  monitor.visible.push({nullptr, 5, true, 4, 0, 0, -100, Action::Received});
  archive.visible[monitor.visible.head].size = 1;
  TouchTapDetector taps;
  auto poll = [&](uint32_t now, int y, bool ready = true) {
    bool down = y >= 0;
    bool tap = taps.update(now, down);
    monitor.touch(s, m, 20, y, down, tap, taps.isTouchedOrReleasing(now), ready);
    if (tap) EXPECT_TRUE(monitor.ownsTouch());
  };
  const int row = m.wireTop()+5;
  poll(0, row, false);
  poll(30, -1, false);  // lost sample before the first stable down
  poll(60, row);
  poll(150, row);
  EXPECT_EQ(monitor.highlight, -1);
  poll(180, -1);
  poll(270, -1);
  EXPECT_FALSE(s.inspecting());

  poll(600, m.keyTop());
  poll(630, -1);
  poll(660, row);
  EXPECT_FALSE(monitor.ownsTouch());  // control cannot turn into a row
  poll(690, -1);
  poll(780, -1);

  poll(810, row, false);
  poll(840, -1);  // lifted before the press itself settled
  EXPECT_TRUE(monitor.ownsTouch());
  poll(930, -1);
  EXPECT_FALSE(monitor.ownsTouch());

  poll(960, row);
  poll(990, -1);
  EXPECT_TRUE(monitor.tracking());  // keep the original snapshot frozen
  poll(1020, row);
  poll(1110, row);
  poll(1140, -1);
  EXPECT_FALSE(s.inspecting());
  poll(1230, -1);
  EXPECT_TRUE(s.inspecting());
}

TEST(TFT480, BusyRowPressCannotActivateHeaderOrKeys) {
  for (auto m : {Metrics::wide(), Metrics::portrait()}) {
    for (Rect target : {m.action(), m.selector(), Rect{0, m.keyTop(), m.keyWidth(), m.keys}}) {
      WireArchive archive = {};
      WireMonitor monitor;
      monitor.archive = &archive;
      monitor.visible.push({nullptr, 5, true, 4, 0, 0, -100, Action::Received});
      Controls s;
      s.tab = 2;
      TouchTapDetector taps;
      auto poll = [&](int now, int y, bool ready = true) {
        int x = target.x+10;
        bool down = y >= 0;
        bool tap = taps.update(now, down);
        monitor.touch(s, m, x, y, down, tap, taps.isTouchedOrReleasing(now), ready);
        if (tap && !monitor.ownsTouch()) s.tap(x, y, true, m, now);
      };
      // DMA can still show the old row after it leaves the filtered window.
      for (int time : {0, 600, 1200, 1800}) {
        const auto filter = time % 1200 ? Request : All;
        s.filter = filter;
        poll(time, m.wireTop()+5, false);
        EXPECT_TRUE(monitor.followsLive(s));
        if (time >= 1200) poll(time+30, -1, false);
        poll(time+60, target.y+10);
        poll(time+150, target.y+10);
        poll(time+180, -1);
        poll(time+270, -1);
        EXPECT_EQ(s.tab, 2);
        EXPECT_EQ(s.filter, filter);
        EXPECT_FALSE(s.hold);
        EXPECT_FALSE(s.inspecting());
      }
      poll(2400, target.y+10);
      poll(2490, target.y+10);
      EXPECT_EQ(s.hold, target.x == m.action().x);
      EXPECT_EQ(s.tab, target.y == m.keyTop() ? 0 : 2);
      EXPECT_EQ(s.filter != Request, target.x == m.selector().x);
    }
  }
}

TEST(TFT480, WirePowerGesturesAndTabExit) {
  auto m = Metrics::portrait();
  Controls s;
  s.tab = 2;
  s.wireSlot = 4;
  int x = m.keyWidth()*2+10, y = m.keyTop()+10;
  for (auto hint : {Controls::Dim, Controls::Sleep}) {
    uint32_t now = hint == Controls::Dim ? 100 : 2000;
    s.tap(x, y, true, m, now);
    EXPECT_TRUE(s.held(now+800, true, x, y, m));
    EXPECT_EQ(s.hint, hint);
    EXPECT_FALSE(s.releaseKey());
    EXPECT_TRUE(s.inspecting());
  }
  EXPECT_EQ(s.tap(m.action().x, 12, false, m, 4000), Controls::Wake);
  EXPECT_TRUE(s.inspecting());
  s.tap(10, y, true, m, 4500);
  EXPECT_EQ(s.tab, 0);
  s.tap(x, y, true, m, 5000);
  EXPECT_FALSE(s.inspecting());
}

TEST(TFT480, PacketNameStopsAtByteCountAndRecoversAfterMalformedInput) {
  uint8_t data[112] = {};
  data[100] = 0x82;
  memcpy(data+101, "A\0🙉\xf0" "B\xe2\x82\xac", 11);
  // The last codepoint is incomplete inside the declared payload.
  auto info = wirePayload(PAYLOAD_TYPE_ADVERT, data, 110);
#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
  ASSERT_GE(Emoji::lookup(0x1f649), 0);
  EXPECT_EQ(std::string(info.text), std::string("REPEATER  /  A?") + char(128+Emoji::lookup(0x1f649)) + "?B?");
#else
  EXPECT_STREQ(info.text, "REPEATER  /  A???B?");
#endif
}

TEST(TFT480, FittedSignaturesIgnoreHiddenSuffixes) {
  RenderPlan plan;
  auto update = [&](const char* value) {
    plan.start(3);
    plan.field(16, 84, 6, white, value);
    return plan.regions();
  };
  EXPECT_EQ(update("🙉ABCDEF"), 1);
  EXPECT_EQ(update("🙉ABCDXYZ"), 0);
#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
  EXPECT_EQ(update("🙉️ABCDXYZ"), 0);
  EXPECT_EQ(update("🙈ABCDXYZ"), 1);
#else
  EXPECT_EQ(update("🙈ABCDXYZ"), 0);
#endif
  Controls s;
  s.tab = 1;
  History h;
  for (auto m : {Metrics::wide(), Metrics::portrait()}) {
    plan.orient(m);
    Plot plot(m, s, h);
    std::string name(50, 'A');
    plan.start(s.tab);
    graphFooter(plan, s, plot, h, 0, name.c_str(), 0);
    name += "🙉";
    plan.start(s.tab);
    graphFooter(plan, s, plot, h, 0, name.c_str(), 0);
    EXPECT_EQ(plan.regions(), 0);
  }
}

#if defined(UI_EMOJI_MONO) || defined(UI_EMOJI_COLOR)
TEST(TFT480, ClipOnlyWholeClustersAndAlignByCells) {
  char buf[61];
  EXPECT_EQ(copyCells(buf, 0, "🙉"), 0);
  EXPECT_STREQ(buf, "");
  EXPECT_EQ(copyCells(buf, 2, "A🙉"), 2);
  EXPECT_STREQ(buf, "A~");
  EXPECT_EQ(copyCells(buf, 3, "A🙉Z"), 2);
  EXPECT_STREQ(buf, "A~");
  EXPECT_EQ(copyCells(buf, 3, "A🙉‍🐵"), 3);
  EXPECT_EQ(strlen(buf), 2u);
  EXPECT_EQ(copyCells(buf, 3, "A🦄Z"), 3);
  EXPECT_STREQ(buf, "A?Z");
  std::string dense;
  for (int i = 0; i < 30; ++i) dense += "🙉️";
  EXPECT_EQ(copyCells(buf, 60, dense.c_str()), 60);
  EXPECT_EQ(strlen(buf), 30u);

  for (auto m : profiles) {
    Bounds out;
    out.metrics = m;
    RenderPlan plan;
    plan.orient(m);
    plan.start(3);
    char label[] = "A🙉";
    plan.field(16, 64, 6, white, label, true, 2);
    label[0] = 'Z';
    plan.field(16, 100, 3, white, "A🙉Z", true);
    ASSERT_TRUE(plan.valid());
    while (plan.pending()) plan.replayOne(out);
    ASSERT_EQ(out.labels.size(), 2u);
    EXPECT_EQ(out.labels[0].x, 16+3*16);
    EXPECT_EQ(out.labels[0].value.front(), 'A');
    EXPECT_EQ(out.labels[1].x, 24);
    EXPECT_EQ(out.labels[1].value, "A~");
  }
}

TEST(TFT480, EmojiPixelsScaleAndPreserveTransparentBackground) {
  for (int scale : {1, 2, 3}) {
    Display actual(Metrics::wide()), expected(Metrics::wide());
    actual.field(8, 12, 5, amber, "🙉A", true, scale);
    int x = 8+2*8*scale;
    Emoji::draw(Emoji::lookup(0x1f649), amber, [&](int dx, int dy, Color col) {
      expected.box(x+dx*scale, 12+dy*scale, scale, scale, col, 0);
    });
    expected.text(x+16*scale, 12, amber, "A", scale);
    EXPECT_EQ(actual.buffer, expected.buffer);
  }
}
#endif

TEST(TFT480, WireNamesAreBoundedAndOpaquePayloadsStayOpaque) {
  uint8_t data[MAX_PACKET_PAYLOAD] = {0x0f, 0xe2, 0x10, 0xfa};
  EXPECT_STREQ(wirePayload(PAYLOAD_TYPE_REQ, data, 20).text, "SRC #E2  >  DST #0F");
  EXPECT_STREQ(wirePayload(PAYLOAD_TYPE_ACK, data, 4).text, "ACK  0FE210FA");
  EXPECT_STREQ(wirePayload(PAYLOAD_TYPE_GRP_TXT, data, 19).text, "CHANNEL #0F");
  EXPECT_STREQ(wirePayload(PAYLOAD_TYPE_ANON_REQ, data, 51).text, "ANON  >  DST #0F");
  EXPECT_STREQ(wirePayload(PAYLOAD_TYPE_ACK, data, 0).text, "NO PAYLOAD");
  data[100] = 0xf2;  // name after location and both optional feature fields
  memcpy(data+113, "Oak\nHill", 8);
  EXPECT_STREQ(wirePayload(PAYLOAD_TYPE_ADVERT, data, 121).text, "REPEATER  /  Oak?Hill");
  memcpy(data+113, "A\0B\xc3\xa9", 5);
  EXPECT_STREQ(wirePayload(PAYLOAD_TYPE_ADVERT, data, 118).text, "REPEATER  /  A?B?");
  for (uint8_t type : {PAYLOAD_TYPE_ACK, PAYLOAD_TYPE_REQ, PAYLOAD_TYPE_ADVERT, PAYLOAD_TYPE_TRACE})
    EXPECT_STREQ(wirePayload(type, data, 3).text, "RAW  /  SEE BYTES");
  EXPECT_STREQ(wirePayload(PAYLOAD_TYPE_ADVERT, data, 112).text, "RAW  /  SEE BYTES");
}

TEST(TFT480, WirePathsDistinguishTraceFromRemainingHops) {
  WireFrame raw = {6, {uint8_t(PAYLOAD_TYPE_TRACE << 2 | ROUTE_TYPE_DIRECT), 2, 0xf3, 7}};
  auto path = [&] {
    Bounds b;
    wirePath(b, WireLayout(raw), 158, 33);
    return b.labels.back().value;
  };
  EXPECT_EQ(path(), "-3.25 > +1.75");
  raw.bytes[1] = 0x42;
  EXPECT_EQ(path(), "SEE BYTES");
  raw.bytes[0] = ROUTE_TYPE_DIRECT;
  EXPECT_EQ(path(), "F307 > 0000");
  raw.bytes[1] = 0;
  EXPECT_EQ(path(), "NO HOPS LEFT");
  raw.bytes[0] = ROUTE_TYPE_FLOOD;
  EXPECT_EQ(path(), "NO RELAYS RECORDED");
}

TEST(TFT480, InspectorFitsFullFrameAndRepaintsOnlyChangedRegions) {
  for (auto m : {Metrics::wide(), Metrics::portrait()}) {
    WireArchive archive = {};
    WireMonitor monitor;
    monitor.archive = &archive;
    Controls s;
    s.tab = 2;
    mesh::Packet pkt;
    pkt._snr = -128;
    pkt.header = (PAYLOAD_TYPE_MULTIPART << 2) | ROUTE_TYPE_TRANSPORT_DIRECT;
    pkt.setPathHashSizeAndCount(2, 32);
    pkt.payload_len = MAX_PACKET_PAYLOAD;
    memset(pkt.transport_codes, 0x11, sizeof(pkt.transport_codes));
    memset(pkt.path, 0x22, sizeof(pkt.path));
    memset(pkt.payload, 0x33, sizeof(pkt.payload));
    monitor.receive(pkt, 9999u*3600, false, -130);
    monitor.refresh(s);
    const WireLayout layout(archive.visible[monitor.visible.head]);
    EXPECT_EQ(layout.raw.size, 254);
    EXPECT_EQ(layout.byteColor(0), salmon);
    EXPECT_EQ(layout.byteColor(4), rgb(0xbbabff));
    EXPECT_EQ(layout.byteColor(5), green);
    EXPECT_EQ(layout.byteColor(6), amber);
    EXPECT_EQ(layout.byteColor(69), amber);
    EXPECT_EQ(layout.byteColor(70), blue);
    EXPECT_EQ(layout.byteColor(253), blue);

    RenderPlan plan;
    plan.metrics = m;
    Display out(m);
    Health health = Health::Healthy;
    auto paint = [&](Canvas& c) {
      frame(c, s, health);
      if (s.inspecting()) wireInspector(c, s, monitor);
      else wire(c, monitor.visible, s.filter, s.hold, monitor.highlight);
    };
    auto check = [&](int expectedHeight = 0, bool lamp = false) {
      Bounds bounds;
      bounds.metrics = m;
      paint(bounds);
      plan.start(s.screen());
      paint(plan);
      ASSERT_TRUE(plan.valid());
      if (expectedHeight) {
        ASSERT_EQ(plan.regions(), lamp ? 2 : 1);
        EXPECT_EQ(plan.region(0).h, expectedHeight);
        if (lamp) {
          EXPECT_EQ(plan.region(1).w, 15);
          EXPECT_EQ(plan.region(1).h, 15);
        }
      }
      auto before = out.buffer;
      while (plan.pending()) plan.replayOne(out);
      for (int i = 0; i < plan.regions(); ++i) {
        Rect r = plan.region(i);
        for (int j = r.y; j < r.y+r.h; ++j)
          memcpy(&before[j*m.width+r.x], &out.buffer[j*m.width+r.x], r.w*sizeof(Color));
      }
      Display fresh(m);
      paint(fresh);
      EXPECT_TRUE(before == fresh.buffer);
      plan.start(s.screen());
      paint(plan);
      EXPECT_FALSE(plan.pending());
      EXPECT_EQ(plan.regions(), 0);
    };
    check(m.height);
    monitor.touch(s, m, 20, m.wireTop(), true, false, false, true);
    monitor.touch(s, m, 20, m.wireTop(), true, true, true, true);
    check();
    monitor.touch(s, m, 0, 0, false, false, false, true);
    ASSERT_TRUE(s.inspecting());
    check(m.keyTop());
    for (int page : {1, 2, 0}) {
      s.tap(m.selector().x, 12, true, m);
      ASSERT_EQ(s.wirePage, page);
      check();
    }
    m = m.vertical() ? Metrics::wide() : Metrics::portrait();
    plan.orient(m);
    out.metrics = m;
    check(m.height);
    s.tap(m.action().x, 12, true, m);
    health = Health::Fault;
    check(m.keyTop(), true);
  }
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
