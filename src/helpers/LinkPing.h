#pragma once

#if defined(ESP_PLATFORM) && defined(WITH_MQTT_BRIDGE)

#include <stddef.h>

namespace LinkPing {

// report_to_serial: also print the result to Serial when the session ends.
void start(const char* target, char* reply, size_t reply_size, bool report_to_serial = false);
void formatStatus(char* reply, size_t reply_size);

}  // namespace LinkPing

#endif
