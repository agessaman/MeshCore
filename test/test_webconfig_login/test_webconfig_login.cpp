#include <gtest/gtest.h>
#include "helpers/WebConfigLogin.h"

static const uint8_t secret[32] = {};
static const char admin[] = "9592FDE7AE94009C7898228117DAC20C818161C1E86CDEEA10539D8926AF6265";
static const char setup[] = "609FA57ACB03AC43574F98B0D95D28DE61EEBFEBB4C11C8E82A653C309E07DC0";

using R = WebConfigLogin::Result;

TEST(WebConfigLogin, IndependentTabsAndSingleUse) {
  WebConfigLogin login;
  std::string first = login.issue(10, secret);
  std::string second = login.issue(20, secret);
  EXPECT_NE(first, second);
  EXPECT_EQ(R::Ok, login.verify(30, second.c_str(), setup, "ABCDEF012345", 13));
  EXPECT_EQ(R::Ok, login.verify(31, first.c_str(), admin, "password", 16));
  EXPECT_EQ(R::Stale, login.verify(32, first.c_str(), admin, "password", 16));
}

TEST(WebConfigLogin, WrongCredentialIsWrongUnknownNonceIsStale) {
  WebConfigLogin login;
  const char* nonce = login.issue(1, secret);
  EXPECT_EQ(R::Stale, login.verify(2, "", admin, "password", 16));
  EXPECT_EQ(R::Wrong, login.verify(3, nonce, admin, "different", 16));
  const char* next = login.issue(4, secret);
  EXPECT_EQ(R::Ok, login.verify(5, next, setup, "ABCDEF012345", 13));
}

TEST(WebConfigLogin, FailureConsumesChallenge) {
  for (const char* invalid : {"", "short", setup}) {
    WebConfigLogin login;
    std::string nonce = login.issue(0, secret);
    EXPECT_EQ(R::Wrong, login.verify(1, nonce.c_str(), invalid, "password", 16));
    EXPECT_EQ(R::Stale, login.verify(2, nonce.c_str(), admin, "password", 16));
  }
}

TEST(WebConfigLogin, ExpiresAcrossClockWrap) {
  WebConfigLogin login;
  uint32_t start = UINT32_MAX - 100;
  std::string first = login.issue(start, secret);
  std::string second = login.issue(start, secret);
  EXPECT_EQ(R::Ok, login.verify(start + 59999, second.c_str(), setup, "ABCDEF012345", 13));
  EXPECT_EQ(R::Stale, login.verify(start + 60000, first.c_str(), admin, "password", 16));
}

TEST(WebConfigLogin, EvictsOldestOnlyWhenBothLive) {
  WebConfigLogin login;
  std::string first = login.issue(1, secret);
  login.issue(2, secret);
  std::string third = login.issue(3, secret);
  EXPECT_EQ(R::Stale, login.verify(4, first.c_str(), admin, "password", 16));
  EXPECT_EQ(R::Ok, login.verify(4, third.c_str(),
      "81AAA761190642A4DC79444A99ABEB2A6AC4CCD989EDA93A066FB97F0DD212A7", "pāss🔒", 16));
}

TEST(WebConfigLogin, ReusesAFreedSlotInsteadOfEvictingALiveOne) {
  // Tabs A and B fetch challenges, B logs in, then C fetches: A must survive.
  WebConfigLogin login;
  std::string a = login.issue(1, secret);
  std::string b = login.issue(2, secret);
  EXPECT_EQ(R::Wrong, login.verify(3, b.c_str(), admin, "nope", 16));
  login.issue(4, secret);
  EXPECT_EQ(R::Ok, login.verify(5, a.c_str(), admin, "password", 16));
}

TEST(WebConfigLogin, ExpiredSlotIsReusedFirst) {
  WebConfigLogin login;
  login.issue(0, secret);
  std::string live = login.issue(50000, secret);
  login.issue(70000, secret);  // slot 0 expired at 60000
  EXPECT_EQ(R::Ok, login.verify(70001, live.c_str(), setup, "ABCDEF012345", 13));
}

TEST(WebConfigLogin, EmptySetupCodeNeverVerifies) {
  WebConfigLogin login;
  std::string nonce = login.issue(1, secret);
  EXPECT_EQ(R::Wrong, login.verify(2, nonce.c_str(), admin, "", 13, false));
}

TEST(WebConfigLogin, ClearAndExpireDropPendingChallenges) {
  WebConfigLogin login;
  std::string a = login.issue(1, secret);
  login.clear();
  EXPECT_EQ(R::Stale, login.verify(2, a.c_str(), admin, "password", 16));
  std::string b = login.issue(10, secret);
  login.expire(10 + WebConfigLogin::kLifetimeMs);
  // Without expire() this would read as fresh again one full millis() cycle later.
  EXPECT_EQ(R::Stale, login.verify(10 + 10, b.c_str(), admin, "password", 16));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
