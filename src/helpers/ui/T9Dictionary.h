#pragma once

#include <stdint.h>
#include <string.h>

#include "T9Words.h"

// Looks up words by their phone keys ('2'-'9'). Apostrophes take no key.
// noinline: the nRF52 build uses -Ofast, which otherwise copies these to every caller.
class T9Dictionary {
public:
  static constexpr uint8_t MAX_WORD = 16;  // including the terminator
  static constexpr uint8_t MAX_MATCHES = 8;

  struct Matches {
    char words[MAX_MATCHES][MAX_WORD];
    uint8_t count = 0;
    uint8_t exact = 0;  // how many are spelled in full; the rest are longer words
  };

  static char keyFor(char c) {
    static const char KEYS[] = "22233344455566677778889999";
    c |= 0x20;
    return c >= 'a' && c <= 'z' ? KEYS[c - 'a'] : 0;
  }

  static bool isWordChar(char c) { return keyFor(c) != 0 || c == '\''; }

  // Best match first. 'previous' is the word before, or "." at the start of a sentence.
  __attribute__((noinline)) void find(const char* keys, const char* previous, Matches& found) const {
    found.count = found.exact = 0;
    const uint8_t len = strlen(keys);
    if (len == 0 || keys[0] < '2' || keys[0] > '9') return;

    char preferred[96];
    loadPreferred(previous, preferred, sizeof(preferred));
    uint8_t num_preferred = 0;

    const char* first = T9_WORDS[keys[0] - '2'];
    for (const char *word = first, *end; *word; word = end + 1) {
      end = strchr(word, ' ');
      if (!matches(word, end, keys, true)) continue;
      const int rank = preferredRank(preferred, word, end - word);
      if (rank >= 0) {
        insert(found, preferredSlot(found, num_preferred, preferred, rank), word, end - word);
        if (num_preferred < MAX_MATCHES) num_preferred++;
      } else if (found.count < MAX_MATCHES) {
        insert(found, found.count, word, end - word);
      }
    }
    // Words typed letter by letter come right after the best match.
    for (uint8_t i = 0; i < LEARNED; i++) {
      const char* word = _learned[i];
      if (word[0] && matches(word, word + strlen(word), keys, true)) insert(found, found.count ? 1 : 0, word, strlen(word));
    }
    if (len == 1) insertLetters(found, keys[0]);
    found.exact = found.count;
    for (const char *word = first, *end; *word && found.count < MAX_MATCHES; word = end + 1) {
      end = strchr(word, ' ');
      if (matches(word, end, keys, false)) insert(found, found.count, word, end - word);
    }
    for (uint8_t i = 0; i < LEARNED; i++) {
      const char* word = _learned[i];
      if (word[0] && matches(word, word + strlen(word), keys, false)) {
        insert(found, found.count > found.exact ? found.exact + 1 : found.exact, word, strlen(word));
      }
    }
  }

  // Remembers a word the dictionary lacks, until restart.
  __attribute__((noinline)) void learn(const char* word, uint8_t len) {
    if (len < 2 || len >= MAX_WORD) return;
    char keys[MAX_WORD];
    uint8_t n = 0;
    for (uint8_t i = 0; i < len; i++) {
      if (keyFor(word[i])) keys[n++] = keyFor(word[i]);
    }
    keys[n] = 0;
    if (n < 2) return;
    for (const char *known = T9_WORDS[keys[0] - '2'], *end; *known; known = end + 1) {
      end = strchr(known, ' ');
      if (end - known == len && sameWord(known, word, len)) return;
    }
    for (uint8_t i = 0; i < LEARNED; i++) {
      if (strlen(_learned[i]) == len && sameWord(_learned[i], word, len)) return;
    }
    memcpy(_learned[_next_learned], word, len);
    _learned[_next_learned][len] = 0;
    _next_learned = (_next_learned + 1) % LEARNED;
  }

private:
  static constexpr uint8_t LEARNED = 24;

  static bool sameWord(const char* a, const char* b, uint8_t len) {
    for (uint8_t i = 0; i < len; i++) {
      if ((a[i] | 0x20) != (b[i] | 0x20)) return false;
    }
    return true;
  }

  // exact: the word takes just these keys. Otherwise it must take more.
  static bool matches(const char* word, const char* end, const char* keys, bool exact) {
    for (; word < end; word++) {
      const char key = keyFor(*word);
      if (!key) continue;
      if (!*keys) return !exact;
      if (key != *keys++) return false;
    }
    return exact && !*keys;
  }

  __attribute__((noinline)) static void insert(Matches& found, uint8_t at, const char* word, uint8_t len) {
    if (at >= MAX_MATCHES || len >= MAX_WORD) return;
    if (found.count < MAX_MATCHES) found.count++;
    for (uint8_t i = found.count - 1; i > at; i--) memcpy(found.words[i], found.words[i - 1], MAX_WORD);
    memcpy(found.words[at], word, len);
    found.words[at][len] = 0;
  }

  // A single key may be meant as just a letter. "I" and "a" stay ahead of these.
  static void insertLetters(Matches& found, char key) {
    uint8_t at = found.count;
    for (char c = 'a'; c <= 'z'; c++) {
      bool have = keyFor(c) != key;
      for (uint8_t i = 0; i < found.count; i++) have |= (found.words[i][0] | 0x20) == c;
      if (!have) insert(found, at++, &c, 1);
    }
  }

  // Copies the words listed after "|previous: " in T9_PAIRS, as " word word ".
  static void loadPreferred(const char* previous, char* dest, size_t size) {
    dest[0] = 0;
    const uint8_t len = strlen(previous);
    for (const char* entry = T9_PAIRS; len && (entry = strchr(entry, '|')) != nullptr;) {
      entry++;
      if (strchr(entry, ':') - entry != len || !sameWord(entry, previous, len)) continue;
      const char* words = entry + len + 1;
      const char* end = strchr(words, '|');
      size_t n = end ? end - words : strlen(words);
      if (n >= size) n = size - 1;
      memcpy(dest, words, n);
      dest[n] = 0;
      return;
    }
  }

  // Position of the word in the list, or -1.
  __attribute__((noinline)) static int preferredRank(const char* preferred, const char* word, uint8_t len) {
    for (const char* p = preferred; (p = strchr(p, ' ')) != nullptr && p[1]; p++) {
      if (strncmp(p + 1, word, len) == 0 && p[1 + len] == ' ') return p - preferred;
    }
    return -1;
  }

  static uint8_t preferredSlot(const Matches& found, uint8_t num_preferred, const char* preferred, int rank) {
    uint8_t slot = 0;
    while (slot < num_preferred && preferredRank(preferred, found.words[slot], strlen(found.words[slot])) < rank) slot++;
    return slot;
  }

  char _learned[LEARNED][MAX_WORD] = {{0}};
  uint8_t _next_learned = 0;
};
