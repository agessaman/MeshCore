#if defined(ESP_PLATFORM) || (defined(NRF52_PLATFORM) && defined(ETHERNET_ENABLED))

#include "ArduinoNtpNetwork.h"

bool ArduinoNtpNetwork::send(uint32_t ip, uint16_t port, const uint8_t* data, size_t len) {
  // Always an IP: beginPacket(hostname) hides DNS failures and sends to the
  // previous address instead.
  if (_udp.beginPacket(IPAddress(ip), port) != 1) return false;
  if (_udp.write(data, len) != len) return false;
  return _udp.endPacket() == 1;
}

int ArduinoNtpNetwork::receive(uint8_t* buf, size_t cap, uint32_t& ip, uint16_t& port) {
  if (_udp.parsePacket() <= 0) return -1;
  int n = _udp.read(buf, cap);
  ip = (uint32_t)_udp.remoteIP();
  port = _udp.remotePort();
  _udp.flush();  // drop the rest; WiFiUDP returns nothing new until it is gone
  return n < 0 ? 0 : n;
}

#if defined(ESP_PLATFORM)

#include <atomic>
#include <sys/time.h>
#include <esp_system.h>
#include <lwip/dns.h>
#include <lwip/tcpip.h>

// WiFi.hostByName() waits on Wi-Fi driver state that an Ethernet-only build
// never creates, so ask lwIP directly. Its callback always fires eventually.
namespace {
enum : uint8_t { kDnsIdle, kDnsPending, kDnsDone, kDnsFailed };
std::atomic<uint8_t> dns_state{kDnsIdle};
std::atomic<uint32_t> dns_ip{0};
char dns_name[64];  // our own copy: the lwIP thread reads it while the caller's may change

void dnsFound(const char*, const ip_addr_t* addr, void*) {
  if (addr && IP_IS_V4(addr)) {
    dns_ip.store(ip4_addr_get_u32(ip_2_ip4(addr)));
    dns_state.store(kDnsDone);
  } else {
    dns_state.store(kDnsFailed);
  }
}

void dnsStart(void*) {  // runs on the lwIP thread
  ip_addr_t addr;
  err_t err = dns_gethostbyname_addrtype(dns_name, &addr, dnsFound, NULL, LWIP_DNS_ADDRTYPE_IPV4);
  if (err == ERR_OK) dnsFound(NULL, &addr, NULL);
  else if (err != ERR_INPROGRESS) dns_state.store(kDnsFailed);
}
}  // namespace

NtpNetwork::Lookup ArduinoNtpNetwork::resolve(const char* host, uint32_t& ip) {
  switch (dns_state.load()) {
    case kDnsIdle:
      if (strlen(host) >= sizeof(dns_name)) return Lookup::Failed;
      strcpy(dns_name, host);
      dns_state.store(kDnsPending);
      if (tcpip_try_callback(dnsStart, NULL) != ERR_OK) {  // never blocks on a full mailbox
        dns_state.store(kDnsIdle);
        return Lookup::Failed;
      }
      return Lookup::Pending;
    case kDnsDone:
    case kDnsFailed: {
      const bool done = dns_state.load() == kDnsDone;
      dns_state.store(kDnsIdle);
      if (strcmp(dns_name, host) != 0) return resolve(host, ip);  // answer for a previous server
      if (!done) return Lookup::Failed;
      ip = dns_ip.load();
      return Lookup::Done;
    }
    default:
      return Lookup::Pending;
  }
}

void ArduinoNtpNetwork::random(uint8_t* buf, size_t len) {
  esp_fill_random(buf, len);
}

// libc time is separate from the RTCClock: AutoDiscoverRTCClock writes a
// detected RTC chip instead of its ESP32RTCClock fallback, leaving libc behind.
void ArduinoNtpNetwork::setSystemTime(uint32_t epoch, bool allow_backward) {
  if (NtpClient::shouldStep((uint32_t)time(NULL), epoch, allow_backward)) {
    struct timeval tv = { (time_t)epoch, 0 };
    settimeofday(&tv, NULL);
  }
}

#elif defined(NRF52_PLATFORM) && defined(ETHERNET_ENABLED)

#include <Dns.h>
#include <nrf_sdm.h>
#include <nrf_soc.h>

NtpNetwork::Lookup ArduinoNtpNetwork::resolve(const char* host, uint32_t& ip) {
  // Blocks the loop once per sync: the library waits up to 3 x 1 s for a reply.
  DNSClient dns;
  dns.begin(Ethernet.dnsServerIP());
  IPAddress addr;
  if (dns.getHostByName(host, addr, 1000) != 1) return Lookup::Failed;
  ip = (uint32_t)addr;
  return Lookup::Done;
}

// Hardware RNG: through the SoftDevice when it owns the peripheral, directly otherwise.
void ArduinoNtpNetwork::random(uint8_t* buf, size_t len) {
  uint8_t sd_enabled = 0;
  sd_softdevice_is_enabled(&sd_enabled);
  if (sd_enabled) {
    size_t i = 0;
    while (i < len) {
      uint8_t avail = 0;
      sd_rand_application_bytes_available_get(&avail);
      uint8_t n = (uint8_t)min((size_t)avail, len - i);
      if (n > 0 && sd_rand_application_vector_get(buf + i, n) == NRF_SUCCESS) i += n;
    }
    return;
  }
  NRF_RNG->CONFIG = RNG_CONFIG_DERCEN_Msk;  // bias correction
  NRF_RNG->TASKS_START = 1;
  for (size_t i = 0; i < len; i++) {
    NRF_RNG->EVENTS_VALRDY = 0;
    while (!NRF_RNG->EVENTS_VALRDY) {}
    buf[i] = (uint8_t)NRF_RNG->VALUE;
  }
  NRF_RNG->TASKS_STOP = 1;
}

void ArduinoNtpNetwork::setSystemTime(uint32_t, bool) {}  // the RTCClock is the only clock

#endif

#endif
