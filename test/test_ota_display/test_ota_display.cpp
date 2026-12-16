#include <gtest/gtest.h>
#include "../test_observer_dashboard/MockDisplay.h"
#include "helpers/ui/OtaDisplayPolicy.h"

ColorVal UIColor::window_bkg = 0;
ColorVal UIColor::primary_txt = 1;

using namespace OtaDisplay;

TEST(OtaDisplay, OnlyActiveSourceCanAdvanceOrFinish) {
  Status s;
  s.progress(Source::Manifest, 1, 2);
  EXPECT_EQ(s.phase, Phase::Idle);
  s.begin(Source::Manifest);
  s.finish(Source::Upload);
  EXPECT_EQ(s.phase, Phase::Preparing);
  s.progress(Source::Manifest, UINT32_MAX - 1, UINT32_MAX);
  EXPECT_EQ(s.percent(), 99u);
  s.progress(Source::Manifest, 101, 100);
  EXPECT_EQ(s.percent(), 100u);
  EXPECT_EQ(s.phase, Phase::Transferring);
  s.finish(Source::Manifest, Error::Download);
  s.finish(Source::Manifest);
  s.progress(Source::Manifest, 1, 1);
  EXPECT_EQ(s.phase, Phase::Failed);
  s.begin(Source::Upload);
  EXPECT_EQ(s.error, Error::None);
  EXPECT_EQ(s.bytes, 0u);
  EXPECT_EQ(s.total, 0u);
}

TEST(OtaDisplay, DwellStartsAtFlushAndHandlesWrapAndRetry) {
  Frame frame;
  Status s;
  const uint32_t start = UINT32_MAX - 600;
  s.begin(Source::Upload);
  s.finish(Source::Upload, Error::Disconnect);
  EXPECT_FALSE(frame.expired(s, start));
  frame.shown(s, start);
  EXPECT_FALSE(frame.expired(s, start + 2999));
  EXPECT_TRUE(frame.expired(s, start + 3000));
  s.begin(Source::Upload);
  s.finish(Source::Upload, Error::Upload);
  EXPECT_FALSE(frame.expired(s, start + 3100));
  EXPECT_TRUE(frame.due(s, start + 3100, true, false));
}

TEST(OtaDisplay, RestartWaitsForMatchingFrameOrDeadline) {
  Status s;
  Frame frame;
  const uint32_t start = UINT32_MAX - 100;
  s.begin(Source::Manifest);
  s.finish(Source::Manifest);
  EXPECT_FALSE(frame.restartReady(s, start + 2499, start));
  EXPECT_TRUE(frame.restartReady(s, start + 2500, start));
  frame.shown(s, start + 200);
  EXPECT_FALSE(frame.restartReady(s, start + 1399, start));
  EXPECT_TRUE(frame.restartReady(s, start + 1400, start));
  s.begin(Source::Manifest);
  s.finish(Source::Manifest);
  EXPECT_FALSE(frame.restartReady(s, start + 1400, start));
}

TEST(OtaDisplay, LatePortalTickStillShowsRestartBeforeReboot) {
  Status s;
  Frame frame;
  s.begin(Source::Upload);
  s.finish(Source::Upload);
  frame.shown(s, 3100);
  EXPECT_FALSE(frame.restartReady(s, 3100, 0));
  EXPECT_TRUE(frame.restartReady(s, 4300, 0));
}

TEST(OtaDisplay, ThrottleOnlyRepaintsChangedPercentOrIndeterminateBar) {
  Status s;
  Frame frame;
  EXPECT_FALSE(frame.due(s, 0, false, false));
  s.begin(Source::Manifest);
  EXPECT_TRUE(frame.due(s, 0, true, false));
  frame.shown(s, 0);
  s.progress(Source::Manifest, 0, 100);
  EXPECT_FALSE(frame.due(s, 249, false, false));
  EXPECT_TRUE(frame.due(s, 250, false, false));
  EXPECT_FALSE(frame.due(s, 499, false, true));
  EXPECT_TRUE(frame.due(s, 500, false, true));
  EXPECT_FALSE(frame.due(s, 60000, true, false));
  frame.shown(s, 500);
  EXPECT_FALSE(frame.due(s, 2000, false, false));
  s.progress(Source::Manifest, 1024, 0);
  EXPECT_TRUE(frame.due(s, 2000, false, false));
  frame.shown(s, 2000);
  EXPECT_TRUE(frame.due(s, 2250, false, false));
  s.finish(Source::Manifest);
  EXPECT_TRUE(frame.due(s, 2250, true, false));
  frame.shown(s, 2250);
  EXPECT_FALSE(frame.due(s, 5000, true, false));
}

TEST(OtaDisplay, WakesSleepingPanelAndLeavesEinkStatic) {
  struct Paper : MockDisplay {
    Paper() : MockDisplay(OLED) {}
    bool isEink() override { return true; }
    int wakes = 0;
    void turnOn() override { ++wakes; MockDisplay::turnOn(); }
  } paper;
  paper.turnOff();
  Status s;
  s.begin(Source::Manifest);
  render(paper, s, 0);
  EXPECT_TRUE(paper.isOn());
  EXPECT_EQ(paper.ops.back().text, "Preparing update");
  Frame frame;
  frame.shown(s, 200);
  s.progress(Source::Manifest, 10, 100);
  EXPECT_FALSE(frame.due(s, 4000, paper.isEink(), false));
  s.finish(Source::Manifest, Error::Bridge);
  EXPECT_TRUE(frame.due(s, 4100, paper.isEink(), false));
  render(paper, s, 4100);
  EXPECT_EQ(paper.ops.back().text, "MQTT busy");
  EXPECT_EQ(paper.wakes, 1);
}

TEST(OtaDisplay, FramesFitPhysicalPanels) {
  for (auto mode : {MockDisplay::OLED, MockDisplay::PORTRAIT, MockDisplay::LANDSCAPE}) {
    MockDisplay display(mode);
    Status s;
    s.begin(Source::Manifest);
    auto check = [&](const char* label) {
      render(display, s, 17000);
      for (const auto& op : display.ops) {
        EXPECT_GE(op.x, 0);
        EXPECT_GE(op.y, 0);
        EXPECT_GT(op.w, 0);
        EXPECT_GT(op.h, 0);
        EXPECT_LE(op.x + op.w, display.panelWidth());
        EXPECT_LE(op.y + op.h, display.panelHeight());
        EXPECT_FALSE(op.scale_fallback);
      }
      EXPECT_EQ(display.ops.back().text, label);
    };
    check("Preparing update");
    s.progress(Source::Manifest, 0, 100);
    check("0%");
    EXPECT_EQ(display.ops.size(), 4u);
    s.progress(Source::Manifest, 37, 100);
    check("37%");
    ASSERT_EQ(display.ops.size(), 5u);
    EXPECT_EQ(display.ops[2].kind, MockDisplay::Op::RECT);
    EXPECT_EQ(display.ops[3].kind, MockDisplay::Op::FILL);
    if (mode == MockDisplay::OLED) EXPECT_EQ(display.ops[3].w, 38);
    s.progress(Source::Manifest, 100, 100);
    check("100%");
    EXPECT_LT(display.ops[3].x + display.ops[3].w, display.ops[2].x + display.ops[2].w);
    s.progress(Source::Manifest, 812 * 1024, 0);
    check("812 KB");
    s.finish(Source::Manifest);
    check("Restarting...");
    s.begin(Source::Upload);
    s.finish(Source::Upload, Error::Upload);
    check("Upload error");
    EXPECT_EQ(display.ops[1].text, "OTA failed");
  }
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
