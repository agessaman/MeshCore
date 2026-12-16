#pragma once

// One decoded reading, the battery (v1) and telemetry (v2) envelopes that carry
// it, and the in-memory hold for readings the slot could not publish yet. Pure:
// no heap, no clock reads, and no JSON dependency beyond the claim's writers, so
// both envelopes escape, format times and print SNR exactly alike.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "PollClaims.h"
#include "PollReplyParsers.h"
#include "PollTypes.h"

namespace mesh_poll {

// Plain values for ReadingFormat in PollPolicy.h: battery for v1, telemetry for
// v2. Zero there means the encrypted-reply path, which publishes nothing.
static const uint8_t kReadingV1 = 1;
static const uint8_t kReadingV2 = 2;

static const uint8_t kReadingLppMax = 160;
static const uint8_t kReadingHashSize = 8;
static const uint16_t kReadingJsonMax = 1800;  // worst case 1792: v2 status, widest stats and snr, rssi, poll_key, access, requested, sig, escaped origin
static const size_t kReadingSigSize = 64;
static const uint8_t kReadingHoldMax = kMaxTargets;

// A reading the bridge did not publish waits this long before another try.
static const uint32_t kReadingRetryMs = 60000;

// Millis subtraction wraps; equal stamps have not elapsed.
static inline bool readingRetryDue(uint32_t failed_ms, uint32_t now_ms) {
  return (uint32_t)(now_ms - failed_ms) >= kReadingRetryMs;
}

// What one poll learned. The counters live in status and their presence in
// status_len; the telemetry records are copied so a v2 envelope can carry them.
struct Reading {
  uint8_t  node[kPubKeySize];
  uint8_t  method;             // ReqKind: which request the reply answered
  uint32_t sampled_at;         // epoch seconds when the reply arrived
  bool     has_battery;
  uint16_t battery_mv;
  bool     has_temperature;
  int16_t  temperature_c10;    // tenths of a degree C
  bool     has_snr;
  int16_t  snr_x4;             // quarter dB, as in the claim
  bool     has_rssi;
  int16_t  rssi;               // dBm of the reply packet
  bool     has_tag;
  uint32_t tag;
  bool     has_hash;
  uint8_t  hash[kReadingHashSize];
  StatusReading status;
  uint8_t  status_len;         // status data bytes present in the reply
  bool     other_records;      // an LPP record besides channel-1 voltage/temperature
  uint8_t  lpp[kReadingLppMax];
  uint8_t  lpp_len;
  bool     requested;          // the target came from an analyzer request, not the operator
  bool     has_poll_key;
  uint8_t  poll_key[kPubKeySize];   // public half of the key that polled
  uint8_t  access;             // Access the last answered login granted; ACCESS_UNKNOWN leaves access and key out
  uint8_t  login_key;          // CLAIM_KEY_OWN or CLAIM_KEY_PASSWORD: what that login presented
};

// v1 carries a status reply or a telemetry reply with a voltage. v2 carries any
// successful reply; anything else is the encrypted-reply path and publishes none.
static inline bool readingPublishable(uint8_t format, const Reading& r) {
  if (format == kReadingV2) return true;
  if (format != kReadingV1) return false;
  if (r.method == REQ_STATUS) return true;
  return r.has_battery;
}

// A reply with nothing worth pacing: no voltage at all, and no extra record
// that a later poll could have measured instead.
static inline bool replyEmptyForPacing(const Reading& r) {
  if (r.has_battery && r.battery_mv != 0) return false;
  return !r.other_records;
}

// The code for a run whose data reply parsed. Battery delivery keeps the voltage
// rule (0 mV is paced daily, no voltage is a miss); v2 takes any reply as a
// success and paces only one replyEmptyForPacing would call empty.
static inline uint8_t dataReplyCode(uint8_t format, bool has_battery, uint16_t battery_mv,
                                    bool other_records) {
  if (format == kReadingV2) {
    const bool empty = !(has_battery && battery_mv != 0) && !other_records;
    return empty ? CODE_NO_BATTERY : CODE_OK;
  }
  if (!has_battery) return CODE_NO_REPLY;
  return battery_mv != 0 ? CODE_OK : CODE_NO_BATTERY;
}

// The SNR a reading or claim prints, held to +-30 dB so the JSON stays within its worst case.
static inline int16_t clampSnrX4(int32_t snr_x4) {
  if (snr_x4 < -120) return -120;
  if (snr_x4 > 120) return 120;
  return (int16_t)snr_x4;
}

// Tenths of a degree as a decimal with one fraction digit.
static inline void readingTenths(detail::Out& o, int32_t tenths) {
  if (tenths < 0) {
    o.ch('-');
    tenths = -tenths;
  }
  detail::writeUint(o, (uint32_t)(tenths / 10));
  o.ch('.');
  o.ch((char)('0' + tenths % 10));
}

// Quarter dB as dB with two fraction digits, which the quarter steps allow exactly.
static inline void readingQuarterDb(detail::Out& o, int32_t snr_x4) {
  int32_t hundredths = snr_x4 * 25;
  if (hundredths < 0) {
    o.ch('-');
    hundredths = -hundredths;
  }
  detail::writeUint(o, (uint32_t)(hundredths / 100));
  o.ch('.');
  o.ch((char)('0' + (hundredths / 10) % 10));
  o.ch((char)('0' + hundredths % 10));
}

static inline void readingInt(detail::Out& o, int32_t v) {
  if (v < 0) {
    o.ch('-');
    v = -v;
  }
  detail::writeUint(o, (uint32_t)v);
}

static inline void readingStatSep(detail::Out& o, bool& first) {
  if (!first) o.ch(',');
  first = false;
}

// Only the W47 fields whose bytes were present, in the plugin's stats order.
// The battery is the reading's own field and is never repeated here.
static inline void readingStats(detail::Out& o, const Reading& r) {
  o.ch('{');
  bool first = true;
  if (r.status_len >= 24) {
    readingStatSep(o, first);
    o.lit("\"uptime_secs\":");
    detail::writeUint(o, r.status.uptime_secs);
  }
  if (r.status_len >= 6) {
    readingStatSep(o, first);
    o.lit("\"noise_floor\":");
    readingInt(o, r.status.noise_floor);
  }
  if (r.status_len >= 8) {
    readingStatSep(o, first);
    o.lit("\"last_rssi\":");
    readingInt(o, r.status.last_rssi);
  }
  if (r.status_len >= 44) {
    readingStatSep(o, first);
    o.lit("\"last_snr\":");
    readingQuarterDb(o, r.status.last_snr_x4);
  }
  if (r.status_len >= 4) {
    readingStatSep(o, first);
    o.lit("\"tx_queue\":");
    detail::writeUint(o, r.status.tx_queue);
  }
  if (r.status_len >= 12) {
    readingStatSep(o, first);
    o.lit("\"packets_recv\":");
    detail::writeUint(o, r.status.packets_recv);
  }
  if (r.status_len >= 16) {
    readingStatSep(o, first);
    o.lit("\"packets_sent\":");
    detail::writeUint(o, r.status.packets_sent);
  }
  if (r.status_len >= 36) {
    readingStatSep(o, first);
    o.lit("\"recv_flood\":");
    detail::writeUint(o, r.status.recv_flood);
  }
  if (r.status_len >= 40) {
    readingStatSep(o, first);
    o.lit("\"recv_direct\":");
    detail::writeUint(o, r.status.recv_direct);
  }
  if (r.status_len >= 28) {
    readingStatSep(o, first);
    o.lit("\"sent_flood\":");
    detail::writeUint(o, r.status.sent_flood);
  }
  if (r.status_len >= 32) {
    readingStatSep(o, first);
    o.lit("\"sent_direct\":");
    detail::writeUint(o, r.status.sent_direct);
  }
  if (r.status_len >= 20) {
    readingStatSep(o, first);
    o.lit("\"tx_air_secs\":");
    detail::writeUint(o, r.status.tx_air_secs);
  }
  if (r.status_len >= 52) {
    readingStatSep(o, first);
    o.lit("\"rx_air_secs\":");
    detail::writeUint(o, r.status.rx_air_secs);
  }
  if (r.status_len >= 48) {
    readingStatSep(o, first);
    o.lit("\"flood_dups\":");
    detail::writeUint(o, r.status.flood_dups);
  }
  if (r.status_len >= 46) {
    readingStatSep(o, first);
    o.lit("\"direct_dups\":");
    detail::writeUint(o, r.status.direct_dups);
  }
  if (r.status_len >= 56) {
    readingStatSep(o, first);
    o.lit("\"recv_errors\":");
    detail::writeUint(o, r.status.recv_errors);
  }
  if (r.status_len >= 42) {
    readingStatSep(o, first);
    o.lit("\"err_events\":");
    detail::writeUint(o, r.status.err_events);
  }
  o.ch('}');
}

// One envelope, exactly one reading. Compact separators and the plugin's field
// order; origin_id and the packet hash are uppercase like their packet
// envelope, node_id and lpp lowercase. Returns 0 rather than a truncated payload.
static inline size_t buildReadingJson(char* out, size_t cap, uint8_t format, const char* origin,
                                      const uint8_t origin_pub[kPubKeySize], uint32_t now,
                                      const char* plugin_tag, const Reading& r,
                                      const uint8_t* sig = nullptr) {
  if (!out || cap == 0 || !origin_pub) return 0;
  const bool v2 = format == kReadingV2;
  if (format != kReadingV1 && !v2) return 0;

  detail::Out o(out, cap);
  o.lit("{\"v\":");
  detail::writeUint(o, v2 ? 2u : 1u);
  o.lit(",\"origin\":");
  detail::jsonString(o, origin);
  o.lit(",\"origin_id\":\"");
  detail::hex(o, origin_pub, kPubKeySize, true);
  o.lit("\",\"timestamp\":\"");
  detail::jsonTimestamp(o, now);
  o.lit("\",\"plugin\":");
  detail::jsonString(o, plugin_tag);
  o.lit(",\"readings\":[{\"node_id\":\"");
  detail::hex(o, r.node, kPubKeySize, false);
  o.ch('"');

  if (v2) {
    if (r.has_battery) {
      o.lit(",\"battery_mv\":");
      detail::writeUint(o, r.battery_mv);
    }
  } else {
    o.lit(",\"battery_mv\":");
    detail::writeUint(o, r.has_battery ? r.battery_mv : 0);
  }

  o.lit(",\"source\":\"poll\",\"reply_hops\":0,\"method\":\"");
  o.lit(r.method == REQ_STATUS ? "status" : "telemetry");
  o.lit("\",\"sampled_at\":\"");
  detail::jsonTimestamp(o, r.sampled_at);
  o.ch('"');

  if (r.has_snr) {
    o.lit(",\"snr\":");
    detail::jsonSnr(o, r.snr_x4);
  }
  if (r.has_rssi) {
    o.lit(",\"rssi\":");
    readingInt(o, r.rssi);
  }
  if (r.has_temperature) {
    o.lit(",\"temperature_c\":");
    readingTenths(o, r.temperature_c10);
  }
  if (v2 && r.method != REQ_STATUS) {
    const uint8_t n = r.lpp_len > kReadingLppMax ? kReadingLppMax : r.lpp_len;
    o.lit(",\"lpp\":\"");
    detail::hex(o, r.lpp, n, false);
    o.ch('"');
  }
  if (r.method == REQ_STATUS) {
    o.lit(",\"stats\":");
    readingStats(o, r);
  }
  if (r.has_tag) {
    o.lit(",\"tag\":");
    detail::writeUint(o, r.tag);
  }
  if (r.has_hash) {
    o.lit(",\"packet_hash\":\"");
    detail::hex(o, r.hash, kReadingHashSize, true);
    o.ch('"');
  }
  if (r.has_poll_key) {
    o.lit(",\"poll_key\":\"");
    detail::hex(o, r.poll_key, kPubKeySize, false);
    o.ch('"');
  }
  if (r.access != ACCESS_UNKNOWN) {
    o.lit(",\"access\":\"");
    o.lit(accessName(r.access));
    o.lit("\",\"key\":\"");
    o.lit(claimKeyName(r.login_key));
    o.ch('"');
  }
  o.lit(r.requested ? ",\"requested\":true" : ",\"requested\":false");
  o.lit("}]");
  if (sig) {
    o.lit(",\"sig\":\"");
    detail::hex(o, sig, kReadingSigSize, false);
    o.ch('"');
  }
  o.ch('}');
  return o.ok ? o.len : 0;
}

// The stats a status reading carries, as "name=value" in name order. last_snr is in hundredths of a dB
// (the JSON's two-decimal value times 100); every other stat is the JSON integer.
static inline void readingSigStats(detail::Out& o, const Reading& r) {
  struct Stat {
    const char* name;
    uint8_t     min_len;
    int64_t     value;
  };
  const StatusReading& s = r.status;
  const Stat stats[] = {
      {"direct_dups", 46, s.direct_dups},     {"err_events", 42, s.err_events},
      {"flood_dups", 48, s.flood_dups},       {"last_rssi", 8, s.last_rssi},
      {"last_snr", 44, (int64_t)s.last_snr_x4 * 25}, {"noise_floor", 6, s.noise_floor},
      {"packets_recv", 12, s.packets_recv},   {"packets_sent", 16, s.packets_sent},
      {"recv_direct", 40, s.recv_direct},     {"recv_errors", 56, s.recv_errors},
      {"recv_flood", 36, s.recv_flood},       {"rx_air_secs", 52, s.rx_air_secs},
      {"sent_direct", 32, s.sent_direct},     {"sent_flood", 28, s.sent_flood},
      {"tx_air_secs", 20, s.tx_air_secs},     {"tx_queue", 4, s.tx_queue},
      {"uptime_secs", 24, s.uptime_secs},
  };
  bool first = true;
  for (const Stat& st : stats) {
    if (r.status_len < st.min_len) continue;
    if (!first) o.ch(',');
    first = false;
    o.lit(st.name);
    o.ch('=');
    if (st.value < 0) {
      o.ch('-');
      detail::writeUint(o, (uint32_t)(-st.value));
    } else {
      detail::writeUint(o, (uint32_t)st.value);
    }
  }
}

// The bytes a reading's "sig" covers, rebuilt by a verifier from the published fields:
// corescope-reading/v2|<v>|<origin_id lower>|<timestamp>|<node_id>|<method>|<sampled_at>|<battery_mv>|
//   <temperature tenths>|<snr tenths>|<rssi>|<reply_hops>|<tag>|<packet_hash lower>|<lpp>|<stats>|<requested>|
//   <poll_key lower>|<access>|<key>
// Each part is "" when the JSON leaves the field out; requested is "1" or "0". Integers only, so a re-encoder cannot change them.
static const size_t kReadingSigMessageMax = 1280;

static inline size_t buildReadingSigMessage(char* out, size_t cap, uint8_t format,
                                            const uint8_t origin_pub[kPubKeySize], uint32_t now,
                                            const Reading& r) {
  if (!out || cap == 0 || !origin_pub) return 0;
  const bool v2 = format == kReadingV2;
  if (format != kReadingV1 && !v2) return 0;
  detail::Out o(out, cap);
  o.lit("corescope-reading/v2|");
  detail::writeUint(o, v2 ? 2u : 1u);
  o.ch('|');
  detail::hex(o, origin_pub, kPubKeySize, false);
  o.ch('|');
  detail::jsonTimestamp(o, now);
  o.ch('|');
  detail::hex(o, r.node, kPubKeySize, false);
  o.ch('|');
  o.lit(r.method == REQ_STATUS ? "status" : "telemetry");
  o.ch('|');
  detail::jsonTimestamp(o, r.sampled_at);
  o.ch('|');
  if (!v2 || r.has_battery) detail::writeUint(o, r.has_battery ? r.battery_mv : 0);
  o.ch('|');
  if (r.has_temperature) readingInt(o, r.temperature_c10);
  o.ch('|');
  if (r.has_snr) readingInt(o, detail::snrTenths(r.snr_x4));
  o.ch('|');
  if (r.has_rssi) readingInt(o, r.rssi);
  o.lit("|0|");
  if (r.has_tag) detail::writeUint(o, r.tag);
  o.ch('|');
  if (r.has_hash) detail::hex(o, r.hash, kReadingHashSize, false);
  o.ch('|');
  if (v2 && r.method != REQ_STATUS) {
    const uint8_t n = r.lpp_len > kReadingLppMax ? kReadingLppMax : r.lpp_len;
    detail::hex(o, r.lpp, n, false);
  }
  o.ch('|');
  if (r.method == REQ_STATUS) readingSigStats(o, r);
  o.ch('|');
  o.ch(r.requested ? '1' : '0');
  o.ch('|');
  if (r.has_poll_key) detail::hex(o, r.poll_key, kPubKeySize, false);
  o.ch('|');
  if (r.access != ACCESS_UNKNOWN) {
    o.lit(accessName(r.access));
    o.ch('|');
    o.lit(claimKeyName(r.login_key));
  } else {
    o.ch('|');
  }
  return o.ok ? o.len : 0;
}

// The retained binding between an observer and its polling key, on .../pollkey. Both keys sign
//   corescope-poll-key/v1|<origin_id lower>|<poll_key lower>|<timestamp>
// "sig" by the node key (origin_id), "poll_key_sig" by the polling key, so neither side can name the other alone.
static const size_t kPollKeyMessageMax = 22 + 64 + 1 + 64 + 1 + 32 + 1;
static const size_t kPollKeyJsonMax = 1184;  // worst case 1178: a 31-byte origin and a 79-byte plugin tag, all \u-escaped

static inline size_t buildPollKeyMessage(char* out, size_t cap, const uint8_t origin_pub[kPubKeySize],
                                         const uint8_t poll_pub[kPubKeySize], uint32_t now) {
  if (!out || cap == 0 || !origin_pub || !poll_pub) return 0;
  detail::Out o(out, cap);
  o.lit("corescope-poll-key/v1|");
  detail::hex(o, origin_pub, kPubKeySize, false);
  o.ch('|');
  detail::hex(o, poll_pub, kPubKeySize, false);
  o.ch('|');
  detail::jsonTimestamp(o, now);
  return o.ok ? o.len : 0;
}

static inline size_t buildPollKeyJson(char* out, size_t cap, const char* origin, const uint8_t origin_pub[kPubKeySize],
                                      uint32_t now, const char* plugin_tag, const uint8_t poll_pub[kPubKeySize],
                                      const uint8_t node_sig[kReadingSigSize], const uint8_t key_sig[kReadingSigSize]) {
  if (!out || cap == 0 || !origin_pub || !poll_pub || !node_sig || !key_sig) return 0;
  detail::Out o(out, cap);
  o.lit("{\"v\":1,\"origin\":");
  detail::jsonString(o, origin);
  o.lit(",\"origin_id\":\"");
  detail::hex(o, origin_pub, kPubKeySize, true);
  o.lit("\",\"timestamp\":\"");
  detail::jsonTimestamp(o, now);
  o.lit("\",\"plugin\":");
  detail::jsonString(o, plugin_tag);
  o.lit(",\"poll_key\":\"");
  detail::hex(o, poll_pub, kPubKeySize, false);
  o.lit("\",\"poll_key_sig\":\"");
  detail::hex(o, key_sig, kReadingSigSize, false);
  o.lit("\",\"sig\":\"");
  detail::hex(o, node_sig, kReadingSigSize, false);
  o.lit("\"}");
  return o.ok ? o.len : 0;
}

// Newest unpublished reading per target, oldest first. A new reading for a
// target already held replaces it and becomes the newest; a full hold drops the
// oldest entry to make room. No heap: the array is fixed at kReadingHoldMax.
struct ReadingHold {
  Reading entries[kReadingHoldMax];
  uint8_t count;
};

static inline void readingHoldRemoveAt(ReadingHold& h, uint8_t i) {
  for (uint8_t k = i; k + 1 < h.count; k++) h.entries[k] = h.entries[k + 1];
  h.count--;
}

static inline void readingHoldPut(ReadingHold& h, const Reading& r) {
  for (uint8_t i = 0; i < h.count; i++) {
    if (memcmp(h.entries[i].node, r.node, kPubKeySize) == 0) {
      readingHoldRemoveAt(h, i);
      break;
    }
  }
  if (h.count >= kReadingHoldMax) readingHoldRemoveAt(h, 0);
  h.entries[h.count++] = r;
}

// The oldest reading, or null when the hold is empty.
static inline const Reading* readingHoldPeek(const ReadingHold& h) {
  return h.count ? &h.entries[0] : nullptr;
}

// Copies out the oldest reading and removes it.
static inline bool readingHoldTake(ReadingHold& h, Reading& out) {
  if (h.count == 0) return false;
  out = h.entries[0];
  readingHoldRemoveAt(h, 0);
  return true;
}

static inline bool readingHoldDrop(ReadingHold& h, const uint8_t node[kPubKeySize]) {
  if (!node) return false;
  for (uint8_t i = 0; i < h.count; i++) {
    if (memcmp(h.entries[i].node, node, kPubKeySize) == 0) {
      readingHoldRemoveAt(h, i);
      return true;
    }
  }
  return false;
}

static inline void readingHoldClear(ReadingHold& h) { h.count = 0; }

}  // namespace mesh_poll
