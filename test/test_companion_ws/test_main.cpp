#include <gtest/gtest.h>
#define ESP32
#define ENABLE_COMPANION_WS
#define COMPANION_EXCLUSIVE_SESSION
#define NETWORK_PREFER_ETHERNET
#include "helpers/NetworkPolicy.h"

struct MockUplink {
  NetworkMedium selected = NetworkMedium::WiFi;
  NetworkMedium medium() const { return selected; }
};
static MockUplink& activeNetworkLink() {
  static MockUplink uplink;
  return uplink;
}
#include "helpers/esp32/SerialWebSocketInterface.cpp"
#include "helpers/MultiSerialInterface.h"
#include "FakeCompanionInterface.h"

class CompanionSocket : public testing::Test {
protected:
  AsyncWebServer server;
  SerialWebSocketInterface ws;
  MultiSerialInterface manager;
  FakeCompanionInterface usb;
  AsyncWebSocket* socket;
  int authorized = 0;
  uint8_t buf[MAX_FRAME_SIZE] = {};

  void SetUp() override {
    activeNetworkLink().selected = NetworkMedium::WiFi;
    ws.begin(server, "/companion", [](void* ctx, AsyncWebServerRequest*) {
      ++static_cast<CompanionSocket*>(ctx)->authorized;
      return true;
    }, this);
    socket = server.socket.get();
    manager.addInterface(InterfaceType::USB, &usb);
    manager.addInterface(InterfaceType::WebSocket, &ws);
    manager.enable();
  }

  AsyncWebSocketClient& connect(uint32_t id = 1) {
    AsyncWebServerRequest request;
    EXPECT_TRUE(socket->handshake(&request));
    return socket->connect(id, request);
  }

  void data(AsyncWebSocketClient& c, AwsFrameInfo info = {WS_BINARY, true, 0, 1},
            std::vector<uint8_t> bytes = {42}) {
    socket->event(socket, &c, WS_EVT_DATA, &info, bytes.data(), bytes.size());
  }
};

TEST_F(CompanionSocket, RequiresSingleProtocolBeforeAuthorization) {
  AsyncWebServerRequest request;
  request.headers.clear();
  EXPECT_FALSE(socket->handshake(&request));
  request.headers = {{"other, meshcore-companion-v1"}};
  EXPECT_FALSE(socket->handshake(&request));
  request.headers = {{"meshcore-companion-v1"}, {"meshcore-companion-v1"}};
  EXPECT_FALSE(socket->handshake(&request));
  EXPECT_EQ(authorized, 0);
  request.headers.pop_back();
  EXPECT_TRUE(socket->handshake(&request));
  EXPECT_EQ(authorized, 1);
}

TEST_F(CompanionSocket, ProbesSilentPeers) {
  auto& owner = connect();
  EXPECT_EQ(owner.client()->keepAliveMs, 10000u);
  EXPECT_EQ(owner.client()->keepAliveCount, 3);
}

TEST_F(CompanionSocket, ChunksAndContinuationsSurviveRejectedPeerEvents) {
  auto& owner = connect();
  auto generation = ws.connectionGeneration();
  data(owner, {WS_BINARY, false, 0, 3}, {1, 2});
  auto& second = connect(2);
  EXPECT_EQ(second.code, 4001);
  data(second);
  socket->disconnect(second);
  EXPECT_EQ(generation, ws.connectionGeneration());
  data(owner, {WS_BINARY, false, 2, 3}, {3});
  data(owner, {WS_CONTINUATION, true, 0, 2}, {4});
  EXPECT_EQ(manager.checkRecvFrame(buf), 0u);
  data(owner, {WS_CONTINUATION, true, 1, 2}, {5});
  ASSERT_EQ(manager.checkRecvFrame(buf), 5u);
  EXPECT_EQ(std::vector<uint8_t>(buf, buf + 5), (std::vector<uint8_t>{1, 2, 3, 4, 5}));
  ASSERT_EQ(manager.writeFrame(buf, 5), 5u);
  manager.loop();
  ASSERT_EQ(owner.sent.size(), 1u);
  EXPECT_EQ(owner.code, 0);
}

TEST_F(CompanionSocket, RejectsInvalidAndOverlongMessages) {
  auto& text = connect();
  data(text, {WS_TEXT, true, 0, 1});
  EXPECT_EQ(text.code, 1003);
  auto& empty = connect(2);
  data(empty, {WS_BINARY, true, 0, 0}, {});
  EXPECT_EQ(empty.code, 1003);
  auto& large = connect(3);
  data(large, {WS_BINARY, true, 0, UINT64_MAX});
  EXPECT_EQ(large.code, 1009);
  auto& overflow = connect(4);
  data(overflow, {WS_BINARY, false, 0, MAX_FRAME_SIZE}, std::vector<uint8_t>(MAX_FRAME_SIZE));
  data(overflow, {WS_CONTINUATION, true, 0, 1});
  EXPECT_EQ(overflow.code, 1009);
  auto& stray = connect(5);
  data(stray, {WS_CONTINUATION, true, 0, 1});
  EXPECT_EQ(stray.code, 1002);
  auto& gap = connect(6);
  data(gap, {WS_BINARY, true, 0, 4});
  data(gap, {WS_BINARY, true, 2, 4});
  EXPECT_EQ(gap.code, 1002);
  EXPECT_FALSE(manager.isConnected());
}

TEST_F(CompanionSocket, QueueLimitsAndBackpressure) {
  auto& c = connect();
  for (int i = 0; i < 8; ++i) data(c);
  EXPECT_EQ(c.code, 0);
  data(c);
  EXPECT_EQ(c.code, 1013);
  EXPECT_EQ(ws.checkRecvFrame(buf), 0u);
  auto& next = connect(2);
  EXPECT_FALSE(next.closeWhenFull);
  data(next);
  ASSERT_EQ(manager.checkRecvFrame(buf), 1u);
  for (int i = 0; i < 8; ++i) ASSERT_EQ(manager.writeFrame(buf, 1), 1u);
  EXPECT_TRUE(manager.isWriteBusy());
  EXPECT_EQ(manager.writeFrame(buf, 1), 0u);
  manager.loop();
  EXPECT_EQ(next.sent.size(), 8u);
  ASSERT_EQ(manager.writeFrame(buf, 1), 1u);
  manager.loop();
  EXPECT_EQ(next.sent.size(), 8u);
  next.sent.clear();
  manager.loop();
  EXPECT_EQ(next.sent.size(), 1u);
  EXPECT_EQ(next.code, 0);
}

TEST_F(CompanionSocket, LinkLossReleasesOwnerAndInvalidatesInFlightHandshakes) {
  auto& c = connect();
  data(c);
  ASSERT_EQ(manager.checkRecvFrame(buf), 1u);
  const auto session = manager.sessionGeneration();
  const auto generation = ws.connectionGeneration();
  EXPECT_EQ(manager.writeFrame(buf, 1), 1u);
  data(c);
  data(c, {WS_BINARY, false, 0, 2});
  AsyncWebServerRequest upgrade;
  ASSERT_TRUE(socket->handshake(&upgrade));
  WiFi.notify(ARDUINO_EVENT_WIFI_STA_DISCONNECTED, {});
  EXPECT_FALSE(manager.isConnected());
  EXPECT_NE(manager.sessionGeneration(), session);
  EXPECT_NE(ws.connectionGeneration(), generation);
  EXPECT_EQ(manager.writeFrame(buf, 1), 0u);
  manager.loop();
  EXPECT_EQ(c.code, 1001);
  EXPECT_TRUE(c.sent.empty());
  EXPECT_EQ(socket->connect(2, upgrade).code, 1001);
  auto& next = connect(3);
  socket->disconnect(c);
  EXPECT_TRUE(ws.isConnected());
  EXPECT_EQ(manager.checkRecvFrame(buf), 0u);
  data(next);
  ASSERT_EQ(manager.checkRecvFrame(buf), 1u);
  manager.loop();
  EXPECT_TRUE(next.sent.empty());
}

TEST_F(CompanionSocket, EthernetIgnoresIdleWifiAndDropsPeersOnLeaseChangeOrCableLoss) {
  activeNetworkLink().selected = NetworkMedium::Ethernet;
  auto& first = connect();
  data(first);
  ASSERT_EQ(manager.checkRecvFrame(buf), 1u);
  WiFi.notify(ARDUINO_EVENT_WIFI_STA_DISCONNECTED, {});
  WiFi.notify(ARDUINO_EVENT_ETH_GOT_IP, {{false}});
  EXPECT_TRUE(manager.isConnected());
  WiFi.notify(ARDUINO_EVENT_ETH_GOT_IP, {{true}});
  EXPECT_FALSE(manager.isConnected());
  manager.loop();
  EXPECT_EQ(first.code, 1001);

  auto& second = connect(2);
  WiFi.notify(ARDUINO_EVENT_ETH_DISCONNECTED, {});
  manager.loop();
  EXPECT_EQ(second.code, 1001);

  activeNetworkLink().selected = NetworkMedium::WiFi;
  connect(3);
  WiFi.notify(ARDUINO_EVENT_ETH_STOP, {});
  EXPECT_TRUE(ws.isConnected());
  WiFi.notify(ARDUINO_EVENT_WIFI_STA_GOT_IP, {{true}});
  EXPECT_FALSE(ws.isConnected());
}

TEST_F(CompanionSocket, AnotherTransportClosesSilentSocket) {
  auto& client = connect();
  usb.incoming = 5;
  EXPECT_EQ(manager.checkRecvFrame(buf), 1u);
  manager.loop();
  EXPECT_EQ(client.code, 4001);
  data(client);
  EXPECT_FALSE(ws.isConnected());
  EXPECT_TRUE(manager.isConnected());
}

TEST_F(CompanionSocket, DisableDropsOutputAndLateDisconnectDoesNotInvalidateNextPeer) {
  auto& first = connect();
  data(first);
  ASSERT_EQ(manager.checkRecvFrame(buf), 1u);
  ASSERT_EQ(manager.writeFrame(buf, 1), 1u);
  const auto generation = ws.connectionGeneration();
  ws.disable();
  ws.enable();
  EXPECT_NE(ws.connectionGeneration(), generation);
  EXPECT_FALSE(manager.isConnected());
  manager.loop();
  EXPECT_EQ(first.code, 1001);
  EXPECT_TRUE(first.sent.empty());
  auto& second = connect(2);
  socket->disconnect(first);
  data(second, {WS_BINARY, false, 0, 0}, {});
  data(second, {WS_CONTINUATION, true, 0, MAX_FRAME_SIZE}, std::vector<uint8_t>(MAX_FRAME_SIZE, 3));
  EXPECT_EQ(manager.checkRecvFrame(buf), MAX_FRAME_SIZE);
  EXPECT_EQ(buf[MAX_FRAME_SIZE - 1], 3);
}

TEST_F(CompanionSocket, DisconnectDuringLookupCannotSendOldReplyToReplacement) {
  auto& c = connect();
  data(c);
  ASSERT_EQ(manager.checkRecvFrame(buf), 1u);
  ASSERT_EQ(manager.writeFrame(buf, 1), 1u);
  socket->afterLookup = [&] {
    socket->disconnect(c);
    data(connect(2));
  };
  manager.loop();
  EXPECT_FALSE(manager.isConnected());
  EXPECT_EQ(manager.checkRecvFrame(buf), 1u);
  manager.loop();
  EXPECT_TRUE(socket->clients.back().sent.empty());
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
