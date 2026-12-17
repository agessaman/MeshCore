#include <gtest/gtest.h>

#include "Dispatcher.cpp"

namespace {

class IdleRadio : public mesh::Radio {
public:
  bool recv = false;
  int recvRaw(uint8_t*, int) override { return 0; }
  uint32_t getEstAirtimeFor(int) override { return 10; }
  float packetScore(float, int) override { return 1.0f; }
  bool startSendRaw(const uint8_t*, int) override { return true; }
  bool isSendComplete() override { return true; }
  void onSendFinished() override {}
  bool isInRecvMode() const override { return recv; }
};

class ManualClock : public mesh::MillisecondClock {
public:
  unsigned long now = 1000;
  unsigned long getMillis() override { return now; }
};

class EmptyPacketManager : public mesh::PacketManager {
public:
  mesh::Packet* allocNew() override { return nullptr; }
  void free(mesh::Packet*) override {}
  void queueOutbound(mesh::Packet*, uint8_t, uint32_t) override {}
  mesh::Packet* getNextOutbound(uint32_t) override { return nullptr; }
  int getOutboundCount(uint32_t) const override { return 0; }
  int getOutboundTotal() const override { return 0; }
  int getFreeCount() const override { return 16; }
  mesh::Packet* getOutboundByIdx(int) override { return nullptr; }
  mesh::Packet* removeOutboundByIdx(int) override { return nullptr; }
  void queueInbound(mesh::Packet*, uint32_t) override {}
  mesh::Packet* getNextInbound(uint32_t) override { return nullptr; }
};

class TestDispatcher : public mesh::Dispatcher {
public:
  TestDispatcher(mesh::Radio& radio, mesh::MillisecondClock& ms, mesh::PacketManager& mgr)
    : mesh::Dispatcher(radio, ms, mgr) {}
  mesh::DispatcherAction onRecvPacket(mesh::Packet*) override { return ACTION_RELEASE; }
};

struct Rig {
  IdleRadio radio;
  ManualClock clock;
  EmptyPacketManager mgr;
  TestDispatcher dispatcher{radio, clock, mgr};
};

}  // namespace

TEST(DispatcherStartRxTimer, BlockingSetupAfterBeginDoesNotFlag) {
  Rig r;
  r.dispatcher.begin();
  r.clock.now += 9000;  // e.g. the Ethernet-only boot DHCP wait
  r.dispatcher.loop();
  EXPECT_EQ(0, r.dispatcher.getErrFlags() & ERR_EVENT_STARTRX_TIMEOUT);
}

TEST(DispatcherStartRxTimer, RadioStuckOutOfRxStillFlags) {
  Rig r;
  r.dispatcher.begin();
  r.dispatcher.loop();
  r.clock.now += 8001;
  r.dispatcher.loop();
  EXPECT_NE(0, r.dispatcher.getErrFlags() & ERR_EVENT_STARTRX_TIMEOUT);
}

TEST(DispatcherStartRxTimer, RadioInRxNeverFlags) {
  Rig r;
  r.radio.recv = true;
  r.dispatcher.begin();
  r.dispatcher.loop();
  r.clock.now += 20000;
  r.dispatcher.loop();
  EXPECT_EQ(0, r.dispatcher.getErrFlags() & ERR_EVENT_STARTRX_TIMEOUT);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
