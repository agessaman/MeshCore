#include <gtest/gtest.h>

#include <string>

#define WITH_MQTT_BRIDGE 1
#define PROGMEM
#include "helpers/MQTTPrefsSerializer.h"

class InputStream : public Stream {
public:
  explicit InputStream(const std::string& text) : _text(text) {}
  int available() override { return static_cast<int>(_text.size() - _pos); }
  int read() override { return _pos < _text.size() ? _text[_pos++] : -1; }
  int peek() override { return _pos < _text.size() ? _text[_pos] : -1; }
private:
  std::string _text;
  size_t _pos = 0;
};

class OutputStream : public Stream {
public:
  size_t write(uint8_t byte) override { _text.push_back(static_cast<char>(byte)); return 1; }
  size_t print(int value, int = DEC) override { return appendNumber(value); }
  size_t print(unsigned int value, int = DEC) override { return appendNumber(value); }
  size_t print(long value, int = DEC) override { return appendNumber(value); }
  size_t print(unsigned long value, int = DEC) override { return appendNumber(value); }
  size_t print(long long value, int = DEC) override { return appendNumber(value); }
  size_t print(unsigned long long value, int = DEC) override { return appendNumber(value); }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  const std::string& text() const { return _text; }
private:
  template <typename T> size_t appendNumber(T value) {
    const std::string number = std::to_string(value);
    _text += number;
    return number.size();
  }
  std::string _text;
};

class StickyFailingStream : public Stream {
public:
  explicit StickyFailingStream(size_t limit) : _limit(limit) {}
  size_t write(uint8_t) override {
    if (_failed || _written >= _limit) {
      _failed = true;
      return 0;
    }
    ++_written;
    return 1;
  }
  size_t print(int value, int = DEC) override {
    const std::string number = std::to_string(value);
    return Print::print(number.c_str());
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  bool failed() const { return _failed; }
private:
  size_t _limit;
  size_t _written = 0;
  bool _failed = false;
};

static MQTTPrefs defaults() {
  MQTTPrefs prefs = {};
  prefs.mqtt_status_enabled = 1;
  prefs.mqtt_packets_enabled = 1;
  prefs.mqtt_tx_enabled = 2;
  prefs.mqtt_rx_enabled = 1;
  prefs.mqtt_status_interval = 300000;
  prefs.wifi_power_save = 1;
  prefs.timezone_offset = -7;
  prefs.radio_watchdog_minutes = 5;
  prefs.alert_wifi_minutes = 30;
  prefs.alert_mqtt_minutes = 240;
  prefs.alert_min_interval_min = 60;
  prefs.mqtt_neighbors_interval = MQTT_NEIGHBORS_DEFAULT_INTERVAL_MS;
  prefs.display_timeout_secs = DISPLAY_TIMEOUT_DEFAULT_SECS;
  prefs.display_flip = 0;
  prefs.mqtt_breaker_probe_min = MQTTConnectionPolicy::kBreakerProbeDefaultMinutes;
  prefs.mqtt_selfheal_enabled = 0;
  prefs.poll_interval_min = MQTT_POLL_INTERVAL_DEFAULT;
  prefs.poll_status_hours = MQTT_POLL_STATUS_HOURS_DEFAULT;
  prefs.poll_community = MQTT_POLL_COMMUNITY_DEFAULT;
  prefs.poll_limit = MQTT_POLL_LIMIT_DEFAULT;
  strcpy(prefs.snmp_community, "public");
  for (int i = 0; i < MQTT_PREFS_SLOT_COUNT; ++i) {
    strcpy(prefs.mqtt_slot_preset[i], "none");
    prefs.mqtt_slot_packet_filter[i] = 0xffff;
  }
  return prefs;
}

TEST(MQTTPrefsSerializer, RoundTripsEveryGroupAndNumericSlotKeys) {
  MQTTPrefs source = defaults();
  strcpy(source.wifi_ssid, "mesh-net");
  strcpy(source.wifi_password, "p\\\"ass\nword");
  strcpy(source.timezone_string, "MST7MDT,M3.2.0");
  strcpy(source.mqtt_ntp_server, "time.example");
  strcpy(source.mqtt_origin, "observer-one");
  strcpy(source.mqtt_iata, "SEA");
  source.mqtt_neighbors_enabled = 1;
  source.mqtt_neighbors_interval = MQTT_NEIGHBORS_MAX_INTERVAL_MS;
  strcpy(source.mqtt_owner_public_key,
         "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
  strcpy(source.mqtt_email, "owner@example.com");
  strcpy(source.mqtt_slot_preset[5], "custom");
  strcpy(source.mqtt_slot_host[5], "broker.example");
  source.mqtt_slot_port[5] = 65535;
  strcpy(source.mqtt_slot_username[5], "user-six");
  strcpy(source.mqtt_slot_password[5], "secret-six");
  strcpy(source.mqtt_slot_token[5], "token-six");
  strcpy(source.mqtt_slot_topic[5], "mesh/{iata}/{type}");
  strcpy(source.mqtt_slot_audience[5], "audience-six");
  source.mqtt_slot_packet_filter[5] = 0x8001;
  source.snmp_enabled = 1;
  source.radio_watchdog_minutes = 120;
  source.alert_enabled = 1;
  source.network_setup_complete = 1;
  strcpy(source.alert_psk_hex, "0123456789abcdef0123456789abcdef");
  strcpy(source.alert_hashtag, "#ops");
  strcpy(source.alert_region, "PNW");

  OutputStream output;
  MQTTPrefsSerializer writer(&source);
  ASSERT_TRUE(writer.saveSerial(output));
  EXPECT_NE(std::string::npos, output.text().find("slot6:{")) << output.text();
  EXPECT_NE(std::string::npos, output.text().find("packet_filter:32769")) << output.text();

  MQTTPrefs loaded = defaults();
  InputStream input(output.text());
  MQTTPrefsSerializer reader(&loaded);
  ASSERT_TRUE(reader.loadSerial(input)) << output.text();
  bool repaired = true;
  ASSERT_TRUE(reader.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_STREQ(source.wifi_password, loaded.wifi_password);
  EXPECT_STREQ(source.mqtt_owner_public_key, loaded.mqtt_owner_public_key);
  EXPECT_STREQ(source.mqtt_slot_host[5], loaded.mqtt_slot_host[5]);
  EXPECT_EQ(65535, loaded.mqtt_slot_port[5]);
  EXPECT_EQ(0x8001, loaded.mqtt_slot_packet_filter[5]);
  EXPECT_EQ(MQTT_NEIGHBORS_MAX_INTERVAL_MS, loaded.mqtt_neighbors_interval);
  EXPECT_STREQ("PNW", loaded.alert_region);
  EXPECT_EQ(1, loaded.network_setup_complete);
}

TEST(MQTTPrefsSerializer, NetworkOnboardingSupportsWifiAndEthernetOnlyInstalls) {
  MQTTPrefs prefs = defaults();
  EXPECT_FALSE(mqttNetworkSetupComplete(&prefs));

  strcpy(prefs.wifi_ssid, "existing-install");
  EXPECT_TRUE(mqttNetworkSetupComplete(&prefs));

  prefs.wifi_ssid[0] = 0;
  prefs.network_setup_complete = 1;
  EXPECT_TRUE(mqttNetworkSetupComplete(&prefs));
}

TEST(MQTTPrefsSerializer, MissingOptionalKeysKeepDefaults) {
  MQTTPrefs prefs = defaults();
  InputStream input("{version:1,mqtt:{origin:\"changed\"}}");
  MQTTPrefsSerializer serializer(&prefs);
  ASSERT_TRUE(serializer.loadSerial(input));
  bool repaired = true;
  ASSERT_TRUE(serializer.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_STREQ("changed", prefs.mqtt_origin);
  EXPECT_EQ(1, prefs.mqtt_packets_enabled);
  EXPECT_EQ(300000u, prefs.mqtt_status_interval);
  EXPECT_EQ(0xffff, prefs.mqtt_slot_packet_filter[5]);
}

TEST(MQTTPrefsSerializer, RequiresSupportedVersion) {
  MQTTPrefs missing = defaults();
  InputStream no_version("{wifi:{ssid:\"x\"}}");
  MQTTPrefsSerializer missing_serializer(&missing);
  ASSERT_TRUE(missing_serializer.loadSerial(no_version));
  bool repaired = false;
  EXPECT_FALSE(missing_serializer.apply(&repaired));

  MQTTPrefs future = defaults();
  InputStream future_input("{version:2,wifi:{ssid:\"x\"}}");
  MQTTPrefsSerializer future_serializer(&future);
  ASSERT_TRUE(future_serializer.loadSerial(future_input));
  EXPECT_TRUE(future_serializer.hasFutureVersion());
  EXPECT_FALSE(future_serializer.apply(&repaired));
}

TEST(MQTTPrefsSerializer, FutureVersionProbeIgnoresV1FieldTypeChanges) {
  InputStream probe_input("{version:2,wifi:{power_save:\"max\"}}");
  MQTTPrefsVersionProbe probe;
  ASSERT_TRUE(probe.loadSerial(probe_input));
  EXPECT_TRUE(probe.hasFutureVersion());

  // The same image is not valid under v1, demonstrating why recovery must
  // probe the version before invoking the current schema.
  MQTTPrefs prefs = defaults();
  InputStream v1_input("{version:2,wifi:{power_save:\"max\"}}");
  MQTTPrefsSerializer v1(&prefs);
  EXPECT_FALSE(v1.loadSerial(v1_input));

  for (const char* future_text : {
           "{version:2,this_key_is_too_long:1}",
           "{version:2,x:[1]}",
           "{version:2,wifi:{ssid:\"torn\"}"}) {
    InputStream future_input(future_text);
    MQTTPrefsVersionProbe future_probe;
    EXPECT_FALSE(future_probe.loadSerial(future_input)) << future_text;
    EXPECT_TRUE(future_probe.hasFutureVersion()) << future_text;
  }
}

TEST(MQTTPrefsSerializer, VersionIsWrittenAsTheFirstRootProperty) {
  MQTTPrefs prefs = defaults();
  MQTTPrefsSerializer writer(&prefs);
  OutputStream output;
  ASSERT_TRUE(writer.saveSerial(output));
  EXPECT_EQ(0u, output.text().find("{version:1,")) << output.text();
}

TEST(MQTTPrefsSerializer, FutureGrammarAheadOfVersionCannotBeRecognizedAsFuture) {
  // Why the version-first invariant is part of the format rather than a style
  // preference. These two files differ only in key order, and only the
  // compliant one keeps its preservation guarantee on this firmware.
  InputStream compliant("{version:2,x:[1]}");
  MQTTPrefsVersionProbe compliant_probe;
  EXPECT_FALSE(compliant_probe.loadSerial(compliant));
  EXPECT_TRUE(compliant_probe.hasFutureVersion());

  InputStream violating("{x:[1],version:2}");
  MQTTPrefsVersionProbe violating_probe;
  EXPECT_FALSE(violating_probe.loadSerial(violating));
  EXPECT_FALSE(violating_probe.hasFutureVersion());
}

TEST(MQTTPrefsSerializer, RejectsDuplicateKnownKey) {
  MQTTPrefs prefs = defaults();
  InputStream input("{version:1,mqtt:{origin:\"one\",origin:\"two\"}}");
  MQTTPrefsSerializer serializer(&prefs);
  EXPECT_FALSE(serializer.loadSerial(input));
}

TEST(MQTTPrefsSerializer, RejectsOverlongStringAndIntegerOverflow) {
  MQTTPrefs prefs = defaults();
  InputStream long_string(
      "{version:1,wifi:{ssid:\"12345678901234567890123456789012\"}}");
  MQTTPrefsSerializer string_serializer(&prefs);
  EXPECT_FALSE(string_serializer.loadSerial(long_string));

  prefs = defaults();
  InputStream overflow("{version:1,mqtt:{slot1:{port:999999999999}}}");
  MQTTPrefsSerializer number_serializer(&prefs);
  EXPECT_FALSE(number_serializer.loadSerial(overflow));

  prefs = defaults();
  InputStream quoted_number("{version:\"1\"}");
  MQTTPrefsSerializer quoted_number_serializer(&prefs);
  EXPECT_FALSE(quoted_number_serializer.loadSerial(quoted_number));

  prefs = defaults();
  InputStream bare_string("{version:1,wifi:{ssid:meshnet}}");
  MQTTPrefsSerializer bare_string_serializer(&prefs);
  EXPECT_FALSE(bare_string_serializer.loadSerial(bare_string));
}

TEST(MQTTPrefsSerializer, RejectsScalarObjectShapeMismatches) {
  MQTTPrefs prefs = defaults();
  InputStream object_version("{version:{x:1}}");
  MQTTPrefsSerializer object_version_serializer(&prefs);
  EXPECT_FALSE(object_version_serializer.loadSerial(object_version));

  prefs = defaults();
  InputStream object_port("{version:1,mqtt:{slot1:{port:{x:1883}}}}");
  MQTTPrefsSerializer object_port_serializer(&prefs);
  EXPECT_FALSE(object_port_serializer.loadSerial(object_port));

  prefs = defaults();
  InputStream scalar_mqtt("{version:1,mqtt:1}");
  MQTTPrefsSerializer scalar_mqtt_serializer(&prefs);
  EXPECT_FALSE(scalar_mqtt_serializer.loadSerial(scalar_mqtt));

  prefs = defaults();
  InputStream scalar_slot("{version:1,mqtt:{slot1:1}}");
  MQTTPrefsSerializer scalar_slot_serializer(&prefs);
  EXPECT_FALSE(scalar_slot_serializer.loadSerial(scalar_slot));
}

TEST(MQTTPrefsSerializer, RepairsSemanticRanges) {
  MQTTPrefs prefs = defaults();
  InputStream input(
      "{version:1,wifi:{power_save:9},time:{utc_offset:99},"
      "mqtt:{tx_enabled:7,status:{enabled:3,interval_ms:10},"
      "neighbors:{enabled:3,interval_ms:100},slot1:{port:-1,packet_filter:-2}},"
      "radio:{watchdog_min:121},alert:{rate_limit_min:1}}");
  MQTTPrefsSerializer serializer(&prefs);
  ASSERT_TRUE(serializer.loadSerial(input));
  bool repaired = false;
  ASSERT_TRUE(serializer.apply(&repaired));
  EXPECT_TRUE(repaired);
  EXPECT_EQ(1, prefs.wifi_power_save);
  EXPECT_EQ(-7, prefs.timezone_offset);
  EXPECT_EQ(2, prefs.mqtt_tx_enabled);
  EXPECT_EQ(300000u, prefs.mqtt_status_interval);
  EXPECT_EQ(MQTT_NEIGHBORS_OFF, prefs.mqtt_neighbors_enabled);  // corrupt fails safe
  EXPECT_EQ(MQTT_NEIGHBORS_DEFAULT_INTERVAL_MS, prefs.mqtt_neighbors_interval);
  EXPECT_EQ(0, prefs.mqtt_slot_port[0]);
  EXPECT_EQ(0xffff, prefs.mqtt_slot_packet_filter[0]);
  EXPECT_EQ(5, prefs.radio_watchdog_minutes);
  EXPECT_EQ(60, prefs.alert_min_interval_min);
}

TEST(MQTTPrefsSerializer, RepairsTextValuesToSafeDefaults) {
  MQTTPrefs prefs = defaults();
  InputStream input(
      "{version:1,time:{ntp_server:\"bad/host\"},mqtt:{iata:\"sea\","
      "owner:{public_key:\"not-a-key\"},slot1:{preset:\"not-a-preset\"},"
      "slot2:{preset:\"analyzer-us\"},slot3:{preset:\"analyzer-us\"}},"
      "alert:{psk_hex:\"not-hex\",hashtag:\"#stale\"}}");
  MQTTPrefsSerializer serializer(&prefs);
  ASSERT_TRUE(serializer.loadSerial(input));
  bool repaired = false;
  ASSERT_TRUE(serializer.apply(&repaired));
  EXPECT_TRUE(repaired);
  EXPECT_STREQ("SEA", prefs.mqtt_iata);
  EXPECT_STREQ("", prefs.mqtt_ntp_server);
  EXPECT_STREQ("", prefs.mqtt_owner_public_key);
  EXPECT_STREQ("none", prefs.mqtt_slot_preset[0]);
  EXPECT_STREQ("analyzer-us", prefs.mqtt_slot_preset[1]);
  // Historical firmware allowed duplicate aliases. Preserve them on load;
  // current setters prevent creating new duplicates without silently changing
  // a deployed configuration during migration.
  EXPECT_STREQ("analyzer-us", prefs.mqtt_slot_preset[2]);
  EXPECT_STREQ("", prefs.alert_psk_hex);
  EXPECT_STREQ("", prefs.alert_hashtag);
}

TEST(MQTTPrefsSerializer, LateParseOrVersionFailureCannotMutateLivePrefs) {
  MQTTPrefs live = defaults();
  strcpy(live.wifi_ssid, "live-network");

  MQTTPrefs scratch = defaults();
  InputStream truncated("{wifi:{ssid:\"uncommitted\"},version:1");
  MQTTPrefsSerializer truncated_serializer(&scratch);
  EXPECT_FALSE(truncated_serializer.loadSerial(truncated));
  EXPECT_STREQ("live-network", live.wifi_ssid);

  scratch = defaults();
  InputStream future("{wifi:{ssid:\"future-network\"},version:2}");
  MQTTPrefsSerializer future_serializer(&scratch);
  ASSERT_TRUE(future_serializer.loadSerial(future));
  EXPECT_TRUE(future_serializer.hasFutureVersion());
  bool repaired = false;
  EXPECT_FALSE(future_serializer.apply(&repaired));
  EXPECT_STREQ("live-network", live.wifi_ssid);
}

TEST(MQTTPrefsSerializer, StickyShortWriteFailsTheCompleteSave) {
  MQTTPrefs prefs = defaults();
  MQTTPrefsSerializer serializer(&prefs);
  StickyFailingStream output(20);
  EXPECT_FALSE(serializer.saveSerial(output));
  EXPECT_TRUE(output.failed());
}

TEST(MQTTPrefsSerializer, SaveNormalizationIsIdempotentAgainstKnownDefaults) {
  MQTTPrefs prefs = defaults();
  prefs.timezone_offset = 99;
  strcpy(prefs.mqtt_ntp_server, "bad/host");
  strcpy(prefs.mqtt_iata, "not-iata");
  strcpy(prefs.mqtt_slot_preset[0], "not-a-preset");

  MQTTPrefs repair_defaults = defaults();
  repair_defaults.timezone_offset = -7;
  strcpy(repair_defaults.mqtt_iata, "sea");
  strcpy(repair_defaults.mqtt_slot_preset[0], "analyzer-us");

  MQTTPrefsSerializer writer(&prefs, &repair_defaults);
  bool repaired = false;
  ASSERT_TRUE(writer.normalize(&repaired));
  EXPECT_TRUE(repaired);
  EXPECT_EQ(-7, prefs.timezone_offset);
  EXPECT_STREQ("", prefs.mqtt_ntp_server);
  EXPECT_STREQ("SEA", prefs.mqtt_iata);
  EXPECT_STREQ("none", prefs.mqtt_slot_preset[0]);

  OutputStream output;
  ASSERT_TRUE(writer.saveSerial(output));

  MQTTPrefs loaded = defaults();
  InputStream input(output.text());
  MQTTPrefsSerializer reader(&loaded);
  ASSERT_TRUE(reader.loadSerial(input));
  repaired = true;
  ASSERT_TRUE(reader.apply(&repaired));
  EXPECT_FALSE(repaired) << output.text();
}

TEST(MQTTPrefsSerializer, DisplayTimeoutRoundTrips) {
  for (uint16_t secs : {(uint16_t)0, (uint16_t)45, DISPLAY_TIMEOUT_MAX_SECS}) {
    MQTTPrefs source = defaults();
    source.display_timeout_secs = secs;

    OutputStream output;
    MQTTPrefsSerializer writer(&source);
    ASSERT_TRUE(writer.saveSerial(output)) << secs;

    MQTTPrefs loaded = defaults();
    InputStream input(output.text());
    MQTTPrefsSerializer reader(&loaded);
    ASSERT_TRUE(reader.loadSerial(input)) << secs;
    bool repaired = false;
    ASSERT_TRUE(reader.apply(&repaired)) << secs;
    EXPECT_FALSE(repaired) << secs;
    EXPECT_EQ(secs, loaded.display_timeout_secs);
  }
}

TEST(MQTTPrefsSerializer, DisplayFlipRoundTripsAndRepairs) {
  MQTTPrefs source = defaults();
  EXPECT_EQ(0, source.display_flip);
  source.display_flip = 1;

  OutputStream output;
  MQTTPrefsSerializer writer(&source);
  ASSERT_TRUE(writer.saveSerial(output));

  MQTTPrefs loaded = defaults();
  InputStream input(output.text());
  MQTTPrefsSerializer reader(&loaded);
  ASSERT_TRUE(reader.loadSerial(input));
  bool repaired = false;
  ASSERT_TRUE(reader.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_EQ(1, loaded.display_flip);

  MQTTPrefs prefs = defaults();
  InputStream bogus("{version:1,display:{flip:7}}");
  MQTTPrefsSerializer bogus_serializer(&prefs);
  ASSERT_TRUE(bogus_serializer.loadSerial(bogus));
  repaired = false;
  ASSERT_TRUE(bogus_serializer.apply(&repaired));
  EXPECT_TRUE(repaired);
  EXPECT_EQ(0, prefs.display_flip);
}

// 0 is "board default", not 0 dBm; it must survive a save so a later build can
// still move the default. Files from older firmware have no tx_power at all.
TEST(MQTTPrefsSerializer, WifiTxPowerRoundTripsDefaultsAndRepairs) {
  MQTTPrefs source = defaults();
  EXPECT_EQ(WifiTxPowerPolicy::kBoardDefault, source.wifi_tx_power);
  for (uint8_t dbm : {(uint8_t)0, (uint8_t)2, (uint8_t)15, (uint8_t)20}) {
    source.wifi_tx_power = dbm;
    OutputStream output;
    MQTTPrefsSerializer writer(&source);
    ASSERT_TRUE(writer.saveSerial(output)) << (int)dbm;

    MQTTPrefs loaded = defaults();
    loaded.wifi_tx_power = 7;
    InputStream input(output.text());
    MQTTPrefsSerializer reader(&loaded);
    ASSERT_TRUE(reader.loadSerial(input)) << (int)dbm;
    bool repaired = false;
    ASSERT_TRUE(reader.apply(&repaired)) << (int)dbm;
    EXPECT_FALSE(repaired) << (int)dbm;
    EXPECT_EQ(dbm, loaded.wifi_tx_power);
  }

  MQTTPrefs legacy = defaults();
  InputStream old_file("{version:1,wifi:{ssid:\"home\",power_save:1}}");
  MQTTPrefsSerializer legacy_serializer(&legacy);
  ASSERT_TRUE(legacy_serializer.loadSerial(old_file));
  bool repaired = false;
  ASSERT_TRUE(legacy_serializer.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_EQ(WifiTxPowerPolicy::kBoardDefault, legacy.wifi_tx_power);

  for (const char* bogus_text : {"{version:1,wifi:{tx_power:1}}",
                                 "{version:1,wifi:{tx_power:21}}",
                                 "{version:1,wifi:{tx_power:-3}}"}) {
    MQTTPrefs prefs = defaults();
    InputStream bogus(bogus_text);
    MQTTPrefsSerializer bogus_serializer(&prefs);
    ASSERT_TRUE(bogus_serializer.loadSerial(bogus)) << bogus_text;
    repaired = false;
    ASSERT_TRUE(bogus_serializer.apply(&repaired)) << bogus_text;
    EXPECT_TRUE(repaired) << bogus_text;
    EXPECT_EQ(WifiTxPowerPolicy::kBoardDefault, prefs.wifi_tx_power) << bogus_text;
  }
}

// Files from older firmware have no breaker_min; they keep the 30-minute
// default without a repair write.
TEST(MQTTPrefsSerializer, BreakerIntervalRoundTripsDefaultsAndRepairs) {
  MQTTPrefs source = defaults();
  EXPECT_EQ(MQTTConnectionPolicy::kBreakerProbeDefaultMinutes, source.mqtt_breaker_probe_min);
  for (uint8_t minutes : {(uint8_t)10, (uint8_t)17, (uint8_t)30}) {
    source.mqtt_breaker_probe_min = minutes;
    OutputStream output;
    MQTTPrefsSerializer writer(&source);
    ASSERT_TRUE(writer.saveSerial(output)) << (int)minutes;

    MQTTPrefs loaded = defaults();
    loaded.mqtt_breaker_probe_min = 20;
    InputStream input(output.text());
    MQTTPrefsSerializer reader(&loaded);
    ASSERT_TRUE(reader.loadSerial(input)) << (int)minutes;
    bool repaired = false;
    ASSERT_TRUE(reader.apply(&repaired)) << (int)minutes;
    EXPECT_FALSE(repaired) << (int)minutes;
    EXPECT_EQ(minutes, loaded.mqtt_breaker_probe_min);
  }

  MQTTPrefs legacy = defaults();
  InputStream old_file("{version:1,mqtt:{origin:\"node\",advert_verify:0}}");
  MQTTPrefsSerializer legacy_serializer(&legacy);
  ASSERT_TRUE(legacy_serializer.loadSerial(old_file));
  bool repaired = false;
  ASSERT_TRUE(legacy_serializer.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_EQ(MQTTConnectionPolicy::kBreakerProbeDefaultMinutes, legacy.mqtt_breaker_probe_min);

  for (const char* bogus_text : {"{version:1,mqtt:{breaker_min:0}}",
                                 "{version:1,mqtt:{breaker_min:9}}",
                                 "{version:1,mqtt:{breaker_min:31}}",
                                 "{version:1,mqtt:{breaker_min:-5}}"}) {
    MQTTPrefs prefs = defaults();
    prefs.mqtt_breaker_probe_min = 12;
    InputStream bogus(bogus_text);
    MQTTPrefsSerializer bogus_serializer(&prefs);
    ASSERT_TRUE(bogus_serializer.loadSerial(bogus)) << bogus_text;
    repaired = false;
    ASSERT_TRUE(bogus_serializer.apply(&repaired)) << bogus_text;
    EXPECT_TRUE(repaired) << bogus_text;
    EXPECT_EQ(MQTTConnectionPolicy::kBreakerProbeDefaultMinutes, prefs.mqtt_breaker_probe_min)
        << bogus_text;
  }
}

// Self-heal is opt-in: files from older firmware have no selfheal key and
// stay off without a repair write.
TEST(MQTTPrefsSerializer, SelfHealRoundTripsDefaultsAndRepairs) {
  MQTTPrefs source = defaults();
  EXPECT_EQ(0, source.mqtt_selfheal_enabled);
  for (uint8_t value : {(uint8_t)0, (uint8_t)1}) {
    source.mqtt_selfheal_enabled = value;
    OutputStream output;
    MQTTPrefsSerializer writer(&source);
    ASSERT_TRUE(writer.saveSerial(output)) << (int)value;

    MQTTPrefs loaded = defaults();
    loaded.mqtt_selfheal_enabled = value ? 0 : 1;
    InputStream input(output.text());
    MQTTPrefsSerializer reader(&loaded);
    ASSERT_TRUE(reader.loadSerial(input)) << (int)value;
    bool repaired = false;
    ASSERT_TRUE(reader.apply(&repaired)) << (int)value;
    EXPECT_FALSE(repaired) << (int)value;
    EXPECT_EQ(value, loaded.mqtt_selfheal_enabled);
  }

  MQTTPrefs legacy = defaults();
  InputStream old_file("{version:1,mqtt:{origin:\"node\",breaker_min:20}}");
  MQTTPrefsSerializer legacy_serializer(&legacy);
  ASSERT_TRUE(legacy_serializer.loadSerial(old_file));
  bool repaired = false;
  ASSERT_TRUE(legacy_serializer.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_EQ(0, legacy.mqtt_selfheal_enabled);

  for (const char* bogus_text : {"{version:1,mqtt:{selfheal:2}}",
                                 "{version:1,mqtt:{selfheal:-1}}"}) {
    MQTTPrefs prefs = defaults();
    prefs.mqtt_selfheal_enabled = 1;
    InputStream bogus(bogus_text);
    MQTTPrefsSerializer bogus_serializer(&prefs);
    ASSERT_TRUE(bogus_serializer.loadSerial(bogus)) << bogus_text;
    repaired = false;
    ASSERT_TRUE(bogus_serializer.apply(&repaired)) << bogus_text;
    EXPECT_TRUE(repaired) << bogus_text;
    EXPECT_EQ(0, prefs.mqtt_selfheal_enabled) << bogus_text;
  }
}

static MQTTPrefs loadNeighbors(const char* json, bool* repaired) {
  MQTTPrefs prefs = defaults();
  prefs.mqtt_neighbors_enabled = 0xee;  // must be overwritten
  InputStream input(json);
  MQTTPrefsSerializer serializer(&prefs);
  EXPECT_TRUE(serializer.loadSerial(input)) << json;
  *repaired = false;
  EXPECT_TRUE(serializer.apply(repaired)) << json;
  return prefs;
}

TEST(MQTTPrefsSerializer, NeighborsModeRoundTripsAndKeepsEnabledReadableByOlderFirmware) {
  struct { uint8_t mode; const char* written; } cases[] = {
    {MQTT_NEIGHBORS_AUTO, "neighbors:{enabled:0,mode:0,"},
    {MQTT_NEIGHBORS_ON, "neighbors:{enabled:1,mode:1,"},
    {MQTT_NEIGHBORS_OFF, "neighbors:{enabled:0,mode:2,"},
  };
  for (const auto& c : cases) {
    MQTTPrefs source = defaults();
    source.mqtt_neighbors_enabled = c.mode;
    OutputStream output;
    MQTTPrefsSerializer writer(&source);
    ASSERT_TRUE(writer.saveSerial(output));
    // Older firmware validates "enabled" as 0/1; it must never need repairing,
    // or the rewrite would drop "mode".
    EXPECT_NE(std::string::npos, output.text().find(c.written)) << output.text();

    bool repaired = true;
    MQTTPrefs loaded = loadNeighbors(output.text().c_str(), &repaired);
    EXPECT_FALSE(repaired) << (int)c.mode;
    EXPECT_EQ(c.mode, loaded.mqtt_neighbors_enabled);
  }
}

TEST(MQTTPrefsSerializer, NeighborsFileWithoutModeMapsTheOldBoolean) {
  bool repaired = true;
  // enabled:0 was both "never set" and "off"; both now mean auto.
  EXPECT_EQ(MQTT_NEIGHBORS_AUTO,
            loadNeighbors("{version:1,mqtt:{neighbors:{enabled:0,interval_ms:86400000}}}",
                          &repaired).mqtt_neighbors_enabled);
  EXPECT_FALSE(repaired);  // no fleet-wide rewrite on upgrade
  EXPECT_EQ(MQTT_NEIGHBORS_ON,
            loadNeighbors("{version:1,mqtt:{neighbors:{enabled:1,interval_ms:86400000}}}",
                          &repaired).mqtt_neighbors_enabled);
  EXPECT_FALSE(repaired);
  EXPECT_EQ(MQTT_NEIGHBORS_OFF,
            loadNeighbors("{version:1,mqtt:{neighbors:{enabled:9,interval_ms:86400000}}}",
                          &repaired).mqtt_neighbors_enabled);
  EXPECT_TRUE(repaired);
}

TEST(MQTTPrefsSerializer, NeighborsModeWinsAndRepairsFailSafe) {
  bool repaired = false;
  // Off survives a rollback: older firmware left enabled:0 and mode alone.
  EXPECT_EQ(MQTT_NEIGHBORS_OFF,
            loadNeighbors("{version:1,mqtt:{neighbors:{enabled:0,mode:2}}}",
                          &repaired).mqtt_neighbors_enabled);
  EXPECT_FALSE(repaired);
  EXPECT_EQ(MQTT_NEIGHBORS_OFF,
            loadNeighbors("{version:1,mqtt:{neighbors:{enabled:0,mode:7}}}",
                          &repaired).mqtt_neighbors_enabled);
  EXPECT_TRUE(repaired);
  // An "enabled" that disagrees with "mode" is rewritten so older firmware sees the truth.
  EXPECT_EQ(MQTT_NEIGHBORS_AUTO,
            loadNeighbors("{version:1,mqtt:{neighbors:{enabled:1,mode:0}}}",
                          &repaired).mqtt_neighbors_enabled);
  EXPECT_TRUE(repaired);
}

TEST(MQTTPrefsSerializer, SlotNeighborsRoundTripDefaultAutoAndRepairOff) {
  MQTTPrefs source = defaults();
  source.mqtt_slot_neighbors[0] = MQTT_NEIGHBORS_ON;
  source.mqtt_slot_neighbors[3] = MQTT_NEIGHBORS_OFF;
  OutputStream output;
  MQTTPrefsSerializer writer(&source);
  ASSERT_TRUE(writer.saveSerial(output));

  MQTTPrefs loaded = defaults();
  InputStream input(output.text());
  MQTTPrefsSerializer reader(&loaded);
  ASSERT_TRUE(reader.loadSerial(input));
  bool repaired = true;
  ASSERT_TRUE(reader.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_EQ(MQTT_NEIGHBORS_ON, loaded.mqtt_slot_neighbors[0]);
  EXPECT_EQ(MQTT_NEIGHBORS_AUTO, loaded.mqtt_slot_neighbors[1]);
  EXPECT_EQ(MQTT_NEIGHBORS_OFF, loaded.mqtt_slot_neighbors[3]);

  // Written before the key existed: auto, and not a repair.
  MQTTPrefs older = defaults();
  InputStream older_input("{version:1,mqtt:{slot1:{preset:\"comchan\"}}}");
  MQTTPrefsSerializer older_reader(&older);
  ASSERT_TRUE(older_reader.loadSerial(older_input));
  bool older_repaired = true;
  ASSERT_TRUE(older_reader.apply(&older_repaired));
  EXPECT_FALSE(older_repaired);
  EXPECT_EQ(MQTT_NEIGHBORS_AUTO, older.mqtt_slot_neighbors[0]);

  bool bad_repaired = false;
  MQTTPrefs bad = loadNeighbors("{version:1,mqtt:{slot2:{neighbors:5}}}", &bad_repaired);
  EXPECT_TRUE(bad_repaired);
  EXPECT_EQ(MQTT_NEIGHBORS_OFF, bad.mqtt_slot_neighbors[1]);
}

TEST(MQTTPrefsSerializer, NeighborsNormalizeKeepsTheInMemoryMode) {
  for (uint8_t mode : {MQTT_NEIGHBORS_AUTO, MQTT_NEIGHBORS_ON, MQTT_NEIGHBORS_OFF}) {
    MQTTPrefs prefs = defaults();
    prefs.mqtt_neighbors_enabled = mode;
    MQTTPrefsSerializer serializer(&prefs);
    bool repaired = true;
    ASSERT_TRUE(serializer.normalize(&repaired));
    EXPECT_FALSE(repaired) << (int)mode;
    EXPECT_EQ(mode, prefs.mqtt_neighbors_enabled);
  }
}

TEST(MQTTPrefsSerializer, AdvertVerifyDefaultsOffRoundTripsAndRepairs) {
  MQTTPrefs source = defaults();
  EXPECT_EQ(0, source.mqtt_advert_verify);
  source.mqtt_advert_verify = 1;

  OutputStream output;
  MQTTPrefsSerializer writer(&source);
  ASSERT_TRUE(writer.saveSerial(output));

  MQTTPrefs loaded = defaults();
  InputStream input(output.text());
  MQTTPrefsSerializer reader(&loaded);
  ASSERT_TRUE(reader.loadSerial(input));
  bool repaired = false;
  ASSERT_TRUE(reader.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_EQ(1, loaded.mqtt_advert_verify);

  // A file written before the key existed keeps the off default.
  MQTTPrefs older = defaults();
  InputStream legacy("{version:1,mqtt:{rx_enabled:1}}");
  MQTTPrefsSerializer legacy_serializer(&older);
  ASSERT_TRUE(legacy_serializer.loadSerial(legacy));
  repaired = false;
  ASSERT_TRUE(legacy_serializer.apply(&repaired));
  EXPECT_EQ(0, older.mqtt_advert_verify);

  MQTTPrefs prefs = defaults();
  InputStream bogus("{version:1,mqtt:{advert_verify:5}}");
  MQTTPrefsSerializer bogus_serializer(&prefs);
  ASSERT_TRUE(bogus_serializer.loadSerial(bogus));
  repaired = false;
  ASSERT_TRUE(bogus_serializer.apply(&repaired));
  EXPECT_TRUE(repaired);
  EXPECT_EQ(0, prefs.mqtt_advert_verify);
}

TEST(MQTTPrefsSerializer, RepairsDisplayTimeoutOutOfRange) {
  MQTTPrefs prefs = defaults();
  InputStream input("{version:1,display:{timeout_s:99999}}");
  MQTTPrefsSerializer serializer(&prefs);
  ASSERT_TRUE(serializer.loadSerial(input));
  bool repaired = false;
  ASSERT_TRUE(serializer.apply(&repaired));
  EXPECT_TRUE(repaired);
  EXPECT_EQ(DISPLAY_TIMEOUT_DEFAULT_SECS, prefs.display_timeout_secs);

  prefs = defaults();
  InputStream negative("{version:1,display:{timeout_s:-5}}");
  MQTTPrefsSerializer negative_serializer(&prefs);
  ASSERT_TRUE(negative_serializer.loadSerial(negative));
  repaired = false;
  ASSERT_TRUE(negative_serializer.apply(&repaired));
  EXPECT_TRUE(repaired);
  EXPECT_EQ(DISPLAY_TIMEOUT_DEFAULT_SECS, prefs.display_timeout_secs);
}

TEST(MQTTPrefsSerializer, PrefsWrittenBeforeTheDisplayGroupStillLoad) {
  // Upgrade path: a /mqtt.json from firmware without the display group must
  // load cleanly and keep the default rather than collapsing to 0 ("stay on").
  MQTTPrefs prefs = defaults();
  InputStream input("{version:1,radio:{watchdog_min:5}}");
  MQTTPrefsSerializer serializer(&prefs);
  ASSERT_TRUE(serializer.loadSerial(input));
  bool repaired = false;
  ASSERT_TRUE(serializer.apply(&repaired));
  EXPECT_EQ(DISPLAY_TIMEOUT_DEFAULT_SECS, prefs.display_timeout_secs);
}

TEST(MQTTPrefsSerializer, UnknownGroupsAreIgnoredSoAppendedKeysAreDowngradeSafe) {
  // The mirror of the case above, and the reason appending `display` needed no
  // MQTT_PREFS_JSON_FORMAT_VERSION bump: firmware that predates a group skips
  // it rather than failing the load.
  MQTTPrefs prefs = defaults();
  InputStream input(
      "{version:1,display:{timeout_s:45},future:{thing:1,nested:{x:2}}}");
  MQTTPrefsSerializer serializer(&prefs);
  ASSERT_TRUE(serializer.loadSerial(input));
  bool repaired = false;
  ASSERT_TRUE(serializer.apply(&repaired));
  EXPECT_EQ(45, prefs.display_timeout_secs);
}

TEST(MQTTPrefsSerializer, UnknownKeysInsideAKnownGroupAreDowngradeSafe) {
  // Firmware that predates wifi.setup_complete sees it as an unknown key in a
  // known group; the rest of the group must still load.
  MQTTPrefs prefs = defaults();
  InputStream input(
      "{version:1,wifi:{ssid:\"home\",future_key:1,power_save:2}}");
  MQTTPrefsSerializer serializer(&prefs);
  ASSERT_TRUE(serializer.loadSerial(input));
  bool repaired = false;
  ASSERT_TRUE(serializer.apply(&repaired));
  EXPECT_STREQ("home", prefs.wifi_ssid);
  EXPECT_EQ(2, prefs.wifi_power_save);
}

TEST(MQTTPrefsSerializer, SlotIataRoundTripsAndDefaultsEmpty) {
  MQTTPrefs source = defaults();
  strcpy(source.mqtt_iata, "SAT");
  strcpy(source.mqtt_slot_iata[1], "CRP");

  OutputStream output;
  MQTTPrefsSerializer writer(&source);
  ASSERT_TRUE(writer.saveSerial(output));
  EXPECT_NE(std::string::npos, output.text().find("iata:\"CRP\"")) << output.text();

  MQTTPrefs loaded = defaults();
  InputStream input(output.text());
  MQTTPrefsSerializer reader(&loaded);
  ASSERT_TRUE(reader.loadSerial(input)) << output.text();
  bool repaired = true;
  ASSERT_TRUE(reader.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_STREQ("SAT", loaded.mqtt_iata);
  EXPECT_STREQ("CRP", loaded.mqtt_slot_iata[1]);
  for (int i = 0; i < MQTT_PREFS_SLOT_COUNT; ++i) {
    if (i != 1) EXPECT_STREQ("", loaded.mqtt_slot_iata[i]) << i;
  }
}

TEST(MQTTPrefsSerializer, PrefsWrittenBeforeSlotIataStillLoad) {
  // Upgrade path: a slot group without the key keeps an empty override, so the
  // slot follows mqtt.iata exactly as it did before.
  MQTTPrefs prefs = defaults();
  InputStream input(
      "{version:1,mqtt:{iata:\"SEA\",slot1:{preset:\"analyzer-us\"}}}");
  MQTTPrefsSerializer serializer(&prefs);
  ASSERT_TRUE(serializer.loadSerial(input));
  bool repaired = false;
  ASSERT_TRUE(serializer.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_STREQ("", prefs.mqtt_slot_iata[0]);
}

TEST(MQTTPrefsSerializer, RepairsSlotIataCaseAndDropsInvalidOverrides) {
  MQTTPrefs prefs = defaults();
  InputStream input(
      "{version:1,mqtt:{iata:\"SEA\",slot1:{iata:\"den\"},"
      "slot2:{iata:\"toolong\"},slot3:{iata:\"a/b\"}}}");
  MQTTPrefsSerializer serializer(&prefs);
  ASSERT_TRUE(serializer.loadSerial(input));
  bool repaired = false;
  ASSERT_TRUE(serializer.apply(&repaired));
  EXPECT_TRUE(repaired);
  EXPECT_STREQ("DEN", prefs.mqtt_slot_iata[0]);
  // Invalid overrides are cleared, not repaired to a default, so those slots
  // fall back to the node-wide code.
  EXPECT_STREQ("", prefs.mqtt_slot_iata[1]);
  EXPECT_STREQ("", prefs.mqtt_slot_iata[2]);
  EXPECT_STREQ("SEA", prefs.mqtt_iata);
}

TEST(MQTTPrefsSerializer, ObserverSettingsSavePreservesPollConfiguration) {
  const std::string target = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  const std::string config =
      "{version:1,wifi:{ssid:\"before\"},poll:{enabled:1,consent:1,url:\"https://analyzer.example\","
      "slot:2,interval_min:90,status_hours:12,community:0,requests:1,limit:3,t1:\"" + target +
      "\",pw1:3,pass1:\"guest-password\"}}";
  MQTTPrefs prefs = defaults();
  InputStream input(config);
  MQTTPrefsSerializer reader(&prefs);
  ASSERT_TRUE(reader.loadSerial(input));
  bool repaired = true;
  ASSERT_TRUE(reader.apply(&repaired));
  EXPECT_FALSE(repaired);

  strcpy(prefs.wifi_ssid, "after");
  OutputStream output;
  MQTTPrefsSerializer writer(&prefs);
  ASSERT_TRUE(writer.normalize(&repaired));
  EXPECT_FALSE(repaired);
  ASSERT_TRUE(writer.saveSerial(output));

  MQTTPrefs saved = defaults();
  InputStream saved_input(output.text());
  MQTTPrefsSerializer saved_reader(&saved);
  ASSERT_TRUE(saved_reader.loadSerial(saved_input));
  ASSERT_TRUE(saved_reader.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_STREQ("after", saved.wifi_ssid);
  EXPECT_EQ(1, saved.poll_enabled);
  EXPECT_EQ(1, saved.poll_consent);
  EXPECT_STREQ("https://analyzer.example", saved.poll_url);
  EXPECT_EQ(2, saved.poll_slot);
  EXPECT_EQ(90, saved.poll_interval_min);
  EXPECT_EQ(12, saved.poll_status_hours);
  EXPECT_EQ(0, saved.poll_community);
  EXPECT_EQ(1, saved.poll_requests);
  EXPECT_EQ(3, saved.poll_limit);
  char saved_target[65];
  mesh_poll::formatTargetHex(saved.poll_targets[0], saved_target);
  EXPECT_EQ(target, saved_target);
  EXPECT_EQ(MQTT_POLL_PW_CUSTOM, saved.poll_pw_mode[0]);
  EXPECT_STREQ("guest-password", saved.poll_pw[0]);
}

static MQTTPrefs loadPoll(const char* json, bool* repaired) {
  MQTTPrefs prefs = defaults();
  InputStream input(json);
  MQTTPrefsSerializer serializer(&prefs);
  EXPECT_TRUE(serializer.loadSerial(input)) << json;
  EXPECT_TRUE(serializer.apply(repaired)) << json;
  return prefs;
}

static const char* kPollKey =
    "ab0123456789cdefab0123456789cdefab0123456789cdefab0123456789cdef";
static const char* kPollKey2 =
    "01010101010101010101010101010101010101010101010101010101010101c0";

TEST(MQTTPrefsSerializer, PollRoundTripsAPopulatedObject) {
  MQTTPrefs source = defaults();
  source.poll_enabled = 1;
  source.poll_consent = 1;
  strcpy(source.poll_url, "https://corescope.example/api");
  source.poll_slot = 2;
  source.poll_interval_min = 90;
  source.poll_status_hours = 12;
  source.poll_community = 0;
  ASSERT_EQ(mesh_poll::TargetHex::Ok,
            mesh_poll::parseTargetHex(kPollKey, source.poll_targets[0], nullptr));
  source.poll_pw_mode[0] = MQTT_POLL_PW_HELLO;
  ASSERT_EQ(mesh_poll::TargetHex::Ok,
            mesh_poll::parseTargetHex(kPollKey2, source.poll_targets[1], nullptr));
  source.poll_pw_mode[1] = MQTT_POLL_PW_AUTO;

  OutputStream output;
  MQTTPrefsSerializer writer(&source);
  ASSERT_TRUE(writer.saveSerial(output));
  EXPECT_NE(std::string::npos, output.text().find("poll:{")) << output.text();
  EXPECT_NE(std::string::npos, output.text().find("interval_min:90")) << output.text();
  EXPECT_NE(std::string::npos, output.text().find(kPollKey)) << output.text();

  MQTTPrefs loaded = defaults();
  InputStream input(output.text());
  MQTTPrefsSerializer reader(&loaded);
  ASSERT_TRUE(reader.loadSerial(input)) << output.text();
  bool repaired = true;
  ASSERT_TRUE(reader.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_EQ(1, loaded.poll_enabled);
  EXPECT_EQ(1, loaded.poll_consent);
  EXPECT_STREQ("https://corescope.example/api", loaded.poll_url);
  EXPECT_EQ(2, loaded.poll_slot);
  EXPECT_EQ(90, loaded.poll_interval_min);
  EXPECT_EQ(12, loaded.poll_status_hours);
  EXPECT_EQ(0, loaded.poll_community);
  EXPECT_EQ(0, memcmp(source.poll_targets[0], loaded.poll_targets[0], 32));
  EXPECT_EQ(0, memcmp(source.poll_targets[1], loaded.poll_targets[1], 32));
  EXPECT_EQ(MQTT_POLL_PW_HELLO, loaded.poll_pw_mode[0]);
  EXPECT_EQ(MQTT_POLL_PW_AUTO, loaded.poll_pw_mode[1]);
  EXPECT_TRUE(mesh_poll::targetIsEmpty(loaded.poll_targets[2]));
}

TEST(MQTTPrefsSerializer, PollObjectMissingKeepsDefaultsWithoutRepair) {
  bool repaired = true;
  MQTTPrefs prefs = loadPoll("{version:1,wifi:{ssid:\"mesh\"}}", &repaired);
  EXPECT_FALSE(repaired);
  EXPECT_EQ(0, prefs.poll_enabled);
  EXPECT_EQ(0, prefs.poll_consent);
  EXPECT_STREQ("", prefs.poll_url);
  EXPECT_EQ(0, prefs.poll_slot);
  EXPECT_EQ(MQTT_POLL_INTERVAL_DEFAULT, prefs.poll_interval_min);
  EXPECT_EQ(MQTT_POLL_STATUS_HOURS_DEFAULT, prefs.poll_status_hours);
  EXPECT_EQ(MQTT_POLL_COMMUNITY_DEFAULT, prefs.poll_community);
  EXPECT_TRUE(mesh_poll::targetIsEmpty(prefs.poll_targets[0]));
  EXPECT_EQ(0, prefs.poll_pw_mode[0]);
}

TEST(MQTTPrefsSerializer, PollRepairsEachOutOfRangeRule) {
  bool repaired = false;
  MQTTPrefs prefs = loadPoll(
      "{version:1,poll:{interval_min:29,status_hours:2,slot:7,pw1:4,community:4,consent:5,enabled:2}}",
      &repaired);
  EXPECT_TRUE(repaired);
  EXPECT_EQ(MQTT_POLL_INTERVAL_DEFAULT, prefs.poll_interval_min);
  EXPECT_EQ(MQTT_POLL_STATUS_HOURS_DEFAULT, prefs.poll_status_hours);
  EXPECT_EQ(0, prefs.poll_slot);
  EXPECT_EQ(0, prefs.poll_pw_mode[0]);
  EXPECT_EQ(MQTT_POLL_COMMUNITY_DEFAULT, prefs.poll_community);
  EXPECT_EQ(0, prefs.poll_consent);
  EXPECT_EQ(0, prefs.poll_enabled);

  repaired = false;
  prefs = loadPoll("{version:1,poll:{interval_min:1441,status_hours:0,slot:-1}}", &repaired);
  EXPECT_TRUE(repaired);
  EXPECT_EQ(MQTT_POLL_INTERVAL_DEFAULT, prefs.poll_interval_min);
  EXPECT_EQ(MQTT_POLL_STATUS_HOURS_DEFAULT, prefs.poll_status_hours);
  EXPECT_EQ(0, prefs.poll_slot);

  repaired = false;
  prefs = loadPoll("{version:1,poll:{url:\"ftp://nope.example\"}}", &repaired);
  EXPECT_TRUE(repaired);
  EXPECT_STREQ("", prefs.poll_url);

  repaired = false;
  prefs = loadPoll("{version:1,poll:{url:\"https://corescope.example/\"}}", &repaired);
  EXPECT_TRUE(repaired);
  EXPECT_STREQ("https://corescope.example", prefs.poll_url);

  repaired = false;
  prefs = loadPoll("{version:1,poll:{url:\"https://corescope.example\"}}", &repaired);
  EXPECT_FALSE(repaired);
  EXPECT_STREQ("https://corescope.example", prefs.poll_url);

  const std::string bad_target =
      std::string("{version:1,poll:{t1:\"abcd\",pw1:2,t2:\"") + std::string(64, '0') + "\"}}";
  repaired = false;
  prefs = loadPoll(bad_target.c_str(), &repaired);
  EXPECT_TRUE(repaired);
  EXPECT_TRUE(mesh_poll::targetIsEmpty(prefs.poll_targets[0]));
  EXPECT_EQ(0, prefs.poll_pw_mode[0]);
  EXPECT_TRUE(mesh_poll::targetIsEmpty(prefs.poll_targets[1]));

  const std::string upper(64, 'A');
  const std::string upper_json = "{version:1,poll:{t1:\"" + upper + "\",pw1:1}}";
  repaired = false;
  prefs = loadPoll(upper_json.c_str(), &repaired);
  EXPECT_TRUE(repaired);
  uint8_t expect[32];
  ASSERT_EQ(mesh_poll::TargetHex::Ok, mesh_poll::parseTargetHex(std::string(64, 'a').c_str(), expect, nullptr));
  EXPECT_EQ(0, memcmp(expect, prefs.poll_targets[0], 32));
  EXPECT_EQ(MQTT_POLL_PW_BLANK, prefs.poll_pw_mode[0]);

  repaired = false;
  prefs = loadPoll(
      "{version:1,poll:{enabled:1,url:\"https://corescope.example\",slot:1,consent:0}}",
      &repaired);
  EXPECT_FALSE(repaired);   // consent gates only the key upload
  EXPECT_EQ(1, prefs.poll_enabled);
  EXPECT_EQ(1, prefs.poll_slot);
  EXPECT_STREQ("https://corescope.example", prefs.poll_url);

  repaired = false;
  prefs = loadPoll(
      "{version:1,poll:{enabled:1,url:\"\",slot:1,consent:0}}",
      &repaired);
  EXPECT_FALSE(repaired);   // local mode: blank URL with a slot survives load
  EXPECT_EQ(1, prefs.poll_enabled);
  EXPECT_EQ(1, prefs.poll_slot);

  repaired = false;
  prefs = loadPoll(
      "{version:1,poll:{enabled:1,url:\"\",slot:0,consent:1}}",
      &repaired);
  EXPECT_TRUE(repaired);   // local mode needs a slot
  EXPECT_EQ(0, prefs.poll_enabled);

  repaired = false;
  prefs = loadPoll(
      "{version:1,poll:{enabled:1,url:\"https://corescope.example\",slot:0,consent:1}}",
      &repaired);
  EXPECT_FALSE(repaired);   // no slot: the policy's broker hosts may pick one
  EXPECT_EQ(1, prefs.poll_enabled);

  repaired = false;
  prefs = loadPoll(
      "{version:1,poll:{enabled:1,consent:1,slot:6,interval_min:1440,status_hours:24,"
      "url:\"http://corescope.example\"}}",
      &repaired);
  EXPECT_FALSE(repaired);
  EXPECT_EQ(1, prefs.poll_enabled);
  EXPECT_EQ(6, prefs.poll_slot);
  EXPECT_EQ(1440, prefs.poll_interval_min);
  EXPECT_EQ(24, prefs.poll_status_hours);
}

TEST(MQTTPrefsSerializer, PollKeysFitTheSerializerLimit) {
  const char* keys[] = {
      "poll", "enabled", "consent", "url", "slot", "interval_min", "status_hours",
      "community", "t1", "t2", "t3", "t4", "t5", "t6", "t7", "t8",
      "pw1", "pw2", "pw3", "pw4", "pw5", "pw6", "pw7", "pw8", "requests",
      "pass1", "pass2", "pass3", "pass4", "pass5", "pass6", "pass7", "pass8", "limit",
  };
  for (const char* key : keys) {
    EXPECT_LE(strlen(key), 15u) << key;
  }
}

TEST(MQTTPrefsSerializer, PollRequestsAndCustomPasswordRoundTrip) {
  MQTTPrefs source = defaults();
  source.poll_requests = 1;
  ASSERT_EQ(mesh_poll::TargetHex::Ok,
            mesh_poll::parseTargetHex(kPollKey, source.poll_targets[0], nullptr));
  source.poll_pw_mode[0] = MQTT_POLL_PW_CUSTOM;
  strcpy(source.poll_pw[0], "a\"b\\c/~!");
  ASSERT_EQ(mesh_poll::TargetHex::Ok,
            mesh_poll::parseTargetHex(kPollKey2, source.poll_targets[1], nullptr));
  source.poll_pw_mode[1] = MQTT_POLL_PW_CUSTOM;
  strcpy(source.poll_pw[1], "fifteen-chars-x");

  OutputStream output;
  MQTTPrefsSerializer writer(&source);
  ASSERT_TRUE(writer.saveSerial(output));
  EXPECT_NE(std::string::npos, output.text().find("requests:1")) << output.text();
  EXPECT_NE(std::string::npos, output.text().find("pw1:3")) << output.text();

  MQTTPrefs loaded = defaults();
  InputStream input(output.text());
  MQTTPrefsSerializer reader(&loaded);
  ASSERT_TRUE(reader.loadSerial(input)) << output.text();
  bool repaired = true;
  ASSERT_TRUE(reader.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_EQ(1, loaded.poll_requests);
  EXPECT_EQ(MQTT_POLL_PW_CUSTOM, loaded.poll_pw_mode[0]);
  EXPECT_STREQ("a\"b\\c/~!", loaded.poll_pw[0]);
  EXPECT_EQ(MQTT_POLL_PW_CUSTOM, loaded.poll_pw_mode[1]);
  EXPECT_STREQ("fifteen-chars-x", loaded.poll_pw[1]);
  EXPECT_EQ(0, memcmp(source.poll_pw, loaded.poll_pw, sizeof(source.poll_pw)));
}

TEST(MQTTPrefsSerializer, PollFileWithoutNewKeysLoadsUnchanged) {
  // Written by firmware that predates poll.requests and custom passwords.
  const std::string old_file =
      std::string("{version:1,wifi:{ssid:\"mesh\"},poll:{enabled:1,consent:1,"
                  "url:\"https://corescope.example\",slot:1,interval_min:90,status_hours:12,"
                  "community:0,t1:\"") + kPollKey + "\",pw1:2,t2:\"" + kPollKey2 +
      "\",pw2:1,t3:\"\",pw3:0,t4:\"\",pw4:0,t5:\"\",pw5:0,t6:\"\",pw6:0,t7:\"\",pw7:0,"
      "t8:\"\",pw8:0}}";
  bool repaired = true;
  MQTTPrefs prefs = loadPoll(old_file.c_str(), &repaired);
  EXPECT_FALSE(repaired);
  EXPECT_EQ(1, prefs.poll_enabled);
  EXPECT_EQ(90, prefs.poll_interval_min);
  EXPECT_EQ(MQTT_POLL_PW_HELLO, prefs.poll_pw_mode[0]);
  EXPECT_EQ(MQTT_POLL_PW_BLANK, prefs.poll_pw_mode[1]);
  EXPECT_EQ(MQTT_POLL_REQUESTS_DEFAULT, prefs.poll_requests);
  EXPECT_EQ(MQTT_POLL_LIMIT_DEFAULT, prefs.poll_limit);
  const char zero[MQTT_POLL_MAX_TARGETS][MQTT_POLL_PW_MAX_LEN + 1] = {};
  EXPECT_EQ(0, memcmp(zero, prefs.poll_pw, sizeof(zero)));

  // Re-saving keeps every old key and value, then adds the new keys after them.
  OutputStream output;
  MQTTPrefsSerializer writer(&prefs);
  ASSERT_TRUE(writer.saveSerial(output));
  const std::string& text = output.text();
  const size_t pw8 = text.find("pw8:0");
  ASSERT_NE(std::string::npos, pw8) << text;
  EXPECT_LT(pw8, text.find("requests:0")) << text;
  EXPECT_LT(pw8, text.find("pass1:\"\"")) << text;
}

TEST(MQTTPrefsSerializer, PollLimitRoundTripsAndRepairs) {
  MQTTPrefs source = defaults();
  EXPECT_EQ(8, source.poll_limit);
  source.poll_limit = 3;
  OutputStream output;
  MQTTPrefsSerializer writer(&source);
  ASSERT_TRUE(writer.saveSerial(output));
  EXPECT_NE(std::string::npos, output.text().find("limit:3")) << output.text();
  MQTTPrefs loaded = defaults();
  InputStream input(output.text());
  MQTTPrefsSerializer reader(&loaded);
  ASSERT_TRUE(reader.loadSerial(input)) << output.text();
  bool repaired = true;
  ASSERT_TRUE(reader.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_EQ(3, loaded.poll_limit);

  for (const char* bad : {"{version:1,poll:{limit:0}}", "{version:1,poll:{limit:9}}"}) {
    repaired = false;
    MQTTPrefs prefs = loadPoll(bad, &repaired);
    EXPECT_TRUE(repaired) << bad;
    EXPECT_EQ(MQTT_POLL_LIMIT_DEFAULT, prefs.poll_limit) << bad;
  }
}

TEST(MQTTPrefsSerializer, PollGpsRoundTripsAndRepairs) {
  MQTTPrefs source = defaults();
  EXPECT_EQ(0, source.poll_gps);
  source.poll_gps = 1;
  OutputStream output;
  MQTTPrefsSerializer writer(&source);
  ASSERT_TRUE(writer.saveSerial(output));
  EXPECT_NE(std::string::npos, output.text().find("gps:1")) << output.text();
  MQTTPrefs loaded = defaults();
  InputStream input(output.text());
  MQTTPrefsSerializer reader(&loaded);
  ASSERT_TRUE(reader.loadSerial(input)) << output.text();
  bool repaired = true;
  ASSERT_TRUE(reader.apply(&repaired));
  EXPECT_FALSE(repaired);
  EXPECT_EQ(1, loaded.poll_gps);

  repaired = false;
  MQTTPrefs prefs = loadPoll("{version:1,poll:{gps:2}}", &repaired);
  EXPECT_TRUE(repaired);
  EXPECT_EQ(MQTT_POLL_GPS_DEFAULT, prefs.poll_gps);

  // Written before poll.gps existed: off, no rewrite.
  repaired = false;
  prefs = loadPoll("{version:1,poll:{limit:3}}", &repaired);
  EXPECT_FALSE(repaired);
  EXPECT_EQ(0, prefs.poll_gps);
}

TEST(MQTTPrefsSerializer, PollRepairsRequestsAndPasswords) {
  bool repaired = false;
  MQTTPrefs prefs = loadPoll("{version:1,poll:{requests:2}}", &repaired);
  EXPECT_TRUE(repaired);
  EXPECT_EQ(0, prefs.poll_requests);

  const std::string target = std::string("t1:\"") + kPollKey + "\"";

  // Custom mode with no password falls back to auto.
  repaired = false;
  prefs = loadPoll(("{version:1,poll:{" + target + ",pw1:3}}").c_str(), &repaired);
  EXPECT_TRUE(repaired);
  EXPECT_EQ(MQTT_POLL_PW_AUTO, prefs.poll_pw_mode[0]);

  // A password without custom mode is dropped.
  repaired = false;
  prefs = loadPoll(("{version:1,poll:{" + target + ",pw1:2,pass1:\"stray\"}}").c_str(),
                   &repaired);
  EXPECT_TRUE(repaired);
  EXPECT_EQ(MQTT_POLL_PW_HELLO, prefs.poll_pw_mode[0]);
  EXPECT_STREQ("", prefs.poll_pw[0]);

  // A password that breaks the character rules is dropped with its mode.
  repaired = false;
  prefs = loadPoll(("{version:1,poll:{" + target + ",pw1:3,pass1:\"a b\"}}").c_str(),
                   &repaired);
  EXPECT_TRUE(repaired);
  EXPECT_EQ(MQTT_POLL_PW_AUTO, prefs.poll_pw_mode[0]);
  EXPECT_STREQ("", prefs.poll_pw[0]);

  // An empty entry keeps no password.
  repaired = false;
  prefs = loadPoll("{version:1,poll:{t2:\"\",pw2:3,pass2:\"orphan\"}}", &repaired);
  EXPECT_TRUE(repaired);
  EXPECT_EQ(MQTT_POLL_PW_AUTO, prefs.poll_pw_mode[1]);
  EXPECT_STREQ("", prefs.poll_pw[1]);

  // A malformed target drops its password too.
  repaired = false;
  prefs = loadPoll("{version:1,poll:{t1:\"abcd\",pw1:3,pass1:\"secret\"}}", &repaired);
  EXPECT_TRUE(repaired);
  EXPECT_EQ(MQTT_POLL_PW_AUTO, prefs.poll_pw_mode[0]);
  EXPECT_STREQ("", prefs.poll_pw[0]);

  // A valid custom entry is not a repair.
  repaired = true;
  prefs = loadPoll(("{version:1,poll:{" + target + ",pw1:3,pass1:\"guest\",requests:1}}").c_str(),
                   &repaired);
  EXPECT_FALSE(repaired);
  EXPECT_EQ(MQTT_POLL_PW_CUSTOM, prefs.poll_pw_mode[0]);
  EXPECT_STREQ("guest", prefs.poll_pw[0]);
  EXPECT_EQ(1, prefs.poll_requests);
}

TEST(MQTTPrefsSerializer, PollPasswordLongerThanStorageFailsTheLoad) {
  // Same strict-length rule as every other string field.
  const std::string json = std::string("{version:1,poll:{pass1:\"") + std::string(16, 'x') + "\"}}";
  MQTTPrefs prefs = defaults();
  InputStream input(json);
  MQTTPrefsSerializer reader(&prefs);
  EXPECT_FALSE(reader.loadSerial(input));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
