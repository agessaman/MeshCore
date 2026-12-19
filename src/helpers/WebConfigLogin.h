#pragma once

#include <SHA256.h>
#include <Crypto.h>
#include <stdint.h>
#include <string.h>

static inline void wcBytesToHex(char* output, const uint8_t* bytes, size_t byte_count) {
  static const char HEX_DIGITS[] = "0123456789ABCDEF";
  for (size_t i = 0; i < byte_count; ++i) {
    output[i * 2] = HEX_DIGITS[bytes[i] >> 4];
    output[i * 2 + 1] = HEX_DIGITS[bytes[i] & 0x0f];
  }
  output[byte_count * 2] = '\0';
}

// Two tabs can submit independently. The server serializes access under _mux.
class WebConfigLogin {
  struct Challenge {
    char nonce[33];
    bool pending;
    uint32_t issued;
  };
  Challenge slots[2] = {};
  uint64_t counter = 0;

  static bool live(const Challenge& c, uint32_t now) {
    return c.pending && now - c.issued < kLifetimeMs;
  }

 public:
  static const uint32_t kLifetimeMs = 60000;
  // Stale: unknown, expired or evicted challenge; it says nothing about the credential.
  enum Result { Ok, Stale, Wrong };

  const char* issue(uint32_t now, const uint8_t secret[32]) {
    // Eight input bytes separate challenges from four-byte session generations.
    ++counter;
    uint8_t bytes[16];
    hmac<SHA256>(bytes, sizeof(bytes), secret, 32, &counter, sizeof(counter));
    // Reuse a free or expired slot; evict the oldest live one only when both are live.
    Challenge* slot = &slots[0];
    if (live(slots[0], now)) {
      slot = &slots[1];
      if (live(slots[1], now) && (now - slots[0].issued) > (now - slots[1].issued)) slot = &slots[0];
    }
    slot->pending = true;
    slot->issued = now;
    wcBytesToHex(slot->nonce, bytes, sizeof(bytes));
    return slot->nonce;
  }

  // An empty credential is refused unless allow_empty (a blank admin password is still a valid login).
  Result verify(uint32_t now, const char* nonce, const char* proof, const char* password,
                size_t capacity, bool allow_empty = true) {
    for (auto& slot : slots) {
      if (!slot.pending || strcmp(slot.nonce, nonce) != 0) continue;
      slot.pending = false;
      if (now - slot.issued >= kLifetimeMs) return Stale;
      if (strlen(proof) != 64) return Wrong;
      const size_t len = strnlen(password, capacity);
      if (len == capacity || (len == 0 && !allow_empty)) return Wrong;
      SHA256 mac;
      mac.resetHMAC(password, len);
      static const char label[] = "WebConfig login v1:";
      mac.update(label, sizeof(label) - 1);
      mac.update(nonce, 32);
      uint8_t digest[32];
      mac.finalizeHMAC(password, len, digest, sizeof(digest));
      char expected[65];
      wcBytesToHex(expected, digest, sizeof(digest));
      return secure_compare(expected, proof, 64) ? Ok : Wrong;
    }
    return Stale;
  }

  // Drop outstanding challenges, e.g. when the credential changes.
  void clear() {
    for (auto& slot : slots) slot.pending = false;
  }

  // Called often from the loop, so an idle challenge can't come back after a millis() wrap.
  void expire(uint32_t now) {
    for (auto& slot : slots) {
      if (slot.pending && now - slot.issued >= kLifetimeMs) slot.pending = false;
    }
  }
};
