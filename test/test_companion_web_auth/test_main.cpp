#include <gtest/gtest.h>
#define ENABLE_COMPANION_WS
#define WITH_MQTT_BRIDGE
#include <helpers/esp32/TcpListenerPorts.h>
#include "../../examples/companion_radio/CompanionWebAuth.h"
#include "../../examples/companion_radio/CompanionWebRequest.h"

using Auth = CompanionWebAuth;
using Result = Auth::Result;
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
  Token id, ticket, owner;

  void login(Token& session) {
    ASSERT_EQ(Result::Ok, auth.login(now, password, password, strlen(password), session, retry));
    ASSERT_EQ(32u, strlen(session));
    ASSERT_EQ(32u, strspn(session, "0123456789abcdef"));
  }
};

TEST_F(WebAuth, IdleExpiryRefreshesAcrossWrap) {
  login(id);
  now += 86399999;
  EXPECT_EQ(Result::Ok, auth.session(now, id));
  EXPECT_EQ(Result::Denied, auth.session(now + 86400000, id));
  EXPECT_EQ(Result::Denied, auth.session(now, ""));
}

TEST_F(WebAuth, TicketsExpireOrAreConsumedOnce) {
  login(id);
  ASSERT_EQ(Result::Ok, auth.session(now, id, &ticket));
  EXPECT_FALSE(auth.consume(now, "", owner));
  EXPECT_FALSE(auth.consume(now, id, owner));
  EXPECT_TRUE(auth.consume(now + 29999, ticket, owner));
  EXPECT_FALSE(auth.consume(now + 29999, ticket, owner));
  now += 30000;
  ASSERT_EQ(Result::Ok, auth.session(now, id, &ticket));
  EXPECT_FALSE(auth.consume(now + 30000, ticket, owner));
}

TEST_F(WebAuth, RevocationIncludesOutstandingTickets) {
  Token other, otherTicket;
  login(id);
  login(other);
  ASSERT_EQ(Result::Ok, auth.session(now, id, &ticket));
  ASSERT_EQ(Result::Ok, auth.session(now, other, &otherTicket));
  auth.logout(id);
  EXPECT_FALSE(auth.consume(now, ticket, owner));
  EXPECT_EQ(Result::Denied, auth.session(now, id));
  EXPECT_EQ(Result::Ok, auth.session(now, other));
  auth.reset();
  EXPECT_FALSE(auth.consume(now, otherTicket, owner));
  EXPECT_EQ(Result::Denied, auth.session(now, other));
}

TEST_F(WebAuth, FullTableEvictsLeastRecentlyUsedSession) {
  login(id);
  ASSERT_EQ(Result::Ok, auth.session(now, id, &ticket));
  Token others[3], next;
  for (auto& other : others) {
    now += 50;
    login(other);
  }
  now += 50;
  ASSERT_TRUE(auth.consume(now, ticket, owner));
  EXPECT_STREQ(id, owner);
  ASSERT_EQ(Result::Ok, auth.session(now, others[0], &ticket));
  ASSERT_EQ(Result::Ok, auth.session(now + 10, others[1]));
  ASSERT_EQ(Result::Ok, auth.session(now + 10, others[2]));
  ASSERT_EQ(Result::Ok, auth.session(now + 10, id));
  now += 50;
  EXPECT_EQ(Result::Denied, auth.login(now, password, "my secreT", 9, next, retry));
  now += 50;
  login(next);
  // The oldest session goes, along with its outstanding ticket.
  EXPECT_EQ(Result::Denied, auth.session(now, others[0]));
  EXPECT_FALSE(auth.consume(now, ticket, owner));
  for (auto* kept : {&id, &others[1], &others[2], &next}) EXPECT_EQ(Result::Ok, auth.session(now, *kept));
}

TEST_F(WebAuth, ReclaimsExpiredTicketsWithoutEvictingLiveOnes) {
  login(id);
  Token tickets[4];
  for (auto& token : tickets) {
    ASSERT_EQ(Result::Ok, auth.session(now, id, &token));
    EXPECT_EQ(32u, strlen(token));
    EXPECT_EQ(32u, strspn(token, "0123456789abcdef"));
    now += 50;
  }
  EXPECT_EQ(Result::Full, auth.session(now, id, &ticket));
  now += 29800;
  EXPECT_EQ(Result::Ok, auth.session(now, id, &ticket));
  EXPECT_FALSE(auth.consume(now, tickets[0], owner));
  for (int i = 1; i < 4; ++i) EXPECT_TRUE(auth.consume(now, tickets[i], owner));
  EXPECT_TRUE(auth.consume(now, ticket, owner));
}

TEST_F(WebAuth, BusyUpgradeAndUnrelatedLogoutKeepOriginalOwner) {
  Token other;
  login(id);
  login(other);
  ASSERT_EQ(Result::Ok, auth.session(now, id, &ticket));
  ASSERT_TRUE(auth.consume(now, ticket, owner));
  auth.bindSocket(owner, 1);
  ASSERT_EQ(Result::Ok, auth.session(now, other, &ticket));
  ASSERT_TRUE(auth.consume(now, ticket, owner));
  auth.bindSocket(owner, 1);
  auth.logout(other);
  EXPECT_FALSE(auth.socketRevoked(1));
  auth.logout(id);
  EXPECT_TRUE(auth.socketRevoked(1));
  EXPECT_FALSE(auth.socketRevoked(2));
}

TEST_F(WebAuth, RevocationBeforeConnectSurvivesSlotReuse) {
  login(id);
  ASSERT_EQ(Result::Ok, auth.session(now, id, &ticket));
  ASSERT_TRUE(auth.consume(now, ticket, owner));
  auth.logout(id);
  login(id);
  auth.bindSocket(owner, 1);
  EXPECT_TRUE(auth.socketRevoked(1));
  auth.bindSocket(id, 3);
  EXPECT_FALSE(auth.socketRevoked(3));
  auth.reset();
  EXPECT_TRUE(auth.socketRevoked(3));
}

TEST_F(WebAuth, SocketExpiresAfterLastAuthenticatedRequest) {
  login(id);
  ASSERT_EQ(Result::Ok, auth.session(now, id, &ticket));
  ASSERT_TRUE(auth.consume(now, ticket, owner));
  auth.bindSocket(owner, 1);
  now += 86399999;
  EXPECT_EQ(Result::Ok, auth.session(now, id));
  auth.expire(now + 86399999);
  EXPECT_FALSE(auth.socketRevoked(1));
  auth.expire(now + 86400000);
  EXPECT_TRUE(auth.socketRevoked(1));
}

TEST_F(WebAuth, ConnectedSocketKeepsItsSessionAlive) {
  login(id);
  auth.bindSocket(id, 1);
  for (int hour = 0; hour < 48; ++hour) {
    now += 3600000;
    auth.refreshSocket(now, 1);
    auth.expire(now);
    ASSERT_FALSE(auth.socketRevoked(1));
  }
  // Logins elsewhere evict each other before the session in use.
  Token other;
  for (int i = 0; i < 8; ++i) {
    now += 1000;
    auth.refreshSocket(now, 1);
    login(other);
  }
  EXPECT_FALSE(auth.socketRevoked(1));
  now += 86400000;
  auth.refreshSocket(now, 2);
  auth.expire(now);
  EXPECT_TRUE(auth.socketRevoked(1));
}

TEST_F(WebAuth, LockoutDoublesCapsAndResets) {
  for (unsigned seconds : {0, 0, 0, 0, 5, 10, 20, 40, 80, 160, 300, 300}) {
    ASSERT_EQ(seconds ? Result::Locked : Result::Denied, auth.login(now, password, "my secreT", 9, id, retry));
    EXPECT_EQ(seconds, retry);
    if (seconds) {
      now += seconds * 1000;
      EXPECT_EQ(Result::Locked, auth.login(now - 1, password, password, 9, id, retry));
      EXPECT_EQ(1u, retry);
    }
  }
  login(id);
  EXPECT_EQ(Result::Denied, auth.login(now, password, "my secre", 8, id, retry));
  EXPECT_EQ(0u, retry);
}

TEST_F(WebAuth, RequiresExactPasswordAndValidLength) {
  char longest[65] = {};
  memset(longest, 'z', 64);
  EXPECT_EQ(Result::Denied, auth.login(now, longest, longest, 65, id, retry));
  EXPECT_EQ(Result::Denied, auth.login(now, longest, longest, 63, id, retry));
  EXPECT_EQ(Result::Ok, auth.login(now, longest, longest, 64, id, retry));
  char empty[65] = {};
  EXPECT_EQ(Result::Denied, auth.login(now, empty, "", 0, id, retry));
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

static int check(const char* host, const char* origin, unsigned port = 80, bool post = true,
                 const char* protocol = nullptr, bool any = false) {
  return CompanionWebRequest::check(host, "192.0.2.10", "meshcore_unit.local", "radio",
      port, port == COMPANION_WS_PORT ? COMPANION_HTTP_PORT : port, post,
      port == COMPANION_WS_PORT, origin, protocol, "http://extra", any);
}

TEST(WebRequest, ObserverAllowsAddressReuseForBothListeners) {
  EXPECT_EQ(80, COMPANION_HTTP_PORT);
  EXPECT_EQ(8765, COMPANION_WS_PORT);
  EXPECT_TRUE(TcpListenerPorts::reuseAddress(COMPANION_HTTP_PORT));
  EXPECT_TRUE(TcpListenerPorts::reuseAddress(COMPANION_WS_PORT));
  EXPECT_TRUE(TcpListenerPorts::reuseAddress(80));
  EXPECT_FALSE(TcpListenerPorts::reuseAddress(5000));
  EXPECT_FALSE(TcpListenerPorts::reuseAddress(0));
}

TEST(WebRequest, RejectsDuplicateOrTruncatedHeaders) {
  struct Header {
    std::string key, text;
    const std::string& name() const { return key; }
    const std::string& value() const { return text; }
  };
  using CompanionWebRequest::uniqueHeader;
  std::vector<Header> headers{{"Host", "radio"}, {"origin", std::string("bad\0value", 9)},
                              {"Sec-WebSocket-Protocol", "meshcore-companion-v1"}};
  EXPECT_STREQ("radio", uniqueHeader(headers, "HOST"));
  EXPECT_EQ(nullptr, uniqueHeader(headers, "Origin"));
  EXPECT_STREQ("meshcore-companion-v1", uniqueHeader(headers, "sec-websocket-protocol"));
  headers.push_back({"Cookie", ""});
  EXPECT_EQ(nullptr, uniqueHeader(headers, "Cookie"));
  headers.push_back({"host", "radio"});
  headers.push_back({"SEC-WEBSOCKET-PROTOCOL", "meshcore-companion-v1"});
  EXPECT_EQ(nullptr, uniqueHeader(headers, "Host"));
  EXPECT_EQ(nullptr, uniqueHeader(headers, "Sec-WebSocket-Protocol"));
}

TEST(WebRequest, UsesSelectedEthernetWithoutWifiAndRejectsSetupAp) {
  using CompanionWebRequest::listenerAddress;
  EXPECT_EQ(0u, listenerAddress({NetworkMedium::None, 123, 0}, true));
  EXPECT_EQ(0u, listenerAddress({NetworkMedium::WiFi, 123, 0}, false));
  EXPECT_EQ(0u, listenerAddress({NetworkMedium::WiFi, 0, 0}, true));
  EXPECT_EQ(123u, listenerAddress({NetworkMedium::WiFi, 123, 0}, true));
  EXPECT_EQ(0u, listenerAddress({NetworkMedium::Ethernet, 0, 0}, false));
  EXPECT_EQ(123u, listenerAddress({NetworkMedium::Ethernet, 123, 0}, false));
  EXPECT_EQ(123u, listenerAddress({NetworkMedium::Ethernet, 123, 0}, true));
}

TEST(WebRequest, MissingListenerAndUiHaveIndependentResponses) {
  using CompanionWebRequest::availability;
  EXPECT_EQ(404, availability("/", false, true));
  EXPECT_EQ(0, availability("/", true, false));
  for (auto path : {"/api/session", "/api/ws-ticket"}) {
    EXPECT_EQ(503, availability(path, true, false));
    EXPECT_EQ(0, availability(path, false, true));
  }
  EXPECT_EQ(0, availability("/api/login", false, false));
  EXPECT_EQ(0, availability("/api/logout", false, false));
}

TEST(WebRequest, ChecksHostOnEveryRoute) {
  char name[64];
  CompanionWebRequest::buildMdnsName("U n!it", name);
  EXPECT_STREQ("meshcore_Unit", name);
  EXPECT_EQ(0, check("meshcore_Unit.local", nullptr, 80, false));
  EXPECT_EQ(0, check("192.0.2.10:8080", nullptr, 8080, false));
  EXPECT_EQ(0, check("radio", nullptr, 80, false));
  for (auto host : {"", "radio:80", "radio:8080", "radio.", "unit.local", "radio.example",
                    "192.0.2.10@radio", "192.0.2.10:80", "meshcore_Unit.local.attacker"}) {
    EXPECT_EQ(421, check(host, nullptr, 80, false));
    EXPECT_EQ(421, check(host, "http://extra", 80, true, nullptr, true));
  }
  EXPECT_EQ(421, check(nullptr, nullptr, 80, false));
  EXPECT_EQ(421, check("radio", "http://radio:8080", 8080));
  EXPECT_EQ(421, check("radio:08080", "http://radio:8080", 8080));
}

TEST(WebRequest, RequiresOriginOnPostsIncludingLogin) {
  EXPECT_EQ(0, check("radio", "http://radio"));
  EXPECT_EQ(0, check("meshcore_Unit.local:8080", "http://meshcore_unit.local:8080", 8080));
  EXPECT_EQ(0, check("192.0.2.10", "http://extra"));
  EXPECT_EQ(0, check("radio", "http://other", 80, true, nullptr, true));
  EXPECT_EQ(403, check("radio", nullptr));
  EXPECT_EQ(403, check("radio:8080", "http://radio", 8080));
  for (auto origin : {"", "null", "http://radio:80", "http://radio/", "https://radio", "http://extra/",
                      "http://radio.example", "http://radio:8080", "http://192.0.2.10"}) {
    EXPECT_EQ(403, check("radio", origin));
  }
}

TEST_F(WebAuth, OnlyExactProtocolAndUiOriginReachTicketConsumption) {
  login(id);
  ASSERT_EQ(Result::Ok, auth.session(now, id, &ticket));
  auto upgrade = [&](const char* protocol, const char* origin, bool any = false) {
    int status = check("radio:8765", origin, 8765, false, protocol, any);
    if (status) return status;
    return auth.consume(now, ticket, owner) ? 101 : 401;
  };
  const char* valid = "meshcore-companion-v1";
  const char* ui = "http://radio";
  EXPECT_EQ(401, upgrade(nullptr, ui));
  EXPECT_EQ(401, upgrade("meshcore-companion-v1, other", ui));
  EXPECT_EQ(401, upgrade("other, meshcore-companion-v1", ui, true));
  EXPECT_EQ(401, upgrade("meshcore-companion-v1, meshcore-companion-v1", ui));
  EXPECT_EQ(401, upgrade(valid, nullptr));
  EXPECT_EQ(401, upgrade(valid, "http://radio:8765"));
  EXPECT_EQ(401, upgrade(valid, "http://radio:8080"));
  EXPECT_EQ(421, check("other:8765", ui, 8765, false, valid, true));
  EXPECT_EQ(101, upgrade(valid, ui));
  EXPECT_STREQ(id, owner);
  EXPECT_EQ(401, upgrade(valid, ui, true));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
