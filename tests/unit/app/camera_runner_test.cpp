#include "app/camera_runner.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/logging.hpp"
#include "core/metrics.hpp"
#include "store/health_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"

using sentinel::app::build_media_options;
using sentinel::app::CameraRunner;
using sentinel::app::CameraRunnerOptions;
using sentinel::app::CameraRuntimeConfig;
using sentinel::app::resolve_camera_source;
using sentinel::app::ResolvedCameraSource;
using sentinel::core::Logger;
using sentinel::core::LogLevel;
using sentinel::core::MetricsRegistry;
using sentinel::store::CameraHealthRow;
using sentinel::store::Database;
using sentinel::store::HealthRepo;

namespace {

std::string fixture_video() {
  return (std::filesystem::path(SENTINEL_SOURCE_DIR) / "tests" / "fixtures" / "video" /
          "sample_160x90_10fps.mp4")
      .string();
}

CameraRuntimeConfig file_camera() {
  CameraRuntimeConfig camera;
  camera.id = "cam_file";
  camera.name = "Fixture camera";
  camera.url = fixture_video();
  camera.width = 64;
  camera.height = 48;
  camera.stall_timeout_ms = 3000;
  camera.reconnect_backoff_ms = {100};
  return camera;
}

CameraRuntimeConfig rtsp_camera() {
  CameraRuntimeConfig camera;
  camera.id = "cam_rtsp";
  camera.name = "RTSP camera";
  camera.url = "rtsp://viewer:viewpass@127.0.0.1:8554/live";
  camera.transport = "udp";
  camera.width = 320;
  camera.height = 180;
  camera.stall_timeout_ms = 1500;
  camera.reconnect_backoff_ms = {250, 500, 1000};
  return camera;
}

class CameraRunnerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    db_path_ = std::filesystem::temp_directory_path() /
               ("sentinel_runner_db_" + std::to_string(stamp) + ".db");
    log_dir_ = std::filesystem::temp_directory_path() /
               ("sentinel_runner_logs_" + std::to_string(stamp));
    std::filesystem::create_directories(log_dir_);

    auto opened = Database::open(db_path_);
    ASSERT_TRUE(opened.ok()) << opened.error().describe();
    db_ = std::make_unique<Database>(std::move(opened.value()));
    auto migrated = sentinel::store::migrate(*db_);
    ASSERT_TRUE(migrated.ok()) << migrated.error().describe();
    repo_ = std::make_unique<HealthRepo>(*db_);
    logger_ = std::make_unique<Logger>(Logger::Options{log_dir_.string(), "sentinel.log",
                                                       Logger::Options{}.max_file_bytes, 10, false,
                                                       LogLevel::info});
  }

  void TearDown() override {
    logger_.reset();
    repo_.reset();
    db_.reset();
    std::error_code ec;
    std::filesystem::remove_all(log_dir_, ec);
    for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
      std::filesystem::remove(db_path_.string() + suffix, ec);
    }
  }

  CameraRunnerOptions runner_options() const {
    CameraRunnerOptions options;
    options.media_child_executable = SENTINEL_MEDIA_CHILD_EXE;
    options.health_row_interval_ms = 200;
    options.decode_log_interval_ms = 1000;
    options.graceful_stop_ms = 500;
    return options;
  }

  bool wait_for_row(const std::string& camera_id, const std::string& state,
                    CameraHealthRow& out) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
      auto fetched = repo_->get(camera_id);
      if (fetched.ok() && fetched.value().has_value() && fetched.value()->state == state) {
        out = *fetched.value();
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
  }

  MetricsRegistry& metrics() { return metrics_; }
  Logger& logger() { return *logger_; }
  HealthRepo& repo() { return *repo_; }

 private:
  std::filesystem::path db_path_;
  std::filesystem::path log_dir_;
  std::unique_ptr<Database> db_;
  std::unique_ptr<HealthRepo> repo_;
  std::unique_ptr<Logger> logger_;
  MetricsRegistry metrics_;
};

}  // namespace

TEST(CameraRunnerMappingTest, ResolvesLiteralAndEnvUrls) {
  const CameraRuntimeConfig literal = rtsp_camera();
  ResolvedCameraSource resolved = resolve_camera_source(literal, {});
  EXPECT_TRUE(resolved.error.empty());
  EXPECT_EQ(resolved.url, literal.url);
  EXPECT_TRUE(resolved.rtsp);

  CameraRuntimeConfig env = file_camera();
  env.url.clear();
  env.url_env = "SENTINEL_CAM_TEST_URL";
  resolved = resolve_camera_source(env, [](std::string_view name) {
    return name == "SENTINEL_CAM_TEST_URL" ? std::string("rtsp://viewer:pw@10.0.0.5/s1")
                                           : std::string{};
  });
  EXPECT_TRUE(resolved.error.empty());
  EXPECT_EQ(resolved.url, "rtsp://viewer:pw@10.0.0.5/s1");
  EXPECT_TRUE(resolved.rtsp);

  resolved = resolve_camera_source(env, [](std::string_view) { return std::string{}; });
  EXPECT_FALSE(resolved.error.empty());
  EXPECT_NE(resolved.error.find("SENTINEL_CAM_TEST_URL"), std::string::npos);
  EXPECT_TRUE(resolved.url.empty());

  CameraRuntimeConfig no_url = file_camera();
  no_url.url.clear();
  resolved = resolve_camera_source(no_url, {});
  EXPECT_FALSE(resolved.error.empty());
}

TEST(CameraRunnerMappingTest, BuildsRtspOptionsAndLoopedPacedFileOptions) {
  const CameraRuntimeConfig rtsp = rtsp_camera();
  const auto rtsp_options = build_media_options(rtsp, rtsp.url, "child.exe", 500);
  EXPECT_EQ(rtsp_options.input, rtsp.url);
  EXPECT_TRUE(rtsp_options.rtsp);
  EXPECT_EQ(rtsp_options.rtsp_transport, "udp");
  EXPECT_EQ(rtsp_options.width, 320);
  EXPECT_EQ(rtsp_options.height, 180);
  EXPECT_EQ(rtsp_options.stall_timeout_ms, 1500);
  EXPECT_EQ(rtsp_options.io_timeout_ms, 1500);
  EXPECT_EQ(rtsp_options.reconnect_backoff_ms, (std::vector<int>{250, 500, 1000}));
  EXPECT_FALSE(rtsp_options.pace_realtime);
  EXPECT_FALSE(rtsp_options.loop);
  EXPECT_TRUE(rtsp_options.reconnect_on_clean_exit);
  EXPECT_EQ(rtsp_options.failed_auth_retry_ms, 60000);
  EXPECT_EQ(rtsp_options.child_executable, "child.exe");
  EXPECT_EQ(rtsp_options.graceful_stop_ms, 500);

  const CameraRuntimeConfig file = file_camera();
  const auto file_options = build_media_options(file, file.url, "", 250);
  EXPECT_FALSE(file_options.rtsp);
  EXPECT_TRUE(file_options.pace_realtime);
  EXPECT_TRUE(file_options.loop);
  EXPECT_TRUE(file_options.reconnect_on_clean_exit);
  EXPECT_EQ(file_options.width, 64);
  EXPECT_EQ(file_options.height, 48);
  EXPECT_EQ(file_options.io_timeout_ms, 3000);
  EXPECT_EQ(file_options.graceful_stop_ms, 250);
}

TEST_F(CameraRunnerTest, StreamsFileFixturePublishesHealthAndStops) {
  const auto labels = sentinel::core::MetricLabels{{"camera_id", "cam_file"}};
  CameraRunner runner(file_camera(), runner_options(), metrics(), logger(), repo());
  runner.start();

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  std::uint64_t frames = 0;
  while (std::chrono::steady_clock::now() < deadline) {
    frames = static_cast<std::uint64_t>(metrics().counter("frames_decoded", labels));
    if (frames > 0) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  ASSERT_GT(frames, 0u);

  CameraHealthRow row;
  ASSERT_TRUE(wait_for_row("cam_file", "streaming", row));
  EXPECT_EQ(row.camera_id, "cam_file");
  ASSERT_TRUE(row.last_frame_utc.has_value());
  ASSERT_TRUE(row.last_frame_mono_ms.has_value());
  EXPECT_GE(row.reconnects, 0);

  runner.request_stop();
  runner.join();

  auto stopped = repo().get("cam_file");
  ASSERT_TRUE(stopped.ok()) << stopped.error().describe();
  ASSERT_TRUE(stopped.value().has_value());
  EXPECT_EQ(stopped.value()->state, "stopped");
  EXPECT_GE(metrics().counter("frames_decoded", labels), 1);
}

TEST_F(CameraRunnerTest, ReportsMissingStreamEnvVarAsFailed) {
  CameraRuntimeConfig camera = file_camera();
  camera.id = "cam_missing_env";
  camera.url.clear();
  camera.url_env = "SENTINEL_RUNNER_TEST_MISSING_URL";
  auto options = runner_options();
  options.env_lookup = [](std::string_view) { return std::string{}; };

  const auto labels = sentinel::core::MetricLabels{{"camera_id", "cam_missing_env"}};
  CameraRunner runner(camera, options, metrics(), logger(), repo());
  runner.start();

  CameraHealthRow row;
  ASSERT_TRUE(wait_for_row("cam_missing_env", "failed", row));
  ASSERT_TRUE(row.last_error.has_value());
  EXPECT_NE(row.last_error->find("SENTINEL_RUNNER_TEST_MISSING_URL"), std::string::npos);
  EXPECT_EQ(metrics().counter("frames_decoded", labels), 0);

  runner.request_stop();
  runner.join();
  auto final_row = repo().get("cam_missing_env");
  ASSERT_TRUE(final_row.ok()) << final_row.error().describe();
  ASSERT_TRUE(final_row.value().has_value());
  EXPECT_EQ(final_row.value()->state, "failed");
}
