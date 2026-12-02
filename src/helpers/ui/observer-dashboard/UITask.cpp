#ifdef DISPLAY_CLASS   // only display builds use the observer UI

#include "UITask.h"
#include <Arduino.h>
#include <ctype.h>

#ifdef WITH_MQTT_BRIDGE
#include <WiFi.h>
#endif

#define ACTIVITY_REFRESH_MILLIS 5000

#ifdef DISPLAY_TOUCH_TOGGLE
#define TOUCH_POLL_MILLIS    50
#endif

// Wrap-safe deadline test: the signed difference stays correct across a millis() rollover.
static inline bool millisReached(unsigned long now, unsigned long deadline) {
  return (int32_t)((uint32_t)now - (uint32_t)deadline) >= 0;
}

void UITask::onBegin() {
  // "< Room Server >" -> "ROOM SERVER"
  const char* src = _role_label;
  size_t n = 0;
  for (; *src && n < sizeof(_role_upper) - 1; src++) {
    if (*src == '<' || *src == '>') continue;
    _role_upper[n++] = toupper((unsigned char)*src);
  }
  while (n > 0 && _role_upper[n - 1] == ' ') n--;
  _role_upper[n] = 0;
  char* start = _role_upper;
  while (*start == ' ') start++;
  memmove(_role_upper, start, strlen(start) + 1);

  ObserverDashboard::applyDarkPalette();   // retunes UIColor for this target only
#ifdef DISPLAY_TOUCH_TOGGLE
  _touch.begin();
#endif
}

void UITask::invalidateFrame() {
  ObserverUITask::invalidateFrame();
  _rows_valid = false;
}

long UITask::renderCurrScreen() {
  _rows_valid = false;   // renderHome() sets it again if the dashboard is drawn
  return ObserverUITask::renderCurrScreen();
}

bool UITask::buildDashboardContext(ObserverDashboard::Context* ctx) {
  if (_node_prefs == NULL) return false;
  ctx->node_name = _node_prefs->node_name;
  ctx->role_label = _role_upper;
  ctx->freq = _node_prefs->freq;
  ctx->sf = _node_prefs->sf;
  ctx->bw = _node_prefs->bw;
#ifdef WITH_MQTT_BRIDGE
  ctx->link_up = (WiFi.status() == WL_CONNECTED);
#else
  ctx->link_up = false;
#endif
  return true;
}

void UITask::renderHome() {
  ObserverDashboard::Context ctx;
  if (!buildDashboardContext(&ctx)) return;

  RadioActivitySnapshot snap;
  if (_activity) {
    _activity->snapshot(millis(), &snap);
  } else {
    memset(&snap, 0, sizeof(snap));
  }

  const ObserverDashboard::Layout& layout = ObserverDashboard::activeLayout();
  ObserverDashboard::drawFull(*_display, layout, ctx, snap);
  ObserverDashboard::allRowSignatures(layout, ctx, snap, _row_signatures);
  _rows_valid = true;
  _next_activity = millis() + ACTIVITY_REFRESH_MILLIS;
}

// Repaints just the analytics rows whose contents moved. No startFrame(), so
// the header, the radio strip and the rest of the panel are never cleared.
void UITask::updateActivityRows() {
  if (!_rows_valid || _activity == NULL) return;   // not showing the dashboard

  ObserverDashboard::Context ctx;
  if (!buildDashboardContext(&ctx)) return;

  RadioActivitySnapshot snap;
  _activity->snapshot(millis(), &snap);
  ObserverDashboard::drawChangedRows(*_display, ObserverDashboard::activeLayout(), ctx, snap,
                                     _row_signatures);
}

void UITask::onIdleRefresh() {
  if (millisReached(millis(), _next_activity)) {
    updateActivityRows();
    _next_activity = millis() + ACTIVITY_REFRESH_MILLIS;
  }
}

void UITask::toggleDisplay(const char* source) {
  if (_display->isOn()) {
    _display->turnOff();
  } else {
    _display->turnOn();
  }
#ifdef DISPLAY_TOUCH_DEBUG
  Serial.printf("Display: %s -> %s\n", source, _display->isOn() ? "on" : "off");
#else
  (void)source;
#endif
  invalidateFrame();   // wake draws one complete current frame
  extendAutoOff();
}

void UITask::onButtonClick() {
#ifdef DISPLAY_TOUCH_TOGGLE
  toggleDisplay("button");   // same action as tapping the panel
#else
  ObserverUITask::onButtonClick();
#endif
}

void UITask::pollInput(unsigned long now) {
#ifdef DISPLAY_TOUCH_TOGGLE
  if (millisReached(now, _next_touch)) {
    _next_touch = now + TOUCH_POLL_MILLIS;
    if (_touch.checkTap(now)) toggleDisplay("touch");
  }
#else
  (void)now;
#endif
}

#endif  // DISPLAY_CLASS
