#include <gtest/gtest.h>
#include <fstream>
#include <sys/stat.h>
#include "../../examples/companion_radio/CompanionWebPassword.h"
#include "../../examples/companion_radio/CompanionConsole.h"

using Load = CompanionWebPassword::Load;
class WebPassword : public ::testing::Test {
protected:
  char dir[64] = ".pio/companion-auth-XXXXXX";
  std::string path, temp, backup;

  void SetUp() override {
    ASSERT_TRUE(mkdtemp(dir));
    path = std::string(dir) + "/web_auth";
    temp = path + ".tmp";
    backup = path + ".bak";
  }
  void TearDown() override {
    for (const auto& file : {path, temp, backup}) remove(file.c_str());
    EXPECT_EQ(0, rmdir(dir));
  }
  CompanionWebPassword openStore() {
    return CompanionWebPassword(path.c_str(), temp.c_str(), backup.c_str());
  }
};

TEST_F(WebPassword, AnnounceOnlyNewGeneratedPasswordsUntilRecorded) {
  auto store = openStore();
  EXPECT_EQ(Load::Missing, store.load());
  ASSERT_TRUE(store.save("ABCDE2345678", true));
  EXPECT_EQ(Load::Ready, store.load());
  EXPECT_TRUE(store.announce());
  ASSERT_TRUE(store.save(store.value(), false));
  EXPECT_EQ(Load::Ready, store.load());
  EXPECT_STREQ("ABCDE2345678", store.value());
  EXPECT_FALSE(store.announce());
  std::string longest(64, 'x');
  ASSERT_TRUE(store.save(longest.c_str(), false));
  EXPECT_EQ(Load::Ready, store.load());
  EXPECT_STREQ(longest.c_str(), store.value());
  EXPECT_FALSE(store.announce());
  std::ofstream(path).put(0) << "ABCDE2345678";
  EXPECT_EQ(Load::Ready, store.load());
  EXPECT_FALSE(store.announce());
}

TEST_F(WebPassword, RecoversBackupAndFailsClosedOnCorruptOrUnreadableRecords) {
  auto store = openStore();
  std::ofstream(backup).put(1) << "previous";
  EXPECT_EQ(Load::Ready, store.load());
  EXPECT_STREQ("previous", store.value());
  EXPECT_EQ(0, access(path.c_str(), F_OK));
  for (const auto& bytes : {std::string("short"), std::string(66, 'x'), std::string(12, 0),
                            std::string(13, 3), std::string(12, 2)}) {
    std::ofstream(path) << bytes;
    EXPECT_EQ(Load::Error, store.load());
    EXPECT_STREQ("", store.value());
  }
  ASSERT_EQ(0, unlink(path.c_str()));
  ASSERT_EQ(0, mkdir(path.c_str(), 0700));
  EXPECT_EQ(Load::Error, store.load());
}

TEST_F(WebPassword, FailedWriteDisablesLoginAndKeepsLastRecord) {
  auto store = openStore();
  ASSERT_TRUE(store.save("generated123", true));
  ASSERT_EQ(0, mkdir(temp.c_str(), 0700));
  EXPECT_FALSE(store.save(store.value(), false));
  EXPECT_STREQ("", store.value());
  EXPECT_FALSE(store.announce());
  EXPECT_FALSE(store.save("new password", false));
  EXPECT_STREQ("", store.value());
  EXPECT_EQ(Load::Ready, store.load());
  EXPECT_STREQ("generated123", store.value());
  EXPECT_TRUE(store.announce());
}

TEST(WebRebuild, KeepsCredentialsThroughoutCleanup) {
  struct Files {
    std::vector<std::string> removed;
    std::vector<std::string> files = {"/prefs", "/web_auth", "/web_auth.bak", "/web_auth.tmp"};
    Files& open(const char*) { return *this; }
    bool isDirectory() { return true; }
    operator bool() { return true; }
    std::string getNextFileName() {
      if (files.empty()) return "";
      auto path = files.back();
      files.pop_back();
      return path;
    }
    bool remove(const char* path) {
      removed.push_back(path);
      return true;
    }
  } fs;
  EXPECT_TRUE(CompanionWebPassword::clearOtherFiles(fs));
  EXPECT_EQ((std::vector<std::string>{"/web_auth.tmp", "/prefs"}), fs.removed);
}

TEST(WebConsole, RejectsOverlongLinesAndEmbeddedNullsWithoutExecutingSuffix) {
  struct Console {
    std::string input;
    bool available() { return !input.empty(); }
    int read() {
      char c = input.front();
      input.erase(0, 1);
      return c;
    }
    void print(char) { FAIL() << "Unexpected echo"; }
  } port;
  using namespace CompanionConsole;
  bool invalid = false;
  char line[84] = {};
  std::string longest = "set web.password " + std::string(64, 'x');
  port.input = longest + "\r\n";
  EXPECT_EQ(Line::Ready, read(port, line, invalid, false));
  EXPECT_EQ(longest, line);
  line[0] = 0;
  port.input += std::string(84, ' ') + longest;
  EXPECT_EQ(Line::Pending, read(port, line, invalid, false));
  port.input = "erase\rget web.password\n";
  EXPECT_EQ(Line::Invalid, read(port, line, invalid, false));
  EXPECT_EQ(Line::Ready, read(port, line, invalid, false));
  EXPECT_STREQ("get web.password", line);
  line[0] = 0;
  port.input = longest + '\0' + "x\n";
  EXPECT_FALSE(validFrame(port.input.c_str(), port.input.size()));
  EXPECT_TRUE(validFrame(longest.c_str(), longest.size() + 1));
  EXPECT_EQ(Line::Invalid, read(port, line, invalid, false));
}
