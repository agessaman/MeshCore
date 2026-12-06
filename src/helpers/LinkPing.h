#pragma once

#if defined(ESP_PLATFORM) && defined(WITH_MQTT_BRIDGE)

#include <stddef.h>

namespace LinkPing {

void start(const char* target, char* reply, size_t reply_size);
void formatStatus(char* reply, size_t reply_size);

}  // namespace LinkPing

#endif
