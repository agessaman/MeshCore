#include <gtest/gtest.h>

#include <algorithm>
#include <string>

#include "helpers/NtpDiagPolicy.h"

using namespace NtpDiagPolicy;

namespace {

constexpr uint32_t kRefreshMs = 30000;
constexpr NtpDiagResult kSnapshot[] = {
  {"pool.ntp.org", true, 1789000000, "ok"},
  {"time.google.com", false, 0, "DNS failed"},
};

}  // namespace

TEST(NtpDiagPolicy, FirstReadStartsProbeOneAndAsksToReadAgain) {
  const auto request = decideRequest(0, 0, false, 0, kRefreshMs, 0);
  EXPECT_EQ(0u, request.running);
  EXPECT_EQ(1u, request.requested);
  EXPECT_TRUE(request.started_probe);

  char note[64];
  char reply[100];
  formatProbeNote(note, sizeof(note), request, 0);
  for (bool verbose : {false, true}) {
    formatReply(reply, sizeof(reply), false, verbose, "", note, nullptr, 0);
    EXPECT_STREQ("> NTP diag: probe #1 started - read again in a few seconds", reply);
  }
}

TEST(NtpDiagPolicy, FreshSnapshotIsReusedUntilRefreshBoundary) {
  const auto request = decideRequest(0, 7, true, kRefreshMs - 1, kRefreshMs, 7);
  EXPECT_EQ(0u, request.running);
  EXPECT_EQ(7u, request.requested);
  EXPECT_FALSE(request.started_probe);

  char note[64] = "old note";
  formatProbeNote(note, sizeof(note), request, 0);
  EXPECT_STREQ("", note);
}

TEST(NtpDiagPolicy, StaleSnapshotStartsNextRequest) {
  const auto request = decideRequest(0, 7, true, kRefreshMs, kRefreshMs, 8);
  EXPECT_EQ(0u, request.running);
  EXPECT_EQ(9u, request.requested);
  EXPECT_TRUE(request.started_probe);
}

TEST(NtpDiagPolicy, PublishedRunningIdIsTreatedAsIdle) {
  const auto fresh = decideRequest(7, 7, true, 1000, kRefreshMs, 7);
  EXPECT_EQ(0u, fresh.running);
  EXPECT_FALSE(fresh.started_probe);

  const auto stale = decideRequest(7, 7, true, kRefreshMs, kRefreshMs, 7);
  EXPECT_EQ(0u, stale.running);
  EXPECT_EQ(8u, stale.requested);
  EXPECT_TRUE(stale.started_probe);
}

TEST(NtpDiagPolicy, RunningProbePreventsNewRequestAndReportsElapsedSeconds) {
  const auto request = decideRequest(8, 7, true, kRefreshMs, kRefreshMs, 8);
  EXPECT_EQ(8u, request.running);
  EXPECT_EQ(8u, request.requested);
  EXPECT_FALSE(request.started_probe);

  char note[64];
  formatProbeNote(note, sizeof(note), request, 3999);
  EXPECT_STREQ("probe #8 running (3s)", note);

  const auto first = decideRequest(1, 0, false, 0, kRefreshMs, 1);
  EXPECT_EQ(1u, first.running);
  EXPECT_EQ(1u, first.requested);
  EXPECT_FALSE(first.started_probe);
}

TEST(NtpDiagPolicy, RequestIdWrapSkipsZero) {
  const auto request = decideRequest(0, UINT32_MAX, true, kRefreshMs, kRefreshMs, UINT32_MAX);
  EXPECT_EQ(1u, request.requested);
  EXPECT_TRUE(request.started_probe);
}

TEST(NtpDiagPolicy, SnapshotAgeUsesWholeSecondsMinutesOrHours) {
  const struct {
    uint32_t secs;
    const char* label;
  } cases[] = {
    {59, "#7 59s ago"},
    {60, "#7 1m ago"},
    {3599, "#7 59m ago"},
    {3600, "#7 1h ago"},
  };
  for (const auto& test : cases) {
    char label[40];
    formatSnapshotLabel(label, sizeof(label), 7, test.secs * 1000 + 999);
    EXPECT_STREQ(test.label, label);
  }
}

TEST(NtpDiagPolicy, CompactReplyIncludesOneLinePerServerAndOptionalNote) {
  char reply[100];
  formatReply(reply, sizeof(reply), true, false, "#7 2s ago", "", kSnapshot, 2);
  EXPECT_STREQ("#7 2s ago\npool.ntp.org ok\ntime.google.com fail", reply);
  formatReply(reply, sizeof(reply), true, false, "#7 30s ago", "probe #8 started", kSnapshot, 2);
  EXPECT_STREQ("#7 30s ago (probe #8 started)\npool.ntp.org ok\ntime.google.com fail", reply);
}

TEST(NtpDiagPolicy, CompactReplyTruncatesAtLastWritableByte) {
  char reply[64];
  const std::string full = "#7 2s ago (probe #8 running (3s))\npool.ntp.org ok\ntime.google.com fail";
  for (size_t size : {1u, 4u, 10u, 35u, 55u}) {
    SCOPED_TRACE(size);
    std::fill_n(reply, sizeof(reply), '!');
    formatReply(reply, size, true, false, "#7 2s ago", "probe #8 running (3s)", kSnapshot, 2);
    EXPECT_EQ(full.substr(0, size - 1), std::string(reply, size - 1));
    EXPECT_EQ('\0', reply[size - 1]);
    EXPECT_EQ(std::string(sizeof(reply) - size, '!'), std::string(reply + size, sizeof(reply) - size));
  }
}

TEST(NtpDiagPolicy, VerboseReplySummarizesBothServers) {
  char reply[100];
  formatReply(reply, sizeof(reply), true, true, "#7 2s ago", "", kSnapshot, 2);
  EXPECT_STREQ("> NTP diag #7 2s ago: 1/2 OK (see console)", reply);
  formatReply(reply, sizeof(reply), true, true, "#7 30s ago", "probe #8 started", kSnapshot, 2);
  EXPECT_STREQ("> NTP diag #7 30s ago: 1/2 OK (probe #8 started) (see console)", reply);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
