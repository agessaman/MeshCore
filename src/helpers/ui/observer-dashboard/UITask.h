#pragma once

#include <helpers/ui/ObserverUITask.h>
#include <helpers/RadioActivityWindow.h>
#include "ObserverDashboard.h"

#ifndef DISPLAY_REDRAW_ON_CHANGE
  #error "ui/observer-dashboard needs DISPLAY_REDRAW_ON_CHANGE: without it every frame clears the whole screen"
#endif

#ifdef DISPLAY_TOUCH_TOGGLE
  #include "CHSC6XTouch.h"
#endif

// Observer UI for colour TFT panels: replaces the home screen with the radio
// activity dashboard, repainting only the rows whose contents changed.
class UITask : public ObserverUITask {
  RadioActivityWindow* _activity = NULL;
  unsigned long _next_activity = 0;
  uint32_t _row_signatures[ObserverDashboard::ROW_COUNT] = {0};
  bool _rows_valid = false;   // true only while the dashboard is the drawn screen
  char _role_upper[16];

#ifdef DISPLAY_TOUCH_TOGGLE
  CHSC6XTouch _touch;
  unsigned long _next_touch = 0;
#endif

  bool buildDashboardContext(ObserverDashboard::Context* ctx);
  void updateActivityRows();
  void toggleDisplay(const char* source);

protected:
  void invalidateFrame() override;
  void onBegin() override;
  void renderHome() override;
  void pollInput(unsigned long now) override;
  void onButtonClick() override;
  void onIdleRefresh() override;
  uint32_t homeSignature(uint32_t signature) override { return signature; }
  long renderCurrScreen() override;

public:
  UITask(mesh::MainBoard* board, DisplayDriver* display) : ObserverUITask(board, display) { }

  void setActivityWindow(RadioActivityWindow* activity) { _activity = activity; }
};
