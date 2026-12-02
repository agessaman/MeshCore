#include <gtest/gtest.h>
#include <helpers/ntp/NtpClient.h>

#include <deque>
#include <string.h>
#include <vector>

using namespace NtpPacket;

namespace {

const uint32_t MIN_EPOCH = NtpClient::kMinEpoch;
const uint32_t MAX_EPOCH = NtpClient::kMaxEpoch;
const Nonce NONCE = { 0xA1B2C3D4UL, 0x0F1E2D3CUL };
const uint32_t NOW = 1789000000UL;
const uint32_t SERVER_IP = 0x0A000001;

void makeReply(uint8_t out[48], Nonce nonce, uint32_t unix_epoch = NOW) {
  memset(out, 0, 48);
  out[0] = (4 << 3) | 4;  // LI=0, VN=4, mode 4
  out[1] = 2;
  writeU32(out + 24, nonce.seconds);
  writeU32(out + 28, nonce.fraction);
  writeU32(out + 32, unix_epoch + kUnixOffset);  // receive
  writeU32(out + 40, unix_epoch + kUnixOffset);  // transmit
}

Result check(const uint8_t* data, size_t len, bool source_ok = true) {
  return validate(data, len, source_ok, NONCE, MIN_EPOCH, MAX_EPOCH);
}

}  // namespace

// ---- packet validation ----

TEST(NtpPacket, RequestIsAClientPacketCarryingTheNonce) {
  uint8_t req[48];
  memset(req, 0xFF, sizeof(req));
  buildRequest(req, NONCE);
  EXPECT_EQ(0x23, req[0]);  // LI=0, VN=4, mode 3
  EXPECT_EQ(NONCE.seconds, readU32(req + 40));
  EXPECT_EQ(NONCE.fraction, readU32(req + 44));
}

TEST(NtpPacket, ValidReplyIsAccepted) {
  uint8_t pkt[48];
  makeReply(pkt, NONCE);
  Result r = check(pkt, sizeof(pkt));
  EXPECT_EQ(kAccepted, r.reject);
  EXPECT_EQ(NOW, r.epoch);
}

TEST(NtpPacket, ShortDatagramsAreRejected) {
  uint8_t pkt[48];
  makeReply(pkt, NONCE);
  for (size_t len = 0; len < 48; len++) EXPECT_EQ(kShortPacket, check(pkt, len).reject);
  EXPECT_EQ(kShortPacket, check(NULL, 48).reject);
}

TEST(NtpPacket, WrongSourceIsRejected) {
  uint8_t pkt[48];
  makeReply(pkt, NONCE);
  EXPECT_EQ(kWrongSource, check(pkt, sizeof(pkt), false).reject);
}

TEST(NtpPacket, UnsolicitedReplyIsRejected) {
  uint8_t pkt[48];
  makeReply(pkt, { NONCE.seconds, NONCE.fraction ^ 1u });
  EXPECT_EQ(kOriginMismatch, check(pkt, sizeof(pkt)).reject);
}

TEST(NtpPacket, HeaderFieldsAreChecked) {
  uint8_t pkt[48];
  makeReply(pkt, NONCE);
  pkt[0] = (4 << 3) | 3;  // our own request echoed back
  EXPECT_EQ(kBadMode, check(pkt, sizeof(pkt)).reject);

  makeReply(pkt, NONCE);
  pkt[0] = (5 << 3) | 4;
  EXPECT_EQ(kBadVersion, check(pkt, sizeof(pkt)).reject);

  makeReply(pkt, NONCE);
  pkt[0] = (3 << 3) | 4;  // NTPv3 is fine
  EXPECT_EQ(kAccepted, check(pkt, sizeof(pkt)).reject);

  makeReply(pkt, NONCE);
  pkt[0] |= 3 << 6;
  EXPECT_EQ(kLeapAlarm, check(pkt, sizeof(pkt)).reject);

  makeReply(pkt, NONCE);
  pkt[1] = 0;  // kiss-of-death
  EXPECT_EQ(kBadStratum, check(pkt, sizeof(pkt)).reject);

  makeReply(pkt, NONCE);
  pkt[1] = 16;
  EXPECT_EQ(kBadStratum, check(pkt, sizeof(pkt)).reject);
}

TEST(NtpPacket, TransmitTimestampIsChecked) {
  uint8_t pkt[48];
  makeReply(pkt, NONCE);
  writeU32(pkt + 40, 0);
  EXPECT_EQ(kZeroTransmit, check(pkt, sizeof(pkt)).reject);

  writeU32(pkt + 44, 1);  // fractional second just after the 2036 rollover
  EXPECT_NE(kZeroTransmit, check(pkt, sizeof(pkt)).reject);

  makeReply(pkt, NONCE);
  writeU32(pkt + 32, 0);  // no receive timestamp
  EXPECT_EQ(kZeroTransmit, check(pkt, sizeof(pkt)).reject);

  makeReply(pkt, NONCE, MIN_EPOCH - 1);
  EXPECT_EQ(kTooEarly, check(pkt, sizeof(pkt)).reject);

  makeReply(pkt, NONCE, MAX_EPOCH + 1);
  EXPECT_EQ(kTooLate, check(pkt, sizeof(pkt)).reject);
}

TEST(NtpPacket, Era1ConvertsForward) {
  EXPECT_EQ(0u, unixFromNtpSeconds(kUnixOffset));
  EXPECT_EQ(kEra1Unix, unixFromNtpSeconds(0));
  EXPECT_EQ(kEra1Unix + 1000, unixFromNtpSeconds(1000));
}

// ---- client state machine ----

namespace {

class FakeClock : public mesh::RTCClock {
public:
  uint32_t now = NOW - 100;
  int sets = 0;
  uint32_t getCurrentTime() override { return now; }
  void setCurrentTime(uint32_t t) override { now = t; sets++; }
};

struct Datagram {
  std::vector<uint8_t> data;
  uint32_t ip;
  uint16_t port;
};

class FakeNetwork : public NtpNetwork {
public:
  Lookup lookup = Lookup::Done;
  bool socket_ok = true;
  bool is_open = false;
  int opens = 0;
  int sends = 0;
  Nonce sent_nonce = { 0, 0 };
  std::deque<Datagram> inbox;
  uint8_t next_random = 1;

  int resolves = 0;

  Lookup resolve(const char*, uint32_t& ip) override {
    resolves++;
    if (lookup == Lookup::Done) ip = SERVER_IP;
    return lookup;
  }
  bool open(uint16_t) override {
    if (!socket_ok) return false;
    is_open = true;
    opens++;
    return true;
  }
  bool send(uint32_t ip, uint16_t port, const uint8_t* data, size_t len) override {
    EXPECT_EQ(SERVER_IP, ip);
    EXPECT_EQ(123, port);
    EXPECT_EQ(48u, len);
    sent_nonce = { readU32(data + 40), readU32(data + 44) };
    sends++;
    return true;
  }
  int receive(uint8_t* buf, size_t cap, uint32_t& ip, uint16_t& port) override {
    EXPECT_TRUE(is_open);
    if (inbox.empty()) return -1;
    Datagram d = inbox.front();
    inbox.pop_front();
    size_t n = d.data.size() < cap ? d.data.size() : cap;
    memcpy(buf, d.data.data(), n);
    ip = d.ip;
    port = d.port;
    return (int)n;
  }
  FakeClock* system_clock = nullptr;  // set to model a clock that is libc itself

  void setSystemTime(uint32_t epoch, bool allow_backward) override {
    if (system_clock && NtpClient::shouldStep(system_clock->now, epoch, allow_backward)) {
      system_clock->now = epoch;
    }
  }
  void close() override { is_open = false; }
  void random(uint8_t* buf, size_t len) override {
    for (size_t i = 0; i < len; i++) buf[i] = next_random++;
  }

  void reply(uint32_t epoch, uint32_t ip = SERVER_IP, uint16_t port = 123) {
    Datagram d = { std::vector<uint8_t>(48), ip, port };
    makeReply(d.data.data(), sent_nonce, epoch);
    inbox.push_back(d);
  }
};

struct ClientTest : public ::testing::Test {
  FakeNetwork net;
  FakeClock clock;
  NtpClient client{ net, clock };
  uint32_t ms = 1000;
  char reply[160];

  void step(uint32_t advance = 0) {
    ms += advance;
    client.loop(ms, true);
  }
  const char* status() {
    client.handleCommand("ntp", reply, ms);
    return reply;
  }
};

}  // namespace

TEST_F(ClientTest, SyncsFromAValidReply) {
  step();  // resolve + send
  ASSERT_EQ(1, net.sends);
  net.reply(NOW);
  step(50);
  EXPECT_EQ(NOW, clock.now);
  EXPECT_TRUE(client.hasSynced());
  EXPECT_FALSE(net.is_open);
  EXPECT_NE(nullptr, strstr(status(), "synced"));
}

TEST_F(ClientTest, BogusDatagramDoesNotEndTheWait) {
  step();
  Datagram junk = { std::vector<uint8_t>(1), SERVER_IP, 123 };
  net.inbox.push_back(junk);
  net.reply(NOW, 0x0B000001);  // right shape, wrong sender
  net.reply(NOW);
  step(10);
  EXPECT_EQ(NOW, clock.now);
}

TEST_F(ClientTest, LateReplyIsIgnored) {
  step();
  net.reply(NOW);
  step(NtpClient::kReplyTimeoutMs);
  EXPECT_FALSE(client.hasSynced());
  EXPECT_FALSE(net.is_open);
  EXPECT_NE(nullptr, strstr(status(), "no reply"));
}

TEST_F(ClientTest, RetriesWithBackoffThenAtTheInterval) {
  step();
  step(NtpClient::kReplyTimeoutMs);  // first failure
  step(NtpClient::kFirstRetryMs - 1);
  EXPECT_EQ(1, net.sends);
  step(NtpClient::kFirstRetryMs / 8 + 1);  // past backoff + max jitter
  EXPECT_EQ(2, net.sends);

  net.reply(NOW);
  step(10);
  ASSERT_TRUE(client.hasSynced());
  step(NtpClient::kSyncIntervalMs - 100);
  EXPECT_EQ(2, net.sends);
  step(NtpClient::kSyncIntervalMs / 8 + 100);
  EXPECT_EQ(3, net.sends);
}

TEST_F(ClientTest, FailedLookupAndSocketAreRetried) {
  net.lookup = NtpNetwork::Lookup::Failed;
  step();
  EXPECT_EQ(0, net.sends);
  EXPECT_NE(nullptr, strstr(status(), "DNS failed"));

  net.lookup = NtpNetwork::Lookup::Pending;
  step(NtpClient::kFirstRetryMs * 2);
  step(NtpClient::kResolveTimeoutMs);
  EXPECT_NE(nullptr, strstr(status(), "DNS timeout"));

  net.lookup = NtpNetwork::Lookup::Done;
  net.socket_ok = false;
  step(NtpClient::kSyncIntervalMs);
  EXPECT_EQ(0, net.sends);
  EXPECT_NE(nullptr, strstr(status(), "no socket"));
}

TEST_F(ClientTest, NetworkLossCancelsAndRetriesOnReturn) {
  step();
  ASSERT_TRUE(net.is_open);
  client.loop(ms += 10, false);
  EXPECT_FALSE(net.is_open);
  EXPECT_NE(nullptr, strstr(status(), "waiting for network"));
  step(10);
  EXPECT_EQ(2, net.sends);
}

TEST_F(ClientTest, BackwardStepOnlyAtBootOrOnRequest) {
  clock.now = NOW + 500;  // ahead at boot
  step();
  net.reply(NOW);
  step(10);
  EXPECT_EQ(NOW, clock.now);  // first sync may step back

  clock.now = NOW + 500;  // drifts ahead later
  step(2 * NtpClient::kSyncIntervalMs);
  net.reply(NOW);
  step(10);
  EXPECT_EQ(NOW + 500, clock.now);  // routine sync does not
  EXPECT_NE(nullptr, strstr(status(), "ahead"));

  step(NtpClient::kManualSyncGapMs);
  client.handleCommand("ntp sync", reply, ms);
  step();
  net.reply(NOW);
  step(10);
  EXPECT_EQ(NOW, clock.now);  // explicit sync does
}

TEST_F(ClientTest, SmallOffsetsAreLeftAlone) {
  clock.now = NOW - 1;
  step();
  net.reply(NOW);
  step(10);
  EXPECT_EQ(0, clock.sets);
}

TEST_F(ClientTest, ManualSyncIsRateLimited) {
  step();
  net.reply(NOW);
  step(10);
  client.handleCommand("ntp sync", reply, ms);
  EXPECT_NE(nullptr, strstr(reply, "try again"));
  step(NtpClient::kManualSyncGapMs);
  client.handleCommand("ntp sync", reply, ms);
  EXPECT_NE(nullptr, strstr(reply, "OK"));
  step();
  EXPECT_EQ(2, net.sends);
}

TEST_F(ClientTest, SurvivesMillisWrap) {
  ms = 0xFFFFFFFFu - 500;
  step();
  net.reply(NOW);
  step(1000);  // wraps past zero mid-wait
  EXPECT_TRUE(client.hasSynced());
}

TEST_F(ClientTest, ExposesSyncStateForIntegrators) {
  EXPECT_EQ(0u, client.syncCount());
  EXPECT_EQ(NtpClient::SyncRequest::Started, client.requestSync(ms));
  step();
  EXPECT_TRUE(client.isBusy());
  EXPECT_EQ(NtpClient::SyncRequest::Busy, client.requestSync(ms));
  net.reply(NOW);
  step(10);
  EXPECT_EQ(1u, client.syncCount());
  EXPECT_EQ(ms, client.lastSyncMs());
  EXPECT_EQ(100, client.lastOffset());
  EXPECT_EQ(nullptr, client.lastError());
  EXPECT_EQ(NtpClient::SyncRequest::TooSoon, client.requestSync(ms));
}

TEST_F(ClientTest, ServerChangeCancelsAndResyncs) {
  step();
  ASSERT_TRUE(net.is_open);
  client.setServer("time.example.org");
  EXPECT_FALSE(net.is_open);
  EXPECT_STREQ("time.example.org", client.server());
  step();
  EXPECT_EQ(2, net.sends);
  client.setServer(NULL);
  EXPECT_STREQ(NTP_SERVER, client.server());
}

TEST_F(ClientTest, AlwaysStepBackIsOptIn) {
  client.setAlwaysStepBack(true);
  step();
  net.reply(NOW);
  step(10);
  clock.now = NOW + 500;
  step(2 * NtpClient::kSyncIntervalMs);
  net.reply(NOW);
  step(10);
  EXPECT_EQ(NOW, clock.now);
}

TEST_F(ClientTest, ReusesTheAddressUntilItFails) {
  step();
  net.reply(NOW);
  step(10);
  step(2 * NtpClient::kSyncIntervalMs);
  EXPECT_EQ(2, net.sends);
  EXPECT_EQ(1, net.resolves);  // cached
  step(NtpClient::kReplyTimeoutMs);  // no reply: drop the cached address
  step(NtpClient::kFirstRetryMs * 2);
  EXPECT_EQ(3, net.sends);
  EXPECT_EQ(2, net.resolves);
}

TEST_F(ClientTest, ReconnectAfterLongOutageSyncsPromptly) {
  step();
  net.reply(NOW);
  step(10);
  ms += 30UL * 24 * 3600 * 1000;  // a month offline: the old deadline is now "ahead"
  client.loop(ms, false);
  step(10);
  EXPECT_EQ(2, net.sends);
}

TEST_F(ClientTest, OffsetIsMeasuredBeforeASystemClockStep) {
  net.system_clock = &clock;  // ESP32RTCClock: the RTCClock reads libc
  clock.now = NOW + 500;
  step();
  net.reply(NOW);
  step(10);
  EXPECT_EQ(NOW, clock.now);
  EXPECT_EQ(-500, client.lastOffset());
  EXPECT_EQ(0, clock.sets);  // already set through the system clock
}

TEST_F(ClientTest, StatusNamesTheServerThatAnswered) {
  step();
  net.reply(NOW);
  step(10);
  client.setServer("other.example.org");
  EXPECT_NE(nullptr, strstr(status(), "via " NTP_SERVER));
}

TEST(NtpClientPolicy, ShouldStep) {
  EXPECT_TRUE(NtpClient::shouldStep(100, 102, false));
  EXPECT_FALSE(NtpClient::shouldStep(100, 101, false));
  EXPECT_FALSE(NtpClient::shouldStep(102, 100, false));
  EXPECT_TRUE(NtpClient::shouldStep(102, 100, true));
  EXPECT_FALSE(NtpClient::shouldStep(101, 100, true));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
