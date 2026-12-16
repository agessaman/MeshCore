#ifdef ESP_PLATFORM

#include "ESP32Board.h"
#include "ui/OtaDisplayStatus.h"
#include "NetworkLink.h"

// ---------------------------------------------------------------------------
// Manifest-driven pull OTA (observer / MQTT-bridge builds only)
//
// The observer already holds a live WiFi station connection (for the MQTT
// bridge) and embeds a root-CA bundle, so it can fetch its own firmware. The
// caller (CommonCLI) stops the MQTT bridge first to free heap/TLS, then calls
// this. We read the web-flasher manifest (config.json), find the `flash-update`
// (app-only) build for our own variant, refuse partition-change releases (OTA
// can't rewrite the partition table), skip if already up to date, then stream
// the .bin straight into the inactive OTA slot via HTTPUpdate.
// ---------------------------------------------------------------------------
#if defined(WITH_MQTT_BRIDGE)
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <ArduinoJson.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_partition.h>
#include <esp_ota_ops.h>
#include <esp_image_format.h>
#include "OtaChannel.h"
#include "OtaCheckPolicy.h"
#include <atomic>

static portMUX_TYPE ota_check_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
  OtaCheckPolicy::State state;
  ESP32Board* board;
  const char* version;
  uint8_t channel;
  bool report_to_serial;
  char reply[160];
} ota_check;

static void ota_check_entry(void*) {
  char reply[160] = {};
  portENTER_CRITICAL(&ota_check_mux);
  ESP32Board* board = ota_check.board;
  const char* version = ota_check.version;
  const uint8_t channel = ota_check.channel;
  portEXIT_CRITICAL(&ota_check_mux);
  NetworkLink& network = activeNetworkLink();
  network.lockSwitching();
  board->otaFromManifestImpl(ota_resolve_base(channel), version, true, reply);
  network.unlockSwitching();
  const uint32_t now = millis();
  portENTER_CRITICAL(&ota_check_mux);
  memcpy(ota_check.reply, reply, sizeof(reply));
  OtaCheckPolicy::complete(ota_check.state, now, channel);
  const bool report = ota_check.report_to_serial;
  ota_check.report_to_serial = false;
  portEXIT_CRITICAL(&ota_check_mux);
  if (report) Serial.printf("  -> %s\n", reply);
  vTaskDelete(nullptr);
}

void ESP32Board::otaCheck(uint8_t channel, const char* current_ver, char reply[],
                          bool report_to_serial) {
  char snapshot[160] = {};
  portENTER_CRITICAL(&ota_check_mux);
  const auto read = OtaCheckPolicy::read(ota_check.state, millis(), channel);
  if (read.reply == OtaCheckPolicy::Reply::Cached) {
    memcpy(snapshot, ota_check.reply, sizeof(snapshot));
  }
  if (read.start) {
    ota_check.board = this;
    ota_check.version = current_ver;
    ota_check.channel = channel;
    ota_check.report_to_serial = false;
  }
  // A serial request to a running check also gets the result printed when it ends.
  if (report_to_serial && (read.start || read.reply == OtaCheckPolicy::Reply::Running)) {
    ota_check.report_to_serial = true;
  }
  portEXIT_CRITICAL(&ota_check_mux);

  // Core 0's idle task frees the finished worker's stack and TCB.
  if (read.start && xTaskCreatePinnedToCore(ota_check_entry, "ota-check", 8192,
                                           nullptr, 1, nullptr, 0) != pdPASS) {
    strcpy(snapshot, "ERR: OTA task spawn failed");
    portENTER_CRITICAL(&ota_check_mux);
    memcpy(ota_check.reply, snapshot, sizeof(snapshot));
    OtaCheckPolicy::complete(ota_check.state, millis(), channel);
    portEXIT_CRITICAL(&ota_check_mux);
    strcpy(reply, snapshot);
    return;
  }
  switch (read.reply) {
    case OtaCheckPolicy::Reply::Cached:
      snprintf(reply, 160, "[%lus ago] %s", (unsigned long)(read.age_ms / 1000), snapshot);
      break;
    case OtaCheckPolicy::Reply::Started:
      strcpy(reply, report_to_serial ? "OTA check started; result follows"
                                     : "OTA check started; read again in a few seconds");
      break;
    case OtaCheckPolicy::Reply::Running:
      strcpy(reply, report_to_serial ? "OTA check running; result follows"
                                     : "OTA check running; read again in a few seconds");
      break;
    case OtaCheckPolicy::Reply::Busy:
      strcpy(reply, "ERR: OTA update busy; retry check later");
      break;
  }
}

// Embedded CA bundle (produced by board_build.embed_files). Weak so non-bundle
// builds still link; we check for presence at runtime.
extern const uint8_t rootca_crt_bundle_start[] asm("_binary_src_certs_x509_crt_bundle_bin_start") __attribute__((weak));
extern const uint8_t rootca_crt_bundle_end[] asm("_binary_src_certs_x509_crt_bundle_bin_end") __attribute__((weak));

// Extract the trailing build hash. For a filename we first drop a ".bin"
// suffix, then take the token after the last '-'. Works for both the manifest
// asset name ("...-v1.16.0-8b084d5.bin" -> "8b084d5") and the embedded
// FIRMWARE_VERSION ("v1.16.0-observer-8b084d5" -> "8b084d5").
static void ota_extractHash(const char* s, char* out, size_t out_sz) {
  if (!s) { if (out_sz) out[0] = 0; return; }
  size_t len = strlen(s);
  if (len > 4 && strcmp(s + len - 4, ".bin") == 0) len -= 4;
  size_t i = len;
  while (i > 0 && s[i - 1] != '-') i--;
  size_t n = len - i;
  if (n >= out_sz) n = out_sz - 1;
  memcpy(out, s + i, n);
  out[n] = 0;
}

// Split a version token "vMAJOR.MINOR.PATCH[.BUILD]" into its base
// ("vMAJOR.MINOR.PATCH") and build number (BUILD, or -1 if there's no 4th
// component). The base has exactly two dots; a third dot introduces the build.
static void ota_parseVersion(const char* ver, char* base_out, size_t base_sz, int* build_out) {
  *build_out = -1;
  if (base_sz) base_out[0] = 0;
  if (!ver) return;
  int dots = 0, third_dot = -1;
  for (int j = 0; ver[j]; j++) {
    if (ver[j] == '.' && ++dots == 3) { third_dot = j; break; }
  }
  if (third_dot >= 0) {
    size_t n = (size_t)third_dot;
    if (n >= base_sz) n = base_sz - 1;
    memcpy(base_out, ver, n);
    base_out[n] = 0;
    *build_out = atoi(ver + third_dot + 1);
  } else {
    strncpy(base_out, ver, base_sz - 1);
    base_out[base_sz - 1] = 0;
  }
}

// Read the compat tag of the image just written to `part`, bounded by the image's own
// length: bytes past it can be a stale, tagged image from an earlier flash.
static bool ota_readImageCompat(const esp_partition_t* part, OtaCompat* out) {
  const esp_partition_pos_t pos = { part->address, part->size };
  esp_image_metadata_t meta;
  if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &meta) != ESP_OK) return false;
  static const size_t kChunk = 2048, kTail = 64;  // tail > tag + value, so a split tag is seen whole
  static uint8_t buf[kTail + kChunk];
  size_t have = 0;
  for (uint32_t off = 0; off < meta.image_len;) {
    size_t n = meta.image_len - off;
    if (n > kChunk) n = kChunk;
    if (esp_partition_read(part, off, buf + have, n) != ESP_OK) return false;
    have += n;
    off += n;
    const char* v = ota_compat_find(buf, have);
    if (v) return ota_compat_parse(v, out);
    if (have > kTail) {
      memmove(buf, buf + have - kTail, kTail);
      have = kTail;
    }
  }
  return false;
}

// Canonical signature of the FLASHED partition table — MUST match
// scripts/partition_signature.py: each entry "type:subtype:offset:size" in
// lowercase hex, sorted by offset, joined by ','. Lets `ota update` compare the
// target build's partition layout (carried in the manifest as partSig) against
// what's actually on this device, instead of a blanket per-variant flag.
static void ota_partitionSignature(char* out, size_t out_sz) {
  struct PE { uint8_t type, subtype; uint32_t off, size; } e[24];
  int n = 0;
  esp_partition_iterator_t it =
      esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, nullptr);
  while (it != nullptr && n < (int)(sizeof(e) / sizeof(e[0]))) {
    const esp_partition_t* p = esp_partition_get(it);
    e[n].type = (uint8_t)p->type;
    e[n].subtype = (uint8_t)p->subtype;
    e[n].off = p->address;
    e[n].size = p->size;
    n++;
    it = esp_partition_next(it);
  }
  esp_partition_iterator_release(it);  // safe on NULL (loop exhausted)
  // insertion sort by offset (matches the script's sort key)
  for (int i = 1; i < n; i++) {
    PE k = e[i];
    int j = i - 1;
    while (j >= 0 && e[j].off > k.off) { e[j + 1] = e[j]; j--; }
    e[j + 1] = k;
  }
  size_t pos = 0;
  if (out_sz) out[0] = 0;
  for (int i = 0; i < n && pos + 1 < out_sz; i++) {
    pos += snprintf(out + pos, out_sz - pos, "%s%x:%x:%x:%x",
                    i ? "," : "", e[i].type, e[i].subtype, (unsigned)e[i].off, (unsigned)e[i].size);
  }
}

// Parameters handed to the worker task; lives on otaFromManifest()'s stack,
// which stays valid because that function blocks until the worker signals done.
struct OtaTaskArgs {
  ESP32Board* self;
  const char* manifest_base;
  const char* current_ver;
  bool dry_run;
  char* reply;
  bool result;
  std::atomic<bool> done;
};

static void ota_task_entry(void* param) {
  OtaTaskArgs* a = static_cast<OtaTaskArgs*>(param);
  a->result = a->self->otaFromManifestImpl(a->manifest_base, a->current_ver, a->dry_run, a->reply);
  a->done.store(true, std::memory_order_release);
  vTaskDelete(nullptr);
}

bool ESP32Board::otaFromManifest(const char* manifest_base, const char* current_ver, bool dry_run, char reply[]) {
  portENTER_CRITICAL(&ota_check_mux);
  const bool allowed = OtaCheckPolicy::beginUpdate(ota_check.state);
  portEXIT_CRITICAL(&ota_check_mux);
  if (!allowed) {
    strcpy(reply, "ERR: OTA check/update running; retry update in a few seconds");
    return false;
  }
  // The TLS handshake (cert-bundle verify) + JSON parse / HTTPUpdate use far more
  // stack than the ~8 KB loop task offers — especially when reached via the deep
  // mesh-receive call chain (it overflows the loopTask canary). Run the work in a
  // dedicated task and block here until it finishes. The stack is freed when the
  // task exits; on a successful update the chip reboots inside it.
  // `ota check` is plain HTTP, so it takes the smaller stack.
  static const uint32_t kOtaCheckTaskStack = 8192;
  static const uint32_t kOtaUpdateTaskStack = 24576;
  NetworkLink& network = activeNetworkLink();
  network.lockSwitching();
  OtaTaskArgs args = { this, manifest_base, current_ver, dry_run, reply, false, {false} };
  TaskHandle_t handle = nullptr;
  const uint32_t stack_bytes = dry_run ? kOtaCheckTaskStack : kOtaUpdateTaskStack;
  BaseType_t ok = xTaskCreatePinnedToCore(ota_task_entry, "ota", stack_bytes, &args, 5, &handle, 1);
  if (ok != pdPASS) {
    network.unlockSwitching();
    portENTER_CRITICAL(&ota_check_mux);
    OtaCheckPolicy::endUpdate(ota_check.state);
    portEXIT_CRITICAL(&ota_check_mux);
    strcpy(reply, "ERR: OTA task spawn failed");
    return false;
  }
  while (!args.done.load(std::memory_order_acquire)) {
#if OTA_DISPLAY_FEEDBACK
    if (!dry_run) OtaDisplay::pump();
#endif
    delay(50);  // Arduino delay() yields to other tasks
  }
  network.unlockSwitching();
  portENTER_CRITICAL(&ota_check_mux);
  OtaCheckPolicy::endUpdate(ota_check.state);
  portEXIT_CRITICAL(&ota_check_mux);
  return args.result;
}

bool ESP32Board::otaFromManifestImpl(const char* manifest_base, const char* current_ver, bool dry_run, char reply[]) {
#if !defined(OTA_MANIFEST_BASE) || !defined(OTA_VARIANT)
  strcpy(reply, "ERR: OTA not configured (build via build.sh)");
  return false;
#else
#if defined(OTA_MANIFEST_BASE_POLL)
  const bool poll_channel = strcmp(manifest_base, ota_resolve_base(OTA_CH_POLL)) == 0;
  if (poll_channel && !ota_poll_available()) {
    strcpy(reply, "ERR: poll OTA unavailable for this firmware variant");
    return false;
  }
#endif
  if (!activeNetworkLink().isConnected()) {
    snprintf(reply, 160, "ERR: %s not connected",
             activeNetworkLink().mediumName());
    return false;
  }

  size_t bundle_len = 0;
  if (rootca_crt_bundle_start != nullptr && rootca_crt_bundle_end != nullptr &&
      rootca_crt_bundle_end > rootca_crt_bundle_start) {
    bundle_len = (size_t)(rootca_crt_bundle_end - rootca_crt_bundle_start);
  }
  if (!dry_run && bundle_len == 0) {
    strcpy(reply, "ERR: no embedded cert bundle");
    return false;
  }

  // --- Fetch this variant's slim manifest ----------------------------------
  // <OTA_MANIFEST_BASE>/<OTA_VARIANT>.json — a ~180 byte per-variant file, not the
  // full config.json.
  char murl[200];
  HTTPClient http;
  WiFiClientSecure mclient;  // only used for the HTTPS (update) path

  if (dry_run) {
    // `ota check`: fetch over PLAIN HTTP. With no TLS handshake the fetch costs
    // negligible heap, so the check runs with the MQTT bridge UP even on no-PSRAM
    // — where the cert-bundle TLS verify would otherwise exhaust internal heap
    // alongside the two live MQTT TLS sessions (free heap collapses to a few KB
    // and the handshake + the bridge both fail). This only reads version info; the
    // firmware download below (ota update) is always TLS-verified. Requires the
    // manifest host to serve /v over HTTP (no forced HTTPS redirect).
    if (strncmp(manifest_base, "https://", 8) == 0) {
      snprintf(murl, sizeof(murl), "http://%s/%s.json", manifest_base + 8, OTA_VARIANT);
    } else {
      snprintf(murl, sizeof(murl), "%s/%s.json", manifest_base, OTA_VARIANT);
    }
    if (!http.begin(murl)) {
      strcpy(reply, "ERR: manifest connect failed");
      return false;
    }
  } else {
    // `ota update`: HTTPS. The bridge is torn down for an update so heap is free,
    // and integrity matters because we're about to flash.
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    mclient.setCACertBundle(rootca_crt_bundle_start, bundle_len);
#else
    mclient.setCACertBundle(rootca_crt_bundle_start);
#endif
    mclient.setTimeout(15000);
    snprintf(murl, sizeof(murl), "%s/%s.json", manifest_base, OTA_VARIANT);
    if (!http.begin(mclient, murl)) {
      strcpy(reply, "ERR: manifest connect failed");
      return false;
    }
  }

  if (!dry_run) { Serial.print("OTA: checking manifest "); Serial.println(murl); }

  // Force HTTP/1.0: a CDN (e.g. Cloudflare) answers HTTP/1.1 with chunked encoding
  // and no Content-Length; the raw chunked stream corrupts the parse. HTTP/1.0
  // yields a Connection: close, unframed body.
  http.useHTTP10(true);
  http.setTimeout(20000);
  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    snprintf(reply, 160, "ERR: manifest HTTP %d", code);
    http.end();
    return false;
  }

  auto* stream = http.getStreamPtr();  // NetworkClient on Arduino 3, WiFiClient on 2
  if (!stream) {
    http.end();
    strcpy(reply, "ERR: manifest connect failed");
    return false;
  }
  stream->setTimeout(20000);  // readBytes honours this, so a slow TLS link != EOF

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, *stream);
  http.end();
  if (err) {
    snprintf(reply, 160, "ERR: manifest parse (%s)", err.c_str());
    return false;
  }

  // Copy fields out before the document is reused/cleared.
  char file_url[200] = {0}, avail_version[40] = {0}, avail_base[40] = {0}, avail_hash[24] = {0};
  strncpy(file_url, doc["file"] | "", sizeof(file_url) - 1);
  strncpy(avail_version, doc["version"] | "", sizeof(avail_version) - 1);
  strncpy(avail_base, doc["baseVersion"] | "", sizeof(avail_base) - 1);
  strncpy(avail_hash, doc["hash"] | "", sizeof(avail_hash) - 1);
  int avail_build = doc["build"] | -1;
  bool legacy_partition_change = doc["partitionChange"] | false;
  char manifest_partsig[256] = {0};
  strncpy(manifest_partsig, doc["partSig"] | "", sizeof(manifest_partsig) - 1);
  doc.clear();

  if (!file_url[0]) {
    strcpy(reply, "ERR: manifest missing file");
    return false;
  }

  // Partition compatibility: prefer the precise per-build signature — compare the
  // target build's partition layout (manifest partSig) to what's actually flashed
  // on THIS device. Refuse only on a real mismatch (OTA can't rewrite the table).
  // Fall back to the legacy bool for manifests that predate partSig.
  bool partition_change;
  if (manifest_partsig[0]) {
    char dev_partsig[256];
    ota_partitionSignature(dev_partsig, sizeof(dev_partsig));
    partition_change = (strcmp(dev_partsig, manifest_partsig) != 0);
  } else {
    partition_change = legacy_partition_change;
  }

  // --- Determine current-vs-available --------------------------------------
  // Our running version token (e.g. "v1.16.0.5"), i.e. current_ver up to the
  // first '-' (which precedes "-observer-<hash>").
  char own_version[40] = {0};
  for (size_t i = 0; current_ver && current_ver[i] && current_ver[i] != '-' && i < sizeof(own_version) - 1; i++) {
    own_version[i] = current_ver[i];
  }
  char own_base[40];
  int own_build;
  ota_parseVersion(own_version, own_base, sizeof(own_base), &own_build);

  // Fallback identity by commit hash (handles pre-build-number / local images that
  // carry no 4th version component). Shared-prefix compare absorbs the 7- vs 8-char
  // git abbreviation difference.
  char cur_hash[24];
  ota_extractHash(current_ver, cur_hash, sizeof(cur_hash));
  size_t lh = strlen(avail_hash), lc = strlen(cur_hash);
  size_t m = (lh < lc) ? lh : lc;
  bool hash_equal = (m >= 7 && strncmp(avail_hash, cur_hash, m) == 0);

  bool same_base = (own_base[0] && avail_base[0] && strcmp(own_base, avail_base) == 0);
  bool have_builds = (own_build >= 0 && avail_build >= 0);
  bool diff_base = (own_base[0] && avail_base[0] && !same_base);
  // Another channel's image always differs (its native base does), even from the same
  // commit; build counters are per channel, so build numbers only compare natively.
  bool cross_channel = (strcmp(manifest_base, OTA_MANIFEST_BASE) != 0);

  int behind = 0;
  bool up_to_date;
  if (cross_channel) {
    up_to_date = false;
  } else if (same_base && have_builds) {
    behind = avail_build - own_build;
    up_to_date = (behind <= 0);
  } else if (diff_base) {
    up_to_date = false;  // different base version is always an update
  } else {
    up_to_date = hash_equal;  // unknown build numbers -> fall back to hash
  }

  // Display strings carry the short commit hash in the same form as the asset
  // filename, e.g. "v1.16.0.2 (5acfdd7)" (or just the hash if there's no version).
  char avail_disp[72], own_disp[72];
  if (avail_version[0]) snprintf(avail_disp, sizeof(avail_disp), "%s (%s)", avail_version, avail_hash);
  else                  snprintf(avail_disp, sizeof(avail_disp), "%s", avail_hash);
  if (own_version[0])   snprintf(own_disp, sizeof(own_disp), "%s (%s)", own_version, cur_hash);
  else                  snprintf(own_disp, sizeof(own_disp), "%s", cur_hash);
  const char* pc_note = partition_change ? " [partition change: cable flash]" : "";

  // --- Report (dry run / `ota check`) --------------------------------------
  // Returns true iff an OTA-applicable update is available (not up-to-date and not
  // a partition-change build). `ota check` ignores the return and just shows the
  // reply; `ota update` uses it to decide whether to actually schedule the flash.
  if (dry_run) {
    if (up_to_date) {
      snprintf(reply, 160, "up to date: %s", avail_disp);
    } else if (cross_channel) {
      snprintf(reply, 160, "update available: %s -> %s (channel switch)%s", own_disp, avail_disp, pc_note);
    } else if (same_base && have_builds) {
      snprintf(reply, 160, "update available: %s -> %s (%d behind)%s", own_disp, avail_disp, behind, pc_note);
    } else if (diff_base) {
      snprintf(reply, 160, "update available: %s -> %s (new base)%s", own_disp, avail_disp, pc_note);
    } else {
      snprintf(reply, 160, "update available: %s -> %s%s", own_disp, avail_disp, pc_note);
    }
    return (!up_to_date && !partition_change);
  }

  // --- Gates (real `ota update`) -------------------------------------------
  if (partition_change) {
    snprintf(reply, 160, "ERR: %s needs cable flash (partition change)", avail_disp);
    return false;
  }
  if (up_to_date) {
#if OTA_DISPLAY_FEEDBACK
    OtaDisplay::cancel(OtaDisplay::Source::Manifest);
#endif
    snprintf(reply, 160, "OK: already up to date: %s", avail_disp);
    return false;
  }

  // --- Stream the .bin (the manifest's full URL) into the inactive OTA slot -
  Serial.printf("OTA: update %s -> %s\n", own_disp, avail_disp);
  Serial.print("OTA: downloading "); Serial.println(file_url);
  inhibit_sleep = true;  // keep awake through the flash

  WiFiClientSecure uclient;
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  uclient.setCACertBundle(rootca_crt_bundle_start, bundle_len);
#else
  uclient.setCACertBundle(rootca_crt_bundle_start);
#endif
  uclient.setTimeout(20000);

  // HTTPUpdate overrides the client timeout with its own (default 8 s), shorter than
  // a cold CDN/GitHub fetch of the .bin; size it here instead.
  HTTPUpdate httpUpdate(30000);

  // Console progress to the USB serial (always on; MESH_DEBUG is off on the default
  // observer profile). Non-capturing lambdas + a file-static decile.
  static int ota_progress_decile;
  ota_progress_decile = -1;
  httpUpdate.onProgress([](int cur, int total) {
#if OTA_DISPLAY_FEEDBACK
    OtaDisplay::progress(OtaDisplay::Source::Manifest, cur > 0 ? cur : 0, total > 0 ? total : 0);
#endif
    if (total <= 0) return;
    int d = (int)((int64_t)cur * 10 / total);
    if (d != ota_progress_decile) { ota_progress_decile = d; Serial.printf("OTA: %d%%\n", d * 10); }
  });
  httpUpdate.onEnd([]() { Serial.println("OTA: write complete"); });
  httpUpdate.rebootOnUpdate(false);
  t_httpUpdate_return ret = httpUpdate.update(uclient, file_url);
  if (ret != HTTP_UPDATE_OK && Update.isRunning()) Update.abort();
  auto restart = []() {
#if OTA_DISPLAY_FEEDBACK
    OtaDisplay::finish(OtaDisplay::Source::Manifest);
    const uint32_t started = millis();
    while (!OtaDisplay::restartReady(OtaDisplay::Source::Manifest, started)) {
      vTaskDelay(pdMS_TO_TICKS(20));
    }
#endif
    ESP.restart();
  };
  if (ret == HTTP_UPDATE_OK && !cross_channel) restart();
  if (ret == HTTP_UPDATE_OK && cross_channel) {
    const esp_partition_t* running = esp_ota_get_running_partition();
    const esp_partition_t* target = esp_ota_get_boot_partition();
    OtaCompat own = {0, 0}, img = {0, 0};
    const char* volatile own_tag = ota_compat_tag;  // volatile: the tag must stay in the image
    ota_compat_parse(own_tag + sizeof(OTA_COMPAT_TAG) - 1, &own);
    bool tagged = target && target != running && ota_readImageCompat(target, &img);
    if (tagged && ota_compat_ok(own, img)) {
      Serial.println("OTA: channel switch compatible, rebooting...");
      delay(100);
      restart();
    }
    // Point boot back at the running image so the refused build never starts.
    bool reverted = (esp_ota_set_boot_partition(running) == ESP_OK);
    inhibit_sleep = false;
    if (!tagged) {
      snprintf(reply, 160, "ERR: channel switch refused: %s has no compat tag; cable flash%s",
               avail_disp, reverted ? "" : " [boot revert FAILED]");
    } else {
      snprintf(reply, 160, "ERR: channel switch refused: target compat %d/%x < this node %d/%x; cable flash%s",
               img.gen, img.caps, own.gen, own.caps, reverted ? "" : " [boot revert FAILED]");
    }
    Serial.print("OTA: "); Serial.println(reply);
    return false;
  }

  // Only reached on failure.
  inhibit_sleep = false;
  snprintf(reply, 160, "ERR: OTA failed (%d): %s", (int)ret,
           httpUpdate.getLastErrorString().c_str());
  Serial.print("OTA: FAILED - "); Serial.println(reply);
  return false;
#endif  // OTA_MANIFEST_BASE && OTA_VARIANT
}
#else
void ESP32Board::otaCheck(uint8_t channel, const char* current_ver, char reply[],
                          bool report_to_serial) {
  (void)report_to_serial;
  strcpy(reply, "ERR: not supported");
}
bool ESP32Board::otaFromManifest(const char* manifest_base, const char* current_ver, bool dry_run, char reply[]) {
  strcpy(reply, "ERR: not supported");
  return false;
}
#endif  // WITH_MQTT_BRIDGE

#endif  // ESP_PLATFORM
