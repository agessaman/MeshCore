#pragma once

#include "DisplayDriver.h"
#include <stdio.h>

namespace OtaDisplay {

enum class Phase { Idle, Preparing, Transferring, Restarting, Failed };
enum class Source { Manifest, Upload };
enum class Error { None, Bridge, Download, Upload, Disconnect };

struct Status {
  uint32_t attempt = 0;
  Source source = Source::Manifest;
  Phase phase = Phase::Idle;
  uint32_t bytes = 0;
  uint32_t total = 0;
  Error error = Error::None;

  void begin(Source origin) {
    ++attempt;
    source = origin;
    phase = Phase::Preparing;
    bytes = total = 0;
    error = Error::None;
  }

  bool active(Source origin) const {
    return source == origin && (phase == Phase::Preparing || phase == Phase::Transferring);
  }

  void progress(Source origin, uint32_t done, uint32_t size) {
    if (!active(origin)) return;
    phase = Phase::Transferring;
    bytes = done;
    total = size;
  }

  void finish(Source origin, Error reason = Error::None) {
    if (!active(origin)) return;
    error = reason;
    phase = reason == Error::None ? Phase::Restarting : Phase::Failed;
  }

  uint32_t percent() const {
    if (!total) return 0;
    return bytes >= total ? 100 : uint64_t(bytes) * 100 / total;
  }
};

struct Frame {
  uint32_t attempt = 0;
  Phase phase = Phase::Idle;
  uint32_t shownAt = 0;
  uint32_t percent = 0;
  bool known = false;

  bool matches(const Status& s) const {
    return phase == s.phase && attempt == s.attempt;
  }

  bool due(const Status& s, uint32_t now, bool eink, bool tft) const {
    if (s.phase == Phase::Idle) return false;
    if (attempt != s.attempt || phase == Phase::Idle) return true;
    if (s.phase != Phase::Transferring) return phase != s.phase;
    if (eink || now - shownAt < (tft ? 500u : 250u)) return false;
    return !matches(s) || !s.total || !known || percent != s.percent();
  }

  void shown(const Status& s, uint32_t now) {
    attempt = s.attempt;
    phase = s.phase;
    shownAt = now;
    percent = s.percent();
    known = s.total != 0;
  }

  bool expired(const Status& s, uint32_t now) const {
    return matches(s) && phase == Phase::Failed && now - shownAt >= 3000;
  }

  bool restartReady(const Status& s, uint32_t now, uint32_t started) const {
    return (s.source == Source::Manifest && now - started >= 2500) ||
           (matches(s) && phase == Phase::Restarting && now - shownAt >= 1200);
  }
};

inline const char* reason(Error error) {
  switch (error) {
    case Error::Bridge: return "MQTT busy";
    case Error::Download: return "Check update log";
    case Error::Upload: return "Upload error";
    case Error::Disconnect: return "Disconnected";
    default: return "";
  }
}

inline void render(DisplayDriver& d, const Status& s, uint32_t now) {
  if (!d.isOn()) d.turnOn();
  const int w = d.width(), h = d.height();
  const bool transfer = s.phase == Phase::Transferring && !d.isEink();
  const bool failed = s.phase == Phase::Failed;
  d.startFrame();
  d.setTextSize(1);
  d.setColor(UIColor::primary_txt);
  const char* title = failed ? "OTA failed" : "OTA update";
  const char* label = "Preparing update";
  char value[20];
  if (failed) label = reason(s.error);
  else if (s.phase == Phase::Restarting) label = "Restarting...";
  else if (transfer) {
    if (s.total) snprintf(value, sizeof(value), "%lu%%", (unsigned long)s.percent());
    else snprintf(value, sizeof(value), "%lu KB", (unsigned long)(s.bytes / 1024));
    label = value;
  } else if (d.isEink() && s.phase == Phase::Transferring) {
    label = "Update in progress";
  }

  if (d.getTextWidth(title) > w) title = failed ? "Failed" : "OTA";
  if (d.getTextWidth(label) > w) {
    if (failed) label = "";
    else if (s.phase == Phase::Restarting) label = "Restart";
    else if (!transfer) label = "Updating";
  }
  d.drawTextCentered(w / 2, (transfer ? h / 5 : h / 3) - 4, title);
  if (transfer && w >= 24 && h >= 32) {
    const int x = w / 12, y = h / 2 - 5, inner = w - 2 * x - 4;
    d.drawRect(x, y, inner + 4, 10);
    const int fill = s.total ? inner * s.percent() / 100 : inner / 4;
    const int offset = s.total ? 0 : ((now / 250) * 4) % (inner - fill + 1);
    if (fill) d.fillRect(x + 2 + offset, y + 2, fill, 6);
  }
  const bool large = transfer && h >= 56 && d.getTextWidth(label) * 2 + 4 <= w;
  if (large) d.setTextSize(2);
  const int y = (transfer ? h * 4 / 5 : h * 2 / 3) - (large ? 8 : 4);
  if (*label) d.drawTextCentered(w / 2, y, label);
  d.endFrame();
}

} // namespace OtaDisplay
