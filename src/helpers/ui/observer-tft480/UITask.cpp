#include "UITask.h"
#include "target.h"
#include <helpers/bridges/MQTTBridge.h>

void UITask::received(const void* key, uint8_t type, uint8_t hops, int8_t snr, int16_t rssi) {
  ++totals.rx;
  uint32_t seconds = esp_timer_get_time()/1000000;
  packets.push({key, localBase + seconds, localBase != 0, type, hops, snr, rssi, tft480::Action::Received});
}

void UITask::renderHome() {
  display.dashboard = true;
  tft480::frame(display.canvas, controls);
  if (controls.tab < 2) {
    tft480::graph(display.canvas, controls, history, esp_timer_get_time()/1000000, _node_prefs->node_name);
  }
  if (controls.tab == 2) {
    if (!controls.hold) {
      visible = packets;
      packets.dirty = false;
    }
    lastWire = millis();
    tft480::wire(display.canvas, visible);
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
    uint32_t epoch = rtc_clock.getCurrentTime();
    if (epoch >= 1704067200 && _observer_prefs) {
      localBase = MQTTBridge::displayLocalTime(_observer_prefs->timezone_string, epoch)
                  - esp_timer_get_time()/1000000;
    }
    totals.rxMs = dispatcher->getReceiveAirTime();
    totals.txMs = dispatcher->getTotalAirTime();
    totals.crc = radio_driver.crcErrors;
    history.sample(now, totals);
    if (display.dashboard && controls.tab < 2) invalidateFrame();
  }
  if (display.isOn() && display.dashboard && controls.tab == 2 && !controls.hold &&
      packets.dirty && now - lastWire >= 500 && !display.canvas.busy()) invalidateFrame();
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
