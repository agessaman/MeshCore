// When a control session is filed, what it asks for, and how a policy answer
// folds into the copy in use. The policy rules follow the plugin's
// tests/test_community.py (gates persist through an outage, a restart and a
// 404; a 404 means defaults and is not stale; only a fetched policy clears a
// switch).

#include <gtest/gtest.h>

#include <string.h>

#include "helpers/poll/PollControlPlan.h"
#include "helpers/poll/PollDecisions.h"

namespace {

const uint32_t kNow = 1800000000;

mesh_poll::ControlNeed need() {
  mesh_poll::ControlNeed n;
  memset(&n, 0, sizeof(n));
  n.enabled = true;
  n.has_url = true;
  n.clock_ok = true;
  n.policy_answered = true;
  return n;
}

mesh_poll::RegistrationState reg() {
  mesh_poll::RegistrationState r;
  memset(&r, 0, sizeof(r));
  return r;
}

mesh_poll::Policy defaults() {
  mesh_poll::Policy p;
  mesh_poll::policyDefaults(p);
  return p;
}

}  // namespace

TEST(PollControlPlan, NothingIsNeededWhenAllIsKnown) {
  EXPECT_FALSE(mesh_poll::controlNeeded(need()));
}

TEST(PollControlPlan, EachTriggerAloneIsEnough) {
  mesh_poll::ControlNeed n = need();
  n.registration_due = true;
  EXPECT_TRUE(mesh_poll::controlNeeded(n));
  n = need();
  n.claim_unanswered = true;
  EXPECT_TRUE(mesh_poll::controlNeeded(n));
  n = need();
  n.gate_closed = true;
  EXPECT_TRUE(mesh_poll::controlNeeded(n));
  n = need();
  n.starting = true;
  EXPECT_TRUE(mesh_poll::controlNeeded(n));
  n = need();
  n.policy_answered = false;
  EXPECT_TRUE(mesh_poll::controlNeeded(n));
  n = need();
  n.target_due = true;
  EXPECT_TRUE(mesh_poll::controlNeeded(n));
  n = need();
  n.manual_due = true;
  EXPECT_TRUE(mesh_poll::controlNeeded(n));
  n = need();
  n.slot_unresolved = true;
  EXPECT_TRUE(mesh_poll::controlNeeded(n));
  n = need();
  n.requests_active = true;
  EXPECT_TRUE(mesh_poll::controlNeeded(n));
  n.enabled = false;
  EXPECT_FALSE(mesh_poll::controlNeeded(n));
}

TEST(PollControlPlan, NeverWithoutSwitchUrlOrClock) {
  mesh_poll::ControlNeed n = need();
  n.target_due = n.registration_due = true;
  n.policy_answered = false;
  n.slot_unresolved = n.requests_active = true;
  mesh_poll::ControlNeed off = n;
  off.enabled = false;
  EXPECT_FALSE(mesh_poll::controlNeeded(off));
  off = n;
  off.has_url = false;
  EXPECT_FALSE(mesh_poll::controlNeeded(off));
  off = n;
  off.clock_ok = false;
  EXPECT_FALSE(mesh_poll::controlNeeded(off));
}

TEST(PollControlPlan, FirstSessionFilesWhileNoClaimCanBeSent) {
  // Boot, key still none: the hold is on because no claim has gone out, and
  // that asks for the session that registers the key. A claim published later
  // is what sets claim_unanswered, so its absence cannot block this one.
  const uint32_t started = kNow;
  mesh_poll::ControlNeed n = need();
  n.policy_answered = false;
  n.registration_due = true;
  n.starting = mesh_poll::startupHold(true, true, started, 0, 0, started);
  n.claim_unanswered = false;
  EXPECT_TRUE(n.starting);
  EXPECT_TRUE(mesh_poll::controlNeeded(n));
}

TEST(PollControlPlan, OneSessionPerPeriod) {
  EXPECT_TRUE(mesh_poll::controlAllowed(false, false, 0, mesh_poll::kControlEveryS));
  EXPECT_FALSE(mesh_poll::controlAllowed(true, false, 0, mesh_poll::kControlEveryS));
  EXPECT_FALSE(mesh_poll::controlAllowed(false, true, 599, mesh_poll::kControlEveryS));
  EXPECT_TRUE(mesh_poll::controlAllowed(false, true, 600, mesh_poll::kControlEveryS));
  EXPECT_FALSE(mesh_poll::controlAllowed(true, true, 6000, mesh_poll::kControlEveryS));
  EXPECT_TRUE(mesh_poll::controlAllowed(false, true, 60, 60));
}

TEST(PollControlPlan, WantsFollowCommunityRegistrationAndSharedKey) {
  EXPECT_EQ(mesh_poll::WANT_POLICY, mesh_poll::controlWants(false, false, false));
  EXPECT_EQ(mesh_poll::WANT_POLICY | mesh_poll::WANT_OWNERS, mesh_poll::controlWants(true, false, false));
  EXPECT_EQ(mesh_poll::WANT_POLICY | mesh_poll::WANT_OWNERS | mesh_poll::WANT_REGISTER | mesh_poll::WANT_SHARED_KEY,
            mesh_poll::controlWants(true, true, true));
}

TEST(PollControlPlan, SharedKeyOnlyWhileTheOwnKeyIsNotUsable) {
  mesh_poll::RegistrationState r = reg();
  // First registration in this session: its 404 brings the shared key along.
  EXPECT_FALSE(mesh_poll::sharedKeyWanted(false, 0, r, true, kNow));
  // Never registered and not registering (no own key): ask for it.
  EXPECT_TRUE(mesh_poll::sharedKeyWanted(false, 0, r, false, kNow));
  // A failed or unsupported registration: ask for it, also alongside a retry.
  mesh_poll::registrationResult(r, 503, false, kNow - 400);
  EXPECT_TRUE(mesh_poll::sharedKeyWanted(false, 0, r, true, kNow));
  mesh_poll::registrationResult(r, 404, false, kNow - 400);
  EXPECT_TRUE(mesh_poll::sharedKeyWanted(false, 0, r, false, kNow));
  // One held and fresh: no.
  EXPECT_FALSE(mesh_poll::sharedKeyWanted(true, kNow - 3600, r, false, kNow));
  // Held for a day: fetched again.
  EXPECT_TRUE(mesh_poll::sharedKeyWanted(true, kNow - mesh_poll::kDay, r, false, kNow));
  // Own key accepted and within its lifetime: no.
  mesh_poll::registrationResult(r, 200, true, kNow - 100);
  EXPECT_FALSE(mesh_poll::sharedKeyWanted(false, 0, r, false, kNow));
  // Its registration lapsed (a day without a renewal): yes.
  EXPECT_TRUE(mesh_poll::sharedKeyWanted(false, 0, r, false, kNow + mesh_poll::kDay));
}

TEST(PollControlPlan, A200ReplacesAndClampsThePolicy) {
  mesh_poll::Policy p = defaults();
  mesh_poll::Policy server = defaults();
  server.paused = true;
  server.direct_s = 60;
  strcpy(server.version, "p1");
  EXPECT_EQ(mesh_poll::POLICY_APPLIED, mesh_poll::applyPolicyAnswer(p, true, 200, server, kNow));
  EXPECT_TRUE(p.paused);
  EXPECT_EQ(mesh_poll::kDirectMinS, p.direct_s);
  EXPECT_STREQ("p1", p.version);
  EXPECT_TRUE(p.ever_fetched);
  EXPECT_EQ(kNow, p.fetched_at);
  EXPECT_EQ(200, p.last_status);
  // Fast mode keeps a one-minute window.
  mesh_poll::Policy q = defaults();
  mesh_poll::applyPolicyAnswer(q, true, 200, server, kNow, true);
  EXPECT_EQ(60U, q.direct_s);
}

TEST(PollControlPlan, GatesPersistThroughAnOutageAndA404) {
  mesh_poll::Policy p = defaults();
  mesh_poll::Policy server = defaults();
  server.paused = true;
  server.observer_blocked = true;
  server.has_version_ok = true;
  server.version_ok = false;
  mesh_poll::applyPolicyAnswer(p, true, 200, server, kNow);
  EXPECT_EQ(mesh_poll::GATE_BLOCKED, mesh_poll::policyGate(p, mesh_poll::kPluginVersion, kNow));
  // CoreScope goes away.
  EXPECT_EQ(mesh_poll::POLICY_KEPT, mesh_poll::applyPolicyAnswer(p, false, 0, defaults(), kNow + 3600));
  EXPECT_EQ(mesh_poll::GATE_BLOCKED, mesh_poll::policyGate(p, mesh_poll::kPluginVersion, kNow + 3600));
  EXPECT_TRUE(p.paused);
  // A 404 doesn't clear them either.
  EXPECT_EQ(mesh_poll::POLICY_NONE, mesh_poll::applyPolicyAnswer(p, false, 404, defaults(), kNow + 7200));
  EXPECT_EQ(mesh_poll::GATE_BLOCKED, mesh_poll::policyGate(p, mesh_poll::kPluginVersion, kNow + 7200));
  // Only a fetched policy clears them.
  mesh_poll::Policy open = defaults();
  open.has_version_ok = true;
  open.version_ok = true;
  mesh_poll::applyPolicyAnswer(p, true, 200, open, kNow + 9000);
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::policyGate(p, mesh_poll::kPluginVersion, kNow + 9000));
}

TEST(PollControlPlan, AGateSavedBeforeARestartHoldsUntilAFetch) {
  mesh_poll::Policy server = defaults();
  server.observer_blocked = true;
  mesh_poll::Policy before = defaults();
  mesh_poll::applyPolicyAnswer(before, true, 200, server, kNow);
  const mesh_poll::SavedGate saved = mesh_poll::savedGateFrom(before, mesh_poll::kPluginVersion);
  // After a reboot nothing is fetched yet: the flash copy rules.
  mesh_poll::Policy after = defaults();
  EXPECT_EQ(mesh_poll::GATE_BLOCKED, mesh_poll::gateInForce(after, saved, mesh_poll::kPluginVersion, kNow));
  mesh_poll::applyPolicyAnswer(after, false, 404, defaults(), kNow);
  EXPECT_EQ(mesh_poll::GATE_BLOCKED, mesh_poll::gateInForce(after, saved, mesh_poll::kPluginVersion, kNow));
  mesh_poll::applyPolicyAnswer(after, true, 200, defaults(), kNow);
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::gateInForce(after, saved, mesh_poll::kPluginVersion, kNow));
  const mesh_poll::SavedGate now_saved = mesh_poll::savedGateFrom(after, mesh_poll::kPluginVersion);
  EXPECT_FALSE(mesh_poll::savedGateEqual(saved, now_saved));
  EXPECT_TRUE(mesh_poll::savedGateEqual(now_saved, mesh_poll::savedGateFrom(after, mesh_poll::kPluginVersion)));
}

TEST(PollControlPlan, PauseLiftsItselfWhenPausedUntilPasses) {
  mesh_poll::Policy server = defaults();
  server.paused = true;
  server.paused_until = kNow + 600;
  mesh_poll::Policy p = defaults();
  mesh_poll::applyPolicyAnswer(p, true, 200, server, kNow);
  const mesh_poll::SavedGate saved = mesh_poll::savedGateFrom(p, mesh_poll::kPluginVersion);
  mesh_poll::applyPolicyAnswer(p, false, 0, defaults(), kNow + 1);   // and CoreScope is down when it ends
  EXPECT_EQ(mesh_poll::GATE_PAUSED, mesh_poll::gateInForce(p, saved, mesh_poll::kPluginVersion, kNow + 599));
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::gateInForce(p, saved, mesh_poll::kPluginVersion, kNow + 600));
  mesh_poll::Policy rebooted = defaults();
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::gateInForce(rebooted, saved, mesh_poll::kPluginVersion, kNow + 601));
}

TEST(PollControlPlan, Policy404UsesDefaultsAndIsNotStale) {
  mesh_poll::Policy p = defaults();
  EXPECT_EQ(mesh_poll::POLICY_NONE, mesh_poll::applyPolicyAnswer(p, false, 404, defaults(), kNow));
  EXPECT_FALSE(p.ever_fetched);
  EXPECT_FALSE(mesh_poll::policyStale(p, kNow + mesh_poll::kDay));
  EXPECT_EQ(3600U, mesh_poll::policyWindow(p, nullptr, 0, kNow));
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::policyGate(p, mesh_poll::kPluginVersion, kNow));
}

TEST(PollControlPlan, StalePolicyDoublesTheWindowOnlyWhenCoreScopeIsUnreachable) {
  mesh_poll::Policy p = defaults();
  mesh_poll::applyPolicyAnswer(p, true, 200, defaults(), kNow);
  mesh_poll::applyPolicyAnswer(p, false, -1, defaults(), kNow + 7 * 3600);
  EXPECT_EQ(7200U, mesh_poll::policyWindow(p, nullptr, 0, kNow + 7 * 3600));
  mesh_poll::applyPolicyAnswer(p, false, 404, defaults(), kNow + 7 * 3600);
  EXPECT_EQ(3600U, mesh_poll::policyWindow(p, nullptr, 0, kNow + 7 * 3600));
}

TEST(PollControlPlan, AnExpiredSharedKeyGoesOnlyWhenItsRenewalFails) {
  EXPECT_FALSE(mesh_poll::sharedKeyUsable(false, kNow, false, kNow));
  EXPECT_TRUE(mesh_poll::sharedKeyUsable(true, kNow - 3600, false, kNow));
  EXPECT_TRUE(mesh_poll::sharedKeyUsable(true, kNow - 3600, true, kNow));   // a failure inside the day changes nothing
  EXPECT_TRUE(mesh_poll::sharedKeyUsable(true, kNow - mesh_poll::kDay, false, kNow));   // renewal not answered yet
  EXPECT_FALSE(mesh_poll::sharedKeyUsable(true, kNow - mesh_poll::kDay, true, kNow));
  EXPECT_EQ(mesh_poll::KEY_NONE, mesh_poll::chooseKey(reg(), mesh_poll::sharedKeyUsable(true, kNow - mesh_poll::kDay, true, kNow), kNow));
}

TEST(PollControlPlan, TheSessionExchangesKeysOnlyAfterAnEncryptedAnswer) {
  using namespace mesh_poll;
  // This session's own answer decides.
  EXPECT_TRUE(sessionExchangesKeys(MODE_UNKNOWN, true, 200, READING_ENCRYPTED));
  EXPECT_TRUE(sessionExchangesKeys(MODE_JSON, true, 200, READING_ENCRYPTED));
  EXPECT_FALSE(sessionExchangesKeys(MODE_UNKNOWN, false, 404, READING_ENCRYPTED));   // a 404 chooses nothing
  EXPECT_FALSE(sessionExchangesKeys(MODE_JSON, false, 404, READING_ENCRYPTED));
  EXPECT_FALSE(sessionExchangesKeys(MODE_ENCRYPTED, true, 200, READING_UNRECOGNIZED));
  EXPECT_FALSE(sessionExchangesKeys(MODE_ENCRYPTED, true, 200, READING_JSON));
  EXPECT_FALSE(sessionExchangesKeys(MODE_UNKNOWN, true, 200, READING_TELEMETRY));
  // Without one, the mode the loop sent.
  EXPECT_FALSE(sessionExchangesKeys(MODE_UNKNOWN, false, 503, READING_ENCRYPTED));
  EXPECT_FALSE(sessionExchangesKeys(MODE_UNKNOWN, false, 0, READING_ENCRYPTED));
  EXPECT_FALSE(sessionExchangesKeys(MODE_JSON, false, -2, READING_ENCRYPTED));
  EXPECT_TRUE(sessionExchangesKeys(MODE_ENCRYPTED, false, -2, READING_ENCRYPTED));
}

TEST(PollControlPlan, TheOperatorSlotWinsOverABrokerMatch) {
  EXPECT_EQ(2, mesh_poll::effectiveClaimSlot(2, 1));
  EXPECT_EQ(2, mesh_poll::effectiveClaimSlot(2, 0));
  EXPECT_EQ(3, mesh_poll::effectiveClaimSlot(0, 3));
  EXPECT_EQ(0, mesh_poll::effectiveClaimSlot(0, 0));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
