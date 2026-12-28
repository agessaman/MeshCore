#pragma once

#include <stdint.h>
#include <string.h>

// Phone-style multi-tap: repeated presses cycle through a key's characters, and
// holding a key types its digit. Holds no text; it only says what to insert.
class MultiTap {
public:
  struct Edit {
    char c;        // 0 = nothing to do
    bool replace;  // c takes the place of the last character inserted
  };

  static constexpr uint32_t CYCLE_MILLIS = 800;
  static constexpr uint32_t HOLD_MILLIS = 700;

  // 'key' is '0'-'9' or '*'.
  Edit press(char key, uint32_t now) {
    const char* chars = charsFor(key);
    if (!chars) return {0, false};
    const bool cycle = key == _key && now - _tapped_at < CYCLE_MILLIS;
    _index = cycle ? (_index + 1) % strlen(chars) : 0;
    _key = key;
    _held = true;
    _tapped_at = now;
    return {chars[_index], cycle};
  }

  void release(uint32_t now) {
    if (_held) _tapped_at = now;
    _held = false;
  }

  // Call regularly while a key may be down.
  Edit poll(uint32_t now) {
    if (!_held || now - _tapped_at < HOLD_MILLIS) return {0, false};
    const char digit = _key;
    reset();
    return {digit, true};
  }

  // Ends the cycle: call when the cursor moves or the text changes some other way.
  void reset() {
    _key = 0;
    _held = false;
  }

  bool isCycling(uint32_t now) const { return _key && (_held || now - _tapped_at < CYCLE_MILLIS); }

  static const char* charsFor(char key) {
    static const char* const DIGITS[] = {" 0",    ".,?!'-:;/@()_<>1", "abc2", "def3",  "ghi4",
                                         "jkl5", "mno6",          "pqrs7", "tuv8", "wxyz9"};
    if (key >= '0' && key <= '9') return DIGITS[key - '0'];
    if (key == '*') return "*+#";
    return nullptr;
  }

private:
  char _key = 0;
  uint8_t _index = 0;
  bool _held = false;
  uint32_t _tapped_at = 0;
};
