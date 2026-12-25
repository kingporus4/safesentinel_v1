#include "media/process_ffmpeg_source.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

#include <opencv2/core.hpp>

#include "media/frame_source.hpp"

using sentinel::media::Frame;
using sentinel::media::ProcessFfmpegOptions;
using sentinel::media::ProcessFfmpegSource;
using sentinel::media::SourceHealth;
using sentinel::media::SourceState;

namespace {

ProcessFfmpegOptions fake_options(std::string scenario, int width = 64, int height = 48) {
  ProcessFfmpegOptions options;
  options.input = "fake://" + std::move(scenario);
  options.width = width;
  options.height = height;
  options.child_executable = SENTINEL_CHILD_TEST_HELPER;
  options.stall_timeout_ms = 2000;
  options.reconnect_backoff_ms = {20};
  options.failed_auth_retry_ms = 60000;
  options.graceful_stop_ms = 500;
  return options;
}

long long elapsed_ms(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - start)
      .count();
}

}  // namespace

TEST(ProcessFfmpegSourceTest, StreamsFramesAndStopsAtCleanEof) {
  auto options = fake_options("ok");
  options.reconnect_on_clean_exit = false;
  ProcessFfmpegSource source(options);
  EXPECT_EQ(source.health().state, SourceState::stopped);
  ASSERT_TRUE(source.start());
  EXPECT_EQ(source.health().state, SourceState::connecting);

  for (std::uint64_t i = 0; i < 4; ++i) {
    Frame frame;
    ASSERT_TRUE(source.read(frame, 2000)) << "frame " << i;
    EXPECT_EQ(frame.seq, i);
    EXPECT_EQ(frame.pts_ms, static_cast<std::int64_t>(i) * 100);
    EXPECT_EQ(frame.width, 64);
    EXPECT_EQ(frame.height, 48);
    EXPECT_EQ(frame.bgr.rows, 48);
    EXPECT_EQ(frame.bgr.cols, 64);
    EXPECT_EQ(frame.bgr.type(), CV_8UC3);
    EXPECT_TRUE(frame.bgr.isContinuous());
    const auto offset = static_cast<std::uint8_t>((i * 13 + 4) % 251);
    EXPECT_EQ(frame.bgr.data[0], offset);
    EXPECT_EQ(frame.bgr.data[1], static_cast<std::uint8_t>((1 + offset) % 251));
    EXPECT_EQ(frame.bgr.data[2], static_cast<std::uint8_t>((2 + offset) % 251));
    EXPECT_GT(frame.recv_wall_ms, 0);
    EXPECT_GT(frame.recv_mono_ms, 0);
    const SourceHealth health = source.health();
    EXPECT_EQ(health.state, SourceState::streaming);
    EXPECT_EQ(health.frames_decoded, i + 1);
    EXPECT_EQ(health.reconnects, 0u);
  }

  Frame extra;
  EXPECT_FALSE(source.read(extra, 2000));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::stopped);
  EXPECT_EQ(health.frames_decoded, 4u);
  EXPECT_EQ(health.reconnects, 0u);
}

TEST(ProcessFfmpegSourceTest, ReconnectsAfterChildCrash) {
  auto options = fake_options("crash");
  options.reconnect_on_clean_exit = true;
  options.reconnect_backoff_ms = {30};
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());

  Frame frame;
  ASSERT_TRUE(source.read(frame, 2000));
  EXPECT_EQ(frame.seq, 0u);
  EXPECT_EQ(frame.bgr.data[0], static_cast<std::uint8_t>(4));

  bool recovered = false;
  for (int attempt = 0; attempt < 10 && !recovered; ++attempt) {
    Frame next;
    if (source.read(next, 1000)) {
      recovered = true;
      EXPECT_GE(next.seq, 1u);
    }
  }
  EXPECT_TRUE(recovered);
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::streaming);
  EXPECT_GE(health.reconnects, 1u);
  EXPECT_GE(health.frames_decoded, 2u);
  source.stop();
  EXPECT_EQ(source.health().state, SourceState::stopped);
}

TEST(ProcessFfmpegSourceTest, MapsAuthFailureAndDoesNotRetryAggressively) {
  auto options = fake_options("auth");
  options.failed_auth_retry_ms = 60000;
  options.stall_timeout_ms = 500;
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  const auto started = std::chrono::steady_clock::now();
  Frame frame;
  EXPECT_FALSE(source.read(frame, 250));
  const long long elapsed = elapsed_ms(started);
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::failed_auth);
  EXPECT_EQ(health.reconnects, 1u);
  EXPECT_EQ(health.frames_decoded, 0u);
  EXPECT_NE(health.last_error.find("401"), std::string::npos);
  EXPECT_GE(elapsed, 200);
  EXPECT_LT(elapsed, 5000);
  source.stop();
  EXPECT_EQ(source.health().state, SourceState::stopped);
}

TEST(ProcessFfmpegSourceTest, MapsRawFfmpegAuthErrors) {
  auto options = fake_options("auth-raw");
  options.failed_auth_retry_ms = 60000;
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  EXPECT_FALSE(source.read(frame, 200));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::failed_auth);
  EXPECT_NE(health.last_error.find("403"), std::string::npos);
  source.stop();
}

TEST(ProcessFfmpegSourceTest, RedactsCredentialsFromChildErrors) {
  auto options = fake_options("auth-secret");
  options.failed_auth_retry_ms = 60000;
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  EXPECT_FALSE(source.read(frame, 200));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::failed_auth);
  EXPECT_EQ(health.last_error.find("hunter2"), std::string::npos) << health.last_error;
  EXPECT_NE(health.last_error.find("***REDACTED***"), std::string::npos) << health.last_error;
  source.stop();
}

TEST(ProcessFfmpegSourceTest, RetriesAuthFailureAfterSlowDelay) {
  auto options = fake_options("auth");
  options.failed_auth_retry_ms = 80;
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (std::chrono::steady_clock::now() < deadline && source.health().reconnects < 2u) {
    (void)source.read(frame, 60);
  }
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::failed_auth);
  EXPECT_GE(health.reconnects, 2u);
  source.stop();
}

TEST(ProcessFfmpegSourceTest, KillsStalledChildAndReconnects) {
  auto options = fake_options("stall");
  options.stall_timeout_ms = 120;
  options.reconnect_backoff_ms = {5000};
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  EXPECT_FALSE(source.read(frame, 400));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::reconnecting);
  EXPECT_EQ(health.reconnects, 1u);
  EXPECT_NE(health.last_error.find("stall"), std::string::npos);
  source.stop();
  EXPECT_EQ(source.health().state, SourceState::stopped);
}

TEST(ProcessFfmpegSourceTest, DetectsStallAfterStreaming) {
  auto options = fake_options("stall-after-one");
  options.stall_timeout_ms = 150;
  options.reconnect_backoff_ms = {5000};
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame first;
  ASSERT_TRUE(source.read(first, 2000));
  EXPECT_EQ(source.health().state, SourceState::streaming);

  Frame later;
  EXPECT_FALSE(source.read(later, 400));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::reconnecting);
  EXPECT_EQ(health.reconnects, 1u);
  EXPECT_EQ(health.frames_decoded, 1u);
  EXPECT_NE(health.last_error.find("stall"), std::string::npos);
  source.stop();
}

TEST(ProcessFfmpegSourceTest, CountsDecodeErrorsAndRecovers) {
  auto options = fake_options("decode-errors-then-ok");
  options.reconnect_on_clean_exit = false;
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  ASSERT_TRUE(source.read(frame, 2000));
  ASSERT_TRUE(source.read(frame, 2000));
  EXPECT_FALSE(source.read(frame, 2000));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::stopped);
  EXPECT_EQ(health.frames_decoded, 2u);
  EXPECT_EQ(health.decode_errors, 10u);
  EXPECT_EQ(health.reconnects, 0u);
}

TEST(ProcessFfmpegSourceTest, ReconnectsAfterTooManyConsecutiveDecodeErrors) {
  auto options = fake_options("decode-errors");
  options.max_consecutive_decode_errors = 50;
  options.reconnect_backoff_ms = {5000};
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  EXPECT_FALSE(source.read(frame, 400));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::reconnecting);
  EXPECT_EQ(health.reconnects, 1u);
  EXPECT_GE(health.decode_errors, 50u);
  EXPECT_NE(health.last_error.find("corrupt frames"), std::string::npos) << health.last_error;
  source.stop();
}

TEST(ProcessFfmpegSourceTest, RejectsInvalidFrameHeaderAndReconnects) {
  auto options = fake_options("bad-header");
  options.reconnect_backoff_ms = {5000};
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  EXPECT_FALSE(source.read(frame, 300));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::reconnecting);
  EXPECT_EQ(health.reconnects, 1u);
  EXPECT_NE(health.last_error.find("invalid frame header"), std::string::npos);
  source.stop();
}

TEST(ProcessFfmpegSourceTest, RejectsOversizeFrameHeader) {
  auto options = fake_options("oversize-header");
  options.reconnect_backoff_ms = {5000};
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  EXPECT_FALSE(source.read(frame, 300));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::reconnecting);
  EXPECT_EQ(health.reconnects, 1u);
  EXPECT_NE(health.last_error.find("frame dimensions exceed protocol limit"), std::string::npos)
      << health.last_error;
  source.stop();
}

TEST(ProcessFfmpegSourceTest, StalledPartialHeaderTimesOut) {
  auto options = fake_options("truncated-header");
  options.stall_timeout_ms = 150;
  options.reconnect_backoff_ms = {5000};
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  EXPECT_FALSE(source.read(frame, 400));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::reconnecting);
  EXPECT_EQ(health.reconnects, 1u);
  EXPECT_NE(health.last_error.find("stall"), std::string::npos);
  source.stop();
}

TEST(ProcessFfmpegSourceTest, CleanChildExitReconnectsWhenConfigured) {
  auto options = fake_options("ok");
  options.reconnect_on_clean_exit = true;
  options.reconnect_backoff_ms = {5000};
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(source.read(frame, 2000));
  }
  EXPECT_FALSE(source.read(frame, 300));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::reconnecting);
  EXPECT_EQ(health.reconnects, 1u);
  EXPECT_NE(health.last_error.find("exited with code 0"), std::string::npos)
      << health.last_error;
  source.stop();
}

TEST(ProcessFfmpegSourceTest, UsesChildStderrAsLastError) {
  auto options = fake_options("crash-stderr");
  options.reconnect_backoff_ms = {5000};
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  EXPECT_FALSE(source.read(frame, 300));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::reconnecting);
  EXPECT_NE(health.last_error.find("Connection refused"), std::string::npos)
      << health.last_error;
  source.stop();
}

TEST(ProcessFfmpegSourceTest, StopIsIdempotentAndAllowsRestart) {
  auto options = fake_options("repeat");
  options.reconnect_backoff_ms = {20};
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  ASSERT_TRUE(source.read(frame, 2000));
  source.stop();
  source.stop();
  EXPECT_EQ(source.health().state, SourceState::stopped);
  EXPECT_FALSE(source.read(frame, 50));

  ASSERT_TRUE(source.start());
  Frame again;
  ASSERT_TRUE(source.read(again, 2000));
  EXPECT_EQ(again.seq, 0u);
  source.stop();
}

TEST(ProcessFfmpegSourceTest, StartFailsWhenChildExecutableMissing) {
  auto options = fake_options("ok");
  options.child_executable = "sentinel-does-not-exist-xyz";
  ProcessFfmpegSource source(options);
  EXPECT_FALSE(source.start());
  EXPECT_EQ(source.health().state, SourceState::failed);
  EXPECT_FALSE(source.health().last_error.empty());
  Frame frame;
  EXPECT_FALSE(source.read(frame, 100));
}

TEST(ProcessFfmpegSourceTest, ValidatesOptions) {
  auto bad = fake_options("ok");
  bad.input.clear();
  EXPECT_THROW(ProcessFfmpegSource{bad}, std::invalid_argument);

  bad = fake_options("ok");
  bad.width = 8;
  EXPECT_THROW(ProcessFfmpegSource{bad}, std::invalid_argument);

  bad = fake_options("ok");
  bad.height = 5000;
  EXPECT_THROW(ProcessFfmpegSource{bad}, std::invalid_argument);

  bad = fake_options("ok");
  bad.stall_timeout_ms = 0;
  EXPECT_THROW(ProcessFfmpegSource{bad}, std::invalid_argument);

  bad = fake_options("ok");
  bad.reconnect_backoff_ms.clear();
  EXPECT_THROW(ProcessFfmpegSource{bad}, std::invalid_argument);

  bad = fake_options("ok");
  bad.reconnect_backoff_ms = {100, -1};
  EXPECT_THROW(ProcessFfmpegSource{bad}, std::invalid_argument);

  bad = fake_options("ok");
  bad.failed_auth_retry_ms = 0;
  EXPECT_THROW(ProcessFfmpegSource{bad}, std::invalid_argument);

  bad = fake_options("ok");
  bad.rtsp = true;
  bad.rtsp_transport = "http";
  EXPECT_THROW(ProcessFfmpegSource{bad}, std::invalid_argument);

  ProcessFfmpegOptions pattern;
  pattern.test_pattern = true;
  pattern.test_pattern_fps = 0.0;
  EXPECT_THROW(ProcessFfmpegSource{pattern}, std::invalid_argument);
}
