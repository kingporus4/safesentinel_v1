#pragma once

// Shared helpers for Phase 5 API integration tests (not a shipped header).

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "core/config.hpp"
#include "core/crypto.hpp"
#include "core/result.hpp"
#include "core/time.hpp"
#include "store/alert_repo.hpp"
#include "store/event_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"
#include "store/system_event_repo.hpp"

namespace api_test {

using nlohmann::json;

inline std::string read_file(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

inline void write_file(const std::filesystem::path& path, std::string_view data) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream.write(data.data(), static_cast<std::streamsize>(data.size()));
}

inline std::filesystem::path fixture_video_path() {
  return std::filesystem::path(SENTINEL_SOURCE_DIR) / "tests" / "fixtures" / "video" /
         "sample_160x90_10fps.mp4";
}

inline std::filesystem::path tiny_model_path() {
  return std::filesystem::path(SENTINEL_SOURCE_DIR) / "tests" / "fixtures" / "models" /
         "tiny_dfine_contract.onnx";
}

inline std::string tiny_model_sha256() {
  return sentinel::core::crypto::sha256_hex(read_file(tiny_model_path()));
}

inline std::filesystem::path repo_web_root() {
  return std::filesystem::path(SENTINEL_SOURCE_DIR) / "web";
}

class TempDir {
 public:
  explicit TempDir(const std::string& tag) {
    std::random_device device;
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() / ("sentinel_" + tag + "_" +
                                                      std::to_string(stamp) + "_" +
                                                      std::to_string(device()));
    std::filesystem::create_directories(path_);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

// Real HTTP mock server for Telegram Bot API / webhook endpoints.
class MockWebhook {
 public:
  struct Captured {
    std::string path;
    std::string body;
    std::map<std::string, std::string> headers;
  };

  MockWebhook() {
    server_.Post(R"(/.*)", [this](const httplib::Request& req, httplib::Response& res) {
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

  std::string url(const std::string& path = "/hook") const {
    return "http://127.0.0.1:" + std::to_string(port_) + path;
  }

  std::vector<Captured> requests() {
    std::lock_guard<std::mutex> lock(mutex_);
    return requests_;
  }

  bool wait_for_count(std::size_t count, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, timeout, [&] { return requests_.size() >= count; });
  }

 private:
  httplib::Server server_;
  int port_ = 0;
  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::vector<Captured> requests_;
};

inline json load_example_config() {
  const auto path =
      std::filesystem::path(SENTINEL_SOURCE_DIR) / "configs" / "sentinel.example.json";
  auto loaded = sentinel::core::config::load_and_validate(path);
  if (!loaded) {
    throw std::runtime_error("example config invalid: " + loaded.error().describe());
  }
  return loaded.value();
}

// Site configuration used by API tests: optional single camera "cam_1" using
// the tiny contract model and fixture video, one zone, one rule bound to the
// "webhook_erp" channel.
inline json make_api_test_document(const std::string& webhook_url,
                                   const std::string& site_name = "API Test Site",
                                   bool camera_enabled = false) {
  json document = load_example_config();
  document["site"]["name"] = site_name;
  document["site"]["timezone"] = "UTC";
  document["site"].erase("shifts");
  document["schedules"] = json::array();
  document["models"] = json::object();
  const std::filesystem::path model = tiny_model_path();
  document["models"]["tiny_contract"] = json{
      {"path", model.string()},
      {"sha256", tiny_model_sha256()},
      {"family", "dfine"},
      {"input_name", "images"},
      {"input_size", json::array({64, 64})},
      {"color_order", "rgb"},
      {"normalization", "scale_0_1"},
      {"layout", "nchw"},
      {"dtype", "float32"},
      {"license", "test-only"},
      {"source", "fixture"},
      {"class_map", json{{"0", "person"}, {"2", "car"}}}};
  document["runtime"]["inference"] = json{
      {"model_id", "tiny_contract"},
      {"workers", 1},
      {"intra_op_threads", 1},
      {"inter_op_threads", 1},
      {"confidence_threshold", json{{"default", 0.35}}},
      {"min_box_width_norm", json{{"default", 0.0}}}};
  document["runtime"]["motion_gate"] = json{{"enabled", false}};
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
  const std::filesystem::path video = fixture_video_path();
  const json zone = json{
      {"id", "loading_bay_2"},
      {"name", "Loading Bay 2"},
      {"polygon", json::array({json::array({0.4, 0.3}), json::array({0.9, 0.3}),
                               json::array({0.9, 0.9}), json::array({0.4, 0.9})})}};
  const json rule = json{
      {"id", "r_after_hours_bay2"},
      {"name", "After-hours intrusion in Loading Bay 2"},
      {"type", "zone_presence"},
      {"enabled", true},
      {"severity", "high"},
      {"zones", json::array({"loading_bay_2"})},
      {"target_classes", json::array({"person"})},
      {"schedule", "always"},
      {"params", json{{"min_dwell_seconds", 3}}},
      {"persistence", json{{"min_hits", 1}, {"window_seconds", 2.0}, {"release_seconds", 1.5}}},
      {"cooldown", json{{"seconds", 60}, {"scope", "zone"}}},
      {"notify", json::array({"webhook_erp"})}};
  const json camera = json{
      {"id", "cam_1"},
      {"name", "Gate Camera"},
      {"enabled", camera_enabled},
      {"stream", json{{"url", video.string()},
                      {"transport", "tcp"},
                      {"analysis_width", 160},
                      {"analysis_height", 120},
                      {"stall_timeout_seconds", 3},
                      {"reconnect_backoff_seconds", json::array({0.2})}}},
      {"privacy_masks", json::array()},
      {"zones", json::array({zone})},
      {"rules", json::array({rule})}};
  document["cameras"] = json::array({camera});
  document["alert_channels"] = json{{"webhook_erp",
                                     json{{"type", "webhook"},
                                          {"url", webhook_url},
                                          {"secret", "super-secret-value"},
                                          {"min_severity", "medium"},
                                          {"notify_on_close", false},
                                          {"send_clip_followup", false},
                                          {"include_snapshot_base64", false}}}};
  document["retention"] = json{{"events_days", 365},
                               {"audit_days", 365},
                               {"logs_days", 30},
                               {"baseline_days", 400}};
  return document;
}

inline sentinel::store::EventRecord make_event(const std::string& id, const std::string& camera_id,
                                               const std::string& rule_id,
                                               const std::string& started_utc,
                                               const std::string& severity = "high") {
  sentinel::store::EventRecord event;
  event.id = id;
  event.camera_id = camera_id;
  event.zone_id = "loading_bay_2";
  event.rule_id = rule_id;
  event.rule_name = "After-hours intrusion in Loading Bay 2";
  event.rule_type = "zone_presence";
  event.severity = severity;
  event.reason = "person inside loading_bay_2 for 4.2s";
  event.started_at_utc = started_utc;
  event.subjects_json = R"json([{"track_id":7,"class":"person"}])json";
  event.metrics_json = R"({"dwell_seconds":4.2,"zone_id":"loading_bay_2"})";
  event.created_at_utc = started_utc;
  event.updated_at_utc = started_utc;
  return event;
}

// Seeds events, evidence files and alert outbox rows through a direct DB
// connection (used before runtime.start()).
inline void seed_database(const std::filesystem::path& data_dir) {
  std::filesystem::create_directories(data_dir);
  auto opened = sentinel::store::Database::open(data_dir / "sentinel.db");
  if (!opened) {
    throw std::runtime_error("cannot open test DB: " + opened.error().describe());
  }
  sentinel::store::Database db = std::move(opened.value());
  if (!sentinel::store::migrate(db)) {
    throw std::runtime_error("cannot migrate test DB");
  }
  sentinel::store::EventRepo events(db);
  sentinel::store::AlertRepo alerts(db);
  const std::int64_t now = sentinel::core::utc_now_ms();
  const auto utc = [](std::int64_t ms) { return sentinel::core::format_utc_ms(ms); };

  // evt_alpha: recent high-severity unreviewed event with snapshot + clip.
  auto alpha = make_event("evt_alpha", "cam_1", "r_after_hours_bay2", utc(now - 2 * 3600'000LL));
  alpha.snapshot_path = "snapshots/2026/01/01/evt_alpha.jpg";
  alpha.clip_path = "clips/2026/01/01/evt_alpha.mp4";
  alpha.clip_status = "ready";
  alpha.event_state = "closed";
  alpha.closed_at_utc = utc(now - 3600'000LL);
  if (!events.insert(alpha)) {
    throw std::runtime_error("cannot seed evt_alpha");
  }
  // evt_beta: recent low-severity confirmed event.
  auto beta = make_event("evt_beta", "cam_1", "r_after_hours_bay2", utc(now - 3 * 3600'000LL),
                         "low");
  beta.event_state = "closed";
  beta.closed_at_utc = utc(now - 2 * 3600'000LL);
  if (!events.insert(beta)) {
    throw std::runtime_error("cannot seed evt_beta");
  }
  if (!events.set_operator_status("evt_beta", "confirmed", utc(now - 2 * 3600'000LL), "alice",
                                  utc(now - 2 * 3600'000LL))) {
    throw std::runtime_error("cannot confirm evt_beta");
  }
  // evt_gamma: unreviewed event 3 days old (outside the guard 24h window).
  auto gamma = make_event("evt_gamma", "cam_1", "r_after_hours_bay2",
                          utc(now - 3 * 86'400'000LL), "medium");
  gamma.event_state = "closed";
  gamma.closed_at_utc = utc(now - 3 * 86'400'000LL + 5000);
  if (!events.insert(gamma)) {
    throw std::runtime_error("cannot seed evt_gamma");
  }
  // evt_evil: path traversal attempt in the snapshot path (old + reviewed so
  // it never appears in the Guard 24h alert window).
  auto evil = make_event("evt_evil", "cam_1", "r_after_hours_bay2",
                         utc(now - 5 * 86'400'000LL));
  evil.snapshot_path = "../outside.jpg";
  evil.event_state = "closed";
  evil.closed_at_utc = utc(now - 5 * 86'400'000LL + 5000);
  if (!events.insert(evil)) {
    throw std::runtime_error("cannot seed evt_evil");
  }
  if (!events.set_operator_status("evt_evil", "confirmed", utc(now - 5 * 86'400'000LL), "alice",
                                  utc(now - 5 * 86'400'000LL))) {
    throw std::runtime_error("cannot confirm evt_evil");
  }

  write_file(data_dir / "snapshots/2026/01/01/evt_alpha.jpg",
             std::string("\xFF\xD8\xFF\xE0", 4) + "SNAPSHOT-DATA");
  write_file(data_dir / "clips/2026/01/01/evt_alpha.mp4",
             std::string("MP4CLIP-0123456789", 19) + std::string(200, 'x'));

  sentinel::store::AlertRecord failed_alert;
  failed_alert.event_id = "evt_alpha";
  failed_alert.channel_id = "webhook_erp";
  failed_alert.purpose = "alert";
  failed_alert.idempotency_key = "evt_alpha:webhook_erp:alert";
  failed_alert.status = "pending";
  failed_alert.next_attempt_at_utc = utc(now + 86'400'000LL);
  failed_alert.created_at_utc = utc(now);
  failed_alert.updated_at_utc = utc(now);
  if (!alerts.enqueue(failed_alert)) {
    throw std::runtime_error("cannot seed alert");
  }
  sentinel::store::SystemEventRepo system_events(db);
  sentinel::store::SystemEventRecord notice;
  notice.ts_utc = utc(now - 5 * 60'000LL);
  notice.level = "warn";
  notice.component = "evidence";
  notice.code = "disk_warn";
  notice.message = "Evidence disk usage is above the warning level";
  notice.detail_json = R"({"disk_usage_ratio":0.85})";
  if (!system_events.insert(notice)) {
    throw std::runtime_error("cannot seed system event");
  }
  (void)db.close();
}

struct Reply {
  int status = 0;
  std::string body;
  std::vector<std::pair<std::string, std::string>> headers;

  [[nodiscard]] std::string header(std::string_view name) const {
    for (const auto& [key, value] : headers) {
      if (key.size() == name.size()) {
        bool equal = true;
        for (std::size_t i = 0; i < key.size(); ++i) {
          const auto a = static_cast<unsigned char>(key[i]);
          const auto b = static_cast<unsigned char>(name[i]);
          const auto la = (a >= 'A' && a <= 'Z') ? static_cast<unsigned char>(a - 'A' + 'a') : a;
          const auto lb = (b >= 'A' && b <= 'Z') ? static_cast<unsigned char>(b - 'A' + 'a') : b;
          if (la != lb) {
            equal = false;
            break;
          }
        }
        if (equal) {
          return value;
        }
      }
    }
    return {};
  }

  [[nodiscard]] std::vector<std::string> all_headers(std::string_view name) const {
    std::vector<std::string> out;
    for (const auto& [key, value] : headers) {
      if (key.size() == name.size()) {
        bool equal = true;
        for (std::size_t i = 0; i < key.size(); ++i) {
          const auto a = static_cast<unsigned char>(key[i]);
          const auto b = static_cast<unsigned char>(name[i]);
          const auto la = (a >= 'A' && a <= 'Z') ? static_cast<unsigned char>(a - 'A' + 'a') : a;
          const auto lb = (b >= 'A' && b <= 'Z') ? static_cast<unsigned char>(b - 'A' + 'a') : b;
          if (la != lb) {
            equal = false;
            break;
          }
        }
        if (equal) {
          out.push_back(value);
        }
      }
    }
    return out;
  }

  [[nodiscard]] json json_body() const {
    try {
      return json::parse(body);
    } catch (const std::exception&) {
      return json::object();
    }
  }
};

// Minimal cookie-aware HTTP client session (manual cookie jar + CSRF header).
class HttpSession {
 public:
  HttpSession(const std::string& host, int port) : client_(host, port) {
    client_.set_connection_timeout(5);
    client_.set_read_timeout(20);
    client_.set_write_timeout(20);
  }

  std::string session_cookie;
  std::string csrf_cookie;
  std::string csrf_header;

  httplib::Client& client() { return client_; }

  Reply request(const std::string& method, const std::string& path,
                const std::string& body = {}, const std::string& content_type = "application/json",
                bool use_auth = true, bool use_csrf = true) {
    httplib::Headers headers;
    if (use_auth && !session_cookie.empty()) {
      std::string cookie = "safe_sentinel_session=" + session_cookie;
      if (!csrf_cookie.empty()) {
        cookie += "; safe_sentinel_csrf=" + csrf_cookie;
      }
      headers.emplace("Cookie", cookie);
    }
    if (use_csrf && !csrf_header.empty() && method != "GET" && method != "HEAD") {
      headers.emplace("X-CSRF-Token", csrf_header);
    }
    httplib::Result result(nullptr, httplib::Error::Unknown);
    if (method == "GET") {
      result = client_.Get(path, headers);
    } else if (method == "POST") {
      result = client_.Post(path, headers, body, content_type);
    } else if (method == "PUT") {
      result = client_.Put(path, headers, body, content_type);
    } else if (method == "PATCH") {
      result = client_.Patch(path, headers, body, content_type);
    } else if (method == "DELETE") {
      result = client_.Delete(path, headers, body, content_type);
    }
    Reply reply;
    if (!result) {
      reply.status = -1;
      reply.body = std::string("transport error: ") + httplib::to_string(result.error());
      return reply;
    }
    reply.status = result->status;
    reply.body = result->body;
    for (const auto& [key, value] : result->headers) {
      reply.headers.emplace_back(key, value);
    }
    for (const std::string& cookie : reply.all_headers("Set-Cookie")) {
      const std::size_t equals = cookie.find('=');
      if (equals == std::string::npos) {
        continue;
      }
      const std::string name = cookie.substr(0, equals);
      std::string value = cookie.substr(equals + 1);
      const std::size_t semicolon = value.find(';');
      if (semicolon != std::string::npos) {
        value.resize(semicolon);
      }
      const bool expired = cookie.find("Max-Age=0") != std::string::npos;
      if (name == "safe_sentinel_session") {
        session_cookie = expired ? "" : value;
      } else if (name == "safe_sentinel_csrf") {
        csrf_cookie = expired ? "" : value;
      }
    }
    return reply;
  }

  Reply get(const std::string& path, bool use_auth = true) {
    return request("GET", path, {}, "application/json", use_auth, false);
  }
  Reply post(const std::string& path, const json& body, bool use_auth = true,
             bool use_csrf = true) {
    return request("POST", path, body.dump(), "application/json", use_auth, use_csrf);
  }
  Reply put(const std::string& path, const json& body, bool use_auth = true,
            bool use_csrf = true) {
    return request("PUT", path, body.dump(), "application/json", use_auth, use_csrf);
  }
  Reply patch(const std::string& path, const json& body, bool use_auth = true,
              bool use_csrf = true) {
    return request("PATCH", path, body.dump(), "application/json", use_auth, use_csrf);
  }
  Reply del(const std::string& path, bool use_auth = true, bool use_csrf = true) {
    return request("DELETE", path, {}, "application/json", use_auth, use_csrf);
  }

  Reply setup(const std::string& token, const std::string& username, const std::string& password,
              const json& extra = json::object()) {
    json body = extra;
    body["token"] = token;
    body["username"] = username;
    body["password"] = password;
    return post("/api/setup", body, /*use_auth=*/false, /*use_csrf=*/false);
  }

  Reply login(const std::string& username, const std::string& password) {
    const Reply reply = post("/api/auth/login", json{{"username", username},
                                                     {"password", password}},
                             /*use_auth=*/false, /*use_csrf=*/false);
    if (reply.status == 200) {
      const json body = reply.json_body();
      csrf_header = body.value("csrf_token", std::string{});
    }
    return reply;
  }

 private:
  httplib::Client client_;
};

inline std::string basic_auth_cookie(const std::string& token) {
  return "safe_sentinel_session=" + token;
}

}  // namespace api_test
