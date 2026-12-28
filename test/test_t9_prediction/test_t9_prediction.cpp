#include <gtest/gtest.h>

#include <string>

#include <helpers/ui/PredictiveEditor.h>

struct PredictionTest : ::testing::Test {
  PredictiveEditor ed;
  uint32_t now = 1000;
  void type(const char* keys) {
    for (; *keys; keys++) {
      ed.press(*keys, now);
      ed.poll(now + 50);
      ed.release(now + 60);
      now += 1000;
    }
  }
  // A space is a pause long enough to end the cycle.
  void multiTap(const char* keys) {
    for (; *keys; keys++, now += 100) {
      if (*keys == ' ') { now += 1000; continue; }
      ed.press(*keys, now);
      ed.release(now + 50);
    }
    now += 1000;
  }
  void hold(char key) {
    ed.press(key, now);
    ed.poll(now + MultiTap::HOLD_MILLIS);
    ed.release(now + 900);
    now += 2000;
  }
};

TEST_F(PredictionTest, SpellsASentence) {
  type("737328370470222506608430247");
  EXPECT_STREQ("Repeater is back on the air", ed.text());
}

TEST_F(PredictionTest, KeepsWordLengthWhileTyping) {
  const char* keys = "7373283";
  for (int i = 0; keys[i]; i++) {
    type(std::string(1, keys[i]).c_str());
    EXPECT_EQ(i + 1, ed.length()) << ed.text();
  }
  type("7");
  EXPECT_STREQ("Repeater", ed.text());
}

TEST_F(PredictionTest, UsesThePreviousWord) {
  type("46");
  EXPECT_STREQ("I'm", ed.text());
  ed.clear();
  type("8355063");
  EXPECT_STREQ("Tell me", ed.text());
  ed.clear();
  type("6630630843");
  EXPECT_STREQ("One of the", ed.text());
}

TEST_F(PredictionTest, StarTriesOtherWords) {
  type("4663");
  const std::string first = ed.text();
  type("*");
  EXPECT_NE(first, ed.text());
  for (int i = 1; i < ed.matches().count; i++) type("*");
  EXPECT_EQ(first, ed.text());
}

TEST_F(PredictionTest, BackspaceRemovesOneKeyThenResumesAWord) {
  type("4355");
  ed.backspace();
  EXPECT_EQ(3, ed.length());
  type("560");
  EXPECT_STREQ("Hello ", ed.text());
  ed.backspace();
  ed.backspace();
  type("6");
  EXPECT_STREQ("Hello", ed.text());
}

TEST_F(PredictionTest, HashChangesTheCaseOfTheWord) {
  type("843#");
  EXPECT_STREQ("THE", ed.text());
  type("#");
  EXPECT_STREQ("the", ed.text());
}

TEST_F(PredictionTest, HoldTypesADigitAndKeepsTheWord) {
  type("843");
  hold('5');
  hold('9');
  EXPECT_STREQ("The59", ed.text());
}

TEST_F(PredictionTest, HoldKeepsTheChosenWord) {
  type("4663*");
  const std::string chosen = ed.text();
  hold('5');
  EXPECT_EQ(chosen + "5", ed.text());
}

TEST_F(PredictionTest, HoldingARejectedKeyChangesNothing) {
  ed.setLimit(3);
  type("843");
  hold('5');
  EXPECT_STREQ("The", ed.text());
  ed.setLimit(160);
  ed.clear();
  type("843");
  ed.setLimit(3);
  hold('9');
  EXPECT_STREQ("The", ed.text());
}

TEST_F(PredictionTest, QuickPunctuationIsNotCycledAcrossAWord) {
  for (char key : std::string("2121")) {
    ed.press(key, now);
    ed.release(now + 50);
    now += 100;
  }
  EXPECT_STREQ("A.a.", ed.text());
}

TEST_F(PredictionTest, StarCompletesTheOnlyLongerWord) {
  type("232287");
  EXPECT_EQ(6, ed.length());
  type("*");
  EXPECT_STREQ("Because", ed.text());
  type("*");
  EXPECT_STREQ("Because", ed.text());
}

TEST_F(PredictionTest, SpacePunctuationAndFinishCompleteTheWord) {
  type("4663072335");
  EXPECT_STREQ("Home safel", ed.text());
  type("0");
  EXPECT_STREQ("Home safely ", ed.text());
  ed.clear();
  type("723351");
  EXPECT_STREQ("Safely.", ed.text());
  ed.clear();
  type("72335");
  ed.finish();
  EXPECT_STREQ("Safely", ed.text());
}

TEST_F(PredictionTest, TwoSpacesMakeAPeriodButAHeldZeroDoesNot) {
  type("46630723350");
  type("0");
  EXPECT_STREQ("Home safely. ", ed.text());
  type("28");
  EXPECT_STREQ("Home safely. At", ed.text());
  type("0");
  hold('0');
  hold('9');
  EXPECT_STREQ("Home safely. At 09", ed.text());
  type("0660");
  ed.backspace();
  type("2");
  ed.backspace();
  type("0");
  EXPECT_EQ(std::string::npos, std::string(ed.text()).find(". ", 14));
}

TEST_F(PredictionTest, SpellsOnFromAnAcceptedWord) {
  type("773342*");
  EXPECT_STREQ("Predict", ed.text());
  multiTap("444 888 33");
  EXPECT_FALSE(ed.isPredicting());
  EXPECT_STREQ("Predictive", ed.text());
  type("0");
  EXPECT_TRUE(ed.isPredicting());
  type("843");
  EXPECT_STREQ("Predictive the", ed.text());
  ed.clear();                                  // and it is known from now on
  type("773342*4");
  EXPECT_STREQ("Predicti", ed.text());
  type("*");
  EXPECT_STREQ("Predictive", ed.text());
}

TEST_F(PredictionTest, NoMatchKeepsTheLetters) {
  type("7733428");
  EXPECT_STREQ("Predict", ed.text());
  multiTap("999");
  EXPECT_STREQ("Predicty", ed.text());
  ed.backspace();
  EXPECT_STREQ("Predict", ed.text());
  type("0");
  EXPECT_STREQ("Predict ", ed.text());
  ed.clear();
  type("7733428");
  hold('9');
  EXPECT_STREQ("Predict9", ed.text());
  EXPECT_TRUE(ed.isPredicting());
}

TEST_F(PredictionTest, BackspaceTakesOneLetterOffAnAcceptedWord) {
  type("773342*");
  ed.backspace();
  EXPECT_STREQ("Predic", ed.text());
  type("8");
  EXPECT_STREQ("Predict", ed.text());
}

TEST_F(PredictionTest, SpellingInCapitals) {
  type("7733428##");
  type("7733428");
  ed.clear();
  type("7733428#");
  EXPECT_STREQ("PREDICT", ed.text());
  multiTap("444 888");
  EXPECT_STREQ("PREDICTIV", ed.text());
}

TEST_F(PredictionTest, OneKeyStaysALetter) {
  const char* const want[] = {"A", "D", "I", "J", "M", "P", "T", "W"};
  for (char key = '2'; key <= '9'; key++) {
    ed.clear();
    type(std::string(1, key).c_str());
    ed.finish();
    EXPECT_STREQ(want[key - '2'], ed.text());
  }
  ed.clear();
  type("##8*");                                // the key's other letters come next, then words
  EXPECT_STREQ("u", ed.text());
  type("**");
  EXPECT_STREQ("the", ed.text());
  type("0");
  EXPECT_STREQ("the ", ed.text());
}

TEST_F(PredictionTest, BotCommands) {
  type("##68");
  ed.finish();
  EXPECT_STREQ("mt", ed.text());
  ed.clear();
  type("##99");
  ed.finish();
  EXPECT_STREQ("wx", ed.text());
}

TEST_F(PredictionTest, UnfinishedWordStaysWithoutRoomOrWhenTheCursorMoves) {
  ed.setLimit(5);
  type("72335");
  ed.finish();
  EXPECT_STREQ("Safel", ed.text());
  ed.setLimit(160);
  ed.clear();
  type("72335");
  ed.moveCursor(1);
  type("0");
  EXPECT_STREQ("Safel ", ed.text());
}

TEST_F(PredictionTest, ChoicesMoveBothWays) {
  type("4663");
  const std::string first = ed.text();
  ed.choose(1);
  const std::string second = ed.text();
  EXPECT_NE(first, second);
  ed.choose(1);
  ed.choose(-1);
  EXPECT_EQ(second, ed.text());
  ed.choose(-1);
  EXPECT_EQ(first, ed.text());
  ed.choose(-1);
  EXPECT_EQ(ed.matches().count - 1, ed.choice());
  type("0");
  EXPECT_FALSE(ed.hasWord());
}

TEST_F(PredictionTest, UnknownWordIsLearnedFromMultiTap) {
  hold('#');
  EXPECT_FALSE(ed.isPredicting());
  type("99599");
  type("0");
  hold('#');
  EXPECT_TRUE(ed.isPredicting());
  EXPECT_STREQ("Wwjww ", ed.text());
  type("99599");
  EXPECT_STREQ("Wwjww wwjww", ed.text());
}

TEST_F(PredictionTest, PunctuationEndsTheWord) {
  type("6610");
  EXPECT_STREQ("No. ", ed.text());
  EXPECT_FALSE(ed.hasWord());
  EXPECT_EQ(TextEditor::Case::Once, ed.letterCase());
}

TEST_F(PredictionTest, NeverExceedsTheLimit) {
  ed.setLimit(10);
  const char* keys = "43556043556*999*22*0123456789*2345678923456789*";
  for (int i = 0; i < 20; i++) {
    type(keys);
    hold('2' + i % 8);
    ASSERT_LE(ed.length(), 10);
    ASSERT_EQ(ed.length(), strlen(ed.text()));
    if (i % 3 == 0) ed.moveCursor(-1);
    if (i % 4 == 0) ed.backspace();
  }
}

TEST(T9Dictionary, EveryWordCanBeFound) {
  T9Dictionary dictionary;
  T9Dictionary::Matches found;
  int words = 0, reachable = 0;
  for (const char* group : T9_WORDS) {
    for (const char *word = group, *end; *word; word = end + 1) {
      end = strchr(word, ' ');
      ASSERT_LT(end - word, T9Dictionary::MAX_WORD);
      std::string keys;
      for (const char* p = word; p < end; p++) if (T9Dictionary::keyFor(*p)) keys += T9Dictionary::keyFor(*p);
      dictionary.find(keys.c_str(), "", found);
      words++;
      for (int i = 0; i < found.exact; i++) reachable += std::string(word, end) == found.words[i];
    }
  }
  EXPECT_EQ(8000, words);
  EXPECT_EQ(words, reachable);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
