#include "rules/stationary_memory.hpp"

#include <gtest/gtest.h>

using sentinel::rules::StationaryMemory;

TEST(StationaryMemoryTest, SeedsAndAccumulatesAcrossFrames) {
  StationaryMemory memory(0.03F, 30.0);
  EXPECT_DOUBLE_EQ(memory.observe(0.5F, 0.5F, 2, 1, 0, true, 0.0, true), 0.0);
  EXPECT_DOUBLE_EQ(memory.observe(0.5F, 0.5F, 2, 1, 1000, true, 1.0, true), 1.0);
  EXPECT_DOUBLE_EQ(memory.observe(0.5F, 0.5F, 2, 1, 2500, true, 2.5, true), 2.5);
  EXPECT_EQ(memory.size(), 1U);

  // Seeding with existing within-track stationary time.
  StationaryMemory seeded(0.03F, 30.0);
  EXPECT_DOUBLE_EQ(seeded.observe(0.2F, 0.2F, 0, 5, 10000, true, 4.25, true), 4.25);
  EXPECT_DOUBLE_EQ(seeded.observe(0.2F, 0.2F, 0, 5, 11000, true, 5.25, true), 5.25);
}

TEST(StationaryMemoryTest, NonSlowObservationClearsEntry) {
  StationaryMemory memory;
  EXPECT_DOUBLE_EQ(memory.observe(0.5F, 0.5F, 2, 1, 0, true, 0.0, true), 0.0);
  EXPECT_DOUBLE_EQ(memory.observe(0.5F, 0.5F, 2, 1, 2000, true, 0.0, true), 2.0);
  EXPECT_DOUBLE_EQ(memory.observe(0.5F, 0.5F, 2, 1, 3000, false, 0.0, true), 0.0);
  EXPECT_EQ(memory.size(), 0U);
  // Starts over after the object moved.
  EXPECT_DOUBLE_EQ(memory.observe(0.5F, 0.5F, 2, 1, 4000, true, 0.0, true), 0.0);
}

TEST(StationaryMemoryTest, TrackBreakContinuationCanBeDisabled) {
  StationaryMemory continuing(0.03F, 30.0);
  EXPECT_DOUBLE_EQ(continuing.observe(0.5F, 0.5F, 2, 1, 0, true, 0.0, true), 0.0);
  EXPECT_DOUBLE_EQ(continuing.observe(0.5F, 0.5F, 2, 1, 3000, true, 3.0, true), 3.0);
  // New track id, same cell/class, gap 1000 ms: continuation adds the gap.
  EXPECT_DOUBLE_EQ(continuing.observe(0.505F, 0.497F, 2, 2, 4000, true, 0.0, true), 4.0);

  StationaryMemory restarting(0.03F, 30.0);
  EXPECT_DOUBLE_EQ(restarting.observe(0.5F, 0.5F, 2, 1, 0, true, 0.0, false), 0.0);
  EXPECT_DOUBLE_EQ(restarting.observe(0.5F, 0.5F, 2, 1, 3000, true, 3.0, false), 3.0);
  // Track break with continuation disabled restarts from the new track seed.
  EXPECT_DOUBLE_EQ(restarting.observe(0.5F, 0.5F, 2, 2, 4000, true, 0.25, false), 0.25);
  EXPECT_DOUBLE_EQ(restarting.observe(0.5F, 0.5F, 2, 2, 5000, true, 1.25, false), 1.25);
}

TEST(StationaryMemoryTest, KeysByCellAndClassAndExpiresStaleEntries) {
  StationaryMemory memory(0.1F, 5.0);
  EXPECT_DOUBLE_EQ(memory.observe(0.05F, 0.05F, 2, 1, 0, true, 0.0, true), 0.0);
  EXPECT_DOUBLE_EQ(memory.observe(0.05F, 0.05F, 2, 1, 1000, true, 0.0, true), 1.0);
  // Different class in the same cell is a separate entry.
  EXPECT_DOUBLE_EQ(memory.observe(0.05F, 0.05F, 0, 2, 1000, true, 0.0, true), 0.0);
  // Different cell is a separate entry.
  EXPECT_DOUBLE_EQ(memory.observe(0.25F, 0.05F, 2, 3, 1000, true, 0.0, true), 0.0);
  EXPECT_EQ(memory.size(), 3U);

  // Gap longer than max_gap_seconds restarts the accumulator.
  EXPECT_DOUBLE_EQ(memory.observe(0.05F, 0.05F, 2, 1, 10000, true, 0.5, true), 0.5);
  // Stale entries (last seen > 5 s ago) are cleaned up on the next observation.
  EXPECT_DOUBLE_EQ(memory.observe(0.25F, 0.05F, 2, 3, 20000, true, 1.0, true), 1.0);
  EXPECT_EQ(memory.size(), 1U);

  memory.clear();
  EXPECT_EQ(memory.size(), 0U);
}
