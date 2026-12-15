#pragma once

#include <helpers/ui/ObserverUITask.h>
#include <helpers/ui/observer-dashboard/TouchTapDetector.h>
#include "Graph.h"
#include <Dispatcher.h>

class UITask : public ObserverUITask {
  tft480::Controls controls;
  TouchTapDetector taps;
  uint32_t lastPoll = 0;
  uint32_t lastSample = 0;
  mesh::Dispatcher* dispatcher = nullptr;
  tft480::History history;
  tft480::Totals totals;

  void renderHome() override;
  void pollInput(unsigned long now) override;
  void onButtonClick() override;
  uint32_t homeSignature(uint32_t signature) override { return signature; }

public:
  void attach(mesh::Dispatcher* source) { dispatcher = source; }
  void received() { ++totals.rx; }
  void routed(bool forwarded, bool duplicate) {
    if (forwarded) ++totals.fwd;
    else if (duplicate) ++totals.drop;
  }
  UITask(mesh::MainBoard* board, DisplayDriver* display) : ObserverUITask(board, display) {}
};
