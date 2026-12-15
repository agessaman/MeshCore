#pragma once

#include "Canvas.h"
#include <Packet.h>
#include <stdio.h>

namespace tft480 {
struct WirePayload {
  const char* label;
  char text[48];
};

// Show only fields visible before decryption or signature verification.
inline WirePayload wirePayload(uint8_t type, const uint8_t* data, int len) {
  if (!len) return WirePayload{"PAYLOAD", "NO PAYLOAD"};
  WirePayload out = {"PAYLOAD", "RAW  /  SEE BYTES"};
  if (!data || len < 0 || len > MAX_PACKET_PAYLOAD) return out;
  auto encrypted = [len](int prefix) {
    int bytes = len - prefix - CIPHER_MAC_SIZE;
    return bytes > 0 && bytes % CIPHER_BLOCK_SIZE == 0;
  };
  switch (type) {
    case PAYLOAD_TYPE_REQ:
    case PAYLOAD_TYPE_RESPONSE:
    case PAYLOAD_TYPE_TXT_MSG:
    case PAYLOAD_TYPE_PATH:
      if (!encrypted(2)) break;
      out.label = "HASHES  /  ENCRYPTED";
      snprintf(out.text, sizeof(out.text), "SRC #%02X  >  DST #%02X", data[1], data[0]);
      break;
    case PAYLOAD_TYPE_GRP_TXT:
    case PAYLOAD_TYPE_GRP_DATA:
      if (!encrypted(1)) break;
      out.label = "GROUP  /  ENCRYPTED";
      snprintf(out.text, sizeof(out.text), "CHANNEL #%02X", data[0]);
      break;
    case PAYLOAD_TYPE_ANON_REQ:
      if (!encrypted(1 + PUB_KEY_SIZE)) break;
      out.label = "DESTINATION HASH  /  ENCRYPTED";
      snprintf(out.text, sizeof(out.text), "ANON  >  DST #%02X", data[0]);
      break;
    case PAYLOAD_TYPE_ACK:
      if (len < 4) break;
      out.label = "ACK BYTES";
      snprintf(out.text, sizeof(out.text), "ACK  %02X%02X%02X%02X",
               data[0], data[1], data[2], data[3]);
      break;
    case PAYLOAD_TYPE_ADVERT: {
      // AdvertDataHelpers layout. The optional fields precede the unterminated name.
      int i = PUB_KEY_SIZE + 4 + SIGNATURE_SIZE;
      if (len <= i || len - i > MAX_ADVERT_DATA_SIZE) break;
      uint8_t flags = data[i++];
      if (flags & 0x10) i += 8;  // latitude and longitude
      if (flags & 0x20) i += 2;  // feature 1
      if (flags & 0x40) i += 2;  // feature 2
      if (i > len) break;
      static const char* roles[] = {"NODE", "CHAT", "REPEATER", "ROOM", "SENSOR"};
      int role = flags & 15;
      const char* kind = roles[role <= 4 ? role : 0];
      if (flags & 0x80) {
        int start = snprintf(out.text, sizeof(out.text), "%s  /  ", kind);
        if (copyCells(out.text+start, sizeof(out.text)-start-1,
                      reinterpret_cast<const char*>(data+i), len-i)) {
          out.label = "ADVERTISED NAME";
          break;
        }
      }
      out.label = "ADVERTISED ROLE  /  KEY PREFIX";
      snprintf(out.text, sizeof(out.text), "%s  /  #%02X", kind, data[0]);
      break;
    }
    case PAYLOAD_TYPE_TRACE: {
      // Trace route entries follow the tag, auth code and flags, separate from the SNRs.
      if (len < 9) break;
      int width = 1 << (data[8] & 3);
      if ((len-9) % width) break;
      out.label = "TRACE ROUTE  /  HASH WIDTH";
      int count = (len-9)/width;
      snprintf(out.text, sizeof(out.text), "%d HASH%s  /  %d B EACH",
               count, count == 1 ? "" : "ES", width);
      break;
    }
  }
  return out;
}
}  // namespace tft480
