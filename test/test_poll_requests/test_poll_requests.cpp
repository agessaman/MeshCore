#include <gtest/gtest.h>

#include <stdint.h>
#include <string.h>

#include "helpers/poll/PollRequests.h"

namespace {

void setKey(uint8_t key[mesh_poll::kPubKeySize], uint8_t id) {
  memset(key, 0, mesh_poll::kPubKeySize);
  key[0] = id;
}

mesh_poll::PwEnvelope envClear() {
  mesh_poll::PwEnvelope e;
  memset(&e, 0, sizeof(e));
  return e;
}

mesh_poll::PwEnvelope envGood(uint32_t ver, uint8_t mark) {
  mesh_poll::PwEnvelope e = envClear();
  e.present = true;
  e.epk[0] = mark;
  e.ct[0] = (uint8_t)(mark + 1);
  e.tag[0] = (uint8_t)(mark + 2);
  e.ver = ver;
  return e;
}

mesh_poll::PwEnvelope envBad() {
  mesh_poll::PwEnvelope e = envClear();
  e.bad = true;
  return e;
}

mesh_poll::RequestedEntry offerEntry(uint8_t id, mesh_poll::PwEnvelope env, bool requested = true) {
  mesh_poll::RequestedEntry e;
  memset(&e, 0, sizeof(e));
  setKey(e.pub, id);
  e.entry.present = true;
  e.entry.requested = requested;
  e.entry.standby_rank = 1;
  e.entry.pw = env;
  return e;
}

void hold(mesh_poll::RequestTable& table, uint8_t id, mesh_poll::PwEnvelope env, char fill) {
  if (table.count >= mesh_poll::kMaxTargets) return;
  mesh_poll::RequestedTarget& t = table.targets[table.count];
  memset(&t, 0, sizeof(t));
  t.held = true;
  setKey(t.pub, id);
  t.envelope = env;
  t.pw_bad = env.bad;
  memset(t.pw, fill, sizeof(t.pw));
  table.count++;
}

bool pwIs(const char pw[16], char fill) {
  for (int i = 0; i < 16; i++) if (pw[i] != fill) return false;
  return true;
}

bool tablePwClear(const mesh_poll::RequestTable& table) {
  for (uint8_t i = 0; i < mesh_poll::kMaxTargets; i++) {
    if (!pwIs(table.targets[i].pw, 0)) return false;
  }
  return true;
}

mesh_poll::RequestOffer offerOf(bool ok, const uint8_t (*local)[mesh_poll::kPubKeySize], uint8_t local_count,
                           const mesh_poll::RequestedEntry* entries, uint8_t count) {
  mesh_poll::RequestOffer o;
  memset(&o, 0, sizeof(o));
  o.owners_ok = ok;
  o.local = local;
  o.local_count = local_count;
  o.entries = entries;
  o.count = count;
  return o;
}

}  // namespace

TEST(PollRequests, AllowedAndFreeSlots) {
  EXPECT_TRUE(mesh_poll::requestsAllowed(true, true));
  EXPECT_FALSE(mesh_poll::requestsAllowed(false, true));
  EXPECT_FALSE(mesh_poll::requestsAllowed(true, false));
  EXPECT_FALSE(mesh_poll::requestsAllowed(false, false));

  EXPECT_EQ(mesh_poll::kMaxTargets, mesh_poll::requestFreeSlots(0, 0));
  EXPECT_EQ(3, mesh_poll::requestFreeSlots(3, 2));
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(7, 1));
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(8, 0));
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(5, 4));
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(9, 0));
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(0, 9));
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(200, 100));

  // poll.limit caps local and requested targets together, never above eight.
  EXPECT_EQ(3, mesh_poll::requestFreeSlots(0, 0, 3));
  EXPECT_EQ(1, mesh_poll::requestFreeSlots(1, 1, 3));
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(2, 1, 3));
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(5, 0, 3));
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(0, 0, 0));
  EXPECT_EQ(mesh_poll::kMaxTargets, mesh_poll::requestFreeSlots(0, 0, 200));
}

TEST(PollRequests, ReconcileStopsAtTheLimit) {
  mesh_poll::RequestTable table;
  memset(&table, 0, sizeof(table));
  uint8_t local[1][mesh_poll::kPubKeySize];
  setKey(local[0], 0x10);
  mesh_poll::RequestedEntry entries[4];
  for (uint8_t i = 0; i < 4; i++) entries[i] = offerEntry((uint8_t)(0x21 + i), envGood(1, i));
  mesh_poll::RequestOffer offer = offerOf(true, local, 1, entries, 4);
  offer.limit = 3;
  mesh_poll::RequestDelta delta;
  mesh_poll::reconcile(table, offer, 1, delta);
  ASSERT_EQ(2, table.count);
  EXPECT_EQ(0x21, table.targets[0].pub[0]);
  EXPECT_EQ(0x22, table.targets[1].pub[0]);
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(1, table.count, 3));

  // A memset offer (limit 0) keeps the full eight.
  memset(&table, 0, sizeof(table));
  offer.limit = 0;
  mesh_poll::reconcile(table, offer, 2, delta);
  EXPECT_EQ(4, table.count);
}

TEST(PollRequests, MustDropWhenOptInUrlOrRolesFail) {
  const uint32_t now = 100000;
  EXPECT_FALSE(mesh_poll::requestsMustDrop(true, true, false, now, now));
  EXPECT_TRUE(mesh_poll::requestsMustDrop(false, true, false, now, now));
  EXPECT_TRUE(mesh_poll::requestsMustDrop(true, false, false, now, now));
  EXPECT_TRUE(mesh_poll::requestsMustDrop(true, true, true, now, now));
  EXPECT_TRUE(mesh_poll::requestsMustDrop(true, true, false, 0, now));
  EXPECT_FALSE(mesh_poll::requestsMustDrop(true, true, false, now - 1800, now));
  EXPECT_TRUE(mesh_poll::requestsMustDrop(true, true, false, now - 1801, now));
  EXPECT_FALSE(mesh_poll::requestsMustDrop(true, true, false, now + 10, now));
}

TEST(PollRequests, ReconcileAdoptsInOfferOrderUntilFull) {
  mesh_poll::RequestTable table;
  memset(&table, 0, sizeof(table));
  uint8_t local[7][mesh_poll::kPubKeySize];
  setKey(local[0], 0x10);
  for (uint8_t i = 1; i < 7; i++) setKey(local[i], (uint8_t)(0xA0 + i));
  mesh_poll::RequestedEntry entries[4];
  entries[0] = offerEntry(0x10, envGood(1, 1));    // already configured
  entries[1] = offerEntry(0x21, envGood(3, 2));
  entries[2] = offerEntry(0x22, envBad(), false);  // not requested
  entries[3] = offerEntry(0x23, envGood(4, 4));

  mesh_poll::RequestDelta delta;
  // Seven configured targets leave one seat, taken by the first new request.
  mesh_poll::RequestOffer offer = offerOf(true, local, 7, entries, 4);
  mesh_poll::reconcile(table, offer, 1, delta);
  ASSERT_EQ(1, table.count);
  EXPECT_EQ(1, delta.added_count);
  EXPECT_EQ(0, delta.dropped_count);
  EXPECT_EQ(0x21, table.targets[0].pub[0]);
  EXPECT_EQ(0x21, delta.added[0][0]);
  EXPECT_TRUE(table.targets[0].held);
  EXPECT_TRUE(table.targets[0].envelope.present);
  EXPECT_EQ(3u, table.targets[0].envelope.ver);
  EXPECT_EQ(2, table.targets[0].envelope.epk[0]);
  EXPECT_FALSE(table.targets[0].pw_ready);
  EXPECT_FALSE(table.targets[0].login_failed);
  EXPECT_TRUE(pwIs(table.targets[0].pw, 0));
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(7, table.count));

  memset(table.targets[0].pw, 'Q', sizeof(table.targets[0].pw));
  table.targets[0].pw_ready = true;
  table.targets[0].pw_ver = 3;
  mesh_poll::reconcile(table, offer, 999999, delta);
  EXPECT_EQ(0, delta.added_count);
  EXPECT_EQ(0, delta.dropped_count);
  EXPECT_EQ(1, table.count);
  EXPECT_TRUE(table.targets[0].pw_ready);
  EXPECT_TRUE(pwIs(table.targets[0].pw, 'Q'));
  EXPECT_EQ(3u, table.targets[0].pw_ver);
}

TEST(PollRequests, EnvelopeChangeKeepsRefusalUntilTheVersionChanges) {
  mesh_poll::RequestTable table;
  memset(&table, 0, sizeof(table));
  hold(table, 0x31, envGood(1, 9), 'S');
  table.targets[0].pw_ready = true;
  table.targets[0].pw_ver = 1;
  table.targets[0].login_failed = true;
  table.targets[0].failed_ver = 1;

  mesh_poll::RequestedEntry same = offerEntry(0x31, envGood(1, 9));
  mesh_poll::RequestDelta delta;
  mesh_poll::reconcile(table, offerOf(true, nullptr, 0, &same, 1), 50, delta);
  EXPECT_TRUE(table.targets[0].pw_ready);
  EXPECT_TRUE(table.targets[0].login_failed);
  EXPECT_TRUE(pwIs(table.targets[0].pw, 'S'));
  EXPECT_EQ(0, delta.added_count);

  mesh_poll::PwEnvelope bytes = envGood(1, 9);
  bytes.ct[0] = 0xee;
  mesh_poll::RequestedEntry changed = offerEntry(0x31, bytes);
  mesh_poll::reconcile(table, offerOf(true, nullptr, 0, &changed, 1), 50, delta);
  EXPECT_FALSE(table.targets[0].pw_ready);
  EXPECT_TRUE(table.targets[0].login_failed);   // same ver: the refusal survives
  EXPECT_EQ(0u, table.targets[0].pw_ver);
  EXPECT_EQ(1u, table.targets[0].failed_ver);
  EXPECT_TRUE(pwIs(table.targets[0].pw, 0));
  EXPECT_EQ(0xee, table.targets[0].envelope.ct[0]);
  EXPECT_EQ(1u, table.targets[0].envelope.ver);
  EXPECT_FALSE(mesh_poll::requestMayPoll(table.targets[0]));

  // A fresh ephemeral key at the same ver does not re-arm the password.
  char pw[16] = "guestpw";
  mesh_poll::envelopeOpened(table.targets[0], true, pw);
  EXPECT_TRUE(table.targets[0].pw_ready);
  EXPECT_FALSE(mesh_poll::requestMayPoll(table.targets[0]));
  EXPECT_EQ(nullptr, mesh_poll::requestedPassword(table.targets[0]));
  EXPECT_FALSE(mesh_poll::noteEnvelopeLoginFails(table.targets[0], 2));

  mesh_poll::RequestedEntry next = offerEntry(0x31, envGood(2, 9));
  mesh_poll::reconcile(table, offerOf(true, nullptr, 0, &next, 1), 50, delta);
  EXPECT_EQ(2u, table.targets[0].envelope.ver);
  EXPECT_FALSE(table.targets[0].login_failed);
  EXPECT_EQ(0u, table.targets[0].failed_ver);
  EXPECT_FALSE(table.targets[0].pw_ready);
  EXPECT_TRUE(pwIs(table.targets[0].pw, 0));

  mesh_poll::RequestedEntry blank = offerEntry(0x31, envClear());
  table.targets[0].pw_ready = true;
  table.targets[0].login_failed = true;
  table.targets[0].failed_ver = 2;
  memset(table.targets[0].pw, 'S', sizeof(table.targets[0].pw));
  mesh_poll::reconcile(table, offerOf(true, nullptr, 0, &blank, 1), 50, delta);
  EXPECT_FALSE(table.targets[0].envelope.present);
  EXPECT_TRUE(table.targets[0].login_failed);   // removal alone does not re-arm
  EXPECT_EQ(2u, table.targets[0].failed_ver);
  EXPECT_TRUE(pwIs(table.targets[0].pw, 0));
  EXPECT_TRUE(mesh_poll::requestMayPoll(table.targets[0]));   // no password: blank hello

  // Re-adding the refused ver after the gap still refuses the password.
  mesh_poll::RequestedEntry back = offerEntry(0x31, envGood(2, 11));
  mesh_poll::reconcile(table, offerOf(true, nullptr, 0, &back, 1), 50, delta);
  EXPECT_TRUE(table.targets[0].login_failed);
  EXPECT_EQ(2u, table.targets[0].failed_ver);
  mesh_poll::envelopeOpened(table.targets[0], true, pw);
  EXPECT_FALSE(mesh_poll::requestMayPoll(table.targets[0]));
  EXPECT_EQ(nullptr, mesh_poll::requestedPassword(table.targets[0]));

  // A refusal recorded at the absent ver keeps blocking.
  table.targets[0].login_failed = true;
  table.targets[0].failed_ver = 0;
  mesh_poll::reconcile(table, offerOf(true, nullptr, 0, &blank, 1), 50, delta);
  EXPECT_TRUE(table.targets[0].login_failed);
  EXPECT_FALSE(mesh_poll::requestMayPoll(table.targets[0]));

  mesh_poll::RequestedEntry bad = offerEntry(0x31, envBad());
  mesh_poll::reconcile(table, offerOf(true, nullptr, 0, &bad, 1), 50, delta);
  EXPECT_TRUE(table.targets[0].pw_bad);
  EXPECT_TRUE(table.targets[0].envelope.bad);
  EXPECT_FALSE(mesh_poll::requestMayPoll(table.targets[0]));
}

TEST(PollRequests, ValidAnswerDropsTargetsItNoLongerRequests) {
  mesh_poll::RequestTable table;
  memset(&table, 0, sizeof(table));
  hold(table, 0x41, envGood(1, 1), 'A');
  hold(table, 0x42, envGood(1, 2), 'B');
  mesh_poll::RequestedEntry keep = offerEntry(0x42, envGood(1, 2));
  mesh_poll::RequestDelta delta;
  mesh_poll::reconcile(table, offerOf(true, nullptr, 0, &keep, 1), 10, delta);
  ASSERT_EQ(1, table.count);
  EXPECT_EQ(0x42, table.targets[0].pub[0]);
  EXPECT_TRUE(pwIs(table.targets[0].pw, 'B'));
  EXPECT_EQ(1, delta.dropped_count);
  EXPECT_EQ(0x41, delta.dropped[0][0]);
  EXPECT_EQ(0, delta.added_count);
  EXPECT_TRUE(pwIs(table.targets[1].pw, 0));

  // The omitted target's seat is free for whoever the answer lists instead.
  mesh_poll::RequestedEntry neu = offerEntry(0x43, envGood(5, 3));
  mesh_poll::reconcile(table, offerOf(true, nullptr, 7, &neu, 1), 11, delta);
  ASSERT_EQ(1, table.count);
  EXPECT_EQ(0x43, table.targets[0].pub[0]);
  EXPECT_EQ(1, delta.dropped_count);
  EXPECT_EQ(0x42, delta.dropped[0][0]);
  EXPECT_EQ(1, delta.added_count);
  EXPECT_EQ(0x43, delta.added[0][0]);
  EXPECT_TRUE(pwIs(table.targets[1].pw, 0));
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(7, table.count));

  mesh_poll::reconcile(table, offerOf(true, nullptr, 0, nullptr, 0), 12, delta);
  EXPECT_EQ(0, table.count);
  EXPECT_EQ(1, delta.dropped_count);
  EXPECT_TRUE(tablePwClear(table));

  hold(table, 0x44, envGood(1, 4), 'C');
  mesh_poll::RequestedEntry quiet = offerEntry(0x44, envGood(1, 4), false);
  mesh_poll::reconcile(table, offerOf(true, nullptr, 0, &quiet, 1), 13, delta);
  EXPECT_EQ(0, table.count);
  EXPECT_EQ(1, delta.dropped_count);
  EXPECT_EQ(0x44, delta.dropped[0][0]);
  EXPECT_TRUE(tablePwClear(table));
}

TEST(PollRequests, InvalidOwnersAnswerKeepsHeldTargets) {
  mesh_poll::RequestTable table;
  memset(&table, 0, sizeof(table));
  hold(table, 0x51, envGood(1, 1), 'K');
  mesh_poll::RequestDelta delta;
  mesh_poll::reconcile(table, offerOf(false, nullptr, 0, nullptr, 0), 0, delta);
  EXPECT_EQ(1, table.count);
  EXPECT_TRUE(pwIs(table.targets[0].pw, 'K'));
  EXPECT_EQ(0, delta.dropped_count);
  EXPECT_EQ(0, delta.added_count);

  mesh_poll::reconcile(table, offerOf(false, nullptr, 0, nullptr, 0), 0xffffffffu, delta);
  EXPECT_EQ(1, table.count);
  EXPECT_TRUE(pwIs(table.targets[0].pw, 'K'));
  EXPECT_TRUE(mesh_poll::requestsMustDrop(true, true, false, 1, 1 + 1801));
}

TEST(PollRequests, LocalTargetTakesTheRequestedSlot) {
  mesh_poll::RequestTable table;
  memset(&table, 0, sizeof(table));
  hold(table, 0x61, envGood(1, 1), 'P');
  hold(table, 0x62, envClear(), 'Q');
  uint8_t local[8][mesh_poll::kPubKeySize];
  for (uint8_t i = 0; i < 7; i++) setKey(local[i], (uint8_t)(0x70 + i));
  setKey(local[7], 0x61);
  mesh_poll::RequestedEntry neu = offerEntry(0x63, envGood(1, 3));
  mesh_poll::RequestDelta delta;
  // Eight seats are local-first even when the owners fetch failed.
  mesh_poll::reconcile(table, offerOf(false, local, 8, &neu, 1), 1, delta);
  EXPECT_EQ(0, table.count);
  EXPECT_EQ(2, delta.dropped_count);
  EXPECT_EQ(0x61, delta.dropped[0][0]);
  EXPECT_EQ(0x62, delta.dropped[1][0]);
  EXPECT_EQ(0, delta.added_count);
  EXPECT_EQ(0, mesh_poll::requestFreeSlots(8, table.count));
  EXPECT_TRUE(tablePwClear(table));

  hold(table, 0x62, envClear(), 'Q');
  uint8_t one[1][mesh_poll::kPubKeySize];
  setKey(one[0], 0x62);
  mesh_poll::reconcile(table, offerOf(true, one, 1, &neu, 1), 2, delta);
  ASSERT_EQ(1, table.count);
  EXPECT_EQ(0x63, table.targets[0].pub[0]);
  EXPECT_EQ(0x62, delta.dropped[0][0]);
  EXPECT_EQ(0x63, delta.added[0][0]);
  EXPECT_EQ(6, mesh_poll::requestFreeSlots(1, table.count));
  EXPECT_TRUE(pwIs(table.targets[1].pw, 0));
}

TEST(PollRequests, SharedSeatsHoldWhenTheOwnersFetchFailsOrSucceeds) {
  mesh_poll::RequestTable table;
  memset(&table, 0, sizeof(table));
  uint8_t local[8][mesh_poll::kPubKeySize];
  for (uint8_t i = 0; i < 8; i++) setKey(local[i], (uint8_t)(0xB0 + i));
  mesh_poll::RequestDelta delta;

  // Eight locals leave no seat; a failed fetch does not keep the held request.
  hold(table, 0x91, envGood(1, 1), 'R');
  mesh_poll::reconcile(table, offerOf(false, local, 8, nullptr, 0), 1, delta);
  EXPECT_EQ(0, table.count);
  EXPECT_EQ(1, delta.dropped_count);
  EXPECT_EQ(0x91, delta.dropped[0][0]);
  EXPECT_TRUE(tablePwClear(table));

  // A good answer also evicts from the end of the table down to the shared budget.
  hold(table, 0x92, envGood(2, 2), 'T');
  hold(table, 0x93, envGood(3, 3), 'U');
  hold(table, 0x94, envGood(4, 4), 'V');
  mesh_poll::RequestedEntry three[3];
  three[0] = offerEntry(0x92, envGood(2, 2));
  three[1] = offerEntry(0x93, envGood(3, 3));
  three[2] = offerEntry(0x94, envGood(4, 4));
  mesh_poll::reconcile(table, offerOf(true, local, 7, three, 3), 2, delta);
  ASSERT_EQ(1, table.count);
  EXPECT_EQ(0x92, table.targets[0].pub[0]);
  EXPECT_EQ(2, delta.dropped_count);
  EXPECT_EQ(0x94, delta.dropped[0][0]);
  EXPECT_EQ(0x93, delta.dropped[1][0]);
  EXPECT_EQ(0, delta.added_count);
  EXPECT_TRUE(pwIs(table.targets[0].pw, 'T'));
  EXPECT_TRUE(pwIs(table.targets[1].pw, 0));
  EXPECT_TRUE(pwIs(table.targets[2].pw, 0));
}

TEST(PollRequests, DropAllWipesEveryPassword) {
  mesh_poll::RequestTable table;
  memset(&table, 0, sizeof(table));
  hold(table, 0x71, envGood(1, 1), 'Z');
  hold(table, 0x72, envBad(), 'Y');
  mesh_poll::RequestDelta delta;
  mesh_poll::dropAll(table, delta);
  EXPECT_EQ(0, table.count);
  EXPECT_FALSE(table.targets[0].held);
  EXPECT_FALSE(table.targets[1].held);
  EXPECT_EQ(2, delta.dropped_count);
  EXPECT_EQ(0x71, delta.dropped[0][0]);
  EXPECT_EQ(0x72, delta.dropped[1][0]);
  EXPECT_TRUE(tablePwClear(table));

  mesh_poll::dropAll(table, delta);
  EXPECT_EQ(0, delta.dropped_count);
  EXPECT_TRUE(tablePwClear(table));

  hold(table, 0x73, envGood(4, 4), 'M');
  EXPECT_TRUE(mesh_poll::requestsMustDrop(false, true, false, 10, 10));
  mesh_poll::dropAll(table, delta);
  EXPECT_EQ(0, table.count);
  EXPECT_EQ(0x73, delta.dropped[0][0]);
  EXPECT_TRUE(tablePwClear(table));
}

TEST(PollRequests, MayPollRequiresAUsablePassword) {
  mesh_poll::RequestedTarget t;
  memset(&t, 0, sizeof(t));
  EXPECT_FALSE(mesh_poll::requestMayPoll(t));

  t.held = true;
  EXPECT_TRUE(mesh_poll::requestMayPoll(t));  // no envelope: blank, then hello

  t.login_failed = true;
  t.failed_ver = 0;
  EXPECT_FALSE(mesh_poll::requestMayPoll(t));
  t.failed_ver = 3;
  EXPECT_TRUE(mesh_poll::requestMayPoll(t));
  t.login_failed = false;
  t.failed_ver = 0;

  t.envelope = envGood(7, 1);
  t.pw_bad = false;
  EXPECT_FALSE(mesh_poll::requestMayPoll(t));
  t.pw_ready = true;
  t.pw_ver = 7;
  EXPECT_TRUE(mesh_poll::requestMayPoll(t));

  t.login_failed = true;
  t.failed_ver = 7;
  EXPECT_FALSE(mesh_poll::requestMayPoll(t));
  t.failed_ver = 6;
  EXPECT_TRUE(mesh_poll::requestMayPoll(t));

  t.pw_bad = true;
  EXPECT_FALSE(mesh_poll::requestMayPoll(t));
  t.pw_bad = false;
  t.envelope = envBad();
  t.pw_ready = true;
  EXPECT_FALSE(mesh_poll::requestMayPoll(t));
}

TEST(PollRequests, ActiveNeedsJsonModeCommunityAndPolling) {
  EXPECT_TRUE(mesh_poll::requestsActive(true, true, true, true, true));
  EXPECT_FALSE(mesh_poll::requestsActive(false, true, true, true, true));
  EXPECT_FALSE(mesh_poll::requestsActive(true, false, true, true, true));
  EXPECT_FALSE(mesh_poll::requestsActive(true, true, false, true, true));
  EXPECT_FALSE(mesh_poll::requestsActive(true, true, true, false, true));
  EXPECT_FALSE(mesh_poll::requestsActive(true, true, true, true, false));
}

TEST(PollRequests, AnAbsentOrUnrequestedEntryNeverPolls) {
  mesh_poll::OwnerBrief b;
  memset(&b, 0, sizeof(b));
  EXPECT_EQ(mesh_poll::ROLE_POLLER, mesh_poll::mapRole(true, b));   // a local target fails open
  EXPECT_EQ(mesh_poll::ROLE_DISABLED, mesh_poll::requestedRole(b));
  b.present = true;
  b.role = mesh_poll::OWNER_ROLE_POLLING;
  EXPECT_EQ(mesh_poll::ROLE_DISABLED, mesh_poll::requestedRole(b));
  b.requested = true;
  EXPECT_EQ(mesh_poll::ROLE_POLLER, mesh_poll::requestedRole(b));
  b.role = mesh_poll::OWNER_ROLE_STANDBY;
  EXPECT_EQ(mesh_poll::ROLE_STANDBY, mesh_poll::requestedRole(b));
  b.role = mesh_poll::OWNER_ROLE_DISABLED;
  EXPECT_EQ(mesh_poll::ROLE_DISABLED, mesh_poll::requestedRole(b));
}

TEST(PollRequests, OwnerBriefKeepsWhatTheRolesNeed) {
  mesh_poll::OwnerEntry e;
  memset(&e, 0, sizeof(e));
  e.present = true;
  e.role = mesh_poll::OWNER_ROLE_STANDBY;
  e.standby_rank = 2;
  e.latest_ts = 1234;
  e.requested = true;
  e.pw = envGood(3, 9);
  const mesh_poll::OwnerBrief b = mesh_poll::ownerBrief(e);
  EXPECT_EQ(mesh_poll::mapRole(true, e), mesh_poll::mapRole(true, b));
  const mesh_poll::OwnerEntry back = mesh_poll::ownerFromBrief(b);
  EXPECT_EQ(2, back.standby_rank);
  EXPECT_EQ(1234u, back.latest_ts);
  EXPECT_TRUE(back.requested);
  EXPECT_FALSE(back.pw.present);
}

TEST(PollRequests, OpeningAnEnvelopeNeverFallsBackToBlank) {
  mesh_poll::RequestedTarget t;
  memset(&t, 0, sizeof(t));
  t.held = true;
  t.envelope = envGood(5, 1);
  EXPECT_TRUE(mesh_poll::envelopeNeedsOpen(t));
  EXPECT_EQ(nullptr, mesh_poll::requestedPassword(t));
  char pw[16];
  memset(pw, 0, sizeof(pw));
  mesh_poll::envelopeOpened(t, false, pw);
  EXPECT_FALSE(mesh_poll::envelopeNeedsOpen(t));
  EXPECT_FALSE(mesh_poll::requestMayPoll(t));
  EXPECT_EQ(nullptr, mesh_poll::requestedPassword(t));

  mesh_poll::replaceEnvelope(t, envGood(6, 2));
  EXPECT_TRUE(mesh_poll::envelopeNeedsOpen(t));
  strcpy(pw, "guestpw");
  mesh_poll::envelopeOpened(t, true, pw);
  EXPECT_TRUE(mesh_poll::requestMayPoll(t));
  ASSERT_NE(nullptr, mesh_poll::requestedPassword(t));
  EXPECT_STREQ("guestpw", mesh_poll::requestedPassword(t));
  EXPECT_EQ(6u, t.pw_ver);

  // No envelope: blank then hello, as a local auto target.
  mesh_poll::RequestedTarget plain;
  memset(&plain, 0, sizeof(plain));
  plain.held = true;
  EXPECT_FALSE(mesh_poll::envelopeNeedsOpen(plain));
  EXPECT_TRUE(mesh_poll::requestMayPoll(plain));
  EXPECT_EQ(nullptr, mesh_poll::requestedPassword(plain));
}

TEST(PollRequests, TwoUnansweredLoginsRefuseTheVerUntilItChanges) {
  mesh_poll::RequestedTarget t;
  memset(&t, 0, sizeof(t));
  t.held = true;
  t.envelope = envGood(5, 1);
  char pw[16] = "guestpw";
  mesh_poll::envelopeOpened(t, true, pw);
  EXPECT_FALSE(mesh_poll::noteEnvelopeLoginFails(t, 1));
  EXPECT_TRUE(mesh_poll::noteEnvelopeLoginFails(t, 2));
  EXPECT_FALSE(mesh_poll::noteEnvelopeLoginFails(t, 3));   // already refused at this ver
  EXPECT_FALSE(mesh_poll::requestMayPoll(t));
  mesh_poll::replaceEnvelope(t, envGood(6, 2));
  EXPECT_FALSE(t.login_failed);
  mesh_poll::envelopeOpened(t, true, pw);
  EXPECT_TRUE(mesh_poll::requestMayPoll(t));

  mesh_poll::RequestedTarget plain;
  memset(&plain, 0, sizeof(plain));
  plain.held = true;
  EXPECT_FALSE(mesh_poll::noteEnvelopeLoginFails(plain, 5));   // blank/hello targets are not refused this way
}

TEST(PollRequests, AdminAnswerDiscardsThePasswordForGood) {
  mesh_poll::RequestedTarget t;
  memset(&t, 0, sizeof(t));
  t.held = true;
  t.envelope = envGood(5, 1);
  char pw[16] = "guestpw";
  mesh_poll::envelopeOpened(t, true, pw);
  mesh_poll::discardRequestedPassword(t);
  EXPECT_TRUE(pwIs(t.pw, 0));
  EXPECT_FALSE(mesh_poll::envelopeNeedsOpen(t));   // the same envelope is not opened again
  EXPECT_FALSE(mesh_poll::requestMayPoll(t));
  EXPECT_EQ(nullptr, mesh_poll::requestedPassword(t));
}

TEST(PollRequests, LocalKeyRemovesAndEvictionPrefersStandby) {
  mesh_poll::RequestTable table;
  memset(&table, 0, sizeof(table));
  hold(table, 0x81, envGood(1, 1), 'A');
  hold(table, 0x82, envClear(), 0);
  hold(table, 0x83, envClear(), 0);
  const uint8_t roles[3] = {mesh_poll::ROLE_POLLER, mesh_poll::ROLE_STANDBY, mesh_poll::ROLE_POLLER};
  EXPECT_EQ(1, mesh_poll::requestToEvict(table, roles));
  const uint8_t pollers[3] = {mesh_poll::ROLE_POLLER, mesh_poll::ROLE_POLLER, mesh_poll::ROLE_POLLER};
  EXPECT_EQ(2, mesh_poll::requestToEvict(table, pollers));

  uint8_t key[mesh_poll::kPubKeySize];
  setKey(key, 0x81);
  mesh_poll::RequestDelta delta;
  EXPECT_TRUE(mesh_poll::removeRequestedKey(table, key, delta));
  EXPECT_EQ(2, table.count);
  EXPECT_EQ(1, delta.dropped_count);
  EXPECT_TRUE(tablePwClear(table));
  EXPECT_FALSE(mesh_poll::removeRequestedKey(table, key, delta));

  mesh_poll::RequestTable empty;
  memset(&empty, 0, sizeof(empty));
  EXPECT_EQ(-1, mesh_poll::requestToEvict(empty, roles));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
