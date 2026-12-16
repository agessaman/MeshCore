#include <gtest/gtest.h>
#include "helpers/WebConfigLogin.h"

static const uint8_t secret[32] = {};
static const char admin[] = "9592FDE7AE94009C7898228117DAC20C818161C1E86CDEEA10539D8926AF6265";
static const char setup[] = "609FA57ACB03AC43574F98B0D95D28DE61EEBFEBB4C11C8E82A653C309E07DC0";

TEST(WebConfigLogin, IndependentTabsAndSingleUse) {
  WebConfigLogin login;
  std::string first = login.issue(10, secret);
  std::string second = login.issue(20, secret);
  EXPECT_NE(first, second);
  EXPECT_TRUE(login.verify(30, second.c_str(), setup, "ABCDEF012345", 13));
  EXPECT_TRUE(login.verify(31, first.c_str(), admin, "password", 16));
  EXPECT_FALSE(login.verify(32, first.c_str(), admin, "password", 16));
}

TEST(WebConfigLogin, RejectsWrongCredentialAndUnknownNonce) {
  WebConfigLogin login;
  const char* nonce = login.issue(1, secret);
  EXPECT_FALSE(login.verify(2, "", admin, "password", 16));
  EXPECT_FALSE(login.verify(3, nonce, admin, "different", 16));
  const char* next = login.issue(4, secret);
  EXPECT_TRUE(login.verify(5, next, setup, "ABCDEF012345", 13));
}

TEST(WebConfigLogin, FailureConsumesChallenge) {
  for (const char* invalid : {"", "short", setup}) {
    WebConfigLogin login;
    std::string nonce = login.issue(0, secret);
    EXPECT_FALSE(login.verify(1, nonce.c_str(), invalid, "password", 16));
    EXPECT_FALSE(login.verify(2, nonce.c_str(), admin, "password", 16));
  }
}

TEST(WebConfigLogin, ExpiresAcrossClockWrap) {
  WebConfigLogin login;
  uint32_t start = UINT32_MAX - 100;
  std::string first = login.issue(start, secret);
  std::string second = login.issue(start, secret);
  EXPECT_TRUE(login.verify(start + 59999, second.c_str(), setup, "ABCDEF012345", 13));
  EXPECT_FALSE(login.verify(start + 60000, first.c_str(), admin, "password", 16));
}

TEST(WebConfigLogin, EvictionAndUtf8) {
  WebConfigLogin login;
  std::string first = login.issue(1, secret);
  login.issue(2, secret);
  std::string third = login.issue(3, secret);
  EXPECT_FALSE(login.verify(4, first.c_str(), admin, "password", 16));
  EXPECT_TRUE(login.verify(4, third.c_str(),
      "81AAA761190642A4DC79444A99ABEB2A6AC4CCD989EDA93A066FB97F0DD212A7", "pāss🔒", 16));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
