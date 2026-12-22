#include <gtest/gtest.h>
#include <fstream>
#include <utime.h>
#include "../../examples/companion_radio/ESP32AdvertCache.h"

class AdvertCache : public ::testing::Test {
protected:
  char dir[48] = ".pio/adverts-XXXXXX";
  ESP32AdvertCache cache{dir};
  static constexpr size_t small = 113201;  // SPIFFS.totalBytes() on min_spiffs

  void SetUp() override { ASSERT_NE(nullptr, mkdtemp(dir)); }

  void TearDown() override {
    DIR* root = opendir(dir);
    if (!root) return;
    while (auto entry = readdir(root)) {
      if (entry->d_name[0] != '.') unlink(path(entry->d_name).c_str());
    }
    closedir(root);
    EXPECT_EQ(0, rmdir(dir));
  }

  std::string key(unsigned i) {
    char name[17];
    snprintf(name, sizeof(name), "%016X", i);
    return name;
  }

  std::string path(const std::string& name) { return std::string(dir) + "/" + name; }
  bool exists(unsigned i) { return access(path(key(i)).c_str(), F_OK) == 0; }

  void writeBlob(unsigned i, time_t t) {
    auto file = path(key(i));
    ASSERT_TRUE(std::ofstream(file) << "advert");
    utimbuf times{t, t};
    ASSERT_EQ(0, utime(file.c_str(), &times));
  }
};

TEST_F(AdvertCache, PrunesLegacyFilesByTimestampAndSurvivesRestart) {
  for (unsigned i = 0; i < 160; ++i) writeBlob(i, 200 - i);
  for (const char* name : {"notes", "0123456789ABCDEZ", "0123456789ABCDEF.bak"})
    std::ofstream(path(name)) << "keep";
  ASSERT_TRUE(cache.begin(small));
  ASSERT_TRUE(cache.begin(small));
  for (unsigned i = 0; i < 160; ++i) EXPECT_EQ(i < 20, exists(i));
  for (const char* name : {"notes", "0123456789ABCDEZ", "0123456789ABCDEF.bak"})
    EXPECT_EQ(0, access(path(name).c_str(), F_OK));
}

TEST_F(AdvertCache, RefreshDoesNotEvictAndInsertEvictsOneBatch) {
  ASSERT_TRUE(cache.begin(small));
  for (unsigned i = 0; i < 20; ++i) {
    ASSERT_TRUE(cache.reserve(key(i).c_str()));
    writeBlob(i, i + 1);
  }
  ASSERT_TRUE(cache.reserve(key(0).c_str()));
  writeBlob(0, 100);
  ASSERT_TRUE(cache.reserve(key(20).c_str()));
  writeBlob(20, 101);
  EXPECT_TRUE(exists(0));
  EXPECT_FALSE(exists(1));
  EXPECT_FALSE(exists(2));
  // The second freed slot absorbs the next insertion without another scan.
  ASSERT_TRUE(cache.reserve(key(21).c_str()));
  writeBlob(21, 102);
  for (unsigned i = 0; i < 22; ++i) EXPECT_EQ(i != 1 && i != 2, exists(i));
}

TEST_F(AdvertCache, FullCacheEvictsOldestBatchPerScan) {
  for (unsigned i = 0; i < 350; ++i) writeBlob(i, i + 1);
  ASSERT_TRUE(cache.begin(1024 * 1024));
  for (unsigned i = 350; i < 372; ++i) {
    ASSERT_TRUE(cache.reserve(key(i).c_str()));
    writeBlob(i, i + 1);
    EXPECT_FALSE(exists(21));
    EXPECT_TRUE(exists(22));
  }
  ASSERT_TRUE(cache.reserve(key(372).c_str()));
  EXPECT_FALSE(exists(43));
  EXPECT_TRUE(exists(44));
}

TEST_F(AdvertCache, LargerFilesystemsRetainMoreAdverts) {
  for (unsigned i = 0; i < 351; ++i) writeBlob(i, i + 1);
  ASSERT_TRUE(cache.begin(1024 * 1024));
  EXPECT_FALSE(exists(0));
  EXPECT_TRUE(exists(1));
  ASSERT_TRUE(cache.begin(345 * 1024));
  EXPECT_FALSE(exists(250));
  EXPECT_TRUE(exists(251));
  EXPECT_TRUE(exists(350));
}

TEST_F(AdvertCache, RefusesUnknownCapacityBadKeysAndUnreadableDirectory) {
  ASSERT_FALSE(cache.begin(0));
  EXPECT_FALSE(cache.reserve(key(0).c_str()));
  ASSERT_TRUE(cache.begin(small));
  EXPECT_FALSE(cache.reserve("../web_auth"));
  EXPECT_FALSE(cache.reserve("0123456789ABCDEZ"));
  ASSERT_EQ(0, rmdir(dir));
  EXPECT_FALSE(cache.begin(small));
  EXPECT_FALSE(cache.reserve(key(1).c_str()));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
