#include <Arduino.h>   // needed for PlatformIO
#include <Mesh.h>
#include "MyMesh.h"
#if defined(ESP32) && defined(ENABLE_COMPANION_WS)
#include "CompanionWebServer.h"
#endif
#ifdef WITH_MQTT_BRIDGE
#include <helpers/CrashReport.h>
#include <helpers/NetworkLink.h>
#endif

#if defined(ENABLE_WIFI_INTERFACE) && defined(ENABLE_ESP_MDNS)
#define HAS_ESP_MDNS
#include <ESPmDNS.h>
#include "CompanionWebRequest.h"
#endif

// Believe it or not, this std C function is busted on some platforms!
static uint32_t _atoi(const char* sp) {
  uint32_t n = 0;
  while (*sp && *sp >= '0' && *sp <= '9') {
    n *= 10;
    n += (*sp++ - '0');
  }
  return n;
}

// interface manager
#include <helpers/MultiSerialInterface.h>
MultiSerialInterface interface_manager;

// include bluetooth interface
#if defined(BLE_PIN_CODE)
  #ifdef ESP32
    // include esp32 bluetooth interface
    #include <helpers/esp32/SerialBLEInterface.h>
    SerialBLEInterface bluetooth_interface;
  #elif defined(NRF52_PLATFORM)
    // include nrf52 bluetooth interface
    #include <helpers/nrf52/SerialBLEInterface.h>
    SerialBLEInterface bluetooth_interface;
  #elif defined(RP2040_PLATFORM)
    // include rp2040 (Pico W / CYW43) bluetooth interface
    #include <helpers/rp2040/SerialBLEInterface.h>
    SerialBLEInterface bluetooth_interface;
  #else
    #error "SerialBLEInterface is not defined for this platform"
  #endif
#endif

// include wifi interface
#ifdef ENABLE_WIFI_INTERFACE
  #ifndef WIFI_SSID
    #define WIFI_SSID ""
  #endif
  #ifndef WIFI_PWD
    #define WIFI_PWD ""
  #endif
  #ifndef TCP_PORT
    #define TCP_PORT 5000
  #endif
  #if defined(ENABLE_COMPANION_WS) && !defined(COMPANION_DISABLE_TCP)
    static_assert(COMPANION_HTTP_PORT != TCP_PORT && COMPANION_WS_PORT != TCP_PORT, "Duplicate companion ports");
  #endif
  #ifndef WIFI_RETRY_INTERVAL
    #if defined(RP2040_PLATFORM)
      #define WIFI_RETRY_INTERVAL 30000   // each attempt blocks loop(), so retry less often
    #else
      #define WIFI_RETRY_INTERVAL 10000   // millis between reconnect attempts
    #endif
  #endif
  #ifndef WIFI_RETRY_TIMEOUT
    #define WIFI_RETRY_TIMEOUT 5000     // RP2040: cap on how long one join may block loop()
  #endif
  #if defined(ESP32) || defined(RP2040_PLATFORM)
    #include <helpers/wifi/SerialWifiInterface.h>
    #ifndef COMPANION_DISABLE_TCP
      SerialWifiInterface wifi_interface;
    #endif
  #else
    #error "SerialWifiInterface is not defined for this platform"
  #endif
#endif

// include usb interface
#if defined(ENABLE_USB_INTERFACE)
  #include <helpers/ArduinoSerialInterface.h>
  ArduinoSerialInterface usb_serial_interface;
#endif

// include ethernet interface
#if defined(ETHERNET_ENABLED)
  #include <helpers/ethernet/EthernetInterface.h>
  ETHERNET_CLASS ethernet_interface;
#endif

// include hardware serial interface
#if defined(SERIAL_RX)
  #include <helpers/ArduinoSerialInterface.h>
  ArduinoSerialInterface hardware_serial_interface;
  HardwareSerial companion_serial(1);
#endif

// platform file system
#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
  #include <InternalFileSystem.h>
  #if defined(QSPIFLASH)
    #include <CustomLFS_QSPIFlash.h>
    DataStore store(InternalFS, QSPIFlash, rtc_clock);
  #else
    #if defined(EXTRAFS)
      #include <CustomLFS.h>
      CustomLFS ExtraFS(0xD4000, 0x19000, 128);
      DataStore store(InternalFS, ExtraFS, rtc_clock);
    #else
      DataStore store(InternalFS, rtc_clock);
    #endif
  #endif
#elif defined(RP2040_PLATFORM)
  #include <LittleFS.h>
  DataStore store(LittleFS, rtc_clock);
#elif defined(ESP32)
  #include <SPIFFS.h>
  DataStore store(SPIFFS, rtc_clock);
#endif

/* GLOBAL OBJECTS */
StdRNG fast_rng;
SimpleMeshTables tables;
#ifdef COMPANION_MESH_IN_PSRAM
#include <esp_heap_caps.h>
#include <new>
MyMesh* g_companion_mesh = nullptr;
static void allocMesh() {
  void* mem = heap_caps_malloc(sizeof(MyMesh), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (mem == nullptr) mem = malloc(sizeof(MyMesh));   // board fitted without PSRAM
  if (mem == nullptr) abort();
  memset(mem, 0, sizeof(MyMesh));   // match the zero-init a static object gets
  g_companion_mesh = new (mem) MyMesh(radio_driver, fast_rng, rtc_clock, tables, store);
}
#else
MyMesh the_mesh(radio_driver, fast_rng, rtc_clock, tables, store);
#endif

/* END GLOBAL OBJECTS */

void halt() {
  while (1) ;
}

/* WIFI RECONNECT TRACKERS */
#ifdef ENABLE_WIFI_INTERFACE
  bool link_was_connected = false;
#ifndef WITH_MQTT_BRIDGE
  bool wifi_needs_reconnect = false;
  unsigned long last_wifi_reconnect_attempt = 0;
  char wifi_ssid[33] = WIFI_SSID;   // replaced by stored prefs at boot, if set
  char wifi_pwd[64] = WIFI_PWD;
  bool wifi_enabled = false;   // set at boot from prefs; false also when the effective SSID is blank
#endif
#endif

#if defined(DISPLAY_CLASS) && defined(EINK_REFRESH_LOOP)
static void loopDuringDisplayRefresh();
#endif

#ifdef HAS_ESP_MDNS
static bool mdns_started = false;
static char mdns_node_name[32];   // node name the responder currently advertises

using CompanionWebRequest::buildMdnsName;

static void startMdns() {
  const char* nodeName = the_mesh.getNodeName();
  char mdnsName[64];
  buildMdnsName(nodeName, mdnsName);

  if (!MDNS.begin(mdnsName)) {
    WIFI_DEBUG_PRINTLN("mDNS failed to start!");
  } else {
#if defined(ESP32) && defined(ENABLE_COMPANION_WS)
    MDNS.addService("http", "tcp", COMPANION_HTTP_PORT);
#endif
#ifndef COMPANION_DISABLE_TCP
    MDNS.addService("meshcore", "tcp", TCP_PORT);
    MDNS.addServiceTxt("meshcore", "tcp", "node-name", nodeName);
    MDNS.addServiceTxt("meshcore", "tcp", "firmware-version", FIRMWARE_VERSION);
    char protocol[12];
    snprintf(protocol, sizeof(protocol), "%d", (int)FIRMWARE_VER_CODE);
    MDNS.addServiceTxt("meshcore", "tcp", "protocol-version", (const char*)protocol);
    MDNS.addServiceTxt("meshcore", "tcp", "build-date", __DATE__);
    MDNS.addServiceTxt("meshcore", "tcp", "build-time", __TIME__);
#endif
    strncpy(mdns_node_name, nodeName, sizeof(mdns_node_name) - 1);
    mdns_node_name[sizeof(mdns_node_name) - 1] = '\0';
    mdns_started = true;
  }
}

// the node name can change at runtime (app or CLI), so keep the advertised name in step
static void refreshMdnsName() {
  const char* nodeName = the_mesh.getNodeName();
  if (!mdns_started || strncmp(nodeName, mdns_node_name, sizeof(mdns_node_name) - 1) == 0) return;

  char mdnsName[64], oldName[64];
  buildMdnsName(nodeName, mdnsName);
  buildMdnsName(mdns_node_name, oldName);
  // setting the hostname re-announces every record, so skip it when only the TXT name changed
  if (strcmp(mdnsName, oldName) != 0) mdns_hostname_set(mdnsName);
#ifndef COMPANION_DISABLE_TCP
  MDNS.addServiceTxt("meshcore", "tcp", "node-name", nodeName);
#endif
  strncpy(mdns_node_name, nodeName, sizeof(mdns_node_name) - 1);
  mdns_node_name[sizeof(mdns_node_name) - 1] = '\0';
}
#endif

void setup() {
#if defined(ESP32) && defined(ENABLE_COMPANION_WS) && defined(NETWORK_PREFER_ETHERNET)
  CompanionWebServer::seedRandom();
#endif
#ifdef COMPANION_MESH_IN_PSRAM
  allocMesh();   // before anything touches the_mesh
#endif
  Serial.begin(115200);
  board.begin();
#ifdef WITH_MQTT_BRIDGE
  CrashReport::captureAtBoot();
#endif

#ifdef HAS_EXTERNAL_WATCHDOG
  external_watchdog.begin();
#endif

#ifdef DISPLAY_CLASS
  DisplayDriver* disp = NULL;
  if (display.begin()) {
    disp = &display;
    disp->startFrame();
  #ifdef ST7789
    disp->setTextSize(2);
  #endif
    disp->drawTextCentered(disp->width() / 2, 28, "Loading...");
    disp->endFrame();
  }
#endif

  if (!radio_init()) { halt(); }

  fast_rng.begin(radio_driver.getRngSeed());

#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
  InternalFS.begin();
  #if defined(QSPIFLASH)
    if (!QSPIFlash.begin()) {
      // debug output might not be available at this point, might be too early. maybe should fall back to InternalFS here?
      MESH_DEBUG_PRINTLN("CustomLFS_QSPIFlash: failed to initialize");
    } else {
      MESH_DEBUG_PRINTLN("CustomLFS_QSPIFlash: initialized successfully");
    }
  #else
  #if defined(EXTRAFS)
      ExtraFS.begin();
  #endif
  #endif
  store.begin();
  the_mesh.begin();
#elif defined(RP2040_PLATFORM)
  LittleFS.begin();
  store.begin();
  the_mesh.begin();
#elif defined(ESP32)
  SPIFFS.begin(true);
  store.begin();
  the_mesh.begin();
#else
  #error "need to define filesystem"
#endif

#ifdef BLE_PIN_CODE // 123456 by default
  if (the_mesh.getNodePrefs()->ble_pin == 0) {
#ifdef DISPLAY_CLASS
    if (disp != NULL && BLE_PIN_CODE == 123456) {
      StdRNG rng;
      the_mesh.setBLEPin(rng.nextInt(100000, 999999)); // random pin each session
    } else {
      the_mesh.setBLEPin(BLE_PIN_CODE); // otherwise static pin
    }
#else
    the_mesh.setBLEPin(BLE_PIN_CODE); // otherwise static pin
#endif
  } else {
    the_mesh.setBLEPin(the_mesh.getNodePrefs()->ble_pin);
  }
#else
  the_mesh.setBLEPin(0);
#endif

// add bluetooth interface
#if defined(BLE_PIN_CODE)
  char *prefix = BLE_NAME_PREFIX;
  char *ble_name = the_mesh.getNodePrefs()->node_name;
  if (the_mesh.getNodePrefs()->ble_name[0]) {
    prefix = "";
    ble_name = the_mesh.getNodePrefs()->ble_name;
  }
  bluetooth_interface.begin((const char *) prefix, ble_name, the_mesh.getBLEPin());
  interface_manager.addInterface(InterfaceType::Bluetooth, &bluetooth_interface);
#endif

// add wifi interface
#if defined(ENABLE_WIFI_INTERFACE) && defined(WITH_MQTT_BRIDGE)
  // NetworkLink owns the observer uplink, including optional Wi-Fi credentials
  // from /mqtt.json. TCP or web listeners wait for an address in loop().
  board.setInhibitSleep(true);
#ifndef COMPANION_DISABLE_TCP
  interface_manager.addInterface(InterfaceType::WiFi, &wifi_interface);
#endif
#elif defined(ENABLE_WIFI_INTERFACE)
  // use wifi ssid and password from prefs if ssid is not empty, otherwise use the build flag defaults
  if (the_mesh.getNodePrefs()->wifi_ssid[0]) {
    strcpy(wifi_ssid, the_mesh.getNodePrefs()->wifi_ssid);
    strcpy(wifi_pwd, the_mesh.getNodePrefs()->wifi_pwd);
  }
  // only start wifi if enabled and ssid is not empty
  wifi_enabled = the_mesh.getNodePrefs()->wifi_enabled;
#if defined(ESP32) && defined(ENABLE_COMPANION_WS) && defined(ENABLE_COMPANION_WEB_UI)
  if (companion_web.inWifiSetup()) {
    board.setInhibitSleep(true);
    wifi_enabled = false;
  }
#endif
  if (wifi_enabled && wifi_ssid[0]) {
#if defined(ESP32)
    board.setInhibitSleep(true);   // prevent sleep when WiFi is active
    WiFi.setAutoReconnect(true);

    WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info){
        if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
            WIFI_DEBUG_PRINTLN("WiFi disconnected (reason=%s). Flagging for reconnect...",
              WiFi.disconnectReasonName((wifi_err_reason_t)info.wifi_sta_disconnected.reason));
            wifi_needs_reconnect = true;
        } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
            WIFI_DEBUG_PRINTLN("WiFi connected successfully!");
            wifi_needs_reconnect = false;
        }
    });
#endif

    WIFI_DEBUG_PRINTLN("connecting to %s", wifi_ssid);

#if defined(RP2040_PLATFORM)
    // the join itself blocks inside the core (CYW43::begin busy-waits for the
    // association), so every attempt stalls the mesh loop. beginNoBlock() only skips the
    // extra DHCP wait. Give the first connect a full window, then bound the retries below.
    WiFi.beginNoBlock(wifi_ssid, wifi_pwd);
    last_wifi_reconnect_attempt = millis();   // let DHCP finish before the poll can retry
#else
    WiFi.begin(wifi_ssid, wifi_pwd);
#endif
#ifndef COMPANION_DISABLE_TCP
    wifi_interface.begin(TCP_PORT);
    interface_manager.addInterface(InterfaceType::WiFi, &wifi_interface);
#endif
  } else {
    WIFI_DEBUG_PRINTLN("wifi disabled");
  }
#endif

#if defined(ESP32) && defined(ENABLE_COMPANION_WS)
  companion_web.begin(FIRMWARE_VERSION);
#ifdef ENABLE_COMPANION_WEB_UI
  if (!companion_web.inWifiSetup())
#endif
    interface_manager.addInterface(InterfaceType::WebSocket, &companion_web.interface());
#endif

// add usb interface
#if defined(ENABLE_USB_INTERFACE)
  usb_serial_interface.begin(Serial);
  interface_manager.addInterface(InterfaceType::USB, &usb_serial_interface);
#endif

// add ethernet interface
#if defined(ETHERNET_ENABLED)
  ethernet_interface.begin();
  interface_manager.addInterface(InterfaceType::Ethernet, &ethernet_interface);
#endif

#if defined(HAS_ESP_MDNS) && !defined(WITH_MQTT_BRIDGE) && !defined(ENABLE_COMPANION_WS)
  startMdns();
#endif

// add hardware serial interface
#if defined(SERIAL_RX)
  companion_serial.setPins(SERIAL_RX, SERIAL_TX);
  companion_serial.begin(115200);
  hardware_serial_interface.begin(companion_serial);
  interface_manager.addInterface(InterfaceType::HardwareSerial, &hardware_serial_interface);
#endif

  the_mesh.startInterface(interface_manager);
  sensors.begin();

#if ENV_INCLUDE_GPS == 1
  the_mesh.applyGpsPrefs();
#endif

#ifdef DISPLAY_CLASS
#if defined(ESP32) && defined(ENABLE_COMPANION_WS) && defined(ENABLE_COMPANION_WEB_UI)
  if (companion_web.inWifiSetup()) {
    if (disp) companion_web.showWifiSetup(*disp);
    board.onBootComplete();
    return;
  }
#endif
  ui_task.begin(disp, &sensors, the_mesh.getNodePrefs(), &interface_manager, &the_mesh, the_mesh.getBLEPin(), FIRMWARE_VERSION, FIRMWARE_BUILD_DATE);
  the_mesh.setListener(&ui_task);
#ifdef WITH_MQTT_BRIDGE
  ui_task.setUplinkStatus([](int& connected, int& configured) {
    connected = the_mesh.getObserver().connectedSlots();
    configured = the_mesh.getObserver().configuredSlots();
  });
#endif
#ifdef EINK_REFRESH_LOOP
  if (disp != NULL) disp->setBusyHook(loopDuringDisplayRefresh);
#endif
#endif

  board.onBootComplete();
}

// Work that must keep running even while the UI is blocked (e.g. by an e-ink refresh).
// Called from loop() and from the display busy hook, so both always run the same set.
static void loopCore() {
  the_mesh.loop();
  interface_manager.loop();
  sensors.loop();
}

#if defined(DISPLAY_CLASS) && defined(EINK_REFRESH_LOOP)
// Runs from inside the e-ink busy wait, so radio/BLE/sensors keep going during a panel refresh.
// Must not touch the display: UI listener callbacks only update state and schedule the next frame.
static void loopDuringDisplayRefresh() {
  static bool active = false;
  if (active) return;
  active = true;
  loopCore();
  active = false;
}
#endif

void loop() {
  loopCore();
#ifdef DISPLAY_CLASS
#if defined(ESP32) && defined(ENABLE_COMPANION_WS) && defined(ENABLE_COMPANION_WEB_UI)
  if (!companion_web.inWifiSetup())
#endif
    ui_task.loop();
#endif
  rtc_clock.tick();
  board.loop();
#ifdef HAS_EXTERNAL_WATCHDOG
  external_watchdog.loop();
#endif

  if (!the_mesh.hasPendingWork()) {
#if defined(NRF52_PLATFORM)
    board.sleep(0); // nrf ignores seconds param, sleeps whenever possible
#endif
  }

#if defined(ESP32) && defined(ENABLE_COMPANION_WS)
  companion_web.loop(the_mesh.getNodeName());
#if defined(HAS_ESP_MDNS) && !defined(WITH_MQTT_BRIDGE)
  if (companion_web.linkUp() && !link_was_connected && !mdns_started) startMdns();
  link_was_connected = companion_web.linkUp();
#endif
#endif

#ifdef HAS_ESP_MDNS
  refreshMdnsName();
#endif

#if defined(ENABLE_WIFI_INTERFACE) && defined(WITH_MQTT_BRIDGE)
  {
    // (Re)open the listener whenever the link comes up; begin() is a no-op once listening.
#ifdef ENABLE_COMPANION_WS
    const bool link_up = companion_web.linkUp();
#else
    // The selected link may be Ethernet, so WiFi.status() is not enough.
    const bool link_up = activeNetworkLink().isConnected();
#endif
    if (link_up && !link_was_connected) {
#ifndef COMPANION_DISABLE_TCP
      wifi_interface.begin(TCP_PORT);
      WIFI_DEBUG_PRINTLN("connected, listening on %s:%d",
                         activeNetworkLink().localIP().toString().c_str(), TCP_PORT);
#endif
#ifdef HAS_ESP_MDNS
      // Start on the selected link and retry a failed start on the next link-up.
      if (!mdns_started) startMdns();
#endif
    }
    link_was_connected = link_up;
  }
#elif defined(ENABLE_WIFI_INTERFACE)
  if (wifi_enabled) {
    // RP2040 has no WiFi event callbacks, so poll the link state instead
  #if defined(RP2040_PLATFORM)
      wifi_needs_reconnect = (WiFi.status() != WL_CONNECTED);
      if (link_was_connected == wifi_needs_reconnect) {   // link state changed
        link_was_connected = !wifi_needs_reconnect;
        if (link_was_connected) {
          WIFI_DEBUG_PRINTLN("connected, listening on %s:%d", WiFi.localIP().toString().c_str(), TCP_PORT);
        } else {
          WIFI_DEBUG_PRINTLN("link lost");
        }
      }
  #endif

    // Safely attempt to reconnect if flagged. On RP2040 each attempt blocks the mesh loop
    // for up to WIFI_RETRY_TIMEOUT, so retry less often and cap how long a join may stall.
    if (wifi_needs_reconnect && (millis() - last_wifi_reconnect_attempt > WIFI_RETRY_INTERVAL)) {
      WIFI_DEBUG_PRINTLN("Attempting manual WiFi reconnect to %s (status %d)...", wifi_ssid, WiFi.status());
    #if defined(RP2040_PLATFORM)
        WiFi.setTimeout(WIFI_RETRY_TIMEOUT);
        WiFi.beginNoBlock(wifi_ssid, wifi_pwd);   // no reconnect() on this platform
    #else
        WiFi.disconnect();
        WiFi.reconnect();
    #endif
      last_wifi_reconnect_attempt = millis();
    }
  }
#endif
}
