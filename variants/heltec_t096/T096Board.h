#pragma once

#include <MeshCore.h>
#include <Arduino.h>
#include <helpers/NRF52Board.h>
#include <helpers/RefCountedDigitalPin.h>
#include <helpers/KeyValueStore.h>
#include "LoRaFEMControl.h"
#include <helpers/nrf52/FemRxpsGateNrf.h> // PowerSaving variant

class T096Board : public NRF52BoardDCDC {
  KeyValueStore* _prefs = NULL;

  // PowerSaving variant
  FemRxpsGateNrf fem_rxps_gate{P_LORA_BUSY, P_LORA_KCT8103L_PA_CTX};

protected:
#ifdef NRF52_POWER_MANAGEMENT
  void initiateShutdown(uint8_t reason) override;
#endif
  void variant_shutdown();

  bool setLoRaFemLnaEnabled(bool enable);
  bool isLoRaFemLnaEnabled() const;

public:
  RefCountedDigitalPin periph_power;
  LoRaFEMControl loRaFEMControl;

  T096Board() :periph_power(PIN_VEXT_EN,PIN_VEXT_EN_ACTIVE), NRF52Board("T096_OTA") {}
  void begin();
  void attachDynamicPrefs(KeyValueStore* prefs);
  bool handleCommand(const char* command, uint32_t sender_timestamp, char* reply) override;

  void onBeforeTransmit(void) override;
  void onAfterTransmit(void) override;
  uint16_t getBattMilliVolts() override;
  const char* getManufacturerName() const override ;

  // PowerSaving variant
  void shutdownPeripherals() override;
  FemRxpsGateNrf& femRxpsGate() { return fem_rxps_gate; }
  void onBeforeLightSleep() override;
  void onAfterLightSleep() override;
};
