#include <gtest/gtest.h>
#include <helpers/ui/observer-tft480/RenderPlan.h>
#include <helpers/ui/observer-tft480/Status.h>
#include <helpers/ui/observer-tft480/Wire.h>
#include <vector>
#include <string>

using namespace tft480;

const Metrics profiles[] = {Metrics::wide(), Metrics::compact(), Metrics::portrait(), Metrics::compactPortrait()};

struct Bounds : Canvas {
  struct Label { int x, y, w, h; std::string value; };
  std::vector<Label> labels;

  std::vector<Rect> buttons, keys;
  void box(int x, int y, int w, int h, Color, int radius) override {
    if (radius == 4 && y == metrics.action().y) buttons.push_back({x,y,w,h});
    if (radius == 3 && y > metrics.keyTop()) keys.push_back({x,y,w,h});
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
    int w = strlen(value)*8*scale, h = 16*scale;
    EXPECT_GE(x, metrics.inset());
    EXPECT_LE(x+w, metrics.width-metrics.inset()) << value;
    EXPECT_GE(y, 5);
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
      EXPECT_NEAR(title.y + title.h/2.0, m.header/2, 1);
      size_t letters = tab == 2 ? (m.vertical() ? 4 : 12) : tab == 3 ? 6 : 7;
      ASSERT_EQ(c.buttons.size()+letters+4, c.labels.size());
      for (size_t i = 0; i < letters; ++i) {
        EXPECT_EQ(c.labels[4+i].x, int(m.margin+10*i));
        EXPECT_EQ(c.labels[4+i].h, 16);
        EXPECT_EQ(c.labels[4+i].y, title.y);
      }
      if (!c.buttons.empty()) EXPECT_LE(c.labels[4+letters-1].x+8, c.buttons.front().x-6);
      for (size_t i = 0; i < c.buttons.size(); ++i) {
        auto r = c.buttons[i];
        auto l = c.labels[4+i+letters];
        EXPECT_EQ(r.h, m.small() ? 30 : 40);
        EXPECT_TRUE(Metrics::hit(r, r.x-6, r.y-6));
        EXPECT_TRUE(Metrics::hit(r, r.x+r.w+5, r.y+r.h+5));
        if (i) EXPECT_GE(r.x, c.buttons[i-1].x+c.buttons[i-1].w+12);
        int pad = m.small() ? 3 : 4;
        EXPECT_GE(l.x-r.x, pad) << l.value;
        EXPECT_GE(r.x+r.w-l.x-l.w, pad) << l.value;
        EXPECT_NEAR(l.x+l.w/2.0, r.x+r.w/2.0, 1);
        EXPECT_NEAR(l.y+7, title.y+title.h/2.0, 1);
        EXPECT_NEAR(l.y+7, r.y+r.h/2.0, 1);
        EXPECT_GE(l.y, r.y);
        EXPECT_LE(l.y+l.h, r.y+r.h);
      }
      ASSERT_EQ(c.keys.size(), 4u);
      for (int i = 0; i < 4; ++i) {
        auto r = c.keys[i];
        auto l = c.labels[i];
        EXPECT_NEAR(l.x+l.w/2.0, keyCenter(m, i)-keyPairOffset(m), 1);
        EXPECT_NEAR(l.y+7*m.dataScale, r.y+r.h/2.0, 1);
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
      wire(c, log, s.filter);
      int rows = j == All ? 4 : j == Request ? 3 : j == Advert ? 1 : 0;
      unsigned columns = m.vertical() ? 4 : 6;
      EXPECT_EQ(c.labels.size(), columns*(1+rows) + (j != All));
      if (j == Request) {
        EXPECT_EQ(c.labels.at(columns+2).value, "ANON_REQ");
        EXPECT_EQ(c.labels.back().value, "3 REQ IN LAST 4");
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
    auto n = std::to_string(m.wireRows());
    ASSERT_EQ(c.labels.back().value, n+" REQ IN LAST "+n);
    if (m.vertical()) continue;
    auto snr = c.labels.at(9);
    auto rssi = c.labels.at(10);
    EXPECT_GE(rssi.x-snr.x-snr.w, 8);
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
  s.slots[4] = {"broker.example.org", "DOWN", 0, 252, true};
  status(c, s);
  std::string text;
  for (const auto& label : c.labels) text += label.value + " ";
  EXPECT_EQ(text.find('~'), std::string::npos);
  EXPECT_NE(text.find("-118dBm"), std::string::npos);
  EXPECT_NE(text.find("MQ5 DOWN 4m12"), std::string::npos);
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
    for (auto& l : c.labels) {
      if (l.y < m.mixLegend() || l.y >= m.footer()) continue;
      EXPECT_LE(l.x+l.w, m.width-m.margin);
      EXPECT_LE(l.y+l.h, m.footer()-m.inset());
      unsigned count = 0, share = 0;
      ASSERT_EQ(sscanf(l.value.c_str(), "%*3s %u %u%%", &count, &share), 2);
      EXPECT_EQ(count, 240u);
      EXPECT_EQ(share, 13u);
      ++entries;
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
    EXPECT_EQ(plan.region(1).y, m.mixLegend()-2);
    EXPECT_EQ(plan.region(1).y+plan.region(1).h, m.footer()-m.inset());
    PacketMix large;
    large.total = large.counts[Group] = 9999;
    Bounds full;
    full.metrics = m;
    mixLegend(full, large);
    EXPECT_NE(full.labels[Group].value.find("100%"), std::string::npos);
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
  EXPECT_EQ(h.mix(239, 4).total, 2u);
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
  EXPECT_EQ(h.size(), 241);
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
  wire(c, log);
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
  History h;
  Totals t;
  auto draw = [&] {
    plan.start(s.tab);
    frame(plan, s);
    graph(plan, s, h, 60, "Node");
    ASSERT_TRUE(plan.valid());
  };
  for (int i = 0; i <= 240; ++i) {
    if (i == 100 || i == 200) t.rx += 10;
    h.sample(i*15000, t);
  }
  draw();
  Bounds c;
  while (plan.pending()) plan.replayOne(c);
  draw();
  EXPECT_FALSE(plan.pending());
  h.sample(241*15000, t);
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
  for (int i = 0; i <= 240; ++i) {
    t.rx += 10;
    t.fwd += 3;
    t.drop += 2;
    h.sample(i*15000, t);
  }
  Controls controls;
  controls.minutes = 60;
  controls.show(Controls::Bright, 0);
  for (auto m : {Metrics::portrait(), Metrics::compactPortrait()}) {
    RenderPlan plan;
    plan.orient(m);
    plan.start(0);
    frame(plan, controls);
    graph(plan, controls, h, 3600, "Test");
    ASSERT_TRUE(plan.valid());
    Bounds c;
    c.metrics = m;
    while (plan.pending()) plan.replayOne(c);
    for (const auto& label : c.labels) EXPECT_EQ(label.value.find('~'), std::string::npos);
  }
}

TEST(TFT480, RotationForcesFullFrameAndRebuildsSignatures) {
  struct Repaint : Bounds {
    int cleared = 0;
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
      EXPECT_EQ(c.cleared, m.height);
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

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
