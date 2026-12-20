#include <gtest/gtest.h>

#include "helpers/NetworkPolicy.h"

TEST(NetworkPolicy, MqttReconnectsOnDhcpReplacementOrMissedFlap) {
  using NetworkPolicy::Endpoint;
  const Endpoint wired{NetworkMedium::Ethernet, 123, 0};
  const Endpoint newLease{NetworkMedium::Ethernet, 124, 0};
  const Endpoint reconnected{NetworkMedium::Ethernet, 123, 42};
  const Endpoint fallback{NetworkMedium::WiFi, 123, 0};
  const Endpoint down{NetworkMedium::Ethernet, 0, 42};
  EXPECT_EQ(NetworkTransition::None, wired.transitionFrom(wired, NetworkTransition::None));
  for (auto next : {newLease, reconnected}) {
    const auto transition = next.transitionFrom(wired, NetworkTransition::None);
    EXPECT_EQ(NetworkTransition::Reconnected, transition);
    const auto actions = NetworkPolicy::mqttActions(transition);
    EXPECT_TRUE(actions.disconnect_started_slots);
    EXPECT_TRUE(actions.retry_disconnected_slots_now);
    EXPECT_FALSE(actions.reset_reconnect_backoff);
  }
  EXPECT_EQ(NetworkTransition::Switched, fallback.transitionFrom(wired, NetworkTransition::None));
  EXPECT_EQ(NetworkTransition::Down, down.transitionFrom(wired, NetworkTransition::Down));
  EXPECT_EQ(NetworkTransition::Up, reconnected.transitionFrom(down, NetworkTransition::Up));
}

TEST(NetworkPolicy, MqttDownDisconnectsSlotsWithoutRequestingImmediateRetry) {
  const auto actions = NetworkPolicy::mqttActions(NetworkTransition::Down);
  EXPECT_TRUE(actions.disconnect_started_slots);
  EXPECT_FALSE(actions.retry_disconnected_slots_now);
  EXPECT_FALSE(actions.reset_reconnect_backoff);
}

TEST(NetworkPolicy, MqttUpRetriesWithoutClearingBrokerCircuitBreaker) {
  const auto actions = NetworkPolicy::mqttActions(NetworkTransition::Up);
  EXPECT_FALSE(actions.disconnect_started_slots);
  EXPECT_TRUE(actions.retry_disconnected_slots_now);
  EXPECT_FALSE(actions.reset_reconnect_backoff);
}

TEST(NetworkPolicy, NoTransitionHasNoMqttSideEffects) {
  const auto actions = NetworkPolicy::mqttActions(NetworkTransition::None);
  EXPECT_FALSE(actions.disconnect_started_slots);
  EXPECT_FALSE(actions.retry_disconnected_slots_now);
  EXPECT_FALSE(actions.reset_reconnect_backoff);
}

TEST(NetworkPolicy, LinkSwitchReconnectsMqttSlotsImmediately) {
  const auto actions = NetworkPolicy::mqttActions(NetworkTransition::Switched);
  EXPECT_TRUE(actions.disconnect_started_slots);
  EXPECT_TRUE(actions.retry_disconnected_slots_now);
  EXPECT_TRUE(actions.reset_reconnect_backoff);
}

TEST(NetworkPolicy, MediumNamesAreStableForTransitionLogs) {
  EXPECT_STREQ("none", NetworkPolicy::mediumName(NetworkMedium::None));
  EXPECT_STREQ("ethernet", NetworkPolicy::mediumName(NetworkMedium::Ethernet));
  EXPECT_STREQ("wifi", NetworkPolicy::mediumName(NetworkMedium::WiFi));
}

TEST(NetworkPolicy, BootPrefersEthernetAndOtherwiseUsesConfiguredWifi) {
  EXPECT_EQ(NetworkMedium::Ethernet, NetworkPolicy::bootSelection(true, true));
  EXPECT_EQ(NetworkMedium::WiFi, NetworkPolicy::bootSelection(false, true));
  EXPECT_EQ(NetworkMedium::None, NetworkPolicy::bootSelection(false, false));
}

TEST(NetworkPolicy, EthernetBootProbeUsesFullDeadlineForLinkOrUnknownState) {
  EXPECT_TRUE(NetworkPolicy::ethernetBootProbePending(
      true, false, false, false, 1500, 8000));
  EXPECT_TRUE(NetworkPolicy::ethernetBootProbePending(
      true, false, true, true, 7999, 8000));
  EXPECT_FALSE(NetworkPolicy::ethernetBootProbePending(
      true, false, true, true, 8000, 8000));
  EXPECT_FALSE(NetworkPolicy::ethernetBootProbePending(
      true, true, true, true, 100, 8000));
  EXPECT_FALSE(NetworkPolicy::ethernetBootProbePending(
      false, false, false, false, 100, 8000));
}

TEST(NetworkPolicy, EthernetBootProbeStopsEarlyOnKnownCableDown) {
  EXPECT_TRUE(NetworkPolicy::ethernetBootProbePending(
      true, false, true, false,
      NetworkPolicy::kEthernetNoLinkBootGraceMs - 1, 8000));
  EXPECT_FALSE(NetworkPolicy::ethernetBootProbePending(
      true, false, true, false,
      NetworkPolicy::kEthernetNoLinkBootGraceMs, 8000));
}

TEST(NetworkPolicy, EthernetInitRetryUsesBoundedExponentialBackoff) {
  EXPECT_EQ(0u, NetworkPolicy::ethernetInitRetryDelayMs(0));
  EXPECT_EQ(5000u, NetworkPolicy::ethernetInitRetryDelayMs(1));
  EXPECT_EQ(10000u, NetworkPolicy::ethernetInitRetryDelayMs(2));
  EXPECT_EQ(300000u, NetworkPolicy::ethernetInitRetryDelayMs(8));
  EXPECT_EQ(300000u, NetworkPolicy::ethernetInitRetryDelayMs(255));

  EXPECT_FALSE(NetworkPolicy::ethernetInitRetryDue(1, 4999, 0));
  EXPECT_TRUE(NetworkPolicy::ethernetInitRetryDue(1, 5000, 0));
  EXPECT_TRUE(NetworkPolicy::ethernetInitRetryDue(1, 10, 10u - 5000u));
}

TEST(NetworkPolicy, EthernetNoIpRecoveryRequiresSustainedCarrier) {
  const uint32_t timeout = NetworkPolicy::kEthernetNoIpRecoveryMs;
  EXPECT_FALSE(NetworkPolicy::ethernetNoIpRecoveryDue(
      true, true, false, timeout, 0));
  EXPECT_FALSE(NetworkPolicy::ethernetNoIpRecoveryDue(
      true, true, false, timeout, 1));
  EXPECT_TRUE(NetworkPolicy::ethernetNoIpRecoveryDue(
      true, true, false, timeout + 1, 1));
  EXPECT_FALSE(NetworkPolicy::ethernetNoIpRecoveryDue(
      true, false, false, timeout + 1, 1));
  EXPECT_FALSE(NetworkPolicy::ethernetNoIpRecoveryDue(
      true, true, true, timeout + 1, 1));
  EXPECT_TRUE(NetworkPolicy::ethernetNoIpRecoveryDue(
      true, true, false, 100, 100u - timeout));
}

TEST(NetworkPolicy, EthernetFailureWaitsForGraceAndConnectedWifi) {
  NetworkPolicy::AutomaticSelectionInput input = {
      NetworkMedium::Ethernet, false, true, true, false, 0,
      NetworkPolicy::kEthernetDownGraceMs - 1};
  EXPECT_EQ(NetworkMedium::Ethernet, NetworkPolicy::automaticSelection(input));
  input.selected_down_ms = NetworkPolicy::kEthernetDownGraceMs;
  EXPECT_EQ(NetworkMedium::WiFi, NetworkPolicy::automaticSelection(input));
}

TEST(NetworkPolicy, FailbackRequiresStableEthernet) {
  NetworkPolicy::AutomaticSelectionInput input = {
      NetworkMedium::WiFi, true, true, true, false,
      NetworkPolicy::kEthernetFailbackStableMs - 1, 0};
  EXPECT_EQ(NetworkMedium::WiFi, NetworkPolicy::automaticSelection(input));
  input.ethernet_stable_ms = NetworkPolicy::kEthernetFailbackStableMs;
  EXPECT_EQ(NetworkMedium::Ethernet, NetworkPolicy::automaticSelection(input));
}

TEST(NetworkPolicy, DeadWifiFailsBackToReadyEthernetImmediately) {
  const NetworkPolicy::AutomaticSelectionInput input = {
      NetworkMedium::WiFi, true, false, true, false, 0, 0};
  EXPECT_EQ(NetworkMedium::Ethernet, NetworkPolicy::automaticSelection(input));
}

TEST(NetworkPolicy, SwitchingLockPinsTheCurrentMedium) {
  const NetworkPolicy::AutomaticSelectionInput input = {
      NetworkMedium::WiFi, true, true, true, true,
      NetworkPolicy::kEthernetFailbackStableMs, 0};
  EXPECT_EQ(NetworkMedium::WiFi, NetworkPolicy::automaticSelection(input));
}

TEST(NetworkPolicy, DiagnosticsIdentifyEthernetFallbackCause) {
  using Reason = NetworkDiagnosticReason;
  EXPECT_EQ(Reason::EthernetInitFailed,
            NetworkPolicy::automaticDiagnosticReason(
                false, false, false, false, NetworkMedium::WiFi, false, 0));
  EXPECT_EQ(Reason::EthernetLinkUnknown,
            NetworkPolicy::automaticDiagnosticReason(
                true, false, false, false, NetworkMedium::WiFi, false, 0));
  EXPECT_EQ(Reason::EthernetLinkDown,
            NetworkPolicy::automaticDiagnosticReason(
                true, true, false, false, NetworkMedium::WiFi, false, 0));
  EXPECT_EQ(Reason::EthernetAwaitingIp,
            NetworkPolicy::automaticDiagnosticReason(
                true, true, true, false, NetworkMedium::WiFi, false, 0));
}

TEST(NetworkPolicy, DiagnosticsExplainWhyReadyEthernetHasNotBeenSelected) {
  using Reason = NetworkDiagnosticReason;
  EXPECT_EQ(Reason::SwitchingLocked,
            NetworkPolicy::automaticDiagnosticReason(
                true, true, true, true, NetworkMedium::WiFi, true,
                NetworkPolicy::kEthernetFailbackStableMs));
  EXPECT_EQ(Reason::EthernetStabilizing,
            NetworkPolicy::automaticDiagnosticReason(
                true, true, true, true, NetworkMedium::WiFi, false,
                NetworkPolicy::kEthernetFailbackStableMs - 1));
  EXPECT_EQ(Reason::EthernetReady,
            NetworkPolicy::automaticDiagnosticReason(
                true, true, true, true, NetworkMedium::WiFi, false,
                NetworkPolicy::kEthernetFailbackStableMs));
  EXPECT_EQ(Reason::EthernetActive,
            NetworkPolicy::automaticDiagnosticReason(
                true, true, true, true, NetworkMedium::Ethernet, false, 0));
}

TEST(NetworkPolicy, NtpIsScheduledOncePerConnectivityEdge) {
  EXPECT_TRUE(NetworkPolicy::ntpPendingAfterConnectivitySample(
      false, false, false, true));
  EXPECT_FALSE(NetworkPolicy::ntpPendingAfterConnectivitySample(
      false, false, true, true));
  EXPECT_TRUE(NetworkPolicy::ntpPendingAfterConnectivitySample(
      false, true, true, true));
  EXPECT_FALSE(NetworkPolicy::ntpPendingAfterConnectivitySample(
      true, false, false, true));
}

TEST(NetworkPolicy, FailedNtpSyncWaitsForThirtySecondRetryBoundary) {
  EXPECT_FALSE(NetworkPolicy::ntpRetryDue(false, true, 29999, 0));
  EXPECT_TRUE(NetworkPolicy::ntpRetryDue(false, true, 30000, 0));
  EXPECT_FALSE(NetworkPolicy::ntpRetryDue(true, true, 60000, 0));
  EXPECT_FALSE(NetworkPolicy::ntpRetryDue(false, false, 60000, 0));
  EXPECT_TRUE(NetworkPolicy::ntpRetryDue(false, true, 10, 0xffff8000u));
}

TEST(NetworkPolicy, StartOtaUsesReachableSelectedNetworkByDefault) {
  EXPECT_TRUE(NetworkPolicy::startOtaUsesSelectedNetwork(false, true));
  EXPECT_FALSE(NetworkPolicy::startOtaUsesSelectedNetwork(false, false));
}

TEST(NetworkPolicy, StartOtaForceApOverridesAReachableSelectedNetwork) {
  EXPECT_FALSE(NetworkPolicy::startOtaUsesSelectedNetwork(true, true));
  EXPECT_FALSE(NetworkPolicy::startOtaUsesSelectedNetwork(true, false));
}

TEST(NetworkPolicy, ManualOtaTimeoutIsUploadSafeAndWrapSafe) {
  const uint32_t timeout = NetworkPolicy::kManualOtaSessionTimeoutMs;
  EXPECT_FALSE(NetworkPolicy::manualOtaTimeoutDue(timeout - 1, 0, false));
  EXPECT_TRUE(NetworkPolicy::manualOtaTimeoutDue(timeout, 0, false));
  EXPECT_FALSE(NetworkPolicy::manualOtaTimeoutDue(timeout, 0, true));
  EXPECT_TRUE(NetworkPolicy::manualOtaTimeoutDue(
      100, 100 - timeout, false));
}

TEST(NetworkPolicy, ManualOtaRestartWaitsForCloseOrFallback) {
  const uint32_t grace = NetworkPolicy::kManualOtaRestartGraceMs;
  const uint32_t fallback = NetworkPolicy::kManualOtaRestartFallbackMs;

  EXPECT_FALSE(NetworkPolicy::manualOtaRestartDue(0, 0, false));
  EXPECT_FALSE(NetworkPolicy::manualOtaRestartDue(0, 0, true));
  EXPECT_FALSE(NetworkPolicy::manualOtaRestartDue(grace - 1, 0, true));
  EXPECT_TRUE(NetworkPolicy::manualOtaRestartDue(grace, 0, true));
  EXPECT_FALSE(NetworkPolicy::manualOtaRestartDue(grace, 0, false));
  EXPECT_TRUE(NetworkPolicy::manualOtaRestartDue(grace + 500, 0, true));
  EXPECT_FALSE(NetworkPolicy::manualOtaRestartDue(grace + 500, 0, false));
  EXPECT_FALSE(NetworkPolicy::manualOtaRestartDue(fallback - 1, 0, false));
  EXPECT_TRUE(NetworkPolicy::manualOtaRestartDue(fallback, 0, false));
  EXPECT_TRUE(NetworkPolicy::manualOtaRestartDue(fallback, 0, true));
  // A loop sample captured before the arm must not look like a full wrap.
  EXPECT_FALSE(NetworkPolicy::manualOtaRestartDue(999, 1000, true));

  const uint32_t grace_armed = (uint32_t)(0 - grace);
  EXPECT_FALSE(NetworkPolicy::manualOtaRestartDue(
      grace_armed + (grace - 1), grace_armed, true));
  EXPECT_TRUE(NetworkPolicy::manualOtaRestartDue(
      grace_armed + grace, grace_armed, true));

  const uint32_t fallback_armed = (uint32_t)(0 - fallback);
  EXPECT_FALSE(NetworkPolicy::manualOtaRestartDue(
      fallback_armed + (fallback - 1), fallback_armed, false));
  EXPECT_TRUE(NetworkPolicy::manualOtaRestartDue(
      fallback_armed + fallback, fallback_armed, false));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
