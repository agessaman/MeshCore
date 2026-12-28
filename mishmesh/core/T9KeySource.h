#pragma once

#include <Arduino.h>
#include <helpers/ui/TCA8418Keypad.h>
#include <mishmesh/core/InputSource.h>

namespace mishmesh {

// Phone keypad (3 columns: 123/456/789/unused/*0#) plus a separate active-low
// delete button. Reports characters in InputReport::ch; '\b' is delete.
class T9KeySource : public InputSource {
  static const uint32_t REPEAT_DELAY_MS = 350;
  static const uint32_t REPEAT_INTERVAL_MS = 90;
  static const uint32_t DEBOUNCE_MS = 25;
  TCA8418Keypad _keypad;
  int8_t _delPin;
  char _held = 0;              // key whose release is still due
  uint8_t _generation = 0;
  bool _delRaw = false, _delDown = false;
  uint32_t _delSince = 0, _delNext = 0;
public:
  T9KeySource(int8_t intPin, int8_t resetPin, int8_t delPin) : _keypad(5, 3, intPin, resetPin), _delPin(delPin) {}

  void begin(TwoWire& wire) {
    if (_delPin >= 0) pinMode(_delPin, INPUT_PULLUP);
    _keypad.begin(wire);
    _generation = _keypad.generation();
  }

  bool poll(InputReport& out) override {
    static const char KEYS[5][4] = {"123", "456", "789", "", "*0#"};
    TCA8418Keypad::Event e;
    while (_keypad.poll(e)) {
      const char key = e.row == 3 ? 0 : KEYS[e.row][e.col];
      if (!key) continue;
      if (!e.pressed && key != _held) continue;   // an earlier key let go under a newer one
      _held = e.pressed ? key : 0;
      out.ch = key;
      out.released = !e.pressed;
      return true;
    }
    if (_generation != _keypad.generation()) {    // the chip restarted: that release is lost
      _generation = _keypad.generation();
      if (_held) {
        out.ch = _held;
        out.released = true;
        _held = 0;
        return true;
      }
    }
    return pollDelete(out);
  }

private:
  bool pollDelete(InputReport& out) {
    if (_delPin < 0) return false;
    const uint32_t now = millis();
    const bool raw = digitalRead(_delPin) == LOW;
    if (raw != _delRaw) { _delRaw = raw; _delSince = now; }
    if (_delRaw != _delDown && now - _delSince >= DEBOUNCE_MS) {
      _delDown = _delRaw;
      _delNext = now + REPEAT_DELAY_MS;
      if (_delDown) { out.ch = '\b'; return true; }
    }
    if (!_delDown || (int32_t)(now - _delNext) < 0) return false;
    _delNext = now + REPEAT_INTERVAL_MS;
    out.ch = '\b';
    out.repeat = true;
    return true;
  }
};

}  // namespace mishmesh
