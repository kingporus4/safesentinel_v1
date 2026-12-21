#include "core/bounded_queue.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <stdexcept>
#include <thread>
#include <vector>

using sentinel::core::BoundedQueue;
using sentinel::core::OverflowPolicy;

TEST(BoundedQueueTest, RejectsZeroCapacity) {
  EXPECT_THROW(BoundedQueue<int>(0), std::invalid_argument);
}

TEST(BoundedQueueTest, PreservesFifoOrder) {
  BoundedQueue<int> queue(4);
  EXPECT_EQ(queue.capacity(), 4U);
  EXPECT_TRUE(queue.empty());
  EXPECT_TRUE(queue.push(1));
  EXPECT_TRUE(queue.push(2));
  EXPECT_TRUE(queue.push(3));
  EXPECT_EQ(queue.size(), 3U);
  ASSERT_TRUE(queue.try_pop().has_value());
  EXPECT_EQ(queue.try_pop().value(), 2);
  EXPECT_EQ(queue.try_pop().value(), 3);
  EXPECT_FALSE(queue.try_pop().has_value());
  EXPECT_TRUE(queue.empty());
  EXPECT_EQ(queue.pushed_total(), 3U);
  EXPECT_EQ(queue.popped_total(), 3U);
  EXPECT_EQ(queue.dropped_total(), 0U);
}

TEST(BoundedQueueTest, DropOldestEvictsFront) {
  BoundedQueue<int> queue(2);
  EXPECT_TRUE(queue.push(1, OverflowPolicy::drop_oldest));
  EXPECT_TRUE(queue.push(2, OverflowPolicy::drop_oldest));
  EXPECT_TRUE(queue.push(3, OverflowPolicy::drop_oldest));
  EXPECT_EQ(queue.size(), 2U);
  EXPECT_EQ(queue.dropped_total(), 1U);
  EXPECT_EQ(queue.try_pop().value(), 2);
  EXPECT_EQ(queue.try_pop().value(), 3);
}

TEST(BoundedQueueTest, RejectNewestKeepsExistingItems) {
  BoundedQueue<int> queue(2);
  EXPECT_TRUE(queue.push(1, OverflowPolicy::reject_newest));
  EXPECT_TRUE(queue.push(2, OverflowPolicy::reject_newest));
  EXPECT_FALSE(queue.push(3, OverflowPolicy::reject_newest));
  EXPECT_EQ(queue.size(), 2U);
  EXPECT_EQ(queue.dropped_total(), 1U);
  EXPECT_EQ(queue.pushed_total(), 2U);
  EXPECT_EQ(queue.try_pop().value(), 1);
  EXPECT_EQ(queue.try_pop().value(), 2);
  EXPECT_TRUE(queue.push(4, OverflowPolicy::reject_newest));
}

TEST(BoundedQueueTest, CloseDrainsPendingItemsAndRejectsPush) {
  BoundedQueue<int> queue(4);
  EXPECT_TRUE(queue.push(10));
  EXPECT_TRUE(queue.push(20));
  queue.close();
  EXPECT_TRUE(queue.closed());
  EXPECT_FALSE(queue.push(30));
  EXPECT_EQ(queue.dropped_total(), 1U);
  EXPECT_EQ(queue.pop_wait(50).value(), 10);
  EXPECT_EQ(queue.pop_wait(50).value(), 20);
  EXPECT_FALSE(queue.pop_wait(50).has_value());
}

TEST(BoundedQueueTest, PopWaitTimesOutOnEmptyQueue) {
  BoundedQueue<int> queue(1);
  EXPECT_FALSE(queue.pop_wait(10).has_value());
  EXPECT_TRUE(queue.push(7));
  EXPECT_EQ(queue.pop_wait(10).value(), 7);
}

TEST(BoundedQueueTest, ClearRemovesItemsAndKeepsUsable) {
  BoundedQueue<int> queue(3);
  EXPECT_TRUE(queue.push(1));
  EXPECT_TRUE(queue.push(2));
  queue.clear();
  EXPECT_TRUE(queue.empty());
  EXPECT_TRUE(queue.push(3));
  EXPECT_EQ(queue.try_pop().value(), 3);
}

TEST(BoundedQueueTest, ConcurrentProducersAndConsumersPreserveAccounting) {
  constexpr int kProducers = 4;
  constexpr int kPerProducer = 5000;
  constexpr int kTotal = kProducers * kPerProducer;
  BoundedQueue<int> queue(64);
  std::atomic<int> received{0};
  std::atomic<bool> producers_done{false};

  std::vector<std::thread> consumers;
  for (int c = 0; c < 3; ++c) {
    consumers.emplace_back([&] {
      while (true) {
        if (auto item = queue.try_pop()) {
          received.fetch_add(1);
          continue;
        }
        if (producers_done.load()) {
          if (auto last = queue.try_pop()) {
            received.fetch_add(1);
            continue;
          }
          break;
        }
        std::this_thread::yield();
      }
    });
  }

  std::vector<std::thread> producers;
  for (int p = 0; p < kProducers; ++p) {
    producers.emplace_back([&queue, p] {
      for (int i = 0; i < kPerProducer; ++i) {
        queue.push(p * kPerProducer + i, OverflowPolicy::drop_oldest);
      }
    });
  }
  for (auto& producer : producers) {
    producer.join();
  }
  producers_done.store(true);
  for (auto& consumer : consumers) {
    consumer.join();
  }

  EXPECT_EQ(queue.pushed_total(), static_cast<std::uint64_t>(kTotal));
  EXPECT_EQ(queue.popped_total(), static_cast<std::uint64_t>(received.load()));
  EXPECT_EQ(queue.popped_total() + queue.dropped_total() + queue.size(), queue.pushed_total());
  EXPECT_EQ(queue.dropped_total(), queue.pushed_total() - queue.popped_total() - queue.size());
  EXPECT_FALSE(queue.closed());
}
