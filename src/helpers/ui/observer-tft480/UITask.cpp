#include "UITask.h"
#include "target.h"

void UITask::renderHome() {
  display.dashboard = true;
  tft480::frame(display.canvas, controls);
  if (controls.tab < 2) {
    tft480::graph(display.canvas, controls, history, esp_timer_get_time()/1000000, _node_prefs->node_name);
  }
  display.canvas.queue();
}

void UITask::onButtonClick() {
  if (display.isOn() && display.dashboard) controls.cycle();
  ObserverUITask::onButtonClick();
  invalidateFrame();
}

void UITask::pollInput(unsigned long now) {
  display.flush();
  if (dispatcher && (!history.size() || now - lastSample >= 15000)) {
    lastSample = now;
    totals.rxMs = dispatcher->getReceiveAirTime();
    totals.txMs = dispatcher->getTotalAirTime();
    totals.crc = radio_driver.crcErrors;
    history.sample(now, totals);
    if (display.dashboard && controls.tab < 2) invalidateFrame();
  }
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
