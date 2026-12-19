#include <gtest/gtest.h>
#include "FakeCompanionInterface.h"
#include "helpers/MultiSerialInterface.h"

TEST(CompanionBroadcast, PollsInOrderAndWritesToEveryEnabledInterface) {
  MultiSerialInterface serial;
  FakeCompanionInterface usb, ws;
  serial.addInterface(InterfaceType::USB, &usb);
  serial.addInterface(InterfaceType::WebSocket, &ws);
  serial.enable();
  usb.incoming = 1;
  ws.incoming = 2;
  ws.busy = true;
  EXPECT_TRUE(serial.isConnected());
  EXPECT_TRUE(serial.isWriteBusy());
  uint8_t out[MAX_FRAME_SIZE];
  ASSERT_EQ(serial.checkRecvFrame(out), 1u);
  EXPECT_EQ(out[0], 1);
  ASSERT_EQ(serial.checkRecvFrame(out), 1u);
  EXPECT_EQ(out[0], 2);
  EXPECT_EQ(ws.rejections, 0);
  EXPECT_EQ(serial.writeFrame(out, 1), 1u);
  ws.connected = false;
  EXPECT_EQ(serial.writeFrame(out, 1), 0u);
  EXPECT_EQ(ws.writes, 2);
  EXPECT_EQ(usb.writes, 2);
  ws.disable();
  EXPECT_EQ(serial.writeFrame(out, 1), 1u);
  EXPECT_EQ(ws.writes, 2);
  EXPECT_EQ(usb.writes, 3);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
