#pragma once

#include <MeshCore.h>
#include "NtpPacket.h"

#ifndef NTP_SERVER
  #define NTP_SERVER "pool.ntp.org"
#endif

// What the client needs from the platform: DNS, one UDP socket, and entropy.
// See ArduinoNtpNetwork for the ESP32 and nRF52 + RAK13800 implementations.
class NtpNetwork {
public:
  enum class Lookup : uint8_t { Pending, Done, Failed };

  virtual ~NtpNetwork() {}
  // Called repeatedly until it returns Done (ip filled in) or Failed.
  virtual Lookup resolve(const char* host, uint32_t& ip) = 0;
  virtual bool open(uint16_t local_port) = 0;
  virtual bool send(uint32_t ip, uint16_t port, const uint8_t* data, size_t len) = 0;
  // Reads up to cap bytes of the next datagram and drops the rest. Returns the
  // bytes read, or -1 when nothing is waiting.
  virtual int receive(uint8_t* buf, size_t cap, uint32_t& ip, uint16_t& port) = 0;
  virtual void close() = 0;
  virtual void random(uint8_t* buf, size_t len) = 0;
  // Platforms with a separate system clock (ESP32 libc) set it here.
  virtual void setSystemTime(uint32_t epoch, bool allow_backward) {}
};

// Non-blocking NTP client: one validated exchange at a time, driven from loop().
class NtpClient {
public:
  static const uint32_t kMinEpoch = 1735689600UL;  // 2025-01-01
  static const uint32_t kMaxEpoch = 0x7FFFFFFFUL;  // ESP32 time_t is signed 32-bit
  static const uint32_t kSyncIntervalMs = 60UL * 60 * 1000;
  static const uint32_t kFirstRetryMs = 30UL * 1000;
  static const uint32_t kResolveTimeoutMs = 20UL * 1000;
  static const uint32_t kReplyTimeoutMs = 2000;
  static const uint32_t kManualSyncGapMs = 15UL * 1000;
  static const uint32_t kDnsCacheMs = 24UL * 60 * 60 * 1000;

  enum class SyncRequest : uint8_t { Started, Busy, TooSoon };

  NtpClient(NtpNetwork& net, mesh::RTCClock& clock, const char* server = NTP_SERVER)
      : _net(net), _clock(clock), _server(server) {}

  void loop(uint32_t now_ms, bool network_ready);

  // The string must outlive the client. A change cancels any exchange in flight.
  void setServer(const char* server);
  const char* server() const { return _server; }

  // Step backward on every sync, not just the first. For builds whose clock
  // must never run ahead (signed tokens), at the cost of advert ordering.
  void setAlwaysStepBack(bool on) { _always_step_back = on; }

  // Sync as soon as the network allows; this sync may step the clock back.
  SyncRequest requestSync(uint32_t now_ms);

  bool hasSynced() const { return _synced; }
  bool isBusy() const { return _state != State::Idle; }
  uint32_t syncCount() const { return _sync_count; }    // bumps on every applied reply
  uint32_t lastSyncMs() const { return _last_sync_ms; }  // millis() of that reply
  int32_t lastOffset() const { return _last_offset; }   // NTP minus clock, seconds
  const char* lastError() const { return _last_error; } // NULL after a success

  void formatStatus(char* out, size_t size, uint32_t now_ms) const;

  // Handles "ntp" (status) and "ntp sync". Returns false for other commands.
  bool handleCommand(const char* command, char* reply, uint32_t now_ms);

  // Steps forward past a 1 s deadband. Steps backward only when allowed: on
  // the first sync after boot or an explicit "ntp sync", because peers reject
  // adverts whose timestamp goes backward.
  static bool shouldStep(uint32_t current, uint32_t ntp, bool allow_backward) {
    if (ntp > current + 1) return true;
    return allow_backward && current > ntp + 1;
  }

private:
  enum class State : uint8_t { Idle, Resolving, Waiting };

  void startExchange(uint32_t now_ms);
  void finish(uint32_t now_ms, const char* error);
  void apply(uint32_t epoch);
  uint32_t jitter(uint32_t span);

  NtpNetwork& _net;
  mesh::RTCClock& _clock;
  const char* _server;

  State _state = State::Idle;
  bool _network_ready = false;
  bool _synced = false;          // a validated reply has been applied
  bool _manual = false;          // requestSync() pending: allow a backward step
  bool _always_step_back = false;
  uint32_t _sync_count = 0;
  char _synced_from[40] = "";    // server of the last applied reply
  uint32_t _next_due_ms = 0;
  uint32_t _started_ms = 0;      // current step (resolve or exchange) began
  uint32_t _last_attempt_ms = 0;
  bool _attempted = false;
  uint32_t _last_sync_ms = 0;
  int32_t _last_offset = 0;      // NTP minus clock at the last sync, seconds
  bool _offset_left = false;     // clock was ahead and left alone
  uint8_t _failures = 0;
  const char* _last_error = NULL;
  uint32_t _server_ip = 0;
  bool _ip_valid = false;
  uint32_t _resolved_ms = 0;
  NtpPacket::Nonce _nonce = { 0, 0 };
};
