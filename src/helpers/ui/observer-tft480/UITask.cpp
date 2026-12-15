#include "UITask.h"
#include "WireInspector.h"
#include "target.h"
#include <WiFi.h>
#include <new>
#include <helpers/bridges/MQTTBridge.h>

void UITask::received(const mesh::Packet& packet, int16_t rssi) {
  ++totals.rx;
  history.received(packet.getPayloadType());
  uint32_t seconds = esp_timer_get_time()/1000000;
  monitor.receive(packet, localBase + seconds, localBase != 0, rssi);
}

void UITask::onBegin() {
  display.running = true;
  // Preserve normal monitoring even if there is no room for packet bytes.
  if (monitor.archive) return;
  void* storage = ps_malloc(sizeof(tft480::WireArchive));
  if (storage) monitor.archive = new (storage) tft480::WireArchive{};
  else Serial.println("TFT480: no PSRAM for Wire Inspector");
}

void UITask::onOrientationChanged(uint8_t q) {
  controls.pressedKey = -1;
  controls.inspectX = -1;
  monitor.cancel();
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
  auto& canvas = display.canvas.start(controls.screen());
  if (!lastHealth) sampleHealth();
  blinkOn = millis()/500 % 2 == 0;
  tft480::frame(canvas, controls, health, blinkOn);
  if (controls.tab < 2) {
    tft480::graph(canvas, controls, history, esp_timer_get_time()/1000000, _node_prefs->node_name);
  }
  if (controls.inspecting()) {
    tft480::wireInspector(canvas, controls, monitor);
  } else if (controls.tab == 2) {
    monitor.refresh(controls);
    lastWire = millis();
    tft480::wire(canvas, monitor.visible, controls.filter, controls.hold, monitor.highlight);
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
  monitor.cancel();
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
      health == tft480::Health::Fault && display.canvas.showBlink(controls.screen(), phase))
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
  if (display.isOn() && display.dashboard && controls.tab == 2 && monitor.followsLive(controls) &&
      monitor.live.dirty && now - lastWire >= 500 && !display.canvas.busy()) invalidateFrame();
  if (now - lastPoll < 30 || !display.releaseBus()) return;
  lastPoll = now;
  int x = 0, y = 0;
  using Controls = tft480::Controls;
  bool down = display.sample(x, y);
  bool tap = taps.update(now, down);
  const auto& m = display.canvas.metrics;
  bool active = display.isOn() && display.dashboard && controls.hint != Controls::Sleep;
  if (!active) {
    monitor.cancel();
    controls.pressedKey = -1;
  } else if (monitor.touch(controls, m, x, y, down, tap, taps.isTouchedOrReleasing(now),
                           !retry && !display.canvas.busy())) {
    extendAutoOff();
    invalidateFrame();
  }
  if (tap) {
    extendAutoOff();
    // Once a row owns a gesture, sliding to a header or key cancels the
    // selection without triggering that control.
    if (!display.isOn() || (display.dashboard && !monitor.ownsTouch())) {
      auto result = controls.tap(x, y, display.isOn(), m, now);
      if (result == Controls::Wake) wakeDisplay();
      if (result != Controls::Ignore) invalidateFrame();
    }
  }
  // Debounce release too, so brief touch noise cannot end an inspection.
  if (controls.inspectX >= 0 && (!display.isOn() || !display.dashboard || !taps.isTouched() || down)) {
    if (controls.drag(down && display.isOn() && display.dashboard, x, display.canvas.metrics))
      invalidateFrame();
  }
  if (active && down && controls.held(now, true, x, y, m)) {
    extendAutoOff();
    invalidateFrame();
  } else if (active && !taps.isTouched() && controls.releaseKey()) {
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
