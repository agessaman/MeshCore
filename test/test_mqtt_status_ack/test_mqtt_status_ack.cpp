#include <gtest/gtest.h>
#include "helpers/MQTTStatusAck.h"

namespace {
std::string fields(MQTTStatusAck& ack, uint32_t now, bool enabled = true) {
  char buf[160] = {};
  ack.append(buf, sizeof(buf), now, enabled);
  return buf;
}

TEST(StatusAck, NormalAndEarlyCallbacksUseCallbackTime) {
  MQTTStatusAck ack;
  ack.begin(0);
  ack.finish(42, 0);
  ack.acknowledged(43, 1);
  EXPECT_EQ("", fields(ack, 1));
  ack.acknowledged(42, 10);
  EXPECT_EQ(", ack:42s", fields(ack, 42010));
  ack.begin(50000);
  ack.acknowledged(43, 50001);
  ack.finish(43, 51001);
  ack.tick(120001);
  EXPECT_EQ(", ack:70s", fields(ack, 120001));
  EXPECT_EQ("", fields(ack, 120001, false));
}

TEST(StatusAck, NoPhantomTimeoutOnFailureOrDisconnectDuringPublish) {
  MQTTStatusAck ack;
  ack.begin(0);
  ack.finish(-1, 0);
  ack.tick(65000);
  ack.begin(65000);
  ack.finish(0, 65000);
  ack.tick(125000);
  ack.begin(125001);
  ack.resetSession();
  ack.finish(7, 125002);
  ack.acknowledged(7, 126000);
  ack.tick(190000);
  EXPECT_EQ("", fields(ack, 190000));
}

TEST(StatusAck, CountOnceAcrossRolloverAndRetainCountAcrossSessions) {
  MQTTStatusAck ack;
  const uint32_t start = UINT32_MAX - 500;
  ack.begin(start);
  ack.finish(5, start);
  ack.begin(start + 1000);
  ack.finish(6, start + 1000);
  ack.tick(start + 59999);
  EXPECT_EQ("", fields(ack, start + 59999));
  ack.tick(start + 60000);
  ack.tick(start + 61000);
  EXPECT_EQ(", ato:1", fields(ack, start + 61000));
  ack.begin(70000);
  ack.finish(7, 70000);
  ack.acknowledged(7, 71000);
  EXPECT_EQ(", ack:1s, ato:1", fields(ack, 72000));
  ack.resetSession();
  EXPECT_EQ(", ato:1", fields(ack, 73000));
}

TEST(StatusAck, NeverTruncatesOptionalFieldsOrOverwritesPrefix) {
  MQTTStatusAck ack;
  ack.begin(0);
  ack.finish(8, 0);
  ack.tick(60000);
  ack.begin(61000);
  ack.finish(9, 61000);
  ack.acknowledged(9, 61000);
  for (size_t n = 1; n <= 159; ++n) {
    char buf[161];
    memset(buf, 'x', sizeof(buf));
    buf[n] = 0;
    ack.append(buf, 160, 103000, true);
    EXPECT_EQ('x', buf[160]);
    EXPECT_EQ(std::string(n, 'x'), std::string(buf, n));
    std::string suffix(buf + n);
    EXPECT_TRUE(suffix.empty() || suffix == ", ack:42s" || suffix == ", ato:1" ||
                suffix == ", ack:42s, ato:1");
    if (n <= 156) EXPECT_LE(strlen(buf) + 3, 159u);
    else EXPECT_TRUE(suffix.empty());
    if (n == 140) EXPECT_EQ(", ack:42s, ato:1", suffix);
    if (n == 147) EXPECT_EQ(", ack:42s", suffix);
    if (n == 149) EXPECT_EQ(", ato:1", suffix);
  }
}
} // namespace

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
