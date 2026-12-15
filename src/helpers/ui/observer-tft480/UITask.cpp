#include "UITask.h"
#include "target.h"

void UITask::renderHome() {
  display.dashboard = true;
  tft480::frame(display.canvas, controls);
  display.canvas.queue();
}

void UITask::onButtonClick() {
  if (display.isOn() && display.dashboard) controls.cycle();
  ObserverUITask::onButtonClick();
  invalidateFrame();
}

void UITask::pollInput(unsigned long now) {
  display.flush();
  if (now - lastPoll < 30) return;
  lastPoll = now;
  int x = 0, y = 0;
  if (taps.update(now, display.sample(x, y))) {
    extendAutoOff();
    if (!display.isOn()) wakeDisplay();
    else if (display.dashboard) {
      auto result = controls.tap(x, y, true);
      if (result == tft480::Controls::Sleep) display.turnOff();
      if (result != tft480::Controls::Ignore) invalidateFrame();
    }
  }
  if (display.isOn()) {
    unsigned long timeout = displayTimeoutMillis();
    display.dim(controls.dim || (timeout && (int32_t)(_auto_off-now) < (int32_t)(timeout/4)));
  }
}
