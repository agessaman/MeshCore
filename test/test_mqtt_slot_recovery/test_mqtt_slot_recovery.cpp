#include <gtest/gtest.h>
#include "helpers/MQTTSlotRecovery.h"

namespace {
using Recovery = MQTTSlotRecovery;
using State = Recovery::State;
using Action = Recovery::Action;
using Client = MqttClientState;

TEST(SlotRecovery, OnlyExactCommandsForConfiguredRange) {
  EXPECT_EQ(0, mqttRecoverySlot("mqtt1 recover", 6));
  EXPECT_EQ(5, mqttRecoverySlot("mqtt6 recover", 6));
  EXPECT_EQ(-1, mqttRecoverySlot("mqtt6 recover", 2));
  for (const auto* command : {"", "mqtt", "mqtt recover", "mqtt0 recover", "mqtt7 recover",
                              "mqtt11 recover", "mqtt1.recover", "mqtt1 recover all",
                              "get mqtt1 recover", "mqtt1 recovered", "mqtt1 recover\n"}) {
    EXPECT_EQ(-1, mqttRecoverySlot(command, 6)) << command;
  }
}

TEST(SlotRecovery, AdmissionRequiresAnEstablishedClientOrACompletedDisconnect) {
  EXPECT_EQ(State::Inactive, Recovery::availability(false, true, Client::Connected, false));
  EXPECT_EQ(State::Offline, Recovery::availability(true, false, Client::Connected, false));
  EXPECT_EQ(State::Quarantined, Recovery::availability(true, true, Client::Quarantined, true));
  for (auto client : {Client::Absent, Client::Starting, Client::Stopped, Client::Configured})
    EXPECT_EQ(State::Busy, Recovery::availability(true, true, client, false));
  for (auto client : {Client::Connected, Client::Disconnected}) {
    EXPECT_EQ(State::Busy, Recovery::availability(true, true, client, true));
    EXPECT_EQ(State::Ready, Recovery::availability(true, true, client, false));
  }
}

TEST(SlotRecovery, GuardedCloseAndReconnectAreOneShotAndIsolated) {
  Recovery a, b;
  EXPECT_EQ(State::Busy, a.request());
  a.poll(State::Ready, true, true, 0);
  b.poll(State::Ready, true, true, 0);
  EXPECT_EQ(State::Ready, a.request());
  EXPECT_EQ(State::Queued, a.request());
  EXPECT_EQ(Action::None, a.poll(State::Ready, true, false, 1));
  EXPECT_EQ(Action::Disconnect, a.poll(State::Ready, true, true, 2));
  EXPECT_TRUE(a.awaitingReconnect());
  EXPECT_EQ(State::Closing, a.request());
  EXPECT_EQ(Action::Wait, a.poll(State::Ready, true, true, 3));
  EXPECT_EQ(Action::None, b.poll(State::Ready, true, true, 3));
  a.disconnected();
  EXPECT_TRUE(a.awaitingReconnect());
  EXPECT_EQ(State::Closed, a.request());
  EXPECT_EQ(Action::Wait, a.poll(State::Ready, false, false, 4));
  EXPECT_EQ(Action::Reconnect, a.poll(State::Ready, false, true, 5));
  EXPECT_EQ(Action::None, a.poll(State::Ready, false, true, 6));
  EXPECT_FALSE(a.awaitingReconnect());
  EXPECT_EQ(State::Cooldown, a.request());
  EXPECT_EQ(State::Ready, b.request());
}

TEST(SlotRecovery, ProbeDisconnectedSlotAndRateLimitAcrossRollover) {
  Recovery r;
  const uint32_t start = UINT32_MAX - 2;
  r.poll(State::Ready, false, true, start);
  EXPECT_EQ(State::Ready, r.request());
  EXPECT_EQ(Action::Reconnect, r.poll(State::Ready, false, true, start));
  r.cancel(); // SDK accepted the attempt
  r.poll(State::Busy, false, true, 0);
  r.poll(State::Ready, true, true, start + Recovery::cooldownMs - 1);
  EXPECT_EQ(State::Cooldown, r.request());
  r.poll(State::Ready, true, true, start + Recovery::cooldownMs);
  EXPECT_EQ(State::Ready, r.request());
}

TEST(SlotRecovery, NoCallbackCannotWedgeMaintenanceOrScheduleLateWork) {
  Recovery r;
  r.poll(State::Ready, true, true, 0);
  r.request();
  EXPECT_EQ(Action::Disconnect, r.poll(State::Ready, true, true, 0));
  EXPECT_EQ(Action::Wait, r.poll(State::Ready, true, true, 4999));
  EXPECT_EQ(Action::None, r.poll(State::Ready, true, true, 5000));
  r.disconnected();
  EXPECT_EQ(Action::None, r.poll(State::Ready, false, true, 5001));
  EXPECT_EQ(State::Cooldown, r.request());
}

TEST(SlotRecovery, ReconfigurationLinkLossAndShutdownInvalidateOldWork) {
  for (const auto blocker : {State::Busy, State::Inactive, State::Offline, State::Quarantined}) {
    Recovery r;
    r.poll(State::Ready, true, true, 0);
    r.request();
    EXPECT_EQ(Action::None, r.poll(blocker, true, true, 1));
    EXPECT_EQ(blocker, r.request());
    EXPECT_EQ(Action::None, r.poll(State::Ready, true, true, 2));
    r.request();
    EXPECT_EQ(Action::Disconnect, r.poll(State::Ready, true, true, 3));
    r.cancel();
    r.disconnected();
    EXPECT_EQ(Action::None, r.poll(State::Ready, false, true, 4));
  }
}
TEST(SlotRecovery, NormalRetrySupersedesRequestDuringHandshakeGuard) {
  Recovery r;
  r.poll(State::Ready, false, true, 0);
  EXPECT_EQ(State::Ready, r.request());
  EXPECT_EQ(Action::None, r.poll(State::Ready, false, false, 15));
  r.cancel(); // the normal retry path started a connection
  EXPECT_EQ(Action::None, r.poll(State::Ready, true, true, 16000));
  EXPECT_EQ(State::Ready, r.request()); // no forced attempt was consumed
}

TEST(SlotRecovery, DelayedCallbackAndDuplicateRequestCannotBounceTwice) {
  Recovery r;
  r.poll(State::Ready, true, true, 0);
  EXPECT_STREQ("reconnect requested", mqttRecoveryReply(r.request()));
  EXPECT_EQ(Action::Disconnect, r.poll(State::Ready, true, true, 1));
  EXPECT_STREQ("already queued", mqttRecoveryReply(r.request()));
  r.disconnected();
  EXPECT_STREQ("already queued", mqttRecoveryReply(r.request()));
  EXPECT_EQ(Action::Reconnect, r.poll(State::Ready, false, true, 100));
  r.disconnected();
  EXPECT_EQ(Action::None, r.poll(State::Ready, true, true, 200));
  EXPECT_STREQ("rate limited", mqttRecoveryReply(r.request()));
}

TEST(SlotRecovery, GuardDefersOtherSlotWithoutLosingItsRequest) {
  Recovery a, b;
  a.poll(State::Ready, true, true, 0);
  b.poll(State::Ready, true, true, 0);
  a.request();
  b.request();
  EXPECT_EQ(Action::Disconnect, a.poll(State::Ready, true, true, 1));
  EXPECT_EQ(Action::None, b.poll(State::Ready, true, !a.awaitingReconnect(), 1));
  a.disconnected();
  EXPECT_EQ(Action::None, b.poll(State::Ready, true, !a.awaitingReconnect(), 2));
  EXPECT_EQ(Action::Reconnect, a.poll(State::Ready, false, true, 2));
  EXPECT_EQ(Action::None, b.poll(State::Ready, true, false, 3));
  EXPECT_EQ(Action::Disconnect, b.poll(State::Ready, true, true, 16000));
}
}  // namespace

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
