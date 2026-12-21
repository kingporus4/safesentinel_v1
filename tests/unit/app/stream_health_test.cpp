#include "app/stream_health.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/logging.hpp"
#include "core/metrics.hpp"
#include "core/time.hpp"
#include "media/frame_source.hpp"
#include "store/health_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"

using sentinel::app::StreamHealthReporter;
using sentinel::app::StreamHealthReporterOptions;
using sentinel::core::Logger;
using sentinel::core::LogLevel;
using sentinel::core::MetricsRegistry;
using sentinel::media::SourceHealth;
using sentinel::media::SourceState;
using sentinel::store::CameraHealthRow;
using sentinel::store::Database;
using sentinel::store::HealthRepo;

namespace {

constexpr std::int64_t kUtcBase = 1797840000000;  // 2026-12-21T08:00:00.000Z

nlohmann::json read_records(const Logger& logger, const std::filesystem::path& file) {
  const_cast<Logger&>(logger).flush();
  std::ifstream stream(file);
  std::vector<nlohmann::json> records;
  std::string line;
  while (std::getline(stream, line)) {
    if (!line.empty()) {
      records.push_back(nlohmann::json::parse(line));
    }
  }
  return records;
}

SourceHealth make_health(SourceState state, std::uint64_t frames, std::uint64_t decode_errors,
                         std::uint64_t reconnects, std::int64_t last_frame_mono_ms,
                         std::string last_error = {}) {
  SourceHealth health;
  health.state = state;
  health.frames_decoded = frames;
  health.decode_errors = decode_errors;
  health.reconnects = reconnects;
  health.last_frame_mono_ms = last_frame_mono_ms;
  health.last_error = std::move(last_error);
  return health;
}

StreamHealthReporterOptions reporter_options(std::int64_t row_interval_ms,
                                             std::int64_t decode_interval_ms) {
  StreamHealthReporterOptions options;
  options.camera_id = "cam1";
  options.health_row_interval_ms = row_interval_ms;
  options.decode_log_interval_ms = decode_interval_ms;
  return options;
}

class StreamHealthReporterTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    db_path_ = std::filesystem::temp_directory_path() /
               ("sentinel_health_db_" + std::to_string(stamp) + ".db");
    log_dir_ = std::filesystem::temp_directory_path() /
               ("sentinel_health_logs_" + std::to_string(stamp));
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

  std::filesystem::path log_file() const { return log_dir_ / "sentinel.log"; }

  CameraHealthRow stored_row() {
    auto fetched = repo_->get("cam1");
    EXPECT_TRUE(fetched.ok()) << fetched.error().describe();
    if (!fetched.ok() || !fetched.value().has_value()) {
      return CameraHealthRow{};
    }
    return fetched.value().value();
  }

  std::filesystem::path db_path_;
  std::filesystem::path log_dir_;
  std::unique_ptr<Database> db_;
  std::unique_ptr<HealthRepo> repo_;
  std::unique_ptr<Logger> logger_;
  MetricsRegistry metrics_;
};

}  // namespace

TEST_F(StreamHealthReporterTest, PublishesMetricsRowsAndStructuredLogs) {
  StreamHealthReporter reporter(reporter_options(5000, 2000), metrics_, logger_.get(), repo_.get());
  const auto labels = sentinel::core::MetricLabels{{"camera_id", "cam1"}};

  // t=1000: initial snapshot (connecting).
  reporter.update(make_health(SourceState::connecting, 0, 0, 0, 0), 1000, kUtcBase + 1000);
  EXPECT_EQ(metrics_.counter("frames_decoded", labels), 0);
  CameraHealthRow row = stored_row();
  EXPECT_EQ(row.camera_id, "cam1");
  EXPECT_EQ(row.state, "connecting");
  EXPECT_FALSE(row.last_frame_utc.has_value());
  EXPECT_FALSE(row.actual_analysis_fps.has_value());
  EXPECT_EQ(row.reconnects, 0);
  EXPECT_FALSE(row.last_error.has_value());
  EXPECT_EQ(row.updated_at_utc, sentinel::core::format_utc_ms(kUtcBase + 1000));

  // t=2000: streaming, 50 frames in 1 s -> fps gauge + last_frame_age_ms.
  reporter.update(make_health(SourceState::streaming, 50, 0, 0, 1950), 2000, kUtcBase + 2000);
  EXPECT_EQ(metrics_.counter("frames_decoded", labels), 50);
  ASSERT_TRUE(metrics_.gauge("analysis_fps_actual", labels).has_value());
  EXPECT_DOUBLE_EQ(*metrics_.gauge("analysis_fps_actual", labels), 50.0);
  ASSERT_TRUE(metrics_.gauge("last_frame_age_ms", labels).has_value());
  EXPECT_DOUBLE_EQ(*metrics_.gauge("last_frame_age_ms", labels), 50.0);
  row = stored_row();
  EXPECT_EQ(row.state, "streaming");
  ASSERT_TRUE(row.last_frame_utc.has_value());
  EXPECT_EQ(*row.last_frame_utc, sentinel::core::format_utc_ms(kUtcBase + 1950));
  ASSERT_TRUE(row.last_frame_mono_ms.has_value());
  EXPECT_EQ(*row.last_frame_mono_ms, 1950);
  ASSERT_TRUE(row.actual_analysis_fps.has_value());
  EXPECT_DOUBLE_EQ(*row.actual_analysis_fps, 50.0);
  EXPECT_EQ(row.updated_at_utc, sentinel::core::format_utc_ms(kUtcBase + 2000));

  // t=2100: decode errors begin; row is throttled (interval 5000 ms).
  reporter.update(make_health(SourceState::streaming, 55, 3, 0, 2050), 2100, kUtcBase + 2100);
  EXPECT_EQ(metrics_.counter("frames_decoded", labels), 55);
  EXPECT_EQ(metrics_.counter("decode_errors", labels), 3);
  EXPECT_EQ(stored_row().updated_at_utc, sentinel::core::format_utc_ms(kUtcBase + 2000));

  // t=2500: decode log throttled (400 ms < 2000 ms).
  reporter.update(make_health(SourceState::streaming, 65, 5, 0, 2450), 2500, kUtcBase + 2500);
  EXPECT_EQ(metrics_.counter("frames_decoded", labels), 65);
  EXPECT_EQ(metrics_.counter("decode_errors", labels), 5);
  EXPECT_EQ(stored_row().updated_at_utc, sentinel::core::format_utc_ms(kUtcBase + 2000));

  // t=4200: decode log window elapsed (2100 ms).
  reporter.update(make_health(SourceState::streaming, 80, 8, 0, 4150), 4200, kUtcBase + 4200);
  EXPECT_EQ(metrics_.counter("frames_decoded", labels), 80);
  EXPECT_EQ(metrics_.counter("decode_errors", labels), 8);
  EXPECT_EQ(stored_row().updated_at_utc, sentinel::core::format_utc_ms(kUtcBase + 2000));

  // t=8000: stall -> reconnecting (state change forces a row write).
  reporter.update(
      make_health(SourceState::reconnecting, 80, 8, 1, 7950, "stream stalled: no frame for 6000 ms"),
      8000, kUtcBase + 8000);
  EXPECT_EQ(metrics_.counter("reconnects", labels), 1);
  EXPECT_DOUBLE_EQ(*metrics_.gauge("analysis_fps_actual", labels), 0.0);
  EXPECT_DOUBLE_EQ(*metrics_.gauge("last_frame_age_ms", labels), 50.0);
  row = stored_row();
  EXPECT_EQ(row.state, "reconnecting");
  EXPECT_EQ(row.reconnects, 1);
  EXPECT_FALSE(row.actual_analysis_fps.has_value());
  ASSERT_TRUE(row.last_error.has_value());
  EXPECT_NE(row.last_error->find("stall"), std::string::npos);
  EXPECT_EQ(row.updated_at_utc, sentinel::core::format_utc_ms(kUtcBase + 8000));

  // t=9000: auth failure whose error embeds credentials must be redacted.
  reporter.update(make_health(SourceState::failed_auth, 80, 8, 2, 7950,
                              "rtsp://admin:hunter2@10.0.0.5/live 401 Unauthorized"),
                  9000, kUtcBase + 9000);
  EXPECT_EQ(metrics_.counter("reconnects", labels), 2);
  row = stored_row();
  EXPECT_EQ(row.state, "failed_auth");
  EXPECT_EQ(row.reconnects, 2);
  ASSERT_TRUE(row.last_error.has_value());
  EXPECT_EQ(row.last_error->find("hunter2"), std::string::npos) << *row.last_error;
  EXPECT_NE(row.last_error->find("***REDACTED***"), std::string::npos) << *row.last_error;
  EXPECT_NE(row.last_error->find("401"), std::string::npos);

  // t=10000: more decode errors after the throttle window.
  reporter.update(make_health(SourceState::failed_auth, 80, 20, 2, 7950,
                              "rtsp://admin:hunter2@10.0.0.5/live 401 Unauthorized"),
                  10000, kUtcBase + 10000);
  EXPECT_EQ(metrics_.counter("decode_errors", labels), 20);

  // flush writes immediately even without a state change.
  reporter.flush(make_health(SourceState::stopped, 80, 20, 2, 7950), 10500, kUtcBase + 10500);
  row = stored_row();
  EXPECT_EQ(row.state, "stopped");
  EXPECT_EQ(row.updated_at_utc, sentinel::core::format_utc_ms(kUtcBase + 10500));

  const auto records = read_records(*logger_, log_file());
  ASSERT_EQ(records.size(), 7U);
  EXPECT_EQ(records[0].at("message"), "camera connecting");
  EXPECT_EQ(records[0].at("camera_id"), "cam1");
  EXPECT_EQ(records[0].at("component"), "media");
  EXPECT_EQ(records[0].at("state"), "connecting");

  EXPECT_EQ(records[1].at("message"), "camera streaming");
  EXPECT_EQ(records[1].at("level"), "info");

  EXPECT_EQ(records[2].at("message"), "decode errors observed");
  EXPECT_EQ(records[2].at("level"), "warn");
  EXPECT_EQ(records[2].at("error_code"), "decode_error");
  EXPECT_EQ(records[2].at("decode_error_delta"), 3);

  EXPECT_EQ(records[3].at("message"), "decode errors observed");
  EXPECT_EQ(records[3].at("decode_error_delta"), 3);

  EXPECT_EQ(records[4].at("message"), "camera reconnecting");
  EXPECT_EQ(records[4].at("level"), "warn");
  EXPECT_EQ(records[4].at("error_code"), "reconnecting");
  EXPECT_NE(records[4].at("last_error").get<std::string>().find("stall"), std::string::npos);

  EXPECT_EQ(records[5].at("message"), "camera authentication failed; check credentials");
  EXPECT_EQ(records[5].at("level"), "warn");
  EXPECT_EQ(records[5].at("error_code"), "failed_auth");
  EXPECT_EQ(records[5].at("last_error").get<std::string>().find("hunter2"), std::string::npos);
  EXPECT_NE(records[5].at("last_error").get<std::string>().find("***REDACTED***"),
            std::string::npos);

  EXPECT_EQ(records[6].at("message"), "decode errors observed");
  EXPECT_EQ(records[6].at("decode_error_delta"), 12);
}

TEST_F(StreamHealthReporterTest, PersistsPeriodicRowWhileStreamingStaysStable) {
  StreamHealthReporter reporter(reporter_options(1000, 5000), metrics_, logger_.get(), repo_.get());
  const auto labels = sentinel::core::MetricLabels{{"camera_id", "cam1"}};

  reporter.update(make_health(SourceState::streaming, 0, 0, 0, 0), 100, kUtcBase + 100);
  EXPECT_EQ(stored_row().updated_at_utc, sentinel::core::format_utc_ms(kUtcBase + 100));
  EXPECT_FALSE(stored_row().last_frame_utc.has_value());

  reporter.update(make_health(SourceState::streaming, 10, 0, 0, 400), 500, kUtcBase + 500);
  EXPECT_EQ(stored_row().updated_at_utc, sentinel::core::format_utc_ms(kUtcBase + 100));
  EXPECT_EQ(metrics_.counter("frames_decoded", labels), 10);

  reporter.update(make_health(SourceState::streaming, 20, 0, 0, 1100), 1200, kUtcBase + 1200);
  const CameraHealthRow row = stored_row();
  EXPECT_EQ(row.updated_at_utc, sentinel::core::format_utc_ms(kUtcBase + 1200));
  ASSERT_TRUE(row.last_frame_utc.has_value());
  EXPECT_EQ(*row.last_frame_utc, sentinel::core::format_utc_ms(kUtcBase + 1100));
  ASSERT_TRUE(row.actual_analysis_fps.has_value());
  EXPECT_NEAR(*row.actual_analysis_fps, 20.0 * 1000.0 / 1100.0, 0.001);

  // Only one state-transition log record for a stable stream.
  const auto records = read_records(*logger_, log_file());
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].at("message"), "camera streaming");
}

TEST_F(StreamHealthReporterTest, ContinuesWhenHealthRepoFails) {
  const auto broken_path = db_path_.string() + ".nomigrate.db";
  auto opened = Database::open(broken_path);
  ASSERT_TRUE(opened.ok()) << opened.error().describe();
  Database unmigrated = std::move(opened.value());
  HealthRepo broken_repo(unmigrated);
  const auto labels = sentinel::core::MetricLabels{{"camera_id", "cam1"}};

  StreamHealthReporter reporter(reporter_options(1000, 5000), metrics_, logger_.get(),
                                &broken_repo);
  reporter.update(make_health(SourceState::streaming, 10, 0, 0, 900), 1000, kUtcBase + 1000);

  EXPECT_EQ(metrics_.counter("frames_decoded", labels), 10);
  EXPECT_DOUBLE_EQ(*metrics_.gauge("analysis_fps_actual", labels), 0.0);
  const auto records = read_records(*logger_, log_file());
  ASSERT_EQ(records.size(), 2U);
  EXPECT_EQ(records[0].at("message"), "camera streaming");
  EXPECT_EQ(records[1].at("message"), "failed to persist camera health; continuing");
  EXPECT_EQ(records[1].at("level"), "warn");
  EXPECT_EQ(records[1].at("error_code"), "db_error");

  std::error_code ec;
  unmigrated.close();
  std::filesystem::remove(broken_path, ec);
  for (const char* suffix : {"-wal", "-shm", "-journal"}) {
    std::filesystem::remove(broken_path + suffix, ec);
  }
}

TEST_F(StreamHealthReporterTest, AllowsNullSinksAndHandlesCounterReset) {
  const auto labels = sentinel::core::MetricLabels{{"camera_id", "cam1"}};
  StreamHealthReporter reporter(reporter_options(1000, 5000), metrics_, nullptr, nullptr);

  reporter.update(make_health(SourceState::streaming, 50, 2, 4, 900), 1000, kUtcBase + 1000);
  EXPECT_EQ(metrics_.counter("frames_decoded", labels), 50);
  EXPECT_EQ(metrics_.counter("decode_errors", labels), 2);
  EXPECT_EQ(metrics_.counter("reconnects", labels), 4);

  // Source restarted: its counters reset; metrics stay cumulative (no negative delta).
  reporter.update(make_health(SourceState::connecting, 0, 0, 0, 0), 2000, kUtcBase + 2000);
  EXPECT_EQ(metrics_.counter("frames_decoded", labels), 50);
  EXPECT_EQ(metrics_.counter("decode_errors", labels), 2);
  EXPECT_EQ(metrics_.counter("reconnects", labels), 4);

  reporter.update(make_health(SourceState::streaming, 10, 1, 1, 2900), 3000, kUtcBase + 3000);
  EXPECT_EQ(metrics_.counter("frames_decoded", labels), 60);
  EXPECT_EQ(metrics_.counter("decode_errors", labels), 3);
  EXPECT_EQ(metrics_.counter("reconnects", labels), 5);
}
