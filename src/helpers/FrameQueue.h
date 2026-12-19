#pragma once

#include "FrameSize.h"
#include <stdint.h>
#include <string.h>

// Callers synchronize access, including the lifetime of the front frame.
template <size_t Capacity>
class FrameQueue {
  static_assert(Capacity > 0, "A frame queue needs at least one slot");
  static_assert(MAX_FRAME_SIZE <= UINT8_MAX, "Frame length must fit in one byte");

public:
  struct Frame {
    uint8_t len;
    uint8_t buf[MAX_FRAME_SIZE];
  };

  bool full() const { return _count == Capacity; }
  size_t size() const { return _count; }
  void clear() { _head = _count = 0; }

  bool push(const uint8_t* src, size_t len) {
    if (!src || !len || len > MAX_FRAME_SIZE || full()) return false;
    Frame& frame = _frames[(_head + _count) % Capacity];
    frame.len = len;
    memcpy(frame.buf, src, len);
    ++_count;
    return true;
  }

  const Frame* front() const { return _count ? &_frames[_head] : nullptr; }

  size_t pop(uint8_t* dest = nullptr) {
    const Frame* frame = front();
    if (!frame) return 0;
    if (dest) memcpy(dest, frame->buf, frame->len);
    _head = (_head + 1) % Capacity;
    --_count;
    return frame->len;
  }

private:
  Frame _frames[Capacity];
  size_t _head = 0;
  size_t _count = 0;
};
