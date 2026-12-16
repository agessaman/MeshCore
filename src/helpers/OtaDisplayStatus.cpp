#include "ui/OtaDisplayStatus.h"

#if OTA_DISPLAY_FEEDBACK
#include <Arduino.h>

namespace OtaDisplay {
namespace {
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
Status status;
Frame frame;
DisplayDriver* panel = nullptr;
void (*wakePanel)() = nullptr;

struct Guard {
  Guard() { portENTER_CRITICAL(&mux); }
  ~Guard() { portEXIT_CRITICAL(&mux); }
};

void logPhase(Phase phase) {
  static const char* const names[] = {"Idle", "Preparing", "Transferring", "Restarting", "Failed"};
  Serial.printf("OTA display: %s\n", names[static_cast<unsigned>(phase)]);
}
} // namespace

void attach(DisplayDriver* display, void (*wake)()) {
  Guard lock;
  panel = display;
  wakePanel = wake;
}

void begin(Source source) {
  {
    Guard lock;
    if (!panel) return;
    status.begin(source);
  }
  logPhase(Phase::Preparing);
}

void progress(Source source, uint32_t bytes, uint32_t total) {
  bool changed;
  {
    Guard lock;
    if (!status.active(source)) return;
    changed = status.phase != Phase::Transferring;
    status.progress(source, bytes, total);
  }
  if (changed) logPhase(Phase::Transferring);
}

void finish(Source source, Error error) {
  Phase phase;
  {
    Guard lock;
    if (!status.active(source)) return;
    status.finish(source, error);
    phase = status.phase;
  }
  logPhase(phase);
}

void cancel(Source source) {
  {
    Guard lock;
    if (!status.active(source)) return;
    status.phase = Phase::Idle;
  }
  logPhase(Phase::Idle);
}

bool busy() {
  Guard lock;
  return status.phase != Phase::Idle;
}

// Only loopTask touches the driver, including during the blocking manifest wait.
void pump() {
  Status current;
  const uint32_t now = millis();
  {
    Guard lock;
    if (status.phase == Phase::Idle) return;
    current = status;
  }

#if defined(PIN_TFT_CS) || defined(DISPLAY_REDRAW_ON_CHANGE)
  constexpr bool tft = true;
#else
  constexpr bool tft = false;
#endif
  if (!panel->isOn() || frame.due(current, now, panel->isEink(), tft)) {
    if (wakePanel) wakePanel();
    render(*panel, current, now);
    const uint32_t shown = millis();
    Guard lock;
    frame.shown(current, shown);
  }
}

// Only the normal UI tick can consume dismissal and restore its sleep deadline.
Result service() {
  {
    Guard lock;
    if (status.phase == Phase::Idle && frame.phase == Phase::Idle) return Result::Idle;
  }
  pump();
  bool expired;
  {
    Guard lock;
    expired = frame.expired(status, millis());
    if (!expired && status.phase != Phase::Idle) return Result::Showing;
    status.phase = Phase::Idle;
    frame.phase = Phase::Idle;
  }
  if (expired) logPhase(Phase::Idle);
  return Result::Dismissed;
}

bool restartReady(Source source, uint32_t started) {
  Guard lock;
  return !panel || status.source != source || status.phase != Phase::Restarting ||
         frame.restartReady(status, millis(), started);
}
} // namespace OtaDisplay
#endif
