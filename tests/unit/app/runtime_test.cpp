#include "app/runtime.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "alert/alert_payload.hpp"
#include "app/cli.hpp"
#include "core/config.hpp"
#include "core/metrics.hpp"
#include "store/alert_repo.hpp"
#include "store/event_repo.hpp"
#include "store/health_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"
#include "store/system_event_repo.hpp"
#include "vision/detector_model.hpp"

using nlohmann::json;
using sentinel::app::Runtime;
using sentinel::app::RuntimeOptions;
using sentinel::store::AlertRepo;
using sentinel::store::CameraHealthRow;
using sentinel::store::Database;
using sentinel::store::EventRepo;
using sentinel::store::HealthRepo;
using sentinel::store::SystemEventRepo;

namespace {

std::string fixture_video() {
  return (std::filesystem::path(SENTINEL_SOURCE_DIR) / "tests" / "fixtures" / "video" /
          "sample_160x90_10fps.mp4")
      .string();
}

std::string tiny_model_path() {
  return (std::filesystem::path(SENTINEL_SOURCE_DIR) / "tests" / "fixtures" / "models" /
          "tiny_dfine_contract.onnx")
      .string();
}

std::string sha256_of(const std::filesystem::path& path) {
  std::string error;
  const std::string hash = sentinel::vision::DetectorModel::sha256_file_hex(path, error);
  EXPECT_TRUE(error.empty()) << error;
  return hash;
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
  const std::filesystem::path tiny_path = tiny_model_path();
  document["models"] = json::object();
  document["models"]["tiny_contract"] = json{
      {"path", tiny_path.string()},
      {"sha256", sha256_of(tiny_path)},
      {"family", "dfine"},
      {"input_name", "images"},
      {"input_size", json::array({64, 64})},
      {"color_order", "rgb"},
      {"normalization", "scale_0_1"},
      {"layout", "nchw"},
      {"dtype", "float32"},
      {"license", "test-only"},
      {"class_map", json{{"0", "person"}, {"2", "car"}}}};
  document["runtime"]["inference"] = json{
      {"model_id", "tiny_contract"},
      {"workers", 1},
      {"intra_op_threads", 1},
      {"inter_op_threads", 1},
      {"confidence_threshold", json{{"default", 0.35}}},
      {"min_box_width_norm", json{{"default", 0.0}}}};
  document["runtime"]["motion_gate"] = json{{"enabled", false}};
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

TEST_F(RuntimeTest, PersistsRuleEventsThroughPipeline) {
  json document = runtime_config_document(false);
  json& camera = document["cameras"][0];
  camera["zones"] = json::array({json{
      {"id", "right_bay"},
      {"name", "Right bay"},
      {"polygon", json::array({json::array({0.4, 0.3}), json::array({0.9, 0.3}),
                               json::array({0.9, 0.9}), json::array({0.4, 0.9})})}}});
  camera["rules"] = json::array({json{
      {"id", "r_after_hours"},
      {"name", "After-hours presence"},
      {"type", "zone_presence"},
      {"enabled", true},
      {"severity", "high"},
      {"zones", json::array({"right_bay"})},
      {"target_classes", json::array({"person"})},
      {"schedule", "always"},
      {"params", json{{"min_dwell_seconds", 0.0}}},
      {"persistence", json{{"min_hits", 1}, {"window_seconds", 2.0}, {"release_seconds", 1.5}}},
      {"cooldown", json{{"seconds", 60}, {"scope", "zone"}}},
      {"notify", json::array()}}});
  camera["privacy_masks"] = json::array();
  document["runtime"]["evidence"] = json{{"pre_seconds", 1.0},
                                         {"post_seconds", 1.0},
                                         {"max_clip_seconds", 4.0},
                                         {"jpeg_quality", 80},
                                         {"max_width", 640},
                                         {"overlay", true},
                                         {"retention_days", 30},
                                         {"max_storage_gb", 1.0},
                                         {"disk_warn_ratio", 0.99},
                                         {"disk_critical_ratio", 1.0}};
  write_config(document);

  Runtime runtime(options());
  std::string error;
  int exit_code = -1;
  ASSERT_TRUE(runtime.start(error, exit_code)) << error;

  auto opened = Database::open(data_dir_ / "sentinel.db");
  ASSERT_TRUE(opened.ok()) << opened.error().describe();
  Database reader = std::move(opened.value());
  EventRepo events_repo(reader);
  std::vector<sentinel::store::EventRecord> events;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (std::chrono::steady_clock::now() < deadline) {
    auto listed = events_repo.list_by_camera("cam1");
    if (listed.ok() && !listed.value().empty()) {
      events = listed.value();
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  ASSERT_FALSE(events.empty());
  EXPECT_EQ(events[0].camera_id, "cam1");
  EXPECT_EQ(events[0].rule_id, "r_after_hours");
  EXPECT_EQ(events[0].rule_name, "After-hours presence");
  EXPECT_EQ(events[0].rule_type, "zone_presence");
  EXPECT_EQ(events[0].zone_id, "right_bay");
  EXPECT_EQ(events[0].severity, "high");
  EXPECT_EQ(events[0].event_state, "active");
  EXPECT_EQ(events[0].model_id, "tiny_contract");
  ASSERT_TRUE(events[0].reason.has_value());
  ASSERT_TRUE(events[0].metrics_json.has_value());
  const json metrics = json::parse(*events[0].metrics_json);
  EXPECT_TRUE(metrics.contains("dwell_seconds"));
  EXPECT_TRUE(metrics.contains("zone_id"));
  ASSERT_TRUE(events[0].started_at_local.has_value());
  EXPECT_NE(events[0].started_at_local->find("+05:30"), std::string::npos);

  // Phase 4: the confirmed event must receive a snapshot and a finalized clip.
  std::string snapshot_rel;
  std::string clip_rel;
  std::string clip_status;
  const auto clip_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (std::chrono::steady_clock::now() < clip_deadline) {
    auto current = events_repo.get(events[0].id);
    if (current.ok() && current.value().has_value()) {
      clip_status = current.value()->clip_status;
      if (current.value()->snapshot_path.has_value()) {
        snapshot_rel = *current.value()->snapshot_path;
      }
      if (current.value()->clip_path.has_value()) {
        clip_rel = *current.value()->clip_path;
      }
      if (clip_status == "ready" || clip_status == "failed" ||
          clip_status == "skipped_disk_pressure") {
        break;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  EXPECT_EQ(clip_status, "ready");
  ASSERT_FALSE(snapshot_rel.empty());
  ASSERT_FALSE(clip_rel.empty());
  EXPECT_EQ(snapshot_rel.rfind("snapshots/", 0), 0U) << snapshot_rel;
  EXPECT_EQ(clip_rel.rfind("clips/", 0), 0U) << clip_rel;
  const auto snapshot_file = data_dir_ / snapshot_rel;
  const auto clip_file = data_dir_ / clip_rel;
  ASSERT_TRUE(std::filesystem::exists(snapshot_file));
  ASSERT_TRUE(std::filesystem::exists(clip_file));
  EXPECT_GT(std::filesystem::file_size(snapshot_file), 500U);
  EXPECT_GT(std::filesystem::file_size(clip_file), 500U);
  reader.close();

  runtime.stop();
  runtime.stop();
  auto reopened = Database::open(data_dir_ / "sentinel.db");
  ASSERT_TRUE(reopened.ok()) << reopened.error().describe();
  EventRepo final_repo(reopened.value());
  const auto listed = final_repo.list_by_camera("cam1");
  ASSERT_TRUE(listed.ok()) << listed.error().describe();
  ASSERT_FALSE(listed.value().empty());
  EXPECT_EQ(listed.value()[0].event_state, "closed");
  ASSERT_TRUE(listed.value()[0].closed_at_utc.has_value());
  EXPECT_EQ(listed.value()[0].clip_status, "ready");
  ASSERT_TRUE(listed.value()[0].clip_path.has_value());
  EXPECT_TRUE(std::filesystem::exists(data_dir_ / *listed.value()[0].clip_path));
  (void)reopened.value().close();
}

namespace {

struct MockWebhook {
  struct Captured {
    std::string path;
    std::string body;
    std::map<std::string, std::string> headers;
  };

  MockWebhook() {
    server_.Post("/hook", [this](const httplib::Request& req, httplib::Response& res) {
      Captured captured;
      captured.path = req.path;
      captured.body = req.body;
      for (const auto& [name, value] : req.headers) {
        captured.headers[name] = value;
      }
      {
        std::lock_guard<std::mutex> lock(mutex_);
        requests_.push_back(std::move(captured));
      }
      res.status = 200;
      res.set_content(R"({"ok":true})", "application/json");
      cv_.notify_all();
    });
    port_ = server_.bind_to_any_port("127.0.0.1");
    thread_ = std::thread([this] { server_.listen_after_bind(); });
    server_.wait_until_ready();
  }
  ~MockWebhook() {
    server_.stop();
    if (thread_.joinable()) {
      thread_.join();
    }
  }
  MockWebhook(const MockWebhook&) = delete;
  MockWebhook& operator=(const MockWebhook&) = delete;

  std::string url() const { return "http://127.0.0.1:" + std::to_string(port_) + "/hook"; }

  std::vector<Captured> snapshot() {
    std::lock_guard<std::mutex> lock(mutex_);
    return requests_;
  }

  bool wait_for_purpose(const std::string& purpose, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, timeout, [&] {
      for (const auto& request : requests_) {
        try {
          if (json::parse(request.body).value("purpose", std::string{}) == purpose) {
            return true;
          }
        } catch (const std::exception&) {
        }
      }
      return false;
    });
  }

  httplib::Server server_;
  int port_ = 0;
  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::vector<Captured> requests_;
};

std::string webhook_header(const MockWebhook::Captured& captured, std::string_view name) {
  for (const auto& [header_name, header_value] : captured.headers) {
    if (header_name.size() != name.size()) {
      continue;
    }
    bool equal = true;
    for (std::size_t i = 0; i < name.size(); ++i) {
      const unsigned char a = static_cast<unsigned char>(header_name[i]);
      const unsigned char b = static_cast<unsigned char>(name[i]);
      const auto lower = [](unsigned char ch) {
        return (ch >= 'A' && ch <= 'Z') ? static_cast<unsigned char>(ch - 'A' + 'a') : ch;
      };
      if (lower(a) != lower(b)) {
        equal = false;
        break;
      }
    }
    if (equal) {
      return header_value;
    }
  }
  return {};
}

std::string read_prefix(const std::filesystem::path& path, std::size_t count) {
  std::ifstream stream(path, std::ios::binary);
  std::string data(count, '\0');
  stream.read(data.data(), static_cast<std::streamsize>(count));
  data.resize(static_cast<std::size_t>(stream.gcount()));
  return data;
}

}  // namespace

TEST_F(RuntimeTest, DeliversEvidenceAndMockWebhookAlertsAcrossRestart) {
  MockWebhook webhook;
  json document = runtime_config_document(false);
  json& camera = document["cameras"][0];
  camera["zones"] = json::array({json{
      {"id", "right_bay"},
      {"name", "Right bay"},
      {"polygon", json::array({json::array({0.4, 0.3}), json::array({0.9, 0.3}),
                               json::array({0.9, 0.9}), json::array({0.4, 0.9})})}}});
  camera["rules"] = json::array({json{
      {"id", "r_after_hours"},
      {"name", "After-hours presence"},
      {"type", "zone_presence"},
      {"enabled", true},
      {"severity", "high"},
      {"zones", json::array({"right_bay"})},
      {"target_classes", json::array({"person"})},
      {"schedule", "always"},
      {"params", json{{"min_dwell_seconds", 0.0}}},
      {"persistence", json{{"min_hits", 1}, {"window_seconds", 2.0}, {"release_seconds", 1.5}}},
      {"cooldown", json{{"seconds", 60}, {"scope", "zone"}}},
      {"notify", json::array({"webhook_erp"})}}});
  camera["privacy_masks"] = json::array();
  document["runtime"]["evidence"] = json{{"pre_seconds", 1.0},
                                         {"post_seconds", 1.0},
                                         {"max_clip_seconds", 4.0},
                                         {"jpeg_quality", 80},
                                         {"max_width", 640},
                                         {"overlay", true},
                                         {"retention_days", 30},
                                         {"max_storage_gb", 1.0},
                                         {"disk_warn_ratio", 0.99},
                                         {"disk_critical_ratio", 1.0}};
  document["alert_channels"] = json{{"webhook_erp",
                                     json{{"type", "webhook"},
                                          {"url", webhook.url()},
                                          {"secret", "s3cret"},
                                          {"min_severity", "low"},
                                          {"attach_snapshot", true},
                                          {"send_clip_followup", true},
                                          {"notify_on_close", true},
                                          {"include_snapshot_base64", true}}}};
  write_config(document);

  Runtime runtime(options());
  std::string error;
  int exit_code = -1;
  ASSERT_TRUE(runtime.start(error, exit_code)) << error;
  ASSERT_TRUE(webhook.wait_for_purpose("clip_ready", std::chrono::seconds(20)));
  runtime.stop();

  const auto requests = webhook.snapshot();
  bool saw_alert = false;
  bool saw_clip_ready = false;
  std::string event_id;
  for (const auto& request : requests) {
    const json payload = json::parse(request.body);
    const std::string purpose = payload.value("purpose", std::string{});
    const std::string timestamp = webhook_header(request, "X-SafeSentinel-Timestamp");
    ASSERT_FALSE(timestamp.empty());
    EXPECT_EQ(webhook_header(request, "X-SafeSentinel-Signature"),
              sentinel::alert::build_webhook_signature("s3cret", timestamp, request.body));
    if (purpose == "alert") {
      saw_alert = true;
      event_id = payload.at("event_id").get<std::string>();
      EXPECT_EQ(payload.at("site"), "North Logistics Yard");
      EXPECT_EQ(payload.at("camera_id"), "cam1");
      EXPECT_EQ(payload.at("rule_id"), "r_after_hours");
      EXPECT_EQ(payload.at("severity"), "high");
      const std::string snapshot_rel = payload.at("evidence").at("snapshot").get<std::string>();
      EXPECT_EQ(snapshot_rel.rfind("snapshots/", 0), 0U) << snapshot_rel;
      EXPECT_FALSE(payload.at("evidence").at("snapshot_base64").get<std::string>().empty());
      const auto snapshot_file = data_dir_ / snapshot_rel;
      ASSERT_TRUE(std::filesystem::exists(snapshot_file));
      EXPECT_EQ(read_prefix(snapshot_file, 2), std::string("\xFF\xD8", 2));
    } else if (purpose == "clip_ready") {
      saw_clip_ready = true;
      const std::string clip_rel = payload.at("evidence").at("clip").get<std::string>();
      EXPECT_EQ(clip_rel.rfind("clips/", 0), 0U) << clip_rel;
      const auto clip_file = data_dir_ / clip_rel;
      ASSERT_TRUE(std::filesystem::exists(clip_file));
      EXPECT_GT(std::filesystem::file_size(clip_file), 500U);
    }
  }
  EXPECT_TRUE(saw_alert);
  EXPECT_TRUE(saw_clip_ready);
  ASSERT_FALSE(event_id.empty());

  {
    auto opened = Database::open(data_dir_ / "sentinel.db");
    ASSERT_TRUE(opened.ok()) << opened.error().describe();
    EventRepo repo(opened.value());
    const auto stored = repo.get(event_id);
    ASSERT_TRUE(stored.ok() && stored.value().has_value());
    EXPECT_EQ(stored.value()->event_state, "closed");
    EXPECT_EQ(stored.value()->clip_status, "ready");
    EXPECT_TRUE(stored.value()->snapshot_path.has_value());
    EXPECT_TRUE(stored.value()->clip_path.has_value());
    EXPECT_TRUE(std::filesystem::exists(data_dir_ / *stored.value()->snapshot_path));
    EXPECT_TRUE(std::filesystem::exists(data_dir_ / *stored.value()->clip_path));
    EXPECT_TRUE(stored.value()->notified);
    (void)opened.value().close();
  }

  // Pending event_closed outbox rows survive the restart and are delivered.
  Runtime restarted(options());
  ASSERT_TRUE(restarted.start(error, exit_code)) << error;
  ASSERT_TRUE(webhook.wait_for_purpose("event_closed", std::chrono::seconds(15)));
  restarted.stop();
}

TEST_F(RuntimeTest, RecoversInterruptedStateAndDeliversPendingOutboxOnStartup) {
  MockWebhook webhook;
  json document = runtime_config_document(false);
  document["cameras"][0]["enabled"] = false;
  document["alert_channels"]["webhook_erp"] = json{{"type", "webhook"},
                                                   {"url", webhook.url()},
                                                   {"secret", "s3cret"},
                                                   {"min_severity", "low"}};
  write_config(document);

  // State left behind by a crashed previous run.
  std::filesystem::create_directories(data_dir_ / "tmp" / "event_evt_interrupted");
  std::ofstream(data_dir_ / "tmp" / "event_evt_interrupted" / "frame_000000.jpg") << "partial";
  std::filesystem::create_directories(data_dir_ / "clips" / "2026" / "01" / "01");
  std::ofstream(data_dir_ / "clips" / "2026" / "01" / "01" / "evt_interrupted.mp4.tmp")
      << "partial";
  {
    auto opened = Database::open(data_dir_ / "sentinel.db");
    ASSERT_TRUE(opened.ok()) << opened.error().describe();
    ASSERT_TRUE(migrate(opened.value()).ok());
    EventRepo events(opened.value());
    AlertRepo alerts(opened.value());
    sentinel::store::EventRecord event;
    event.id = "evt_interrupted";
    event.camera_id = "cam1";
    event.rule_id = "r_after_hours";
    event.rule_name = "After-hours presence";
    event.rule_type = "zone_presence";
    event.severity = "high";
    event.started_at_utc = "2026-01-01T00:00:00.000Z";
    event.updated_at_utc = "2026-01-01T00:00:05.000Z";
    event.created_at_utc = event.started_at_utc;
    ASSERT_TRUE(events.insert(event).ok());
    sentinel::store::AlertRecord alert;
    alert.event_id = "evt_interrupted";
    alert.channel_id = "webhook_erp";
    alert.purpose = "alert";
    alert.idempotency_key = "evt_interrupted:webhook_erp:alert";
    alert.status = "pending";
    alert.next_attempt_at_utc = "2026-01-01T00:00:00.000Z";
    alert.created_at_utc = event.created_at_utc;
    alert.updated_at_utc = event.updated_at_utc;
    ASSERT_TRUE(alerts.enqueue(alert).ok());
    (void)opened.value().close();
  }

  Runtime runtime(options());
  std::string error;
  int exit_code = -1;
  ASSERT_TRUE(runtime.start(error, exit_code)) << error;
  ASSERT_TRUE(webhook.wait_for_purpose("alert", std::chrono::seconds(10)));
  runtime.stop();

  EXPECT_FALSE(std::filesystem::exists(data_dir_ / "tmp" / "event_evt_interrupted"));
  EXPECT_FALSE(std::filesystem::exists(
      data_dir_ / "clips" / "2026" / "01" / "01" / "evt_interrupted.mp4.tmp"));

  const auto requests = webhook.snapshot();
  ASSERT_FALSE(requests.empty());
  const json payload = json::parse(requests.front().body);
  EXPECT_EQ(payload.at("event_id"), "evt_interrupted");
  EXPECT_EQ(payload.at("event_state"), "closed");
  EXPECT_EQ(payload.at("evidence").at("clip_status"), "failed");

  auto opened = Database::open(data_dir_ / "sentinel.db");
  ASSERT_TRUE(opened.ok()) << opened.error().describe();
  EventRepo events(opened.value());
  const auto stored = events.get("evt_interrupted");
  ASSERT_TRUE(stored.ok() && stored.value().has_value());
  EXPECT_EQ(stored.value()->event_state, "closed");
  EXPECT_EQ(stored.value()->clip_status, "failed");
  ASSERT_TRUE(stored.value()->closed_at_utc.has_value());
  EXPECT_EQ(*stored.value()->closed_at_utc, "2026-01-01T00:00:05.000Z");
  sentinel::store::SystemEventRepo system(opened.value());
  const auto system_events = system.list_recent(10);
  ASSERT_TRUE(system_events.ok());
  bool saw_restart = false;
  bool saw_interrupted = false;
  for (const auto& record : system_events.value()) {
    if (record.code == "closed_by_restart") {
      saw_restart = true;
    }
    if (record.code == "interrupted_clips") {
      saw_interrupted = true;
    }
  }
  EXPECT_TRUE(saw_restart);
  EXPECT_TRUE(saw_interrupted);
  AlertRepo alerts(opened.value());
  const auto rows = alerts.list_by_event("evt_interrupted");
  ASSERT_TRUE(rows.ok() && rows.value().size() == 1U);
  EXPECT_EQ(rows.value()[0].status, "sent");
  (void)opened.value().close();
}
