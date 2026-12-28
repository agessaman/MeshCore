#pragma once

#include <helpers/ui/PredictiveEditor.h>

namespace mishmesh {

// PredictiveEditor for text that may already hold emoji or accents from the
// on-screen keypad: the cursor and delete never split a UTF-8 character.
class T9Field : public PredictiveEditor {
public:
  void load(const char* text, uint16_t len, uint16_t cursor) {
    clear();
    if (len > _limit) len = _limit;
    memcpy(_text, text, len);
    _text[len] = 0;
    _len = len;
    _cursor = cursor < len ? cursor : len;
    updateCase();
  }

  void backspace() {
    if (hasWord()) { PredictiveEditor::backspace(); return; }
    bool more;
    do {
      more = _cursor > 0 && isContinuation(_text[_cursor - 1]);
      TextEditor::backspace();
    } while (more);
  }

  void moveCursor(int direction) {
    do {
      PredictiveEditor::moveCursor(direction);
    } while (isContinuation(_text[_cursor]));
  }

  void setCursor(uint16_t at) {
    while (_cursor > at) moveCursor(-1);
    while (_cursor < at) moveCursor(1);
  }

private:
  static bool isContinuation(char c) { return ((uint8_t)c & 0xC0) == 0x80; }
};

}  // namespace mishmesh
