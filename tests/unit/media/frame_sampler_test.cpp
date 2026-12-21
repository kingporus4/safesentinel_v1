#include "media/frame_sampler.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <stdexcept>

#include "media/wire_format.hpp"

using sentinel::media::Frame;
using sentinel::media::FrameSampler;

namespace {

Frame make_frame(std::int64_t pts_ms) {
  Frame frame;
  frame.pts_ms = pts_ms;
  frame.recv_mono_ms = 1000;
  frame.width = 16;
  frame.height = 16;
  return frame;
}

}  // namespace

TEST(FrameSamplerTest, RejectsInvalidFps) {
  EXPECT_THROW(FrameSampler(-1.0, 5.0), std::invalid_argument);
  EXPECT_THROW(FrameSampler(3.0, -0.5), std::invalid_argument);
  EXPECT_THROW(FrameSampler(std::numeric_limits<double>::quiet_NaN(), 5.0),
               std::invalid_argument);
  EXPECT_THROW(FrameSampler(3.0, std::numeric_limits<double>::infinity()),
               std::invalid_argument);
}

TEST(FrameSamplerTest, EmitsFirstFrameForEnabledConsumers) {
  FrameSampler sampler(3.0, 5.0);
  const auto selection = sampler.select(make_frame(0));
  EXPECT_TRUE(selection.analysis);
  EXPECT_TRUE(selection.evidence);
  EXPECT_EQ(sampler.analysis_fps(), 3.0);
  EXPECT_EQ(sampler.evidence_fps(), 5.0);
}

TEST(FrameSamplerTest, SamplesHighFpsInputAtRequestedRates) {
  FrameSampler sampler(3.0, 5.0);
  int analysis = 0;
  int evidence = 0;
  for (int i = 0; i < 250; ++i) {
    const auto selection = sampler.select(make_frame(static_cast<std::int64_t>(i) * 40));
    analysis += selection.analysis ? 1 : 0;
    evidence += selection.evidence ? 1 : 0;
  }
  EXPECT_GE(analysis, 29);
  EXPECT_LE(analysis, 31);
  EXPECT_GE(evidence, 49);
  EXPECT_LE(evidence, 51);
}

TEST(FrameSamplerTest, SamplesLowFpsInputEvenly) {
  FrameSampler sampler(3.0, 0.0);
  int analysis = 0;
  for (int i = 0; i < 80; ++i) {
    const auto selection = sampler.select(make_frame(static_cast<std::int64_t>(i) * 125));
    analysis += selection.analysis ? 1 : 0;
    EXPECT_FALSE(selection.evidence);
  }
  EXPECT_GE(analysis, 29);
  EXPECT_LE(analysis, 31);
}

TEST(FrameSamplerTest, DisabledRatesNeverSelect) {
  FrameSampler sampler(0.0, 0.0);
  for (int i = 0; i < 10; ++i) {
    const auto selection = sampler.select(make_frame(static_cast<std::int64_t>(i) * 100));
    EXPECT_FALSE(selection.analysis);
    EXPECT_FALSE(selection.evidence);
  }
}

TEST(FrameSamplerTest, UsesReceiveMonotonicClockWhenPtsUnknown) {
  FrameSampler sampler(2.0, 0.0);
  int analysis = 0;
  for (int i = 0; i < 10; ++i) {
    Frame frame;
    frame.pts_ms = sentinel::media::wire::kUnknownPtsMs;
    frame.recv_mono_ms = static_cast<std::int64_t>(i) * 250;
    analysis += sampler.select(frame).analysis ? 1 : 0;
  }
  EXPECT_GE(analysis, 4);
  EXPECT_LE(analysis, 6);
}

TEST(FrameSamplerTest, HandlesBackwardTimestampsAndGaps) {
  FrameSampler sampler(1.0, 0.0);
  EXPECT_TRUE(sampler.select(make_frame(1000)).analysis);
  EXPECT_FALSE(sampler.select(make_frame(1100)).analysis);
  EXPECT_FALSE(sampler.select(make_frame(900)).analysis);
  EXPECT_FALSE(sampler.select(make_frame(1000)).analysis);
  EXPECT_FALSE(sampler.select(make_frame(1500)).analysis);
  EXPECT_FALSE(sampler.select(make_frame(1800)).analysis);
  EXPECT_FALSE(sampler.select(make_frame(1850)).analysis);
  EXPECT_TRUE(sampler.select(make_frame(2000)).analysis);

  EXPECT_TRUE(sampler.select(make_frame(10000)).analysis);
  EXPECT_FALSE(sampler.select(make_frame(10100)).analysis);
}

TEST(FrameSamplerTest, ResetRestartsAccumulators) {
  FrameSampler sampler(5.0, 0.0);
  EXPECT_TRUE(sampler.select(make_frame(100)).analysis);
  sampler.reset();
  const auto first = sampler.select(make_frame(100));
  EXPECT_TRUE(first.analysis);
}
