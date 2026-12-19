#pragma once

#include "BaseSerialInterface.h"

#ifdef COMPANION_EXCLUSIVE_SESSION
  #include "CompanionSessionPolicy.h"
#endif

#ifndef MAX_INTERFACES
  // ble, usb, wifi, ethernet
  #define MAX_INTERFACES 4
#endif

enum class InterfaceType : uint8_t {
  NONE,
  Bluetooth,
  USB,
  WiFi,
  Ethernet,
  HardwareSerial,
  WebSocket
};

class MultiSerialInterface : public BaseSerialInterface {
private:

  struct RegisteredInterface {
    InterfaceType type = InterfaceType::NONE;
    BaseSerialInterface* instance = nullptr;
  };

  bool _enabled = false;
  RegisteredInterface _interfaces[MAX_INTERFACES] = {};

#ifdef COMPANION_EXCLUSIVE_SESSION
  using Session = CompanionSessionPolicy<MAX_INTERFACES>;
  mutable Session _session;

  BaseSerialInterface* owner() const {
    int slot = _session.owner();
    if (slot < 0) return nullptr;
    auto* iface = _interfaces[slot].instance;
    _session.refresh(iface->isEnabled() && iface->isConnected(), iface->connectionGeneration(), millis());
    return _session.owner() < 0 ? nullptr : iface;
  }
#endif

public:
#ifdef COMPANION_EXCLUSIVE_SESSION
  uint32_t sessionGeneration() const override {
    owner();
    return _session.sessionGeneration();
  }

  void releaseSession() override { _session.release(); }
#endif

  bool addInterface(InterfaceType type, BaseSerialInterface* iface) {
    // make sure an interface was provided
    if(iface == nullptr){
      return false;
    }

    // put it in the first free slot
    for(int i = 0; i < MAX_INTERFACES; i++){
      if(_interfaces[i].instance == nullptr){
        _interfaces[i].instance = iface;
        _interfaces[i].type = type;
        return true;
      }
    }

    // no free slots available
    return false;
  }

  bool removeInterface(BaseSerialInterface* iface) {
    // make sure an interface was provided
    if(iface == nullptr){
      return false;
    }

    // find and remove interface
    for(int i = 0; i < MAX_INTERFACES; i++){
      if(_interfaces[i].instance == iface){
#ifdef COMPANION_EXCLUSIVE_SESSION
        _session.remove(i);
#endif
        _interfaces[i] = {};
        return true;
      }
    }

    // interface not found
    return false;
  }

  void enableBluetooth() {
    for(auto iface : _interfaces){
      if(iface.instance && iface.type == InterfaceType::Bluetooth){
        iface.instance->enable();
      }
    }
  }

  void disableBluetooth() {
    for(auto iface : _interfaces){
      if(iface.instance && iface.type == InterfaceType::Bluetooth){
        iface.instance->disable();
      }
    }
  }

  bool isBluetoothEnabled() {
    for(auto iface : _interfaces){
      if(iface.instance && iface.type == InterfaceType::Bluetooth){
        return iface.instance->isEnabled();
      }
    }
    return false; 
  }

  // enable all interfaces
  void enable() override {
    _enabled = true;
    for(auto iface : _interfaces){
      if(iface.instance){
        iface.instance->enable();
      }
    }
  }

  // disable all interfaces
  void disable() override {
    _enabled = false;
#ifdef COMPANION_EXCLUSIVE_SESSION
    _session.release();
#endif
    for(auto iface : _interfaces){
      if(iface.instance){
        iface.instance->disable();
      }
    }
  }

  bool isEnabled() const override { 
    return _enabled; 
  }

  bool isConnected() const override {
    // not connected when disabled
    if(!_enabled){
      return false;
    }
    
#ifdef COMPANION_EXCLUSIVE_SESSION
    return owner() != nullptr;
#else
    // check if any interface is connected
    for(auto iface : _interfaces){
      if(iface.instance && iface.instance->isConnected()) {
        return true;
      }
    }

    // nothing connected
    return false;
#endif
  }

  // loop all interfaces
  void loop() override {
    for(auto iface : _interfaces){
      if(iface.instance){
        iface.instance->loop();
      }
    }
  }

  bool isWriteBusy() const override {
    // not busy when disabled
    if(!_enabled){
      return false;
    }

#ifdef COMPANION_EXCLUSIVE_SESSION
    auto* iface = owner();
    return iface && iface->isWriteBusy();
#else
    // check if any interface is busy
    for(auto iface : _interfaces){
      if(iface.instance && iface.instance->isEnabled() && iface.instance->isWriteBusy()){
        return true;
      }
    }

    // nothing busy
    return false;
#endif
  }

  size_t writeFrame(const uint8_t src[], size_t len) override {
    // don't write when disabled or nothing provided
    if(!_enabled || len == 0){
      return 0;
    }

#ifdef COMPANION_EXCLUSIVE_SESSION
    auto* iface = owner();
    return iface ? iface->writeFrame(src, len) : 0;
#else
    // write frame to all enabled interfaces
    bool allSuccessful = true;
    for(auto iface : _interfaces){
      if(iface.instance && iface.instance->isEnabled()){
        if(iface.instance->writeFrame(src, len) != len){
          allSuccessful = false;
        }
      }
    }

    // report success if all writes completed successfully
    return allSuccessful ? len : 0;
#endif
  }

  size_t checkRecvFrame(uint8_t dest[]) override {
    // don't read when disabled
    if(!_enabled){
      return 0;
    }

#ifdef COMPANION_EXCLUSIVE_SESSION
    // Poll the owner first so TCP can detect disconnects before other peers claim.
    const int first = owner() ? _session.owner() : 0;
    size_t accepted = 0;
    uint8_t discard[MAX_FRAME_SIZE];
    for (int i = 0; i < MAX_INTERFACES; ++i) {
      const int slot = (first + i) % MAX_INTERFACES;
      const auto& entry = _interfaces[slot];
      auto* iface = entry.instance;
      if (!iface || !iface->isEnabled()) continue;

      const uint32_t before = iface->connectionGeneration();
      const size_t len = iface->checkRecvFrame(accepted ? discard : dest);
      if (slot == first) owner();
      const uint32_t generation = iface->connectionGeneration();
      if (entry.type != InterfaceType::WiFi && before != generation) continue;

      const bool idleRelease = entry.type == InterfaceType::USB || entry.type == InterfaceType::HardwareSerial;
      auto decision = _session.receive(slot, iface->isConnected(), generation, idleRelease, millis(),
                                       len > 0 && len <= MAX_FRAME_SIZE);
      if (decision == Session::Decision::Accept) {
        accepted = len;
      } else if (_session.owner() >= 0 && _session.owner() != slot) {
        if (decision == Session::Decision::NotifyBusy) iface->onSessionBusy();
        // Drain a burst without letting a continuous sender monopolize the loop.
        for (int n = 1; len && n < 8; ++n) {
          if (!iface->checkRecvFrame(discard)) break;
        }
      }
    }
    return accepted;
#else
    // try to read a frame from any enabled interface
    for(auto iface : _interfaces){
      if(iface.instance && iface.instance->isEnabled()){
        size_t frameSize = iface.instance->checkRecvFrame(dest);
        if(frameSize > 0){
          return frameSize; 
        }
      }
    }

    // no frame received
    return 0;
#endif
  }

};
