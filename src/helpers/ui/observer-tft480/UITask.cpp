#include "UITask.h"
#include "target.h"
#include <WiFi.h>
#include <helpers/bridges/MQTTBridge.h>

void UITask::received(const void* key, uint8_t type, uint8_t hops, int8_t snr, int16_t rssi) {
  ++totals.rx;
  history.received(type);
  uint32_t seconds = esp_timer_get_time()/1000000;
  packets.push({key, localBase + seconds, localBase != 0, type, hops, snr, rssi, tft480::Action::Received});
}

void UITask::onBegin() { display.running = true; }

void UITask::onOrientationChanged(uint8_t q) {
  controls.pressedKey = -1;
  controls.inspectX = -1;
  retry = false;
  display.canvas.orient(tft480::Metrics::forRotation(q));
}

void UITask::loop() {
  uint32_t started = micros();
  display.releaseBus();
  ObserverUITask::loop();
  display.service(started);
#ifdef TFT480_UI_DEBUG
  display.canvas.report(micros()-started);
#endif
}

void UITask::renderHome() {
  display.dashboard = true;
  if (display.canvas.busy()) {
    retry = true;
    return;
  }
  retry = false;
  auto& canvas = display.canvas.start(controls.tab);
  if (!lastHealth) sampleHealth();
  blinkOn = millis()/500 % 2 == 0;
  tft480::frame(canvas, controls, health, blinkOn);
  if (controls.tab < 2) {
    tft480::graph(canvas, controls, history, esp_timer_get_time()/1000000, _node_prefs->node_name);
  }
  if (controls.tab == 2) {
    if (!controls.hold) {
      visible = packets;
      packets.dirty = false;
    }
    lastWire = millis();
    tft480::wire(canvas, visible, controls.filter, controls.hold);
  }
  if (controls.tab == 3) drawStatus(canvas);
}

void UITask::sampleHealth() {
  lastHealth = millis();
  auto& s = snapshot;
  s.fault = radio_driver.hasReceiveFault() || (dispatcher->getErrFlags() &
            (ERR_EVENT_CAD_TIMEOUT | ERR_EVENT_STARTRX_TIMEOUT | ERR_EVENT_RADIO_WATCHDOG));
  s.wifi = WiFi.status() == WL_CONNECTED;
  s.rssi = WiFi.RSSI();
  s.synced = MQTTBridge::displayNtpSynced();
  static_assert(RUNTIME_MQTT_SLOTS <= 6, "Status fits six brokers");
  for (int i = 0; i < RUNTIME_MQTT_SLOTS && _observer_prefs; ++i) {
    s.slots[i] = {};
    const char* preset = _observer_prefs->mqtt_slot_preset[i];
    if (!*preset || !strcmp(preset, MQTT_PRESET_NONE)) continue;
    auto& slot = s.slots[i];
    slot.name = !strcmp(preset, MQTT_PRESET_CUSTOM) ? _observer_prefs->mqtt_slot_host[i] : preset;
    uint32_t start = 0;
    slot.state = MQTTBridge::displaySlotState(i, slot.published, start);
    slot.outageKnown = start != 0;
    slot.outageSeconds = uint32_t(millis()-start)/1000;
  }
  health = tft480::health(s);
}

void UITask::drawStatus(tft480::Canvas& canvas) {
  auto s = snapshot;
  s.floor = radio_driver.getNoiseFloor();
  s.freq = _node_prefs->freq;
  s.bw = _node_prefs->bw;
  s.sf = _node_prefs->sf;
  String ssid = WiFi.SSID(), ip = WiFi.localIP().toString();
  s.ssid = ssid.c_str();
  s.ip = ip.c_str();
  s.heapKB = ESP.getFreeHeap()/1024;
  s.psramKB = ESP.getFreePsram()/1024;
  s.neighbors = neighborCount();
  s.version = version;
  s.seconds = esp_timer_get_time()/1000000;
  tft480::status(canvas, s);
}

void UITask::onButtonClick() {
  if (!display.isOn()) controls.show(tft480::Controls::Bright, millis());
  else if (display.dashboard) controls.cycle();
  ObserverUITask::onButtonClick();
  invalidateFrame();
}

void UITask::pollInput(unsigned long now) {
  if (display.isOn() && display.dashboard && now-lastHealth >= 1000) {
    auto previous = health;
    sampleHealth();
    if (controls.tab == 3 || previous != health) invalidateFrame();
  }
  bool phase = now/500 % 2 == 0;
  if (display.isOn() && display.dashboard && phase != blinkOn &&
      health == tft480::Health::Fault && display.canvas.showBlink(controls.tab, phase))
    blinkOn = phase;
  if (retry && display.dashboard && !display.canvas.busy()) invalidateFrame();
  if (dispatcher && (!history.size() || now - lastSample >= 15000)) {
    lastSample = now;
    uint32_t epoch = rtc_clock.getCurrentTime();
    if (epoch >= 1704067200 && _observer_prefs) {
      localBase = MQTTBridge::displayLocalTime(_observer_prefs->timezone_string, epoch)
                  - esp_timer_get_time()/1000000;
    }
    totals.rxMs = dispatcher->getReceiveAirTime();
    totals.txMs = dispatcher->getTotalAirTime();
    totals.crc = radio_driver.getCrcErrors();
    history.sample(now, totals);
    if (display.dashboard && controls.tab < 2) invalidateFrame();
  }
  if (display.isOn() && display.dashboard && controls.tab == 2 && !controls.hold &&
      packets.dirty && now - lastWire >= 500 && !display.canvas.busy()) invalidateFrame();
  if (now - lastPoll < 30 || !display.releaseBus()) return;
  lastPoll = now;
  int x = 0, y = 0;
  using Controls = tft480::Controls;
  bool down = display.sample(x, y);
  if (taps.update(now, down)) {
    extendAutoOff();
    if (!display.isOn() || display.dashboard) {
      auto result = controls.tap(x, y, display.isOn(), display.canvas.metrics, now);
      if (result == tft480::Controls::Wake) wakeDisplay();
      if (result != tft480::Controls::Ignore) invalidateFrame();
    }
  }
  // Debounce release too, so brief touch noise cannot end an inspection.
  if (controls.inspectX >= 0 && (!display.isOn() || !display.dashboard || !taps.isTouched() || down)) {
    if (controls.drag(down && display.isOn() && display.dashboard, x, display.canvas.metrics))
      invalidateFrame();
  }
  if (display.isOn() && display.dashboard &&
      controls.held(now, down, x, y, display.canvas.metrics)) {
    extendAutoOff();
    invalidateFrame();
  }
  if (controls.hint && now-controls.hintAt >= 900) {
    if (controls.hint == Controls::Sleep) display.turnOff();
    controls.hint = Controls::None;
    invalidateFrame();
  }
  if (display.isOn()) {
    unsigned long timeout = displayTimeoutMillis();
    display.dim(controls.dim || (timeout && (int32_t)(_auto_off-now) < (int32_t)(timeout/4)));
  }
}
