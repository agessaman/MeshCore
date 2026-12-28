#include <gtest/gtest.h>
#include <Arduino.h>
#include <deque>
#include <string>
#include <vector>

#define LOW 0
#define HIGH 1
#define INPUT_PULLUP 2
#define OUTPUT 1
static int pins[32];
static void pinMode(int, int) {}
static void digitalWrite(int pin, int value) { pins[pin] = value; }
static int digitalRead(int pin) { return pins[pin]; }

#include <helpers/ui/MultiTap.h>
#include <helpers/ui/TCA8418Keypad.h>
#include <helpers/ui/TextEditor.h>

static const int INT_PIN = 20, RESET_PIN = 19;

struct FakeChip : TwoWire {
  uint8_t regs[64] = {};
  std::deque<uint8_t> fifo;
  std::vector<uint8_t> sent;
  bool online = true;
  void beginTransmission(uint8_t) override { sent.clear(); }
  size_t write(uint8_t v) override { sent.push_back(v); return 1; }
  uint8_t endTransmission() override {
    if (!online) return 2;
    if (sent.size() == 2 && sent[0] == 0x02) regs[0x02] &= ~sent[1];  // write 1 to clear
    else if (sent.size() == 2) regs[sent[0]] = sent[1];
    updateInterrupt();
    return 0;
  }
  uint8_t requestFrom(uint8_t, uint8_t) override { return online ? 1 : 0; }
  void updateInterrupt() { pins[INT_PIN] = regs[0x02] ? LOW : HIGH; }
  void key(uint8_t code) {
    if (fifo.size() < 10) fifo.push_back(code);
    else regs[0x02] |= 0x08;
    regs[0x02] |= 0x01;
    updateInterrupt();
  }
  int read() override {
    if (sent[0] != 0x04) return regs[sent[0]];
    if (fifo.empty()) return 0;
    uint8_t v = fifo.front();
    fifo.pop_front();
    return v;
  }
};

struct KeypadTest : ::testing::Test {
  FakeChip chip;
  TCA8418Keypad keypad{5, 3, INT_PIN, RESET_PIN};
  std::vector<TCA8418Keypad::Event> events;
  void SetUp() override {
    g_mock_millis = 0;
    pins[INT_PIN] = HIGH;
    keypad.begin(chip);
  }
  void run(uint32_t ms) {
    TCA8418Keypad::Event e;
    for (uint32_t i = 0; i < ms; i++, g_mock_millis++)
      if (keypad.poll(e)) events.push_back(e);
  }
};

TEST_F(KeypadTest, ConfiguresMatrixAndDecodesKeysWithoutInterrupt) {
  run(50);
  ASSERT_TRUE(keypad.isReady());
  EXPECT_EQ(0x1F, chip.regs[0x1D]);
  EXPECT_EQ(0x07, chip.regs[0x1E]);
  chip.fifo = {0x80 | 1, 1, 0x80 | 42};
  run(50);
  ASSERT_EQ(3u, events.size());
  EXPECT_TRUE(events[0].pressed);
  EXPECT_FALSE(events[1].pressed);
  EXPECT_EQ(4, events[2].row);
  EXPECT_EQ(1, events[2].col);
}

TEST_F(KeypadTest, InterruptIsServedAtOnceAndCleared) {
  run(50);
  chip.key(0x80 | 1);
  run(1);
  EXPECT_EQ(1u, events.size());
  run(2);
  EXPECT_EQ(HIGH, pins[INT_PIN]);
}

TEST_F(KeypadTest, OverflowDropsTheHeldKey) {
  run(50);
  const uint8_t generation = keypad.generation();
  for (int i = 0; i < 10; i++) chip.key(i % 2 ? 1 : 0x80 | 1);
  run(50);
  EXPECT_EQ(generation, keypad.generation());
  for (int i = 0; i < 12; i++) chip.key(i % 2 ? 1 : 0x80 | 1);
  run(50);
  EXPECT_NE(generation, keypad.generation());
  EXPECT_TRUE(keypad.isReady());
}

TEST_F(KeypadTest, IgnoresKeysOutsideTheMatrixButKeepsDraining) {
  run(50);
  chip.fifo = {0x80 | 9, 0x80 | 97, 0x80 | 2};
  run(50);
  ASSERT_EQ(1u, events.size());
  EXPECT_EQ(1, events[0].col);
}

TEST_F(KeypadTest, RetriesUntilTheChipAnswers) {
  chip.online = false;
  run(3000);
  EXPECT_FALSE(keypad.isReady());
  chip.online = true;
  run(1100);
  EXPECT_TRUE(keypad.isReady());
}

TEST_F(KeypadTest, RecoversAfterAnI2CError) {
  run(50);
  const uint8_t generation = keypad.generation();
  chip.online = false;
  run(50);
  EXPECT_FALSE(keypad.isReady());
  EXPECT_NE(generation, keypad.generation());
  chip.online = true;
  run(1100);
  chip.fifo = {0x80 | 1};
  run(50);
  EXPECT_EQ(1u, events.size());
}

TEST_F(KeypadTest, ReconfiguresAChipThatLostPower) {
  run(50);
  chip.regs[0x1D] = 0;
  run(2100);
  EXPECT_TRUE(keypad.isReady());
  EXPECT_EQ(0x1F, chip.regs[0x1D]);
}

struct Typist {
  MultiTap tap;
  std::string text;
  void apply(MultiTap::Edit e) {
    if (!e.c) return;
    if (e.replace) text.pop_back();
    text += e.c;
  }
  void hit(char key, uint32_t at) {
    apply(tap.press(key, at));
    tap.release(at + 50);
  }
};

TEST(MultiTap, CyclesReplacesAndWraps) {
  Typist t;
  for (int i = 0; i < 4; i++) t.hit('2', 100 + i * 200);
  EXPECT_EQ("2", t.text);
  t.hit('2', 900);
  EXPECT_EQ("a", t.text);
}

TEST(MultiTap, PauseOrAnotherKeyStartsANewLetter) {
  Typist t;
  t.hit('2', 100);
  t.hit('2', 150 + MultiTap::CYCLE_MILLIS);
  t.hit('3', 1100);
  EXPECT_EQ("aad", t.text);
}

TEST(MultiTap, ResetEndsTheCycle) {
  Typist t;
  t.hit('2', 100);
  t.tap.reset();
  t.hit('2', 200);
  EXPECT_EQ("aa", t.text);
}

TEST(MultiTap, HoldTypesTheDigitOnce) {
  Typist t;
  t.apply(t.tap.press('7', 100));
  t.apply(t.tap.poll(100 + MultiTap::HOLD_MILLIS));
  t.apply(t.tap.poll(3000));
  EXPECT_EQ("7", t.text);
}

TEST(MultiTap, SurvivesMillisRollover) {
  Typist t;
  t.hit('2', 0xFFFFFFF0u);
  t.hit('2', 100);
  EXPECT_EQ("b", t.text);
}

struct EditorTest : ::testing::Test {
  TextEditor ed;
  uint32_t now = 1000;
  // A space in 'keys' is a pause long enough to end the cycle.
  void type(const char* keys) {
    for (; *keys; keys++) {
      if (*keys == ' ') {
        now += 2000;
        continue;
      }
      ed.press(*keys, now);
      ed.release(now + 40);
      now += 100;
    }
  }
};

TEST_F(EditorTest, CapitalizesSentences) {
  type("44 444 1 0 666 55");
  EXPECT_STREQ("Hi. Ok", ed.text());
}

TEST_F(EditorTest, HashCyclesCaseAndCapsStay) {
  type("2 2 #2 2 ##2 2");
  EXPECT_STREQ("AaAaAA", ed.text());
  type("#2");
  EXPECT_STREQ("AaAaAAa", ed.text());
}

TEST_F(EditorTest, CyclingKeepsTheCapital) {
  type("222");
  EXPECT_STREQ("C", ed.text());
}

TEST_F(EditorTest, TwoSpacesMakeAPeriod) {
  type("44 444 00 2");
  EXPECT_STREQ("Hi. A", ed.text());
  type(" 0 0 0 1 0 0");
  EXPECT_STREQ("Hi. A.  .  ", ed.text());
}

TEST_F(EditorTest, SpaceThenHeldZeroIsNotAPeriod) {
  type("2 8 0");
  ed.press('0', now);
  ed.poll(now + MultiTap::HOLD_MILLIS);
  ed.release(now + 900);
  EXPECT_STREQ("At 0", ed.text());
  now += 2000;
  type("0");
  EXPECT_STREQ("At 0 ", ed.text());
}

TEST_F(EditorTest, SpacesTypedApartStay) {
  type("2 0 3");
  ed.backspace();
  type("0");
  EXPECT_STREQ("A  ", ed.text());
}

TEST_F(EditorTest, PeriodNeedsRoom) {
  ed.setLimit(2);
  type("2 0");
  EXPECT_FALSE(ed.press('0', now));
  EXPECT_STREQ("A ", ed.text());
}

TEST_F(EditorTest, EditsAtTheCursor) {
  type("2 3 4");
  ed.moveCursor(-1);
  ed.moveCursor(-1);
  type("9");
  EXPECT_STREQ("Awdg", ed.text());
  ed.backspace();
  ed.backspace();
  EXPECT_STREQ("dg", ed.text());
  ed.backspace();
  EXPECT_STREQ("dg", ed.text());
}

TEST_F(EditorTest, HoldTypesDigitInPlace) {
  ed.press('5', now);
  ed.poll(now + MultiTap::HOLD_MILLIS);
  EXPECT_STREQ("5", ed.text());
}

TEST_F(EditorTest, StopsAtTheLimitWithoutTouchingText) {
  ed.setLimit(2);
  type("2 3");
  EXPECT_FALSE(ed.press('4', now + 2000));
  ed.poll(now + 5000);
  ed.press('4', now + 5100);
  EXPECT_STREQ("Ad", ed.text());
  EXPECT_EQ(0, ed.remaining());
}

TEST_F(EditorTest, WrapsAtSpaces) {
  const char* text = "hello big world";
  EXPECT_EQ(10, TextEditor::lineEnd(text, 15, 0, 11));
  EXPECT_EQ(15, TextEditor::lineEnd(text, 15, 10, 11));
  EXPECT_EQ(4, TextEditor::lineEnd("abcdefgh", 8, 0, 4));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
