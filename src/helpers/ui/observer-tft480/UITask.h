#pragma once

#include <helpers/ui/ObserverUITask.h>
#include <helpers/ui/observer-dashboard/TouchTapDetector.h>
#include "Status.h"
#include "Wire.h"
#include <Dispatcher.h>

class UITask : public ObserverUITask {
  tft480::Controls controls;
  TouchTapDetector taps;
  uint32_t lastPoll = 0;
  uint32_t lastSample = 0;
  mesh::Dispatcher* dispatcher = nullptr;
  tft480::History history;
  tft480::Totals totals;
  tft480::WireLog packets, visible;
  uint32_t lastWire = 0;
  uint32_t localBase = 0;
  const char* version = "";
  int (*neighborCount)() = nullptr;
  bool retry = false;
  void onOrientationChanged(uint8_t q) override;
  void onBegin() override;
  tft480::Status snapshot;
  uint32_t lastHealth = 0;
  tft480::Health health = tft480::Health::Healthy;
  bool blinkOn = true;
  void sampleHealth();
  void drawStatus(tft480::Canvas& canvas);

  void renderHome() override;
  void pollInput(unsigned long now) override;
  void onButtonClick() override;
  uint32_t homeSignature(uint32_t signature) override {
    return controls.tab == 3 ? signature ^ (millis()/2000) : signature;
  }

public:
  void loop() override;
  void attach(mesh::Dispatcher* source, const char* firmware, int (*count)()) {
    dispatcher = source;
    version = firmware;
    neighborCount = count;
  }
  void received(const void* key, uint8_t type, uint8_t hops, int8_t snr, int16_t rssi);
  void routed(const void* key, bool forwarded, bool duplicate) {
    packets.resolve(key, forwarded ? tft480::Action::Forward :
                         duplicate ? tft480::Action::Duplicate : tft480::Action::Received);
    if (forwarded) ++totals.fwd;
    else if (duplicate) ++totals.drop;
  }
  UITask(mesh::MainBoard* board, DisplayDriver* display) : ObserverUITask(board, display) {}
};
