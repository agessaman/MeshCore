#pragma once
#include <stdint.h>

namespace tft480 {
struct Totals {
  uint32_t rx = 0, fwd = 0, drop = 0, crc = 0, rxMs = 0, txMs = 0;
};

struct Window {
  uint32_t rx = 0, fwd = 0, drop = 0, crc = 0, rxPermille = 0, txPermille = 0;
};

// Sample cumulative counters even while asleep. Subtracting endpoints gives
// rolling one-minute rates and hour totals without resetting shared stats.
class History {
  static constexpr int capacity = 241;
  struct Sample { uint32_t time; Totals totals; };
  Sample samples[capacity] = {};
  int head = 0;
  int count = 0;

  const Sample& ago(int i) const { return samples[(head + capacity - i) % capacity]; }

public:
  int size() const { return count; }
  void sample(uint32_t now, const Totals& totals) {
    if (count && now - ago(0).time < 15000) return;
    if (count && now - ago(0).time > 30000) count = 0;
    head = (head + 1) % capacity;
    samples[head] = {now, totals};
    if (count < capacity) ++count;
  }
  Window window(int offset, int span) const {
    Window result;
    if (offset < 0 || span <= 0 || offset >= count - 1) return result;
    const auto& end = ago(offset);
    const auto& start = ago(offset + span < count ? offset + span : count - 1);
    const auto& a = end.totals;
    const auto& b = start.totals;
    result.rx = a.rx - b.rx;
    result.fwd = a.fwd - b.fwd;
    result.drop = a.drop - b.drop;
    result.crc = a.crc - b.crc;
    // Normalize airtime to tenths of one percent over actual elapsed time.
    uint32_t elapsed = end.time - start.time;
    result.rxPermille = (uint64_t)(a.rxMs - b.rxMs) * 1000 / elapsed;
    result.txPermille = (uint64_t)(a.txMs - b.txMs) * 1000 / elapsed;
    return result;
  }
};
}  // namespace tft480
