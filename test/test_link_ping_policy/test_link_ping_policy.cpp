#include <gtest/gtest.h>

#include <string>

#include "helpers/LinkPingPolicy.h"

namespace {

using namespace LinkPingPolicy;

constexpr uint8_t kAddress[4] = {192, 168, 3, 1};

TEST(LinkPingPolicy, ParsesGatewayAliases) {
  for (const char* input : {"", "gw", "GW", " Gw", "   "}) {
    EXPECT_EQ(parseTarget(input).kind, TargetKind::Gateway) << input;
  }
}

TEST(LinkPingPolicy, ParsesFourDecimalOctets) {
  const Target target = parseTarget("192.168.3.1");
  ASSERT_EQ(target.kind, TargetKind::IPv4);
  EXPECT_EQ(memcmp(target.octets, kAddress, sizeof(kAddress)), 0);
  EXPECT_EQ(parseTarget("255.255.255.255").kind, TargetKind::IPv4);
}

TEST(LinkPingPolicy, SendsOtherTokensToHostnameResolution) {
  for (const char* input : {"example.org", "1.2.3", "256.0.0.1", "1.2.3.4.5", "1..3.4",
                            "1.2.3.4junk", "1.2.3.", "g", "gww"}) {
    const Target target = parseTarget(input);
    ASSERT_EQ(target.kind, TargetKind::Hostname) << input;
    EXPECT_STREQ(target.name, input);
  }
}

TEST(LinkPingPolicy, FormatsEmptyAndErrorReplies) {
  char reply[160];
  formatStatus(reply, sizeof(reply), Snapshot{}, 0);
  EXPECT_STREQ(reply, "> ping: none yet");
  formatError(reply, sizeof(reply), "DNS failed");
  EXPECT_STREQ(reply, "> ping: DNS failed");
  formatError(reply, sizeof(reply), "link down");
  EXPECT_STREQ(reply, "> ping: link down");
  formatError(reply, sizeof(reply), "no gateway");
  EXPECT_STREQ(reply, "> ping: no gateway");
  formatError(reply, sizeof(reply), "start failed");
  EXPECT_STREQ(reply, "> ping: start failed");
}

TEST(LinkPingPolicy, FormatsStartedReplies) {
  char reply[160];
  Snapshot snapshot{};
  snapshot.id = 3;
  formatTarget(snapshot, parseTarget("gw"), kAddress);
  formatStarted(reply, sizeof(reply), snapshot);
  EXPECT_STREQ(reply, "> ping #3 started (gw 192.168.3.1)");

  const Target target = parseTarget("1.1.1.1");
  formatTarget(snapshot, target, target.octets);
  formatStarted(reply, sizeof(reply), snapshot);
  EXPECT_STREQ(reply, "> ping #3 started (1.1.1.1)");
}

TEST(LinkPingPolicy, FormatsRunningReplies) {
  char reply[160];
  Snapshot snapshot{};
  snapshot.id = 4;
  snapshot.running = true;
  snapshot.received = 1;
  formatBusy(reply, sizeof(reply), snapshot.id);
  EXPECT_STREQ(reply, "> ping #4 running");
  formatStatus(reply, sizeof(reply), snapshot, 0);
  EXPECT_STREQ(reply, "> ping #4 running (1/3)");
}

TEST(LinkPingPolicy, RoundsAverageAcrossThreeReplies) {
  char reply[160];
  Snapshot snapshot{};
  snapshot.id = 3;
  snapshot.received = 3;
  snapshot.reply_time_ms = 11;
  snapshot.completed_ms = 5000;
  formatTarget(snapshot, parseTarget("gw"), kAddress);
  formatStatus(reply, sizeof(reply), snapshot, 17000);
  EXPECT_STREQ(reply, "> ping #3 12s ago gw 192.168.3.1: 3/3 replies, avg 4ms");
  snapshot.reply_time_ms = 10;
  formatStatus(reply, sizeof(reply), snapshot, 17000);
  EXPECT_STREQ(reply, "> ping #3 12s ago gw 192.168.3.1: 3/3 replies, avg 3ms");
}

TEST(LinkPingPolicy, ExcludesLostEchoesFromAverage) {
  char reply[160];
  Snapshot snapshot{};
  snapshot.id = 4;
  snapshot.received = 1;
  snapshot.reply_time_ms = 7;
  snapshot.timed_out = 2;
  const Target target = parseTarget("1.1.1.1");
  formatTarget(snapshot, target, target.octets);
  formatStatus(reply, sizeof(reply), snapshot, 2000);
  EXPECT_STREQ(reply, "> ping #4 2s ago 1.1.1.1: 1/3 replies, avg 7ms");

  snapshot.received = 0;
  snapshot.reply_time_ms = 0;
  snapshot.timed_out = 3;
  snapshot.sent = 3;
  formatStatus(reply, sizeof(reply), snapshot, 2000);
  EXPECT_STREQ(reply, "> ping #4 2s ago 1.1.1.1: 0/3 replies (no answer)");
}

TEST(LinkPingPolicy, ReportsEchoesTheStackCouldNotSend) {
  char reply[160];
  Snapshot snapshot{};
  snapshot.id = 5;
  snapshot.timed_out = 3;
  snapshot.sent = 0;
  formatTarget(snapshot, parseTarget("gw"), kAddress);
  formatStatus(reply, sizeof(reply), snapshot, 0);
  EXPECT_STREQ(reply, "> ping #5 0s ago gw 192.168.3.1: 0/3 replies (0 sent: send failed)");
}

TEST(LinkPingPolicy, FormatsAgeAcrossUnitsAndMillisWrap) {
  char reply[160];
  Snapshot snapshot{};
  snapshot.id = 1;
  snapshot.completed_ms = UINT32_MAX - 999;
  snapshot.timed_out = 3;
  snapshot.sent = 3;
  formatTarget(snapshot, parseTarget("gw"), kAddress);
  formatStatus(reply, sizeof(reply), snapshot, 0);
  EXPECT_STREQ(reply, "> ping #1 1s ago gw 192.168.3.1: 0/3 replies (no answer)");
  formatStatus(reply, sizeof(reply), snapshot, 58999);
  EXPECT_STREQ(reply, "> ping #1 59s ago gw 192.168.3.1: 0/3 replies (no answer)");
  formatStatus(reply, sizeof(reply), snapshot, 59000);
  EXPECT_STREQ(reply, "> ping #1 1m ago gw 192.168.3.1: 0/3 replies (no answer)");
  formatStatus(reply, sizeof(reply), snapshot, 3599000);
  EXPECT_STREQ(reply, "> ping #1 1h ago gw 192.168.3.1: 0/3 replies (no answer)");
}

TEST(LinkPingPolicy, RequestIdsNeverWrapToZero) {
  EXPECT_EQ(nextId(0), 1u);
  EXPECT_EQ(nextId(UINT32_MAX - 1), UINT32_MAX);
  EXPECT_EQ(nextId(UINT32_MAX), 1u);
}

TEST(LinkPingPolicy, FitsFullHostnameInEveryReplyState) {
  char reply[160];
  const std::string hostname(63, 'a');
  const uint8_t longest_address[4] = {255, 255, 255, 255};
  Snapshot snapshot{};
  snapshot.id = UINT32_MAX;
  formatTarget(snapshot, parseTarget(hostname.c_str()), longest_address);
  const std::string destination = hostname + "/255.255.255.255";

  formatStarted(reply, sizeof(reply), snapshot);
  EXPECT_EQ(std::string(reply), "> ping #4294967295 started (" + destination + ")");
  formatBusy(reply, sizeof(reply), snapshot.id);
  EXPECT_STREQ(reply, "> ping #4294967295 running");
  snapshot.running = true;
  formatStatus(reply, sizeof(reply), snapshot, UINT32_MAX);
  EXPECT_STREQ(reply, "> ping #4294967295 running (0/3)");

  snapshot.running = false;
  snapshot.timed_out = kEchoCount;
  snapshot.sent = kEchoCount;
  formatStatus(reply, sizeof(reply), snapshot, UINT32_MAX);
  EXPECT_EQ(std::string(reply), "> ping #4294967295 1193h ago " + destination + ": 0/3 replies (no answer)");
  snapshot.received = kEchoCount;
  snapshot.timed_out = 0;
  snapshot.reply_time_ms = uint64_t{UINT32_MAX} * kEchoCount;
  formatStatus(reply, sizeof(reply), snapshot, UINT32_MAX);
  EXPECT_EQ(std::string(reply), "> ping #4294967295 1193h ago " + destination + ": 3/3 replies, avg 4294967295ms");
}

TEST(LinkPingPolicy, BoundsDisplayOfLongerHostnames) {
  const std::string hostname(100, 'a');
  Snapshot snapshot{};
  formatTarget(snapshot, parseTarget(hostname.c_str()), kAddress);
  EXPECT_EQ(std::string(snapshot.target), hostname.substr(0, 60) + ".../192.168.3.1");
}

}  // namespace

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
