#pragma once

#include "MQTTClientState.h"
#include <atomic>
#include <cstring>

// One outstanding request per broker. The CLI can only change Ready to Queued.
// The bridge task owns the clock and every SDK operation. A future monitor can
// request the same action after validating evidence for the current session.
class MQTTSlotRecovery {
 public:
  enum class State : uint8_t { Inactive, Offline, Busy, Quarantined, Cooldown, Ready, Queued, Closing, Closed };
  enum class Action { None, Wait, Disconnect, Reconnect };
  static constexpr uint32_t closeTimeoutMs = 5000;
  static constexpr uint32_t cooldownMs = 60000;

  // Returns the state before the request. Only Ready means newly accepted.
  State request() {
    State expected = State::Ready;
    state.compare_exchange_strong(expected, State::Queued);
    return expected;
  }

  // Work for an old session must not bounce its replacement.
  void cancel() { state.store(State::Busy); }

  static State availability(bool enabled, bool online, MqttClientState client, bool busy) {
    if (!enabled) return State::Inactive;
    if (client == MqttClientState::Quarantined) return State::Quarantined;
    if (!online) return State::Offline;
    if (busy || (client != MqttClientState::Connected && client != MqttClientState::Disconnected))
      return State::Busy;
    return State::Ready;
  }

  // Keep other manual requests queued until this slot gets its handshake turn.
  bool awaitingReconnect() const {
    const State current = state.load();
    return current == State::Closing || current == State::Closed;
  }

  // SDK callback, after the slot's disconnect bookkeeping. A late callback
  // after cancellation or timeout cannot schedule work for a new session.
  void disconnected() {
    State expected = State::Closing;
    state.compare_exchange_strong(expected, State::Closed);
  }

  // Bridge task only. Wait suppresses ordinary maintenance for this slot
  // while the transport closes, without sleeping or stopping other brokers.
  Action poll(State available, bool connected, bool handshakeAllowed, uint32_t now) {
    if (cooling && now - lastAttempt >= cooldownMs) cooling = false;
    const State current = state.load();
    if (available != State::Ready) {
      if (current != available) state.store(available);
      return Action::None;
    }
    if (current == State::Closing) {
      if (now - lastAttempt < closeTimeoutMs) return Action::Wait;
      state.store(State::Cooldown);
      return Action::None;
    }
    if (current == State::Closed) {
      if (!handshakeAllowed) return Action::Wait;
      state.store(State::Cooldown);
      // The caller sampled connected before this acquire. Recheck the session
      // in the executor after observing the callback's Closed transition.
      return Action::Reconnect;
    }
    if (current != State::Queued) {
      const State next = cooling ? State::Cooldown : State::Ready;
      if (current != next) state.store(next);
      return Action::None;
    }
    if (!handshakeAllowed) return Action::None;
    cooling = true;
    lastAttempt = now;
    state.store(connected ? State::Closing : State::Cooldown);
    return connected ? Action::Disconnect : Action::Reconnect;
  }

 private:
  std::atomic<State> state{State::Busy};
  bool cooling = false;
  uint32_t lastAttempt = 0;
};

inline int mqttRecoverySlot(const char* command, int count) {
  if (strncmp(command, "mqtt", 4) != 0 || command[4] < '1' || command[4] > '9' ||
      strcmp(command + 5, " recover") != 0) return -1;
  const int index = command[4] - '1';
  return index < count ? index : -1;
}

inline const char* mqttRecoveryReply(MQTTSlotRecovery::State state) {
  using State = MQTTSlotRecovery::State;
  switch (state) {
    case State::Ready: return "reconnect requested";
    case State::Closing:
    case State::Closed:
    case State::Queued: return "already queued";
    case State::Cooldown: return "rate limited";
    case State::Inactive: return "inactive";
    case State::Offline: return "link down";
    case State::Quarantined: return "quarantined";
    default: return "not ready";
  }
}
