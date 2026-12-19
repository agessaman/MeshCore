#pragma once

#include <stdint.h>

#ifndef COMPANION_USB_IDLE_RELEASE_MS
  #define COMPANION_USB_IDLE_RELEASE_MS 120000
#endif

template <int Capacity>
class CompanionSessionPolicy {
public:
  enum class Decision { Accept, Drop, NotifyBusy };

  int owner() const { return _owner; }

  uint32_t sessionGeneration() const { return _sessionGeneration; }

  void release() {
    if (_owner < 0) return;
    _owner = -1;
    ++_sessionGeneration;
  }

  void refresh(bool connected, uint32_t generation, uint32_t now) {
    if (!connected || generation != _generation ||
        (_idleRelease && uint32_t(now - _lastInbound) >= COMPANION_USB_IDLE_RELEASE_MS)) {
      release();
    }
  }

  void remove(int slot) {
    if (_owner == slot) release();
    _busy[slot] = {};
  }

  // Connected peers can be refused before they submit their first frame.
  Decision receive(int slot, bool connected, uint32_t generation, bool idleRelease, uint32_t now, bool hasFrame = true) {
    if (!connected) return Decision::Drop;
    if (_owner != -1 && _owner != slot) {
      auto& busy = _busy[slot];
      if (busy.sent && busy.generation == generation) return Decision::Drop;
      busy.sent = true;
      busy.generation = generation;
      return Decision::NotifyBusy;
    }
    if (!hasFrame) return Decision::Drop;
    _owner = slot;
    _generation = generation;
    _lastInbound = now;
    _idleRelease = idleRelease;
    return Decision::Accept;
  }

private:
  int _owner = -1;
  uint32_t _sessionGeneration = 0;
  uint32_t _generation = 0;
  uint32_t _lastInbound = 0;
  bool _idleRelease = false;
  struct {
    uint32_t generation;
    bool sent;
  } _busy[Capacity] = {};
};
