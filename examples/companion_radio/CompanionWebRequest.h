#pragma once

#include <helpers/NetworkPolicy.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

namespace CompanionWebRequest {
inline void buildMdnsName(const char* nodeName, char mdnsName[64]) {
  size_t pos = snprintf(mdnsName, 64, "meshcore_");
  for (size_t i = 0; nodeName[i] && pos < 63; ++i) {
    const char c = nodeName[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_') mdnsName[pos++] = c;
  }
  mdnsName[pos] = 0;
}

inline uint32_t listenerAddress(const NetworkPolicy::Endpoint& link, bool stationOnly) {
  if (link.medium == NetworkMedium::Ethernet) return link.address;
  return link.medium == NetworkMedium::WiFi && stationOnly ? link.address : 0;
}

constexpr char SessionPath[] = "/api/session";
constexpr char TicketPath[] = "/api/ws-ticket";

inline int availability(const char* path, bool ui, bool ws) {
  if (!ui && !strcmp(path, "/")) return 404;
  if (!ws && (!strcmp(path, SessionPath) || !strcmp(path, TicketPath))) return 503;
  return 0;
}

template <class Headers>
const char* uniqueHeader(const Headers& headers, const char* name) {
  const char* result = nullptr;
  for (const auto& header : headers) {
    if (strcasecmp(header.name().c_str(), name)) continue;
    const char* value = header.value().c_str();
    if (result || !value || !*value || header.value().length() != strlen(value)) return nullptr;
    result = value;
  }
  return result;
}

inline bool matches(const char* host, const char* name, unsigned port) {
  if (!name || !*name) return false;
  size_t n = strlen(name);
  if (strncasecmp(host, name, n)) return false;
  if (port == 80) return !host[n];
  char suffix[12];
  snprintf(suffix, sizeof(suffix), ":%u", port);
  return strcmp(host + n, suffix) == 0;
}

inline int check(const char* host, const char* ip, const char* mdns, const char* hostname,
                 unsigned port, unsigned httpPort, bool post, bool upgrade,
                 const char* origin, const char* protocol, const char* extra = nullptr, bool any = false) {
  const char* name = nullptr;
  if (host && *host) {
    if (matches(host, ip, port)) name = ip;
    else if (matches(host, mdns, port)) name = mdns;
    else if (matches(host, hostname, port)) name = hostname;
  }
  if (!name) return 421;
  if (post || upgrade) {
    if (!origin || !*origin || !strcmp(origin, "null")) return upgrade ? 401 : 403;
    if (!any && !(extra && !strcmp(origin, extra)) &&
        (strncmp(origin, "http://", 7) || !matches(origin + 7, name, httpPort))) return upgrade ? 401 : 403;
  }
  if (upgrade && (!protocol || strcmp(protocol, "meshcore-companion-v1"))) return 401;
  return 0;
}
}
