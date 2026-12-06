#include <gtest/gtest.h>

#include <vector>

#include "helpers/NtpClockSync.h"

namespace {

using NtpClockSync::Source;
using NtpSyncPolicy::ProbeOutcome;

constexpr uint32_t kFloor = 1767225600;
constexpr uint32_t kEpoch = kFloor + 1000;
constexpr const char* kServers[] = {"primary", "fallback"};

enum class Call { Probe, Pause, ReadSystem, ReadRtc, Report, WriteSystem, WriteRtc };

struct FakeClock {
  enum class Mode { Separate, Aliased, NoRtc };

  Mode mode;
  unsigned long system;
  uint32_t rtc;
  unsigned long system_written = 0;
  uint32_t rtc_written = 0;
  std::vector<Call> calls;

  bool hasRtc() const { return mode != Mode::NoRtc; }

  unsigned long systemNow() {
    calls.push_back(Call::ReadSystem);
    return system;
  }

  uint32_t rtcNow() {
    calls.push_back(Call::ReadRtc);
    return mode == Mode::Aliased ? (uint32_t)system : rtc;
  }

  void setSystem(unsigned long epoch) {
    calls.push_back(Call::WriteSystem);
    system_written = system = epoch;
  }

  void setRtc(uint32_t epoch) {
    calls.push_back(Call::WriteRtc);
    rtc_written = epoch;
    if (mode == Mode::Aliased) system = epoch;
    else rtc = epoch;
  }
};

using Mode = FakeClock::Mode;

NtpClockSync::Result sync(FakeClock& clock, bool& validated_once, int answering_server,
                          bool primary_only = false, bool allow_step_back = false,
                          int attempts = 1) {
  return NtpClockSync::sync(
      kServers, primary_only ? 1 : 2, attempts, primary_only, allow_step_back, kFloor,
      [&](const char* server, uint32_t* epoch) {
        clock.calls.push_back(Call::Probe);
        if (answering_server < 0 || server != kServers[answering_server]) {
          return ProbeOutcome::Rejected;
        }
        *epoch = kEpoch;
        return ProbeOutcome::Accepted;
      },
      [&](const char*, int, int) { clock.calls.push_back(Call::Pause); },
      clock, validated_once,
      [&](const NtpClockSync::Result&) { clock.calls.push_back(Call::Report); });
}

}  // namespace

TEST(NtpClockSync, FirstReplyStepsBothClocksAfterReadingTheRtc) {
  FakeClock clock{Mode::Separate, kEpoch, kEpoch + 1000};
  bool validated_once = false;

  const auto result = sync(clock, validated_once, 0);

  ASSERT_TRUE(result.ok);
  EXPECT_EQ(Source::Server, result.source);
  EXPECT_EQ(0, result.server_index);
  EXPECT_EQ(kEpoch + 1000, result.current);
  EXPECT_EQ(kEpoch, result.proposed);
  EXPECT_EQ(kEpoch, result.applied);
  EXPECT_FALSE(result.clamped);
  EXPECT_TRUE(validated_once);
  EXPECT_EQ(kEpoch, clock.system_written);
  EXPECT_EQ(kEpoch, clock.rtc_written);
  EXPECT_EQ((std::vector<Call>{Call::Probe, Call::ReadRtc, Call::Report,
                              Call::WriteSystem, Call::WriteRtc}), clock.calls);
}

TEST(NtpClockSync, FirstReplyAlsoStepsTheFullModerateOffset) {
  FakeClock clock{Mode::Separate, kEpoch, kEpoch + 30};
  bool validated_once = false;

  const auto result = sync(clock, validated_once, 0);

  ASSERT_TRUE(result.ok);
  EXPECT_FALSE(result.clamped);
  EXPECT_EQ(kEpoch, result.applied);
  EXPECT_TRUE(validated_once);
}

TEST(NtpClockSync, RoutineRepliesApplyTheStepPolicyAfterValidation) {
  struct TestCase {
    uint32_t offset;
    uint32_t applied;
    bool clamped;
  };
  for (const TestCase test : {TestCase{30, kEpoch + 25, true},
                              TestCase{120, kEpoch, false},
                              TestCase{3, kEpoch, false}}) {
    SCOPED_TRACE(test.offset);
    FakeClock clock{Mode::Separate, kEpoch, kEpoch + test.offset};
    bool validated_once = true;

    const auto result = sync(clock, validated_once, 0);

    ASSERT_TRUE(result.ok);
    EXPECT_EQ(kEpoch + test.offset, result.current);
    EXPECT_EQ(kEpoch, result.proposed);
    EXPECT_EQ(test.clamped, result.clamped);
    EXPECT_EQ(test.applied, result.applied);
    EXPECT_EQ(test.applied, clock.system_written);
    EXPECT_EQ(test.applied, clock.rtc_written);
    EXPECT_TRUE(validated_once);
  }
}

TEST(NtpClockSync, ForcedReplyAppliesTheFullModerateOffset) {
  FakeClock clock{Mode::Separate, kEpoch, kEpoch + 30};
  bool validated_once = true;

  const auto result = sync(clock, validated_once, 0, true, true);

  ASSERT_TRUE(result.ok);
  EXPECT_FALSE(result.clamped);
  EXPECT_EQ(kEpoch, result.applied);
  EXPECT_EQ(kEpoch, clock.system_written);
  EXPECT_EQ(kEpoch, clock.rtc_written);
}

TEST(NtpClockSync, RtcFallbackDoesNotValidate) {
  FakeClock clock{Mode::Separate, kFloor - 1, kEpoch};
  bool validated_once = false;

  const auto result = sync(clock, validated_once, -1);

  ASSERT_TRUE(result.ok);
  EXPECT_EQ(Source::Rtc, result.source);
  EXPECT_EQ(-1, result.server_index);
  EXPECT_FALSE(result.clamped);
  EXPECT_EQ(kEpoch, result.applied);
  EXPECT_EQ(kEpoch, clock.system_written);
  EXPECT_EQ(kEpoch, clock.rtc_written);
  EXPECT_FALSE(validated_once);
  EXPECT_EQ((std::vector<Call>{Call::Probe, Call::Probe, Call::ReadSystem, Call::ReadRtc,
                              Call::Report, Call::WriteSystem, Call::WriteRtc}), clock.calls);
}

TEST(NtpClockSync, SystemFallbackTakesPrecedenceAndBypassesTheStepPolicy) {
  FakeClock clock{Mode::Separate, kEpoch, kEpoch + 30};
  bool validated_once = true;

  const auto result = sync(clock, validated_once, -1);

  ASSERT_TRUE(result.ok);
  EXPECT_EQ(Source::System, result.source);
  EXPECT_FALSE(result.clamped);
  EXPECT_EQ(kEpoch, result.applied);
  EXPECT_EQ(kEpoch, clock.system_written);
  EXPECT_EQ(kEpoch, clock.rtc_written);
  EXPECT_TRUE(validated_once);
}

TEST(NtpClockSync, ImplausibleClocksLeaveTheAttemptUnsuccessful) {
  FakeClock clock{Mode::Separate, kFloor - 1, kFloor - 1};
  bool validated_once = false;

  const auto result = sync(clock, validated_once, -1);

  EXPECT_FALSE(result.ok);
  EXPECT_EQ(Source::None, result.source);
  EXPECT_EQ(-1, result.server_index);
  EXPECT_EQ(0u, result.applied);
  EXPECT_FALSE(validated_once);
  EXPECT_EQ((std::vector<Call>{Call::Probe, Call::Probe, Call::ReadSystem,
                              Call::ReadRtc}), clock.calls);
}

TEST(NtpClockSync, PrimaryOnlyRequiresAReplyEvenWithPlausibleClocks) {
  FakeClock clock{Mode::Separate, kEpoch, kEpoch};
  bool validated_once = false;

  const auto result = sync(clock, validated_once, 1, true);

  EXPECT_FALSE(result.ok);
  EXPECT_EQ(Source::None, result.source);
  EXPECT_FALSE(validated_once);
  EXPECT_EQ((std::vector<Call>{Call::Probe, Call::ReadSystem, Call::ReadRtc}), clock.calls);
}

TEST(NtpClockSync, AliasedRtcUsesTheValueBeforeTheLibcWrite) {
  FakeClock clock{Mode::Aliased, kEpoch + 30, 0};
  bool validated_once = true;

  const auto result = sync(clock, validated_once, 0);

  ASSERT_TRUE(result.ok);
  EXPECT_EQ(kEpoch + 30, result.current);
  EXPECT_TRUE(result.clamped);
  EXPECT_EQ(kEpoch + 25, result.applied);
  EXPECT_EQ(kEpoch + 25, clock.system_written);
  EXPECT_EQ(kEpoch + 25, clock.rtc_written);
  EXPECT_EQ((std::vector<Call>{Call::Probe, Call::ReadRtc, Call::Report,
                              Call::WriteSystem, Call::WriteRtc}), clock.calls);
}

TEST(NtpClockSync, AbsentRtcUsesAndWritesOnlyTheSystemClock) {
  FakeClock clock{Mode::NoRtc, kEpoch + 30, 0};
  bool validated_once = true;

  const auto result = sync(clock, validated_once, 0);

  ASSERT_TRUE(result.ok);
  EXPECT_EQ(kEpoch + 30, result.current);
  EXPECT_TRUE(result.clamped);
  EXPECT_EQ(kEpoch + 25, result.applied);
  EXPECT_EQ(kEpoch + 25, clock.system_written);
  EXPECT_EQ((std::vector<Call>{Call::Probe, Call::ReadSystem, Call::Report,
                              Call::WriteSystem}), clock.calls);
}

TEST(NtpClockSync, RetriesBeforeUsingTheReplyFromTheNextServer) {
  FakeClock clock{Mode::Separate, kFloor - 1, kFloor - 1};
  bool validated_once = false;

  const auto result = sync(clock, validated_once, 1, false, false, 2);

  ASSERT_TRUE(result.ok);
  EXPECT_EQ(Source::Server, result.source);
  EXPECT_EQ(1, result.server_index);
  EXPECT_EQ(kEpoch, result.applied);
  EXPECT_TRUE(validated_once);
  EXPECT_EQ((std::vector<Call>{Call::Probe, Call::Pause, Call::Probe, Call::Probe,
                              Call::ReadRtc, Call::Report, Call::WriteSystem,
                              Call::WriteRtc}), clock.calls);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
