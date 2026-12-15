#include <gtest/gtest.h>
#include <helpers/ui/observer-tft480/RenderPlan.h>
#include <helpers/ui/observer-tft480/Status.h>
#include <helpers/ui/observer-tft480/Wire.h>
#include <vector>
#include <string>

using namespace tft480;

struct Bounds : Canvas {
  struct Label { int x, y, w, h; std::string value; };
  std::vector<Label> labels;

  void box(int x, int y, int w, int h, Color, int) override {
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
  s.tap(245, 10, true);
  EXPECT_EQ(s.minutes, 60);
  s.tap(250, 270, true);
  EXPECT_EQ(s.tab, 2);
  s.tap(254, 30, true);
  EXPECT_TRUE(s.hold);
  s.cycle();
  EXPECT_EQ(s.tap(245, 10, true), Controls::Ignore);
  s.cycle();
  EXPECT_EQ(s.tab, 0);
  s.tap(375, 24, true);
  EXPECT_TRUE(s.dim);
  EXPECT_EQ(s.tap(420, 24, true), Controls::Sleep);
  EXPECT_EQ(s.tap(-1, 281, true), Controls::Ignore);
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
  int keys[9] = {};
  for (int i = 0; i < 9; ++i)
    log.push({keys+i, 123456, false, 10, 63, -128, -130, Action::Received});
  EXPECT_EQ(log.count, 7);
  auto frozen = log;
  log.resolve(keys+6, Action::Forward);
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
  Bounds c;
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

TEST(TFT480, CompactLayoutAndHitTargets) {
  Controls controls;
  auto m = Metrics::compact();
  for (int i = 0; i < 4; ++i) {
    Bounds c;
    c.metrics = m;
    controls.tap(i*m.keyWidth()+40, m.keyTop()+12, true, m);
    ASSERT_EQ(controls.tab, i);
    frame(c, controls);
    if (i < 2) graph(c, controls, History{}, UINT32_MAX, "A long station name fits");
    if (i == 2) {
      WireLog log;
      for (int j = 0; j < 7; ++j) log.push({nullptr, 0, false, 10, 63, -128, -130, Action::Duplicate});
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
  controls.dim = true;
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
  for (auto metrics : {Metrics::wide(), Metrics::compact()}) {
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

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
