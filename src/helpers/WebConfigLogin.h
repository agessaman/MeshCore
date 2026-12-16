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

 public:
  const char* issue(uint32_t now, const uint8_t secret[32]) {
    // Eight input bytes separate challenges from four-byte session generations.
    ++counter;
    uint8_t bytes[16];
    hmac<SHA256>(bytes, sizeof(bytes), secret, 32, &counter, sizeof(counter));
    Challenge& slot = slots[counter % 2];
    slot.pending = true;
    slot.issued = now;
    wcBytesToHex(slot.nonce, bytes, sizeof(bytes));
    return slot.nonce;
  }

  bool verify(uint32_t now, const char* nonce, const char* proof, const char* password, size_t capacity) {
    for (auto& slot : slots) {
      if (!slot.pending || strcmp(slot.nonce, nonce) != 0) continue;
      slot.pending = false;
      if (now - slot.issued >= 60000 || strlen(proof) != 64) return false;
      const size_t len = strnlen(password, capacity);
      if (len == capacity) return false;
      SHA256 mac;
      mac.resetHMAC(password, len);
      static const char label[] = "WebConfig login v1:";
      mac.update(label, sizeof(label) - 1);
      mac.update(nonce, 32);
      uint8_t digest[32];
      mac.finalizeHMAC(password, len, digest, sizeof(digest));
      char expected[65];
      wcBytesToHex(expected, digest, sizeof(digest));
      return secure_compare(expected, proof, 64);
    }
    return false;
  }
};
