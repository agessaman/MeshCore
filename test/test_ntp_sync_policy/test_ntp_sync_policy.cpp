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

}  // namespace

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
