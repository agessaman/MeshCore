// MeshSmith/MeshCore, meshsmith-v1.18.0-r1 (EtherMesh 1W)
#pragma once

#include <helpers/ESP32Board.h>

class EtherMeshBoard : public ESP32Board {
public:
  // Ethernet stays up even when OTA teardown clears ESP32Board's sleep inhibit.
  void sleep(uint32_t) override { delay(1); }
  bool startEthernet(const char* hostname);
  const char* getManufacturerName() const override {
    return "EtherMesh-1W";
  }
};
