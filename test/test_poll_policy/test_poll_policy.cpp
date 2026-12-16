#include <gtest/gtest.h>

#include <stdint.h>
#include <string.h>

#include "helpers/poll/PollPolicy.h"

namespace {

void fillKey(uint8_t key[mesh_poll::kPubKeySize], uint8_t v) {
  memset(key, v, mesh_poll::kPubKeySize);
}

mesh_poll::Policy defaults() {
  mesh_poll::Policy p;
  mesh_poll::policyDefaults(p);
  return p;
}

bool atLeast(const char* mine, const char* minimum) {
  return mesh_poll::compareVersions(mine, minimum) >= 0;
}

}  // namespace

TEST(PollPolicy, DefaultsMatchTheUnclampedPolicy) {
  const mesh_poll::Policy p = defaults();
  EXPECT_EQ(3600U, p.direct_s);
  EXPECT_EQ(7200U, p.one_hop_s);
  EXPECT_EQ(1800U, p.grace_s);
  EXPECT_EQ(2, p.max_requests);
  EXPECT_STREQ("", p.version);
  EXPECT_FALSE(p.paused);
  EXPECT_EQ(0U, p.paused_until);
  EXPECT_FALSE(p.observer_blocked);
  EXPECT_FALSE(p.has_version_ok);
  EXPECT_EQ(0, p.excluded_count);
  EXPECT_EQ(0, p.node_window_count);
  EXPECT_FALSE(p.ever_fetched);
  EXPECT_EQ(0U, p.fetched_at);
  EXPECT_EQ(0, p.last_status);
  EXPECT_EQ(mesh_poll::READING_ENCRYPTED, p.reading_format);
  EXPECT_EQ(0, p.mqtt_host_count);
  EXPECT_STREQ("", p.mqtt_hosts[0]);
}

TEST(PollPolicy, ClampLeavesTheReadingFormatAndHostsAlone) {
  mesh_poll::Policy p = defaults();
  p.reading_format = mesh_poll::READING_TELEMETRY;
  p.mqtt_host_count = 2;
  strcpy(p.mqtt_hosts[0], "broker.example.org");
  strcpy(p.mqtt_hosts[1], "mqtt.example.net");

  mesh_poll::policyClamp(p);

  EXPECT_EQ(mesh_poll::READING_TELEMETRY, p.reading_format);
  EXPECT_EQ(2, p.mqtt_host_count);
  EXPECT_STREQ("broker.example.org", p.mqtt_hosts[0]);
  EXPECT_STREQ("mqtt.example.net", p.mqtt_hosts[1]);
}

TEST(PollPolicy, ClampPullsEveryLimitOntoItsEdge) {
  mesh_poll::Policy p = defaults();
  p.direct_s = 900;
  p.one_hop_s = 999999;
  p.grace_s = 60;
  p.max_requests = 9;
  p.paused = true;  // a real true stays; only the caller maps JSON
  fillKey(p.excluded[0], 0x11);
  p.excluded_count = 1;
  fillKey(p.node_windows[0].node, 0x22);
  p.node_windows[0].window_s = 600;
  fillKey(p.node_windows[1].node, 0x33);
  p.node_windows[1].window_s = 14400;
  p.node_window_count = 2;

  mesh_poll::policyClamp(p);

  EXPECT_EQ(1800U, p.direct_s);
  EXPECT_EQ(86400U, p.one_hop_s);
  EXPECT_EQ(600U, p.grace_s);
  EXPECT_EQ(3, p.max_requests);
  EXPECT_TRUE(p.paused);
  EXPECT_EQ(1800U, p.node_windows[0].window_s);
  EXPECT_EQ(14400U, p.node_windows[1].window_s);
  EXPECT_EQ(1, p.excluded_count);
}

TEST(PollPolicy, ClampLeavesInteriorValuesAndCapsCounts) {
  mesh_poll::Policy p = defaults();
  p.direct_s = 1800;
  p.one_hop_s = 3600;
  p.grace_s = 7200;
  p.max_requests = 1;
  p.excluded_count = 255;
  p.node_window_count = 255;
  p.node_windows[0].window_s = 86400;
  memset(p.version, 'A', sizeof(p.version));
  memset(p.min_plugin_version, 'B', sizeof(p.min_plugin_version));

  mesh_poll::policyClamp(p);

  EXPECT_EQ(1800U, p.direct_s);
  EXPECT_EQ(3600U, p.one_hop_s);
  EXPECT_EQ(7200U, p.grace_s);
  EXPECT_EQ(1, p.max_requests);
  EXPECT_EQ(mesh_poll::kMaxExcluded, p.excluded_count);
  EXPECT_EQ(1, p.node_window_count);  // the seven unset entries are dropped
  EXPECT_EQ(86400U, p.node_windows[0].window_s);
  EXPECT_EQ('\0', p.version[sizeof(p.version) - 1]);
  EXPECT_EQ('\0', p.min_plugin_version[sizeof(p.min_plugin_version) - 1]);
}

TEST(PollPolicy, ZeroNodeWindowIsDroppedSoTheHopDefaultApplies) {
  // A stored 0 means "no window for this node", as the plugin reads it.
  mesh_poll::Policy p = defaults();
  uint8_t node[mesh_poll::kPubKeySize];
  fillKey(node, 0x44);
  memcpy(p.node_windows[0].node, node, mesh_poll::kPubKeySize);
  p.node_windows[0].window_s = 0;
  p.node_window_count = 1;

  mesh_poll::policyClamp(p);

  EXPECT_EQ(0, p.node_window_count);
  EXPECT_EQ(3600U, mesh_poll::policyWindow(p, node, 0, 0));
  EXPECT_EQ(7200U, mesh_poll::policyWindow(p, node, 1, 0));
}

TEST(PollPolicy, ClampKeepsOnlyTheValidNodeWindowsInOrder) {
  mesh_poll::Policy p = defaults();
  uint8_t a[mesh_poll::kPubKeySize];
  uint8_t b[mesh_poll::kPubKeySize];
  uint8_t c[mesh_poll::kPubKeySize];
  fillKey(a, 0x0a);
  fillKey(b, 0x0b);
  fillKey(c, 0x0c);
  memcpy(p.node_windows[0].node, a, mesh_poll::kPubKeySize);
  p.node_windows[0].window_s = 0;
  memcpy(p.node_windows[1].node, b, mesh_poll::kPubKeySize);
  p.node_windows[1].window_s = 3600;
  memcpy(p.node_windows[2].node, c, mesh_poll::kPubKeySize);
  p.node_windows[2].window_s = 0;
  memcpy(p.node_windows[3].node, a, mesh_poll::kPubKeySize);
  p.node_windows[3].window_s = 5U * 3600U;
  p.node_window_count = 4;

  mesh_poll::policyClamp(p);

  ASSERT_EQ(2, p.node_window_count);
  EXPECT_EQ(0, memcmp(p.node_windows[0].node, b, mesh_poll::kPubKeySize));
  EXPECT_EQ(3600U, p.node_windows[0].window_s);
  EXPECT_EQ(0, memcmp(p.node_windows[1].node, a, mesh_poll::kPubKeySize));
  EXPECT_EQ(5U * 3600U, p.node_windows[1].window_s);
}

TEST(PollPolicy, VersionCompareIsNumericAndTreatsGarbageAsZero) {
  EXPECT_TRUE(atLeast("0.8.0", ""));
  EXPECT_TRUE(atLeast("0.8.0", "0.8.0"));
  EXPECT_TRUE(atLeast("0.8.10", "0.8.2"));
  EXPECT_FALSE(atLeast("0.8.1", "0.8.2"));
  EXPECT_FALSE(atLeast("garbage", "0.0.1"));

  EXPECT_EQ(0, mesh_poll::compareVersions("v1.2.3", "1.2.3"));
  EXPECT_EQ(0, mesh_poll::compareVersions("  v1.2.3-beta", "1.2.3"));
  EXPECT_EQ(0, mesh_poll::compareVersions("1.2.3.4", "1.2.3"));
  EXPECT_EQ(0, mesh_poll::compareVersions("01.02.03", "1.2.3"));
  EXPECT_LT(mesh_poll::compareVersions("V1.2.3", "1.2.3"), 0);
  EXPECT_LT(mesh_poll::compareVersions("1.2", "1.2.0"), 0);
  EXPECT_LT(mesh_poll::compareVersions(nullptr, "0.0.1"), 0);
  EXPECT_GT(mesh_poll::compareVersions("1.0.0", nullptr), 0);
  EXPECT_GT(mesh_poll::compareVersions("1.0.0", "garbage"), 0);
  EXPECT_GT(mesh_poll::compareVersions("2.0.0", "1.9.9"), 0);
  EXPECT_EQ(0, mesh_poll::compareVersions(nullptr, ""));
  EXPECT_GT(mesh_poll::compareVersions("999999999999.0.0", "1.0.0"), 0);
}

TEST(PollPolicy, GateOrderIsBlockedThenVersionThenPause) {
  mesh_poll::Policy p = defaults();
  p.observer_blocked = true;
  p.has_version_ok = true;
  p.version_ok = false;
  p.paused = true;
  p.paused_until = 0;
  EXPECT_EQ(mesh_poll::GATE_BLOCKED, mesh_poll::policyGate(p, "0.11.1", 1'000'000));
  EXPECT_STREQ("blocked", mesh_poll::gateName(mesh_poll::policyGate(p, "0.11.1", 1'000'000)));

  p.observer_blocked = false;
  EXPECT_EQ(mesh_poll::GATE_VERSION, mesh_poll::policyGate(p, "9.9.9", 1'000'000));
  EXPECT_STREQ("version_disabled", mesh_poll::gateName(mesh_poll::GATE_VERSION));

  p.version_ok = true;
  EXPECT_EQ(mesh_poll::GATE_PAUSED, mesh_poll::policyGate(p, "9.9.9", 1'000'000));
  EXPECT_STREQ("paused", mesh_poll::gateName(mesh_poll::GATE_PAUSED));
  EXPECT_STREQ("none", mesh_poll::gateName(mesh_poll::GATE_OPEN));
}

TEST(PollPolicy, VersionOkIsForTheBuildThatAsked) {
  mesh_poll::Policy p = defaults();
  strcpy(p.min_plugin_version, "9.9.9");
  p.has_version_ok = true;
  p.version_ok = false;
  // The server said no, even though a high local version would pass the minimum.
  EXPECT_EQ(mesh_poll::GATE_VERSION, mesh_poll::policyGate(p, "9.9.9", 50));

  p.version_ok = true;
  // The server said yes, even though this build is below the minimum.
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::policyGate(p, "0.11.1", 50));

  // Upgrade: the saved answer was about the old build, so it is judged afresh.
  p.has_version_ok = false;
  p.version_ok = false;
  EXPECT_EQ(mesh_poll::GATE_VERSION, mesh_poll::policyGate(p, "0.11.1", 50));
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::policyGate(p, "9.9.9", 50));
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::policyGate(p, "v9.9.10", 50));
  EXPECT_EQ(mesh_poll::GATE_VERSION, mesh_poll::policyGate(p, "garbage", 50));
  strcpy(p.min_plugin_version, "0.0.1");
  EXPECT_EQ(mesh_poll::GATE_VERSION, mesh_poll::policyGate(p, "garbage", 50));
  EXPECT_EQ(mesh_poll::GATE_VERSION, mesh_poll::policyGate(p, nullptr, 50));
  strcpy(p.min_plugin_version, "");
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::policyGate(p, nullptr, 50));
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::policyGate(p, "garbage", 50));
}

TEST(PollPolicy, PauseWithNoEndStaysAndAnEndLiftsItself) {
  mesh_poll::Policy p = defaults();
  p.paused = true;
  p.paused_until = 0;
  p.last_status = 0;
  p.ever_fetched = true;
  EXPECT_EQ(mesh_poll::GATE_PAUSED, mesh_poll::policyGate(p, "0.11.1", 0));
  EXPECT_EQ(mesh_poll::GATE_PAUSED, mesh_poll::policyGate(p, "0.11.1", 4'000'000'000U));

  const uint32_t now = 1'700'000'000U;
  p.paused_until = now + 600;
  EXPECT_EQ(mesh_poll::GATE_PAUSED, mesh_poll::policyGate(p, "0.11.1", now));
  EXPECT_EQ(mesh_poll::GATE_PAUSED, mesh_poll::policyGate(p, "0.11.1", p.paused_until - 1));
  // CoreScope can be down when the end arrives; the flag itself is not cleared.
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::policyGate(p, "0.11.1", p.paused_until));
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::policyGate(p, "0.11.1", p.paused_until + 1));
  EXPECT_TRUE(p.paused);
}

TEST(PollPolicy, SavedGateKeepsTheSwitchesAndStillLiftsAPause) {
  mesh_poll::Policy p = defaults();
  p.observer_blocked = true;
  p.has_version_ok = true;
  p.version_ok = false;
  p.paused = true;
  p.paused_until = 5'000;
  const mesh_poll::SavedGate saved = mesh_poll::savedGateFrom(p, "0.11.1");
  EXPECT_TRUE(saved.blocked);
  EXPECT_TRUE(saved.version_disabled);
  EXPECT_TRUE(saved.paused);
  EXPECT_EQ(mesh_poll::GATE_BLOCKED, mesh_poll::savedGate(saved, 4'000));

  mesh_poll::SavedGate lifted = saved;
  lifted.blocked = false;
  EXPECT_EQ(mesh_poll::GATE_VERSION, mesh_poll::savedGate(lifted, 4'000));
  lifted.version_disabled = false;
  EXPECT_EQ(mesh_poll::GATE_PAUSED, mesh_poll::savedGate(lifted, 4'999));
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::savedGate(lifted, 5'000));

  // A later build re-judges the minimum; the stored snapshot does not.
  p.observer_blocked = false;
  p.has_version_ok = false;
  p.paused = false;
  strcpy(p.min_plugin_version, "9.9.9");
  const mesh_poll::SavedGate old_build = mesh_poll::savedGateFrom(p, "0.11.1");
  const mesh_poll::SavedGate new_build = mesh_poll::savedGateFrom(p, "9.9.9");
  EXPECT_TRUE(old_build.version_disabled);
  EXPECT_FALSE(new_build.version_disabled);
  EXPECT_EQ(mesh_poll::GATE_VERSION, mesh_poll::savedGate(old_build, 10));
  EXPECT_EQ(mesh_poll::GATE_OPEN, mesh_poll::savedGate(new_build, 10));
}

TEST(PollPolicy, ExclusionIsAnExactKey) {
  mesh_poll::Policy p = defaults();
  uint8_t node[mesh_poll::kPubKeySize];
  uint8_t other[mesh_poll::kPubKeySize];
  fillKey(node, 0xAB);
  fillKey(other, 0xAB);
  other[31] = 0xAC;
  fillKey(p.excluded[0], 0x11);
  memcpy(p.excluded[1], node, mesh_poll::kPubKeySize);
  p.excluded_count = 2;

  EXPECT_TRUE(mesh_poll::policyExcluded(p, node));
  EXPECT_FALSE(mesh_poll::policyExcluded(p, other));
  EXPECT_FALSE(mesh_poll::policyExcluded(p, nullptr));

  p.excluded_count = 0;
  EXPECT_FALSE(mesh_poll::policyExcluded(p, node));
  p.excluded_count = 255;
  EXPECT_TRUE(mesh_poll::policyExcluded(p, node));
}

TEST(PollPolicy, StaleCopyDoublesTheWindowAndA404DoesNot) {
  mesh_poll::Policy p = defaults();
  uint8_t direct[mesh_poll::kPubKeySize];
  uint8_t relay[mesh_poll::kPubKeySize];
  uint8_t custom[mesh_poll::kPubKeySize];
  fillKey(direct, 1);
  fillKey(relay, 2);
  fillKey(custom, 3);
  memcpy(p.node_windows[0].node, custom, mesh_poll::kPubKeySize);
  p.node_windows[0].window_s = 4U * 3600U;
  p.node_window_count = 1;

  const uint32_t now = 1'000'000 + 7U * 3600U;
  EXPECT_FALSE(mesh_poll::policyStale(p, now));
  EXPECT_EQ(3600U, mesh_poll::policyWindow(p, direct, 0, now));
  EXPECT_EQ(7200U, mesh_poll::policyWindow(p, relay, 1, now));
  EXPECT_EQ(7200U, mesh_poll::policyWindow(p, relay, 5, now));
  EXPECT_EQ(4U * 3600U, mesh_poll::policyWindow(p, custom, 0, now));

  p.ever_fetched = true;
  p.fetched_at = now - 7U * 3600U;
  p.last_status = 200;
  EXPECT_FALSE(mesh_poll::policyStale(p, now));
  EXPECT_EQ(3600U, mesh_poll::policyWindow(p, direct, 0, now));

  p.last_status = 0;
  EXPECT_TRUE(mesh_poll::policyStale(p, now));
  EXPECT_EQ(7200U, mesh_poll::policyWindow(p, direct, 0, now));
  EXPECT_EQ(8U * 3600U, mesh_poll::policyWindow(p, custom, 1, now));

  p.last_status = 404;
  EXPECT_FALSE(mesh_poll::policyStale(p, now));
  EXPECT_EQ(3600U, mesh_poll::policyWindow(p, direct, 0, now));

  p.last_status = 500;
  p.fetched_at = now - mesh_poll::kStalePolicyS;
  EXPECT_FALSE(mesh_poll::policyStale(p, now));
  p.fetched_at = now - mesh_poll::kStalePolicyS - 1;
  EXPECT_TRUE(mesh_poll::policyStale(p, now));

  p.fetched_at = now + 10;
  EXPECT_FALSE(mesh_poll::policyStale(p, now));
  p.fetched_at = 0;
  EXPECT_FALSE(mesh_poll::policyStale(p, now));
  EXPECT_EQ(3600U, mesh_poll::policyWindow(p, nullptr, 0, now));
}

TEST(PollPolicy, IsoUtcRoundTripsAndRejectsWhatIsNotUtc) {
  char tiny[8];
  EXPECT_EQ(0U, mesh_poll::formatIsoUtc(0, nullptr, 32));
  EXPECT_EQ(0U, mesh_poll::formatIsoUtc(0, tiny, sizeof(tiny)));
  char buf[32];
  EXPECT_EQ(0U, mesh_poll::formatIsoUtc(0, buf, 20));
  EXPECT_EQ(20U, mesh_poll::formatIsoUtc(0, buf, 21));
  EXPECT_STREQ("1970-01-01T00:00:00Z", buf);

  EXPECT_EQ(20U, mesh_poll::formatIsoUtc(946684800U, buf, sizeof(buf)));
  EXPECT_STREQ("2000-01-01T00:00:00Z", buf);
  EXPECT_EQ(20U, mesh_poll::formatIsoUtc(1609459200U, buf, sizeof(buf)));
  EXPECT_STREQ("2021-01-01T00:00:00Z", buf);

  uint32_t back = 1;
  ASSERT_TRUE(mesh_poll::parseIsoUtc(buf, &back));
  EXPECT_EQ(1609459200U, back);

  for (uint32_t t = 0; t < 86400U * 40U; t += 3600U) {
    ASSERT_EQ(20U, mesh_poll::formatIsoUtc(t, buf, sizeof(buf)));
    ASSERT_TRUE(mesh_poll::parseIsoUtc(buf, &back)) << buf;
    EXPECT_EQ(t, back) << buf;
  }
  ASSERT_EQ(20U, mesh_poll::formatIsoUtc(UINT32_MAX, buf, sizeof(buf)));
  ASSERT_TRUE(mesh_poll::parseIsoUtc(buf, &back));
  EXPECT_EQ(UINT32_MAX, back);

  uint32_t leap = 0, next = 0;
  ASSERT_TRUE(mesh_poll::parseIsoUtc("2024-02-29T00:00:00Z", &leap));
  ASSERT_TRUE(mesh_poll::parseIsoUtc("2024-03-01T00:00:00Z", &next));
  EXPECT_EQ(86400U, next - leap);
  ASSERT_TRUE(mesh_poll::parseIsoUtc("2024-02-28T00:00:00Z", &back));
  EXPECT_EQ(86400U, leap - back);

  uint32_t zulu = 0, offset = 0, frac = 0, space = 0, basic = 0;
  ASSERT_TRUE(mesh_poll::parseIsoUtc("2026-11-01T10:00:00Z", &zulu));
  ASSERT_TRUE(mesh_poll::parseIsoUtc("2026-11-01T10:00:00+00:00", &offset));
  ASSERT_TRUE(mesh_poll::parseIsoUtc("2026-11-01T10:00:00.123456Z", &frac));
  ASSERT_TRUE(mesh_poll::parseIsoUtc("2026-11-01 10:00:00z", &space));
  ASSERT_TRUE(mesh_poll::parseIsoUtc("2026-11-01T10:00:00+0000", &basic));
  EXPECT_EQ(zulu, offset);
  EXPECT_EQ(zulu, frac);
  EXPECT_EQ(zulu, space);
  EXPECT_EQ(zulu, basic);
  ASSERT_TRUE(mesh_poll::parseIsoUtc("2026-11-01T11:00:00+01:00", &offset));
  EXPECT_EQ(zulu, offset);
  ASSERT_TRUE(mesh_poll::parseIsoUtc("2026-11-01T05:00:00-05:00", &offset));
  EXPECT_EQ(zulu, offset);
  ASSERT_TRUE(mesh_poll::parseIsoUtc("1970-01-01T00:00:01.999Z", &frac));
  EXPECT_EQ(1U, frac);
  ASSERT_TRUE(mesh_poll::parseIsoUtc("1970-01-01T01:00:00+01:00", &offset));
  EXPECT_EQ(0U, offset);

  EXPECT_FALSE(mesh_poll::parseIsoUtc(nullptr, &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("2026-11-01T10:00:00Z", nullptr));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("2026-11-01T10:00:00", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("2026-11-01t10:00:00Z", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("2026-11-01", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("nope", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("2026-13-01T00:00:00Z", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("2023-02-29T00:00:00Z", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("2024-02-30T00:00:00Z", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("2024-01-01T24:00:00Z", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("2024-01-01T00:60:00Z", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("2024-01-01T00:00:60Z", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("2026-11-01T10:00:00Z ", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("2026-11-01T10:00:00.Z", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("1970-01-01T00:00:00+01:00", &back));
  EXPECT_FALSE(mesh_poll::parseIsoUtc("9999-12-31T23:59:59Z", &back));
}

TEST(PollPolicy, FastModeDropsTheTimeFloorsToAMinute) {
  mesh_poll::Policy p;
  mesh_poll::policyDefaults(p);
  p.direct_s = 120;
  p.one_hop_s = 30;
  p.grace_s = 90;
  p.node_window_count = 1;
  p.node_windows[0].window_s = 45;
  mesh_poll::Policy normal = p;
  mesh_poll::policyClamp(normal);
  EXPECT_EQ(mesh_poll::kDirectMinS, normal.direct_s);
  EXPECT_EQ(mesh_poll::kOneHopMinS, normal.one_hop_s);
  EXPECT_EQ(mesh_poll::kGraceMinS, normal.grace_s);
  EXPECT_EQ(mesh_poll::kDirectMinS, normal.node_windows[0].window_s);

  mesh_poll::policyClamp(p, true);
  EXPECT_EQ(120U, p.direct_s);
  EXPECT_EQ(60U, p.one_hop_s);
  EXPECT_EQ(90U, p.grace_s);
  EXPECT_EQ(60U, p.node_windows[0].window_s);
  p.direct_s = 2 * mesh_poll::kDay;
  mesh_poll::policyClamp(p, true);
  EXPECT_EQ(mesh_poll::kDirectMaxS, p.direct_s);
}

TEST(PollPolicy, ATruncatedListFailsSafeForNodesItWasNotReadFor) {
  mesh_poll::Policy p;
  mesh_poll::policyDefaults(p);
  uint8_t listed[mesh_poll::kPubKeySize], other[mesh_poll::kPubKeySize];
  memset(listed, 1, sizeof(listed));
  memset(other, 2, sizeof(other));
  memcpy(p.excluded[0], listed, sizeof(listed));
  p.excluded_count = 1;
  p.node_windows[0].window_s = 7200;
  memcpy(p.node_windows[0].node, listed, sizeof(listed));
  p.node_window_count = 1;
  // Complete lists: as before.
  EXPECT_TRUE(mesh_poll::policyExcludesTarget(p, listed, false));
  EXPECT_FALSE(mesh_poll::policyExcludesTarget(p, other, false));
  EXPECT_EQ(3600U, mesh_poll::policyWindowFor(p, other, 0, 1000, false));
  // Truncated: a node the reply was read for keeps its answer; any other is excluded and waits a day.
  p.excluded_truncated = true;
  p.windows_truncated = true;
  EXPECT_FALSE(mesh_poll::policyExcludesTarget(p, other, true));
  EXPECT_TRUE(mesh_poll::policyExcludesTarget(p, other, false));
  EXPECT_TRUE(mesh_poll::policyExcludesTarget(p, listed, true));
  EXPECT_EQ(3600U, mesh_poll::policyWindowFor(p, other, 0, 1000, true));
  EXPECT_EQ(mesh_poll::kDirectMaxS, mesh_poll::policyWindowFor(p, other, 0, 1000, false));
  EXPECT_EQ(7200U, mesh_poll::policyWindowFor(p, listed, 0, 1000, false));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
