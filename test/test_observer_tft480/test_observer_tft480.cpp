#include <gtest/gtest.h>
#include <helpers/ui/observer-tft480/Canvas.h>
#include <vector>
#include <string>

using namespace tft480;

struct Bounds : Canvas {
  struct Label { int x, y, w, h; std::string value; };
  std::vector<Label> labels;

  void box(int x, int y, int w, int h, Color, int) override {
    EXPECT_GE(x, 0);
    EXPECT_GE(y, 0);
    EXPECT_LE(x+w, 480);
    EXPECT_LE(y+h, 320);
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
    EXPECT_GE(x, 7);
    EXPECT_LE(x+w, 473) << value;
    EXPECT_GE(y, 5);
    EXPECT_LE(y+h, y < 46 ? 45 : y < 256 ? 251 : 310);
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

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
