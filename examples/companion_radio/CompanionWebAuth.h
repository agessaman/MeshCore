#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

class CompanionWebAuth {
public:
  using Random = uint32_t (*)();
  static constexpr unsigned TicketSeconds = 30;
  static constexpr unsigned MaxPassword = 64;
  using Token = char[33];

  explicit CompanionWebAuth(Random random) : _random(random) {}

  static bool allowedOrigin(const char* origin, const char* host, unsigned port,
                            const char* extra = nullptr, bool allowAny = false) {
    if (allowAny) return true;
    if (!origin || !*origin) return false;
    if (extra && strcmp(origin, extra) == 0) return true;
    if (!host || !*host || strncmp(origin, "http://", 7) != 0) return false;
    // Strip the WebSocket port without splitting a bracketed IPv6 address.
    const char* end = *host == '[' ? strchr(host, ']') : host + strcspn(host, ":");
    if (!end || end == host) return false;
    if (*host == '[') ++end;
    if (*end && (*end != ':' || !end[1] || end[1 + strspn(end + 1, "0123456789")])) return false;
    size_t len = end - host;
    if (strcspn(host, "/?#@ \\\t") < len || strncmp(origin + 7, host, len) != 0) return false;
    const char* suffix = origin + 7 + len;
    char expected[12];
    snprintf(expected, sizeof(expected), ":%u", port);
    return !*suffix || strcmp(suffix, expected) == 0;
  }

  static bool cookie(const char* header, Token& value) {
    while (header && *header) {
      header += strspn(header, " \t");
      size_t len = strcspn(header, ";");
      if (len == 43 && strncmp(header, "mc_session=", 11) == 0) {
        memcpy(value, header + 11, 32);
        value[32] = 0;
        return true;
      }
      header += len;
      if (*header) ++header;
    }
    value[0] = 0;
    return false;
  }

  void expire(uint32_t now) {
    for (auto& session : _sessions) {
      if (session.id[0] && now - session.time >= 86400000UL) revoke(session);
    }
    for (auto& ticket : _tickets) {
      if (now - ticket.time >= TicketSeconds * 1000) ticket.id[0] = 0;
    }
    if (_lockMs && now - _lockedAt >= _lockMs) _lockMs = 0;
  }

  // Stored passwords are zero-padded to MaxPassword + 1 bytes.
  bool login(uint32_t now, const char* stored, const char* supplied, size_t length,
             Token& id, unsigned& retry) {
    expire(now);
    if (!_lockMs) {
      char candidate[MaxPassword + 1] = {};
      if (length >= 8 && length <= MaxPassword && !memchr(supplied, 0, length)) {
        memcpy(candidate, supplied, length);
      }
      volatile unsigned diff = !stored[0];
      for (size_t i = 0; i < sizeof(candidate); ++i) diff |= stored[i] ^ candidate[i];
      if (!diff) {
        _failures = 0;
        Session& session = oldest(_sessions, now);
        revoke(session);
        issue(session, now, id);
        retry = 0;
        return true;
      }
      if (_failures < 9) ++_failures;
      if (_failures >= 5) {
        _lockedAt = now;
        _lockMs = _failures == 9 ? 300000UL : 30000UL << (_failures - 5);
      }
    }
    retry = _lockMs ? (_lockMs - (now - _lockedAt) + 999) / 1000 : 0;
    return false;
  }

  bool session(uint32_t now, const char* id, Token* ticket = nullptr) {
    expire(now);
    for (auto& session : _sessions) {
      if (session.id[0] && strcmp(id, session.id) == 0) {
        session.time = now;
        if (ticket) {
          Ticket& entry = oldest(_tickets, now);
          entry.owner = &session;
          issue(entry, now, *ticket);
        }
        return true;
      }
    }
    return false;
  }

  bool consume(uint32_t now, const char* id) {
    expire(now);
    for (auto& ticket : _tickets) {
      if (ticket.id[0] && strcmp(id, ticket.id) == 0) {
        ticket.id[0] = 0;
        ticket.owner->time = now;
        return true;
      }
    }
    return false;
  }

  void logout(const char* id) {
    for (auto& session : _sessions) {
      if (session.id[0] && strcmp(id, session.id) == 0) revoke(session);
    }
  }

  void reset() {
    for (auto& session : _sessions) revoke(session);
    _failures = _lockMs = 0;
  }

private:
  struct Session {
    Token id;
    uint32_t time;
  };
  struct Ticket : Session {
    Session* owner;
  };
  Session _sessions[4] = {};
  Ticket _tickets[4] = {};
  Random _random;
  unsigned _failures = 0;
  uint32_t _lockedAt = 0, _lockMs = 0;

  void revoke(Session& session) {
    session.id[0] = 0;
    for (auto& ticket : _tickets) {
      if (ticket.owner == &session) ticket.id[0] = 0;
    }
  }

  template<class Entry, size_t N>
  static Entry& oldest(Entry (&entries)[N], uint32_t now) {
    Entry* result = entries;
    for (auto& entry : entries) {
      if (!entry.id[0]) return entry;
      if (now - entry.time > now - result->time) result = &entry;
    }
    return *result;
  }

  void issue(Session& entry, uint32_t now, Token& id) {
    for (unsigned i = 0; i < 32; i += 8) {
      snprintf(id + i, 9, "%08lx", (unsigned long)_random());
    }
    memcpy(entry.id, id, sizeof(id));
    entry.time = now;
  }
};
