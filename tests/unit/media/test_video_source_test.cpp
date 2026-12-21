#include "media/test_video_source.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>

#include <opencv2/core.hpp>

using sentinel::media::Frame;
using sentinel::media::SourceState;
using sentinel::media::TestVideoOptions;
using sentinel::media::TestVideoSource;

namespace {

TestVideoOptions small_options() {
  TestVideoOptions options;
  options.width = 64;
  options.height = 48;
  options.fps = 10.0;
  return options;
}

}  // namespace

TEST(TestVideoSourceTest, ValidatesOptions) {
  auto bad = small_options();
  bad.width = 8;
  EXPECT_THROW(TestVideoSource{bad}, std::invalid_argument);

  bad = small_options();
  bad.fps = 0.0;
  EXPECT_THROW(TestVideoSource{bad}, std::invalid_argument);

  bad = small_options();
  bad.fps = std::numeric_limits<double>::quiet_NaN();
  EXPECT_THROW(TestVideoSource{bad}, std::invalid_argument);

  bad = small_options();
  bad.height = 5000;
  EXPECT_THROW(TestVideoSource{bad}, std::invalid_argument);
}

TEST(TestVideoSourceTest, ProducesDeterministicFramesAndTimestamps) {
  auto options = small_options();
  options.pts_origin_ms = 5000;
  TestVideoSource source(options);
  EXPECT_EQ(source.health().state, SourceState::stopped);
  ASSERT_TRUE(source.start());
  EXPECT_EQ(source.health().state, SourceState::streaming);

  Frame first;
  ASSERT_TRUE(source.read(first, 100));
  EXPECT_EQ(first.seq, 0u);
  EXPECT_EQ(first.pts_ms, 5000);
  EXPECT_EQ(first.width, 64);
  EXPECT_EQ(first.height, 48);
  EXPECT_EQ(first.bgr.rows, 48);
  EXPECT_EQ(first.bgr.cols, 64);
  EXPECT_EQ(first.bgr.type(), CV_8UC3);
  EXPECT_GT(first.recv_wall_ms, 0);
  EXPECT_GT(first.recv_mono_ms, 0);

  Frame second;
  ASSERT_TRUE(source.read(second, 100));
  EXPECT_EQ(second.seq, 1u);
  EXPECT_EQ(second.pts_ms, 5100);
  EXPECT_NE(cv::norm(first.bgr, second.bgr, cv::NORM_L1), 0.0);

  Frame third;
  ASSERT_TRUE(source.read(third, 100));
  EXPECT_EQ(third.pts_ms, 5200);

  TestVideoSource replay(options);
  ASSERT_TRUE(replay.start());
  Frame replay_first;
  ASSERT_TRUE(replay.read(replay_first, 100));
  EXPECT_EQ(cv::norm(first.bgr, replay_first.bgr, cv::NORM_L1), 0.0);

  const auto health = source.health();
  EXPECT_EQ(health.frames_decoded, 3u);
  EXPECT_EQ(health.decode_errors, 0u);
  EXPECT_EQ(health.reconnects, 0u);
  EXPECT_GT(health.last_frame_mono_ms, 0);
}

TEST(TestVideoSourceTest, StopsAfterConfiguredFrameBudget) {
  auto options = small_options();
  options.max_frames = 3;
  TestVideoSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(source.read(frame, 100));
  }
  EXPECT_FALSE(source.read(frame, 100));
  EXPECT_EQ(source.health().state, SourceState::stopped);
  EXPECT_EQ(source.health().frames_decoded, 3u);
}

TEST(TestVideoSourceTest, StopIsIdempotentAndPreventsReads) {
  TestVideoSource source(small_options());
  ASSERT_TRUE(source.start());
  Frame frame;
  ASSERT_TRUE(source.read(frame, 100));
  source.stop();
  source.stop();
  EXPECT_EQ(source.health().state, SourceState::stopped);
  EXPECT_FALSE(source.read(frame, 100));

  ASSERT_TRUE(source.start());
  Frame restarted;
  ASSERT_TRUE(source.read(restarted, 100));
  EXPECT_EQ(restarted.seq, 0u);
}

TEST(TestVideoSourceTest, PacesFramesWhenRequested) {
  auto options = small_options();
  options.fps = 2.0;
  options.pace_realtime = true;
  options.max_frames = 2;
  TestVideoSource source(options);
  ASSERT_TRUE(source.start());

  Frame first;
  ASSERT_TRUE(source.read(first, 100));
  Frame early;
  EXPECT_FALSE(source.read(early, 0));

  const auto started = std::chrono::steady_clock::now();
  Frame second;
  ASSERT_TRUE(source.read(second, 1500));
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - started)
                           .count();
  EXPECT_GE(elapsed, 300);
  EXPECT_LT(elapsed, 1500);
  EXPECT_EQ(second.seq, 1u);
}
