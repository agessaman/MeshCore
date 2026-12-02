#include "NtpClient.h"

#include <stdio.h>
#include <string.h>

void NtpClient::loop(uint32_t now_ms, bool network_ready) {
  if (!network_ready) {
    if (_state == State::Waiting) _net.close();
    _state = State::Idle;
    _network_ready = false;
    return;
  }
  // Sync soon after any reconnect; this also keeps a deadline that went stale
  // during a long outage from looking like a future one after millis() wraps.
  if (!_network_ready && (!_attempted || now_ms - _last_attempt_ms >= kFirstRetryMs)) {
    _next_due_ms = now_ms;
  }
  _network_ready = true;

  switch (_state) {
    case State::Idle:
      if (_attempted && (int32_t)(now_ms - _next_due_ms) < 0) return;
      _started_ms = _last_attempt_ms = now_ms;
      _attempted = true;
      // Reuse the last address while it keeps answering, so DNS (which blocks
      // on nRF52) runs about once a day rather than every sync.
      if (_ip_valid && now_ms - _resolved_ms < kDnsCacheMs) {
        startExchange(now_ms);
        return;
      }
      _state = State::Resolving;
      // fall through

    case State::Resolving:
      switch (_net.resolve(_server, _server_ip)) {
        case NtpNetwork::Lookup::Done:
          _ip_valid = true;
          _resolved_ms = now_ms;
          startExchange(now_ms);
          break;
        case NtpNetwork::Lookup::Failed:
          finish(now_ms, "DNS failed");
          break;
        case NtpNetwork::Lookup::Pending:
          if (now_ms - _started_ms >= kResolveTimeoutMs) finish(now_ms, "DNS timeout");
          break;
      }
      return;

    case State::Waiting:
      // Drain a few datagrams per call; a rejected one does not end the wait.
      for (int i = 0; i < 4 && now_ms - _started_ms < kReplyTimeoutMs; i++) {
        uint8_t buf[NtpPacket::kSize];
        uint32_t ip = 0;
        uint16_t port = 0;
        int len = _net.receive(buf, sizeof(buf), ip, port);
        if (len < 0) break;
        NtpPacket::Result r = NtpPacket::validate(buf, (size_t)len,
            ip == _server_ip && port == NtpPacket::kPort, _nonce, kMinEpoch, kMaxEpoch);
        if (r.reject == NtpPacket::kAccepted) {
          apply(r.epoch);
          finish(now_ms, NULL);
          return;
        }
        _last_error = NtpPacket::rejectReason(r.reject);
      }
      if (now_ms - _started_ms >= kReplyTimeoutMs) finish(now_ms, _last_error ? _last_error : "no reply");
      return;
  }
}

void NtpClient::startExchange(uint32_t now_ms) {
  _net.random((uint8_t*)&_nonce, sizeof(_nonce));
  if (_nonce.seconds == 0 && _nonce.fraction == 0) _nonce.fraction = 1;

  uint16_t port;
  _net.random((uint8_t*)&port, sizeof(port));
  port = 49152 + (port % 16384);  // ephemeral range, new per exchange
  if (!_net.open(port)) {
    finish(now_ms, "no socket");
    return;
  }

  uint8_t req[NtpPacket::kSize];
  NtpPacket::buildRequest(req, _nonce);
  if (!_net.send(_server_ip, NtpPacket::kPort, req, sizeof(req))) {
    _net.close();
    finish(now_ms, "send failed");
    return;
  }
  _last_error = NULL;
  _started_ms = now_ms;
  _state = State::Waiting;
}

void NtpClient::finish(uint32_t now_ms, const char* error) {
  if (_state == State::Waiting) _net.close();
  _state = State::Idle;
  _last_error = error;
  if (error) _ip_valid = false;  // look the name up again next time

  uint32_t delay;
  if (error == NULL) {
    _failures = 0;
    _manual = false;
    _last_sync_ms = now_ms;
    delay = kSyncIntervalMs;
  } else {
    // 30 s, 60 s, 120 s ... capped at the sync interval.
    delay = kFirstRetryMs << (_failures < 7 ? _failures : 7);
    if (delay > kSyncIntervalMs) delay = kSyncIntervalMs;
    if (_failures < 255) _failures++;
  }
  _next_due_ms = now_ms + delay + jitter(delay / 8);
}

void NtpClient::apply(uint32_t epoch) {
  const bool allow_backward = !_synced || _manual || _always_step_back;
  const uint32_t current = _clock.getCurrentTime();
  const bool step = shouldStep(current, epoch, allow_backward);
  _last_offset = (int32_t)(epoch - current);
  _offset_left = !step && _last_offset < -1;

  _net.setSystemTime(epoch, allow_backward);
  // The RTCClock may be the system clock itself, already set just above.
  if (step && _clock.getCurrentTime() != epoch) _clock.setCurrentTime(epoch);

  strncpy(_synced_from, _server, sizeof(_synced_from) - 1);
  _synced_from[sizeof(_synced_from) - 1] = 0;
  _synced = true;
  _sync_count++;
}

void NtpClient::setServer(const char* server) {
  // Always restarts, even for the same pointer: callers may edit a buffer in place.
  _server = (server == NULL || server[0] == 0) ? NTP_SERVER : server;
  if (_state == State::Waiting) _net.close();
  _state = State::Idle;
  _ip_valid = false;
  _failures = 0;
  _last_error = NULL;
  _attempted = false;  // due on the next loop()
}

NtpClient::SyncRequest NtpClient::requestSync(uint32_t now_ms) {
  if (_state != State::Idle) return SyncRequest::Busy;
  if (_attempted && now_ms - _last_attempt_ms < kManualSyncGapMs) return SyncRequest::TooSoon;
  _manual = true;
  _next_due_ms = now_ms;
  return SyncRequest::Started;
}

uint32_t NtpClient::jitter(uint32_t span) {
  if (span == 0) return 0;
  uint32_t r;
  _net.random((uint8_t*)&r, sizeof(r));
  return r % span;
}

static void formatAge(char* out, size_t size, uint32_t ms) {
  uint32_t s = ms / 1000;
  if (s < 120) snprintf(out, size, "%lus", (unsigned long)s);
  else if (s < 7200) snprintf(out, size, "%lum", (unsigned long)(s / 60));
  else snprintf(out, size, "%luh", (unsigned long)(s / 3600));
}

void NtpClient::formatStatus(char* out, size_t size, uint32_t now_ms) const {
  char age[12];
  if (_synced) {
    formatAge(age, sizeof(age), now_ms - _last_sync_ms);
    int n = snprintf(out, size, "NTP: synced %s ago via %s, offset %+lds", age, _synced_from,
                     (long)_last_offset);
    if (_offset_left && n > 0 && (size_t)n < size) {
      n += snprintf(out + n, size - n, " (ahead; 'ntp sync' to step back)");
    }
    if (_last_error && n > 0 && (size_t)n < size) snprintf(out + n, size - n, ", last try: %s", _last_error);
  } else if (!_network_ready) {
    snprintf(out, size, "NTP: waiting for network");
  } else if (_state != State::Idle) {
    snprintf(out, size, "NTP: syncing with %s", _server);
  } else if (_last_error) {
    snprintf(out, size, "NTP: not synced, %s: %s", _server, _last_error);
  } else {
    snprintf(out, size, "NTP: not synced yet");
  }
}

bool NtpClient::handleCommand(const char* command, char* reply, uint32_t now_ms) {
  if (strcmp(command, "ntp sync") == 0) {
    switch (requestSync(now_ms)) {
      case SyncRequest::Busy:    strcpy(reply, "NTP: sync in progress"); break;
      case SyncRequest::TooSoon: strcpy(reply, "NTP: try again shortly"); break;
      case SyncRequest::Started:
        strcpy(reply, _network_ready ? "OK - NTP sync started" : "OK - NTP sync once network is up");
        break;
    }
    return true;
  }
  if (strcmp(command, "ntp") == 0 || strcmp(command, "ntp status") == 0) {
    formatStatus(reply, 160, now_ms);  // the CLI reply buffer is 160 bytes
    return true;
  }
  return false;
}
