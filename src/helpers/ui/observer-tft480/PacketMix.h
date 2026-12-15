#pragma once
#include <stdint.h>

namespace tft480 {
enum Bucket : uint8_t { Advert, Group, TextMessage, Ack, Path, Request, TracePacket, Other, All };

// Indexed by the payload nibble in Packet.h, including reserved values.
inline Bucket bucket(uint8_t type) {
  static constexpr Bucket types[] = {
    Request, Request, TextMessage, Ack, Advert, Group, Other, Request,
    Path, TracePacket, Other, Other, Other, Other, Other, Other
  };
  return type < 16 ? types[type] : Other;
}

inline const char* abbreviation(Bucket b) {
  static const char* const names[] = {"ADV", "GRP", "TXT", "ACK", "PTH", "REQ", "TRC", "OTH", "ALL"};
  return names[b];
}

struct PacketMix {
  uint32_t counts[All] = {};
  uint32_t total = 0;
};
}  // namespace tft480
