// Optional RTSP loop-rig tests. They run only when the rig environment
// variables are set (start scripts/rtsp_rig.ps1 or scripts/rtsp_rig.sh first):
//   SENTINEL_RTSP_TEST_URL           valid-reader RTSP URL (with credentials)
//   SENTINEL_RTSP_BAD_AUTH_URL       RTSP URL with wrong credentials
// Without the variables the tests report SKIPPED and CI stays network-free.

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <string>

#include "media/frame_source.hpp"
#include "media/process_ffmpeg_source.hpp"

using sentinel::media::Frame;
using sentinel::media::ProcessFfmpegOptions;
using sentinel::media::ProcessFfmpegSource;
using sentinel::media::SourceHealth;
using sentinel::media::SourceState;

namespace {

std::string env_value(const char* name) {
#ifdef _WIN32
  char* value = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
    return {};
  }
  std::string result(value);
  std::free(value);
  return result;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string{} : std::string(value);
#endif
}

ProcessFfmpegOptions rig_options(const std::string& url) {
  ProcessFfmpegOptions options;
  options.input = url;
  options.rtsp = true;
  options.rtsp_transport = "tcp";
  options.width = 160;
  options.height = 90;
  options.stall_timeout_ms = 8000;
  options.io_timeout_ms = 5000;
  options.reconnect_backoff_ms = {500, 1000, 2000};
  options.graceful_stop_ms = 1000;
  return options;
}

}  // namespace

TEST(MediaRtspRigTest, StreamsLiveFramesFromLoopRig) {
  const std::string url = env_value("SENTINEL_RTSP_TEST_URL");
  if (url.empty()) {
    GTEST_SKIP() << "SENTINEL_RTSP_TEST_URL not set; start scripts/rtsp_rig first";
  }
  ProcessFfmpegSource source(rig_options(url));
  ASSERT_TRUE(source.start()) << source.health().last_error;
  for (int i = 0; i < 5; ++i) {
    Frame frame;
    ASSERT_TRUE(source.read(frame, 10000))
        << "frame " << i << " state="
        << sentinel::media::to_string(source.health().state)
        << " error=" << source.health().last_error;
    EXPECT_EQ(frame.width, 160);
    EXPECT_EQ(frame.height, 90);
    EXPECT_GE(frame.seq, static_cast<std::uint64_t>(i));
  }
  const SourceHealth health = source.health();
  EXPECT_EQ(health.state, SourceState::streaming);
  EXPECT_EQ(health.reconnects, 0u);
  EXPECT_GE(health.frames_decoded, 5u);
  source.stop();
  EXPECT_EQ(source.health().state, SourceState::stopped);
}

TEST(MediaRtspRigTest, ReportsFailedAuthForBadCredentials) {
  const std::string url = env_value("SENTINEL_RTSP_BAD_AUTH_URL");
  if (url.empty()) {
    GTEST_SKIP() << "SENTINEL_RTSP_BAD_AUTH_URL not set; start scripts/rtsp_rig with auth";
  }
  auto options = rig_options(url);
  options.failed_auth_retry_ms = 60000;
  ProcessFfmpegSource source(options);
  ASSERT_TRUE(source.start()) << source.health().last_error;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  bool auth_failed = false;
  Frame frame;
  while (std::chrono::steady_clock::now() < deadline) {
    (void)source.read(frame, 100);
    if (source.health().state == SourceState::failed_auth) {
      auth_failed = true;
      break;
    }
  }
  EXPECT_TRUE(auth_failed) << "state=" << sentinel::media::to_string(source.health().state)
                           << " error=" << source.health().last_error;
  const SourceHealth health = source.health();
  EXPECT_EQ(health.frames_decoded, 0u);
  EXPECT_FALSE(health.last_error.empty());
  source.stop();
}
