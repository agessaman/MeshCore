#include "MockDisplay.h"
#include "helpers/DisplayRotationCLI.h"
#include <gtest/gtest.h>

namespace {
class RotatingDisplay : public MockDisplay {
  uint8_t mask;
public:
  int refreshes = 0;
  uint8_t shown = 0xff;
  explicit RotatingDisplay(uint8_t mask) : MockDisplay(LANDSCAPE), mask(mask) {}
  uint8_t supportedQuarterTurns() const override { return mask; }
  bool setQuarterTurns(uint8_t q) override {
    EXPECT_TRUE(mask & (1 << q));
    shown = q;
    setLogicalSize(q & 1 ? 64 : 128, q & 1 ? 128 : 64);
    return true;
  }
  void forceFullRefresh() override { ++refreshes; }
};

TEST(ObserverRotation, AppliesOncePerChangeWithDriverGeometry) {
  for (uint8_t mask : {0x05, 0x0f}) {
    RotatingDisplay display(mask);
    DisplayRotation::State state;
    for (uint8_t q = 0; q < 4; ++q) {
      uint8_t applied;
      ASSERT_TRUE(state.apply(display, q, applied));
      EXPECT_EQ(mask == 5 ? q & 2 : q, applied);
      EXPECT_EQ(applied, display.shown);
      EXPECT_EQ(applied & 1 ? 64 : 128, display.width());
      EXPECT_EQ(applied & 1 ? 128 : 64, display.height());
      EXPECT_FALSE(state.apply(display, q, applied));
      EXPECT_EQ(q + 1, display.refreshes);
    }
  }
}

TEST(ObserverRotation, FixedDisplayStaysAtBuildOrientation) {
  MockDisplay display(MockDisplay::PORTRAIT);
  DisplayRotation::State state;
  uint8_t applied;
  ASSERT_TRUE(state.apply(display, 3, applied));
  EXPECT_EQ(0, applied);
}

using namespace DisplayRotationCLI;
TEST(ObserverRotationCLI, FlipChangesOnlyBitOne) {
  char reply[128];
  uint8_t q = 0;
  for (int i = 0; i < 4; ++i) {
    std::string cmd = "display.rotate " + std::to_string(i);
    ASSERT_EQ(Result::Changed, parse(cmd.c_str(), q, reply));
    ASSERT_TRUE(get("display.rotate", q, reply));
    EXPECT_EQ("> " + std::to_string(i), reply);
    ASSERT_TRUE(get("display.flip", q, reply));
    EXPECT_STREQ(i & 2 ? "> on" : "> off", reply);
    for (auto on : {"display.flip on", "display.flip 1"}) {
      ASSERT_EQ(Result::Changed, parse(on, q, reply));
      EXPECT_EQ(i | 2, q);
    }
    for (auto off : {"display.flip off", "display.flip 0"}) {
      ASSERT_EQ(Result::Changed, parse(off, q, reply));
      EXPECT_EQ(i & 1, q);
    }
  }
}

TEST(ObserverRotationCLI, InvalidValuesLeavePreferenceAlone) {
  char reply[128];
  uint8_t q = 3;
  for (auto cmd : {"display.rotate", "display.rotate ", "display.rotate -1", "display.rotate 4",
                   "display.rotate 10", "display.rotate 2x", "display.flip", "display.flip 2"}) {
    EXPECT_EQ(Result::Invalid, parse(cmd, q, reply));
    EXPECT_EQ(0, strncmp(reply, "Error: display.", 15));
    EXPECT_EQ(3, q);
  }
  EXPECT_EQ(Result::Unhandled, parse("display.timeout 3", q, reply));
  EXPECT_FALSE(get("display.flipx", q, reply));
}

TEST(ObserverRotationCLI, ReportsEffectiveRotation) {
  char reply[128];
  saved(1, 5, reply);
  EXPECT_STREQ("OK - saved rotation 90 (unsupported rotation; showing 0)", reply);
  saved(3, 5, reply);
  EXPECT_STREQ("OK - saved rotation 270 (unsupported rotation; showing 180)", reply);
  saved(3, 15, reply);
  EXPECT_STREQ("OK - display rotated 270", reply);
  saved(2, 1, reply);
  EXPECT_STREQ("OK - saved rotation 180 (fixed orientation; showing 0)", reply);
  saved(2, 0, reply);
  EXPECT_STREQ("OK - saved rotation 180 (no observer display)", reply);
}
}
