#pragma once

#include "helpers/BaseSerialInterface.h"

struct FakeCompanionInterface : BaseSerialInterface {
  bool enabled = false;
  bool connected = true;
  bool busy = false;
  bool replace = false;
  uint32_t generation = 0;
  int rejections = 0;
  int writes = 0;
  uint8_t incoming = 0;

  void enable() override { enabled = true; }
  void disable() override { enabled = false; }
  bool isEnabled() const override { return enabled; }
  bool isConnected() const override { return connected; }
  bool isWriteBusy() const override { return busy; }
  uint32_t connectionGeneration() const override { return generation; }
  void onSessionBusy() override { ++rejections; }
  size_t writeFrame(const uint8_t*, size_t len) override {
    ++writes;
    return connected ? len : 0;
  }
  size_t checkRecvFrame(uint8_t* dest) override {
    if (replace) {
      ++generation;
      replace = false;
    }
    if (!incoming) return 0;
    *dest = incoming;
    incoming = 0;
    return 1;
  }
};
