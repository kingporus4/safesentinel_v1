#include "evidence/ring_buffer.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace {

using sentinel::evidence::BufferedFrame;
using sentinel::evidence::EvidenceRingBuffer;
using sentinel::evidence::evidence_ring_capacity;

BufferedFrame make_frame(std::uint64_t seq) {
  BufferedFrame frame;
  frame.jpeg = "jpeg-" + std::to_string(seq);
  frame.capture_wall_ms = 1767225600000 + static_cast<std::int64_t>(seq) * 200;
  frame.frame_seq = seq;
  return frame;
}

}  // namespace

TEST(RingBufferTest, CapacityFollowsSection810Formula) {
  // ceil(pre_seconds * evidence_fps) + 1
  EXPECT_EQ(evidence_ring_capacity(5.0, 5.0), 26U);
  EXPECT_EQ(evidence_ring_capacity(5.0, 4.0), 21U);
  EXPECT_EQ(evidence_ring_capacity(0.5, 5.0), 4U);  // ceil(2.5) + 1
  EXPECT_EQ(evidence_ring_capacity(1.0, 3.0), 4U);
  EXPECT_EQ(evidence_ring_capacity(1.1, 1.0), 3U);  // ceil(1.1) + 1
  EXPECT_EQ(evidence_ring_capacity(10.0, 5.0), 51U);
}

TEST(RingBufferTest, CapacityIsAtLeastOneForInvalidOrZeroInputs) {
  EXPECT_EQ(evidence_ring_capacity(0.0, 5.0), 1U);
  EXPECT_EQ(evidence_ring_capacity(5.0, 0.0), 1U);
  EXPECT_EQ(evidence_ring_capacity(-3.0, 5.0), 1U);
  EXPECT_EQ(evidence_ring_capacity(5.0, -1.0), 1U);
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();
  EXPECT_EQ(evidence_ring_capacity(nan, 5.0), 1U);
  EXPECT_EQ(evidence_ring_capacity(5.0, nan), 1U);
  EXPECT_EQ(evidence_ring_capacity(inf, 5.0), 1U);
  EXPECT_EQ(evidence_ring_capacity(5.0, inf), 1U);
}

TEST(RingBufferTest, CapacityIsClampedForAbsurdSizes) {
  EXPECT_EQ(evidence_ring_capacity(1.0e9, 1000.0), 100000U);
}

TEST(RingBufferTest, PushEvictsOldestFrameWhenFull) {
  EvidenceRingBuffer ring(3);
  for (std::uint64_t seq = 1; seq <= 5; ++seq) {
    ring.push(make_frame(seq));
  }
  EXPECT_EQ(ring.size(), 3U);
  EXPECT_EQ(ring.capacity(), 3U);

  const std::vector<BufferedFrame> frames = ring.snapshot();
  ASSERT_EQ(frames.size(), 3U);
  EXPECT_EQ(frames[0].frame_seq, 3U);
  EXPECT_EQ(frames[1].frame_seq, 4U);
  EXPECT_EQ(frames[2].frame_seq, 5U);
  EXPECT_EQ(frames[0].jpeg, "jpeg-3");
  EXPECT_EQ(frames[2].capture_wall_ms, 1767225601000);
  EXPECT_EQ(ring.byte_size(), std::string("jpeg-3").size() + std::string("jpeg-4").size() +
                                  std::string("jpeg-5").size());
  EXPECT_EQ(EvidenceRingBuffer(1).byte_size(), 0U);
}

TEST(RingBufferTest, ConstructorClampsCapacityToOne) {
  EvidenceRingBuffer ring(0);
  EXPECT_EQ(ring.capacity(), 1U);
  ring.push(make_frame(1));
  ring.push(make_frame(2));
  ASSERT_EQ(ring.size(), 1U);
  EXPECT_EQ(ring.snapshot()[0].frame_seq, 2U);
}

TEST(RingBufferTest, KeepsAllFramesUntilCapacityIsReached) {
  EvidenceRingBuffer ring(2);
  ring.push(make_frame(1));
  ring.push(make_frame(2));
  ASSERT_EQ(ring.size(), 2U);
  auto frames = ring.snapshot();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(frames[0].frame_seq, 1U);
  EXPECT_EQ(frames[1].frame_seq, 2U);

  ring.push(make_frame(3));
  frames = ring.snapshot();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(frames[0].frame_seq, 2U);
  EXPECT_EQ(frames[1].frame_seq, 3U);
}

TEST(RingBufferTest, SnapshotReturnsAnIndependentCopy) {
  EvidenceRingBuffer ring(4);
  ring.push(make_frame(1));
  ring.push(make_frame(2));

  std::vector<BufferedFrame> copy = ring.snapshot();
  copy[0].jpeg = "mutated";
  copy.pop_back();

  const std::vector<BufferedFrame> again = ring.snapshot();
  ASSERT_EQ(again.size(), 2U);
  EXPECT_EQ(again[0].jpeg, "jpeg-1");
  EXPECT_EQ(again[1].jpeg, "jpeg-2");
}

TEST(RingBufferTest, LatestTracksNewestFrameAndClearEmptiesBuffer) {
  EvidenceRingBuffer ring(4);
  EXPECT_EQ(ring.latest(), nullptr);
  EXPECT_TRUE(ring.snapshot().empty());

  ring.push(make_frame(10));
  ring.push(make_frame(11));
  const BufferedFrame* latest = ring.latest();
  ASSERT_NE(latest, nullptr);
  EXPECT_EQ(latest->frame_seq, 11U);
  EXPECT_EQ(latest->jpeg, "jpeg-11");

  ring.clear();
  EXPECT_EQ(ring.size(), 0U);
  EXPECT_EQ(ring.latest(), nullptr);
  EXPECT_TRUE(ring.snapshot().empty());
}
