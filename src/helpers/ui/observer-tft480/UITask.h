#pragma once

#include <helpers/ui/ObserverUITask.h>
#include <helpers/ui/observer-dashboard/TouchTapDetector.h>
#include "Canvas.h"

class UITask : public ObserverUITask {
  tft480::Controls controls;
  TouchTapDetector taps;
  uint32_t lastPoll = 0;

  void renderHome() override;
  void pollInput(unsigned long now) override;
  void onButtonClick() override;
  uint32_t homeSignature(uint32_t signature) override { return signature; }

public:
  UITask(mesh::MainBoard* board, DisplayDriver* display) : ObserverUITask(board, display) {}
};
