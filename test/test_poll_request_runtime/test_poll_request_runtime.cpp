#include <gtest/gtest.h>
#include <helpers/poll/PollExchange.h>
#include <helpers/poll/PollRequestRuntime.h>

#include <vector>

namespace {
mesh_poll::RequestedTarget target() {
  mesh_poll::RequestedTarget t = {};
  t.held = true;
  t.pub[0] = 0x21;
  t.envelope.present = true;
  t.envelope.ver = 7;
  t.envelope.epk[0] = 0x31;
  return t;
}
void seal(mesh_poll::RequestedTarget& t, const uint8_t secret[32], const uint8_t observer[32]) {
  ASSERT_TRUE(mesh_poll::sealPwEnvelope(secret, observer, t.pub, t.envelope.epk, t.envelope.ver,
                                 (const uint8_t*)"guest", 5, t.envelope.ct, t.envelope.tag));
}
bool zero(const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; i++) if (p[i]) return false;
  return true;
}

const uint32_t kNow = 200000;

mesh_poll::TargetState session() {
  mesh_poll::TargetState state = {};
  state.logged_in_at = 1000;
  state.login_checked_at = kNow - 60;
  state.learned_pw = mesh_poll::LEARNED_HELLO;
  state.key_login_fails = 4;
  state.code = mesh_poll::CODE_OK;
  state.route_sent_at = kNow - 60;
  state.status_checked_at = kNow;
  return state;
}

void expectSessionKept(const mesh_poll::TargetState& state) {
  EXPECT_EQ(1000u, state.logged_in_at);
  EXPECT_EQ(kNow - 60, state.login_checked_at);
  EXPECT_EQ(mesh_poll::LEARNED_HELLO, state.learned_pw);
}

mesh_poll::RequestedEnvelopeEffect applyEnvelope(mesh_poll::TargetState& state, const mesh_poll::PwEnvelope& before,
                                            const mesh_poll::PwEnvelope& after) {
  const mesh_poll::RequestedEnvelopeEffect effect = mesh_poll::requestedEnvelopeEffect(before, after);
  if (effect.reset_login_fails) state.key_login_fails = 0;
  return effect;
}

struct ExchangeTrace {
  std::vector<uint8_t> acts;
  std::vector<uint8_t> pws;
};

void driveExchange(mesh_poll::PollExchange& exchange, mesh_poll::TargetState& state, const mesh_poll::ExchangeConfig& cfg,
                   uint32_t now, bool answer_data, bool answer_login, ExchangeTrace& trace) {
  mesh_poll::Step step = exchange.start(state, cfg, now);
  for (int guard = 0; guard < 40 && step.act != mesh_poll::ACT_FINISH; guard++) {
    if (mesh_poll::isNoChange(step)) break;
    if (step.act != mesh_poll::ACT_WAIT) {
      trace.acts.push_back(step.act);
      if (step.act == mesh_poll::ACT_SEND_LOGIN) trace.pws.push_back(step.pw);
      step = exchange.onEvent(state, mesh_poll::EV_TX_DONE, false, now);
      continue;
    }
    if (answer_login && exchange.expectsLogin() && !exchange.result().login_answered) {
      step = exchange.onEvent(state, mesh_poll::EV_LOGIN_GUEST, false, now);
      continue;
    }
    if (answer_data && exchange.expectsData() && !exchange.result().got_reply) {
      step = exchange.onEvent(state, mesh_poll::EV_DATA_REPLY, false, now);
      continue;
    }
    step = exchange.onEvent(state, mesh_poll::EV_TIMER, false, now);
  }
  EXPECT_EQ(mesh_poll::ACT_FINISH, step.act);
}

mesh_poll::ExchangeConfig exchangeCfg(bool custom_pw) {
  mesh_poll::ExchangeConfig cfg = mesh_poll::defaultExchangeConfig();
  cfg.custom_pw = custom_pw;
  return cfg;
}
}

TEST(PollRequestRuntime, OpensWithNodeSecretAndConsumesIt) {
  mesh_poll::RequestedTarget t = target();
  uint8_t secret[32] = {5}, observer[32] = {9};
  seal(t, secret, observer);
  mesh_poll::openRequestedEnvelope(t, secret, observer);
  EXPECT_TRUE(zero(secret, sizeof(secret)));
  ASSERT_TRUE(mesh_poll::requestMayPoll(t));
  EXPECT_STREQ("guest", mesh_poll::requestedPassword(t));
}

TEST(PollRequestRuntime, RejectsZeroSecretEvenWithAValidTag) {
  mesh_poll::RequestedTarget t = target();
  uint8_t secret[32] = {}, observer[32] = {9};
  seal(t, secret, observer);
  mesh_poll::openRequestedEnvelope(t, secret, observer);
  EXPECT_FALSE(mesh_poll::requestMayPoll(t));
  EXPECT_TRUE(t.pw_bad);
  EXPECT_TRUE(zero((const uint8_t*)t.pw, sizeof(t.pw)));
}

TEST(PollRequestRuntime, WrongIdentityFailsClosedAndWipesSecret) {
  mesh_poll::RequestedTarget t = target();
  uint8_t secret[32] = {5}, observer[32] = {9};
  seal(t, secret, observer);
  observer[0]++;
  mesh_poll::openRequestedEnvelope(t, secret, observer);
  EXPECT_TRUE(zero(secret, sizeof(secret)));
  EXPECT_FALSE(mesh_poll::requestMayPoll(t));
  EXPECT_EQ(nullptr, mesh_poll::requestedPassword(t));
  EXPECT_TRUE(zero((const uint8_t*)t.pw, sizeof(t.pw)));
}

TEST(PollRequestRuntime, AbsentParkedOrRefusedRequestsCannotStart) {
  mesh_poll::RequestedTarget t = {};
  t.held = true;
  mesh_poll::OwnerBrief b = {};
  EXPECT_FALSE(mesh_poll::requestedRunAllowed(t, b));
  b.present = b.requested = true;
  b.role = mesh_poll::OWNER_ROLE_POLLING;
  EXPECT_TRUE(mesh_poll::requestedRunAllowed(t, b));
  b.role = mesh_poll::OWNER_ROLE_STANDBY;
  EXPECT_TRUE(mesh_poll::requestedRunAllowed(t, b));
  for (uint8_t role : {mesh_poll::OWNER_ROLE_DISABLED, mesh_poll::OWNER_ROLE_PAUSED, mesh_poll::OWNER_ROLE_EXCLUDED}) {
    b.role = role;
    EXPECT_FALSE(mesh_poll::requestedRunAllowed(t, b));
  }
  b.role = mesh_poll::OWNER_ROLE_POLLING;
  t.login_failed = true;
  EXPECT_FALSE(mesh_poll::requestedRunAllowed(t, b));
}

TEST(PollRequestRuntime, AdminTombstoneWinsOverEnvelopeReplacementAndRefusal) {
  mesh_poll::RequestedTarget t = target();
  mesh_poll::TargetState state = {};
  state.admin_seen = true;
  EXPECT_EQ(mesh_poll::CLAIM_STATE_ADMIN_STOP, mesh_poll::requestedClaimState(state, t));
  mesh_poll::PwEnvelope next = t.envelope;
  next.ver++;
  mesh_poll::replaceEnvelope(t, next);
  t.login_failed = true;
  EXPECT_EQ(mesh_poll::CLAIM_STATE_ADMIN_STOP, mesh_poll::requestedClaimState(state, t));
  state.admin_seen = false;
  state.code = mesh_poll::CODE_NOT_DIRECT;
  EXPECT_EQ(mesh_poll::CLAIM_STATE_LOGIN_FAILED, mesh_poll::requestedClaimState(state, t));
}

TEST(PollRequestRuntime, LocalAddEvictsStandbyWithoutAnOwnersAnswer) {
  mesh_poll::RequestTable table = {};
  for (uint8_t i = 0; i < 3; i++) {
    table.targets[i] = target();
    table.targets[i].pub[0] = i + 1;
    strcpy(table.targets[i].pw, "guest");
  }
  table.count = 3;
  uint8_t local[7][mesh_poll::kPubKeySize] = {};
  for (uint8_t i = 0; i < 7; i++) local[i][0] = 10 + i;
  uint8_t roles[3] = {mesh_poll::ROLE_POLLER, mesh_poll::ROLE_STANDBY, mesh_poll::ROLE_POLLER};
  mesh_poll::RequestDelta delta;
  mesh_poll::reserveLocalRequests(table, local, 7, roles, delta);
  ASSERT_EQ(1, table.count);
  EXPECT_EQ(1, table.targets[0].pub[0]);
  ASSERT_EQ(2, delta.dropped_count);
  EXPECT_EQ(2, delta.dropped[0][0]);
  EXPECT_EQ(3, delta.dropped[1][0]);
  EXPECT_TRUE(zero((const uint8_t*)table.targets[1].pw, sizeof(table.targets[1].pw)));
  EXPECT_TRUE(zero((const uint8_t*)table.targets[2].pw, sizeof(table.targets[2].pw)));
}

TEST(PollRequestRuntime, LowerLimitEvictsStandbyFirst) {
  mesh_poll::RequestTable table = {};
  for (uint8_t i = 0; i < 3; i++) {
    table.targets[i] = target();
    table.targets[i].pub[0] = i + 1;
  }
  table.count = 3;
  uint8_t local[1][mesh_poll::kPubKeySize] = {};
  local[0][0] = 10;
  uint8_t roles[3] = {mesh_poll::ROLE_POLLER, mesh_poll::ROLE_STANDBY, mesh_poll::ROLE_POLLER};
  mesh_poll::RequestDelta delta;
  mesh_poll::reserveLocalRequests(table, local, 1, roles, delta, 3);
  ASSERT_EQ(2, table.count);
  ASSERT_EQ(1, delta.dropped_count);
  EXPECT_EQ(2, delta.dropped[0][0]);
}

TEST(PollRequestRuntime, LocalTakeoverRemovesMatchingKeyAndKeepsRoleIndicesAligned) {
  mesh_poll::RequestTable table = {};
  for (uint8_t i = 0; i < 3; i++) {
    table.targets[i] = target();
    table.targets[i].pub[0] = i + 1;
  }
  table.count = 3;
  uint8_t local[7][mesh_poll::kPubKeySize] = {};
  local[0][0] = 1;
  for (uint8_t i = 1; i < 7; i++) local[i][0] = 10 + i;
  uint8_t roles[3] = {mesh_poll::ROLE_POLLER, mesh_poll::ROLE_STANDBY, mesh_poll::ROLE_POLLER};
  mesh_poll::RequestDelta delta;
  mesh_poll::reserveLocalRequests(table, local, 7, roles, delta);
  ASSERT_EQ(1, table.count);
  EXPECT_EQ(3, table.targets[0].pub[0]);
  EXPECT_EQ(2, delta.dropped_count);
  EXPECT_EQ(1, delta.dropped[0][0]);
  EXPECT_EQ(2, delta.dropped[1][0]);
}

TEST(PollRequestRuntime, EnvelopeLoginCountsResetOnlyForNewPasswordVersionsOrPresence) {
  mesh_poll::PwEnvelope first = target().envelope;
  mesh_poll::PwEnvelope reencrypted = first;
  reencrypted.epk[0]++;
  reencrypted.ct[0]++;
  EXPECT_FALSE(mesh_poll::requestedLoginMustReset(first, reencrypted));
  reencrypted.ver++;
  EXPECT_TRUE(mesh_poll::requestedLoginMustReset(first, reencrypted));
  mesh_poll::PwEnvelope absent = {};
  first.ver = 0;
  EXPECT_TRUE(mesh_poll::requestedLoginMustReset(absent, first));
  EXPECT_TRUE(mesh_poll::requestedLoginMustReset(first, absent));
}

TEST(PollRequestRuntime, RefusedPasswordStillNamesTheCredentialUntilItIsDiscarded) {
  mesh_poll::RequestedTarget t = target();
  uint8_t secret[32] = {5}, observer[32] = {9};
  seal(t, secret, observer);
  mesh_poll::openRequestedEnvelope(t, secret, observer);
  ASSERT_TRUE(mesh_poll::noteEnvelopeLoginFails(t, 2));
  EXPECT_EQ(nullptr, mesh_poll::requestedPassword(t));
  EXPECT_EQ(mesh_poll::CLAIM_KEY_PASSWORD, mesh_poll::requestedClaimKey(t));
  mesh_poll::discardRequestedPassword(t);
  EXPECT_EQ(mesh_poll::CLAIM_KEY_OWN, mesh_poll::requestedClaimKey(t));
}

TEST(PollRequestRuntime, EnvelopeBytesAreSentWithoutTheOperatorAsciiRestriction) {
  mesh_poll::RequestedTarget t = target();
  uint8_t secret[32] = {5}, observer[32] = {9};
  const uint8_t pw[15] = {'a', ' ', 0x80, 0xff, 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l'};
  ASSERT_TRUE(mesh_poll::sealPwEnvelope(secret, observer, t.pub, t.envelope.epk, t.envelope.ver,
                                 pw, sizeof(pw), t.envelope.ct, t.envelope.tag));
  mesh_poll::openRequestedEnvelope(t, secret, observer);
  uint8_t out[19] = {};
  ASSERT_EQ(sizeof(out), mesh_poll::buildEnvelopeLoginPlain(out, sizeof(out), 0x01020304, mesh_poll::requestedPassword(t)));
  const uint8_t stamp[4] = {4, 3, 2, 1};
  EXPECT_EQ(0, memcmp(out, stamp, 4));
  EXPECT_EQ(0, memcmp(out + 4, pw, sizeof(pw)));
  EXPECT_EQ(0, mesh_poll::buildLoginPlainCustom(out, sizeof(out), 1, mesh_poll::requestedPassword(t)));
  EXPECT_EQ(0, mesh_poll::buildEnvelopeLoginPlain(out, sizeof(out) - 1, 1, mesh_poll::requestedPassword(t)));
}

TEST(PollRequestRuntime, InvalidEnvelopePlaintextCannotBuildALogin) {
  uint8_t out[32];
  EXPECT_EQ(0, mesh_poll::buildEnvelopeLoginPlain(out, sizeof(out), 1, nullptr));
  EXPECT_EQ(0, mesh_poll::buildEnvelopeLoginPlain(out, sizeof(out), 1, ""));
  EXPECT_EQ(0, mesh_poll::buildEnvelopeLoginPlain(out, sizeof(out), 1, "1234567890123456"));
}

TEST(PollRequestRuntime, SameVerReencryptionKeepsTheSessionAndDoesNotAbort) {
  mesh_poll::RequestedTarget t = target();
  uint8_t secret[32] = {5}, keep[32], observer[32] = {9};
  memcpy(keep, secret, sizeof(keep));
  seal(t, secret, observer);
  mesh_poll::openRequestedEnvelope(t, secret, observer);
  mesh_poll::PwEnvelope again = t.envelope;
  again.epk[0]++;
  ASSERT_TRUE(mesh_poll::sealPwEnvelope(keep, observer, t.pub, again.epk, again.ver, (const uint8_t*)"guest", 5,
                                   again.ct, again.tag));
  mesh_poll::TargetState state = session();
  const mesh_poll::RequestedEnvelopeEffect effect = applyEnvelope(state, t.envelope, again);
  EXPECT_FALSE(effect.abort_run);
  EXPECT_FALSE(effect.reset_login_fails);
  EXPECT_EQ(4, state.key_login_fails);
  expectSessionKept(state);
  mesh_poll::replaceEnvelope(t, again);
  uint8_t opened[32];
  memcpy(opened, keep, sizeof(opened));
  mesh_poll::openRequestedEnvelope(t, opened, observer);
  ASSERT_STREQ("guest", mesh_poll::requestedPassword(t));

  mesh_poll::PollExchange exchange;
  ExchangeTrace trace;
  driveExchange(exchange, state, exchangeCfg(mesh_poll::requestedPassword(t) != nullptr), kNow, true, false, trace);
  EXPECT_EQ(std::vector<uint8_t>{mesh_poll::ACT_SEND_REQUEST}, trace.acts);
  EXPECT_TRUE(trace.pws.empty());
  EXPECT_FALSE(exchange.result().login_tried);
  EXPECT_EQ(1000u, state.logged_in_at);
}

TEST(PollRequestRuntime, VersionChangeKeepsTheSessionAndDoesNotAbort) {
  mesh_poll::TargetState state = session();
  mesh_poll::PwEnvelope before = target().envelope;
  mesh_poll::PwEnvelope after = before;
  after.ver++;
  const mesh_poll::RequestedEnvelopeEffect effect = applyEnvelope(state, before, after);
  EXPECT_FALSE(effect.abort_run);
  EXPECT_TRUE(effect.reset_login_fails);
  EXPECT_EQ(0, state.key_login_fails);
  expectSessionKept(state);

  mesh_poll::PollExchange exchange;
  ExchangeTrace trace;
  driveExchange(exchange, state, exchangeCfg(true), kNow, true, false, trace);
  EXPECT_EQ(std::vector<uint8_t>{mesh_poll::ACT_SEND_REQUEST}, trace.acts);
  EXPECT_TRUE(trace.pws.empty());
  EXPECT_EQ(1000u, state.logged_in_at);
}

TEST(PollRequestRuntime, AddedOrRemovedEnvelopeKeepsTheSessionAndDoesNotAbort) {
  mesh_poll::PwEnvelope present = target().envelope;
  mesh_poll::PwEnvelope absent = {};
  mesh_poll::TargetState added = session();
  const mesh_poll::RequestedEnvelopeEffect add = applyEnvelope(added, absent, present);
  EXPECT_FALSE(add.abort_run);
  EXPECT_TRUE(add.reset_login_fails);
  EXPECT_EQ(0, added.key_login_fails);
  expectSessionKept(added);

  mesh_poll::TargetState removed = session();
  const mesh_poll::RequestedEnvelopeEffect drop = applyEnvelope(removed, present, absent);
  EXPECT_FALSE(drop.abort_run);
  EXPECT_TRUE(drop.reset_login_fails);
  EXPECT_EQ(0, removed.key_login_fails);
  expectSessionKept(removed);
}

TEST(PollRequestRuntime, NeverLoggedInTargetLogsInWithTheEnvelopePassword) {
  mesh_poll::RequestedTarget t = target();
  uint8_t secret[32] = {5}, observer[32] = {9};
  seal(t, secret, observer);
  mesh_poll::openRequestedEnvelope(t, secret, observer);
  ASSERT_STREQ("guest", mesh_poll::requestedPassword(t));
  mesh_poll::TargetState state = {};
  mesh_poll::PollExchange exchange;
  const mesh_poll::Step step = exchange.start(state, exchangeCfg(mesh_poll::requestedPassword(t) != nullptr), kNow);
  EXPECT_EQ(mesh_poll::ACT_SEND_LOGIN, step.act);
  EXPECT_EQ(mesh_poll::PW_CUSTOM, step.pw);

  mesh_poll::RequestedTarget plain = {};
  plain.held = true;
  EXPECT_EQ(nullptr, mesh_poll::requestedPassword(plain));
  mesh_poll::TargetState blank = {};
  mesh_poll::PollExchange blank_exchange;
  ExchangeTrace trace;
  driveExchange(blank_exchange, blank, exchangeCfg(false), kNow, false, false, trace);
  ASSERT_EQ((std::vector<uint8_t>{mesh_poll::PW_BLANK, mesh_poll::PW_HELLO}), trace.pws);
}

TEST(PollRequestRuntime, FastPathMissFallsBackToTheEnvelopePassword) {
  for (uint8_t misses = 0; misses < mesh_poll::kForgetLoginAfter; misses++) {
    mesh_poll::TargetState state = session();
    state.no_reply_count = misses;
    mesh_poll::PollExchange exchange;
    ExchangeTrace trace;
    driveExchange(exchange, state, exchangeCfg(true), kNow, false, false, trace);
    const bool fallback = (misses + 1) % mesh_poll::kForgetLoginAfter == 0;
    if (fallback) {
      EXPECT_EQ(std::vector<uint8_t>{mesh_poll::PW_CUSTOM}, trace.pws) << (int)misses;
      EXPECT_TRUE(exchange.result().login_tried);
      EXPECT_EQ(mesh_poll::XR_LOGIN_UNANSWERED, exchange.result().reason);
    } else {
      EXPECT_TRUE(trace.pws.empty()) << (int)misses;
      EXPECT_FALSE(exchange.result().login_tried);
      EXPECT_EQ(mesh_poll::XR_ENTRY_KEPT, exchange.result().reason);
      EXPECT_EQ(1000u, state.logged_in_at);
    }
  }
}

TEST(PollRequestRuntime, AdminRecheckUsesTheCurrentEnvelopePassword) {
  mesh_poll::RequestedTarget t = target();
  uint8_t secret[32] = {5}, keep[32], observer[32] = {9};
  memcpy(keep, secret, sizeof(keep));
  seal(t, secret, observer);
  mesh_poll::openRequestedEnvelope(t, secret, observer);
  mesh_poll::PwEnvelope next = t.envelope;
  next.ver++;
  next.epk[0]++;
  ASSERT_TRUE(mesh_poll::sealPwEnvelope(keep, observer, t.pub, next.epk, next.ver, (const uint8_t*)"next", 4,
                                   next.ct, next.tag));
  mesh_poll::TargetState state = session();
  state.login_checked_at = kNow - mesh_poll::kAdminRecheckS;
  const mesh_poll::RequestedEnvelopeEffect effect = applyEnvelope(state, t.envelope, next);
  EXPECT_FALSE(effect.abort_run);
  EXPECT_EQ(kNow - mesh_poll::kAdminRecheckS, state.login_checked_at);
  EXPECT_EQ(1000u, state.logged_in_at);
  mesh_poll::replaceEnvelope(t, next);
  uint8_t opened[32];
  memcpy(opened, keep, sizeof(opened));
  mesh_poll::openRequestedEnvelope(t, opened, observer);
  ASSERT_STREQ("next", mesh_poll::requestedPassword(t));

  mesh_poll::PollExchange exchange;
  ExchangeTrace trace;
  driveExchange(exchange, state, exchangeCfg(mesh_poll::requestedPassword(t) != nullptr), kNow, true, true, trace);
  EXPECT_EQ(std::vector<uint8_t>{mesh_poll::PW_CUSTOM}, trace.pws);
  EXPECT_TRUE(exchange.result().login_answered);
  EXPECT_EQ(kNow, state.login_checked_at);
  EXPECT_EQ(1000u, state.logged_in_at);
}

TEST(PollRequestRuntime, RefusedVerIsNotPolledEvenWhenTheKeyIsStillLoggedIn) {
  mesh_poll::RequestedTarget t = target();
  uint8_t secret[32] = {5}, observer[32] = {9};
  seal(t, secret, observer);
  mesh_poll::openRequestedEnvelope(t, secret, observer);
  ASSERT_TRUE(mesh_poll::noteEnvelopeLoginFails(t, 2));
  mesh_poll::TargetState state = session();
  mesh_poll::PwEnvelope again = t.envelope;
  again.ct[0]++;
  const mesh_poll::RequestedEnvelopeEffect effect = applyEnvelope(state, t.envelope, again);
  EXPECT_FALSE(effect.abort_run);
  EXPECT_FALSE(effect.reset_login_fails);
  expectSessionKept(state);
  EXPECT_EQ(4, state.key_login_fails);
  mesh_poll::replaceEnvelope(t, again);
  EXPECT_TRUE(t.login_failed);
  EXPECT_FALSE(mesh_poll::requestMayPoll(t));
  mesh_poll::OwnerBrief owner = {};
  owner.present = owner.requested = true;
  owner.role = mesh_poll::OWNER_ROLE_POLLING;
  EXPECT_FALSE(mesh_poll::requestedRunAllowed(t, owner));

  mesh_poll::PwEnvelope newer = again;
  newer.ver++;
  mesh_poll::TargetState lifted = state;
  const mesh_poll::RequestedEnvelopeEffect lift = applyEnvelope(lifted, again, newer);
  EXPECT_FALSE(lift.abort_run);
  EXPECT_EQ(1000u, lifted.logged_in_at);
  mesh_poll::replaceEnvelope(t, newer);
  EXPECT_FALSE(t.login_failed);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
