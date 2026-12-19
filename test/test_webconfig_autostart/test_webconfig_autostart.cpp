#include <gtest/gtest.h>

#include "helpers/WebConfigAutostartPolicy.h"

namespace P = WebConfigAutostartPolicy;

static P::Input ready() {
  P::Input in = {};
  in.enabled = true;
  in.setup_complete = true;
  in.link_connected = true;
  return in;
}

TEST(WebConfigAutostart, StartsWhenEnabledSetUpAndLinked) {
  EXPECT_TRUE(P::shouldStart(ready(), 1000));
}

TEST(WebConfigAutostart, OffByDefault) {
  P::Input in = ready();
  in.enabled = false;
  EXPECT_FALSE(P::shouldStart(in, 1000));
}

TEST(WebConfigAutostart, LeavesFirstRunToTheSetupPortal) {
  P::Input in = ready();
  in.setup_complete = false;
  EXPECT_FALSE(P::shouldStart(in, 1000));
}

TEST(WebConfigAutostart, WaitsForTheLink) {
  P::Input in = ready();
  in.link_connected = false;
  EXPECT_FALSE(P::shouldStart(in, 1000));
}

TEST(WebConfigAutostart, NeverStacksOnAnExistingSession) {
  P::Input in = ready();
  in.running = true;
  EXPECT_FALSE(P::shouldStart(in, 1000));
  in.running = false;
  in.stopping = true;
  EXPECT_FALSE(P::shouldStart(in, 1000));
}

TEST(WebConfigAutostart, OperatorStopHoldsUntilReboot) {
  P::Input in = ready();
  in.operator_stopped = true;
  EXPECT_FALSE(P::shouldStart(in, 1000));
  EXPECT_FALSE(P::shouldStart(in, 1000 + 10 * P::kRetryMs));
}

TEST(WebConfigAutostart, FailedStartRetriesAfterBackoff) {
  P::Input in = ready();
  in.retry_armed = true;
  in.last_attempt = 1000;
  EXPECT_FALSE(P::shouldStart(in, 1000));
  EXPECT_FALSE(P::shouldStart(in, 1000 + P::kRetryMs - 1));
  EXPECT_TRUE(P::shouldStart(in, 1000 + P::kRetryMs));
}

TEST(WebConfigAutostart, RetrySurvivesMillisWrap) {
  P::Input in = ready();
  in.retry_armed = true;
  in.last_attempt = 0xFFFFFFF0u;
  EXPECT_FALSE(P::shouldStart(in, 0xFFFFFFF0u + 10));
  EXPECT_TRUE(P::shouldStart(in, 0xFFFFFFF0u + P::kRetryMs));  // wraps past zero
}

TEST(WebConfigAutostart, RetryIsDueAfterALongOutage) {
  // A signed deadline would read as future-dated after ~24.9 days.
  P::Input in = ready();
  in.retry_armed = true;
  in.last_attempt = 1000;
  EXPECT_TRUE(P::shouldStart(in, 1000 + 0x80000000u + P::kRetryMs));
}

TEST(WebConfigAutostart, HostBuildsWithoutPsramAreUnsupported) {
  EXPECT_FALSE(P::boardSupported());
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
