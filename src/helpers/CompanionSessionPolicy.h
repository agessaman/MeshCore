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

  void release() { _owner = -1; }

  void refresh(bool connected, uint32_t generation, uint32_t now) {
    if (!connected || generation != _generation ||
        (_usb && uint32_t(now - _lastInbound) >= COMPANION_USB_IDLE_RELEASE_MS)) {
      release();
    }
  }

  void remove(int slot) {
    if (_owner == slot) release();
    _busy[slot] = {};
  }

  // The caller refreshes the current owner before submitting a complete frame.
  Decision receive(int slot, bool connected, uint32_t generation, bool usb, uint32_t now) {
    if (!connected) return Decision::Drop;
    if (_owner != -1 && _owner != slot) {
      auto& busy = _busy[slot];
      if (busy.sent && busy.generation == generation) return Decision::Drop;
      busy.sent = true;
      busy.generation = generation;
      return Decision::NotifyBusy;
    }
    _owner = slot;
    _generation = generation;
    _lastInbound = now;
    _usb = usb;
    return Decision::Accept;
  }

private:
  int _owner = -1;
  uint32_t _generation = 0;
  uint32_t _lastInbound = 0;
  bool _usb = false;
  struct {
    uint32_t generation;
    bool sent;
  } _busy[Capacity] = {};
};
