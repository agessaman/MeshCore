#include "helpers/FrameQueue.h"
#include <gtest/gtest.h>

TEST(FrameQueue, BoundsAndCopy) {
  FrameQueue<1> queue;
  uint8_t buf[MAX_FRAME_SIZE + 1] = {};
  EXPECT_FALSE(queue.push(nullptr, 1));
  EXPECT_FALSE(queue.push(buf, 0));
  EXPECT_FALSE(queue.push(buf, sizeof(buf)));
  EXPECT_EQ(queue.pop(buf), 0u);
  buf[MAX_FRAME_SIZE - 1] = 42;
  ASSERT_TRUE(queue.push(buf, MAX_FRAME_SIZE));
  buf[MAX_FRAME_SIZE - 1] = 0;
  EXPECT_TRUE(queue.full());
  EXPECT_FALSE(queue.push(buf, 1));
  EXPECT_EQ(queue.pop(buf), MAX_FRAME_SIZE);
  EXPECT_EQ(buf[MAX_FRAME_SIZE - 1], 42);
}

TEST(FrameQueue, WrapAndClear) {
  FrameQueue<2> queue;
  const uint8_t bytes[] = {1, 2, 3};
  ASSERT_TRUE(queue.push(bytes, 1));
  ASSERT_TRUE(queue.push(bytes + 1, 2));
  EXPECT_EQ(queue.pop(), 1u);
  ASSERT_TRUE(queue.push(bytes + 2, 1));
  EXPECT_EQ(queue.size(), 2u);
  uint8_t out[2];
  ASSERT_EQ(queue.pop(out), 2u);
  EXPECT_EQ(out[0], 2);
  EXPECT_EQ(out[1], 3);
  ASSERT_NE(queue.front(), nullptr);
  EXPECT_EQ(queue.front()->buf[0], 3);
  queue.clear();
  EXPECT_EQ(queue.front(), nullptr);
  EXPECT_TRUE(queue.push(bytes, 1));
  EXPECT_EQ(queue.pop(out), 1u);
  EXPECT_EQ(out[0], 1);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
