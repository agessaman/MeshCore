#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "helpers/NtpSyncPolicy.h"

using namespace NtpSyncPolicy;

namespace {

const char* const SERVERS[] = {"primary", "fallback"};

void expectStep(uint32_t current, uint32_t proposed, bool allow_full_step_back,
                uint32_t applied, bool clamped) {
  SCOPED_TRACE(::testing::Message() << "current=" << current << " proposed=" << proposed
                                  << " allow_full_step_back=" << allow_full_step_back);
  const auto step = decideStep(current, proposed, allow_full_step_back);
  EXPECT_EQ(applied, step.applied);
  EXPECT_EQ(clamped, step.clamped);
}

constexpr const char* kFallbacks[] = {"pool.ntp.org", "time.google.com", "time.cloudflare.com"};
constexpr size_t kFallbackCount = sizeof(kFallbacks) / sizeof(kFallbacks[0]);
constexpr uint16_t kPort = 123;
constexpr uint32_t kMinEpoch = 1767225600;
constexpr uint32_t kMaxEpoch = 4102444800;
constexpr uint32_t kEpoch = 1789000000;
constexpr NtpValidation::Nonce kNonce{0xA1B2C3D4, 0x0F1E2D3C};

void fillReply(uint8_t* packet) {
  packet[0] = 0x24;
  packet[1] = 2;
  NtpValidation::writeU32(packet + 24, kNonce.seconds);
  NtpValidation::writeU32(packet + 28, kNonce.fraction);
  NtpValidation::writeU32(packet + 40, kEpoch + NtpValidation::kUnixEpochOffset);
}

void feed(ProbeSession& probe, const uint8_t* packet, int len,
          bool have_expected_ip = true, bool ip_matches = true, uint16_t port = kPort) {
  probe.feed(packet, len, have_expected_ip, ip_matches, port, kPort,
             kNonce, kMinEpoch, kMaxEpoch);
}

}  // namespace

TEST(NtpSyncPolicy, EmptyOrNullCustomServerUsesFallbacksInOrder) {
  for (const char* custom : {static_cast<const char*>(nullptr), ""}) {
    const char* servers[4] = {};
    ASSERT_EQ(3, fillNtpServerList(custom, kFallbacks, kFallbackCount, servers, 4));
    for (size_t i = 0; i < kFallbackCount; i++) {
      EXPECT_STREQ(kFallbacks[i], servers[i]);
    }
    EXPECT_EQ(nullptr, servers[3]);
  }
}

TEST(NtpSyncPolicy, CustomServerPrecedesAllFallbacks) {
  const char* servers[4] = {};
  ASSERT_EQ(4, fillNtpServerList("custom", kFallbacks, kFallbackCount, servers, 4));
  EXPECT_STREQ("custom", servers[0]);
  for (size_t i = 0; i < kFallbackCount; i++) {
    EXPECT_STREQ(kFallbacks[i], servers[i + 1]);
  }
}

TEST(NtpSyncPolicy, CustomServerMatchingAFallbackKeepsItsSpellingAndAppearsOnce) {
  const char* servers[4] = {};
  ASSERT_EQ(3, fillNtpServerList("TIME.GOOGLE.COM", kFallbacks, kFallbackCount, servers, 4));
  EXPECT_STREQ("TIME.GOOGLE.COM", servers[0]);
  EXPECT_STREQ(kFallbacks[0], servers[1]);
  EXPECT_STREQ(kFallbacks[2], servers[2]);
  EXPECT_EQ(nullptr, servers[3]);
}

TEST(NtpSyncPolicy, ServerListStopsAtCapacity) {
  const char* servers[3] = {};
  EXPECT_EQ(0, fillNtpServerList("custom", kFallbacks, kFallbackCount, servers, 0));
  EXPECT_EQ(nullptr, servers[0]);
  ASSERT_EQ(2, fillNtpServerList("custom", kFallbacks, kFallbackCount, servers, 2));
  EXPECT_STREQ("custom", servers[0]);
  EXPECT_STREQ(kFallbacks[0], servers[1]);
  EXPECT_EQ(nullptr, servers[2]);
}

TEST(NtpSyncPolicy, EffectivePrimaryPrefersNonemptyCustomServer) {
  EXPECT_STREQ("custom", effectiveNtpPrimary("custom", kFallbacks[0]));
  EXPECT_STREQ(kFallbacks[0], effectiveNtpPrimary("", kFallbacks[0]));
  EXPECT_STREQ(kFallbacks[0], effectiveNtpPrimary(nullptr, kFallbacks[0]));
}

TEST(NtpSyncPolicy, WrongPortIsRejectedWithOrWithoutExpectedIp) {
  uint8_t packet[NtpValidation::kPacketSize] = {};
  fillReply(packet);
  for (bool have_expected_ip : {true, false}) {
    ProbeSession probe;
    feed(probe, packet, sizeof(packet), have_expected_ip, true, kPort + 1);
    EXPECT_FALSE(probe.result().accepted);
    EXPECT_STREQ("wrong source", probe.result().why);
  }
}

TEST(NtpSyncPolicy, IpMismatchIsRejectedOnlyWhenExpectedIpIsKnown) {
  uint8_t packet[NtpValidation::kPacketSize] = {};
  fillReply(packet);
  ProbeSession known_ip;
  feed(known_ip, packet, sizeof(packet), true, false);
  EXPECT_FALSE(known_ip.result().accepted);
  EXPECT_STREQ("wrong source", known_ip.result().why);

  ProbeSession unknown_ip;
  feed(unknown_ip, packet, sizeof(packet), false, false);
  EXPECT_TRUE(unknown_ip.result().accepted);
  EXPECT_EQ(kEpoch, unknown_ip.result().epoch);
}

TEST(NtpSyncPolicy, NonpositiveReadLengthsAreTreatedAsEmpty) {
  uint8_t packet[NtpValidation::kPacketSize] = {};
  fillReply(packet);
  ProbeSession probe;
  for (int len : {-1, 0}) {
    feed(probe, packet, len);
    EXPECT_FALSE(probe.result().accepted);
    EXPECT_STREQ("short packet", probe.result().why);
  }
}

TEST(NtpSyncPolicy, GoodReplySucceedsAfterJunkAndWrongOrigin) {
  const uint8_t junk[] = {0};
  uint8_t packet[NtpValidation::kPacketSize] = {};
  fillReply(packet);
  NtpValidation::writeU32(packet + 28, kNonce.fraction ^ 1u);

  ProbeSession probe;
  feed(probe, junk, sizeof(junk));
  ASSERT_FALSE(probe.result().accepted);
  EXPECT_STREQ("short packet", probe.result().why);
  feed(probe, packet, sizeof(packet));
  ASSERT_FALSE(probe.result().accepted);
  EXPECT_STREQ("unsolicited reply", probe.result().why);

  fillReply(packet);
  feed(probe, packet, sizeof(packet));
  EXPECT_TRUE(probe.result().accepted);
  EXPECT_EQ(kEpoch, probe.result().epoch);
  EXPECT_STREQ("ok", probe.result().why);
}

TEST(NtpSyncPolicy, TimeoutReportsTheLastRejection) {
  const uint8_t junk[] = {0};
  uint8_t packet[NtpValidation::kPacketSize] = {};
  fillReply(packet);

  ProbeSession probe;
  feed(probe, junk, sizeof(junk));
  ASSERT_FALSE(probe.result().accepted);
  EXPECT_STREQ("short packet", probe.result().why);
  feed(probe, packet, sizeof(packet), true, false);
  EXPECT_FALSE(probe.result().accepted);
  EXPECT_EQ(0u, probe.result().epoch);
  EXPECT_STREQ("wrong source", probe.result().why);
}

TEST(NtpSyncPolicy, TimeoutWithoutPacketsReportsNoReply) {
  const ProbeSession probe;
  EXPECT_FALSE(probe.result().accepted);
  EXPECT_EQ(0u, probe.result().epoch);
  EXPECT_STREQ("no reply", probe.result().why);
}

TEST(NtpSyncPolicy, ForwardAndUnchangedEpochsAreApplied) {
  expectStep(5000, 8000, false, 8000, false);
  expectStep(5000, 5000, false, 5000, false);
}

TEST(NtpSyncPolicy, SmallBackwardStepsAreApplied) {
  expectStep(5000, 4999, false, 4999, false);
  expectStep(5000, 4995, false, 4995, false);
}

TEST(NtpSyncPolicy, ModerateRoutineBackwardStepsAreClamped) {
  expectStep(5000, 4994, false, 4995, true);
  expectStep(5000, 4940, false, 4995, true);
}

TEST(NtpSyncPolicy, MissetClockIsCorrectedInFull) {
  expectStep(5000, 4939, false, 4939, false);
  expectStep(5000, 2000, false, 2000, false);
}

TEST(NtpSyncPolicy, FullBackwardStepIsAppliedWhenAllowed) {
  expectStep(5000, 4990, true, 4990, false);
  expectStep(5000, 2000, true, 2000, false);
}

TEST(NtpSyncPolicy, FullStepBackOnlyWhenForcedOrFirstValidated) {
  EXPECT_TRUE(allowFullStepBack(false, false));
  EXPECT_TRUE(allowFullStepBack(true, false));
  EXPECT_TRUE(allowFullStepBack(true, true));
  EXPECT_FALSE(allowFullStepBack(false, true));
}

TEST(NtpSyncPolicy, UnsetClockAcceptsAnyEpoch) {
  expectStep(0, 5000, false, 5000, false);
}

TEST(NtpSyncPolicy, ExtremeEpochsDoNotOverflow) {
  expectStep(UINT32_MAX, 1789000000, false, 1789000000, false);
  expectStep(UINT32_MAX, UINT32_MAX - 6, false, UINT32_MAX - 5, true);
  expectStep(1, UINT32_MAX, false, UINT32_MAX, false);
  expectStep(5, 0, false, 0, false);
  expectStep(6, 0, false, 1, true);
  expectStep(61, 0, false, 0, false);
}

TEST(NtpSyncPolicy, FirstAcceptedReplyStopsTheWalk) {
  int probes = 0;
  const auto result = walkServers(
      SERVERS, 2, 2,
      [&](const char* server, uint32_t* epoch) {
        ++probes;
        EXPECT_STREQ("primary", server);
        *epoch = 5000;
        return ProbeOutcome::Accepted;
      },
      [](const char*, int, int) { ADD_FAILURE() << "Unexpected retry pause"; });

  EXPECT_TRUE(result.ok);
  EXPECT_EQ(0, result.server_index);
  EXPECT_EQ(5000u, result.epoch);
  EXPECT_EQ(1, probes);
}

TEST(NtpSyncPolicy, RejectedAttemptsPauseBeforeRetryingTheSameServer) {
  std::vector<std::string> calls;
  const auto result = walkServers(
      SERVERS, 2, 3,
      [&](const char* server, uint32_t* epoch) {
        calls.push_back(server);
        if (server == SERVERS[0]) return ProbeOutcome::Rejected;
        *epoch = 5001;
        return ProbeOutcome::Accepted;
      },
      [&](const char* server, int attempt, int max_attempts) {
        EXPECT_STREQ("primary", server);
        EXPECT_EQ(3, max_attempts);
        calls.push_back("pause " + std::to_string(attempt));
      });

  EXPECT_TRUE(result.ok);
  EXPECT_EQ(1, result.server_index);
  EXPECT_EQ(5001u, result.epoch);
  EXPECT_EQ((std::vector<std::string>{"primary", "pause 2", "primary",
                                      "pause 3", "primary", "fallback"}), calls);
}

TEST(NtpSyncPolicy, DnsFailureSkipsTheRemainingAttempts) {
  std::vector<std::string> probes;
  const auto result = walkServers(
      SERVERS, 2, 3,
      [&](const char* server, uint32_t* epoch) {
        probes.push_back(server);
        if (server == SERVERS[0]) return ProbeOutcome::DnsFailed;
        *epoch = 5002;
        return ProbeOutcome::Accepted;
      },
      [](const char*, int, int) { ADD_FAILURE() << "Unexpected retry pause"; });

  EXPECT_TRUE(result.ok);
  EXPECT_EQ(1, result.server_index);
  EXPECT_EQ(5002u, result.epoch);
  EXPECT_EQ((std::vector<std::string>{"primary", "fallback"}), probes);
}

TEST(NtpSyncPolicy, NonpositiveAttemptCountsTryEachServerOnce) {
  for (int attempts : {0, -1}) {
    SCOPED_TRACE(attempts);
    std::vector<std::string> probes;
    const auto result = walkServers(
        SERVERS, 2, attempts,
        [&](const char* server, uint32_t*) {
          probes.push_back(server);
          return ProbeOutcome::Rejected;
        },
        [](const char*, int, int) { ADD_FAILURE() << "Unexpected retry pause"; });

    EXPECT_FALSE(result.ok);
    EXPECT_EQ((std::vector<std::string>{"primary", "fallback"}), probes);
  }
}

TEST(NtpSyncPolicy, ExhaustingTheWalkReturnsNoAcceptedReply) {
  int probes = 0;
  int pauses = 0;
  const auto result = walkServers(
      SERVERS, 2, 2,
      [&](const char*, uint32_t* epoch) {
        ++probes;
        *epoch = 5000;
        return ProbeOutcome::Rejected;
      },
      [&](const char*, int, int) { ++pauses; });

  EXPECT_FALSE(result.ok);
  EXPECT_EQ(-1, result.server_index);
  EXPECT_EQ(0u, result.epoch);
  EXPECT_EQ(4, probes);
  EXPECT_EQ(2, pauses);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
