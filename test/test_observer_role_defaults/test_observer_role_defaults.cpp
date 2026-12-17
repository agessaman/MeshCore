#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <string>

#define WITH_MQTT_BRIDGE 1
#define PROGMEM
#include <Arduino.h>

// In-memory stand-in for the Arduino FS API that ObserverConfig.cpp uses.
class File : public Stream {
public:
  File() = default;
  explicit File(std::shared_ptr<std::string> data) : _data(std::move(data)) {}
  operator bool() const { return _data != nullptr; }
  size_t write(uint8_t byte) override { return write(&byte, 1); }
  size_t write(const uint8_t* bytes, size_t size) override {
    _data->append(reinterpret_cast<const char*>(bytes), size);
    return size;
  }
  int available() override { return _data ? static_cast<int>(_data->size() - _pos) : 0; }
  int read() override { return available() > 0 ? static_cast<uint8_t>((*_data)[_pos++]) : -1; }
  int peek() override { return available() > 0 ? static_cast<uint8_t>((*_data)[_pos]) : -1; }
  int read(uint8_t* dest, size_t size) {
    const size_t count = std::min(size, static_cast<size_t>(available()));
    memcpy(dest, _data->data() + _pos, count);
    _pos += count;
    return static_cast<int>(count);
  }
  size_t size() const { return _data->size(); }
  void close() { _data.reset(); _pos = 0; }

private:
  std::shared_ptr<std::string> _data;
  size_t _pos = 0;
};

class MemoryFileSystem {
public:
  std::map<std::string, std::shared_ptr<std::string>> files;

  void put(const char* path, const std::string& text) {
    files[path] = std::make_shared<std::string>(text);
  }
  bool exists(const char* path) const { return files.count(path) != 0; }
  File open(const char* path, const char* mode = "r", bool = false) {
    if (mode[0] == 'w') put(path, "");
    auto it = files.find(path);
    return it == files.end() ? File() : File(it->second);
  }
  bool remove(const char* path) { return files.erase(path) != 0; }
  bool rename(const char* from, const char* to) {
    if (!exists(from) || exists(to)) return false;
    files[to] = files[from];
    files.erase(from);
    return true;
  }
  void mkdir(const char*) {}
};

#define FILESYSTEM MemoryFileSystem
#include "../../src/helpers/ObserverConfig.cpp"

namespace {

constexpr uint8_t kTxOff = 0;
constexpr uint8_t kTxAll = 1;
constexpr uint8_t kTxAdvert = 2;

struct Observer {
  uint8_t ota_channel = 0;
  ObserverConfig config;

  Observer(MemoryFileSystem& fs, ObserverRole role) : config(nullptr, nullptr, &ota_channel, role) {
    MQTTPrefsAtomicStore::LegacyUpgradeGate legacy_upgrade(false);
    config.loadMQTTPrefs(&fs, &legacy_upgrade);
  }
  uint8_t tx() const { return config.prefs()->mqtt_tx_enabled; }
};

struct RoleCase {
  ObserverRole role;
  uint8_t default_tx;
};

class ObserverRoleDefaults : public ::testing::TestWithParam<RoleCase> {
protected:
  MemoryFileSystem fs;
};

}  // namespace

TEST_P(ObserverRoleDefaults, NoSavedSettings) {
  Observer observer(fs, GetParam().role);
  EXPECT_EQ(GetParam().default_tx, observer.tx());
}

TEST_P(ObserverRoleDefaults, SavedFileWithoutTxMode) {
  fs.put("/mqtt.json", "{version:1,mqtt:{rx_enabled:0}}");
  Observer observer(fs, GetParam().role);
  EXPECT_FALSE(observer.config.isHeld());
  EXPECT_EQ(0, observer.config.prefs()->mqtt_rx_enabled);
  EXPECT_EQ(GetParam().default_tx, observer.tx());
}

TEST_P(ObserverRoleDefaults, CorruptFileRunsRoleDefaultAndIsPreserved) {
  fs.put("/mqtt.json", "{version:1,mqtt:{");
  Observer observer(fs, GetParam().role);
  EXPECT_TRUE(observer.config.isHeld());
  EXPECT_EQ(GetParam().default_tx, observer.tx());
  EXPECT_EQ("{version:1,mqtt:{", *fs.files["/mqtt.json"]);
}

TEST_P(ObserverRoleDefaults, OutOfRangeTxModeIsRepairedAndPersisted) {
  fs.put("/mqtt.json", "{version:1,mqtt:{tx_enabled:7}}");
  Observer observer(fs, GetParam().role);
  EXPECT_FALSE(observer.config.isHeld());
  EXPECT_EQ(GetParam().default_tx, observer.tx());
  const std::string expected = "tx_enabled:" + std::to_string(GetParam().default_tx);
  EXPECT_NE(std::string::npos, fs.files["/mqtt.json"]->find(expected));
}

TEST_P(ObserverRoleDefaults, OutOfRangeRamValueIsNormalizedOnSave) {
  Observer observer(fs, GetParam().role);
  observer.config.prefs()->mqtt_tx_enabled = 9;
  ASSERT_TRUE(observer.config.saveMQTTPrefs(&fs));
  EXPECT_EQ(GetParam().default_tx, observer.tx());
}

TEST_P(ObserverRoleDefaults, SavedTxModeAlwaysWins) {
  for (uint8_t saved : {kTxOff, kTxAll, kTxAdvert}) {
    MemoryFileSystem saved_fs;
    {
      Observer writer(saved_fs, GetParam().role);
      writer.config.prefs()->mqtt_tx_enabled = saved;
      ASSERT_TRUE(writer.config.saveMQTTPrefs(&saved_fs));
    }
    // Includes reflashing between roles, which keeps /mqtt.json.
    for (ObserverRole role : {ObserverRole::Infrastructure, ObserverRole::Companion}) {
      Observer reader(saved_fs, role);
      EXPECT_FALSE(reader.config.isHeld());
      EXPECT_EQ(saved, reader.tx());
    }
  }
}

INSTANTIATE_TEST_SUITE_P(Roles, ObserverRoleDefaults,
                         ::testing::Values(RoleCase{ObserverRole::Infrastructure, kTxAdvert},
                                           RoleCase{ObserverRole::Companion, kTxAll}),
                         [](const ::testing::TestParamInfo<RoleCase>& info) {
                           return info.param.role == ObserverRole::Companion ? "Companion"
                                                                            : "Infrastructure";
                         });

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
