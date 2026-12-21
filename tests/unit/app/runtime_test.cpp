#include "app/runtime.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/cli.hpp"
#include "core/config.hpp"
#include "core/metrics.hpp"
#include "store/health_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"

using nlohmann::json;
using sentinel::app::Runtime;
using sentinel::app::RuntimeOptions;
using sentinel::store::CameraHealthRow;
using sentinel::store::Database;
using sentinel::store::HealthRepo;

namespace {

std::string fixture_video() {
  return (std::filesystem::path(SENTINEL_SOURCE_DIR) / "tests" / "fixtures" / "video" /
          "sample_160x90_10fps.mp4")
      .string();
}

json example_document() {
  const auto path =
      std::filesystem::path(SENTINEL_SOURCE_DIR) / "configs" / "sentinel.example.json";
  auto loaded = sentinel::core::config::load_and_validate(path);
  if (!loaded) {
    ADD_FAILURE() << "example config invalid: " << loaded.error().describe();
    return json::object();
  }
  return loaded.value();
}

// Example site config reconfigured to one enabled file-backed camera plus an
// optional disabled camera whose URL embeds credentials (redaction check).
json runtime_config_document(bool with_secret_camera) {
  const json example = example_document();
  json camera = example.at("cameras").at(0);
  camera["id"] = "cam1";
  camera["name"] = "Runtime test camera";
  camera["enabled"] = true;
  json& stream = camera["stream"];
  stream.erase("url_env");
  stream["url"] = fixture_video();
  stream["transport"] = "tcp";
  stream["analysis_width"] = 160;
  stream["analysis_height"] = 120;
  stream["stall_timeout_seconds"] = 2;
  stream["reconnect_backoff_seconds"] = json::array({0.2});

  json document = example;
  document["cameras"] = json::array({camera});
  if (with_secret_camera) {
    json secret = camera;
    secret["id"] = "cam_secret";
    secret["name"] = "Disabled credential camera";
    secret["enabled"] = false;
    secret["stream"]["url"] = "rtsp://admin:hunter2@10.0.0.5/live";
    document["cameras"].push_back(secret);
  }
  return document;
}

std::vector<json> read_log_records(const std::filesystem::path& file) {
  std::ifstream stream(file);
  std::vector<json> records;
  std::string line;
  while (std::getline(stream, line)) {
    if (!line.empty()) {
      records.push_back(json::parse(line));
    }
  }
  return records;
}

bool has_log_message(const std::vector<json>& records, const std::string& message) {
  for (const auto& record : records) {
    if (record.value("message", std::string{}) == message) {
      return true;
    }
  }
  return false;
}

class RuntimeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    root_ = std::filesystem::temp_directory_path() /
            ("sentinel_runtime_test_" + std::to_string(stamp));
    std::filesystem::create_directories(root_);
    config_path_ = root_ / "site.json";
    data_dir_ = root_ / "data";
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  void write_config(const json& document) {
    std::ofstream stream(config_path_, std::ios::binary | std::ios::trunc);
    stream << document.dump(2);
    stream.close();
    ASSERT_FALSE(stream.fail());
  }

  RuntimeOptions options() const {
    RuntimeOptions opts;
    opts.config_path = config_path_;
    opts.data_dir = data_dir_;
    opts.console_logging = false;
    opts.media_child_executable = SENTINEL_MEDIA_CHILD_EXE;
    return opts;
  }

  std::filesystem::path root_;
  std::filesystem::path config_path_;
  std::filesystem::path data_dir_;
};

}  // namespace

TEST_F(RuntimeTest, StartsRunsFileCameraAndStopsCleanly) {
  write_config(runtime_config_document(true));

  Runtime runtime(options());
  std::string error;
  int exit_code = -1;
  ASSERT_TRUE(runtime.start(error, exit_code)) << error;
  EXPECT_EQ(exit_code, sentinel::app::kExitOk);
  EXPECT_TRUE(runtime.running());
  EXPECT_EQ(runtime.data_dir(), data_dir_);

  // Data directory layout (Section 7.1).
  for (const char* subdir : {"logs", "tmp", "snapshots", "clips", "configs/history", "models"}) {
    EXPECT_TRUE(std::filesystem::is_directory(data_dir_ / subdir)) << subdir;
  }
  EXPECT_TRUE(std::filesystem::is_regular_file(data_dir_ / "sentinel.db"));
  EXPECT_TRUE(std::filesystem::is_regular_file(data_dir_ / "configs" / "active.json"));

  // Effective config snapshot keeps the document but redacts URL credentials.
  {
    std::ifstream stream(data_dir_ / "configs" / "active.json");
    const std::string content((std::istreambuf_iterator<char>(stream)),
                              std::istreambuf_iterator<char>());
    EXPECT_EQ(content.find("hunter2"), std::string::npos);
    EXPECT_NE(content.find("***REDACTED***"), std::string::npos);
    const json active = json::parse(content);
    ASSERT_EQ(active.at("cameras").size(), 2U);
    EXPECT_EQ(active.at("cameras").at(0).at("id"), "cam1");
    EXPECT_EQ(active.at("cameras").at(0).at("stream").at("url"), fixture_video());
  }

  // Wait for the file-backed camera to decode frames and reach streaming.
  auto opened = Database::open(data_dir_ / "sentinel.db");
  ASSERT_TRUE(opened.ok()) << opened.error().describe();
  Database reader = std::move(opened.value());
  HealthRepo repo(reader);
  const auto labels = sentinel::core::MetricLabels{{"camera_id", "cam1"}};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  bool streaming = false;
  while (std::chrono::steady_clock::now() < deadline) {
    if (runtime.metrics().counter("frames_decoded", labels) > 0) {
      auto fetched = repo.get("cam1");
      if (fetched.ok() && fetched.value().has_value() &&
          fetched.value()->state == "streaming") {
        streaming = true;
        break;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  ASSERT_TRUE(streaming);

  // Disabled cameras never start.
  auto secret_row = repo.get("cam_secret");
  ASSERT_TRUE(secret_row.ok()) << secret_row.error().describe();
  EXPECT_FALSE(secret_row.value().has_value());
  EXPECT_GE(runtime.metrics().counter("frames_decoded", labels), 1);

  reader.close();
  runtime.stop();
  EXPECT_FALSE(runtime.running());
  runtime.stop();  // idempotent

  // Final camera_health row was flushed as stopped; DB is intact and at v1.
  auto reopened = Database::open(data_dir_ / "sentinel.db");
  ASSERT_TRUE(reopened.ok()) << reopened.error().describe();
  HealthRepo final_repo(reopened.value());
  auto final_row = final_repo.get("cam1");
  ASSERT_TRUE(final_row.ok()) << final_row.error().describe();
  ASSERT_TRUE(final_row.value().has_value());
  EXPECT_EQ(final_row.value()->state, "stopped");
  EXPECT_GE(final_row.value()->reconnects, 0);
  EXPECT_TRUE(reopened.value().quick_check().ok());
  auto schema_version = sentinel::store::current_schema_version(reopened.value());
  ASSERT_TRUE(schema_version.ok()) << schema_version.error().describe();
  EXPECT_EQ(schema_version.value(), 1);
  (void)reopened.value().close();

  // Structured lifecycle logs (Section 6.16).
  const auto records = read_log_records(data_dir_ / "logs" / "sentinel.log");
  EXPECT_TRUE(has_log_message(records, "runtime starting"));
  EXPECT_TRUE(has_log_message(records, "camera connecting"));
  EXPECT_TRUE(has_log_message(records, "camera streaming"));
  EXPECT_TRUE(has_log_message(records, "runtime ready"));
  EXPECT_TRUE(has_log_message(records, "camera stopped"));
  EXPECT_TRUE(has_log_message(records, "runtime stopping"));
  EXPECT_TRUE(has_log_message(records, "runtime stopped"));
}

TEST_F(RuntimeTest, RefusesInvalidConfigWithJsonReport) {
  write_config(json{{"schema_version", "2.0"}});

  Runtime runtime(options());
  std::string error;
  int exit_code = -1;
  EXPECT_FALSE(runtime.start(error, exit_code));
  EXPECT_EQ(exit_code, sentinel::app::kExitConfigInvalid);
  EXPECT_FALSE(runtime.running());
  const json report = json::parse(error);
  EXPECT_EQ(report.at("ok"), false);
  ASSERT_FALSE(report.at("errors").empty());
  // No runtime state is created when configuration is rejected.
  EXPECT_FALSE(std::filesystem::exists(data_dir_));
}

TEST_F(RuntimeTest, RefusesMissingConfigFile) {
  Runtime runtime(options());
  std::string error;
  int exit_code = -1;
  EXPECT_FALSE(runtime.start(error, exit_code));
  EXPECT_EQ(exit_code, sentinel::app::kExitConfigInvalid);
  const json report = json::parse(error);
  EXPECT_EQ(report.at("ok"), false);
  ASSERT_FALSE(report.at("errors").empty());
  EXPECT_EQ(report.at("errors").at(0).at("code"), "io_error");
}

TEST_F(RuntimeTest, ReportsMissingUrlEnvCameraAsFailedAndKeepsRunning) {
  json document = runtime_config_document(false);
  json env_camera = document["cameras"].at(0);
  env_camera["id"] = "cam_env";
  env_camera["name"] = "Missing env camera";
  env_camera["stream"].erase("url");
  env_camera["stream"]["url_env"] = "SENTINEL_RUNTIME_TEST_MISSING_URL";
  document["cameras"].push_back(env_camera);
  write_config(document);

  RuntimeOptions opts = options();
  opts.env_lookup = [](std::string_view name) {
    return name == "SENTINEL_MISSING_OTHER" ? std::string("rtsp://x/y") : std::string{};
  };
  Runtime runtime(std::move(opts));
  std::string error;
  int exit_code = -1;
  ASSERT_TRUE(runtime.start(error, exit_code)) << error;

  auto opened = Database::open(data_dir_ / "sentinel.db");
  ASSERT_TRUE(opened.ok()) << opened.error().describe();
  Database reader = std::move(opened.value());
  HealthRepo repo(reader);
  CameraHealthRow row;
  bool failed = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    auto fetched = repo.get("cam_env");
    if (fetched.ok() && fetched.value().has_value() && fetched.value()->state == "failed") {
      row = *fetched.value();
      failed = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  ASSERT_TRUE(failed);
  ASSERT_TRUE(row.last_error.has_value());
  EXPECT_NE(row.last_error->find("SENTINEL_RUNTIME_TEST_MISSING_URL"), std::string::npos);
  EXPECT_EQ(runtime.metrics().counter("frames_decoded", {{"camera_id", "cam_env"}}), 0);
  EXPECT_TRUE(runtime.running());

  reader.close();
  runtime.stop();
  EXPECT_FALSE(runtime.running());
}
