#include <gtest/gtest.h>

#include "helpers/LinkStallPolicy.h"

namespace {

using namespace LinkStallPolicy;

constexpr uint32_t kMinute = 60000;
constexpr uint32_t kWindow = 10 * kMinute;

void recordFailures(State& state, uint32_t start) {
  noteFailure(state, start);
  noteFailure(state, start + 1);
  noteFailure(state, start + 2);
}

TEST(LinkStallPolicy, NoFailuresNeverDue) {
  EXPECT_FALSE(recoveryDue(State{}, 60 * kMinute, true, false));
}

TEST(LinkStallPolicy, TwoFailuresOverTwentyMinutesAreInsufficient) {
  State state;
  noteFailure(state, 0);
  noteFailure(state, 20 * kMinute);
  EXPECT_FALSE(recoveryDue(state, 20 * kMinute, true, false));
}

TEST(LinkStallPolicy, ThreeFailuresBeforeTenMinutesAreInsufficient) {
  State state;
  recordFailures(state, 0);
  EXPECT_FALSE(recoveryDue(state, kWindow - 1, true, false));
}

TEST(LinkStallPolicy, ThreeFailuresAtTenMinutesAreDue) {
  State state;
  recordFailures(state, 0);
  EXPECT_TRUE(recoveryDue(state, kWindow, true, false));
}

TEST(LinkStallPolicy, ProofClearsTheCountAndRestartsTheWindow) {
  State state;
  noteFailure(state, 0);
  noteFailure(state, kMinute);
  noteProof(state);
  noteFailure(state, 2 * kMinute);
  EXPECT_FALSE(recoveryDue(state, 12 * kMinute, true, false));
  noteFailure(state, 3 * kMinute);
  noteFailure(state, 4 * kMinute);
  EXPECT_FALSE(recoveryDue(state, kWindow, true, false));
  EXPECT_TRUE(recoveryDue(state, 12 * kMinute, true, false));
}

TEST(LinkStallPolicy, DisconnectedLinkCannotRecover) {
  State state;
  recordFailures(state, 0);
  EXPECT_FALSE(recoveryDue(state, kWindow, false, false));
}

TEST(LinkStallPolicy, SwitchingLockDefersRecovery) {
  State state;
  recordFailures(state, 0);
  EXPECT_FALSE(recoveryDue(state, kWindow, true, true));
  EXPECT_TRUE(recoveryDue(state, kWindow, true, false));
}

TEST(LinkStallPolicy, RecoveryBackoffRisesToSixtyMinutesAndCaps) {
  State state;
  uint32_t recovered_at = UINT32_MAX - kMinute;
  constexpr uint32_t delays[] = {10, 20, 40, 60, 60};

  for (uint32_t delay : delays) {
    noteRecovery(state, recovered_at);
    EXPECT_FALSE(recoveryDue(state, recovered_at + delay * kMinute, true, false));
    recordFailures(state, recovered_at);
    EXPECT_EQ(delay * kMinute, recoveryBackoffMs(state));
    EXPECT_FALSE(recoveryDue(state, recovered_at + delay * kMinute - 1, true, false));
    recovered_at += delay * kMinute;
    EXPECT_TRUE(recoveryDue(state, recovered_at, true, false));
  }
  EXPECT_EQ(5u, state.recoveries);
}

TEST(LinkStallPolicy, ProofResetsRecoveryBackoff) {
  State state;
  noteRecovery(state, 0);
  noteRecovery(state, kWindow);
  ASSERT_EQ(20 * kMinute, recoveryBackoffMs(state));

  noteProof(state);
  recordFailures(state, kWindow + 1);
  EXPECT_TRUE(recoveryDue(state, 2 * kWindow + 1, true, false));
  noteRecovery(state, 2 * kWindow + 1);
  EXPECT_EQ(kWindow, recoveryBackoffMs(state));
  EXPECT_EQ(3u, state.recoveries);
}

TEST(LinkStallPolicy, LinkUpClearsTheWindowAndKeepsRecoveryBackoff) {
  State state;
  noteRecovery(state, 0);
  noteRecovery(state, kWindow);
  recordFailures(state, kWindow + 1);
  noteLinkUp(state);
  EXPECT_FALSE(recoveryDue(state, 30 * kMinute, true, false));
  recordFailures(state, 15 * kMinute);
  EXPECT_FALSE(recoveryDue(state, 30 * kMinute - 1, true, false));
  EXPECT_TRUE(recoveryDue(state, 30 * kMinute, true, false));
}

TEST(LinkStallPolicy, FailureWindowSurvivesMillisWraparound) {
  State state;
  const uint32_t start = UINT32_MAX - kMinute;
  recordFailures(state, start);
  EXPECT_FALSE(recoveryDue(state, start + kWindow - 1, true, false));
  EXPECT_TRUE(recoveryDue(state, start + kWindow, true, false));
}

}  // namespace

TEST(LinkStallPolicy, BrokerLookupFailuresAloneNeverRecover) {
  State state;
  for (uint32_t i = 0; i < 20; ++i) noteFailure(state, i * kMinute, false);
  EXPECT_FALSE(recoveryDue(state, 60 * kMinute, true, false));
}

TEST(LinkStallPolicy, OneNtpLookupFailureCorroboratesBrokerFailures) {
  State state;
  noteFailure(state, 0, false);
  noteFailure(state, kMinute, false);
  noteFailure(state, 2 * kMinute, true);
  EXPECT_TRUE(recoveryDue(state, kWindow, true, false));
}

TEST(LinkStallPolicy, LinkUpClearsCorroboration) {
  State state;
  recordFailures(state, 0);
  noteLinkUp(state);
  for (uint32_t i = 0; i < 3; ++i) noteFailure(state, kMinute + i, false);
  EXPECT_FALSE(recoveryDue(state, 30 * kMinute, true, false));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
