// PowerSaving variant
// FEM.RXPS for nRF52 boards: bypass the FEM LNA while the SX1262 sleeps in its RX duty cycle (RXPS).
// Same idea as the ESP32 FemRxpsGate, where the ULP does it: while the MCU waits in
// NRF52Board::sleep(), GPIOTE + PPI mirror BUSY onto CTX in hardware, without the CPU.
//   BUSY high (radio asleep) -> CTX high (LNA bypass), BUSY low -> CTX low (LNA on).
// Started before each wait and stopped after it, so CTX is always the CPU's while it runs
// (TX, SPI commands). No debounce is needed: no SPI command runs during the wait.
#pragma once

#if defined(NRF52_PLATFORM)

#include <Arduino.h>
#include <nrf.h>
#include <nrf_soc.h>
#include <MeshCore.h>
#include <helpers/KeyValueStore.h>

#ifdef GPIOTE_CONFIG_PORT_Msk
  #define FEM_GPIOTE_PIN_Msk (GPIOTE_CONFIG_PSEL_Msk | GPIOTE_CONFIG_PORT_Msk)
#else
  #define FEM_GPIOTE_PIN_Msk GPIOTE_CONFIG_PSEL_Msk
#endif

class FemRxpsGateNrf {
  // GPIOTE channels from the top (attachInterrupt() takes free ones from the bottom) and an
  // application PPI channel below the ones the SoftDevice reserves.
  static constexpr uint8_t GPIOTE_CH_BUSY = 7;
  static constexpr uint8_t GPIOTE_CH_CTX = 6;
  static constexpr uint8_t PPI_CH = 15;

  const uint32_t busy_pin;   // nRF pin numbers (port * 32 + pin)
  const uint32_t ctx_pin;
  KeyValueStore* _prefs = nullptr;
  bool fem_rxps = true;
  bool fem_rxps_active = false;
  bool fem_rxps_start_high = false;
  bool ppi_assigned = false;
  bool ppi_assigned_sd = false;
  const char* fem_rxps_error = nullptr;   // a hardware resource was not available
  bool (*rxps_armed)() = nullptr;
  uint32_t fem_rxps_sleeps = 0;

  static bool softDeviceEnabled() {
    uint8_t enabled = 0;
    sd_softdevice_is_enabled(&enabled);
    return enabled != 0;
  }

  static bool pinHigh(uint32_t pin) {
#ifdef NRF_P1
    NRF_GPIO_Type* port = pin >= 32 ? NRF_P1 : NRF_P0;
#else
    NRF_GPIO_Type* port = NRF_P0;
#endif
    return (port->IN >> (pin & 31)) & 1;
  }

  // PPI is restricted while the SoftDevice runs: use its API then.
  bool ppiAssign(bool sd) {
    if (sd) {
      return sd_ppi_channel_assign(PPI_CH, &NRF_GPIOTE->EVENTS_IN[GPIOTE_CH_BUSY],
                                   &NRF_GPIOTE->TASKS_OUT[GPIOTE_CH_CTX]) == NRF_SUCCESS;
    }
    NRF_PPI->CH[PPI_CH].EEP = (uint32_t)&NRF_GPIOTE->EVENTS_IN[GPIOTE_CH_BUSY];
    NRF_PPI->CH[PPI_CH].TEP = (uint32_t)&NRF_GPIOTE->TASKS_OUT[GPIOTE_CH_CTX];
    return true;
  }

  void ppiEnable(bool sd, bool on) {
    if (sd) {
      if (on) sd_ppi_channel_enable_set(1UL << PPI_CH); else sd_ppi_channel_enable_clr(1UL << PPI_CH);
    } else {
      if (on) NRF_PPI->CHENSET = 1UL << PPI_CH; else NRF_PPI->CHENCLR = 1UL << PPI_CH;
    }
  }

  static bool gpioteChannelFree(uint8_t ch) {
    return (NRF_GPIOTE->CONFIG[ch] & GPIOTE_CONFIG_MODE_Msk) == 0;
  }

  const char* femRxpsInactive(bool can_control, bool lna_enabled) const {
    if (fem_rxps_error) return fem_rxps_error;
    if (!can_control) return "no switchable LNA";
    if (!lna_enabled) return "LNA off";
    if (!rxps_armed || !rxps_armed()) return "RXPS not armed";
    return nullptr;
  }

public:
  FemRxpsGateNrf(int busy, int ctx) : busy_pin(g_ADigitalPinMap[busy]), ctx_pin(g_ADigitalPinMap[ctx]) { }

  void setArmedProbe(bool (*probe)()) { rxps_armed = probe; }

  // Before the wait in NRF52Board::sleep(). Interrupts are enabled: keep it short.
  void beforeSleep(bool can_control, bool lna_enabled) {
    if (!fem_rxps || fem_rxps_active || femRxpsInactive(can_control, lna_enabled) != nullptr) return;
    // attachInterrupt() could have taken a channel since the last wait
    if (!gpioteChannelFree(GPIOTE_CH_BUSY) || !gpioteChannelFree(GPIOTE_CH_CTX)) {
      fem_rxps_error = "GPIOTE channel in use";
      return;
    }
    const bool sd = softDeviceEnabled();
    if (!ppi_assigned || ppi_assigned_sd != sd) {
      if (!ppiAssign(sd)) {
        fem_rxps_error = "PPI channel in use";
        return;
      }
      ppi_assigned = true;
      ppi_assigned_sd = sd;
    }

    // CTX starts at the BUSY level, then PPI toggles it on every BUSY edge.
    const bool busy_high = pinHigh(busy_pin);
    NRF_GPIOTE->CONFIG[GPIOTE_CH_CTX] =
        (GPIOTE_CONFIG_MODE_Task << GPIOTE_CONFIG_MODE_Pos) |
        ((ctx_pin << GPIOTE_CONFIG_PSEL_Pos) & FEM_GPIOTE_PIN_Msk) |
        (GPIOTE_CONFIG_POLARITY_Toggle << GPIOTE_CONFIG_POLARITY_Pos) |
        ((busy_high ? GPIOTE_CONFIG_OUTINIT_High : GPIOTE_CONFIG_OUTINIT_Low) << GPIOTE_CONFIG_OUTINIT_Pos);
    NRF_GPIOTE->EVENTS_IN[GPIOTE_CH_BUSY] = 0;
    ppiEnable(sd, true);
    NRF_GPIOTE->CONFIG[GPIOTE_CH_BUSY] =
        (GPIOTE_CONFIG_MODE_Event << GPIOTE_CONFIG_MODE_Pos) |
        ((busy_pin << GPIOTE_CONFIG_PSEL_Pos) & FEM_GPIOTE_PIN_Msk) |
        (GPIOTE_CONFIG_POLARITY_Toggle << GPIOTE_CONFIG_POLARITY_Pos);
    // BUSY changed before its channel was set: no event, so toggle CTX here
    if (pinHigh(busy_pin) != busy_high && NRF_GPIOTE->EVENTS_IN[GPIOTE_CH_BUSY] == 0) {
      NRF_GPIOTE->TASKS_OUT[GPIOTE_CH_CTX] = 1;
    }
    fem_rxps_start_high = busy_high;
    fem_rxps_active = true;
  }

  // After the wait: CTX goes back to the GPIO OUT register, which still holds the RX setting (LNA on).
  void afterSleep() {
    if (!fem_rxps_active) return;
    ppiEnable(softDeviceEnabled(), false);
    const bool edges = NRF_GPIOTE->EVENTS_IN[GPIOTE_CH_BUSY] != 0;
    NRF_GPIOTE->CONFIG[GPIOTE_CH_BUSY] = 0;
    NRF_GPIOTE->EVENTS_IN[GPIOTE_CH_BUSY] = 0;
    NRF_GPIOTE->CONFIG[GPIOTE_CH_CTX] = 0;
    if (fem_rxps_start_high || edges) fem_rxps_sleeps++;
    fem_rxps_active = false;
  }

  void attachPrefs(KeyValueStore* prefs) {
    _prefs = prefs;
    char fem_rxps_pref[8] = { 0 };
    if (_prefs->getByKey("fem_rxps", fem_rxps_pref, 7)) fem_rxps = strcmp(fem_rxps_pref, "0") != 0;
  }

  // Same commands and replies as the ESP32 FemRxpsGate.
  bool handleCommand(const char* command, char* reply, bool can_control, bool lna_enabled) {
    if (strcmp(command, "get radio.fem.rxps") == 0) {
      if (!can_control || !rxps_armed || !_prefs) {
        strcpy(reply, "Error: unsupported");
      } else if (!fem_rxps) {
        strcpy(reply, "> off");
      } else {
        char powersaving[2] = {};
        const char* why = femRxpsInactive(can_control, lna_enabled);
        if (_prefs->getByKey("pwr_sav_en", powersaving, sizeof(powersaving)) && powersaving[0] == '0') {
          why = "MCU power saving off";
        }
        if (why) sprintf(reply, "> on, inactive (%s), %u gated sleeps", why, (unsigned)fem_rxps_sleeps);
        else if (fem_rxps_sleeps == 0) strcpy(reply, "> on, waiting for first bypass");
        else sprintf(reply, "> on, %u gated sleeps", (unsigned)fem_rxps_sleeps);
      }
      return true;
    }
    if (strncmp(command, "set radio.fem.rxps ", 19) == 0) {
      if (!can_control || !rxps_armed || !_prefs) {
        strcpy(reply, "Error: unsupported");
      } else if (strcmp(&command[19], "on") == 0 || strcmp(&command[19], "off") == 0) {
        const bool enabled = command[20] == 'n';
        if (_prefs->setByKey("fem_rxps", enabled ? "1" : "0")) {
          fem_rxps = enabled;
          strcpy(reply, fem_rxps ? "OK - LoRa FEM LNA gated while RXPS sleeps" : "OK - LoRa FEM LNA left as set during RXPS");
        } else {
          strcpy(reply, "Error: FEM RXPS preference unavailable");
        }
      } else {
        strcpy(reply, "Error: state must be on or off");
      }
      return true;
    }
    return false;
  }
};

#endif
