#include <gtest/gtest.h>
#include <mishmesh/applets/KeypadApplet.h>
#include <mishmesh/core/AppletHost.h>
#include <mishmesh/core/Canvas.h>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include "FakeDisplayDriver.h"
using namespace mishmesh;

namespace {

// Keeps the pixels, and with T9_SHOTS=<dir> saves them as PBM files.
struct PixelDisplay : FakeDisplayDriver {
  uint8_t px[64][128] = {};
  void startFrame(ColorVal bkg = UIColor::window_bkg) override {
    FakeDisplayDriver::startFrame(bkg);
    memset(px, 0, sizeof(px));
  }
  void fillRect(int x, int y, int w, int h) override {
    for (int j = y; j < y + h; j++)
      for (int i = x; i < x + w; i++) {
        EXPECT_TRUE(i >= 0 && i < 128 && j >= 0 && j < 64);
        if (i >= 0 && i < 128 && j >= 0 && j < 64) px[j][i] = lastColor != UIColor::window_bkg;
      }
  }
  int lit(int y0, int y1) const {
    int n = 0;
    for (int y = y0; y < y1; y++) for (int x = 0; x < 128; x++) n += px[y][x];
    return n;
  }
  void shot(const char* name) const {
    const char* dir = getenv("T9_SHOTS");
    if (!dir) return;
    FILE* f = fopen((std::string(dir) + "/" + name + ".pbm").c_str(), "w");
    if (!f) return;
    fprintf(f, "P1\n128 64\n");
    for (auto& row : px) for (uint8_t p : row) fprintf(f, "%d ", !p);
    fclose(f);
  }
};

struct KeyQueue : InputSource {
  std::vector<InputReport> q;
  bool poll(InputReport& out) override {
    if (q.empty()) return false;
    out = q.front();
    q.erase(q.begin());
    return true;
  }
  void key(char c, bool released = false, bool repeat = false) {
    InputReport r;
    r.ch = c; r.released = released; r.repeat = repeat;
    q.push_back(r);
  }
  void event(InputEvent ev) { InputReport r; r.event = ev; q.push_back(r); }
};

// A screen underneath, that records what reaches it.
struct Base : Applet {
  std::vector<InputEvent> seen;
  bool overlay = false, locked = false;
  Base() : Applet("Base") {}
  int onRender(Canvas&) override { return 1000; }
  bool onInput(InputEvent ev) override { seen.push_back(ev); return true; }
  bool isOverlay() const override { return overlay; }
  bool locksDevice() const override { return locked; }
};

struct T9 : ::testing::Test {
  PixelDisplay d;
  AppletContext ctx;
  Base base;
  KeypadApplet k;
  KeyQueue keys;
  AppletHost host{&d, ctx};
  uint32_t now = 1000;
  char dst[KeypadApplet::KP_MAX + 1] = {0};
  std::string sent;

  void SetUp() override {
    host.setRoot(&base);
    host.addSource(&keys);
    k.setPhoneKeys(true);
  }
  static void onDone(void* self, const char* text) { ((T9*)self)->sent = text; }
  void open(const char* text = "", bool prose = true) {
    strcpy(dst, text);
    k.configure(dst, KeypadApplet::KP_MAX, "Message", &T9::onDone, this);
    k.setProse(prose);
    host.push(&k);
  }
  void step(uint32_t ms = 100) { now += ms; host.loop(now); }
  void type(const char* s, uint32_t gap = 1000) {
    for (; *s; s++) { keys.key(*s); step(40); keys.key(*s, true); step(10); step(gap); }
  }
  void send(InputEvent ev) { keys.event(ev); step(); }
};

}  // namespace

TEST_F(T9, PredictsAndSendsOnSelect) {
  open();
  EXPECT_TRUE(k.typing());
  type("7373283706608430743430470");
  d.shot("mish_type");
  type("4663");
  d.shot("mish_words");
  EXPECT_GT(d.lit(53, 64), 100);
  const std::string text = k.text();
  type("*");
  EXPECT_NE(text, k.text());
  d.shot("mish_next");
  const std::string chosen = k.text();
  send(InputEvent::Select);
  EXPECT_EQ(chosen, sent);
  EXPECT_EQ(1, host.depthForTest());
}

TEST_F(T9, UpAndDownPickWordsAndSelectCompletes) {
  open();
  type("4663");
  const std::string first = k.text();
  send(InputEvent::NavDown);
  EXPECT_NE(first, k.text());
  send(InputEvent::NavUp);
  EXPECT_EQ(first, k.text());
  type("072335");
  send(InputEvent::Select);
  EXPECT_EQ(first + " safely", sent);
}

TEST_F(T9, LongMessageScrollsWithTheCursor) {
  open();
  for (int i = 0; i < 60; i++) type("8430", 900);
  EXPECT_EQ(160, k.length());
  d.shot("mish_full");
  EXPECT_STREQ("Text full", host.toastForTest());
  for (int i = 0; i < 20; i++) send(InputEvent::NavUp);
  EXPECT_EQ(0, k.cursor());
  step(2000);
  d.shot("mish_top");
  send(InputEvent::NavDown);
  EXPECT_GT(k.cursor(), 10);
  for (int i = 0; i < 20; i++) send(InputEvent::NavDown);
  EXPECT_EQ(k.length(), k.cursor());
}

TEST_F(T9, DeleteAndCursorKeepWholeCharacters) {
  open("a\xC3\xA9\xF0\x9F\x98\x80");
  keys.key('\b'); step();
  EXPECT_STREQ("a\xC3\xA9", k.text());
  send(InputEvent::NavLeft);
  EXPECT_EQ(1, k.cursor());
  send(InputEvent::NavRight);
  EXPECT_EQ(3, k.cursor());
  keys.key('\b'); step();
  EXPECT_STREQ("a", k.text());
}

TEST_F(T9, HoldOpensTheGridAndAKeyReturns) {
  open();
  type("4663");
  const std::string word = k.text();
  send(InputEvent::SelectLong);
  EXPECT_FALSE(k.typing());
  EXPECT_EQ(word, k.text());
  d.shot("mish_grid");
  send(InputEvent::Back);
  EXPECT_TRUE(k.typing());
  send(InputEvent::SelectLong);
  type("0");
  EXPECT_TRUE(k.typing());
  EXPECT_EQ(word + " ", k.text());
}

TEST_F(T9, NamesAndPasswordsAreMultiTapAndNotLearned) {
  open("", false);
  type("9");
  EXPECT_STREQ("w", k.text());   // no capital
  type("9999", 100); step(1000);
  type("99", 100); step(1000);
  EXPECT_STREQ("wzx", k.text());
  send(InputEvent::Select);
  EXPECT_EQ("wzx", sent);
  open();
  type("999");
  EXPECT_STRNE("Wzx", k.text());
  EXPECT_STRNE("wzx", k.text());
}

TEST_F(T9, TwoSpacesMakeAPeriodInMessagesOnly) {
  open();
  type("466300");
  const std::string text = k.text();
  EXPECT_EQ(". ", text.substr(text.size() - 2));
  host.pop();
  open("", false);
  type("200");
  EXPECT_STREQ("a  ", k.text());
}

TEST_F(T9, SpellsOnWhenNoWordFits) {
  open();
  type("773342*");
  type("444", 100);
  EXPECT_STREQ("Predicti", k.text());
  d.shot("mish_spell");
}

TEST_F(T9, HoldingAKeyTypesItsDigit) {
  open("", false);
  keys.key('7'); step(40);
  step(400); step(400);
  EXPECT_STREQ("7", k.text());
  keys.key('7', true); step();
  EXPECT_STREQ("7", k.text());
}

TEST_F(T9, NumbersGoStraightIn) {
  strcpy(dst, "");
  k.configureNumeric(dst, 16, "Frequency", &T9::onDone, this);
  host.push(&k);
  type("910*525", 50);
  EXPECT_STREQ("910.525", k.text());
  keys.key('\b'); step();
  EXPECT_STREQ("910.52", k.text());
}

TEST_F(T9, HexKeepsTheGridAndTakesDigits) {
  k.configureHex(dst, 32, "Key");
  host.push(&k);
  type("8*0#", 50);
  EXPECT_STREQ("80", k.text());
  EXPECT_FALSE(k.typing());
}

TEST_F(T9, BackAsksBeforeDroppingText) {
  open();
  type("4663");
  send(InputEvent::Back);
  EXPECT_EQ(2, host.depthForTest());
  d.shot("mish_discard");
  send(InputEvent::Back);
  EXPECT_EQ(2, host.depthForTest());
  EXPECT_TRUE(k.typing());
}

TEST_F(T9, KeysNavigateOtherScreens) {
  type("28465");
  const std::vector<InputEvent> want = {InputEvent::NavUp, InputEvent::NavDown, InputEvent::NavLeft,
                                        InputEvent::NavRight, InputEvent::Select};
  EXPECT_EQ(want, base.seen);
  base.seen.clear();
  keys.key('\b', false, true); step();          // held delete does not go back
  EXPECT_TRUE(base.seen.empty());
  base.overlay = true;
  type("5");
  base.overlay = false; base.locked = true;
  type("5");
  EXPECT_TRUE(base.seen.empty());
}

TEST_F(T9, AKeyOnlyWakesASleepingPanel) {
  open();
  d.on = false;
  keys.key('4', true); step();
  EXPECT_FALSE(d.on);
  keys.key('4'); step();
  EXPECT_TRUE(d.on);
  EXPECT_STREQ("", k.text());
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
