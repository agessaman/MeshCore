#include <gtest/gtest.h>

#include <stdint.h>

#include "helpers/poll/PollSchedule.h"

namespace {

constexpr uint32_t kHour = 3600;
constexpr uint32_t kDay = mesh_poll::kDay;

mesh_poll::TargetState blank() { return mesh_poll::TargetState{}; }

// The plugin records the attempt when it starts and the result when it ends.
void pollStarted(mesh_poll::TargetState& t, uint8_t code, uint32_t now, bool quick = false) {
  mesh_poll::recordSend(t, now);
  mesh_poll::recordResult(t, code, now, quick);
}

}  // namespace

// -- spreading --------------------------------------------------------------

TEST(PollSchedule, SpreadPhaseSpacesTargetsAcrossTheInterval) {
  EXPECT_EQ(0U, mesh_poll::spreadPhase(7200, 0, 4));
  EXPECT_EQ(1800U, mesh_poll::spreadPhase(7200, 1, 4));
  EXPECT_EQ(3600U, mesh_poll::spreadPhase(7200, 2, 4));
  EXPECT_EQ(5400U, mesh_poll::spreadPhase(7200, 3, 4));

  EXPECT_EQ(0U, mesh_poll::spreadPhase(7200, 0, 3));
  EXPECT_EQ(2400U, mesh_poll::spreadPhase(7200, 1, 3));
  EXPECT_EQ(4800U, mesh_poll::spreadPhase(7200, 2, 3));
}

TEST(PollSchedule, SpreadPhaseHandlesDegenerateCounts) {
  EXPECT_EQ(0U, mesh_poll::spreadPhase(7200, 0, 1));
  EXPECT_EQ(0U, mesh_poll::spreadPhase(7200, 0, 0));
  EXPECT_EQ(0U, mesh_poll::spreadPhase(7200, 3, 3));  // index past the group
  EXPECT_EQ(0U, mesh_poll::spreadPhase(0, 2, 4));
}

TEST(PollSchedule, SpreadPhaseDoesNotOverflow) {
  EXPECT_EQ(2000000000U, mesh_poll::spreadPhase(4000000000U, 1, 2));
  EXPECT_EQ(2666666666U, mesh_poll::spreadPhase(4000000000U, 2, 3));
}

// -- slotDue ----------------------------------------------------------------

TEST(PollSchedule, SlotDueWithoutPhaseUsesTheInterval) {
  const uint32_t every = 3600;
  EXPECT_FALSE(mesh_poll::slotDue(0, every - 1, every, 0, false));
  EXPECT_TRUE(mesh_poll::slotDue(0, every, every, 0, false));
  EXPECT_FALSE(mesh_poll::slotDue(1000, 1000 + every - 1, every, 0, false));
  EXPECT_TRUE(mesh_poll::slotDue(1000, 1000 + every, every, 0, false));
  // An unset stamp counts from the epoch, as the plugin's `or 0` does.
  EXPECT_FALSE(mesh_poll::slotDue(0, 1000, every, 0, false));
}

TEST(PollSchedule, SlotDueWithPhaseWaitsForTheSlot) {
  const uint32_t every = 3600;
  const uint32_t phase = 600;
  // Just before the slot, even long after the last poll: not due.
  EXPECT_FALSE(mesh_poll::slotDue(0, 600 - 1, every, phase, true));
  // At the first slot only 600 s have passed since the epoch, under half.
  EXPECT_FALSE(mesh_poll::slotDue(0, 600, every, phase, true));
  // At the next slot the half-period guard is satisfied.
  EXPECT_TRUE(mesh_poll::slotDue(0, 600 + every, every, phase, true));
  // Just polled in this period: not due.
  EXPECT_FALSE(mesh_poll::slotDue(2400, 3000, every, phase, true));
  // Same slot as last time: wait for the next one.
  EXPECT_FALSE(mesh_poll::slotDue(600, 3000, every, phase, true));
  EXPECT_TRUE(mesh_poll::slotDue(600, 4200, every, phase, true));
}

TEST(PollSchedule, SlotDueRequiresHalfAPeriodSinceTheLastPoll) {
  const uint32_t every = 3600;
  const uint32_t slot = 7200;
  const uint32_t last = slot - 1;  // a test one second before the slot
  EXPECT_FALSE(mesh_poll::slotDue(last, slot + 1798, every, 0, true));
  EXPECT_TRUE(mesh_poll::slotDue(last, slot + 1799, every, 0, true));
  // A poll exactly at the slot is not repeated immediately.
  EXPECT_FALSE(mesh_poll::slotDue(slot, slot, every, 0, true));
}

TEST(PollSchedule, SlotDueRoundsHalfAPeriodUpForOddIntervals) {
  const uint32_t every = 3601;
  const uint32_t slot = 7202;
  const uint32_t last = slot - 1;
  EXPECT_FALSE(mesh_poll::slotDue(last, slot + 1799, every, 0, true));  // 1800 s
  EXPECT_TRUE(mesh_poll::slotDue(last, slot + 1800, every, 0, true));   // 1801 s
}

TEST(PollSchedule, SlotDueIsQuietBeforeTheFirstPhase) {
  // now < phase: the latest slot is negative, so nothing is due yet.
  EXPECT_FALSE(mesh_poll::slotDue(0, 100, 3600, 5000, true));
  EXPECT_TRUE(mesh_poll::slotDue(0, 5000, 3600, 5000, true));
}

TEST(PollSchedule, SlotDueTreatsAZeroPeriodAsDue) {
  EXPECT_TRUE(mesh_poll::slotDue(0, 0, 0, 0, false));
  EXPECT_TRUE(mesh_poll::slotDue(500, 500, 0, 0, true));
}

TEST(PollSchedule, SlotDueIgnoresAClockThatSteppedBack) {
  EXPECT_FALSE(mesh_poll::slotDue(2000, 1000, 3600, 0, false));
  EXPECT_FALSE(mesh_poll::slotDue(2000, 1000, 3600, 0, true));
}

// -- isDue ------------------------------------------------------------------

TEST(PollSchedule, IsDueIsFalseForAnAdminTarget) {
  mesh_poll::TargetState t = blank();
  t.admin_seen = true;
  t.last_attempt = 0;
  EXPECT_FALSE(mesh_poll::isDue(t, kHour, 10 * kHour, 0));
}

TEST(PollSchedule, IsDueHonorsNextDueAt) {
  mesh_poll::TargetState t = blank();
  t.last_attempt = 0;
  t.next_due_at = 5000;
  EXPECT_FALSE(mesh_poll::isDue(t, kHour, 4999, 0));
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, 5000, 0));  // held until, not past
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, 5001, 0));
}

TEST(PollSchedule, IsDuePollsANeverPolledTarget) {
  mesh_poll::TargetState t = blank();
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, 1000000, 0));
}

TEST(PollSchedule, IsDueDoesNotPollAfterAClockStepBack) {
  mesh_poll::TargetState t = blank();
  t.last_attempt = 2000;
  EXPECT_FALSE(mesh_poll::isDue(t, kHour, 1000, 0));

  t.code = mesh_poll::CODE_NO_REPLY;
  t.no_reply_count = 1;
  t.last_success = 500;
  EXPECT_FALSE(mesh_poll::isDue(t, kHour, 1000, 0));
}

TEST(PollSchedule, IsDueQuickRetriesOnlyForRecentlyHeardTargets) {
  const uint32_t now = 2000000;
  mesh_poll::TargetState heard = blank();
  heard.code = mesh_poll::CODE_NO_REPLY;
  heard.no_reply_count = 1;
  heard.last_attempt = now - 1500;
  heard.last_success = now - kHour;
  EXPECT_TRUE(mesh_poll::isDue(heard, kHour, now, 0));

  mesh_poll::TargetState silent = blank();
  silent.code = mesh_poll::CODE_NO_REPLY;
  silent.no_reply_count = 1;
  silent.last_attempt = now - 1500;
  EXPECT_FALSE(mesh_poll::isDue(silent, kHour, now, 0));
}

TEST(PollSchedule, IsDueQuickRetryHasAnExactBoundary) {
  const uint32_t now = 2000000;
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_REPLY;
  t.no_reply_count = 1;
  t.last_success = now - kHour;

  t.last_attempt = now - (20 * 60) + 1;
  EXPECT_FALSE(mesh_poll::isDue(t, kHour, now, 0));
  t.last_attempt = now - (20 * 60);
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, now, 0));
}

TEST(PollSchedule, IsDueQuickRetryStopsAtTheDayOldSuccess) {
  const uint32_t now = 2000000;
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_REPLY;
  t.no_reply_count = 1;
  t.last_attempt = now - 1500;  // would be a quick retry if it were recent

  t.last_success = now - kDay + 1;
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, now, 0));
  t.last_success = now - kDay;
  EXPECT_FALSE(mesh_poll::isDue(t, kHour, now, 0));
}

TEST(PollSchedule, IsDueQuickRetryStopsAfterTwoMisses) {
  const uint32_t now = 2000000;
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_REPLY;
  t.no_reply_count = 2;
  t.last_attempt = now - 1500;
  t.last_success = now - kHour;
  EXPECT_FALSE(mesh_poll::isDue(t, kHour, now, 0));
}

TEST(PollSchedule, IsDueQuickRetryUsesTheShorterInterval) {
  const uint32_t now = 2000000;
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_REPLY;
  t.no_reply_count = 1;
  t.last_success = now - kHour;
  t.last_attempt = now - 600;

  EXPECT_TRUE(mesh_poll::isDue(t, 600, now, 0));  // min(interval, retry)
  t.last_attempt = now - 599;
  EXPECT_FALSE(mesh_poll::isDue(t, 600, now, 0));
}

TEST(PollSchedule, IsDueRetriesThreeTimesAnHourThenHourly) {
  mesh_poll::TargetState t = blank();
  pollStarted(t, mesh_poll::CODE_NO_REPLY, 0);
  EXPECT_FALSE(mesh_poll::isDue(t, kHour, 19 * 60, 0));
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, 20 * 60, 0));

  for (uint32_t i = 1; i <= 8; i++) pollStarted(t, mesh_poll::CODE_NO_REPLY, i * 1200);
  const uint32_t last = 8 * 1200;
  EXPECT_FALSE(mesh_poll::isDue(t, kHour, last + 1200, 0));
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, last + kHour, 0));

  mesh_poll::recordResult(t, mesh_poll::CODE_OK, last + kHour, false);
  EXPECT_EQ(0, t.no_reply_count);
}

TEST(PollSchedule, IsDueUsesADailySlotAfterADayUnheard) {
  const uint32_t now0 = 1000000;
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_REPLY;
  t.unheard_since = now0 - 25 * kHour;
  t.last_attempt = now0 - kHour;
  t.no_reply_count = 50;

  EXPECT_FALSE(mesh_poll::isDue(t, kHour, now0, 0));
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, now0 + 24 * kHour, 0));

  mesh_poll::recordResult(t, mesh_poll::CODE_OK, now0 + 24 * kHour, false);
  EXPECT_EQ(0U, t.unheard_since);
  t.last_attempt = now0 + 24 * kHour;
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, now0 + 25 * kHour + 1, 0));
}

TEST(PollSchedule, IsDueScalesThePhaseIntoTheDailyPeriod) {
  const uint32_t now = 1020000;
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_REPLY;
  t.no_reply_count = 5;
  t.unheard_since = now - 25 * kHour;
  // 1800 s into a 7200 s interval is 21600 s into the day. This last attempt
  // is after the unscaled 1800 s slot but before the scaled 21600 s one.
  t.last_attempt = 960000;
  EXPECT_TRUE(mesh_poll::isDue(t, 7200, now, 1800));
}

TEST(PollSchedule, IsDueGoesDailyWhenRepliesFlood) {
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_OK;
  t.flood_replies = 2;
  t.last_attempt = 2000001;
  EXPECT_FALSE(mesh_poll::isDue(t, kHour, 2000000 + 2 * kHour, 0));
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, 2000000 + 25 * kHour, 0));
}

TEST(PollSchedule, IsDueKeepsAnIntervalLongerThanADayWhenFlooding) {
  const uint32_t every = 3 * kDay;
  const uint32_t now = 1000000;
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_OK;
  t.flood_replies = 2;
  t.last_attempt = now - 100000;
  EXPECT_FALSE(mesh_poll::isDue(t, every, now, 0));
  t.last_attempt = now - every;
  EXPECT_TRUE(mesh_poll::isDue(t, every, now, 0));
}

TEST(PollSchedule, IsDueGoesDailyWithoutABatteryVoltage) {
  const uint32_t now = 1000000;
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_BATTERY;
  t.last_attempt = now - kHour;
  EXPECT_FALSE(mesh_poll::isDue(t, kHour, now, 0));

  t.last_attempt = now - kDay;
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, now, 0));
}

TEST(PollSchedule, IsDueRecentFailuresDoNotBackOff) {
  const uint32_t now0 = 1000000;
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_REPLY;
  t.unheard_since = now0 - 2 * kHour;
  t.last_attempt = now0 - kHour;
  t.no_reply_count = 50;
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, now0, 0));
}

// -- nextDueAt --------------------------------------------------------------

TEST(PollSchedule, NextDueIsNowWhenTheSlotIsDue) {
  mesh_poll::TargetState t = blank();
  t.last_attempt = 6000;  // before the 7200 slot
  EXPECT_EQ(8000U, mesh_poll::nextDueAt(t, kHour, 8000, 0));
  t.last_attempt = 0;     // never polled
  EXPECT_EQ(8000U, mesh_poll::nextDueAt(t, kHour, 8000, 0));
}

TEST(PollSchedule, NextDueWaitsForHalfAPeriodOrTheNextSlot) {
  mesh_poll::TargetState t = blank();
  t.last_attempt = 7000;  // in this slot once half a period has passed
  EXPECT_EQ(8800U, mesh_poll::nextDueAt(t, kHour, 8000, 0));

  t.last_attempt = 7200;  // already polled at this slot
  EXPECT_EQ(10800U, mesh_poll::nextDueAt(t, kHour, 8000, 0));

  t.last_attempt = 9000;  // clock stepped back
  EXPECT_EQ(10800U, mesh_poll::nextDueAt(t, kHour, 8000, 0));
}

TEST(PollSchedule, NextDueUsesThePhaseAndSurvivesAZeroInterval) {
  mesh_poll::TargetState t = blank();
  EXPECT_EQ(1800U, mesh_poll::nextDueAt(t, kHour, 1000, 600));
  EXPECT_EQ(1000U, mesh_poll::nextDueAt(t, 0, 1000, 0));
}

TEST(PollSchedule, NextDueShowsTheDailyBackoffs) {
  const uint32_t now = 100 * kDay + 5 * kHour;
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_BATTERY;
  t.last_attempt = now - kHour;
  t.last_success = t.last_attempt;
  EXPECT_EQ(101 * kDay, mesh_poll::nextDueAt(t, kHour, now, 0));

  t = blank();
  t.code = mesh_poll::CODE_NO_REPLY;
  t.no_reply_count = 5;
  t.last_attempt = now - kHour;
  t.unheard_since = now - 2 * kDay;
  EXPECT_EQ(101 * kDay, mesh_poll::nextDueAt(t, kHour, now, 0));
}

TEST(PollSchedule, NextDueShowsTheQuickRetry) {
  const uint32_t now = 100 * kDay;
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_REPLY;
  t.no_reply_count = 1;
  t.last_success = now - kHour;
  t.last_attempt = now - 5 * 60;
  t.unheard_since = t.last_attempt;
  EXPECT_EQ(now + 15 * 60, mesh_poll::nextDueAt(t, kHour, now, 0));
}

TEST(PollSchedule, NextDueAgreesWithIsDueOnAZeroIntervalQuickRetry) {
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_REPLY;
  t.no_reply_count = 1;
  t.last_success = 500;
  t.last_attempt = 2000;   // ahead of the clock
  EXPECT_TRUE(mesh_poll::isDue(t, 0, 1000, 0));
  EXPECT_EQ(1000U, mesh_poll::nextDueAt(t, 0, 1000, 0));
}

TEST(PollSchedule, NextDueHonorsTheHoldAndTheAdminStop) {
  mesh_poll::TargetState t = blank();
  t.next_due_at = 9000;
  EXPECT_EQ(9000U, mesh_poll::nextDueAt(t, kHour, 8000, 0));
  t.admin_seen = true;
  EXPECT_EQ(0xFFFFFFFFU, mesh_poll::nextDueAt(t, kHour, 8000, 0));
}

namespace {

uint32_t lcg(uint32_t& s) {
  s = s * 1664525u + 1013904223u;
  return s >> 8;
}

}  // namespace

// The display and the scheduler must agree: due at nextDueAt, never earlier.
TEST(PollSchedule, NextDueAgreesWithIsDue) {
  uint32_t seed = 12345;
  const uint32_t base = 1000 * kDay;
  const uint32_t intervals[] = {600, kHour, 2 * kHour, kDay, 2 * kDay};
  const uint8_t codes[] = {mesh_poll::CODE_NONE, mesh_poll::CODE_OK, mesh_poll::CODE_NO_BATTERY, mesh_poll::CODE_NO_REPLY};
  int scanned = 0;
  for (int i = 0; i < 400; i++) {
    mesh_poll::TargetState t = blank();
    const uint32_t interval = intervals[lcg(seed) % 5];
    const uint32_t phase = lcg(seed) % interval;
    const uint32_t now = base + lcg(seed) % (3 * kDay);
    t.code = codes[lcg(seed) % 4];
    t.no_reply_count = (uint8_t)(lcg(seed) % 4);
    t.flood_replies = (uint8_t)(lcg(seed) % 3);
    t.last_attempt = lcg(seed) % 8 == 0 ? 0 : now - lcg(seed) % (2 * kDay) + (lcg(seed) % 10 == 0 ? kHour : 0);
    t.last_success = lcg(seed) % 3 == 0 ? 0 : now - lcg(seed) % (2 * kDay) + (lcg(seed) % 10 == 0 ? kHour : 0);
    t.unheard_since = (t.code == mesh_poll::CODE_NO_REPLY && lcg(seed) % 2) ? now - lcg(seed) % (2 * kDay) : 0;
    t.next_due_at = lcg(seed) % 5 == 0 ? now + lcg(seed) % kDay : 0;

    const uint32_t at = mesh_poll::nextDueAt(t, interval, now, phase);
    ASSERT_TRUE(mesh_poll::isDue(t, interval, at, phase)) << "case " << i << " at " << at - now;
    if (at == now) continue;
    ASSERT_FALSE(mesh_poll::isDue(t, interval, at - 1, phase)) << "case " << i;
    // Every second up to it, when that is cheap; a sample otherwise.
    const uint32_t step = (at - now) <= 3 * kDay ? 1 : (at - now) / 50000 + 1;
    for (uint32_t s = now; s < at; s += step) {
      ASSERT_FALSE(mesh_poll::isDue(t, interval, s, phase)) << "case " << i << " early by " << at - s;
    }
    scanned++;
  }
  EXPECT_GT(scanned, 100);
}

// -- request cap ------------------------------------------------------------

TEST(PollSchedule, CapReachedCountsSendsInsideTheWindow) {
  const uint32_t now = 1000000;
  mesh_poll::TargetState t = blank();
  t.sends[0] = now - 1200;
  t.sends[1] = now - 600;

  uint32_t until = 0;
  EXPECT_TRUE(mesh_poll::capReached(t, kHour, 2, now, &until));
  EXPECT_EQ(now - 1200 + kHour, until);
  EXPECT_FALSE(mesh_poll::capReached(t, kHour, 3, now, &until));
}

TEST(PollSchedule, CapReachedExcludesTheWindowEdge) {
  const uint32_t now = 1000000;
  mesh_poll::TargetState t = blank();
  t.sends[0] = now - kHour;  // exactly one window ago
  t.sends[1] = now - 600;

  uint32_t until = 0;
  EXPECT_FALSE(mesh_poll::capReached(t, kHour, 2, now, &until));

  t.sends[0] = now - kHour + 1;
  EXPECT_TRUE(mesh_poll::capReached(t, kHour, 2, now, &until));
  EXPECT_EQ(now - kHour + 1 + kHour, until);
}

TEST(PollSchedule, CapReachedIgnoresEmptySlots) {
  const uint32_t now = 60;
  mesh_poll::TargetState t = blank();
  uint32_t until = 0;
  EXPECT_FALSE(mesh_poll::capReached(t, kHour, 1, now, &until));
}

TEST(PollSchedule, CapReachedWithAZeroLimitBlocks) {
  const uint32_t now = 1000;
  mesh_poll::TargetState t = blank();
  uint32_t until = 0;
  EXPECT_TRUE(mesh_poll::capReached(t, kHour, 0, now, &until));
  EXPECT_EQ(now, until);
}

// -- recordSend -------------------------------------------------------------

TEST(PollSchedule, RecordSendAppendsAndSetsTheAttempt) {
  mesh_poll::TargetState t = blank();
  mesh_poll::recordSend(t, 100);
  EXPECT_EQ(100U, t.last_attempt);
  EXPECT_EQ(0U, t.sends[0]);
  EXPECT_EQ(0U, t.sends[1]);
  EXPECT_EQ(0U, t.sends[2]);
  EXPECT_EQ(100U, t.sends[3]);
}

TEST(PollSchedule, RecordSendDropsTheOldestWhenFull) {
  mesh_poll::TargetState t = blank();
  for (uint32_t i = 1; i <= 5; i++) mesh_poll::recordSend(t, i * 100);
  EXPECT_EQ(200U, t.sends[0]);
  EXPECT_EQ(300U, t.sends[1]);
  EXPECT_EQ(400U, t.sends[2]);
  EXPECT_EQ(500U, t.sends[3]);
  EXPECT_EQ(500U, t.last_attempt);
}

TEST(PollSchedule, AGuestQuickRetryCountsTowardTheCap) {
  const uint32_t now = 1000000;
  mesh_poll::TargetState t = blank();
  t.last_success = now - kHour;
  pollStarted(t, mesh_poll::CODE_NO_REPLY, now);
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, now + 1201, 0));

  uint32_t until = 0;
  EXPECT_TRUE(mesh_poll::capReached(t, kHour, 1, now + 1201, &until));
  EXPECT_EQ(now + kHour, until);
}

// -- recordResult -----------------------------------------------------------

TEST(PollSchedule, RecordResultOkClearsTheMisses) {
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_REPLY;
  t.no_reply_count = 3;
  t.unheard_since = 100;
  t.last_success = 50;
  t.learned_pw = mesh_poll::LEARNED_HELLO;

  mesh_poll::recordResult(t, mesh_poll::CODE_OK, 1000, false);
  EXPECT_EQ(mesh_poll::CODE_OK, t.code);
  EXPECT_EQ(0, t.no_reply_count);
  EXPECT_EQ(0U, t.unheard_since);
  EXPECT_EQ(1000U, t.last_success);
  EXPECT_EQ(mesh_poll::LEARNED_HELLO, t.learned_pw);  // a reading doesn't touch the password
}

TEST(PollSchedule, RecordResultNoBatteryCountsAsAReading) {
  mesh_poll::TargetState t = blank();
  t.code = mesh_poll::CODE_NO_BATTERY;
  t.no_reply_count = 2;
  t.unheard_since = 100;
  mesh_poll::recordResult(t, mesh_poll::CODE_NO_BATTERY, 1000, false);
  EXPECT_EQ(1000U, t.last_success);
  EXPECT_EQ(0, t.no_reply_count);
  EXPECT_EQ(0U, t.unheard_since);
}

TEST(PollSchedule, RecordResultNoReplyCountsAndKeepsTheFirstMiss) {
  mesh_poll::TargetState t = blank();
  mesh_poll::recordResult(t, mesh_poll::CODE_NO_REPLY, 100, false);
  EXPECT_EQ(1, t.no_reply_count);
  EXPECT_EQ(100U, t.unheard_since);
  EXPECT_EQ(0U, t.last_success);

  mesh_poll::recordResult(t, mesh_poll::CODE_NO_REPLY, 200, false);
  EXPECT_EQ(2, t.no_reply_count);
  EXPECT_EQ(100U, t.unheard_since);
}

TEST(PollSchedule, RecordResultNoReplyWrapsTheMissCountToKeepTheCadence) {
  mesh_poll::TargetState t = blank();
  t.no_reply_count = 255;
  t.unheard_since = 100;
  mesh_poll::recordResult(t, mesh_poll::CODE_NO_REPLY, 200, false);
  EXPECT_EQ(253, t.no_reply_count);
}

TEST(PollSchedule, RecordResultNoReplyKeepsTheEveryThirdMissCadencePastSaturation) {
  mesh_poll::TargetState t = blank();
  t.no_reply_count = 250;
  t.unheard_since = 100;
  uint32_t now = 200;
  uint32_t unbounded = 250;
  for (int i = 0; i < 12; i++) {  // two wraps past 255
    now += 60;
    unbounded++;
    mesh_poll::recordResult(t, mesh_poll::CODE_NO_REPLY, now, false);
    EXPECT_EQ((unbounded + 1) % 3, (t.no_reply_count + 1) % 3) << i;
    EXPECT_GE(t.no_reply_count, 2);
  }
}

TEST(PollSchedule, RecordResultForgetsHelloAfterSevenDaysUnheard) {
  mesh_poll::TargetState t = blank();
  t.learned_pw = mesh_poll::LEARNED_HELLO;
  t.unheard_since = 1000;

  mesh_poll::recordResult(t, mesh_poll::CODE_NO_REPLY, 1000 + 7 * kDay - 1, false);
  EXPECT_EQ(mesh_poll::LEARNED_HELLO, t.learned_pw);

  t.no_reply_count = 0;
  mesh_poll::recordResult(t, mesh_poll::CODE_NO_REPLY, 1000 + 7 * kDay, false);
  EXPECT_EQ(mesh_poll::LEARNED_NONE, t.learned_pw);
}

TEST(PollSchedule, RecordResultForgetsBlankAfterSevenDaysUnheard) {
  mesh_poll::TargetState t = blank();
  t.learned_pw = mesh_poll::LEARNED_BLANK;
  t.unheard_since = 1000;

  mesh_poll::recordResult(t, mesh_poll::CODE_NO_REPLY, 1000 + 7 * kDay - 1, false);
  EXPECT_EQ(mesh_poll::LEARNED_BLANK, t.learned_pw);

  t.no_reply_count = 0;
  mesh_poll::recordResult(t, mesh_poll::CODE_NO_REPLY, 1000 + 7 * kDay, false);
  EXPECT_EQ(mesh_poll::LEARNED_NONE, t.learned_pw);
}

TEST(PollSchedule, RecordResultKeepsTheMissClockForUnsentPolls) {
  mesh_poll::TargetState t = blank();
  t.no_reply_count = 2;
  t.unheard_since = 100;
  t.last_success = 50;
  t.learned_pw = mesh_poll::LEARNED_HELLO;

  mesh_poll::recordResult(t, mesh_poll::CODE_NOT_DIRECT, 1000 + 8 * kDay, false);
  EXPECT_EQ(mesh_poll::CODE_NOT_DIRECT, t.code);
  EXPECT_EQ(2, t.no_reply_count);
  EXPECT_EQ(100U, t.unheard_since);
  EXPECT_EQ(50U, t.last_success);
  EXPECT_EQ(mesh_poll::LEARNED_HELLO, t.learned_pw);

  mesh_poll::recordResult(t, mesh_poll::CODE_ERROR, 1000 + 8 * kDay, false);
  EXPECT_EQ(mesh_poll::CODE_ERROR, t.code);
  EXPECT_EQ(100U, t.unheard_since);
}

TEST(PollSchedule, RecordResultStopsTheMissClockForAnyAnswer) {
  mesh_poll::TargetState t = blank();
  t.no_reply_count = 1;
  t.unheard_since = 100;
  mesh_poll::recordResult(t, mesh_poll::CODE_ADMIN_STOP, 1000, false);
  EXPECT_EQ(0U, t.unheard_since);
  EXPECT_EQ(1, t.no_reply_count);  // not a reading, so the count stands
}

TEST(PollSchedule, RecordResultRemembersAQuickRetry) {
  mesh_poll::TargetState t = blank();
  mesh_poll::recordResult(t, mesh_poll::CODE_NO_REPLY, 100, true);
  EXPECT_TRUE(t.retried);

  mesh_poll::recordResult(t, mesh_poll::CODE_NO_REPLY, 200, false);
  EXPECT_FALSE(t.retried);
}

// -- pickDue ----------------------------------------------------------------

TEST(PollSchedule, PickDueChoosesTheOldestAttempt) {
  mesh_poll::TargetState t[3] = {blank(), blank(), blank()};
  t[0].last_attempt = 500;
  t[1].last_attempt = 100;
  t[2].last_attempt = 300;
  const bool due[3] = {true, true, true};
  EXPECT_EQ(1, mesh_poll::pickDue(t, due, 3, 1000, 0));
}

TEST(PollSchedule, PickDueSkipsTargetsThatAreNotDue) {
  mesh_poll::TargetState t[3] = {blank(), blank(), blank()};
  t[0].last_attempt = 100;
  t[1].last_attempt = 200;
  t[2].last_attempt = 300;
  const bool due[3] = {false, false, true};
  EXPECT_EQ(2, mesh_poll::pickDue(t, due, 3, 1000, 0));
}

TEST(PollSchedule, PickDueReturnsMinusOneWhenNothingIsDue) {
  mesh_poll::TargetState t[2] = {blank(), blank()};
  const bool due[2] = {false, false};
  EXPECT_EQ(-1, mesh_poll::pickDue(t, due, 2, 1000, 0));
  EXPECT_EQ(-1, mesh_poll::pickDue(t, due, 0, 1000, 0));
  EXPECT_EQ(-1, mesh_poll::pickDue(nullptr, due, 2, 1000, 0));
}

TEST(PollSchedule, PickDueKeepsTheScheduledGap) {
  mesh_poll::TargetState t[1] = {blank()};
  const bool due[1] = {true};

  EXPECT_EQ(-1, mesh_poll::pickDue(t, due, 1, 1000, 950));
  EXPECT_EQ(0, mesh_poll::pickDue(t, due, 1, 1000, 940));  // exactly the gap
  EXPECT_EQ(-1, mesh_poll::pickDue(t, due, 1, 1000, 1100));  // clock stepped back
}

TEST(PollSchedule, PickDueTreatsZeroAsNeverScheduled) {
  mesh_poll::TargetState t[1] = {blank()};
  const bool due[1] = {true};
  EXPECT_EQ(0, mesh_poll::pickDue(t, due, 1, 30, 0));
  EXPECT_EQ(0, mesh_poll::pickDue(t, due, 1, 30, 0, 60));
}

TEST(PollSchedule, PickDueTiesKeepTheEarlierIndex) {
  mesh_poll::TargetState t[3] = {blank(), blank(), blank()};
  t[0].last_attempt = 200;
  t[1].last_attempt = 100;
  t[2].last_attempt = 100;
  const bool due[3] = {true, true, true};
  EXPECT_EQ(1, mesh_poll::pickDue(t, due, 3, 1000, 0));
}

// -- ported plugin scenarios ------------------------------------------------

TEST(PollSchedule, PollsAreSpreadAcrossTheInterval) {
  const uint32_t interval = 7200;
  constexpr uint8_t kCount = 4;
  uint32_t phase[kCount];
  for (uint8_t i = 0; i < kCount; i++) phase[i] = mesh_poll::spreadPhase(interval, i, kCount);
  EXPECT_EQ(0U, phase[0]);
  EXPECT_EQ(1800U, phase[1]);
  EXPECT_EQ(3600U, phase[2]);
  EXPECT_EQ(5400U, phase[3]);

  // A period boundary that still fits the 32-bit epoch.
  const uint32_t base = 555000UL * interval;
  uint32_t due_at[kCount] = {};
  for (uint8_t i = 0; i < kCount; i++) {
    for (uint32_t t = 0; t < interval; t += 60) {
      mesh_poll::TargetState st = blank();
      st.code = mesh_poll::CODE_OK;
      st.last_attempt = base - interval + phase[i];
      if (mesh_poll::isDue(st, interval, base + t, phase[i])) {
        due_at[i] = t;
        break;
      }
    }
  }
  EXPECT_EQ(0U, due_at[0]);
  EXPECT_EQ(1800U, due_at[1]);
  EXPECT_EQ(3600U, due_at[2]);
  EXPECT_EQ(5400U, due_at[3]);
}

TEST(PollSchedule, ASlotIsSkippedJustAfterATest) {
  const uint32_t base = 1000000UL * kHour;  // a slot boundary
  mesh_poll::TargetState st = blank();
  st.code = mesh_poll::CODE_OK;
  st.last_attempt = base - 600;  // tested ten minutes before the slot
  EXPECT_FALSE(mesh_poll::isDue(st, kHour, base, 0));
  EXPECT_TRUE(mesh_poll::isDue(st, kHour, base + kHour, 0));
}

TEST(PollSchedule, CapFailureHoldsUntilTheOldestSendLeaves) {
  const uint32_t now = 2000000;
  mesh_poll::TargetState t = blank();
  t.sends[0] = now - 1200;
  t.sends[1] = now - 600;

  uint32_t until = 0;
  ASSERT_TRUE(mesh_poll::capReached(t, kHour, 2, now, &until));
  t.next_due_at = until;
  EXPECT_FALSE(mesh_poll::isDue(t, kHour, now, 0));
  EXPECT_TRUE(mesh_poll::isDue(t, kHour, until, 0));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
