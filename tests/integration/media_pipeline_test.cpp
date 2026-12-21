// End-to-end media pipeline integration tests: real `sentinel-media-child`
// processes (test-pattern mode and recorded-file decoding through FFmpeg libav).
// The full RTSP server rig lives under scripts/ and is run manually/optionally;
// these tests need no network or external ffmpeg CLI.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "media/file_source.hpp"
#include "media/frame_source.hpp"
#include "media/process_ffmpeg_source.hpp"

using sentinel::media::FileSource;
using sentinel::media::FileSourceOptions;
using sentinel::media::Frame;
using sentinel::media::ProcessFfmpegOptions;
using sentinel::media::ProcessFfmpegSource;
using sentinel::media::SourceHealth;
using sentinel::media::SourceState;

namespace {

std::string media_child_executable() { return SENTINEL_MEDIA_CHILD_EXE; }

std::string fixture_path(const std::string& name) {
  return (std::filesystem::path(SENTINEL_SOURCE_DIR) / "tests" / "fixtures" / "video" / name)
      .string();
}

ProcessFfmpegOptions pattern_options(int width, int height, double fps) {
  ProcessFfmpegOptions options;
  options.test_pattern = true;
  options.test_pattern_fps = fps;
  options.width = width;
  options.height = height;
  options.child_executable = media_child_executable();
  options.stall_timeout_ms = 5000;
  options.reconnect_backoff_ms = {100};
  options.graceful_stop_ms = 1000;
  return options;
}

FileSourceOptions file_options(const std::string& path, int width, int height) {
  FileSourceOptions options;
  options.path = path;
  options.width = width;
  options.height = height;
  options.child_executable = media_child_executable();
  options.stall_timeout_ms = 5000;
  options.graceful_stop_ms = 1000;
  return options;
}

long long elapsed_ms(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - start)
      .count();
}

class TempFile {
 public:
  explicit TempFile(const std::string& name, const std::string& content) {
    path_ = std::filesystem::temp_directory_path() /
            ("sentinel_media_test_" + name);
    std::ofstream stream(path_, std::ios::binary | std::ios::trunc);
    stream.write(content.data(), static_cast<std::streamsize>(content.size()));
    stream.close();
  }
  ~TempFile() {
    std::error_code ignored;
    std::filesystem::remove(path_, ignored);
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

}  // namespace

TEST(MediaPipelineIntegrationTest, TestPatternStreamsThroughProcessSource) {
  auto options = pattern_options(64, 48, 50.0);
  options.max_frames = 5;
  options.reconnect_on_clean_exit = false;
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());

  std::vector<cv::Mat> frames;
  for (std::uint64_t i = 0; i < 5; ++i) {
    Frame frame;
    ASSERT_TRUE(source.read(frame, 3000)) << "frame " << i << " error="
                                          << source.health().last_error;
    EXPECT_EQ(frame.seq, i);
    EXPECT_EQ(frame.pts_ms, static_cast<std::int64_t>(i) * 20);
    EXPECT_EQ(frame.width, 64);
    EXPECT_EQ(frame.height, 48);
    EXPECT_EQ(frame.bgr.rows, 48);
    EXPECT_EQ(frame.bgr.cols, 64);
    EXPECT_EQ(frame.bgr.type(), CV_8UC3);
    // Top-left pixel is the dark background (BGR 28, 24, 20).
    EXPECT_EQ(frame.bgr.data[0], 28);
    EXPECT_EQ(frame.bgr.data[1], 24);
    EXPECT_EQ(frame.bgr.data[2], 20);
    // The moving marker row is orange (BGR 60, 200, 250).
    const int marker_row = 20 + 2;
    const auto* row = frame.bgr.ptr<std::uint8_t>(marker_row);
    bool found_marker = false;
    for (int col = 0; col + 2 < 64 * 3; col += 3) {
      if (row[col] == 60 && row[col + 1] == 200 && row[col + 2] == 250) {
        found_marker = true;
        break;
      }
    }
    EXPECT_TRUE(found_marker) << "frame " << i;
    frames.push_back(frame.bgr.clone());
  }
  EXPECT_GT(cv::norm(frames.front(), frames.back(), cv::NORM_L1), 0.0);

  Frame extra;
  EXPECT_FALSE(source.read(extra, 3000));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::stopped);
  EXPECT_EQ(health.frames_decoded, 5u);
  EXPECT_EQ(health.reconnects, 0u);
}

TEST(MediaPipelineIntegrationTest, TestPatternPacesFramesWhenRequested) {
  auto options = pattern_options(64, 48, 10.0);
  options.pace_realtime = true;
  options.max_frames = 2;
  options.reconnect_on_clean_exit = false;
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());

  Frame first;
  ASSERT_TRUE(source.read(first, 3000));
  EXPECT_EQ(first.pts_ms, 0);
  const auto started = std::chrono::steady_clock::now();
  Frame second;
  ASSERT_TRUE(source.read(second, 3000));
  const long long elapsed = elapsed_ms(started);
  EXPECT_EQ(second.pts_ms, 100);
  EXPECT_GE(elapsed, 40);
  EXPECT_LT(elapsed, 2000);
}

TEST(MediaPipelineIntegrationTest, StopExitsChildPromptly) {
  auto options = pattern_options(64, 48, 5.0);
  options.pace_realtime = true;
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  ASSERT_TRUE(source.read(frame, 3000));
  const auto started = std::chrono::steady_clock::now();
  source.stop();
  EXPECT_LT(elapsed_ms(started), 1500);
  EXPECT_EQ(source.health().state, SourceState::stopped);
  EXPECT_FALSE(source.read(frame, 50));
}

TEST(MediaPipelineIntegrationTest, FileSourceDecodesFixtureWithLetterboxing) {
  auto options = file_options(fixture_path("sample_160x90_10fps.mp4"), 64, 48);
  options.max_frames = 5;
  FileSource source(options);
  ASSERT_TRUE(source.start());

  for (std::uint64_t i = 0; i < 5; ++i) {
    Frame frame;
    ASSERT_TRUE(source.read(frame, 5000))
        << "frame " << i << " error=" << source.health().last_error;
    EXPECT_EQ(frame.seq, i);
    EXPECT_EQ(frame.width, 64);
    EXPECT_EQ(frame.height, 48);
    EXPECT_EQ(frame.bgr.type(), CV_8UC3);
    EXPECT_NEAR(static_cast<double>(frame.pts_ms), static_cast<double>(i) * 100.0, 20.0);
    // 160x90 (16:9) fits 64x48 (4:3) as 64x36 with 6 px letterbox bars.
    EXPECT_EQ(cv::norm(frame.bgr.row(0), cv::NORM_L1), 0.0);
    EXPECT_EQ(cv::norm(frame.bgr.row(47), cv::NORM_L1), 0.0);
    EXPECT_GT(cv::norm(frame.bgr.row(24), cv::NORM_L1), 0.0);
    EXPECT_GT(frame.recv_wall_ms, 0);
    EXPECT_GT(frame.recv_mono_ms, 0);
  }

  Frame extra;
  EXPECT_FALSE(source.read(extra, 5000));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::stopped);
  EXPECT_EQ(health.frames_decoded, 5u);
  EXPECT_EQ(health.reconnects, 0u);
}

TEST(MediaPipelineIntegrationTest, FileSourceLoopsAtEndOfFile) {
  auto options = file_options(fixture_path("sample_160x90_10fps.mp4"), 64, 36);
  options.loop = true;
  options.max_frames = 15;  // fixture has 12 frames
  FileSource source(options);
  ASSERT_TRUE(source.start());

  std::vector<std::int64_t> pts;
  for (int i = 0; i < 15; ++i) {
    Frame frame;
    ASSERT_TRUE(source.read(frame, 5000)) << "frame " << i;
    EXPECT_EQ(frame.seq, static_cast<std::uint64_t>(i));
    pts.push_back(frame.pts_ms);
  }
  // Unlooped frames advance by ~100 ms; after the rewind PTS restarts at 0.
  EXPECT_LT(pts[12], pts[11]);
  EXPECT_LE(pts[12], 100);
  EXPECT_GT(pts[13], pts[12]);
  EXPECT_EQ(source.health().frames_decoded, 15u);

  Frame extra;
  EXPECT_FALSE(source.read(extra, 5000));
  EXPECT_EQ(source.health().state, SourceState::stopped);
}

TEST(MediaPipelineIntegrationTest, FileSourceReportsMissingFile) {
  const auto missing = std::filesystem::temp_directory_path() /
                       "sentinel_media_test_missing_file_xyz.mp4";
  std::error_code ignored;
  std::filesystem::remove(missing, ignored);
  auto options = file_options(missing.string(), 64, 48);
  FileSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  EXPECT_FALSE(source.read(frame, 1200));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.frames_decoded, 0u);
  EXPECT_GE(health.reconnects, 1u);
  EXPECT_FALSE(health.last_error.empty());
  EXPECT_TRUE(health.state == SourceState::reconnecting ||
              health.state == SourceState::failed_auth ||
              health.state == SourceState::failed);
  source.stop();
}

TEST(MediaPipelineIntegrationTest, FileSourceReportsCorruptInput) {
  TempFile corrupt("corrupt.mp4", std::string(4096, '\x5a'));
  auto options = file_options(corrupt.path().string(), 64, 48);
  FileSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  EXPECT_FALSE(source.read(frame, 1200));
  const SourceHealth health = source.health();
  EXPECT_EQ(health.frames_decoded, 0u);
  EXPECT_GE(health.reconnects, 1u);
  EXPECT_FALSE(health.last_error.empty());
  source.stop();
}

TEST(MediaPipelineIntegrationTest, RtspOptionsReachChildAndFailureIsContained) {
  ProcessFfmpegOptions options;
  options.input = "rtsp://127.0.0.1:1/sentinel_no_stream";
  options.rtsp = true;
  options.rtsp_transport = "tcp";
  options.width = 64;
  options.height = 48;
  options.io_timeout_ms = 1000;
  options.stall_timeout_ms = 1500;
  options.reconnect_backoff_ms = {5000};
  options.child_executable = media_child_executable();
  options.graceful_stop_ms = 1000;
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start());
  Frame frame;
  EXPECT_FALSE(source.read(frame, 2500));
  const SourceHealth health = source.health();
  EXPECT_GE(health.reconnects, 1u);
  EXPECT_FALSE(health.last_error.empty());
  EXPECT_TRUE(health.state == SourceState::reconnecting ||
              health.state == SourceState::failed_auth);
  EXPECT_EQ(health.frames_decoded, 0u);
  source.stop();
}
