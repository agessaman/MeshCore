#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include "helpers/poll/PollControlJson.h"

namespace {

// Replies captured from corescope_stub.py.
const char kOwnersEmbedded[] =
    "{\"observer\":\"1111111111111111111111111111111111111111111111111111111111111111\",\"nodes\":{"
    "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\":{\"role\":\"polling\",\"mine\":true,"
    "\"owner\":\"1111111111111111111111111111111111111111111111111111111111111111\",\"owner_hops\":0,"
    "\"latest_ts\":\"2026-11-12T10:00:00Z\"},"
    "\"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd\":{\"role\":\"standby\",\"mine\":false,"
    "\"owner\":\"2222222222222222222222222222222222222222222222222222222222222222\",\"owner_name\":\"other\","
    "\"owner_hops\":1,\"standby_rank\":2,\"latest_ts\":\"2026-11-12T09:30:00.123+00:00\"}},"
    "\"policy\":{\"direct_s\":3600,\"one_hop_s\":7200,\"grace_s\":1800,\"max_requests\":2,\"version\":\"stub-7\","
    "\"paused\":true,\"paused_reason\":\"\",\"paused_until\":\"2026-11-12T18:00:00Z\",\"excluded_nodes\":"
    "[\"BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB\"],\"node_windows\":"
    "{\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\":5400},\"min_plugin_version\":\"0.11.0\","
    "\"min_version_reason\":\"\",\"observer_blocked\":false,\"version_ok\":true}}";

const char kOwnersPlain[] =
    "{\"observer\":\"1111111111111111111111111111111111111111111111111111111111111111\",\"nodes\":{"
    "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\":{\"role\":\"polling\",\"mine\":true,"
    "\"owner\":\"1111111111111111111111111111111111111111111111111111111111111111\",\"owner_hops\":0,"
    "\"latest_ts\":\"2026-11-12T10:00:00Z\"}}}";

const char kPolicyPlain[] =
    "{\"direct_s\":3600,\"one_hop_s\":7200,\"grace_s\":1800,\"max_requests\":2,\"version\":\"stub-7\","
    "\"paused\":false,\"paused_reason\":\"\",\"paused_until\":\"\",\"excluded_nodes\":"
    "[\"BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB\"],\"node_windows\":"
    "{\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\":5400},\"min_plugin_version\":\"\","
    "\"min_version_reason\":\"\",\"observer_blocked\":false}";

const char kSharedKey[] =
    "{\"name\":\"shared guest\",\"version\":1,"
    "\"public_key\":\"03a107bff3ce10be1d70dd18e74bc09967e4d6309ba50d5f1ddc8664125531b8\","
    "\"private_key\":\"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\"}";

void fill(uint8_t key[mesh_poll::kPubKeySize], uint8_t b) { memset(key, b, mesh_poll::kPubKeySize); }

std::string hexKey(char c) { return std::string(64, c); }

std::string pubHexId(uint8_t id) {
  static const char* h = "0123456789abcdef";
  std::string s(64, '0');
  s[0] = h[id >> 4];
  s[1] = h[id & 0xf];
  return s;
}

void keyFromId(uint8_t key[mesh_poll::kPubKeySize], uint8_t id) {
  memset(key, 0, mesh_poll::kPubKeySize);
  key[0] = id;
}

struct RankSpec {
  uint8_t id;
  const char* role;
  int rank;
  bool mine;
  bool requested;
};

std::string rankBody(const RankSpec* specs, int n) {
  std::string b = "{\"nodes\":{";
  for (int i = 0; i < n; i++) {
    if (i) b += ",";
    b += "\"" + pubHexId(specs[i].id) + "\":{\"role\":\"" + specs[i].role + "\",\"mine\":";
    b += specs[i].mine ? "true" : "false";
    b += ",\"standby_rank\":" + std::to_string(specs[i].rank);
    b += ",\"requested\":";
    b += specs[i].requested ? "true" : "false";
    b += "}";
  }
  b += "}}";
  return b;
}

std::string hexRun(const char* pair, int nbytes) {
  std::string s;
  for (int i = 0; i < nbytes; i++) s += pair;
  return s;
}

struct ReqParse {
  uint8_t targets[mesh_poll::kMaxTargets][mesh_poll::kPubKeySize];
  mesh_poll::OwnerEntry out[mesh_poll::kMaxTargets];
  mesh_poll::RequestedEntry requested[mesh_poll::kMaxTargets];
  mesh_poll::Policy policy;
  uint8_t requested_count = 0;
  bool nodes_ok = false;
  bool has_policy = false;
  ReqParse() {
    memset(targets, 0, sizeof(targets));
    memset(requested, 0x5a, sizeof(requested));
  }
  bool parse(const std::string& body, uint8_t ntargets, uint8_t cap) {
    requested_count = 0xff;
    return mesh_poll::parseOwnersReply(body.data(), body.size(), targets, ntargets, out, &nodes_ok,
                                  &policy, &has_policy, nullptr, cap, requested, &requested_count);
  }
};

bool envelopeBytes(const mesh_poll::PwEnvelope& pw, uint8_t epk, uint8_t ct, uint8_t tag) {
  for (int i = 0; i < 32; i++) if (pw.epk[i] != epk || pw.tag[i] != tag) return false;
  for (int i = 0; i < 16; i++) if (pw.ct[i] != ct) return false;
  return true;
}

struct Owners {
  uint8_t targets[mesh_poll::kMaxTargets][mesh_poll::kPubKeySize];
  mesh_poll::OwnerEntry out[mesh_poll::kMaxTargets];
  mesh_poll::Policy policy;
  bool nodes_ok = false;
  bool has_policy = false;
  Owners() { memset(targets, 0, sizeof(targets)); }
  bool parse(const std::string& body, uint8_t count) {
    return mesh_poll::parseOwnersReply(body.data(), body.size(), targets, count, out, &nodes_ok,
                                  &policy, &has_policy);
  }
};

}  // namespace

TEST(PollControlJson, OwnersFromStubWithEmbeddedPolicy) {
  Owners o;
  fill(o.targets[0], 0xdd);
  fill(o.targets[1], 0xaa);
  fill(o.targets[2], 0xee);
  ASSERT_TRUE(o.parse(kOwnersEmbedded, 3));
  EXPECT_TRUE(o.nodes_ok);

  EXPECT_TRUE(o.out[0].present);
  EXPECT_EQ(mesh_poll::OWNER_ROLE_STANDBY, o.out[0].role);
  EXPECT_FALSE(o.out[0].mine);
  EXPECT_EQ(2, o.out[0].standby_rank);
  EXPECT_EQ(1, o.out[0].owner_hops);
  uint32_t t = 0;
  ASSERT_TRUE(mesh_poll::parseIsoUtc("2026-11-12T09:30:00Z", &t));
  EXPECT_EQ(t, o.out[0].latest_ts);
  EXPECT_EQ(mesh_poll::ROLE_STANDBY, mesh_poll::mapRole(true, o.out[0]));

  EXPECT_TRUE(o.out[1].present);
  EXPECT_EQ(mesh_poll::OWNER_ROLE_POLLING, o.out[1].role);
  EXPECT_TRUE(o.out[1].mine);
  EXPECT_EQ(1, o.out[1].standby_rank);
  EXPECT_EQ(0, o.out[1].owner_hops);
  EXPECT_EQ(mesh_poll::ROLE_POLLER, mesh_poll::mapRole(true, o.out[1]));

  EXPECT_FALSE(o.out[2].present);
  EXPECT_FALSE(o.out[3].present);

  ASSERT_TRUE(o.has_policy);
  EXPECT_TRUE(o.policy.paused);
  ASSERT_TRUE(mesh_poll::parseIsoUtc("2026-11-12T18:00:00Z", &t));
  EXPECT_EQ(t, o.policy.paused_until);
  EXPECT_STREQ("stub-7", o.policy.version);
  EXPECT_STREQ("0.11.0", o.policy.min_plugin_version);
  EXPECT_TRUE(o.policy.has_version_ok);
  EXPECT_TRUE(o.policy.version_ok);
  EXPECT_FALSE(o.policy.observer_blocked);
  ASSERT_EQ(1, o.policy.excluded_count);
  uint8_t bb[mesh_poll::kPubKeySize];
  fill(bb, 0xbb);
  EXPECT_TRUE(mesh_poll::policyExcluded(o.policy, bb));
  ASSERT_EQ(1, o.policy.node_window_count);
  EXPECT_EQ(5400u, o.policy.node_windows[0].window_s);
  EXPECT_EQ(mesh_poll::GATE_PAUSED, mesh_poll::policyGate(o.policy, mesh_poll::kPluginVersion, t - 1));
}

TEST(PollControlJson, OwnersWithoutPolicy) {
  Owners o;
  fill(o.targets[0], 0xaa);
  ASSERT_TRUE(o.parse(kOwnersPlain, 1));
  EXPECT_TRUE(o.nodes_ok);
  EXPECT_FALSE(o.has_policy);
  EXPECT_TRUE(o.out[0].present);
  // The untouched policy holds the defaults.
  EXPECT_EQ(mesh_poll::kDirectDefaultS, o.policy.direct_s);
  EXPECT_FALSE(o.policy.has_version_ok);
}

TEST(PollControlJson, OwnersNullPolicyArgIsAllowed) {
  uint8_t targets[1][mesh_poll::kPubKeySize];
  fill(targets[0], 0xaa);
  mesh_poll::OwnerEntry out[mesh_poll::kMaxTargets];
  bool ok = false;
  ASSERT_TRUE(mesh_poll::parseOwnersReply(kOwnersEmbedded, strlen(kOwnersEmbedded), targets, 1, out, &ok,
                                     nullptr, nullptr));
  EXPECT_TRUE(ok);
  EXPECT_TRUE(out[0].present);
}

TEST(PollControlJson, OwnersUppercaseKeysMatch) {
  Owners o;
  fill(o.targets[0], 0xab);
  std::string body = "{\"nodes\":{\"" + std::string(32, 'A') + std::string(32, 'b') + "\":{}," +
                     "\"" + std::string("AB") + std::string(62, 'b') + "\":{}," +
                     "\"" + [] { std::string s; for (int i = 0; i < 32; i++) s += (i % 2) ? "aB" : "Ab"; return s; }() +
                     "\":{\"role\":\"independent\"}}}";
  ASSERT_TRUE(o.parse(body, 1));
  EXPECT_TRUE(o.out[0].present);
  EXPECT_EQ(mesh_poll::OWNER_ROLE_INDEPENDENT, o.out[0].role);
}

TEST(PollControlJson, OwnersKeysWithEmbeddedNulAreIgnored) {
  ReqParse o;
  keyFromId(o.targets[0], 0x11);
  const std::string body = "{\"nodes\":{\"" + pubHexId(0x11) + "\\u000000\":{\"requested\":true},"
                           "\"" + pubHexId(0x22) + "\\u000000\":{\"requested\":true}},"
                           "\"policy\":{\"node_windows\":{\"" + std::string(64, 'c') + "\\u000000\":4000}}}";
  ASSERT_TRUE(o.parse(body, 1, 8));
  EXPECT_TRUE(o.nodes_ok);
  EXPECT_FALSE(o.out[0].present);
  EXPECT_EQ(0, o.requested_count);
  ASSERT_TRUE(o.has_policy);
  EXPECT_EQ(0, o.policy.node_window_count);
}

TEST(PollControlJson, OwnersWithoutNodesIsNotOk) {
  Owners o;
  fill(o.targets[0], 0xaa);
  ASSERT_TRUE(o.parse("{\"nodes\":[1,2]}", 1));
  EXPECT_FALSE(o.nodes_ok);
  ASSERT_TRUE(o.parse("{\"observer\":\"x\"}", 1));
  EXPECT_FALSE(o.nodes_ok);
  ASSERT_TRUE(o.parse("{\"nodes\":{}}", 1));
  EXPECT_TRUE(o.nodes_ok);
  EXPECT_FALSE(o.out[0].present);
}

TEST(PollControlJson, InvalidOwnersEnvelopeCannotSupplyPolicy) {
  Owners o;
  const char* invalid[] = {
      "{\"nodes\":null,\"policy\":{}}",
      "{\"policy\":{\"paused\":true}}",
      "{\"nodes\":[],\"policy\":{\"paused\":true}}",
      "{\"nodes\":42,\"policy\":{\"paused\":true}}",
      "{\"nodes\":\"bad\",\"policy\":{\"paused\":true}}"};
  for (const char* body : invalid) {
    ASSERT_TRUE(o.parse("{\"nodes\":{},\"policy\":{\"paused\":true}}", 0));
    ASSERT_TRUE(o.nodes_ok);
    ASSERT_TRUE(o.has_policy);
    ASSERT_TRUE(o.parse(body, 0)) << body;
    EXPECT_FALSE(o.nodes_ok) << body;
    EXPECT_FALSE(o.has_policy) << body;
    EXPECT_FALSE(o.policy.paused) << body;
    EXPECT_EQ(mesh_poll::kDirectDefaultS, o.policy.direct_s);
  }
}

TEST(PollControlJson, OwnersEntryFieldTypes) {
  Owners o;
  fill(o.targets[0], 0x01);
  fill(o.targets[1], 0x02);
  fill(o.targets[2], 0x03);
  fill(o.targets[3], 0x04);
  fill(o.targets[4], 0x05);
  std::string body = "{\"nodes\":{"
      "\"" + hexKey('9') + "\":{},"
      "\"0101010101010101010101010101010101010101010101010101010101010101\":{\"role\":null,\"mine\":1,"
          "\"standby_rank\":0,\"owner_hops\":-3,\"latest_ts\":12345},"
      "\"0202020202020202020202020202020202020202020202020202020202020202\":{\"role\":7,\"mine\":\"\","
          "\"excluded\":\"yes\",\"standby_rank\":\"9\",\"owner_hops\":400,\"latest_ts\":\"bad\"},"
      "\"0303030303030303030303030303030303030303030303030303030303030303\":{\"role\":\"\","
          "\"standby_rank\":1000,\"latest_ts\":\"2026-11-12T10:00:00\"},"
      "\"0404040404040404040404040404040404040404040404040404040404040404\":\"not a dict\","
      "\"0505050505050505050505050505050505050505050505050505050505050505\":{\"role\":\"weird\","
          "\"standby_rank\":\"x\",\"extra\":{\"deep\":[1,2,3]}}"
      "}}";
  ASSERT_TRUE(o.parse(body, 5));

  EXPECT_TRUE(o.out[0].present);
  EXPECT_EQ(mesh_poll::OWNER_ROLE_ABSENT, o.out[0].role);
  EXPECT_TRUE(o.out[0].mine);
  EXPECT_EQ(1, o.out[0].standby_rank);
  EXPECT_EQ(0, o.out[0].owner_hops);
  EXPECT_EQ(0u, o.out[0].latest_ts);
  EXPECT_EQ(mesh_poll::ROLE_POLLER, mesh_poll::mapRole(true, o.out[0]));

  EXPECT_EQ(mesh_poll::OWNER_ROLE_UNKNOWN, o.out[1].role);
  EXPECT_FALSE(o.out[1].mine);
  EXPECT_TRUE(o.out[1].excluded);
  EXPECT_EQ(9, o.out[1].standby_rank);
  EXPECT_EQ(255, o.out[1].owner_hops);
  EXPECT_EQ(0u, o.out[1].latest_ts);
  EXPECT_EQ(mesh_poll::ROLE_EXCLUDED, mesh_poll::mapRole(true, o.out[1]));

  EXPECT_EQ(mesh_poll::OWNER_ROLE_UNKNOWN, o.out[2].role);
  EXPECT_EQ(255, o.out[2].standby_rank);
  EXPECT_EQ(0u, o.out[2].latest_ts);  // no zone: rejected

  EXPECT_FALSE(o.out[3].present);

  EXPECT_TRUE(o.out[4].present);
  EXPECT_EQ(mesh_poll::OWNER_ROLE_UNKNOWN, o.out[4].role);
  EXPECT_EQ(1, o.out[4].standby_rank);
  EXPECT_EQ(mesh_poll::ROLE_STANDBY, mesh_poll::mapRole(true, o.out[4]));
}

TEST(PollControlJson, MoreNodesThanTargets) {
  Owners o;
  fill(o.targets[0], 0x07);
  std::string body = "{\"nodes\":{";
  for (int i = 0; i < 40; i++) {
    char key[65];
    for (int j = 0; j < 32; j++) snprintf(key + 2 * j, 3, "%02x", (unsigned)(i + 1));
    if (i) body += ",";
    body += std::string("\"") + key + "\":{\"role\":\"standby\",\"standby_rank\":" + std::to_string(i + 1) + "}";
  }
  body += "}}";
  ASSERT_TRUE(o.parse(body, 1));
  EXPECT_TRUE(o.out[0].present);
  EXPECT_EQ(7, o.out[0].standby_rank);
  for (int i = 1; i < mesh_poll::kMaxTargets; i++) EXPECT_FALSE(o.out[i].present);
}

TEST(PollControlJson, DuplicateTargetsBothFilled) {
  Owners o;
  fill(o.targets[0], 0xaa);
  fill(o.targets[1], 0xaa);
  ASSERT_TRUE(o.parse(kOwnersPlain, 2));
  EXPECT_TRUE(o.out[0].present);
  EXPECT_TRUE(o.out[1].present);
}

TEST(PollControlJson, PolicyFromStub) {
  mesh_poll::Policy p;
  ASSERT_TRUE(mesh_poll::parsePolicyReply(kPolicyPlain, strlen(kPolicyPlain), p));
  EXPECT_FALSE(p.paused);
  EXPECT_EQ(0u, p.paused_until);
  EXPECT_STREQ("stub-7", p.version);
  EXPECT_FALSE(p.has_version_ok);
  EXPECT_FALSE(p.observer_blocked);
  EXPECT_EQ(1, p.excluded_count);
  EXPECT_EQ(1, p.node_window_count);
  EXPECT_EQ(3600u, p.direct_s);
  EXPECT_EQ(2, p.max_requests);
  EXPECT_FALSE(p.ever_fetched);
  EXPECT_EQ(0u, p.fetched_at);
  EXPECT_EQ(0, p.last_status);
}

TEST(PollControlJson, PolicyMissingFieldsKeepDefaults) {
  mesh_poll::Policy p;
  ASSERT_TRUE(mesh_poll::parsePolicyReply("{}", 2, p));
  mesh_poll::Policy d;
  mesh_poll::policyDefaults(d);
  EXPECT_EQ(0, memcmp(&d, &p, sizeof(p)));
}

TEST(PollControlJson, PolicyReadingFormat) {
  mesh_poll::Policy p;
  const char* json = "{\"reading_format\":\"json\"}";
  const char* telemetry = "{\"reading_format\":\"telemetry\"}";
  const char* unknown[] = {"{\"reading_format\":\"JSON\"}", "{\"reading_format\":\"js\"}",
                           "{\"reading_format\":\"\"}", "{\"reading_format\":null}",
                           "{\"reading_format\":1}", "{\"reading_format\":[\"json\"]}",
                           "{\"reading_format\":\"json\\u0000x\"}",
                           "{\"reading_format\":\"telemetry\\u0000\"}"};
  // Present but not a name this firmware knows: unrecognized, so the node polls nothing.
  for (const char* body : unknown) {
    ASSERT_TRUE(mesh_poll::parsePolicyReply(body, strlen(body), p)) << body;
    EXPECT_EQ(mesh_poll::READING_UNRECOGNIZED, p.reading_format) << body;
  }
  const char* encrypted = "{\"reading_format\":\"encrypted\"}";
  ASSERT_TRUE(mesh_poll::parsePolicyReply(encrypted, strlen(encrypted), p));
  EXPECT_EQ(mesh_poll::READING_ENCRYPTED, p.reading_format);

  ASSERT_TRUE(mesh_poll::parsePolicyReply(json, strlen(json), p));
  EXPECT_EQ(mesh_poll::READING_JSON, p.reading_format);
  ASSERT_TRUE(mesh_poll::parsePolicyReply(telemetry, strlen(telemetry), p));
  EXPECT_EQ(mesh_poll::READING_TELEMETRY, p.reading_format);
  // Every answer starts from the defaults: an absent field is CoreScope's encrypted path.
  ASSERT_TRUE(mesh_poll::parsePolicyReply("{}", 2, p));
  EXPECT_EQ(mesh_poll::READING_ENCRYPTED, p.reading_format);
}

TEST(PollControlJson, PolicyMqttHostsAreLowercaseAndValidated) {
  const std::string max_len(63, 'b');
  const std::string body =
      "{\"mqtt_hosts\":[\"Broker.Example.ORG\",7,null,\"bad host\",\"bad_host\",\"" +
      std::string(64, 'a') + "\",\"ok-1.example\",\"" + max_len +
      "\",\"third.example\",\"fourth.example\",\"fifth.example\"]}";
  mesh_poll::Policy p;
  ASSERT_TRUE(mesh_poll::parsePolicyReply(body.data(), body.size(), p));
  ASSERT_EQ(mesh_poll::kPolicyHostMax, p.mqtt_host_count);
  EXPECT_STREQ("broker.example.org", p.mqtt_hosts[0]);
  EXPECT_STREQ("ok-1.example", p.mqtt_hosts[1]);
  EXPECT_EQ(max_len, std::string(p.mqtt_hosts[2]));
  EXPECT_STREQ("third.example", p.mqtt_hosts[3]);
}

TEST(PollControlJson, PolicyMqttHostWithEmbeddedNulIsSkipped) {
  const std::string body =
      "{\"mqtt_hosts\":[\"bad.example\\u0000x\",\"ok.example\\u0000\",\"good.example\"]}";
  mesh_poll::Policy p;
  ASSERT_TRUE(mesh_poll::parsePolicyReply(body.data(), body.size(), p));
  ASSERT_EQ(1, p.mqtt_host_count);
  EXPECT_STREQ("good.example", p.mqtt_hosts[0]);
}

TEST(PollControlJson, PolicyMqttHostsThatIsNotAnArrayMeansNone) {
  const char* bodies[] = {"{\"mqtt_hosts\":\"broker.example.org\"}",
                          "{\"mqtt_hosts\":{\"a\":1}}", "{\"mqtt_hosts\":null}",
                          "{\"mqtt_hosts\":[[]]}"};
  mesh_poll::Policy p;
  for (const char* body : bodies) {
    ASSERT_TRUE(mesh_poll::parsePolicyReply(body, strlen(body), p)) << body;
    EXPECT_EQ(0, p.mqtt_host_count) << body;
  }
  ASSERT_TRUE(mesh_poll::parsePolicyReply("{}", 2, p));
  EXPECT_EQ(0, p.mqtt_host_count);
  // A previous answer's hosts do not survive a new one.
  const char* one = "{\"mqtt_hosts\":[\"a.example\"]}";
  ASSERT_TRUE(mesh_poll::parsePolicyReply(one, strlen(one), p));
  ASSERT_EQ(1, p.mqtt_host_count);
  ASSERT_TRUE(mesh_poll::parsePolicyReply("{}", 2, p));
  EXPECT_EQ(0, p.mqtt_host_count);
  EXPECT_STREQ("", p.mqtt_hosts[0]);
}

TEST(PollControlJson, PolicyReadingFieldsSurviveTheOwnersFilter) {
  const std::string owners =
      "{\"nodes\":{},\"policy\":{\"reading_format\":\"telemetry\","
      "\"mqtt_hosts\":[\"MQTT.Example.NET\",\"second.example\"]}}";
  Owners o;
  ASSERT_TRUE(o.parse(owners, 0));
  ASSERT_TRUE(o.has_policy);
  EXPECT_EQ(mesh_poll::READING_TELEMETRY, o.policy.reading_format);
  ASSERT_EQ(2, o.policy.mqtt_host_count);
  EXPECT_STREQ("mqtt.example.net", o.policy.mqtt_hosts[0]);
  EXPECT_STREQ("second.example", o.policy.mqtt_hosts[1]);

  // The next owners answer without them returns to the defaults.
  ASSERT_TRUE(o.parse("{\"nodes\":{},\"policy\":{}}", 0));
  ASSERT_TRUE(o.has_policy);
  EXPECT_EQ(mesh_poll::READING_ENCRYPTED, o.policy.reading_format);
  EXPECT_EQ(0, o.policy.mqtt_host_count);
}

TEST(PollControlJson, PolicyWrongTypesIgnoredAndUnclamped) {
  const std::string body =
      "{\"direct_s\":\"60\",\"one_hop_s\":null,\"grace_s\":[1],\"max_requests\":99,"
      "\"version\":42,\"paused\":\"true\",\"paused_until\":\"2026-11-12T18:00:00Z\","
      "\"excluded_nodes\":\"" + hexKey('a') + "\",\"node_windows\":[1,2],"
      "\"min_plugin_version\":\"0.12.0-very-long-label\",\"version_ok\":null,\"observer_blocked\":1,"
      "\"unknown\":{\"x\":1}}";
  mesh_poll::Policy p;
  ASSERT_TRUE(mesh_poll::parsePolicyReply(body.data(), body.size(), p));
  EXPECT_EQ(60u, p.direct_s);                   // a numeric string counts, unclamped
  EXPECT_EQ(mesh_poll::kOneHopDefaultS, p.one_hop_s);
  EXPECT_EQ(mesh_poll::kGraceDefaultS, p.grace_s);
  EXPECT_EQ(99, p.max_requests);
  EXPECT_STREQ("42", p.version);
  EXPECT_FALSE(p.paused);                       // literal true only
  EXPECT_NE(0u, p.paused_until);
  EXPECT_EQ(0, p.excluded_count);
  EXPECT_EQ(0, p.node_window_count);
  EXPECT_EQ(sizeof(p.min_plugin_version) - 1, strlen(p.min_plugin_version));
  EXPECT_TRUE(p.has_version_ok);
  EXPECT_TRUE(p.version_ok);                    // anything but literal false
  EXPECT_FALSE(p.observer_blocked);             // literal true only
  mesh_poll::policyClamp(p);
  EXPECT_EQ(mesh_poll::kDirectMinS, p.direct_s);
  EXPECT_EQ(mesh_poll::kMaxRequestsMax, p.max_requests);
}

TEST(PollControlJson, PolicyNumbersFloatsNegativesBools) {
  const std::string body =
      "{\"direct_s\":5400.9,\"one_hop_s\":-5,\"grace_s\":true,\"max_requests\":-1,"
      "\"version_ok\":false,\"observer_blocked\":true,\"paused\":true,\"paused_until\":\"soon\"}";
  mesh_poll::Policy p;
  ASSERT_TRUE(mesh_poll::parsePolicyReply(body.data(), body.size(), p));
  EXPECT_EQ(5400u, p.direct_s);
  EXPECT_EQ(0u, p.one_hop_s);
  EXPECT_EQ(1u, p.grace_s);
  EXPECT_EQ(0, p.max_requests);
  EXPECT_TRUE(p.has_version_ok);
  EXPECT_FALSE(p.version_ok);
  EXPECT_TRUE(p.observer_blocked);
  EXPECT_TRUE(p.paused);
  EXPECT_EQ(0u, p.paused_until);  // unparsable: until lifted
}

TEST(PollControlJson, PolicyExcludedOverflowAndValidity) {
  std::string body = "{\"excluded_nodes\":[\"short\",5,null,\"" + hexKey('g') + "\"";
  for (int i = 0; i < 24; i++) {
    char key[65];
    for (int j = 0; j < 32; j++) snprintf(key + 2 * j, 3, "%02X", (unsigned)(i + 1));
    body += std::string(",\"") + key + "\"";
    if (i == 2) body += std::string(",\"") + key + "\"";  // duplicate
  }
  body += "]}";
  mesh_poll::Policy p;
  ASSERT_TRUE(mesh_poll::parsePolicyReply(body.data(), body.size(), p));
  ASSERT_EQ(mesh_poll::kMaxExcluded, p.excluded_count);
  for (int i = 0; i < mesh_poll::kMaxExcluded; i++) EXPECT_EQ(i + 1, p.excluded[i][0]);
  EXPECT_TRUE(p.excluded_truncated);
  EXPECT_FALSE(p.windows_truncated);
}

// 24 excluded and 12 windows: the entries for this node's targets are kept even past the limit.
TEST(PollControlJson, PolicyOverflowKeepsTheTargetsEntries) {
  std::string ex = "{\"excluded_nodes\":[";
  std::string nw = "\"node_windows\":{";
  for (int i = 0; i < 24; i++) {
    char key[65];
    for (int j = 0; j < 32; j++) snprintf(key + 2 * j, 3, "%02x", (unsigned)(i + 1));
    ex += std::string(i ? "," : "") + "\"" + key + "\"";
    if (i < 12) nw += std::string(i ? "," : "") + "\"" + key + "\":" + std::to_string(4000 + i);
  }
  const std::string body = ex + "]," + nw + "}}";
  uint8_t targets[2][mesh_poll::kPubKeySize];
  memset(targets[0], 24, sizeof(targets[0]));   // the last excluded entry
  memset(targets[1], 12, sizeof(targets[1]));   // the last window entry
  mesh_poll::Policy p;
  ASSERT_TRUE(mesh_poll::parsePolicyReply(body.data(), body.size(), p, nullptr, targets, 2));
  EXPECT_TRUE(p.excluded_truncated);
  EXPECT_TRUE(p.windows_truncated);
  ASSERT_EQ(mesh_poll::kMaxExcluded, p.excluded_count);
  EXPECT_TRUE(mesh_poll::policyExcluded(p, targets[0]));
  EXPECT_TRUE(mesh_poll::policyExcluded(p, targets[1]));
  ASSERT_EQ(mesh_poll::kMaxNodeWindows, p.node_window_count);
  EXPECT_EQ(4011U, mesh_poll::policyWindow(p, targets[1], 0, 0));

  // The owners reply's embedded policy is read the same way.
  const std::string owners = "{\"nodes\":{},\"policy\":" + body + "}";
  mesh_poll::OwnerEntry out[mesh_poll::kMaxTargets];
  bool nodes_ok = false, has_policy = false;
  mesh_poll::Policy q;
  ASSERT_TRUE(mesh_poll::parseOwnersReply(owners.data(), owners.size(), targets, 2, out, &nodes_ok, &q, &has_policy));
  ASSERT_TRUE(has_policy);
  EXPECT_TRUE(mesh_poll::policyExcluded(q, targets[0]));
  EXPECT_EQ(4011U, mesh_poll::policyWindow(q, targets[1], 0, 0));
}

TEST(PollControlJson, PolicyThatFitsIsNotTruncated) {
  mesh_poll::Policy p;
  const std::string body = "{\"excluded_nodes\":[\"" + hexKey('a') + "\"],\"node_windows\":{\"" + hexKey('b') + "\":4000}}";
  ASSERT_TRUE(mesh_poll::parsePolicyReply(body.data(), body.size(), p));
  EXPECT_FALSE(p.excluded_truncated);
  EXPECT_FALSE(p.windows_truncated);
}

TEST(PollControlJson, PolicyNodeWindowsOverflowAndValidity) {
  std::string body = "{\"node_windows\":{\"bad\":100,\"" + hexKey('a') + "\":0,\"" + hexKey('b') +
                     "\":\"x\",\"" + hexKey('c') + "\":-60";
  for (int i = 0; i < 12; i++) {
    char key[65];
    for (int j = 0; j < 32; j++) snprintf(key + 2 * j, 3, "%02x", (unsigned)(i + 1));
    body += std::string(",\"") + key + "\":" + std::to_string(1000 * (i + 1));
  }
  body += "}}";
  mesh_poll::Policy p;
  ASSERT_TRUE(mesh_poll::parsePolicyReply(body.data(), body.size(), p));
  ASSERT_EQ(mesh_poll::kMaxNodeWindows, p.node_window_count);
  for (int i = 0; i < mesh_poll::kMaxNodeWindows; i++) {
    EXPECT_EQ(i + 1, p.node_windows[i].node[0]);
    EXPECT_EQ((uint32_t)(1000 * (i + 1)), p.node_windows[i].window_s);
  }
  EXPECT_TRUE(p.windows_truncated);
}

TEST(PollControlJson, RegistrationReply) {
  EXPECT_TRUE(mesh_poll::parseRegistrationReply("{\"ok\":true,\"expires_at\":\"2026-11-13T10:00:00Z\"}", 47));
  const char* no[] = {"{\"ok\":1}", "{\"ok\":\"true\"}", "{\"ok\":false}", "{}",
                      "{\"error\":\"observer_id must be a hex string\"}", "[true]", "true", ""};
  for (const char* b : no) EXPECT_FALSE(mesh_poll::parseRegistrationReply(b, strlen(b))) << b;
}

TEST(PollControlJson, SharedKeyFromStub) {
  uint8_t pub[32], prv[64];
  uint8_t n = 0;
  ASSERT_TRUE(mesh_poll::parseSharedKeyReply(kSharedKey, strlen(kSharedKey), pub, prv, &n));
  EXPECT_EQ(32, n);
  EXPECT_EQ(0x03, pub[0]);
  EXPECT_EQ(0xb8, pub[31]);
  for (int i = 0; i < 32; i++) EXPECT_EQ(i, prv[i]);
}

TEST(PollControlJson, SharedKeyExpandedAndBad) {
  uint8_t pub[32], prv[64];
  uint8_t n = 0;
  std::string body = "{\"public_key\":\"" + hexKey('A') + "\",\"private_key\":\"" + std::string(128, 'f') + "\"}";
  ASSERT_TRUE(mesh_poll::parseSharedKeyReply(body.data(), body.size(), pub, prv, &n));
  EXPECT_EQ(64, n);
  EXPECT_EQ(0xaa, pub[0]);
  EXPECT_EQ(0xff, prv[63]);

  const std::string bad[] = {
      "{\"public_key\":\"" + hexKey('a') + "\"}",
      "{\"public_key\":\"" + hexKey('a') + "\",\"private_key\":\"" + std::string(96, 'f') + "\"}",
      "{\"public_key\":\"" + std::string(62, 'a') + "\",\"private_key\":\"" + std::string(64, 'f') + "\"}",
      "{\"public_key\":\"" + hexKey('a') + "\",\"private_key\":\"" + std::string(63, 'f') + "z\"}",
      "{\"public_key\":\"" + hexKey('a') + "\",\"private_key\":12}",
      "{\"public_key\":\"" + hexKey('a') + "\\u000000\",\"private_key\":\"" + std::string(64, 'f') + "\"}",
      "{\"public_key\":\"" + hexKey('a') + "\",\"private_key\":\"" + std::string(64, 'f') + "\\u000000\"}",
      "{\"error\":\"no shared guest key\"}",
  };
  for (const std::string& b : bad) {
    memset(prv, 0x5a, sizeof(prv));
    EXPECT_FALSE(mesh_poll::parseSharedKeyReply(b.data(), b.size(), pub, prv, &n)) << b;
    EXPECT_EQ(0, n);
  }
}

TEST(PollControlJson, RejectsNonObjectsTruncatedAndJunk) {
  Owners o;
  fill(o.targets[0], 0xaa);
  mesh_poll::Policy p;
  uint8_t pub[32], prv[64], n = 0;

  const std::string truncated = std::string(kOwnersEmbedded).substr(0, strlen(kOwnersEmbedded) - 7);
  EXPECT_FALSE(o.parse(truncated, 1));
  EXPECT_FALSE(o.parse("[]", 1));
  EXPECT_FALSE(o.parse("null", 1));
  EXPECT_FALSE(o.parse("<html>502 Bad Gateway</html>", 1));
  EXPECT_FALSE(o.parse("", 1));
  EXPECT_FALSE(mesh_poll::parsePolicyReply("\"text\"", 6, p));
  EXPECT_FALSE(mesh_poll::parseSharedKeyReply("42", 2, pub, prv, &n));

  std::string junk;
  uint32_t x = 12345;
  for (int i = 0; i < 6144; i++) {
    x = x * 1103515245u + 12345u;
    junk += (char)(32 + (x >> 16) % 95);
  }
  EXPECT_FALSE(o.parse(junk, 1));
  EXPECT_FALSE(mesh_poll::parsePolicyReply(junk.data(), junk.size(), p));
  EXPECT_FALSE(mesh_poll::parseRegistrationReply(junk.data(), junk.size()));
  EXPECT_FALSE(mesh_poll::parseSharedKeyReply(junk.data(), junk.size(), pub, prv, &n));

  // Deep nesting is refused, even inside a field the filter drops.
  std::string deep = "{\"x\":" + std::string(40, '[') + std::string(40, ']') + ",\"ok\":true}";
  EXPECT_FALSE(mesh_poll::parseRegistrationReply(deep.data(), deep.size()));

  // Length is honored: trailing bytes past len are not read.
  const char padded[] = "{\"ok\":true}garbage";
  EXPECT_TRUE(mesh_poll::parseRegistrationReply(padded, 11));
}

TEST(PollControlJson, SixKilobyteValidBodyParses) {
  Owners o;
  fill(o.targets[0], 0xaa);
  std::string body = "{\"pad\":\"" + std::string(5800, 'p') + "\",\"nodes\":{\"" + hexKey('a') +
                     "\":{\"role\":\"polling\",\"mine\":true}}}";
  ASSERT_TRUE(o.parse(body, 1));
  EXPECT_TRUE(o.out[0].present);
}

TEST(PollControlJson, LocalTargetKeepsRequestedFlagAndEnvelope) {
  ReqParse o;
  keyFromId(o.targets[0], 0x11);
  keyFromId(o.targets[1], 0x22);
  const std::string epk = hexRun("AB", 32);
  const std::string ct = hexRun("cD", 16);
  const std::string tag = hexRun("Ef", 32);
  const std::string body =
      "{\"nodes\":{\"" + pubHexId(0x11) + "\":{\"role\":\"polling\",\"mine\":true,\"requested\":true,\"pw\":{"
      "\"epk\":\"" + epk + "\",\"ct\":\"" + ct + "\",\"tag\":\"" + tag + "\"}},\"" + pubHexId(0x22) +
      "\":{\"role\":\"standby\",\"mine\":false}}}";
  ASSERT_TRUE(o.parse(body, 2, 4));
  EXPECT_TRUE(o.nodes_ok);
  EXPECT_TRUE(o.out[0].present);
  EXPECT_TRUE(o.out[0].requested);
  EXPECT_TRUE(o.out[0].pw.present);
  EXPECT_FALSE(o.out[0].pw.bad);
  EXPECT_EQ(0u, o.out[0].pw.ver);
  EXPECT_TRUE(envelopeBytes(o.out[0].pw, 0xab, 0xcd, 0xef));
  EXPECT_TRUE(o.out[1].present);
  EXPECT_FALSE(o.out[1].requested);
  EXPECT_FALSE(o.out[1].pw.present);
  EXPECT_FALSE(o.out[1].pw.bad);
  EXPECT_EQ(0, o.requested_count);
  EXPECT_EQ(0, o.requested[0].pub[0]);
}

TEST(PollControlJson, RequestedTargetsFollowRankNotJsonOrder) {
  const RankSpec specs[] = {
      {0x30, "excluded", 2, true, true},
      {0x20, "paused", 1, false, true},
      {0x01, "disabled", 1, false, true},
      {0x11, "standby", 1, false, true},
      {0x10, "standby", 1, false, true},
      {0x05, "polling", 9, false, true},
      {0x50, "standby", 3, true, true},
      {0x40, "independent", 2, false, true},
      {0xF0, "polling", 1, false, true},
      {0x02, "polling", 1, true, false},
  };
  const int n = (int)(sizeof(specs) / sizeof(specs[0]));
  RankSpec reversed[10];
  for (int i = 0; i < n; i++) reversed[i] = specs[n - 1 - i];
  const std::string forward = rankBody(specs, n);
  const std::string backward = rankBody(reversed, n);
  const uint8_t top4[] = {0xF0, 0x40, 0x50, 0x05};
  const uint8_t top8[] = {0xF0, 0x40, 0x50, 0x05, 0x10, 0x11, 0x01, 0x20};

  for (const std::string& body : {forward, backward}) {
    ReqParse o;
    keyFromId(o.targets[0], 0xAB);
    const std::string local =
        "\"" + pubHexId(0xAB) + "\":{\"role\":\"polling\",\"mine\":true,\"requested\":true,\"standby_rank\":1},";
    std::string mixed = body;
    mixed.insert(strlen("{\"nodes\":{"), local);
    ASSERT_TRUE(o.parse(mixed, 1, 4)) << mixed;
    ASSERT_EQ(4, o.requested_count);
    for (int i = 0; i < 4; i++) EXPECT_EQ(top4[i], o.requested[i].pub[0]) << i;
    EXPECT_TRUE(o.out[0].present);
    EXPECT_TRUE(o.out[0].requested);
    EXPECT_EQ(mesh_poll::OWNER_ROLE_POLLING, o.requested[0].entry.role);
    EXPECT_EQ(1, o.requested[0].entry.standby_rank);
    EXPECT_EQ(mesh_poll::ROLE_POLLER, mesh_poll::mapRole(true, o.requested[2].entry));

    ASSERT_TRUE(o.parse(mixed, 1, 8));
    ASSERT_EQ(8, o.requested_count);
    for (int i = 0; i < 8; i++) EXPECT_EQ(top8[i], o.requested[i].pub[0]) << i;
    EXPECT_EQ(mesh_poll::OWNER_ROLE_DISABLED, o.requested[6].entry.role);
    EXPECT_EQ(mesh_poll::OWNER_ROLE_PAUSED, o.requested[7].entry.role);

    ASSERT_TRUE(o.parse(mixed, 1, 255));
    ASSERT_EQ(8, o.requested_count);
    EXPECT_EQ(0x20, o.requested[7].pub[0]);
  }
}

TEST(PollControlJson, RequestCapacityZeroKeepsConfiguredEnvelopeOnly) {
  ReqParse o;
  keyFromId(o.targets[0], 0x11);
  const std::string pw = "{\"epk\":\"" + hexRun("aa", 32) + "\",\"ct\":\"" + hexRun("bb", 16) +
                         "\",\"tag\":\"" + hexRun("cc", 32) + "\",\"ver\":4}";
  const std::string body = "{\"nodes\":{\"" + pubHexId(0x11) + "\":{\"requested\":true,\"pw\":" + pw +
                           "},\"" + pubHexId(0x44) + "\":{\"requested\":true,\"role\":\"polling\"}}}";
  ASSERT_TRUE(o.parse(body, 1, 0));
  EXPECT_EQ(0, o.requested_count);
  EXPECT_EQ(0, o.requested[0].pub[0]);
  EXPECT_TRUE(o.out[0].requested);
  EXPECT_TRUE(o.out[0].pw.present);
  EXPECT_FALSE(o.out[0].pw.bad);
  EXPECT_EQ(4u, o.out[0].pw.ver);
  EXPECT_TRUE(envelopeBytes(o.out[0].pw, 0xaa, 0xbb, 0xcc));
}

TEST(PollControlJson, MalformedPasswordEnvelopeIsBad) {
  const std::string epk = hexRun("ab", 32);
  const std::string ct = hexRun("cd", 16);
  const std::string tag = hexRun("ef", 32);
  const std::string good_tail = "\",\"ct\":\"" + ct + "\",\"tag\":\"" + tag + "\",\"ver\":2}";
  const std::string cases[] = {
      "{\"epk\":\"" + epk.substr(0, 63) + good_tail,
      "{\"epk\":\"" + epk + "\",\"ct\":\"" + std::string(31, 'c') + "g\",\"tag\":\"" + tag + "\",\"ver\":2}",
      "{\"epk\":\"" + epk + "\",\"ct\":\"" + ct + "\",\"ver\":2}",
      "{\"epk\":\"" + epk + "\",\"ct\":\"" + ct + "\",\"tag\":\"" + tag + "\",\"ver\":-1}",
      "{\"epk\":\"" + epk + "\",\"ct\":\"" + ct + "\",\"tag\":\"" + tag + "\",\"ver\":1.5}",
      "\"nope\"",
      "[]",
      "7",
      "null",
      "true",
  };
  for (const std::string& pw : cases) {
    ReqParse o;
    keyFromId(o.targets[0], 0x11);
    const std::string body = "{\"nodes\":{\"" + pubHexId(0x11) + "\":{\"requested\":true,\"pw\":" + pw + "}}}";
    ASSERT_TRUE(o.parse(body, 1, 0)) << pw;
    EXPECT_TRUE(o.out[0].present) << pw;
    EXPECT_TRUE(o.out[0].requested) << pw;
    EXPECT_FALSE(o.out[0].pw.present) << pw;
    EXPECT_TRUE(o.out[0].pw.bad) << pw;
    EXPECT_EQ(0, o.out[0].pw.epk[0]) << pw;
    EXPECT_EQ(0, o.out[0].pw.ct[0]) << pw;
    EXPECT_EQ(0, o.out[0].pw.tag[0]) << pw;
    EXPECT_EQ(0u, o.out[0].pw.ver) << pw;
  }

  ReqParse extra;
  const std::string body = "{\"nodes\":{\"" + pubHexId(0x44) + "\":{\"requested\":true,\"pw\":[]}}}";
  ASSERT_TRUE(extra.parse(body, 0, 1));
  ASSERT_EQ(1, extra.requested_count);
  EXPECT_FALSE(extra.requested[0].entry.pw.present);
  EXPECT_TRUE(extra.requested[0].entry.pw.bad);
  EXPECT_EQ(0x44, extra.requested[0].pub[0]);
}

TEST(PollControlJson, PasswordEnvelopeRejectsEmbeddedNul) {
  const std::string epk = hexRun("ab", 32);
  const std::string ct = hexRun("cd", 16);
  const std::string tag = hexRun("ef", 32);
  const std::string nul = "\\u0000";
  const std::string cases[] = {
      "{\"epk\":\"" + epk + nul + "00\",\"ct\":\"" + ct + "\",\"tag\":\"" + tag + "\"}",
      "{\"epk\":\"" + epk + "\",\"ct\":\"" + ct + nul + "00\",\"tag\":\"" + tag + "\"}",
      "{\"epk\":\"" + epk + "\",\"ct\":\"" + ct + "\",\"tag\":\"" + tag + nul + "00\"}",
  };
  for (const std::string& pw : cases) {
    ReqParse o;
    keyFromId(o.targets[0], 0x11);
    const std::string body = "{\"nodes\":{\"" + pubHexId(0x11) + "\":{\"requested\":true,\"pw\":" + pw + "}}}";
    ASSERT_TRUE(o.parse(body, 1, 0)) << pw;
    EXPECT_TRUE(o.out[0].present) << pw;
    EXPECT_TRUE(o.out[0].requested) << pw;
    EXPECT_FALSE(o.out[0].pw.present) << pw;
    EXPECT_TRUE(o.out[0].pw.bad) << pw;
    EXPECT_EQ(0, o.out[0].pw.epk[0]) << pw;
    EXPECT_EQ(0, o.out[0].pw.ct[0]) << pw;
    EXPECT_EQ(0, o.out[0].pw.tag[0]) << pw;
  }
}

TEST(PollControlJson, RequestedFalseIsIgnored) {
  ReqParse o;
  keyFromId(o.targets[0], 0x11);
  const std::string body =
      "{\"nodes\":{\"" + pubHexId(0x11) + "\":{\"requested\":false,\"role\":\"polling\",\"mine\":true},\"" +
      pubHexId(0x21) + "\":{\"requested\":false,\"role\":\"polling\"},\"" + pubHexId(0x22) +
      "\":{\"requested\":0,\"role\":\"polling\"},\"" + pubHexId(0x23) +
      "\":{\"requested\":\"\",\"role\":\"polling\"}}}";
  ASSERT_TRUE(o.parse(body, 1, 8));
  EXPECT_EQ(0, o.requested_count);
  EXPECT_TRUE(o.out[0].present);
  EXPECT_FALSE(o.out[0].requested);
}

TEST(PollControlJson, RequestedNeedsBooleanTrue) {
  const char* values[] = {"false", "\"false\"", "\"true\"", "1", "[1]", "{\"a\":1}"};
  for (const char* v : values) {
    const std::string body =
        "{\"nodes\":{\"" + pubHexId(0x11) + "\":{\"requested\":" + v + ",\"role\":\"polling\"}}}";

    ReqParse local;
    keyFromId(local.targets[0], 0x11);
    ASSERT_TRUE(local.parse(body, 1, 8)) << v;
    EXPECT_TRUE(local.out[0].present) << v;
    EXPECT_FALSE(local.out[0].requested) << v;
    EXPECT_EQ(0, local.requested_count) << v;

    ReqParse remote;
    keyFromId(remote.targets[0], 0xAB);
    ASSERT_TRUE(remote.parse(body, 1, 8)) << v;
    EXPECT_FALSE(remote.out[0].present) << v;
    EXPECT_EQ(0, remote.requested_count) << v;
  }
}

TEST(PollControlJson, InvalidOwnersAnswerYieldsNoRequested) {
  ReqParse o;
  keyFromId(o.targets[0], 0x11);
  EXPECT_FALSE(o.parse("not json", 1, 8));
  EXPECT_EQ(0, o.requested_count);
  EXPECT_EQ(0, o.requested[0].pub[0]);
  EXPECT_EQ(0, o.requested[0].entry.pw.epk[0]);

  ASSERT_TRUE(o.parse("{\"nodes\":[{\"requested\":true}]}", 1, 8));
  EXPECT_FALSE(o.nodes_ok);
  EXPECT_EQ(0, o.requested_count);
  EXPECT_EQ(0, o.requested[0].pub[0]);

  ASSERT_TRUE(o.parse("{\"observer\":\"x\"}", 1, 8));
  EXPECT_FALSE(o.nodes_ok);
  EXPECT_EQ(0, o.requested_count);

  ASSERT_TRUE(o.parse("{\"nodes\":{}}", 1, 8));
  EXPECT_TRUE(o.nodes_ok);
  EXPECT_EQ(0, o.requested_count);
  EXPECT_FALSE(o.out[0].present);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

namespace {
// Fails its first `failures` allocations, then behaves.
struct FlakyAllocator : ArduinoJson::Allocator {
  int failures;
  explicit FlakyAllocator(int f) : failures(f) {}
  void* allocate(size_t n) override {
    if (failures > 0) {
      failures--;
      return nullptr;
    }
    return malloc(n);
  }
  void deallocate(void* p) override { free(p); }
  void* reallocate(void* p, size_t n) override { return realloc(p, n); }
};
}  // namespace

TEST(PollControlJson, OutOfMemoryNeverReadsAsEncrypted) {
  // A policy that names a JSON mode must never parse as one without the field.
  const char* body = "{\"reading_format\":\"telemetry\",\"paused\":true}";
  {
    // The allocator itself works: with no failures the policy parses in full.
    FlakyAllocator alloc(0);
    mesh_poll::Policy p;
    ASSERT_TRUE(mesh_poll::parsePolicyReply(body, strlen(body), p, &alloc));
    EXPECT_EQ(mesh_poll::READING_TELEMETRY, p.reading_format);
  }
  for (int f = 1; f < 12; f++) {
    FlakyAllocator alloc(f);
    mesh_poll::Policy p;
    const bool ok = mesh_poll::parsePolicyReply(body, strlen(body), p, &alloc);
    if (ok) {
      EXPECT_EQ(mesh_poll::READING_TELEMETRY, p.reading_format) << f;
      EXPECT_TRUE(p.paused) << f;
    }
  }

  // The same for a policy embedded in an owners answer.
  const std::string owners = "{\"nodes\":{},\"policy\":{\"reading_format\":\"telemetry\",\"paused\":true}}";
  uint8_t targets[mesh_poll::kMaxTargets][mesh_poll::kPubKeySize] = {};
  for (int f = 0; f < 16; f++) {
    FlakyAllocator alloc(f);
    mesh_poll::OwnerEntry out[mesh_poll::kMaxTargets];
    mesh_poll::Policy p;
    bool nodes_ok = false, has_policy = false;
    const bool ok = mesh_poll::parseOwnersReply(owners.data(), owners.size(), targets, 0, out, &nodes_ok, &p,
                                           &has_policy, &alloc);
    if (f == 0) {
      ASSERT_TRUE(ok && has_policy);
    }
    if (ok && has_policy) {
      EXPECT_EQ(mesh_poll::READING_TELEMETRY, p.reading_format) << f;
      EXPECT_TRUE(p.paused) << f;
    }
  }
}
