#include <gtest/gtest.h>

#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "helpers/poll/PollControlTypes.h"
#include "helpers/poll/PollReadings.h"

namespace {

constexpr uint32_t kSampleTs = 1700000000;
constexpr uint32_t kNowTs = 1700000003;
constexpr const char* kPlugin = "meshcore.observer_fw/example";

uint8_t g_origin_pub[mesh_poll::kPubKeySize];

void initKeys() {
  for (uint8_t i = 0; i < mesh_poll::kPubKeySize; i++) g_origin_pub[i] = i;
}

size_t FromHex(const char* hex, uint8_t* out, size_t cap) {
  size_t n = 0;
  for (const char* p = hex; p[0] && p[1]; p += 2) {
    if (n >= cap) return 0;
    char byte[3] = {p[0], p[1], 0};
    out[n++] = (uint8_t)strtoul(byte, nullptr, 16);
  }
  return n;
}

// The real 56-byte status prefix plus four zero pad bytes.
mesh_poll::Reading fullStatusReading(uint8_t node_fill) {
  const char* hex =
      "c60f00008cff8eff523d0100344f00007d47000079060c000b4b000029040000"
      "a629010094130000020005002400eadb6b200100aa6d000000000000";
  uint8_t data[80];
  const size_t n = FromHex(hex, data, sizeof(data));
  mesh_poll::Reading r;
  memset(&r, 0, sizeof(r));
  memset(r.node, node_fill, sizeof(r.node));
  r.method = mesh_poll::REQ_STATUS;
  r.sampled_at = kSampleTs;
  EXPECT_TRUE(mesh_poll::parseStatus(data, n, &r.status));
  r.status_len = r.status.data_len;
  r.has_battery = true;
  r.battery_mv = r.status.battery_mv;
  r.has_snr = true;
  r.snr_x4 = 26;  // 6.5 dB
  r.has_tag = true;
  r.tag = 1794484800u;
  r.has_hash = true;
  for (uint8_t i = 0; i < mesh_poll::kReadingHashSize; i++) r.hash[i] = (uint8_t)(0x01 + i * 0x22);
  return r;
}

mesh_poll::Reading telemetryReading(const uint8_t* data, size_t len, uint8_t node_fill) {
  mesh_poll::Reading r;
  memset(&r, 0, sizeof(r));
  memset(r.node, node_fill, sizeof(r.node));
  r.method = mesh_poll::REQ_TELEMETRY;
  r.sampled_at = kSampleTs;
  mesh_poll::TelemetryReading t;
  EXPECT_TRUE(mesh_poll::parseTelemetry(data, len, &t));
  r.has_battery = t.has_voltage;
  r.battery_mv = t.battery_mv;
  r.has_temperature = t.has_temperature;
  r.temperature_c10 = t.temperature_c10;
  r.other_records = t.other_records;
  r.lpp_len = t.lpp_len;
  memcpy(r.lpp, data, t.lpp_len);
  return r;
}

size_t build(char* out, size_t cap, uint8_t format, const char* origin, const mesh_poll::Reading& r) {
  return mesh_poll::buildReadingJson(out, cap, format, origin, g_origin_pub, kNowTs, kPlugin, r);
}

// Byte-for-byte, then the same payload with only just enough room, then one
// byte short with the buffer left untouched.
void expectReading(const std::string& expected, uint8_t format, const char* origin,
                   const mesh_poll::Reading& r) {
  std::vector<char> roomy(expected.size() + 32, 'X');
  size_t len = build(roomy.data(), roomy.size(), format, origin, r);
  ASSERT_EQ(expected.size(), len);
  EXPECT_EQ(expected, std::string(roomy.data(), len));
  EXPECT_EQ('\0', roomy[len]);

  std::vector<char> exact(expected.size() + 1 + 8, 'X');
  len = build(exact.data(), exact.size() - 8, format, origin, r);
  ASSERT_EQ(expected.size(), len);
  EXPECT_EQ(expected, std::string(exact.data(), len));
  for (size_t i = expected.size() + 1; i < exact.size(); i++) EXPECT_EQ('X', exact[i]);

  std::vector<char> tight(expected.size() + 8, 'X');
  len = build(tight.data(), expected.size(), format, origin, r);
  EXPECT_EQ(0u, len);
  for (size_t i = expected.size(); i < tight.size(); i++) EXPECT_EQ('X', tight[i]);
}

TEST(PollReadings, BatteryV1StatusMatchesTheExample) {
  initKeys();
  const mesh_poll::Reading r = fullStatusReading(0x22);
  const std::string expected =
      R"json({"v":1,"origin":"Cadham Village","origin_id":"000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F","timestamp":"2023-11-14T22:13:23.000000+00:00","plugin":"meshcore.observer_fw/example","readings":[{"node_id":"2222222222222222222222222222222222222222222222222222222222222222","battery_mv":4038,"source":"poll","reply_hops":0,"method":"status","sampled_at":"2023-11-14T22:13:20.000000+00:00","snr":6.5,"stats":{"uptime_secs":788089,"noise_floor":-116,"last_rssi":-114,"last_snr":1.25,"tx_queue":0,"packets_recv":81234,"packets_sent":20276,"recv_flood":76198,"recv_direct":5012,"sent_flood":19211,"sent_direct":1065,"tx_air_secs":18301,"rx_air_secs":73835,"flood_dups":56298,"direct_dups":36,"recv_errors":28074,"err_events":2},"tag":1794484800,"packet_hash":"0123456789ABCDEF","requested":false}]})json";
  expectReading(expected, mesh_poll::kReadingV1, "Cadham Village", r);
}

TEST(PollReadings, ShortStatusWritesOnlyTheStatsItHad) {
  initKeys();
  const uint8_t data[8] = {0x3C, 0x0F, 0x00, 0x00, 0x92, 0xFF, 0xA6, 0xFF};
  mesh_poll::Reading r;
  memset(&r, 0, sizeof(r));
  memset(r.node, 0x22, sizeof(r.node));
  r.method = mesh_poll::REQ_STATUS;
  r.sampled_at = kSampleTs;
  ASSERT_TRUE(mesh_poll::parseStatus(data, sizeof(data), &r.status));
  r.status_len = r.status.data_len;
  r.has_battery = true;
  r.battery_mv = r.status.battery_mv;

  const std::string expected =
      R"json({"v":1,"origin":"Cadham Village","origin_id":"000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F","timestamp":"2023-11-14T22:13:23.000000+00:00","plugin":"meshcore.observer_fw/example","readings":[{"node_id":"2222222222222222222222222222222222222222222222222222222222222222","battery_mv":3900,"source":"poll","reply_hops":0,"method":"status","sampled_at":"2023-11-14T22:13:20.000000+00:00","stats":{"noise_floor":-110,"last_rssi":-90,"tx_queue":0},"requested":false}]})json";
  expectReading(expected, mesh_poll::kReadingV1, "Cadham Village", r);
}

TEST(PollReadings, BatteryV1TelemetryCarriesNoLpp) {
  initKeys();
  const uint8_t data[8] = {1, 116, 0x01, 0x8A, 1, 103, 0x00, 0xA5};
  const mesh_poll::Reading r = telemetryReading(data, sizeof(data), 0x33);
  EXPECT_TRUE(r.has_battery);
  EXPECT_EQ(3940, r.battery_mv);
  const std::string expected =
      R"json({"v":1,"origin":"Cadham Village","origin_id":"000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F","timestamp":"2023-11-14T22:13:23.000000+00:00","plugin":"meshcore.observer_fw/example","readings":[{"node_id":"3333333333333333333333333333333333333333333333333333333333333333","battery_mv":3940,"source":"poll","reply_hops":0,"method":"telemetry","sampled_at":"2023-11-14T22:13:20.000000+00:00","temperature_c":16.5,"requested":false}]})json";
  expectReading(expected, mesh_poll::kReadingV1, "Cadham Village", r);

  // Without a voltage the version 1 field is still written, as a zero.
  const uint8_t temp_only[4] = {1, 103, 0x00, 0xA5};
  const mesh_poll::Reading no_volts = telemetryReading(temp_only, sizeof(temp_only), 0x33);
  EXPECT_FALSE(no_volts.has_battery);
  EXPECT_FALSE(mesh_poll::readingPublishable(mesh_poll::kReadingV1, no_volts));
  const std::string zero =
      R"json({"v":1,"origin":"Cadham Village","origin_id":"000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F","timestamp":"2023-11-14T22:13:23.000000+00:00","plugin":"meshcore.observer_fw/example","readings":[{"node_id":"3333333333333333333333333333333333333333333333333333333333333333","battery_mv":0,"source":"poll","reply_hops":0,"method":"telemetry","sampled_at":"2023-11-14T22:13:20.000000+00:00","temperature_c":16.5,"requested":false}]})json";
  expectReading(zero, mesh_poll::kReadingV1, "Cadham Village", no_volts);
}

TEST(PollReadings, TelemetryV2KeepsTheLppRecords) {
  initKeys();
  const uint8_t data[8] = {1, 116, 0x01, 0x8A, 1, 103, 0x00, 0xA5};
  const mesh_poll::Reading r = telemetryReading(data, sizeof(data), 0x33);
  const std::string expected =
      R"json({"v":2,"origin":"Cadham Village","origin_id":"000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F","timestamp":"2023-11-14T22:13:23.000000+00:00","plugin":"meshcore.observer_fw/example","readings":[{"node_id":"3333333333333333333333333333333333333333333333333333333333333333","battery_mv":3940,"source":"poll","reply_hops":0,"method":"telemetry","sampled_at":"2023-11-14T22:13:20.000000+00:00","temperature_c":16.5,"lpp":"0174018a016700a5","requested":false}]})json";
  expectReading(expected, mesh_poll::kReadingV2, "Cadham Village", r);
}

TEST(PollReadings, TelemetryV2WithoutVoltageAndWithAnUnknownRecord) {
  initKeys();
  // A channel-2 temperature record, then an unknown type, then zero padding.
  const uint8_t data[9] = {2, 0x67, 0x00, 0x64, 1, 250, 0, 0, 0};
  const mesh_poll::Reading r = telemetryReading(data, sizeof(data), 0x44);
  EXPECT_FALSE(r.has_battery);
  EXPECT_TRUE(r.other_records);
  EXPECT_EQ(6, r.lpp_len);
  EXPECT_TRUE(mesh_poll::readingPublishable(mesh_poll::kReadingV2, r));
  const std::string expected =
      R"json({"v":2,"origin":"Cadham Village","origin_id":"000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F","timestamp":"2023-11-14T22:13:23.000000+00:00","plugin":"meshcore.observer_fw/example","readings":[{"node_id":"4444444444444444444444444444444444444444444444444444444444444444","source":"poll","reply_hops":0,"method":"telemetry","sampled_at":"2023-11-14T22:13:20.000000+00:00","lpp":"0267006401fa","requested":false}]})json";
  expectReading(expected, mesh_poll::kReadingV2, "Cadham Village", r);
}

TEST(PollReadings, TelemetryV2WithZeroVoltageAndPadding) {
  initKeys();
  uint8_t block[16];
  memset(block, 0, sizeof(block));
  memcpy(block, (const uint8_t[]){1, 116, 0x00, 0x00}, 4);
  const mesh_poll::Reading r = telemetryReading(block, sizeof(block), 0x55);
  EXPECT_TRUE(r.has_battery);
  EXPECT_EQ(0, r.battery_mv);
  EXPECT_EQ(4, r.lpp_len);
  const std::string expected =
      R"json({"v":2,"origin":"Cadham Village","origin_id":"000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F","timestamp":"2023-11-14T22:13:23.000000+00:00","plugin":"meshcore.observer_fw/example","readings":[{"node_id":"5555555555555555555555555555555555555555555555555555555555555555","battery_mv":0,"source":"poll","reply_hops":0,"method":"telemetry","sampled_at":"2023-11-14T22:13:20.000000+00:00","lpp":"01740000","requested":false}]})json";
  expectReading(expected, mesh_poll::kReadingV2, "Cadham Village", r);
}

TEST(PollReadings, TelemetryV2StatusReadsNoLpp) {
  initKeys();
  const mesh_poll::Reading r = fullStatusReading(0x22);
  const std::string expected =
      R"json({"v":2,"origin":"Cadham Village","origin_id":"000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F","timestamp":"2023-11-14T22:13:23.000000+00:00","plugin":"meshcore.observer_fw/example","readings":[{"node_id":"2222222222222222222222222222222222222222222222222222222222222222","battery_mv":4038,"source":"poll","reply_hops":0,"method":"status","sampled_at":"2023-11-14T22:13:20.000000+00:00","snr":6.5,"stats":{"uptime_secs":788089,"noise_floor":-116,"last_rssi":-114,"last_snr":1.25,"tx_queue":0,"packets_recv":81234,"packets_sent":20276,"recv_flood":76198,"recv_direct":5012,"sent_flood":19211,"sent_direct":1065,"tx_air_secs":18301,"rx_air_secs":73835,"flood_dups":56298,"direct_dups":36,"recv_errors":28074,"err_events":2},"tag":1794484800,"packet_hash":"0123456789ABCDEF","requested":false}]})json";
  expectReading(expected, mesh_poll::kReadingV2, "Cadham Village", r);
  EXPECT_EQ(std::string::npos, expected.find("\"lpp\""));
}

TEST(PollReadings, OriginIsEscapedLikeTheClaim) {
  initKeys();
  const char* origin = "Cadham \"Village\" \\ Caf\xc3\xa9 \xf0\x9f\x98\x80\n\t\x01/<>";
  const uint8_t data[2] = {0xF4, 0x01};
  mesh_poll::Reading r;
  memset(&r, 0, sizeof(r));
  memset(r.node, 0x66, sizeof(r.node));
  r.method = mesh_poll::REQ_STATUS;
  r.sampled_at = kSampleTs;
  ASSERT_TRUE(mesh_poll::parseStatus(data, sizeof(data), &r.status));
  r.status_len = r.status.data_len;
  r.has_battery = true;
  r.battery_mv = r.status.battery_mv;

  const std::string expected =
      R"json({"v":1,"origin":"Cadham \"Village\" \\ Caf\u00e9 \ud83d\ude00\n\t\u0001/<>","origin_id":"000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F","timestamp":"2023-11-14T22:13:23.000000+00:00","plugin":"meshcore.observer_fw/example","readings":[{"node_id":"6666666666666666666666666666666666666666666666666666666666666666","battery_mv":500,"source":"poll","reply_hops":0,"method":"status","sampled_at":"2023-11-14T22:13:20.000000+00:00","stats":{},"requested":false}]})json";
  expectReading(expected, mesh_poll::kReadingV1, origin, r);
}

TEST(PollReadings, RefusesAShortBufferOrBadInput) {
  initKeys();
  const mesh_poll::Reading r = fullStatusReading(0x22);
  char buf[64];
  memset(buf, 'X', sizeof(buf));
  EXPECT_EQ(0u, build(buf, 0, mesh_poll::kReadingV1, "x", r));
  EXPECT_EQ(0u, build(nullptr, sizeof(buf), mesh_poll::kReadingV1, "x", r));
  EXPECT_EQ(0u, mesh_poll::buildReadingJson(buf, sizeof(buf), mesh_poll::kReadingV1, "x", nullptr, kNowTs,
                                      kPlugin, r));
  EXPECT_EQ(0u, build(buf, sizeof(buf), 0, "x", r));
  for (size_t i = 0; i < sizeof(buf); i++) EXPECT_EQ('X', buf[i]);
}

TEST(PollReadings, WorstCaseFitsKReadingJsonMax) {
  initKeys();
  // Every optional field, a full LPP copy, and the longest origin and plugin
  // label the firmware can hold, each byte escaping to its widest form.
  mesh_poll::Reading r = fullStatusReading(0x22);
  r.has_temperature = true;
  r.temperature_c10 = -32768;
  r.lpp_len = mesh_poll::kReadingLppMax;
  memset(r.lpp, 0xAB, sizeof(r.lpp));
  char origin[32];
  memset(origin, 0xFF, 31);
  origin[31] = '\0';
  char plugin[mesh_poll::kPluginTagMax];
  memset(plugin, 0xFF, sizeof(plugin) - 1);
  plugin[sizeof(plugin) - 1] = '\0';

  r.has_rssi = true;
  r.rssi = -32768;
  r.snr_x4 = -120;  // -30.0 dB, the widest SNR a reading prints
  // Every stat at its widest printed value.
  mesh_poll::StatusReading& st = r.status;
  st.tx_queue = st.err_events = st.direct_dups = st.flood_dups = 65535;
  st.noise_floor = st.last_rssi = st.last_snr_x4 = -32768;
  st.uptime_secs = st.packets_recv = st.packets_sent = st.tx_air_secs = st.sent_flood = st.sent_direct =
      st.recv_flood = st.recv_direct = st.rx_air_secs = st.recv_errors = 4294967295u;
  r.status_len = 56;
  r.battery_mv = 65535;
  r.tag = 4294967295u;
  r.requested = false;   // "false" is one byte longer than "true"
  r.has_poll_key = true;
  memset(r.poll_key, 0xCD, sizeof(r.poll_key));
  r.access = mesh_poll::ACCESS_READ_WRITE;
  r.login_key = mesh_poll::CLAIM_KEY_PASSWORD;
  uint8_t sig[mesh_poll::kReadingSigSize];
  memset(sig, 0xEE, sizeof(sig));

  std::vector<char> buf(mesh_poll::kReadingJsonMax + 8, 'X');
  const size_t len = mesh_poll::buildReadingJson(buf.data(), mesh_poll::kReadingJsonMax, mesh_poll::kReadingV2,
                                            origin, g_origin_pub, kNowTs, plugin, r, sig);
  ASSERT_GT(len, 0u);
  EXPECT_EQ(1792u, len);
  EXPECT_LT(len + 1, (size_t)mesh_poll::kReadingJsonMax);
  EXPECT_EQ('\0', buf[len]);
  // One byte short of room for the payload and its terminator is refused whole.
  EXPECT_EQ(0u, mesh_poll::buildReadingJson(buf.data(), len, mesh_poll::kReadingV2, origin, g_origin_pub,
                                       kNowTs, plugin, r, sig));

  // The signed message of the same worst case fits its buffer too.
  std::vector<char> msg(mesh_poll::kReadingSigMessageMax, 'X');
  const size_t mlen = mesh_poll::buildReadingSigMessage(msg.data(), msg.size(), mesh_poll::kReadingV2, g_origin_pub, kNowTs, r);
  EXPECT_GT(mlen, 0u);
  EXPECT_LT(mlen, mesh_poll::kReadingSigMessageMax);
}

TEST(PollReadings, RssiFollowsSnrAndSigEndsTheEnvelope) {
  initKeys();
  const uint8_t data[8] = {1, 116, 0x01, 0x8A, 1, 103, 0x00, 0xA5};
  mesh_poll::Reading r = telemetryReading(data, sizeof(data), 0x33);
  r.has_snr = true;
  r.snr_x4 = 37;  // 9.25 dB prints as 9.2
  r.has_rssi = true;
  r.rssi = -87;
  uint8_t sig[mesh_poll::kReadingSigSize];
  for (size_t i = 0; i < sizeof(sig); i++) sig[i] = (uint8_t)i;
  std::string sig_hex;
  static const char kHex[] = "0123456789abcdef";
  for (uint8_t b : sig) { sig_hex += kHex[b >> 4]; sig_hex += kHex[b & 15]; }
  char buf[1024];
  const size_t len = mesh_poll::buildReadingJson(buf, sizeof(buf), mesh_poll::kReadingV2, "Cadham Village", g_origin_pub,
                                            kNowTs, kPlugin, r, sig);
  const std::string expected =
      R"json({"v":2,"origin":"Cadham Village","origin_id":"000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F","timestamp":"2023-11-14T22:13:23.000000+00:00","plugin":"meshcore.observer_fw/example","readings":[{"node_id":"3333333333333333333333333333333333333333333333333333333333333333","battery_mv":3940,"source":"poll","reply_hops":0,"method":"telemetry","sampled_at":"2023-11-14T22:13:20.000000+00:00","snr":9.2,"rssi":-87,"temperature_c":16.5,"lpp":"0174018a016700a5","requested":false}],"sig":")json" +
      sig_hex + "\"}";
  ASSERT_EQ(expected.size(), len);
  EXPECT_EQ(expected, std::string(buf, len));
}

TEST(PollReadings, SignedMessageUsesTheIntegersTheJsonCarries) {
  initKeys();
  const uint8_t data[8] = {1, 116, 0x01, 0x8A, 1, 103, 0x00, 0xA5};
  mesh_poll::Reading r = telemetryReading(data, sizeof(data), 0x33);
  r.has_snr = true;
  r.snr_x4 = 37;
  r.has_rssi = true;
  r.rssi = -87;
  r.has_tag = true;
  r.tag = 1794484800u;
  r.has_hash = true;
  for (uint8_t i = 0; i < mesh_poll::kReadingHashSize; i++) r.hash[i] = (uint8_t)(0x01 + i * 0x22);
  char msg[mesh_poll::kReadingSigMessageMax];
  size_t len = mesh_poll::buildReadingSigMessage(msg, sizeof(msg), mesh_poll::kReadingV2, g_origin_pub, kNowTs, r);
  const std::string origin = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
  const std::string node(64, '3');
  EXPECT_EQ("corescope-reading/v2|2|" + origin + "|2023-11-14T22:13:23.000000+00:00|" + node +
                "|telemetry|2023-11-14T22:13:20.000000+00:00|3940|165|92|-87|0|1794484800|0123456789abcdef|"
                "0174018a016700a5||0|||",
            std::string(msg, len));

  // Version 1 writes the battery even without a voltage (as 0), and never carries lpp.
  r.has_battery = false;
  len = mesh_poll::buildReadingSigMessage(msg, sizeof(msg), mesh_poll::kReadingV1, g_origin_pub, kNowTs, r);
  EXPECT_NE(std::string::npos, std::string(msg, len).find("|telemetry|2023-11-14T22:13:20.000000+00:00|0|165|"));
  EXPECT_EQ("|||0|||", std::string(msg + len - 7, 7));  // empty lpp and stats, requested 0, no key or access
  // Version 2 leaves an absent battery empty.
  len = mesh_poll::buildReadingSigMessage(msg, sizeof(msg), mesh_poll::kReadingV2, g_origin_pub, kNowTs, r);
  EXPECT_NE(std::string::npos, std::string(msg, len).find("2023-11-14T22:13:20.000000+00:00||165|"));

  // A status reading signs its stats by name, last_snr in hundredths.
  const mesh_poll::Reading st = fullStatusReading(0x22);
  len = mesh_poll::buildReadingSigMessage(msg, sizeof(msg), mesh_poll::kReadingV2, g_origin_pub, kNowTs, st);
  const std::string signed_msg(msg, len);
  // The operator's own target, no polling key, access unknown.
  EXPECT_EQ("|0|||", signed_msg.substr(signed_msg.size() - 5));
  const std::string m = signed_msg.substr(0, signed_msg.size() - 5);
  EXPECT_NE(std::string::npos, m.find("|status|"));
  EXPECT_EQ("direct_dups=36,err_events=2,flood_dups=56298,last_rssi=-114,last_snr=125,noise_floor=-116,"
            "packets_recv=81234,packets_sent=20276,recv_direct=5012,recv_errors=28074,recv_flood=76198,"
            "rx_air_secs=73835,sent_direct=1065,sent_flood=19211,tx_air_secs=18301,tx_queue=0,uptime_secs=788089",
            m.substr(m.rfind('|') + 1));
  EXPECT_EQ(0u, mesh_poll::buildReadingSigMessage(msg, sizeof(msg), 0, g_origin_pub, kNowTs, st));
  EXPECT_EQ(0u, mesh_poll::buildReadingSigMessage(msg, 40, mesh_poll::kReadingV2, g_origin_pub, kNowTs, st));
}

TEST(PollReadings, PublishablePerFormat) {
  mesh_poll::Reading r;
  memset(&r, 0, sizeof(r));

  r.method = mesh_poll::REQ_STATUS;
  EXPECT_TRUE(mesh_poll::readingPublishable(mesh_poll::kReadingV1, r));
  EXPECT_TRUE(mesh_poll::readingPublishable(mesh_poll::kReadingV2, r));

  r.method = mesh_poll::REQ_TELEMETRY;
  r.has_battery = true;
  r.battery_mv = 0;  // a zero voltage is still a report
  EXPECT_TRUE(mesh_poll::readingPublishable(mesh_poll::kReadingV1, r));
  EXPECT_TRUE(mesh_poll::readingPublishable(mesh_poll::kReadingV2, r));

  r.has_battery = false;
  EXPECT_FALSE(mesh_poll::readingPublishable(mesh_poll::kReadingV1, r));
  EXPECT_TRUE(mesh_poll::readingPublishable(mesh_poll::kReadingV2, r));

  // Zero is not a delivery format, so nothing is published.
  EXPECT_FALSE(mesh_poll::readingPublishable(0, r));
}

TEST(PollReadings, PacingSkipsOnlyEmptyReplies) {
  mesh_poll::Reading r;
  memset(&r, 0, sizeof(r));
  r.method = mesh_poll::REQ_STATUS;

  EXPECT_TRUE(mesh_poll::replyEmptyForPacing(r));
  r.has_battery = true;
  r.battery_mv = 0;
  EXPECT_TRUE(mesh_poll::replyEmptyForPacing(r));
  r.battery_mv = 4010;
  EXPECT_FALSE(mesh_poll::replyEmptyForPacing(r));

  r.method = mesh_poll::REQ_TELEMETRY;
  r.has_battery = false;
  EXPECT_TRUE(mesh_poll::replyEmptyForPacing(r));
  r.other_records = true;
  EXPECT_FALSE(mesh_poll::replyEmptyForPacing(r));
  r.battery_mv = 0;
  r.has_battery = true;
  EXPECT_FALSE(mesh_poll::replyEmptyForPacing(r));
}

TEST(PollReadings, HoldKeepsTheNewestPerTargetOldestFirst) {
  mesh_poll::ReadingHold h;
  memset(&h, 0, sizeof(h));
  EXPECT_EQ(nullptr, mesh_poll::readingHoldPeek(h));
  mesh_poll::Reading out;
  EXPECT_FALSE(mesh_poll::readingHoldTake(h, out));

  mesh_poll::Reading a;
  memset(&a, 0, sizeof(a));
  memset(a.node, 0x11, sizeof(a.node));
  a.battery_mv = 1;
  mesh_poll::Reading b;
  memset(&b, 0, sizeof(b));
  memset(b.node, 0x22, sizeof(b.node));
  b.battery_mv = 2;

  mesh_poll::readingHoldPut(h, a);
  mesh_poll::readingHoldPut(h, b);
  ASSERT_EQ(2, h.count);
  ASSERT_NE(nullptr, mesh_poll::readingHoldPeek(h));
  EXPECT_EQ(0x11, mesh_poll::readingHoldPeek(h)->node[0]);

  // A newer reading for a target replaces the held one and sorts last.
  mesh_poll::Reading a2 = a;
  a2.battery_mv = 11;
  mesh_poll::readingHoldPut(h, a2);
  ASSERT_EQ(2, h.count);
  EXPECT_EQ(0x22, mesh_poll::readingHoldPeek(h)->node[0]);
  EXPECT_EQ(11, h.entries[1].battery_mv);

  ASSERT_TRUE(mesh_poll::readingHoldTake(h, out));
  EXPECT_EQ(0x22, out.node[0]);
  EXPECT_EQ(2, out.battery_mv);
  ASSERT_EQ(1, h.count);
  EXPECT_EQ(11, mesh_poll::readingHoldPeek(h)->battery_mv);

  // A ninth target drops the oldest one.
  for (uint8_t i = 0; i < mesh_poll::kReadingHoldMax; i++) {
    mesh_poll::Reading r;
    memset(&r, 0, sizeof(r));
    memset(r.node, (uint8_t)(0xC0 + i), sizeof(r.node));
    mesh_poll::readingHoldPut(h, r);
  }
  ASSERT_EQ(mesh_poll::kReadingHoldMax, h.count);
  EXPECT_EQ(0xC0, mesh_poll::readingHoldPeek(h)->node[0]);
  EXPECT_EQ(0xC7, h.entries[h.count - 1].node[0]);

  uint8_t oldest[mesh_poll::kPubKeySize];
  memset(oldest, 0xC0, sizeof(oldest));
  EXPECT_TRUE(mesh_poll::readingHoldDrop(h, oldest));
  EXPECT_EQ(mesh_poll::kReadingHoldMax - 1, h.count);
  EXPECT_EQ(0xC1, mesh_poll::readingHoldPeek(h)->node[0]);
  EXPECT_FALSE(mesh_poll::readingHoldDrop(h, oldest));
  EXPECT_FALSE(mesh_poll::readingHoldDrop(h, nullptr));

  mesh_poll::readingHoldClear(h);
  EXPECT_EQ(0, h.count);
  EXPECT_EQ(nullptr, mesh_poll::readingHoldPeek(h));
}

}  // namespace

TEST(PollReadings, DataReplyCodeKeepsTodaysRuleOutsideTelemetry) {
  for (uint8_t f : {(uint8_t)0, mesh_poll::kReadingV1}) {
    EXPECT_EQ(mesh_poll::CODE_OK, mesh_poll::dataReplyCode(f, true, 3900, false));
    EXPECT_EQ(mesh_poll::CODE_NO_BATTERY, mesh_poll::dataReplyCode(f, true, 0, false));
    EXPECT_EQ(mesh_poll::CODE_NO_REPLY, mesh_poll::dataReplyCode(f, false, 0, true));
    EXPECT_EQ(mesh_poll::CODE_NO_REPLY, mesh_poll::dataReplyCode(f, false, 0, false));
  }
}

TEST(PollReadings, DataReplyCodeInTelemetryPacesOnlyEmptyReplies) {
  EXPECT_EQ(mesh_poll::CODE_OK, mesh_poll::dataReplyCode(mesh_poll::kReadingV2, true, 3900, false));
  EXPECT_EQ(mesh_poll::CODE_OK, mesh_poll::dataReplyCode(mesh_poll::kReadingV2, false, 0, true));   // no voltage, other records
  EXPECT_EQ(mesh_poll::CODE_OK, mesh_poll::dataReplyCode(mesh_poll::kReadingV2, true, 0, true));
  EXPECT_EQ(mesh_poll::CODE_NO_BATTERY, mesh_poll::dataReplyCode(mesh_poll::kReadingV2, true, 0, false));
  EXPECT_EQ(mesh_poll::CODE_NO_BATTERY, mesh_poll::dataReplyCode(mesh_poll::kReadingV2, false, 0, false));
  // Same verdict as replyEmptyForPacing on the reading.
  mesh_poll::Reading r;
  memset(&r, 0, sizeof(r));
  r.other_records = true;
  EXPECT_EQ(mesh_poll::replyEmptyForPacing(r), mesh_poll::dataReplyCode(mesh_poll::kReadingV2, r.has_battery, r.battery_mv, r.other_records) == mesh_poll::CODE_NO_BATTERY);
  r.other_records = false;
  EXPECT_EQ(mesh_poll::replyEmptyForPacing(r), mesh_poll::dataReplyCode(mesh_poll::kReadingV2, r.has_battery, r.battery_mv, r.other_records) == mesh_poll::CODE_NO_BATTERY);
}

TEST(PollReadings, FailedReadingIsNotDueOnTheSameTick) {
  EXPECT_EQ(60000u, mesh_poll::kReadingRetryMs);
  const uint32_t even = 100000;
  EXPECT_EQ(0u, even & 1u);
  EXPECT_FALSE(mesh_poll::readingRetryDue(even, even));
  EXPECT_FALSE(mesh_poll::readingRetryDue(even, even + mesh_poll::kReadingRetryMs - 1));
  EXPECT_TRUE(mesh_poll::readingRetryDue(even, even + mesh_poll::kReadingRetryMs));

  const uint32_t near_wrap = 0u - 2000u;
  EXPECT_EQ(0u, near_wrap & 1u);
  EXPECT_LT(near_wrap + mesh_poll::kReadingRetryMs - 1, near_wrap);
  EXPECT_FALSE(mesh_poll::readingRetryDue(near_wrap, near_wrap));
  EXPECT_FALSE(mesh_poll::readingRetryDue(near_wrap, near_wrap + mesh_poll::kReadingRetryMs - 1));
  EXPECT_TRUE(mesh_poll::readingRetryDue(near_wrap, near_wrap + mesh_poll::kReadingRetryMs));
}

TEST(PollReadings, WrongHostWaitsOutTheRetryThenAllowsPublication) {
  EXPECT_TRUE(mesh_poll::publishAttemptFailed(mesh_poll::CLAIM_WRONG_HOST));
  EXPECT_TRUE(mesh_poll::publishAttemptFailed(mesh_poll::CLAIM_FAILED));
  EXPECT_TRUE(mesh_poll::publishAttemptFailed(mesh_poll::CLAIM_NONE));
  EXPECT_FALSE(mesh_poll::publishAttemptFailed(mesh_poll::CLAIM_PUBLISHED));
  EXPECT_FALSE(mesh_poll::publishAttemptFailed(mesh_poll::CLAIM_PENDING));

  mesh_poll::ClaimTiming timing = {};
  const uint32_t sig = 1;
  const uint32_t now = 1700000100;
  ASSERT_TRUE(mesh_poll::claimDue(timing, sig, true, true, now));
  mesh_poll::claimFailed(timing, now);
  EXPECT_FALSE(timing.sent_once);
  EXPECT_FALSE(mesh_poll::claimDue(timing, sig, true, true, now));
  EXPECT_FALSE(mesh_poll::claimDue(timing, sig, true, true, now + mesh_poll::kClaimRetrySec - 1));
  EXPECT_TRUE(mesh_poll::claimDue(timing, sig, true, true, now + mesh_poll::kClaimRetrySec));

  const uint32_t ms = 100000;
  EXPECT_FALSE(mesh_poll::readingRetryDue(ms, ms));
  EXPECT_FALSE(mesh_poll::readingRetryDue(ms, ms + mesh_poll::kReadingRetryMs - 1));
  EXPECT_TRUE(mesh_poll::readingRetryDue(ms, ms + mesh_poll::kReadingRetryMs));
}

TEST(PollReadings, SnrIsClampedToThirtyDb) {
  EXPECT_EQ(-120, mesh_poll::clampSnrX4(-500));
  EXPECT_EQ(120, mesh_poll::clampSnrX4(127));
  EXPECT_EQ(-41, mesh_poll::clampSnrX4(-41));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

TEST(PollReadings, RequestedTargetIsMarkedAndSigned) {
  initKeys();
  const uint8_t data[8] = {1, 116, 0x01, 0x8A, 1, 103, 0x00, 0xA5};
  mesh_poll::Reading r = telemetryReading(data, sizeof(data), 0x33);
  r.has_tag = true;
  r.tag = 7;
  char buf[1024];
  size_t len = build(buf, sizeof(buf), mesh_poll::kReadingV2, "o", r);
  EXPECT_NE(std::string::npos, std::string(buf, len).find(",\"tag\":7,\"requested\":false}]"));

  r.requested = true;
  len = build(buf, sizeof(buf), mesh_poll::kReadingV2, "o", r);
  EXPECT_NE(std::string::npos, std::string(buf, len).find(",\"tag\":7,\"requested\":true}]"));
  len = build(buf, sizeof(buf), mesh_poll::kReadingV1, "o", r);
  EXPECT_NE(std::string::npos, std::string(buf, len).find(",\"requested\":true}]"));

  char msg[mesh_poll::kReadingSigMessageMax];
  len = mesh_poll::buildReadingSigMessage(msg, sizeof(msg), mesh_poll::kReadingV2, g_origin_pub, kNowTs, r);
  EXPECT_EQ("|0174018a016700a5||1|||", std::string(msg, len).substr(len - 23));
}

TEST(PollReadings, PollKeyAndAccessAreWrittenAndSigned) {
  initKeys();
  const uint8_t data[8] = {1, 116, 0x01, 0x8A, 1, 103, 0x00, 0xA5};
  mesh_poll::Reading r = telemetryReading(data, sizeof(data), 0x33);
  r.has_poll_key = true;
  memset(r.poll_key, 0xAB, sizeof(r.poll_key));
  r.access = mesh_poll::ACCESS_READ_ONLY;
  r.login_key = mesh_poll::CLAIM_KEY_PASSWORD;
  char buf[1024];
  size_t len = build(buf, sizeof(buf), mesh_poll::kReadingV2, "o", r);
  std::string want = ",\"poll_key\":\"";
  for (int i = 0; i < 32; i++) want += "ab";
  want += "\",\"access\":\"read_only\",\"key\":\"password\",\"requested\":false}]";
  EXPECT_NE(std::string::npos, std::string(buf, len).find(want)) << std::string(buf, len);

  char msg[mesh_poll::kReadingSigMessageMax];
  len = mesh_poll::buildReadingSigMessage(msg, sizeof(msg), mesh_poll::kReadingV2, g_origin_pub, kNowTs, r);
  std::string tail = "|0|";
  for (int i = 0; i < 32; i++) tail += "ab";
  tail += "|read_only|password";
  EXPECT_EQ(tail, std::string(msg, len).substr(len - tail.size()));

  // Unknown access leaves both access and key out, in the JSON and the signed message.
  r.access = mesh_poll::ACCESS_UNKNOWN;
  len = build(buf, sizeof(buf), mesh_poll::kReadingV2, "o", r);
  EXPECT_EQ(std::string::npos, std::string(buf, len).find("\"access\""));
  EXPECT_EQ(std::string::npos, std::string(buf, len).find("\"key\""));
  len = mesh_poll::buildReadingSigMessage(msg, sizeof(msg), mesh_poll::kReadingV2, g_origin_pub, kNowTs, r);
  EXPECT_EQ("||", std::string(msg, len).substr(len - 2));
}

TEST(PollReadings, PollKeyBindingNamesBothKeys) {
  initKeys();
  uint8_t poll_pub[32];
  memset(poll_pub, 0x5A, sizeof(poll_pub));
  char msg[mesh_poll::kPollKeyMessageMax];
  const size_t mlen = mesh_poll::buildPollKeyMessage(msg, sizeof(msg), g_origin_pub, poll_pub, kNowTs);
  std::string want = "corescope-poll-key/v1|000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f|";
  for (int i = 0; i < 32; i++) want += "5a";
  want += "|2023-11-14T22:13:23.000000+00:00";
  EXPECT_EQ(want, std::string(msg, mlen));
  EXPECT_LT(mlen, mesh_poll::kPollKeyMessageMax);

  uint8_t s1[64], s2[64];
  memset(s1, 0x11, sizeof(s1));
  memset(s2, 0x22, sizeof(s2));
  char buf[mesh_poll::kPollKeyJsonMax];
  size_t len = mesh_poll::buildPollKeyJson(buf, sizeof(buf), "Bench", g_origin_pub, kNowTs, kPlugin, poll_pub, s1, s2);
  std::string json = R"json({"v":1,"origin":"Bench","origin_id":"000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F","timestamp":"2023-11-14T22:13:23.000000+00:00","plugin":"meshcore.observer_fw/example","poll_key":")json";
  for (int i = 0; i < 32; i++) json += "5a";
  json += "\",\"poll_key_sig\":\"" + std::string(128, '2') + "\",\"sig\":\"" + std::string(128, '1') + "\"}";
  EXPECT_EQ(json, std::string(buf, len));

  // Worst case: a 31-byte origin of control characters (\u escapes) and the widest plugin tag.
  char origin[32];
  memset(origin, 0x01, 31);
  origin[31] = '\0';
  char plugin[mesh_poll::kPluginTagMax];
  memset(plugin, 0x01, sizeof(plugin) - 1);
  plugin[sizeof(plugin) - 1] = '\0';
  len = mesh_poll::buildPollKeyJson(buf, sizeof(buf), origin, g_origin_pub, kNowTs, plugin, poll_pub, s1, s2);
  EXPECT_EQ(1178u, len);
  EXPECT_LT(len + 1, sizeof(buf));
}
