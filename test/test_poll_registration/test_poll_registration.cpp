#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "helpers/poll/PollRegistration.h"

namespace {

constexpr uint32_t kTs = 1700000000;

uint8_t g_observer[mesh_poll::kPubKeySize];
uint8_t g_poll[mesh_poll::kPubKeySize];
uint8_t g_prv[32];
uint8_t g_prv64[64];
uint8_t g_sig[64];

void initKeys() {
  for (uint8_t i = 0; i < mesh_poll::kPubKeySize; i++) {
    g_observer[i] = i;
    g_poll[i] = 0xa5;
  }
  for (uint8_t i = 0; i < 32; i++) g_prv[i] = (uint8_t)(32 + i);
  for (uint8_t i = 0; i < 64; i++) {
    g_prv64[i] = i;
    g_sig[i] = i;
  }
}

void expectMessage(const std::string& expected) {
  std::vector<char> roomy(expected.size() + 16, 'X');
  size_t len = mesh_poll::buildRegistrationMessage(roomy.data(), roomy.size(), g_observer, g_poll, kTs);
  ASSERT_EQ(expected.size(), len);
  EXPECT_EQ(expected, std::string(roomy.data(), len));

  std::vector<char> exact(expected.size() + 1 + 8, 'X');
  len = mesh_poll::buildRegistrationMessage(exact.data(), expected.size() + 1, g_observer, g_poll, kTs);
  ASSERT_EQ(expected.size(), len);
  for (size_t i = expected.size() + 1; i < exact.size(); i++) EXPECT_EQ('X', exact[i]);

  std::vector<char> tight(expected.size() + 8, 'X');
  len = mesh_poll::buildRegistrationMessage(tight.data(), expected.size(), g_observer, g_poll, kTs);
  EXPECT_EQ(0u, len);
  for (size_t i = expected.size(); i < tight.size(); i++) EXPECT_EQ('X', tight[i]);
}

void expectBody(const std::string& expected, const uint8_t* prv, size_t prv_len) {
  std::vector<char> roomy(expected.size() + 16, 'X');
  size_t len = mesh_poll::buildRegistrationBody(roomy.data(), roomy.size(), g_observer, g_poll, prv,
                                           prv_len, kTs, g_sig);
  ASSERT_EQ(expected.size(), len);
  EXPECT_EQ(expected, std::string(roomy.data(), len));

  std::vector<char> exact(expected.size() + 1 + 8, 'X');
  len = mesh_poll::buildRegistrationBody(exact.data(), expected.size() + 1, g_observer, g_poll, prv,
                                    prv_len, kTs, g_sig);
  ASSERT_EQ(expected.size(), len);
  for (size_t i = expected.size() + 1; i < exact.size(); i++) EXPECT_EQ('X', exact[i]);

  std::vector<char> tight(expected.size() + 8, 'X');
  len = mesh_poll::buildRegistrationBody(tight.data(), expected.size(), g_observer, g_poll, prv,
                                    prv_len, kTs, g_sig);
  EXPECT_EQ(0u, len);
  for (size_t i = expected.size(); i < tight.size(); i++) EXPECT_EQ('X', tight[i]);
}

TEST(PollRegistration, MessageMatchesPlugin) {
  initKeys();
  expectMessage(
      "corescope-guest-key/v1|000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f|"
      "a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5|1700000000");
}

TEST(PollRegistration, BodyMatchesPlugin) {
  initKeys();
  expectBody(
      "{\"observer_id\": "
      "\"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\", "
      "\"public_key\": "
      "\"a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5\", "
      "\"private_key\": "
      "\"202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f\", "
      "\"timestamp\": 1700000000, \"signature\": "
      "\"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
      "202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f\"}",
      g_prv, sizeof(g_prv));
}

TEST(PollRegistration, BodyAcceptsExpandedPrivateKey) {
  initKeys();
  expectBody(
      "{\"observer_id\": "
      "\"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\", "
      "\"public_key\": "
      "\"a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5\", "
      "\"private_key\": "
      "\"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
      "202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f\", "
      "\"timestamp\": 1700000000, \"signature\": "
      "\"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
      "202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f\"}",
      g_prv64, sizeof(g_prv64));
}

TEST(PollRegistration, NeverUploadsTheRepeatersOwnKey) {
  initKeys();
  char buf[1024];
  memset(buf, 'X', sizeof(buf));
  EXPECT_EQ(0u, mesh_poll::buildRegistrationBody(buf, sizeof(buf), g_observer, g_observer, g_prv,
                                            sizeof(g_prv), kTs, g_sig));
  EXPECT_EQ('X', buf[0]);
}

TEST(PollRegistration, RefusesMissingPieces) {
  initKeys();
  char buf[1024];
  EXPECT_EQ(0u, mesh_poll::buildRegistrationBody(buf, sizeof(buf), g_observer, g_poll, nullptr, 32,
                                            kTs, g_sig));
  EXPECT_EQ(0u, mesh_poll::buildRegistrationBody(buf, sizeof(buf), g_observer, g_poll, g_prv, 0, kTs,
                                            g_sig));
  EXPECT_EQ(0u, mesh_poll::buildRegistrationBody(buf, sizeof(buf), g_observer, g_poll, g_prv, 32, kTs,
                                            nullptr));
  EXPECT_EQ(0u, mesh_poll::buildRegistrationBody(nullptr, sizeof(buf), g_observer, g_poll, g_prv, 32,
                                            kTs, g_sig));
  EXPECT_EQ(0u, mesh_poll::buildRegistrationBody(buf, 0, g_observer, g_poll, g_prv, 32, kTs, g_sig));
  EXPECT_EQ(0u, mesh_poll::buildRegistrationMessage(buf, sizeof(buf), nullptr, g_poll, kTs));
  EXPECT_EQ(0u, mesh_poll::buildRegistrationMessage(buf, sizeof(buf), g_observer, nullptr, kTs));
}

TEST(PollRegistration, RetriesEverySixHoursAfterSuccess) {
  const uint32_t base = kTs;
  mesh_poll::RegistrationState s{false, false, 0, 0, 0};
  EXPECT_TRUE(mesh_poll::registrationDue(s, base));

  mesh_poll::registrationResult(s, 200, true, base);
  EXPECT_TRUE(s.ok);
  EXPECT_FALSE(s.unsupported);
  EXPECT_EQ(base, s.ok_at);
  EXPECT_EQ(base, s.tried_at);
  EXPECT_EQ(200, s.last_status);
  EXPECT_FALSE(mesh_poll::registrationDue(s, base + 21599));
  EXPECT_TRUE(mesh_poll::registrationDue(s, base + 21600));
}

TEST(PollRegistration, RetriesEverySixHoursAfter404) {
  const uint32_t base = kTs;
  mesh_poll::RegistrationState s{false, false, 0, 0, 0};
  mesh_poll::registrationResult(s, 404, false, base);
  EXPECT_FALSE(s.ok);
  EXPECT_TRUE(s.unsupported);
  EXPECT_EQ(0u, s.ok_at);
  EXPECT_FALSE(mesh_poll::registrationDue(s, base + 21599));
  EXPECT_TRUE(mesh_poll::registrationDue(s, base + 21600));
}

TEST(PollRegistration, RetriesFailedAttemptAfterFiveMinutes) {
  const uint32_t base = kTs;
  mesh_poll::RegistrationState s{false, false, 0, 0, 0};
  mesh_poll::registrationResult(s, 0, false, base);
  EXPECT_FALSE(s.ok);
  EXPECT_FALSE(s.unsupported);
  EXPECT_EQ(0, s.last_status);
  EXPECT_FALSE(mesh_poll::registrationDue(s, base + 299));
  EXPECT_TRUE(mesh_poll::registrationDue(s, base + 300));

  mesh_poll::registrationResult(s, 500, false, base + 300);
  EXPECT_EQ(500, s.last_status);
  EXPECT_FALSE(mesh_poll::registrationDue(s, base + 599));
  EXPECT_TRUE(mesh_poll::registrationDue(s, base + 600));
}

TEST(PollRegistration, AFailedRefreshKeepsTheEarlierAnswer) {
  const uint32_t base = kTs;
  mesh_poll::RegistrationState s{false, false, 0, 0, 0};
  mesh_poll::registrationResult(s, 200, true, base);
  mesh_poll::registrationResult(s, 503, false, base + 100);
  EXPECT_TRUE(s.ok);
  EXPECT_EQ(base, s.ok_at);
  EXPECT_EQ(base + 100, s.tried_at);
  EXPECT_FALSE(mesh_poll::registrationDue(s, base + 21699));
  EXPECT_TRUE(mesh_poll::registrationDue(s, base + 21700));
}

TEST(PollRegistration, A200WithoutOkIsAFailure) {
  const uint32_t base = kTs;
  mesh_poll::RegistrationState s{false, false, 0, 0, 0};
  mesh_poll::registrationResult(s, 200, false, base);
  EXPECT_FALSE(s.ok);
  EXPECT_FALSE(s.unsupported);
  EXPECT_EQ(0u, s.ok_at);
  EXPECT_FALSE(mesh_poll::registrationDue(s, base + 299));
  EXPECT_TRUE(mesh_poll::registrationDue(s, base + 300));
}

TEST(PollRegistration, UnsupportedOutlivesLaterFailures) {
  const uint32_t base = kTs;
  mesh_poll::RegistrationState s{false, false, 0, 0, 0};
  mesh_poll::registrationResult(s, 404, false, base);
  mesh_poll::registrationResult(s, 0, false, base + 21600);
  EXPECT_TRUE(s.unsupported);
  EXPECT_FALSE(mesh_poll::registrationDue(s, base + 43199));
  EXPECT_TRUE(mesh_poll::registrationDue(s, base + 43200));
}

TEST(PollRegistration, OwnKeyLastsTwentyFourHours) {
  const uint32_t base = kTs;
  mesh_poll::RegistrationState s{false, false, 0, 0, 0};
  mesh_poll::registrationResult(s, 200, true, base);
  EXPECT_EQ(mesh_poll::KEY_OWN, mesh_poll::chooseKey(s, true, base));
  EXPECT_EQ(mesh_poll::KEY_OWN, mesh_poll::chooseKey(s, false, base + 86399));
  EXPECT_EQ(mesh_poll::KEY_SHARED, mesh_poll::chooseKey(s, true, base + 86400));
  EXPECT_EQ(mesh_poll::KEY_NONE, mesh_poll::chooseKey(s, false, base + 86400));
}

TEST(PollRegistration, ClaimListsNodesOnlyWithAKey) {
  EXPECT_FALSE(mesh_poll::claimMayList(mesh_poll::KEY_NONE));
  EXPECT_TRUE(mesh_poll::claimMayList(mesh_poll::KEY_OWN));
  EXPECT_TRUE(mesh_poll::claimMayList(mesh_poll::KEY_SHARED));
}

TEST(PollRegistration, NoOwnKeyFallsBackToShared) {
  const uint32_t base = kTs;
  mesh_poll::RegistrationState s{false, false, 0, 0, 0};
  EXPECT_EQ(mesh_poll::KEY_SHARED, mesh_poll::chooseKey(s, true, base));
  EXPECT_EQ(mesh_poll::KEY_NONE, mesh_poll::chooseKey(s, false, base));

  mesh_poll::registrationResult(s, 404, false, base);
  EXPECT_EQ(mesh_poll::KEY_SHARED, mesh_poll::chooseKey(s, true, base));
  EXPECT_EQ(mesh_poll::KEY_NONE, mesh_poll::chooseKey(s, false, base));
}

TEST(PollRegistration, NeverTriedIsDueEvenWithStaleFlags) {
  const uint32_t base = kTs;
  mesh_poll::RegistrationState s{true, false, base - 100000, 0, 200};
  EXPECT_TRUE(mesh_poll::registrationDue(s, base));
}

TEST(PollRegistration, FutureStampIsNotDue) {
  const uint32_t base = kTs;
  mesh_poll::RegistrationState s{false, false, 0, base + 100, 0};
  EXPECT_FALSE(mesh_poll::registrationDue(s, base));
  s.ok = true;
  s.ok_at = base + 100;
  EXPECT_FALSE(mesh_poll::registrationDue(s, base));
  EXPECT_EQ(mesh_poll::KEY_OWN, mesh_poll::chooseKey(s, true, base));
}

TEST(PollRegistration, ModeFollowsTheLatestPolicyAnswer) {
  using namespace mesh_poll;
  EXPECT_EQ(MODE_JSON, modeAfterPolicy(MODE_UNKNOWN, true, 200, READING_JSON));
  EXPECT_EQ(MODE_TELEMETRY, modeAfterPolicy(MODE_ENCRYPTED, true, 200, READING_TELEMETRY));
  EXPECT_EQ(MODE_ENCRYPTED, modeAfterPolicy(MODE_JSON, true, 200, READING_ENCRYPTED));  // field dropped
  // An unknown format stops polling, whatever the mode was.
  EXPECT_EQ(MODE_UNKNOWN, modeAfterPolicy(MODE_JSON, true, 200, READING_UNRECOGNIZED));
  EXPECT_EQ(MODE_UNKNOWN, modeAfterPolicy(MODE_ENCRYPTED, true, 200, READING_UNRECOGNIZED));
  // A 404 is never a reason to start uploading keys: it keeps the mode in force.
  EXPECT_EQ(MODE_UNKNOWN, modeAfterPolicy(MODE_UNKNOWN, false, 404, READING_ENCRYPTED));
  EXPECT_EQ(MODE_JSON, modeAfterPolicy(MODE_JSON, false, 404, READING_JSON));
  EXPECT_EQ(MODE_ENCRYPTED, modeAfterPolicy(MODE_ENCRYPTED, false, 404, READING_ENCRYPTED));
  // A failed fetch keeps whatever was selected, unknown included.
  EXPECT_EQ(MODE_UNKNOWN, modeAfterPolicy(MODE_UNKNOWN, false, 503, READING_ENCRYPTED));
  EXPECT_EQ(MODE_JSON, modeAfterPolicy(MODE_JSON, false, -2, READING_ENCRYPTED));
  EXPECT_EQ(MODE_ENCRYPTED, modeAfterPolicy(MODE_ENCRYPTED, false, 0, READING_JSON));
}

TEST(PollRegistration, KeysAreExchangedOnlyOnTheEncryptedPath) {
  using namespace mesh_poll;
  EXPECT_FALSE(keyExchangeAllowed(MODE_UNKNOWN));
  EXPECT_TRUE(keyExchangeAllowed(MODE_ENCRYPTED));
  EXPECT_FALSE(keyExchangeAllowed(MODE_JSON));
  EXPECT_FALSE(keyExchangeAllowed(MODE_TELEMETRY));
  EXPECT_TRUE(registrationWanted(true, true, MODE_UNKNOWN));     // the session decides
  EXPECT_TRUE(registrationWanted(true, true, MODE_ENCRYPTED));
  EXPECT_FALSE(registrationWanted(true, true, MODE_JSON));
  EXPECT_FALSE(registrationWanted(true, false, MODE_ENCRYPTED));  // no upload without consent
  EXPECT_FALSE(registrationWanted(false, true, MODE_ENCRYPTED));
}

TEST(PollRegistration, OwnKeyInJsonModeNeedsNoRegistrationOrConsent) {
  using namespace mesh_poll;
  const RegistrationState none{false, false, 0, 0, 0};
  EXPECT_EQ(KEY_DEVICE, chooseKeyForMode(MODE_JSON, true, true, none, false, kTs));
  EXPECT_EQ(KEY_DEVICE, chooseKeyForMode(MODE_TELEMETRY, true, true, none, true, kTs));
  EXPECT_EQ(KEY_NONE, chooseKeyForMode(MODE_JSON, false, true, none, true, kTs));
  EXPECT_TRUE(deviceKeyAllowed(MODE_JSON));
  EXPECT_TRUE(deviceKeyAllowed(MODE_TELEMETRY));
  EXPECT_FALSE(deviceKeyAllowed(MODE_UNKNOWN));
  EXPECT_FALSE(deviceKeyAllowed(MODE_ENCRYPTED));
  EXPECT_FALSE(uploadKeyAllowed(false, MODE_UNKNOWN));
  EXPECT_FALSE(uploadKeyAllowed(false, MODE_ENCRYPTED));
  EXPECT_TRUE(uploadKeyAllowed(true, MODE_UNKNOWN));
  EXPECT_TRUE(uploadKeyAllowed(true, MODE_ENCRYPTED));
  // The uploadable key is never made in a JSON mode, consent or not.
  EXPECT_FALSE(uploadKeyAllowed(true, MODE_JSON));
  EXPECT_FALSE(uploadKeyAllowed(true, MODE_TELEMETRY));
}

TEST(PollRegistration, NoKeyBeforeTheModeIsKnown) {
  using namespace mesh_poll;
  const RegistrationState ok{true, false, kTs, kTs, 200};
  EXPECT_EQ(KEY_NONE, chooseKeyForMode(MODE_UNKNOWN, true, true, ok, true, kTs));
  // The encrypted path is exactly chooseKey.
  EXPECT_EQ(chooseKey(ok, true, kTs), chooseKeyForMode(MODE_ENCRYPTED, true, true, ok, true, kTs));
  const RegistrationState none{false, false, 0, 0, 0};
  EXPECT_EQ(KEY_SHARED, chooseKeyForMode(MODE_ENCRYPTED, true, true, none, true, kTs));
  EXPECT_EQ(KEY_NONE, chooseKeyForMode(MODE_ENCRYPTED, true, true, none, false, kTs));
  // Without consent the encrypted path polls under no key; a JSON mode does not need it.
  EXPECT_EQ(KEY_NONE, chooseKeyForMode(MODE_ENCRYPTED, true, false, ok, true, kTs));
  EXPECT_EQ(KEY_DEVICE, chooseKeyForMode(MODE_JSON, true, false, none, false, kTs));
}

TEST(PollRegistration, LeavingJsonModeVoidsTheRegistration) {
  using namespace mesh_poll;
  EXPECT_TRUE(registrationVoided(MODE_JSON, MODE_ENCRYPTED));
  EXPECT_TRUE(registrationVoided(MODE_TELEMETRY, MODE_ENCRYPTED));
  EXPECT_FALSE(registrationVoided(MODE_JSON, MODE_TELEMETRY));
  EXPECT_FALSE(registrationVoided(MODE_ENCRYPTED, MODE_JSON));
  EXPECT_FALSE(registrationVoided(MODE_ENCRYPTED, MODE_ENCRYPTED));
  EXPECT_FALSE(registrationVoided(MODE_UNKNOWN, MODE_ENCRYPTED));
}

TEST(PollRegistration, LocalModeNeedsPollingOnABlankUrlAndASlot) {
  using namespace mesh_poll;
  EXPECT_TRUE(localModeActive(true, false, 2));
  EXPECT_FALSE(localModeActive(false, false, 2));
  EXPECT_FALSE(localModeActive(true, true, 2));
  EXPECT_FALSE(localModeActive(true, false, 0));
  // Local mode runs as telemetry: the own key is usable without consent or registration.
  RegistrationState none{false, false, 0, 0, 0};
  EXPECT_TRUE(deviceKeyAllowed(MODE_TELEMETRY));
  EXPECT_EQ(chooseKeyForMode(MODE_TELEMETRY, true, false, none, false, 0), KEY_DEVICE);
  EXPECT_FALSE(registrationWanted(true, true, MODE_TELEMETRY));
}

}  // namespace

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
