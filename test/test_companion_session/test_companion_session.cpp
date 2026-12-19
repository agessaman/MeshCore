#include <gtest/gtest.h>
#define COMPANION_EXCLUSIVE_SESSION
#include "helpers/MultiSerialInterface.h"
#include "FakeCompanionInterface.h"
#include "helpers/ArduinoSerialInterface.cpp"
#include <deque>

using Policy = CompanionSessionPolicy<2>;
using Decision = Policy::Decision;

TEST(CompanionSession, ClaimAndRelease) {
  Policy policy;
  EXPECT_EQ(policy.receive(0, false, 0, false, 0), Decision::Drop);
  EXPECT_EQ(policy.owner(), -1);
  EXPECT_EQ(policy.receive(1, true, 1, false, 0), Decision::Accept);
  policy.refresh(true, 1, UINT32_MAX);
  EXPECT_EQ(policy.owner(), 1);
  policy.refresh(true, 2, 0);
  EXPECT_EQ(policy.owner(), -1);
  EXPECT_EQ(policy.receive(0, true, 0, false, 0), Decision::Accept);
  policy.refresh(false, 0, 1);
  EXPECT_EQ(policy.owner(), -1);
}

TEST(CompanionSession, OnlyOwnerInputExtendsUsbIdleAcrossWrap) {
  Policy policy;
  const uint32_t start = UINT32_MAX - 200;
  EXPECT_EQ(policy.receive(0, true, 0, true, start), Decision::Accept);
  EXPECT_EQ(policy.receive(0, true, 0, true, start + 50), Decision::Accept);
  EXPECT_EQ(policy.receive(1, true, 0, false, start + 100), Decision::NotifyBusy);
  policy.refresh(true, 0, start + 120049);
  EXPECT_EQ(policy.owner(), 0);
  policy.refresh(true, 0, start + 120050);
  EXPECT_EQ(policy.owner(), -1);
}

class Exclusive : public testing::Test {
protected:
  MultiSerialInterface serial;
  FakeCompanionInterface usb, ws, wifi;
  uint8_t out[MAX_FRAME_SIZE] = {};

  void SetUp() override {
    g_mock_millis = 0;
    serial.addInterface(InterfaceType::USB, &usb);
    serial.addInterface(InterfaceType::WebSocket, &ws);
    serial.addInterface(InterfaceType::WiFi, &wifi);
    serial.enable();
  }
};

TEST_F(Exclusive, DropsEvenWhenOwnerHasContinuousInput) {
  ws.busy = true;
  EXPECT_FALSE(serial.isConnected());
  EXPECT_EQ(serial.writeFrame(out, 1), 0u);
  for (int i = 0; i < 3; ++i) {
    usb.incoming = 3;
    ws.incoming = 4;
    ASSERT_EQ(serial.checkRecvFrame(out), 1u);
    EXPECT_EQ(out[0], 3);
    EXPECT_EQ(ws.incoming, 0);
    EXPECT_EQ(ws.rejections, 1);
  }
  EXPECT_FALSE(serial.isWriteBusy());
  EXPECT_EQ(serial.writeFrame(out, 1), 1u);
  EXPECT_EQ(ws.writes, 0);
  EXPECT_EQ(usb.writes, 1);
  ++ws.generation;
  ws.incoming = 5;
  EXPECT_EQ(serial.checkRecvFrame(out), 0u);
  EXPECT_EQ(ws.rejections, 2);
  g_mock_millis = 120000;
  EXPECT_EQ(serial.writeFrame(out, 1), 0u);
  ws.incoming = 6;
  EXPECT_EQ(serial.checkRecvFrame(out), 1u);
  EXPECT_TRUE(serial.isWriteBusy());
}

TEST_F(Exclusive, DisconnectedPeersAndReusedSlotsCannotInheritSession) {
  ws.connected = false;
  ws.incoming = 7;
  EXPECT_EQ(serial.checkRecvFrame(out), 0u);
  ws.connected = true;
  ws.incoming = 8;
  EXPECT_EQ(serial.checkRecvFrame(out), 1u);
  ++ws.generation;
  EXPECT_EQ(serial.writeFrame(out, 1), 0u);
  ws.incoming = 9;
  EXPECT_EQ(serial.checkRecvFrame(out), 1u);
  ws.connected = false;
  usb.incoming = 10;
  EXPECT_EQ(serial.checkRecvFrame(out), 1u);
  EXPECT_EQ(out[0], 10);
  EXPECT_TRUE(serial.removeInterface(&usb));
  EXPECT_TRUE(serial.addInterface(InterfaceType::USB, &usb));
  EXPECT_FALSE(serial.isConnected());
}

TEST_F(Exclusive, TcpReplacementDuringPollReleasesOwner) {
  wifi.incoming = 1;
  wifi.replace = true;
  ASSERT_EQ(serial.checkRecvFrame(out), 1u);
  EXPECT_EQ(serial.writeFrame(out, 1), 1u);
  EXPECT_EQ(wifi.writes, 1);
  wifi.replace = true;
  usb.incoming = 2;
  ASSERT_EQ(serial.checkRecvFrame(out), 1u);
  EXPECT_EQ(out[0], 2);
  serial.disable();
  serial.enable();
  EXPECT_FALSE(serial.isConnected());
}

TEST_F(Exclusive, GenerationChangesOncePerReleaseEvenWhenTheSameSlotReclaims) {
  BaseSerialInterface& companion = serial;
  const auto initial = companion.sessionGeneration();
  ws.incoming = 1;
  ASSERT_EQ(companion.checkRecvFrame(out), 1u);
  EXPECT_EQ(companion.sessionGeneration(), initial);
  ws.incoming = 2;
  ++ws.generation;
  ASSERT_EQ(companion.checkRecvFrame(out), 1u);
  EXPECT_EQ(companion.sessionGeneration(), initial + 1);
  companion.releaseSession();
  companion.releaseSession();
  EXPECT_EQ(companion.sessionGeneration(), initial + 2);
  EXPECT_FALSE(companion.isConnected());
  EXPECT_EQ(companion.writeFrame(out, 1), 0u);
  EXPECT_EQ(ws.writes, 0);
  wifi.incoming = 3;
  ASSERT_EQ(companion.checkRecvFrame(out), 1u);
  ASSERT_TRUE(serial.removeInterface(&wifi));
  EXPECT_EQ(companion.sessionGeneration(), initial + 3);
}

TEST_F(Exclusive, NewOwnerInSamePollSeesGenerationChange) {
  wifi.incoming = 1;
  ASSERT_EQ(serial.checkRecvFrame(out), 1u);
  const auto before = serial.sessionGeneration();
  wifi.replace = true;
  usb.incoming = 2;
  ASSERT_EQ(serial.checkRecvFrame(out), 1u);
  EXPECT_EQ(out[0], 2);
  EXPECT_NE(serial.sessionGeneration(), before);
  EXPECT_EQ(serial.writeFrame(out, 1), 1u);
  EXPECT_EQ(usb.writes, 1);
  EXPECT_EQ(wifi.writes, 0);
}

TEST_F(Exclusive, HardwareSerialIdleExpiresAndSilentWebSocketGetsBusy) {
  FakeCompanionInterface uart;
  ASSERT_TRUE(serial.addInterface(InterfaceType::HardwareSerial, &uart));
  uart.enable();
  uart.incoming = 1;
  ASSERT_EQ(serial.checkRecvFrame(out), 1u);
  const auto before = serial.sessionGeneration();
  g_mock_millis = COMPANION_USB_IDLE_RELEASE_MS - 1;
  EXPECT_EQ(serial.checkRecvFrame(out), 0u);
  EXPECT_EQ(ws.rejections, 1);
  EXPECT_TRUE(serial.isConnected());
  ++g_mock_millis;
  EXPECT_FALSE(serial.isConnected());
  EXPECT_EQ(serial.sessionGeneration(), before + 1);
  EXPECT_EQ(serial.writeFrame(out, 1), 0u);
}

class SerialInput : public Stream {
public:
  std::deque<uint8_t> bytes;
  int available() override { return bytes.size(); }
  int read() override {
    if (bytes.empty()) return -1;
    int c = bytes.front();
    bytes.pop_front();
    return c;
  }
};

TEST_F(Exclusive, SerialSkipsEmptyOversizedAndIncompleteFramesAndDrainsBursts) {
  SerialInput input;
  ArduinoSerialInterface uart;
  uart.begin(input);
  uart.enable();
  ASSERT_TRUE(serial.addInterface(InterfaceType::HardwareSerial, &uart));
  input.bytes = {'<', 0, 0, '<', MAX_FRAME_SIZE + 1, 0};
  input.bytes.insert(input.bytes.end(), MAX_FRAME_SIZE + 1, '<');
  input.bytes.insert(input.bytes.end(), {'<', 2, 0, 1});
  EXPECT_EQ(serial.checkRecvFrame(out), 0u);
  EXPECT_FALSE(serial.isConnected());
  input.bytes.push_back(2);
  EXPECT_EQ(serial.checkRecvFrame(out), 2u);
  EXPECT_EQ(out[1], 2);
  serial.releaseSession();
  usb.incoming = 4;
  input.bytes = {'<', 1, 0, 3, '<', 1, 0, 4, '<', 1, 0, 5};
  EXPECT_EQ(serial.checkRecvFrame(out), 1u);
  EXPECT_EQ(out[0], 4);
  EXPECT_TRUE(input.bytes.empty());
  serial.releaseSession();
  EXPECT_EQ(serial.checkRecvFrame(out), 0u);
  EXPECT_FALSE(serial.isConnected());
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
