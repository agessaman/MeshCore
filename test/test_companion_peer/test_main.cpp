#include <gtest/gtest.h>
#define COMPANION_EXCLUSIVE_SESSION
#include "helpers/CompanionPeerFrames.h"
#include "helpers/wifi/SerialWifiInterface.cpp"

TEST(CompanionPeer, TransitionDiscardsInputOutputAndPartialWrites) {
  CompanionPeerFrames<4> peer;
  uint8_t data[] = {1, 2, 3};
  uint8_t out[MAX_FRAME_SIZE];
  peer.transition();
  ASSERT_TRUE(peer.receive.push(data, 1));
  ASSERT_EQ(peer.read(out), 1u);
  ASSERT_TRUE(peer.write(data, 2));
  ASSERT_TRUE(peer.receive.push(data, 2));
  ASSERT_TRUE(peer.append(data, 3));
  const auto generation = peer.generation;
  peer.transition();
  EXPECT_EQ(peer.generation, generation + 1);
  EXPECT_FALSE(peer.finish());
  EXPECT_EQ(peer.read(out), 0u);
  EXPECT_FALSE(peer.write(data, 1));
  EXPECT_EQ(peer.send.size(), 0u);
  peer.transition();
  EXPECT_EQ(peer.generation, generation + 2);
  ASSERT_TRUE(peer.append(data, 1));
  ASSERT_TRUE(peer.append(data + 1, 2));
  ASSERT_TRUE(peer.finish());
  EXPECT_FALSE(peer.write(data, 1));
  ASSERT_EQ(peer.read(out), 3u);
  EXPECT_EQ(memcmp(out, data, 3), 0);
  EXPECT_TRUE(peer.write(data, 1));
}

TEST(CompanionPeer, CancelAndBoundPartialWrites) {
  CompanionPeerFrames<4> peer;
  uint8_t data[MAX_FRAME_SIZE] = {};
  EXPECT_TRUE(peer.append(data, MAX_FRAME_SIZE));
  EXPECT_FALSE(peer.append(data, 1));
  peer.cancel();
  EXPECT_FALSE(peer.finish());
  EXPECT_EQ(peer.receive.size(), 0u);
}

TEST(CompanionPeer, TcpReplacementDropsQueuedOutputAndPartialHeader) {
  SerialWifiInterface tcp;
  tcp.enable();
  uint8_t out[MAX_FRAME_SIZE] = {};
  auto first = WiFiServer::next.peer = std::make_shared<WiFiClient::Peer>();
  first->input = {'<', 3, 0, 1};
  EXPECT_EQ(tcp.checkRecvFrame(out), 0u);
  ASSERT_TRUE(tcp.hasReceivedFrameHeader());
  ASSERT_EQ(tcp.writeFrame(out, 2), 2u);
  auto generation = tcp.connectionGeneration();
  auto second = WiFiServer::next.peer = std::make_shared<WiFiClient::Peer>();
  second->input = {'<', 1, 0, 4, '<', 2, 0};
  EXPECT_EQ(tcp.checkRecvFrame(out), 1u);
  EXPECT_EQ(out[0], 4);
  EXPECT_FALSE(first->connected);
  EXPECT_TRUE(second->output.empty());
  EXPECT_NE(tcp.connectionGeneration(), generation);
  generation = tcp.connectionGeneration();
  EXPECT_EQ(tcp.checkRecvFrame(out), 0u);
  ASSERT_TRUE(tcp.hasReceivedFrameHeader());
  second->connected = false;
  EXPECT_EQ(tcp.checkRecvFrame(out), 0u);
  EXPECT_NE(tcp.connectionGeneration(), generation);
  EXPECT_FALSE(tcp.hasReceivedFrameHeader());
  EXPECT_FALSE(tcp.isConnected());
}

TEST(CompanionPeer, TcpMalformedHeadersAndDisableCannotCarryInputAcrossPeers) {
  SerialWifiInterface tcp;
  tcp.enable();
  uint8_t out[MAX_FRAME_SIZE];
  for (auto header : {std::deque<uint8_t>{0, 4, 0, '<', 1, 0, 1}, std::deque<uint8_t>{'<', 255, 255}}) {
    auto peer = WiFiServer::next.peer = std::make_shared<WiFiClient::Peer>();
    peer->input = header;
    EXPECT_EQ(tcp.checkRecvFrame(out), 0u);
    EXPECT_FALSE(tcp.isConnected());
  }
  auto peer = WiFiServer::next.peer = std::make_shared<WiFiClient::Peer>();
  peer->input = {'<', 4, 0};
  EXPECT_EQ(tcp.checkRecvFrame(out), 0u);
  const auto generation = tcp.connectionGeneration();
  tcp.disable();
  EXPECT_FALSE(peer->connected);
  EXPECT_NE(tcp.connectionGeneration(), generation);
  EXPECT_FALSE(tcp.hasReceivedFrameHeader());
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
