#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// NTPv4 client request building and reply validation. Pure logic, so every
// rejection case is host-testable.
namespace NtpPacket {

static const size_t kSize = 48;
static const uint16_t kPort = 123;

// Seconds from the NTP epoch (1900) to the Unix epoch (1970).
static const uint32_t kUnixOffset = 2208988800UL;
// Unix time of NTP era 1, which starts 2036-02-07.
static const uint32_t kEra1Unix = 2085978496UL;

enum Reject : uint8_t {
  kAccepted = 0,
  kShortPacket,     // fewer than 48 bytes
  kWrongSource,     // not from the address and port we asked
  kBadVersion,      // not NTPv3 or v4
  kBadMode,         // not a server reply
  kLeapAlarm,       // LI=3: the server's clock is not set
  kBadStratum,      // 0 (kiss-of-death) or 16+ (unsynchronized)
  kOriginMismatch,  // did not echo our request's transmit timestamp
  kZeroTransmit,    // no receive or transmit timestamp
  kTooEarly,        // before the caller's floor
  kTooLate,         // after the caller's ceiling
};

// Random transmit timestamp the server must echo back as its originate
// timestamp, so an off-path sender cannot answer a request it never saw.
struct Nonce {
  uint32_t seconds;
  uint32_t fraction;
};

struct Result {
  Reject reject;
  uint32_t epoch;  // Unix seconds, valid only when accepted
};

static inline uint32_t readU32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static inline void writeU32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)(v >> 24);
  p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);
  p[3] = (uint8_t)v;
}

// LI=0, VN=4, mode 3 (client), with the nonce as our transmit timestamp.
static inline void buildRequest(uint8_t out[kSize], Nonce nonce) {
  memset(out, 0, kSize);
  out[0] = 0x23;
  writeU32(out + 40, nonce.seconds);
  writeU32(out + 44, nonce.fraction);
}

// Handles the 2036 rollover instead of wrapping into 1900.
static inline uint32_t unixFromNtpSeconds(uint32_t ntp_seconds) {
  return ntp_seconds >= kUnixOffset ? ntp_seconds - kUnixOffset : ntp_seconds + kEra1Unix;
}

// source_ok: the datagram came from the address and port we sent to.
static inline Result validate(const uint8_t* data, size_t len, bool source_ok, Nonce nonce,
                              uint32_t min_epoch, uint32_t max_epoch) {
  Result r = { kAccepted, 0 };
  if (data == NULL || len < kSize) { r.reject = kShortPacket; return r; }
  if (!source_ok) { r.reject = kWrongSource; return r; }

  const uint8_t li = data[0] >> 6;
  const uint8_t version = (data[0] >> 3) & 0x07;
  const uint8_t mode = data[0] & 0x07;
  const uint8_t stratum = data[1];

  if (version < 3 || version > 4) { r.reject = kBadVersion; return r; }
  if (mode != 4) { r.reject = kBadMode; return r; }
  if (li == 3) { r.reject = kLeapAlarm; return r; }
  if (stratum == 0 || stratum >= 16) { r.reject = kBadStratum; return r; }
  if (readU32(data + 24) != nonce.seconds || readU32(data + 28) != nonce.fraction) {
    r.reject = kOriginMismatch;
    return r;
  }

  // A server that answered fills in both its receive and transmit timestamps.
  const uint32_t tx_seconds = readU32(data + 40);
  if ((tx_seconds == 0 && readU32(data + 44) == 0) ||
      (readU32(data + 32) == 0 && readU32(data + 36) == 0)) {
    r.reject = kZeroTransmit;
    return r;
  }

  const uint32_t epoch = unixFromNtpSeconds(tx_seconds);
  if (epoch < min_epoch) { r.reject = kTooEarly; return r; }
  if (epoch > max_epoch) { r.reject = kTooLate; return r; }
  r.epoch = epoch;
  return r;
}

static inline const char* rejectReason(Reject reject) {
  switch (reject) {
    case kAccepted:       return "ok";
    case kShortPacket:    return "short packet";
    case kWrongSource:    return "wrong source";
    case kBadVersion:     return "bad version";
    case kBadMode:        return "not a server reply";
    case kLeapAlarm:      return "server unsynced";
    case kBadStratum:     return "bad stratum";
    case kOriginMismatch: return "unsolicited reply";
    case kZeroTransmit:   return "no timestamp";
    case kTooEarly:       return "time too old";
    case kTooLate:        return "time too far ahead";
    default:              return "invalid";
  }
}

}  // namespace NtpPacket
