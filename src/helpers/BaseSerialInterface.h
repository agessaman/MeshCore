#pragma once

#include <Arduino.h>

#include "FrameSize.h"

class BaseSerialInterface {
protected:
  BaseSerialInterface() { }

public:
  virtual void enable() = 0;
  virtual void disable() = 0;
  virtual bool isEnabled() const = 0;

  virtual bool isConnected() const = 0;
  virtual void loop() {};

  virtual bool isWriteBusy() const = 0;
  virtual size_t writeFrame(const uint8_t src[], size_t len) = 0;
  virtual size_t checkRecvFrame(uint8_t dest[]) = 0;

  // Changes whenever the transport's peer changes (reconnect or a replaced client).
  virtual uint32_t connectionGeneration() const { return 0; }
#ifdef COMPANION_EXCLUSIVE_SESSION
  virtual uint32_t sessionGeneration() const { return connectionGeneration(); }
  virtual void releaseSession() { }
#endif
  // Another transport holds the exclusive companion session; reject the peer if possible.
  virtual void onSessionBusy() { }
};
