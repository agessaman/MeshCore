#include <gtest/gtest.h>

#include "helpers/CliAwaitPolicy.h"
#include "helpers/NtpDiagPolicy.h"

TEST(CliAwaitPolicy, PingStartIsHeldUntilTheResult) {
  using namespace CliAwaitPolicy;
  EXPECT_STREQ(pollCommand("ping", "> ping #1 started (gw 192.168.1.1)"), "get link.ping");
  EXPECT_EQ(pollCommand("ping 1.1.1.1", "> ping #2 running"), nullptr);
  EXPECT_TRUE(stillRunning("get link.ping", "> ping #2 running (1/3)"));
  EXPECT_FALSE(stillRunning("get link.ping", "> ping #2 3s ago 1.1.1.1: 3/3 replies, avg 9ms"));
}

TEST(CliAwaitPolicy, FinalOrRefusedRepliesAreNotHeld) {
  using namespace CliAwaitPolicy;
  EXPECT_EQ(pollCommand("ping", "> ping: link down"), nullptr);
  EXPECT_EQ(pollCommand("ping pool.ntp.org", "> ping: use gw or an IPv4 address"), nullptr);
  EXPECT_EQ(pollCommand("pingx", "> ping #1 started (gw 1.2.3.4)"), nullptr);
  EXPECT_EQ(pollCommand("get link.ping", "> ping #1 running (0/3)"), nullptr);
  EXPECT_EQ(pollCommand("ota check", "[3s ago] up to date"), nullptr);
  EXPECT_EQ(pollCommand("ota check", "ERR: wifi not connected"), nullptr);
}

TEST(CliAwaitPolicy, OtaCheckIsHeldUntilTheResult) {
  using namespace CliAwaitPolicy;
  EXPECT_STREQ(pollCommand("ota check", "OTA check started; result follows"), "ota check");
  EXPECT_STREQ(pollCommand("ota check", "OTA check running; read again in a few seconds"),
               "ota check");
  EXPECT_TRUE(stillRunning("ota check", "OTA check running; result follows"));
  EXPECT_FALSE(stillRunning("ota check", "[0s ago] update available: a -> b (1 behind)"));
}

TEST(CliAwaitPolicy, CompanionPrefixIsSkippedForMatching) {
  EXPECT_EQ(CliAwaitPolicy::prefixLen("ab|ota check"), 3u);
  EXPECT_EQ(CliAwaitPolicy::prefixLen("ota check"), 0u);
  EXPECT_EQ(CliAwaitPolicy::prefixLen("  ab|ota check"), 3u);
  EXPECT_STREQ(CliAwaitPolicy::pollCommand("ab|ota check", "ab|OTA check started; read again in a few seconds"),
               "ota check");
  EXPECT_STREQ(CliAwaitPolicy::pollCommand("x1|ping", "x1|> ping #3 started (gw 10.0.0.1)"),
               "get link.ping");
  EXPECT_EQ(CliAwaitPolicy::pollCommand("ab|ver", "ab|v1.19"), nullptr);
}

TEST(CliAwaitPolicy, PollPacingAndDeadlineAreWrapSafe) {
  using namespace CliAwaitPolicy;
  EXPECT_FALSE(pollDue(1000, 600));
  EXPECT_TRUE(pollDue(1100, 600));
  EXPECT_FALSE(pollDue(200, 0xFFFFFF00u));
  EXPECT_TRUE(pollDue(400, 0xFFFFFF00u));
  EXPECT_FALSE(expired(19999, 0));
  EXPECT_TRUE(expired(20000, 0));
  EXPECT_TRUE(expired(19000, 0xFFFFF000u - 1000));
}

TEST(CliAwaitPolicy, NtpDiagWaitsForARunningProbe) {
  using namespace CliAwaitPolicy;
  EXPECT_STREQ(pollCommand("get mqtt.ntp.diag", "> NTP diag: probe #3 started; result follows"),
               "get mqtt.ntp.diag");
  // The compact LoRa reply, exactly as NtpDiagPolicy::formatReply builds it.
  NtpDiagPolicy::NtpDiagResult rows[1] = {};
  strcpy(rows[0].server, "pool.ntp.org");
  rows[0].ok = true;
  char compact[160];
  NtpDiagPolicy::formatReply(compact, sizeof(compact), true, false, "#2 5m ago", "probe #3 started", rows, 1);
  EXPECT_STREQ(pollCommand("get mqtt.ntp.diag", compact), "get mqtt.ntp.diag");
  NtpDiagPolicy::formatReply(compact, sizeof(compact), true, false, "#3 2s ago", "", rows, 1);
  EXPECT_EQ(pollCommand("get mqtt.ntp.diag", compact), nullptr);
  EXPECT_EQ(pollCommand("get mqtt.ntp.diag", "> NTP diag #3 2s ago: 5/5 OK (see console)"), nullptr);
  EXPECT_FALSE(expired(44999, 0, "get mqtt.ntp.diag"));
  EXPECT_TRUE(expired(45000, 0, "get mqtt.ntp.diag"));
  EXPECT_TRUE(expired(20000, 0, "get link.ping"));
  EXPECT_TRUE(stillRunning("get mqtt.ntp.diag", "> NTP diag: probe #3 running (4s); result follows"));
  EXPECT_FALSE(stillRunning("get mqtt.ntp.diag", "> NTP diag #3 0s ago: 5/5 OK (see console)"));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
