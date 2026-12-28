#pragma once

#include <cstddef>
#include <cstdint>

// Tests subclass this to stand in for a device on the bus.
class TwoWire {
public:
  virtual ~TwoWire() = default;
  virtual void beginTransmission(uint8_t addr) = 0;
  virtual size_t write(uint8_t value) = 0;
  virtual uint8_t endTransmission() = 0;
  virtual uint8_t requestFrom(uint8_t addr, uint8_t count) = 0;
  virtual int read() = 0;
};
