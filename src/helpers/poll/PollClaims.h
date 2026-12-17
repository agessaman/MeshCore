#pragma once

// Claim v2: tells CoreScope which repeaters this observer can reach, by what
// route and under which key. The payload matches the plugin's json.dumps call
// (default separators, ensure_ascii), so CoreScope sees the same bytes.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "PollControlTypes.h"
#include "PollTypes.h"

namespace mesh_poll {

// The key a target is polled with, as the claim names it.
enum ClaimKey : uint8_t {
  CLAIM_KEY_SHARED = 0,
  CLAIM_KEY_OWN,
  CLAIM_KEY_PASSWORD,
};

static inline const char* claimKeyName(uint8_t key) {
  switch (key) {
    case CLAIM_KEY_OWN: return "own";
    case CLAIM_KEY_PASSWORD: return "password";
    default: return "shared";
  }
}

// Last result for a target, in the claim's own vocabulary.
enum ClaimState : uint8_t {
  CLAIM_STATE_PENDING = 0,
  CLAIM_STATE_OK,
  CLAIM_STATE_NO_REPLY,
  CLAIM_STATE_LOGIN_FAILED,
  CLAIM_STATE_ADMIN_STOP,
  CLAIM_STATE_NOT_DIRECT,
};

static inline const char* claimStateName(uint8_t state) {
  switch (state) {
    case CLAIM_STATE_OK: return "ok";
    case CLAIM_STATE_NO_REPLY: return "no_reply";
    case CLAIM_STATE_LOGIN_FAILED: return "login_failed";
    case CLAIM_STATE_ADMIN_STOP: return "admin_stop";
    case CLAIM_STATE_NOT_DIRECT: return "not_direct";
    default: return "pending";
  }
}

// A stopped target wins; a custom password is only called failed after two
// unanswered logins in a row.
static inline uint8_t claimStateFor(const TargetState& t, bool custom_password) {
  if (t.admin_seen) return CLAIM_STATE_ADMIN_STOP;
  if (t.code == CODE_NONE) return CLAIM_STATE_PENDING;
  if (t.code == CODE_NOT_DIRECT) return CLAIM_STATE_NOT_DIRECT;
  if (t.code == CODE_OK || t.code == CODE_NO_BATTERY) return CLAIM_STATE_OK;
  if (custom_password && t.key_login_fails >= 2) return CLAIM_STATE_LOGIN_FAILED;
  return CLAIM_STATE_NO_REPLY;
}

struct ClaimNode {
  uint8_t node[kPubKeySize];
  uint8_t reply_hops;     // 0 direct, 1 one hop
  bool    has_via;        // false -> JSON null
  uint8_t via[kPubKeySize];
  bool    personal_key;   // the observer's own registered polling key
  bool    has_snr;
  int16_t snr_x4;         // neighbor SNR in quarter dB, printed to 0.1

  // Optional extended fields; zero means shared, pending, and no history.
  uint8_t  key;           // ClaimKey
  uint8_t  state;         // ClaimState
  uint8_t  misses;        // consecutive polls without a reading
  bool     requested;     // supplied by the analyzer, not configured locally
  uint32_t last_attempt;  // 0 -> JSON null
  uint32_t last_ok;       // 0 -> JSON null
  uint8_t  access;        // Access from the last answered login; unknown leaves it out
};

// The optional fields of the extended claim schema. The zero value writes the
// plain v2 object, byte for byte.
struct ClaimOptions {
  bool    extended = false;          // write the optional per-node and envelope fields
  bool    accepts_requests = false;  // the operator opted in to requested targets
  uint8_t request_slots = 0;         // target entries still free, clamped to 0..8
  uint8_t max_slots = 0;             // poll.limit; 0 leaves the field out
  uint16_t poll_interval_min = 0;    // poll.interval, a floor under the policy window; 0 leaves it out
  const char* poll_url = nullptr;    // poll.url; written as its lowercase host[:port], null or blank leaves it out
  const uint8_t* claim_sig = nullptr;  // node-key Ed25519 signature over buildClaimSigMessage; null leaves "sig" out
  const uint8_t* poll_key = nullptr;   // the observer's own polling public key; null (shared key or none) leaves it out
};

static const size_t kClaimSigSize = 64;
// "corescope-claim/v2|" + origin_id + "|" + host + "|" + timestamp + "|false|false|8|8|" + poll_key + "|" + 8 targets
// of "<node_id>:login_failed:255:1:password:read_write" and commas.
static const size_t kClaimSigMessageMax = 19 + 64 + 1 + kControlUrlMax + 1 + 32 + 17 + 64 + 1 + kMaxTargets * (64 + 39 + 1) + 1;

// request_slots and max_slots as claims carry them, signed or not.
static inline uint8_t claimSlotCount(uint8_t n) { return n > kMaxTargets ? kMaxTargets : n; }

// The key kind a claim names; a target password wins over the own polling key.
static inline uint8_t claimKeyFor(const ClaimNode& n) {
  if (n.key == CLAIM_KEY_PASSWORD) return CLAIM_KEY_PASSWORD;
  if (n.key == CLAIM_KEY_OWN || n.personal_key) return CLAIM_KEY_OWN;
  return CLAIM_KEY_SHARED;
}

// The lowercase host[:port] of an http(s) base URL: anything from the first '/', '?' or '#' is dropped.
// No http(s) scheme, an empty host, or a byte outside [a-z0-9.-:[]] yields "", so it never reaches a
// signed claim.
static inline size_t claimUrlHost(char* out, size_t cap, const char* url) {
  if (!out || cap == 0) return 0;
  size_t n = 0;
  out[0] = '\0';
  if (!url) return 0;
  const char* p = url;
  static const char* const kSchemes[] = {"https://", "http://"};
  for (const char* scheme : kSchemes) {
    size_t i = 0;
    while (scheme[i] && (url[i] == scheme[i] || (url[i] >= 'A' && url[i] <= 'Z' && url[i] - 'A' + 'a' == scheme[i]))) i++;
    if (!scheme[i]) {
      p = url + i;
      break;
    }
  }
  if (p == url || *p == ':') return 0;
  for (; *p && *p != '/' && *p != '?' && *p != '#'; p++) {
    char c = *p;
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == ':' ||
                    c == '[' || c == ']';
    if (!ok || n + 1 >= cap) {
      out[0] = '\0';
      return 0;
    }
    out[n++] = c;
  }
  out[n] = '\0';
  return n;
}

// What a poller keeps for ClaimOptions::poll_url: the URL itself when its host can be claimed, else "".
// The claim builders parse the URL, so a stored bare host would make every signed claim fail.
static inline void claimUrlFor(char* out, size_t cap, const char* url) {
  if (!out || cap == 0) return;
  char host[kControlUrlMax];
  if (!url || claimUrlHost(host, sizeof(host), url) == 0 || strlen(url) >= cap) {
    out[0] = '\0';
    return;
  }
  memcpy(out, url, strlen(url) + 1);
}

static const uint32_t kClaimEverySec = 30UL * 60UL;
static const uint32_t kClaimRetrySec = 60;

// Python's json.dumps gets no separators= argument here, so it emits ", " and
// ": ", and its default ensure_ascii escapes non-ASCII. out holds 2 * len + 1.
static inline void toHexLower(char* out, const uint8_t* data, size_t len) {
  static const char kHex[] = "0123456789abcdef";
  for (size_t i = 0; i < len; i++) {
    out[2 * i] = kHex[data[i] >> 4];
    out[2 * i + 1] = kHex[data[i] & 0x0f];
  }
  out[2 * len] = '\0';
}

static inline void toHexUpper(char* out, const uint8_t* data, size_t len) {
  static const char kHex[] = "0123456789ABCDEF";
  for (size_t i = 0; i < len; i++) {
    out[2 * i] = kHex[data[i] >> 4];
    out[2 * i + 1] = kHex[data[i] & 0x0f];
  }
  out[2 * len] = '\0';
}

// Unsigned difference that reads a zero or future stamp as "just now".
static inline uint32_t elapsedSec(uint32_t now, uint32_t then) {
  return now >= then ? now - then : 0;
}

namespace detail {

// Bounded append buffer: refuses the whole write rather than truncating, so a
// short buffer can never publish a half-built payload.
struct Out {
  char*  buf;
  size_t cap;
  size_t len;
  bool   ok;

  Out(char* b, size_t c) : buf(b), cap(c), len(0), ok(b != nullptr && c > 0) {
    if (ok) buf[0] = '\0';
  }

  void raw(const char* s, size_t n) {
    if (!ok) return;
    if (n >= cap - len) {
      ok = false;
      return;
    }
    memcpy(buf + len, s, n);
    len += n;
    buf[len] = '\0';
  }

  void lit(const char* s) { raw(s, strlen(s)); }
  void ch(char c) { raw(&c, 1); }
};

static inline void writeUint(Out& o, uint32_t v) {
  char tmp[10];
  uint8_t n = 0;
  do {
    tmp[n++] = (char)('0' + v % 10);
    v /= 10;
  } while (v);
  while (n) o.ch(tmp[--n]);
}

static inline void write2(Out& o, uint32_t v) {
  o.ch((char)('0' + (v / 10) % 10));
  o.ch((char)('0' + v % 10));
}

static inline void write4(Out& o, uint32_t v) {
  o.ch((char)('0' + (v / 1000) % 10));
  o.ch((char)('0' + (v / 100) % 10));
  o.ch((char)('0' + (v / 10) % 10));
  o.ch((char)('0' + v % 10));
}

static inline void hex(Out& o, const uint8_t* data, size_t len, bool upper) {
  static const char kLower[] = "0123456789abcdef";
  static const char kUpper[] = "0123456789ABCDEF";
  const char* kHex = upper ? kUpper : kLower;
  for (size_t i = 0; i < len; i++) {
    o.ch(kHex[data[i] >> 4]);
    o.ch(kHex[data[i] & 0x0f]);
  }
}

static inline void uEscape(Out& o, uint32_t cp) {
  static const char kHex[] = "0123456789abcdef";
  char tmp[6] = {'\\', 'u', kHex[(cp >> 12) & 0x0f], kHex[(cp >> 8) & 0x0f],
                 kHex[(cp >> 4) & 0x0f], kHex[cp & 0x0f]};
  o.raw(tmp, sizeof(tmp));
}

// UTF-8 code point at p. Malformed input consumes one byte and reports false.
static inline bool utf8Next(const uint8_t*& p, uint32_t& cp) {
  const uint8_t b = *p;
  size_t need;
  if (b < 0x80) {
    cp = b;
    p += 1;
    return true;
  } else if (b >= 0xc2 && b <= 0xdf) {
    need = 2;
    cp = b & 0x1f;
  } else if (b >= 0xe0 && b <= 0xef) {
    need = 3;
    cp = b & 0x0f;
  } else if (b >= 0xf0 && b <= 0xf4) {
    need = 4;
    cp = b & 0x07;
  } else {
    p += 1;
    return false;
  }
  for (size_t i = 1; i < need; i++) {
    if (p[i] == 0 || (p[i] & 0xc0) != 0x80) {
      p += 1;
      return false;
    }
    cp = (cp << 6) | (p[i] & 0x3f);
  }
  p += need;
  if ((need == 3 && cp < 0x800) || (need == 4 && cp < 0x10000) || cp > 0x10ffff) {
    return false;
  }
  return true;
}

static inline void jsonString(Out& o, const char* s) {
  o.ch('"');
  const uint8_t* p = (const uint8_t*)(s ? s : "");
  while (*p) {
    const uint8_t b = *p;
    if (b < 0x20 || b == 0x7f) {
      switch (b) {
        case '\b': o.lit("\\b"); break;
        case '\f': o.lit("\\f"); break;
        case '\n': o.lit("\\n"); break;
        case '\r': o.lit("\\r"); break;
        case '\t': o.lit("\\t"); break;
        default: uEscape(o, b); break;
      }
      p++;
    } else if (b == '"') {
      o.lit("\\\"");
      p++;
    } else if (b == '\\') {
      o.lit("\\\\");
      p++;
    } else if (b < 0x80) {
      o.ch((char)b);
      p++;
    } else {
      uint32_t cp = 0;
      if (!utf8Next(p, cp)) {
        uEscape(o, 0xfffd);  // malformed input: one replacement per bad byte
      } else if (cp <= 0xffff) {
        uEscape(o, cp);
      } else {
        cp -= 0x10000;
        uEscape(o, 0xd800 + (cp >> 10));
        uEscape(o, 0xdc00 + (cp & 0x3ff));
      }
    }
  }
  o.ch('"');
}

// Quarter dB -> tenths, rounded half to even like Python round(x, 1) on the
// exactly representable n / 4.
static inline int32_t snrTenths(int16_t snr_x4) {
  const int32_t n = snr_x4;
  if ((n & 1) == 0) return (n * 5) / 2;
  const int32_t floorTenths = (n * 5 - 1) / 2;
  return (floorTenths & 1) ? floorTenths + 1 : floorTenths;
}

static inline void jsonSnr(Out& o, int16_t snr_x4) {
  int32_t t = snrTenths(snr_x4);
  if (t < 0) {
    o.ch('-');
    t = -t;
  }
  char digits[6];
  uint8_t nd = 0;
  uint32_t ip = (uint32_t)(t / 10);
  do {
    digits[nd++] = (char)('0' + ip % 10);
    ip /= 10;
  } while (ip);
  while (nd) o.ch(digits[--nd]);
  o.ch('.');
  o.ch((char)('0' + t % 10));
}

static inline void jsonTimestamp(Out& o, uint32_t epoch) {
  const uint32_t days = epoch / 86400u;
  const uint32_t sod = epoch % 86400u;
  const int64_t z = (int64_t)days + 719468;
  const int64_t era = z / 146097;
  const uint32_t doe = (uint32_t)(z - era * 146097);
  const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int32_t y = (int32_t)yoe + (int32_t)(era * 400);
  const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const uint32_t mp = (5 * doy + 2) / 153;
  const uint32_t d = doy - (153 * mp + 2) / 5 + 1;
  const uint32_t m = mp < 10 ? mp + 3 : mp - 9;
  const uint32_t year = (uint32_t)(y + (m <= 2 ? 1 : 0));
  write4(o, year);
  o.ch('-');
  write2(o, m);
  o.ch('-');
  write2(o, d);
  o.ch('T');
  write2(o, sod / 3600);
  o.ch(':');
  write2(o, (sod / 60) % 60);
  o.ch(':');
  write2(o, sod % 60);
  // Same shape as the bridge's MQTT timestamps; the clock has whole seconds only.
  o.lit(".000000+00:00");
}

}  // namespace detail

// The bytes a JSON claim's "sig" covers, rebuilt by a verifier from the claim's own fields:
// corescope-claim/v2|<origin_id lower hex>|<poll_url>|<timestamp>|<community>|<accepts_requests>|
//   <request_slots>|<max_slots>|<poll_key lower or "">|<targets, sorted by node_id, comma-joined>
// (booleans as true/false) where each target is
// <node_id lower hex>:<state>:<misses>:<1 if requested, else 0>:<key>:<access or "">.
// Field-based, so it survives a rebroadcaster re-encoding the JSON. Takes poll_url, the opt-in and the
// slot counts from opts, exactly as buildClaimJson writes them. Returns 0 with no host or no max_slots.
static inline size_t buildClaimSigMessage(char* out, size_t cap, const uint8_t observer_pub[kPubKeySize],
                                          uint32_t now_epoch, bool community, const ClaimOptions& opts,
                                          const ClaimNode* nodes, uint8_t count) {
  if (!out || cap == 0 || !observer_pub || opts.max_slots == 0) return 0;
  if (count > kMaxTargets || (count > 0 && !nodes)) return 0;
  char host[kControlUrlMax];
  if (claimUrlHost(host, sizeof(host), opts.poll_url) == 0) return 0;
  uint8_t order[kMaxTargets];
  for (uint8_t i = 0; i < count; i++) order[i] = i;
  // Byte order equals lowercase-hex string order.
  for (uint8_t i = 1; i < count; i++) {
    const uint8_t v = order[i];
    uint8_t j = i;
    while (j > 0 && memcmp(nodes[order[j - 1]].node, nodes[v].node, kPubKeySize) > 0) {
      order[j] = order[j - 1];
      j--;
    }
    order[j] = v;
  }
  detail::Out o(out, cap);
  o.lit("corescope-claim/v2|");
  detail::hex(o, observer_pub, kPubKeySize, false);
  o.ch('|');
  o.lit(host);
  o.ch('|');
  detail::jsonTimestamp(o, now_epoch);
  o.lit(community ? "|true" : "|false");
  o.lit(opts.accepts_requests ? "|true|" : "|false|");
  detail::writeUint(o, claimSlotCount(opts.request_slots));
  o.ch('|');
  detail::writeUint(o, claimSlotCount(opts.max_slots));
  o.ch('|');
  if (opts.poll_key) detail::hex(o, opts.poll_key, kPubKeySize, false);
  o.ch('|');
  for (uint8_t i = 0; i < count; i++) {
    if (i) o.ch(',');
    const ClaimNode& n = nodes[order[i]];
    detail::hex(o, n.node, kPubKeySize, false);
    o.ch(':');
    o.lit(claimStateName(n.state));
    o.ch(':');
    detail::writeUint(o, n.misses);
    o.lit(n.requested ? ":1:" : ":0:");
    o.lit(claimKeyName(claimKeyFor(n)));
    o.ch(':');
    o.lit(accessName(n.access));
  }
  return o.ok ? o.len : 0;
}

static inline size_t buildClaimJson(char* out, size_t cap, const char* origin,
                                    const uint8_t observer_pub[kPubKeySize],
                                    uint32_t now_epoch, const char* plugin_tag,
                                    const char* policy_version, bool community,
                                    const ClaimNode* nodes, uint8_t count,
                                    const ClaimOptions& opts) {
  if (!out || cap == 0 || !observer_pub) return 0;
  if (count > kMaxTargets || (count > 0 && !nodes)) return 0;

  detail::Out o(out, cap);
  o.lit("{\"v\": 2, \"origin\": ");
  detail::jsonString(o, origin);
  o.lit(", \"origin_id\": \"");
  detail::hex(o, observer_pub, kPubKeySize, true);
  o.lit("\", \"timestamp\": \"");
  detail::jsonTimestamp(o, now_epoch);
  o.lit("\", \"plugin\": ");
  detail::jsonString(o, plugin_tag);
  o.lit(", \"policy_version\": ");
  detail::jsonString(o, policy_version);
  o.lit(community ? ", \"community\": true" : ", \"community\": false");
  if (opts.extended) {
    o.lit(opts.accepts_requests ? ", \"accepts_requests\": true" : ", \"accepts_requests\": false");
    o.lit(", \"request_slots\": ");
    detail::writeUint(o, claimSlotCount(opts.request_slots));
    if (opts.max_slots) {
      o.lit(", \"max_slots\": ");
      detail::writeUint(o, claimSlotCount(opts.max_slots));
    }
    if (opts.poll_interval_min) {
      o.lit(", \"poll_interval\": ");
      detail::writeUint(o, opts.poll_interval_min);
    }
    char host[kControlUrlMax];
    if (claimUrlHost(host, sizeof(host), opts.poll_url)) {
      o.lit(", \"poll_url\": ");
      detail::jsonString(o, host);
    }
    if (opts.poll_key) {
      o.lit(", \"poll_key\": \"");
      detail::hex(o, opts.poll_key, kPubKeySize, false);
      o.ch('"');
    }
  }
  o.lit(", \"nodes\": [");
  for (uint8_t i = 0; i < count; i++) {
    const ClaimNode& n = nodes[i];
    if (i) o.lit(", ");
    o.lit("{\"node_id\": \"");
    detail::hex(o, n.node, kPubKeySize, false);
    o.lit("\", \"reply_hops\": ");
    detail::writeUint(o, n.reply_hops);
    o.lit(", \"via\": ");
    if (n.has_via) {
      o.ch('"');
      detail::hex(o, n.via, kPubKeySize, false);
      o.ch('"');
    } else {
      o.lit("null");
    }
    o.lit(", \"key\": \"");
    o.lit(claimKeyName(opts.extended ? claimKeyFor(n) : CLAIM_KEY_SHARED));
    o.lit("\", \"snr\": ");
    if (n.has_snr) {
      detail::jsonSnr(o, n.snr_x4);
    } else {
      o.lit("null");
    }
    if (opts.extended) {
      if (n.requested) o.lit(", \"requested\": true");
      o.lit(", \"state\": ");
      detail::jsonString(o, claimStateName(n.state));
      if (n.access != ACCESS_UNKNOWN) {
        o.lit(", \"access\": ");
        detail::jsonString(o, accessName(n.access));
      }
      o.lit(", \"misses\": ");
      detail::writeUint(o, n.misses);
      o.lit(", \"last_attempt\": ");
      if (n.last_attempt) {
        o.ch('"');
        detail::jsonTimestamp(o, n.last_attempt);
        o.ch('"');
      } else {
        o.lit("null");
      }
      o.lit(", \"last_ok\": ");
      if (n.last_ok) {
        o.ch('"');
        detail::jsonTimestamp(o, n.last_ok);
        o.ch('"');
      } else {
        o.lit("null");
      }
    }
    o.ch('}');
  }
  o.ch(']');
  if (opts.extended && opts.claim_sig) {
    o.lit(", \"sig\": \"");
    detail::hex(o, opts.claim_sig, kClaimSigSize, false);
    o.ch('"');
  }
  o.ch('}');
  return o.ok ? o.len : 0;
}

static inline size_t buildClaimJson(char* out, size_t cap, const char* origin,
                                    const uint8_t observer_pub[kPubKeySize],
                                    uint32_t now_epoch, const char* plugin_tag,
                                    const char* policy_version, bool community,
                                    const ClaimNode* nodes, uint8_t count) {
  return buildClaimJson(out, cap, origin, observer_pub, now_epoch, plugin_tag, policy_version,
                        community, nodes, count, ClaimOptions{});
}

// Sort key for the signature: the route fields, never SNR, so a route or hop
// change is what reorders the hash.
static inline int claimNodeCmp(const ClaimNode& a, const ClaimNode& b) {
  const int c = memcmp(a.node, b.node, kPubKeySize);
  if (c != 0) return c;
  if (a.reply_hops != b.reply_hops) return a.reply_hops < b.reply_hops ? -1 : 1;
  if (a.has_via != b.has_via) return a.has_via ? 1 : -1;
  if (!a.has_via) return 0;
  return memcmp(a.via, b.via, kPubKeySize);
}

static inline uint32_t claimSignature(const ClaimNode* nodes, uint8_t count, bool community,
                                      const ClaimOptions& opts) {
  if (count > kMaxTargets || (count > 0 && !nodes)) return 0;
  uint8_t order[kMaxTargets];
  for (uint8_t i = 0; i < count; i++) order[i] = i;
  for (uint8_t i = 1; i < count; i++) {
    const uint8_t v = order[i];
    int j = i - 1;
    while (j >= 0 && claimNodeCmp(nodes[order[j]], nodes[v]) > 0) {
      order[j + 1] = order[j];
      j--;
    }
    order[j + 1] = v;
  }

  uint32_t h = 2166136261u;
  for (uint8_t i = 0; i < count; i++) {
    const ClaimNode& n = nodes[order[i]];
    for (uint8_t k = 0; k < kPubKeySize; k++) {
      h = (h ^ n.node[k]) * 16777619u;
    }
    h = (h ^ n.reply_hops) * 16777619u;
    h = (h ^ (n.has_via ? 1u : 0u)) * 16777619u;
    if (n.has_via) {
      for (uint8_t k = 0; k < kPubKeySize; k++) {
        h = (h ^ n.via[k]) * 16777619u;
      }
    }
    if (opts.extended) {
      // Urgent states hash apart; every ordinary state shares one value.
      uint8_t urgent = 0;
      if (n.state == CLAIM_STATE_LOGIN_FAILED) urgent = 1;
      else if (n.state == CLAIM_STATE_ADMIN_STOP) urgent = 2;
      h = (h ^ urgent) * 16777619u;
      h = (h ^ claimKeyFor(n)) * 16777619u;
      h = (h ^ (n.requested ? 1u : 0u)) * 16777619u;
    }
    h = (h ^ 0xffu) * 16777619u;
  }
  h = (h ^ (community ? 1u : 0u)) * 16777619u;
  if (opts.extended) {
    h = (h ^ (opts.accepts_requests ? 1u : 0u)) * 16777619u;
    h = (h ^ opts.max_slots) * 16777619u;
    h = (h ^ opts.poll_interval_min) * 16777619u;
    char host[kControlUrlMax];
    claimUrlHost(host, sizeof(host), opts.poll_url);
    for (const char* c = host; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
  }
  return h;
}

static inline uint32_t claimSignature(const ClaimNode* nodes, uint8_t count, bool community) {
  return claimSignature(nodes, count, community, ClaimOptions{});
}

struct ClaimTiming {
  uint32_t sent_at;
  uint32_t tried_at;
  uint32_t signature;
  bool     sent_once;
  bool     last_community;
  bool     last_listed;    // the last claim was a list, not a withdrawal
};

static_assert(sizeof(ClaimTiming) == 16, "last_listed fits the existing word");

// key is mesh_poll::KeyChoice. Zero is KEY_NONE: no polling key, so no node is
// named. An observer that accepts requested targets may publish an empty list.
static inline bool claimMayList(uint8_t key, bool accepts_requests = false) {
  return key != 0 || accepts_requests;
}

// A list already published is taken back by one empty claim, then nothing
// until a polling key is in use again.
static inline bool emptyClaimOwed(const ClaimTiming& t, bool may_list) {
  return !may_list && t.sent_once && t.last_listed;
}

// Every attempt starts the 60 s retry clock, as claims.py does, so a route
// change right after a publish waits for it too. may_list is claimMayList():
// without the right to list, one empty claim retracts a list already sent this
// boot.
static inline bool claimDue(const ClaimTiming& t, uint32_t signature, bool community,
                            bool may_list, uint32_t now) {
  const bool owe_empty = emptyClaimOwed(t, may_list);
  if (!may_list && !owe_empty) return false;  // no key, and no list to take back
  if (!community && !(t.sent_once && t.last_community) && !owe_empty) return false;  // off, and already said so
  const bool changed = signature != t.signature || community != t.last_community ||
                       may_list != t.last_listed;
  if (!changed && elapsedSec(now, t.sent_at) < kClaimEverySec) return false;
  if (elapsedSec(now, t.tried_at) < kClaimRetrySec) return false;
  return true;
}

// listed is true for a snapshot, including an accepted empty one, false only
// for a withdrawal.
static inline void claimSent(ClaimTiming& t, uint32_t signature, bool community, bool listed,
                            uint32_t now) {
  t.sent_at = now;
  t.tried_at = now;
  t.signature = signature;
  t.sent_once = true;
  t.last_community = community;
  t.last_listed = listed;
}

static inline void claimFailed(ClaimTiming& t, uint32_t now) {
  t.tried_at = now;
}

}  // namespace mesh_poll
