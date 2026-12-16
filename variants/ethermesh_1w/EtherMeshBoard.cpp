// MeshSmith/MeshCore, meshsmith-v1.18.0-r1 (EtherMesh 1W)
#include "EtherMeshBoard.h"
#include <ETH.h>

bool EtherMeshBoard::startEthernet(const char* hostname) {
  static bool started = false;
  if (started) return true;
  setInhibitSleep(true);
  pinMode(ETH_PHY_RESET, OUTPUT);
  digitalWrite(ETH_PHY_RESET, LOW);
  delay(50);
  digitalWrite(ETH_PHY_RESET, HIGH);
  delay(50);
  started = ETH.begin(ETH_PHY_TYPE, ETH_PHY_ADDR, ETH_PHY_MDC,
                      ETH_PHY_MDIO, ETH_PHY_POWER, ETH_CLK_MODE);
  if (started) {
    char safe[33];
    size_t n = 0;
    for (; hostname && *hostname && n < sizeof(safe) - 1; ++hostname) {
      char c = *hostname;
      if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
      if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) safe[n++] = c;
      else if (n && safe[n - 1] != '-') safe[n++] = '-';
    }
    while (n && safe[n - 1] == '-') --n;
    safe[n] = 0;
    ETH.setHostname(n ? safe : "ethermesh");
  }
  return started;
}
