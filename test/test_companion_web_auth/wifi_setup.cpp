#include <gtest/gtest.h>
#define ENABLE_WIFI_INTERFACE
#include <helpers/CompanionNodePrefs.h>
#define WITH_MQTT_BRIDGE
#include <helpers/MQTTPrefsStorage.h>
#include "../../examples/companion_radio/CompanionWifiSetup.h"

using Setup = CompanionWifiSetup;
using State = Setup::State;

TEST(WifiSetupPolicy, AutoOnlyWhenUnconfiguredAndEnabledOnWifiBoards) {
  for (bool configured : {false, true}) {
    for (bool enabled : {false, true}) {
      for (bool ethernet : {false, true}) {
        EXPECT_EQ(!configured && enabled && !ethernet, Setup::enter(false, configured, enabled, ethernet));
        EXPECT_TRUE(Setup::enter(true, configured, enabled, ethernet));
      }
    }
  }
}

class WifiSetup : public ::testing::Test {
protected:
  CompanionWifiSetup trial;
  CompanionWebAuth auth{[]() -> uint32_t { return 123; }};
  uint32_t now = UINT32_MAX - 100;
  unsigned retry = 0;
  char stored[65] = "web password";
  NodePrefs plain;
  struct Observer {
    MQTTPrefs prefs = {};
    int saves = 0;
    bool ok = true;
    auto* getObserverPrefs() { return &prefs; }
    bool saveObserverPrefs() { ++saves; return ok; }
  } observer;

  void SetUp() override {
    strcpy(plain.wifi_ssid, "old");
    strcpy(plain.wifi_pwd, "old secret");
    plain.wifi_enabled = 0;
    strcpy(observer.prefs.wifi_ssid, "previous");
    strcpy(observer.prefs.wifi_password, "previous secret");
    observer.prefs.mqtt_slot_port[0] = 8883;
  }

  int submit(std::string web = "web password", std::string ssid = "new",
             std::string password = "new secret", size_t limit = 31) {
    return trial.submit(now, auth, stored, {web.data(), web.size()}, {ssid.data(), ssid.size()},
                        {password.data(), password.size()}, limit, retry);
  }

  void join() {
    ASSERT_EQ(202, submit());
    trial.startJoin(now);
    now += 4000;
  }
};

TEST_F(WifiSetup, RefusesMissingPasswordAndEnforcesWebLockoutBeforeTryingCredentials) {
  EXPECT_EQ(401, submit(""));
  for (int i = 0; i < 3; ++i) EXPECT_EQ(401, submit("incorrect"));
  EXPECT_EQ(429, submit("incorrect"));
  EXPECT_EQ(5u, retry);
  EXPECT_EQ(429, submit());
  EXPECT_EQ(State::Ready, trial.state());
  trial.startJoin(now);
  EXPECT_FALSE(trial.saveObserver(observer));
  trial.poll(now, auth, true, [&]() { return trial.saveObserver(observer); });
  EXPECT_EQ(0, observer.saves);
  now += 5000;
  stored[0] = 0;
  EXPECT_EQ(503, submit());
}

TEST_F(WifiSetup, RejectsTruncationAndEmbeddedNuls) {
  const std::string longest(32, 'a');
  EXPECT_EQ(400, submit(stored, ""));
  EXPECT_EQ(400, submit(stored, longest));
  EXPECT_EQ(400, submit(stored, std::string("x\0y", 3)));
  EXPECT_EQ(400, submit(stored, "network", std::string("12345678\0", 9)));
  EXPECT_EQ(400, submit(stored, "network", std::string(64, 'x')));
  EXPECT_EQ(400, submit(stored, "network", "short"));
  EXPECT_EQ(202, submit(stored, longest, "", 32));
  trial.startJoin(now);
  trial.poll(now, auth, true, [&]() { return trial.saveCompanion(plain, [] { return true; }); });
  EXPECT_EQ(longest, plain.wifi_ssid);
  EXPECT_STREQ("", plain.wifi_pwd);
  EXPECT_EQ(1, plain.wifi_enabled);
  EXPECT_EQ(0, observer.saves);
}

TEST_F(WifiSetup, WrongWifiPasswordDoesNotSaveAndCanRetryAcrossMillisWrap) {
  join();
  EXPECT_EQ(409, submit());
  trial.poll(now, auth, false, [&]() { return trial.saveObserver(observer); });
  EXPECT_EQ(State::Joining, trial.state());
  now += 21000;
  trial.poll(now, auth, false, [&]() { return trial.saveObserver(observer); });
  EXPECT_EQ(State::Failed, trial.state());
  EXPECT_STREQ("", trial.password());
  EXPECT_EQ(0, observer.saves);
  EXPECT_FALSE(trial.shouldRestart(now, true, now - 599999));
  EXPECT_TRUE(trial.shouldRestart(now, true, now - 600000));
  EXPECT_FALSE(trial.shouldRestart(now, false, now - 600000));
  join();
  EXPECT_FALSE(trial.shouldRestart(now, true, now - 600000));
  for (int i = 0; i < 2; ++i) {
    trial.poll(now, auth, true, [&]() { return trial.saveObserver(observer); });
  }
  EXPECT_EQ(1, observer.saves);
  EXPECT_STREQ("new", observer.prefs.wifi_ssid);
  EXPECT_STREQ("new secret", observer.prefs.wifi_password);
  EXPECT_EQ(8883, observer.prefs.mqtt_slot_port[0]);
  EXPECT_STREQ("old", plain.wifi_ssid);
  EXPECT_EQ(State::Joined, trial.state());
  EXPECT_EQ(409, submit());
  EXPECT_FALSE(trial.shouldRestart(now + 29999, true, now - 600000));
  EXPECT_TRUE(trial.shouldRestart(now + 30000, false, now));
}

TEST_F(WifiSetup, RevokingWebAccessDuringDhcpBlocksSave) {
  join();
  auth.reset();
  trial.poll(now, auth, true, [&]() { return trial.saveObserver(observer); });
  EXPECT_EQ(0, observer.saves);
  EXPECT_EQ(State::SaveFailed, trial.state());
}

TEST_F(WifiSetup, FailedWritesRestoreActiveCredentialsAndKeepPortalOpen) {
  join();
  observer.ok = false;
  trial.poll(now, auth, true, [&]() { return trial.saveObserver(observer); });
  EXPECT_EQ(State::SaveFailed, trial.state());
  EXPECT_EQ(1, observer.saves);
  EXPECT_STREQ("previous", observer.prefs.wifi_ssid);
  EXPECT_STREQ("previous secret", observer.prefs.wifi_password);
  join();
  trial.poll(now, auth, true, [&]() { return trial.saveCompanion(plain, [] { return false; }); });
  EXPECT_EQ(State::SaveFailed, trial.state());
  EXPECT_STREQ("old", plain.wifi_ssid);
  EXPECT_STREQ("old secret", plain.wifi_pwd);
  EXPECT_FALSE(plain.wifi_enabled);
}

TEST(WifiSetupPolicy, DnsRepliesOnlyToSingleCompleteQuestionsAndClearsEdns) {
  uint8_t q[300] = {3, 4, 1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 3, 'a', 'b', 'c', 0, 0, 1, 0, 1};
  uint8_t ip[] = {192, 168, 4, 1};
  for (size_t n = 0; n < 21; ++n) EXPECT_EQ(0u, captiveDnsReply(q, n, ip));
  q[5] = 2;
  EXPECT_EQ(0u, captiveDnsReply(q, 21, ip));
  q[5] = 1;
  q[12] = 0xc0;
  EXPECT_EQ(0u, captiveDnsReply(q, 21, ip));
  q[12] = 3;
  q[18] = 28;
  EXPECT_EQ(21u, captiveDnsReply(q, 32, ip));
  EXPECT_EQ(0, q[7]);
  EXPECT_EQ(0, q[11]);
  q[2] = 1;
  q[18] = 1;
  EXPECT_EQ(37u, captiveDnsReply(q, 21, ip));
  EXPECT_EQ(0x85, q[2]);
  EXPECT_EQ(1, q[7]);
  EXPECT_EQ(0, memcmp(q + 33, ip, 4));
  EXPECT_EQ(0u, captiveDnsReply(q, 37, ip));
}

TEST_F(WifiSetup, PlainCredentialsSurvivePreferencesRoundTrip) {
  struct Image : Stream {
    std::string bytes;
    size_t pos = 0;
    size_t write(uint8_t c) override { bytes += char(c); return 1; }
    size_t print(double value, int) override { return Print::print(std::to_string(value).c_str()); }
    int available() override { return bytes.size() - pos; }
    int read() override { return available() ? uint8_t(bytes[pos++]) : -1; }
  } image;
  strcpy(plain.node_name, "Pine");
  const std::string name = "Lab \"2\" & café";
  const std::string pwd(63, '\\');
  ASSERT_EQ(202, submit(stored, name, pwd, sizeof(plain.wifi_ssid) - 1));
  trial.startJoin(now);
  trial.poll(now, auth, true, [&]() {
    return trial.saveCompanion(plain, [&]() { return plain.saveSerial(image); });
  });
  NodePrefs loaded;
  ASSERT_TRUE(loaded.loadSerial(image)) << image.bytes;
  EXPECT_STREQ("Pine", loaded.node_name);
  EXPECT_EQ(name, loaded.getWifiSSID());
  EXPECT_EQ(pwd, loaded.wifi_pwd);
  EXPECT_TRUE(loaded.wifi_enabled);
}
