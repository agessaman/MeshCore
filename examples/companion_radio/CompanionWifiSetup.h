#pragma once

#include "CompanionWebAuth.h"

// One setup boot owns the radio until a restart. The HTTP handler only queues
// a trial. Association, DHCP and the single flash write run on the mesh loop.
class CompanionWifiSetup {
public:
  static bool enter(bool requested, bool configured, bool enabled, bool ethernetFirst) {
    return requested || (!configured && enabled && !ethernetFirst);
  }

  struct Field {
    const char* data;
    size_t length;
    bool valid(size_t limit) const {
      return data && length <= limit && !memchr(data, 0, length);
    }
  };

  enum class State { Ready, Pending, Joining, Saving, Failed, SaveFailed, Joined };
  State state() const { return _state; }
  bool busy() const {
    return _state == State::Pending || _state == State::Joining || _state == State::Saving || _state == State::Joined;
  }
  const char* ssid() const { return _ssid; }
  const char* password() const { return _password; }

  int submit(uint32_t now, CompanionWebAuth& auth, const char* stored, Field supplied,
             Field name, Field pwd, size_t maxSsid, unsigned& retry) {
    if (busy()) return 409;
    if (!stored[0]) return 503;
    if (!name.valid(maxSsid) || !name.length || name.length >= sizeof(_ssid) ||
        !pwd.valid(sizeof(_password) - 1) || (pwd.length && pwd.length < 8)) return 400;
    using Result = CompanionWebAuth::Result;
    auto result = auth.login(now, stored, supplied.data ? supplied.data : "",
                             supplied.data ? supplied.length : 0, _session, retry);
    if (result != Result::Ok) return result == Result::Denied ? 401 : 429;
    memcpy(_ssid, name.data, name.length);
    _ssid[name.length] = 0;
    memcpy(_password, pwd.data, pwd.length);
    _password[pwd.length] = 0;
    _state = State::Pending;
    return 202;
  }

  void startJoin(uint32_t now) {
    if (_state != State::Pending) return;
    _since = now;
    _state = State::Joining;
  }

  template <class Save>
  void poll(uint32_t now, CompanionWebAuth& auth, bool connected, Save save) {
    if (_state != State::Joining || (!connected && now - _since < 25000)) return;
    _state = State::Failed;
    if (connected) {
      // A password change between submission and DHCP revokes this trial.
      _state = State::SaveFailed;
      if (auth.session(now, _session) == CompanionWebAuth::Result::Ok) {
        _state = State::Saving;
        _state = save() ? State::Joined : State::SaveFailed;
        _since = now;
      }
    }
    auth.logout(_session);
    memset(_password, 0, sizeof(_password));
  }

  bool shouldRestart(uint32_t now, bool temporary, uint32_t started) const {
    if (_state == State::Joined) return now - _since >= 30000;
    return temporary && !busy() && now - started >= 600000;
  }

  template <class Prefs, class Save>
  bool saveCompanion(Prefs& prefs, Save save) const {
    auto enabled = prefs.wifi_enabled;
    prefs.wifi_enabled = 1;
    if (write(prefs.wifi_ssid, prefs.wifi_pwd, save)) return true;
    prefs.wifi_enabled = enabled;
    return false;
  }

  template <class Observer>
  bool saveObserver(Observer& observer) const {
    auto* prefs = observer.getObserverPrefs();
    return write(prefs->wifi_ssid, prefs->wifi_password, [&]() { return observer.saveObserverPrefs(); });
  }

private:
  State _state = State::Ready;
  uint32_t _since = 0;
  char _ssid[33] = {};
  char _password[64] = {};
  CompanionWebAuth::Token _session = {};

  template <size_t N, size_t P, class Save>
  bool write(char (&name)[N], char (&pwd)[P], Save save) const {
    if (_state != State::Saving || strlen(_ssid) >= N || strlen(_password) >= P) return false;
    char oldName[N], oldPwd[P];
    memcpy(oldName, name, N);
    memcpy(oldPwd, pwd, P);
    strcpy(name, _ssid);
    strcpy(pwd, _password);
    if (save()) return true;
    memcpy(name, oldName, N);
    memcpy(pwd, oldPwd, P);
    return false;
  }
};

// One uncompressed IN question, optional EDNS data discarded. TTL zero keeps
// the captive address out of the client's cache when it returns to its LAN.
inline size_t captiveDnsReply(uint8_t (&packet)[300], size_t n, const uint8_t ip[4]) {
  if (n < 17 || n > sizeof(packet) || (packet[2] & 0xf8) || packet[4] || packet[5] != 1) return 0;
  size_t pos = 12;
  while (pos < n && packet[pos] && packet[pos] <= 63) pos += packet[pos] + 1;
  if (pos > 266 || pos + 5 > n || packet[pos] || packet[pos + 3] || packet[pos + 4] != 1) return 0;
  const bool ipv4 = !packet[pos + 1] && packet[pos + 2] == 1;
  packet[2] = 0x84 | (packet[2] & 1);
  packet[3] = 0;
  memset(packet + 6, 0, 6);
  pos += 5;
  if (!ipv4) return pos;
  packet[7] = 1;
  const uint8_t answer[] = {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 0, 0, 4, ip[0], ip[1], ip[2], ip[3]};
  memcpy(packet + pos, answer, sizeof(answer));
  return pos + sizeof(answer);
}
