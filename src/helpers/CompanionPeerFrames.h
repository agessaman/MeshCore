#pragma once

#include "FrameQueue.h"

// The transport holds its peer lock through transitions, reads, and sends.
template <size_t Capacity>
class CompanionPeerFrames {
public:
  FrameQueue<Capacity> receive;
  FrameQueue<Capacity> send;
  uint32_t generation = 0;

  void transition() {
    ++generation;
    receive.clear();
    send.clear();
    _received = false;
    _used = 0;
  }

  size_t read(uint8_t* dest) {
    size_t len = receive.pop(dest);
    if (len) _received = true;
    return len;
  }

  bool write(const uint8_t* data, size_t len) {
#ifdef COMPANION_EXCLUSIVE_SESSION
    // A peer may change after the manager checks ownership.
    if (!_received) return false;
#endif
    return send.push(data, len);
  }

  size_t used() const { return _used; }
  void cancel() { _used = 0; }

  bool append(const uint8_t* data, size_t len) {
    if (len > MAX_FRAME_SIZE - _used) return false;
    if (len) memcpy(_partial + _used, data, len);
    _used += len;
    return true;
  }

  bool finish() {
    bool queued = receive.push(_partial, _used);
    cancel();
    return queued;
  }

private:
  uint8_t _partial[MAX_FRAME_SIZE];
  size_t _used = 0;
  bool _received = false;
};
