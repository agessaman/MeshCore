#include "LinkPing.h"

#if defined(ESP_PLATFORM) && defined(WITH_MQTT_BRIDGE)

#include "LinkPingPolicy.h"
#include "NetworkLink.h"

#include <esp_task.h>
#include <ping/ping_sock.h>

namespace {

portMUX_TYPE ping_mux = portMUX_INITIALIZER_UNLOCKED;
LinkPingPolicy::Snapshot last_ping{};
bool report_to_serial = false;

LinkPingPolicy::Snapshot readSnapshot() {
  portENTER_CRITICAL(&ping_mux);
  const auto snapshot = last_ping;
  portEXIT_CRITICAL(&ping_mux);
  return snapshot;
}

void publishSnapshot(const LinkPingPolicy::Snapshot& snapshot) {
  portENTER_CRITICAL(&ping_mux);
  last_ping = snapshot;
  portEXIT_CRITICAL(&ping_mux);
}

void onSuccess(esp_ping_handle_t session, void*) {
  uint32_t elapsed_ms = 0;
  esp_ping_get_profile(session, ESP_PING_PROF_TIMEGAP, &elapsed_ms, sizeof(elapsed_ms));
  portENTER_CRITICAL(&ping_mux);
  ++last_ping.received;
  last_ping.reply_time_ms += elapsed_ms;
  portEXIT_CRITICAL(&ping_mux);
}

void onTimeout(esp_ping_handle_t, void*) {
  portENTER_CRITICAL(&ping_mux);
  ++last_ping.timed_out;
  portEXIT_CRITICAL(&ping_mux);
}

void onEnd(esp_ping_handle_t session, void*) {
  uint32_t transmitted = 0;
  esp_ping_get_profile(session, ESP_PING_PROF_REQUEST, &transmitted, sizeof(transmitted));
  // IDF 4.4 frees the session in the ping task after this callback returns.
  esp_ping_delete_session(session);
  const uint32_t completed_ms = millis();
  portENTER_CRITICAL(&ping_mux);
  last_ping.completed_ms = completed_ms;
  last_ping.sent = transmitted;
  last_ping.running = false;
  const auto snapshot = last_ping;
  const bool report = report_to_serial;
  report_to_serial = false;
  portEXIT_CRITICAL(&ping_mux);
  if (report) {
    char reply[160];
    LinkPingPolicy::formatStatus(reply, sizeof(reply), snapshot, completed_ms);
    Serial.printf("  -> %s\n", reply);
  }
}

}  // namespace

void LinkPing::start(const char* input, char* reply, size_t reply_size, bool serial) {
  using namespace LinkPingPolicy;

  // Both CLI entry points run on the node loop.
  // Observe and register the serial waiter in one section, so an ending session cannot slip between.
  portENTER_CRITICAL(&ping_mux);
  const Snapshot previous = last_ping;
  if (previous.running && serial) report_to_serial = true;
  portEXIT_CRITICAL(&ping_mux);
  if (previous.running) {
    formatBusy(reply, reply_size, previous.id);
    return;
  }

  NetworkLink& network = activeNetworkLink();
  if (!network.isConnected()) {
    formatError(reply, reply_size, "link down");
    return;
  }

  const Target target = parseTarget(input);
  IPAddress address;
  switch (target.kind) {
    case TargetKind::Gateway:
      address = network.gatewayIP();
      if (static_cast<uint32_t>(address) == 0) {
        formatError(reply, reply_size, "no gateway");
        return;
      }
      break;
    case TargetKind::IPv4:
      address = IPAddress(target.octets);
      break;
    case TargetKind::Hostname:
      // A lookup would block the node loop for seconds when DNS is down; mqtt.ntp.diag covers DNS.
      formatError(reply, reply_size, "use gw or an IPv4 address");
      return;
  }

  const uint8_t ip[4] = {address[0], address[1], address[2], address[3]};
  esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
  config.count = kEchoCount;
  config.interval_ms = 1000;
  config.timeout_ms = 1000;
  config.data_size = 32;
  // Room for formatting and printing the serial report from the end callback.
  config.task_stack_size = 4096;
  IP_ADDR4(&config.target_addr, ip[0], ip[1], ip[2], ip[3]);

  esp_ping_callbacks_t callbacks{};
  callbacks.on_ping_success = onSuccess;
  callbacks.on_ping_timeout = onTimeout;
  callbacks.on_ping_end = onEnd;
  esp_ping_handle_t session = nullptr;
  if (esp_ping_new_session(&config, &callbacks, &session) != ESP_OK) {
    formatError(reply, reply_size, "start failed");
    return;
  }

  Snapshot snapshot{};
  snapshot.id = nextId(previous.id);
  snapshot.running = true;
  formatTarget(snapshot, target, ip);
  portENTER_CRITICAL(&ping_mux);
  last_ping = snapshot;
  report_to_serial = serial;
  portEXIT_CRITICAL(&ping_mux);
  if (esp_ping_start(session) != ESP_OK) {
    esp_ping_delete_session(session);
    publishSnapshot(previous);
    portENTER_CRITICAL(&ping_mux);
    report_to_serial = false;
    portEXIT_CRITICAL(&ping_mux);
    formatError(reply, reply_size, "start failed");
    return;
  }
  formatStarted(reply, reply_size, snapshot);
}

void LinkPing::formatStatus(char* reply, size_t reply_size) {
  const auto snapshot = readSnapshot();
  LinkPingPolicy::formatStatus(reply, reply_size, snapshot, millis());
}

#endif
