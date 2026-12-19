#include <gtest/gtest.h>
#include "../../examples/companion_radio/CompanionWebAuth.h"

using Auth = CompanionWebAuth;
using Token = Auth::Token;
static const char password[65] = "my secret";

static uint32_t nextWord() {
  static uint32_t word = 0;
  return ++word;
}

class WebAuth : public ::testing::Test {
protected:
  Auth auth{nextWord};
  uint32_t now = UINT32_MAX - 100;
  unsigned retry = 0;
  Token id, ticket;

  void login(Token& session) {
    ASSERT_TRUE(auth.login(now, password, password, strlen(password), session, retry));
    ASSERT_EQ(32u, strlen(session));
    ASSERT_EQ(32u, strspn(session, "0123456789abcdef"));
  }
};

TEST_F(WebAuth, IdleExpiryRefreshesAcrossWrap) {
  login(id);
  now += 86399999;
  EXPECT_TRUE(auth.session(now, id));
  EXPECT_FALSE(auth.session(now + 86400000, id));
  EXPECT_FALSE(auth.session(now, ""));
}

TEST_F(WebAuth, TicketsExpireOrAreConsumedOnce) {
  login(id);
  ASSERT_TRUE(auth.session(now, id, &ticket));
  EXPECT_FALSE(auth.consume(now, ""));
  EXPECT_FALSE(auth.consume(now, id));
  EXPECT_TRUE(auth.consume(now + 29999, ticket));
  EXPECT_FALSE(auth.consume(now + 29999, ticket));
  now += 30000;
  ASSERT_TRUE(auth.session(now, id, &ticket));
  EXPECT_FALSE(auth.consume(now + 30000, ticket));
}

TEST_F(WebAuth, RevocationIncludesOutstandingTickets) {
  Token other, otherTicket;
  login(id);
  login(other);
  ASSERT_TRUE(auth.session(now, id, &ticket));
  ASSERT_TRUE(auth.session(now, other, &otherTicket));
  auth.logout(id);
  EXPECT_FALSE(auth.consume(now, ticket));
  EXPECT_FALSE(auth.session(now, id));
  EXPECT_TRUE(auth.session(now, other));
  auth.reset();
  EXPECT_FALSE(auth.consume(now, otherTicket));
  EXPECT_FALSE(auth.session(now, other));
}

TEST_F(WebAuth, EvictsOldestSessionAndItsTickets) {
  login(id);
  ASSERT_TRUE(auth.session(now, id, &ticket));
  Token other;
  for (int i = 0; i < 4; ++i) {
    now += 50;
    login(other);
  }
  EXPECT_FALSE(auth.session(now, id));
  EXPECT_FALSE(auth.consume(now, ticket));
  EXPECT_TRUE(auth.session(now, other));
}

TEST_F(WebAuth, OnlyFourTicketsRemainOutstanding) {
  login(id);
  Token tickets[5];
  for (auto& token : tickets) {
    now += 50;
    ASSERT_TRUE(auth.session(now, id, &token));
  }
  EXPECT_FALSE(auth.consume(now, tickets[0]));
  for (int i = 1; i < 5; ++i) EXPECT_TRUE(auth.consume(now, tickets[i]));
}

TEST_F(WebAuth, LockoutDoublesCapsAndResets) {
  for (unsigned seconds : {0, 0, 0, 0, 30, 60, 120, 240, 300, 300}) {
    ASSERT_FALSE(auth.login(now, password, "my secreT", 9, id, retry));
    EXPECT_EQ(seconds, retry);
    if (seconds) {
      now += seconds * 1000;
      EXPECT_FALSE(auth.login(now - 1, password, password, 9, id, retry));
      EXPECT_EQ(1u, retry);
    }
  }
  login(id);
  EXPECT_FALSE(auth.login(now, password, "my secre", 8, id, retry));
  EXPECT_EQ(0u, retry);
}

TEST_F(WebAuth, RequiresExactPasswordAndValidLength) {
  char longest[65] = {};
  memset(longest, 'z', 64);
  EXPECT_FALSE(auth.login(now, longest, longest, 65, id, retry));
  EXPECT_FALSE(auth.login(now, longest, longest, 63, id, retry));
  EXPECT_TRUE(auth.login(now, longest, longest, 64, id, retry));
  char empty[65] = {};
  EXPECT_FALSE(auth.login(now, empty, "", 0, id, retry));
}

TEST_F(WebAuth, ParsesOnlyWholeSessionCookies) {
  login(id);
  std::string cookie = std::string("mc_session=") + id;
  EXPECT_TRUE(Auth::cookie(("a=b;  " + cookie + "; c=d").c_str(), ticket));
  EXPECT_STREQ(id, ticket);
  EXPECT_FALSE(Auth::cookie(("prefix_" + cookie).c_str(), ticket));
  EXPECT_FALSE(Auth::cookie((cookie + "x").c_str(), ticket));
  EXPECT_FALSE(Auth::cookie("mc_session=123", ticket));
}

TEST(WebOrigin, MatchesExactHostAndHttpPort) {
  EXPECT_TRUE(Auth::allowedOrigin("http://unit", "unit:8765", 80));
  EXPECT_TRUE(Auth::allowedOrigin("http://unit:8080", "unit", 8080));
  EXPECT_TRUE(Auth::allowedOrigin("http://[::1]", "[::1]:8765", 80));
  EXPECT_FALSE(Auth::allowedOrigin("http://unit:8765", "unit:8765", 80));
  EXPECT_FALSE(Auth::allowedOrigin("http://unit.example", "unit:8765", 80));
  EXPECT_FALSE(Auth::allowedOrigin("https://unit", "unit", 80));
  EXPECT_FALSE(Auth::allowedOrigin("http://unit/", "unit", 80));
  EXPECT_FALSE(Auth::allowedOrigin("", "unit", 80));
  EXPECT_FALSE(Auth::allowedOrigin("null", "unit", 80));
  EXPECT_TRUE(Auth::allowedOrigin("https://app", "unit", 80, "https://app"));
  EXPECT_TRUE(Auth::allowedOrigin(nullptr, nullptr, 80, nullptr, true));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
