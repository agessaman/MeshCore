#pragma once

#ifdef ENABLE_COMPANION_WS
#ifndef COMPANION_HTTP_PORT
#define COMPANION_HTTP_PORT 80
#endif
#ifndef COMPANION_WS_PORT
#define COMPANION_WS_PORT 8765
#endif
static_assert(COMPANION_HTTP_PORT > 0 && COMPANION_HTTP_PORT <= 65535 &&
              COMPANION_WS_PORT > 0 && COMPANION_WS_PORT <= 65535 &&
              COMPANION_HTTP_PORT != COMPANION_WS_PORT, "Invalid companion listener ports");
#endif

namespace TcpListenerPorts {
// The observer web listeners close on link loss and can rebind the same
// station address while the previous browser connections are in TIME_WAIT.
constexpr bool reuseAddress(unsigned port) {
#if defined(WITH_MQTT_BRIDGE) && defined(ENABLE_COMPANION_WS)
  return port == 80 || port == COMPANION_HTTP_PORT || port == COMPANION_WS_PORT;
#else
  return port == 80;
#endif
}
}
