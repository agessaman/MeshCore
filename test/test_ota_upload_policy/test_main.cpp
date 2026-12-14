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

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
