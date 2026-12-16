#include <gtest/gtest.h>
#include "../../arch/esp32/AsyncElegantOTA/src/OtaUploadPolicy.h"

using OtaUploadPolicy::completionStatus;

TEST(OtaUpload, OnlyCommittedErrorFreeOwnerCanRestart) {
  EXPECT_EQ(200, completionStatus(true, true, true, false));
  EXPECT_EQ(500, completionStatus(true, true, false, false));
  EXPECT_EQ(500, completionStatus(true, true, false, true));
  EXPECT_EQ(500, completionStatus(true, true, true, true));
}

TEST(OtaUpload, OtherRequestsCannotClaimSuccess) {
  EXPECT_EQ(409, completionStatus(false, true, true, false));
  EXPECT_EQ(400, completionStatus(false, false, false, false));
}

namespace {
struct Upload {
  int owner = 1;
  bool committed = false;
  bool running = true;
  int restarts = 0;
  bool closed = false;
  int failures = 0;
  int disconnects = 0;

  bool busy() const { return OtaUploadPolicy::busy(owner != 0, running, restarts != 0); }
  void commit() {
    committed = true;
    running = false;
  }
  void armDeferredRestart(bool clientClosed) {
    EXPECT_TRUE(committed);
    ++restarts;
    closed = clientClosed;
  }
  void publishFailure() {
    EXPECT_NE(0, owner);
    ++failures;
  }
  void publishDisconnect() { ++disconnects; }
  void releaseUpload() {
    owner = 0;
    committed = running = false;
  }
  int post(int request) {
    int status = completionStatus(owner == request, busy(), committed, false);
    OtaUploadPolicy::Completion::post(*this, status);
    return status;
  }
  void disconnect(int request) {
    OtaUploadPolicy::Completion::disconnect(*this, owner == request, committed, running);
  }
};
}  // namespace

TEST(OtaUpload, DisconnectAfterCommitArmsOnceAndBlocksUploads) {
  Upload upload;
  upload.commit();
  upload.disconnect(1);
  EXPECT_EQ(1, upload.restarts);
  EXPECT_TRUE(upload.closed);
  EXPECT_EQ(0, upload.owner);
  EXPECT_TRUE(upload.busy());
  EXPECT_EQ(409, upload.post(1));
  EXPECT_EQ(409, upload.post(2));
  upload.disconnect(1);
  EXPECT_EQ(1, upload.restarts);
  EXPECT_EQ(0, upload.disconnects);
  EXPECT_EQ(0, upload.failures);
}

TEST(OtaUpload, SuccessfulPostWaitsForReplyAndArmsOnce) {
  Upload upload;
  upload.commit();
  EXPECT_EQ(200, upload.post(1));
  EXPECT_FALSE(upload.closed);
  EXPECT_EQ(1, upload.restarts);
  upload.disconnect(1);
  EXPECT_EQ(1, upload.restarts);
  EXPECT_EQ(409, upload.post(2));
  EXPECT_EQ(0, upload.failures);
}

TEST(OtaUpload, IncompletePostPublishesFailureBeforeReleaseAndAllowsRetry) {
  Upload upload;
  EXPECT_EQ(500, upload.post(1));
  EXPECT_EQ(1, upload.failures);
  EXPECT_EQ(0, upload.restarts);
  ASSERT_FALSE(upload.busy());
  upload.owner = 2;
  upload.running = true;
  upload.disconnect(1);
  EXPECT_EQ(2, upload.owner);
  upload.commit();
  EXPECT_EQ(200, upload.post(2));
  EXPECT_EQ(1, upload.restarts);
  EXPECT_EQ(1, upload.failures);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
