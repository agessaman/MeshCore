#pragma once

#include "NetworkPolicy.h"

#if defined(ESP_PLATFORM)

#include <Arduino.h>
#include <IPAddress.h>
#include "AlertFaultPolicy.h"

#ifndef NETWORK_ETHERNET_BOOT_WAIT_MS
#define NETWORK_ETHERNET_BOOT_WAIT_MS 8000UL
#endif

/**
 * Physical network selected for IP-based services.
 *
 * The interface owns link bring-up and medium-specific maintenance. MQTT, NTP,
 * OTA, and other socket users only consume connectivity and addressing. Normal
 * MQTT shutdown deliberately does not stop this interface because an OTA
 * download runs after the broker clients have been released.
 */
class NetworkLink {
 public:
  virtual ~NetworkLink() = default;

  virtual const char* mediumName() const = 0;
  virtual NetworkMedium medium() const = 0;
  virtual const char* statusName() const = 0;
  virtual int statusCode() const = 0;
  virtual bool configValid(const char* wifi_ssid) const = 0;
  // Configure the DHCP hostname before begin()/bootstrap(). Implementations
  // retain it for any later fallback interface start.
  virtual void setHostname(const char* hostname) = 0;
  virtual const char* hostname() const { return nullptr; }
  virtual bool begin(const char* wifi_ssid, const char* wifi_password) = 0;
  // Latest stored credentials; the next reconnect attempt uses them without a reboot.
  virtual void updateWifiCredentials(const char* wifi_ssid, const char* wifi_password) {
    (void)wifi_ssid;
    (void)wifi_password;
  }
  virtual NetworkTransition maintain(uint32_t now_ms, uint8_t wifi_power_save) = 0;

  // Stored `wifi.txpower` (see WifiTxPowerPolicy). Retained for every later
  // radio start and association, and applied at once if the radio is running.
  // Returns the quarter-dBm the radio reports afterwards, or
  // WifiTxPowerPolicy::kNotRunning / kApplyFailed.
  virtual int8_t setWifiTxPower(uint8_t stored) { (void)stored; return -1; }
  // Re-applies the retained value after something else changed the radio's
  // mode. Same return as setWifiTxPower().
  virtual int8_t reapplyWifiTxPower() { return -1; }
  // Quarter-dBm the radio reports now, -1 if it is not running.
  virtual int8_t appliedWifiTxPower() const { return -1; }
  // Starts the radio as an unassociated STA if it is off and applies the cap,
  // so an AP raised next never beacons at the SDK default. Returns true if it
  // started the radio, so the caller can turn it back off.
  virtual bool prepareWifiForAp() { return false; }

  // Automatic selectors are boot-owned so first-run services can use the
  // chosen link before MQTT starts. Compatibility Wi-Fi builds keep the
  // original MQTT-task-owned begin() path.
  virtual bool isAutomatic() const { return false; }
  virtual bool bootstrap(const char* wifi_ssid, const char* wifi_password,
                         uint32_t wait_ms) {
    (void)wait_ms;
    return begin(wifi_ssid, wifi_password);
  }

  // WebConfig and OTA pin the current route for the lifetime of their session.
  virtual void lockSwitching() {}
  virtual void unlockSwitching() {}

  virtual void noteResolveFailure(bool corroborates) { (void)corroborates; }
  virtual void noteNetworkProof() {}
#ifdef TEST_LINK_STALL
  virtual bool testLinkStall() { return false; }
#endif

  virtual bool isConnected() const = 0;
  virtual IPAddress localIP() const = 0;
  virtual IPAddress gatewayIP() const = 0;
  virtual int rssi() const = 0;  // INT_MIN when the selected medium has no RSSI.
  virtual bool resolveHost(const char* hostname, IPAddress& address) const = 0;
  virtual void formatDiagnostics(char* reply, size_t reply_size) const = 0;
  // Live lwIP resolver list, gateway, and the DNS each medium's lease installed.
  virtual void formatDns(char* reply, size_t reply_size) const = 0;

  // Take a coherent snapshot without pinning a route for the lifetime of a
  // client. In particular the CH390 netif cannot be rebuilt mid-read.
  NetworkPolicy::Endpoint endpoint() {
    lockSwitching();
    const auto result = currentEndpoint();
    unlockSwitching();
    return result;
  }

  virtual unsigned long connectedAtMillis() const = 0;
  virtual uint8_t lastDisconnectReason() const = 0;
  virtual unsigned long lastDisconnectTime() const = 0;
  virtual AlertFaultPolicy::OutageSnapshot outageSnapshot() const = 0;

  // Fault reporting normally follows the selected interface. Automatic
  // Ethernet-preferred builds instead keep reporting the primary Ethernet
  // outage while healthy Wi-Fi carries traffic, so prolonged degradation is
  // not hidden by a successful fallback.
  virtual NetworkMedium alertMedium() const { return medium(); }
  virtual AlertFaultPolicy::OutageSnapshot alertOutageSnapshot() const {
    return outageSnapshot();
  }

 protected:
  NetworkPolicy::Endpoint currentEndpoint() const {
    return {medium(), isConnected() ? (uint32_t)localIP() : 0u, (uint32_t)lastDisconnectTime()};
  }
};

/** Build-selected singleton. Wi-Fi is the compatibility default. */
NetworkLink& activeNetworkLink();

#endif
