#pragma once

#include "T9Dictionary.h"
#include "TextEditor.h"

// TextEditor with one key press per letter. A space, punctuation or finish() takes
// the highlighted word, completing it if need be. Where no word fits, the rest of it is
// typed by multi-tap. '*' tries the next word, '#' changes
// case, and holding '#' switches between prediction and multi-tap.
class PredictiveEditor : public TextEditor {
public:
  // For names, passwords and the like: plain multi-tap, no capitals added, nothing learned.
  void setProse(bool prose) {
    if (_prose) _prose_predict = _predict;
    _prose = prose;
    _predict = prose && _prose_predict;
  }
  bool isPredicting() const { return _predict && !_spelling; }
  bool hasWord() const { return _num_keys > 0; }
  const T9Dictionary::Matches& matches() const { return _matches; }
  uint8_t choice() const { return _choice; }
  uint16_t wordStart() const { return _start; }
  Case letterCase() const { return hasWord() ? _word_case : _case; }

  void clear() {
    _spelling = false;
    endWord();
    TextEditor::clear();
  }

  __attribute__((noinline)) bool press(char key, uint32_t now) {
    _held_key = key;
    _held_at = now;
    if (!_predict) {
      if (key == '0' || key == '1') learnWord();
      return TextEditor::press(key, now);
    }
    if (_spelling) {
      if (key == '0' || key == '1') learnWord();
      if (key < '2' && key != '#') _spelling = false;
      return TextEditor::press(key, now);
    }
    if (key >= '2' && key <= '9') {
      if (addKey(key, now)) return true;
      _held_key = 0;
      return false;
    }
    if (hasWord() && key == '*') {
      // When only longer words fit, the first press completes the highlighted one.
      return choose(isUnfinished() ? 0 : 1);
    }
    if (hasWord() && key == '#') {
      _held_case = _word_case;
      _word_case = _word_case == Case::Lower ? Case::Once : _word_case == Case::Once ? Case::Upper : Case::Lower;
      _case = _word_case == Case::Upper ? Case::Upper : Case::Lower;
      return showWord();
    }
    completeWord();
    endWord();
    if (key == '0') _tap.reset();  // two quick spaces are not a zero
    return TextEditor::press(key, now);
  }

  void release(uint32_t now) {
    _held_key = 0;
    TextEditor::release(now);
  }

  __attribute__((noinline)) void poll(uint32_t now) {
    if (_held_key && now - _held_at >= MultiTap::HOLD_MILLIS) {
      const char key = _held_key;
      _held_key = 0;
      if (key == '#') {
        toggleMode();
        return;
      }
      if (_predict && key >= '2' && key <= '9' && hasWord()) {
        if (!replaceWord(_before_key, _before_len)) return;
        endWord();
        insertText(&key, 1);
        updateCase();
        return;
      }
      if (key >= '2') _spelling = false;
    }
    TextEditor::poll(now);
  }

  __attribute__((noinline)) void backspace() {
    if (!hasWord()) {
      TextEditor::backspace();
      _spelling = false;
      return;
    }
    takeChosenWord();
    _keys[--_num_keys] = 0;
    _choice = 0;
    _chosen = false;
    if (_num_keys == 0) {
      replaceWord("", 0);
      _shown = 0;
      _case = _word_case;
      return;
    }
    find();
    showWord();
  }

  // Moves the highlight through the word choices: 1 = next, -1 = previous.
  bool choose(int step) {
    if (_matches.count == 0) return true;
    const uint8_t previous = _choice;
    const bool was_chosen = _chosen;
    _choice = (_choice + _matches.count + step) % _matches.count;
    _chosen = true;
    if (showWord()) return true;
    _choice = previous;
    _chosen = was_chosen;
    return false;
  }

  // Keeps just the letters typed so far, even if they spell no word.
  void moveCursor(int direction) {
    _spelling = false;
    endWord();
    TextEditor::moveCursor(direction);
  }

  // Call before the text is used.
  void finish() {
    if (!_predict || _spelling) learnWord();
    _spelling = false;
    completeWord();
    endWord();
  }

private:
  // Only longer words fit, and none has been picked yet.
  bool isUnfinished() const { return hasWord() && _matches.count > 0 && _matches.exact == 0 && !_chosen; }

  void completeWord() {
    if (isUnfinished()) choose(0);
  }

  void toggleMode() {
    // The press that began the hold already changed the case, so put it back.
    if (hasWord()) {
      _word_case = _held_case;
      showWord();
    }
    endWord();
    _predict = !_predict;
    _spelling = false;
    _tap.reset();
    if (_case == Case::Upper) _case = Case::Lower;
    updateCase();
  }

  __attribute__((noinline)) bool addKey(char key, uint32_t now) {
    _tap.reset();
    _after_space = false;
    const bool new_word = !hasWord();
    if (new_word && !resumeWord(key)) {
      if (_cursor > 0 && T9Dictionary::isWordChar(_text[_cursor - 1])) return spell(key, now);
      startWord();
    }
    if (!new_word) takeChosenWord();
    if (_num_keys >= T9Dictionary::MAX_WORD - 1) return spell(key, now);
    _before_len = _shown;
    memcpy(_before_key, &_text[_start], _shown);
    const uint8_t previous = _choice;
    const bool was_chosen = _chosen;
    _keys[_num_keys++] = key;
    _keys[_num_keys] = 0;
    _choice = 0;
    _chosen = false;
    find();
    if (_matches.count == 0) return spell(key, now);
    if (showWord()) return true;
    _keys[--_num_keys] = 0;
    if (new_word) {
      _num_keys = _shown = 0;
      return false;
    }
    _choice = previous;
    _chosen = was_chosen;
    find();
    return false;
  }

  // No word goes on with this key, so leave the letters as they are and add to them.
  bool spell(char key, uint32_t now) {
    endWord();
    _spelling = true;
    return TextEditor::press(key, now);
  }

  // Once a completion is picked, its remaining letters count as typed.
  void takeChosenWord() {
    if (!_chosen) return;
    char word[T9Dictionary::MAX_WORD];
    strcpy(word, _matches.words[_choice]);
    _num_keys = 0;
    for (const char* p = word; *p; p++) {
      if (T9Dictionary::keyFor(*p)) _keys[_num_keys++] = T9Dictionary::keyFor(*p);
    }
    _keys[_num_keys] = 0;
    find();
    _choice = 0;
    for (uint8_t i = 0; i < _matches.exact; i++) {
      if (strcmp(_matches.words[i], word) == 0) _choice = i;
    }
  }

  void startWord() {
    _start = _cursor;
    _shown = _num_keys = _choice = 0;
    _word_case = _case;
  }

  // Picks up the word that ends at the cursor, if adding this key can still spell something.
  bool resumeWord(char key) {
    uint16_t start = _cursor;
    while (start > 0 && T9Dictionary::isWordChar(_text[start - 1])) start--;
    if (start == _cursor || _cursor - start >= T9Dictionary::MAX_WORD - 1) return false;
    const uint16_t word_start = start;
    _num_keys = 0;
    for (; start < _cursor; start++) {
      if (T9Dictionary::keyFor(_text[start])) _keys[_num_keys++] = T9Dictionary::keyFor(_text[start]);
    }
    _keys[_num_keys] = key;
    _keys[_num_keys + 1] = 0;
    _start = word_start;
    find();
    _keys[_num_keys] = 0;
    if (_num_keys == 0 || _matches.count == 0) {
      _num_keys = 0;
      return false;
    }
    _shown = _cursor - word_start;
    const char first = _text[word_start], last = _text[_cursor - 1];
    const bool capital = first >= 'A' && first <= 'Z';
    _word_case = !capital ? Case::Lower : _shown > 1 && last >= 'A' && last <= 'Z' ? Case::Upper : Case::Once;
    return true;
  }

  __attribute__((noinline)) void endWord() {
    if (!hasWord()) return;
    _num_keys = _shown = 0;
    updateCase();
  }

  __attribute__((noinline)) void find() {
    char previous[T9Dictionary::MAX_WORD] = ".";
    int end = _start;
    while (end > 0 && _text[end - 1] == ' ') end--;
    if (end > 0 && !strchr(".!?", _text[end - 1])) {
      int start = end;
      while (start > 0 && T9Dictionary::isWordChar(_text[start - 1])) start--;
      const int len = end - start < (int)sizeof(previous) ? end - start : 0;
      memcpy(previous, &_text[start], len);
      previous[len] = 0;
    }
    _dictionary.find(_keys, previous, _matches);
  }

  __attribute__((noinline)) bool showWord() {
    char word[T9Dictionary::MAX_WORD];
    uint8_t len = 0;
    const char* match = _matches.words[_choice];
    // Until it is chosen with '*', show only as much of a longer word as has been typed.
    const bool partial = _matches.exact == 0 && !_chosen;
    for (uint8_t letters = 0; match[len] && !(partial && letters == _num_keys); len++) {
      word[len] = match[len];
      if (T9Dictionary::keyFor(match[len])) letters++;
    }
    for (uint8_t i = 0; i < len; i++) {
      if ((_word_case == Case::Upper || (_word_case == Case::Once && i == 0)) && word[i] >= 'a' && word[i] <= 'z') {
        word[i] -= 'a' - 'A';
      }
    }
    return replaceWord(word, len);
  }

  __attribute__((noinline)) bool replaceWord(const char* word, uint8_t len) {
    if (_len - _shown + len > _limit) return false;
    const uint16_t tail = _start + _shown;
    memmove(&_text[_start + len], &_text[tail], _len - tail + 1);
    memcpy(&_text[_start], word, len);
    _len = _len - _shown + len;
    _shown = len;
    _cursor = _start + len;
    return true;
  }

  void insertText(const char* text, uint8_t len) {
    _start = _cursor;
    _shown = 0;
    replaceWord(text, len);
    _shown = 0;
  }

  __attribute__((noinline)) void learnWord() {
    if (!_prose) return;
    uint16_t start = _cursor;
    while (start > 0 && T9Dictionary::isWordChar(_text[start - 1])) start--;
    const uint8_t len = _cursor - start;
    if (_cursor - start >= T9Dictionary::MAX_WORD || len < 2) return;
    char word[T9Dictionary::MAX_WORD];
    memcpy(word, &_text[start], len);
    if (isSentenceStart(start) && word[0] >= 'A' && word[0] <= 'Z' && word[1] >= 'a') word[0] |= 0x20;
    _dictionary.learn(word, len);
  }

  T9Dictionary _dictionary;
  T9Dictionary::Matches _matches;
  bool _predict = true, _prose_predict = true;
  char _keys[T9Dictionary::MAX_WORD + 1] = {0};
  uint8_t _num_keys = 0, _shown = 0, _choice = 0;
  bool _spelling = false;  // no word fits: multi-tap until this one ends
  bool _chosen = false;  // the user picked the word with '*'
  char _before_key[T9Dictionary::MAX_WORD];  // the word as it was before the last key
  uint8_t _before_len = 0;
  uint16_t _start = 0;
  Case _word_case = Case::Lower, _held_case = Case::Lower;
  char _held_key = 0;
  uint32_t _held_at = 0;
};
