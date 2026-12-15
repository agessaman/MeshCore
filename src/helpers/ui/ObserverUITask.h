#pragma once

#include <helpers/ui/BaseUITask.h>
#include "DisplayRotation.h"
#include <helpers/CommonCLI.h>

// Shared base for the observer UIs (ui/observer, ui/observer-dashboard): the
// upstream server screens plus the setup-portal screen, the network address,
// and the runtime `display.timeout` / `display.rotate` settings.
class ObserverUITask : public BaseUITask {
  int _prevBtnState;
  char _version_info[32];
  unsigned long _powering_off_at = 0;
  unsigned long _started_at = 0;
  bool _boot_screen_done = false;   // latched so a millis() rollover never re-shows it
  unsigned long _timeout_seen = 0;   // to notice a live `display.timeout` change
  DisplayRotation::State _rotation;

#ifdef DISPLAY_REDRAW_ON_CHANGE
  uint32_t _last_frame_signature = 0;
  bool _frame_valid = false;

  uint32_t getFrameSignature();
#endif

  void applyDisplayRotation();
  bool inBootScreen();

protected:
  NodePrefs* _node_prefs = NULL;
  const char* _role_label = "";
#ifdef WITH_MQTT_BRIDGE
  MQTTPrefs* _observer_prefs = NULL;
#endif

  ObserverUITask(mesh::MainBoard* board, DisplayDriver* display) : BaseUITask(board, display) { }

  unsigned long displayTimeoutMillis() const;
  void extendAutoOff() { _auto_off = millis() + displayTimeoutMillis(); }
  void wakeDisplay();

  // Forces the next refresh to repaint the whole frame.
  virtual void invalidateFrame();

  // Hooks for a subclass that replaces the home screen.
  // The display now reports its new logical width and height, including at boot.
  virtual void onOrientationChanged(uint8_t q) { }
  virtual void onBegin() { }
  virtual void renderHome();
  virtual void pollInput(unsigned long now) { }
  virtual void onButtonClick();
  // Called on a refresh tick that did not need a full repaint.
  virtual void onIdleRefresh() { }
#ifdef DISPLAY_REDRAW_ON_CHANGE
  // Folds the home screen's variable content into the frame signature.
  virtual uint32_t homeSignature(uint32_t signature);
#endif

  long renderCurrScreen() override;

public:
  void begin(NodePrefs* node_prefs, const char* build_date, const char* firmware_version, const char* role_lbl);

#ifdef WITH_MQTT_BRIDGE
  // Supplies `display.timeout` and `display.rotate`, read live so a config
  // change applies without a reboot. Call before begin().
  void setObserverPrefs(MQTTPrefs* prefs) { _observer_prefs = prefs; }
#endif

  void loop() override;
};
