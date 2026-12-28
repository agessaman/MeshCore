#pragma once

#include "MultiTap.h"

// Single-message text buffer driven by phone keypad keys. ASCII only.
class TextEditor {
public:
  static constexpr uint16_t CAPACITY = 160;
  enum class Case : uint8_t { Lower, Once, Upper };

  void setLimit(uint16_t limit) { _limit = limit < CAPACITY ? limit : CAPACITY; }

  void clear() {
    _len = _cursor = 0;
    _text[0] = 0;
    _tap.reset();
    _after_space = false;
    updateCase();
  }

  // 'key' is '0'-'9', '*' or '#'. Returns false if the text is full.
  bool press(char key, uint32_t now) {
    if (key == '#') {
      _tap.reset();
      _case = _case == Case::Lower ? Case::Once : _case == Case::Once ? Case::Upper : Case::Lower;
      return true;
    }
    if (key == '0' && _prose) return pressSpace(now);
    _after_space = false;
    return apply(_tap.press(key, now));
  }

  void release(uint32_t now) { _tap.release(now); }

  // Call regularly, to turn a held key into its digit.
  void poll(uint32_t now) {
    const MultiTap::Edit edit = _tap.poll(now);
    if (!edit.c) return;
    if (_made_period) _text[_cursor - 2] = ' ';  // that second space was a held zero
    _after_space = _made_period = false;
    apply(edit);
  }

  void backspace() {
    _tap.reset();
    _after_space = false;
    if (_cursor == 0) return;
    memmove(&_text[_cursor - 1], &_text[_cursor], _len - _cursor + 1);
    _cursor--;
    _len--;
    updateCase();
  }

  void moveCursor(int direction) {
    _tap.reset();
    _after_space = false;
    if (direction < 0 && _cursor > 0) _cursor--;
    if (direction > 0 && _cursor < _len) _cursor++;
    updateCase();
  }

  const char* text() const { return _text; }
  uint16_t length() const { return _len; }
  uint16_t cursor() const { return _cursor; }
  uint16_t remaining() const { return _limit > _len ? _limit - _len : 0; }
  Case letterCase() const { return _case; }
  bool isCycling(uint32_t now) const { return _tap.isCycling(now); }

  // End of the display line starting at 'start': breaks after a space where it can.
  static uint16_t lineEnd(const char* text, uint16_t len, uint16_t start, uint16_t columns) {
    if (len - start <= columns) return len;
    for (uint16_t end = start + columns; end > start; end--) {
      if (text[end - 1] == ' ') return end;
    }
    return start + columns;
  }

protected:
  // Two spaces in a row after a word become a period and a space.
  bool pressSpace(uint32_t now) {
    const bool period = _after_space && _cursor > 1 && !strchr(" .,?!:;-/", _text[_cursor - 2]);
    _tap.reset();
    _after_space = _made_period = false;
    const MultiTap::Edit space = _tap.press('0', now);
    if (!apply(space)) return false;
    if (period) _text[_cursor - 2] = '.';
    _made_period = period;
    _after_space = !period;
    updateCase();
    return true;
  }

  bool apply(MultiTap::Edit edit) {
    if (!edit.c) return true;
    if (!edit.replace) {
      if (_len >= _limit) {
        _tap.reset();
        return false;
      }
      memmove(&_text[_cursor + 1], &_text[_cursor], _len - _cursor + 1);
      _cursor++;
      _len++;
      _upper = _case != Case::Lower;
    }
    _text[_cursor - 1] = _upper && edit.c >= 'a' && edit.c <= 'z' ? edit.c - 'a' + 'A' : edit.c;
    updateCase();
    return true;
  }

  // Capitalizes the first letter of a sentence; caps lock is left alone.
  void updateCase() {
    if (_case == Case::Upper) return;
    _case = _prose && isSentenceStart(_cursor) ? Case::Once : Case::Lower;
  }

  bool isSentenceStart(uint16_t at) const {
    uint16_t i = at;
    while (i > 0 && _text[i - 1] == ' ') i--;
    return i == 0 || (i < at && strchr(".!?", _text[i - 1]));
  }

  char _text[CAPACITY + 1] = {0};
  uint16_t _len = 0, _cursor = 0, _limit = CAPACITY;
  MultiTap _tap;
  Case _case = Case::Once;
  bool _prose = true;   // capitalize sentences
  bool _after_space = false;  // the last key typed a space
  bool _made_period = false;  // the last space turned the one before into a period
  bool _upper = false;  // case of the letter being cycled
};
