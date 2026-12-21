#include "alert/alert_dispatcher.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "alert/alert_payload.hpp"
#include "core/time.hpp"
#include "store/alert_repo.hpp"
#include "store/event_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"

namespace {

using nlohmann::json;
using sentinel::alert::AlertDispatcher;
using sentinel::alert::AlertDispatcherOptions;
using sentinel::alert::build_webhook_signature;
using sentinel::alert::parse_alert_runtime_config;
using sentinel::store::AlertRecord;
using sentinel::store::AlertRepo;
using sentinel::store::Database;
using sentinel::store::EventRecord;
using sentinel::store::EventRepo;
using sentinel::store::migrate;

constexpr std::int64_t kNoonMs = 1'767'268'800'000;  // 2026-01-01T12:00:00.000Z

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

struct UploadedFile {
  std::string filename;
  std::string content_type;
  std::string content;
};

struct CapturedRequest {
  std::string path;
  std::string body;
  std::string content_type;
  std::map<std::string, std::string> headers;
  std::map<std::string, std::string> fields;
  std::optional<UploadedFile> file;
};

// Real HTTP mock server (cpp-httplib) for Telegram Bot API and generic
// webhook endpoints; exercised by the platform HTTP client (WinHTTP/libcurl).
class MockServer {
 public:
  MockServer() {
    server_.Post(R"(/bot[^/]+/(sendPhoto|sendVideo|sendMessage))",
                 [this](const httplib::Request& req, httplib::Response& res) {
                   if (respond) {
                     respond(req, res);
                   }
                   handle(req, res, true);
                 });
    server_.Post("/hook", [this](const httplib::Request& req, httplib::Response& res) {
      if (respond) {
        respond(req, res);
      }
      handle(req, res, false);
    });
    port_ = server_.bind_to_any_port("127.0.0.1");
    thread_ = std::thread([this] { server_.listen_after_bind(); });
    server_.wait_until_ready();
  }

  ~MockServer() {
    server_.stop();
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  MockServer(const MockServer&) = delete;
  MockServer& operator=(const MockServer&) = delete;

  [[nodiscard]] int port() const { return port_; }
  [[nodiscard]] std::string base_url() const {
    return "http://127.0.0.1:" + std::to_string(port_);
  }

  std::vector<CapturedRequest> requests() {
    std::lock_guard<std::mutex> lock(mutex_);
    return requests_;
  }

  // Hook invoked before the default 200 response is written; can set
  // res.status / res.body / headers.
  std::function<void(const httplib::Request&, httplib::Response&)> respond;

 private:
  void handle(const httplib::Request& req, httplib::Response& res, bool telegram) {
    CapturedRequest captured;
    captured.path = req.path;
    captured.body = req.body;
    captured.content_type = req.get_header_value("Content-Type");
    for (const auto& [name, value] : req.headers) {
      captured.headers[name] = value;
    }
    if (req.is_multipart_form_data()) {
      for (const char* field : {"chat_id", "caption", "text"}) {
        if (req.form.has_field(field)) {
          captured.fields[field] = req.form.get_field(field);
        }
      }
      for (const char* file_field : {"photo", "video"}) {
        if (req.form.has_file(file_field)) {
          const auto file = req.form.get_file(file_field);
          captured.file = UploadedFile{file.filename, file.content_type, file.content};
        }
      }
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      requests_.push_back(std::move(captured));
    }
    if (res.status == 0) {
      res.status = 200;
    }
    if (res.body.empty()) {
      res.set_content(telegram ? R"({"ok":true,"result":{}})" : R"({"accepted":true})",
                      "application/json");
    }
  }

  httplib::Server server_;
  int port_ = 0;
  std::thread thread_;
  std::mutex mutex_;
  std::vector<CapturedRequest> requests_;
};

std::string header_or_empty(const CapturedRequest& request, std::string_view name) {
  const auto lower = [](std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
      if (ch >= 'A' && ch <= 'Z') {
        ch = static_cast<char>(ch - 'A' + 'a');
      }
    }
    return out;
  };
  const std::string expected = lower(name);
  for (const auto& [header_name, header_value] : request.headers) {
    if (lower(header_name) == expected) {
      return header_value;
    }
  }
  return {};
}

std::function<std::string(std::string_view)> env_from(std::map<std::string, std::string> values) {
  return [values = std::move(values)](std::string_view name) {
    const auto it = values.find(std::string(name));
    return it == values.end() ? std::string{} : it->second;
  };
}

void write_binary(const std::filesystem::path& path, std::string_view data) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream stream(path, std::ios::binary);
  stream.write(data.data(), static_cast<std::streamsize>(data.size()));
}

class AlertHttpIntegrationTest : public ::testing::Test {
 protected:
  AlertHttpIntegrationTest()
      : dir_("alert_http"),
        data_dir_(dir_.path() / "data"),
        db_path_(dir_.path() / "sentinel.db") {}

  void SetUp() override {
    std::filesystem::create_directories(data_dir_);
    auto opened = Database::open(db_path_);
    ASSERT_TRUE(opened.ok()) << opened.error().describe();
    db_ = std::make_unique<Database>(std::move(opened.value()));
    auto migrated = migrate(*db_);
    ASSERT_TRUE(migrated.ok()) << migrated.error().describe();
    event_repo_ = std::make_unique<EventRepo>(*db_);
    alert_repo_ = std::make_unique<AlertRepo>(*db_);
  }

  void TearDown() override {
    dispatcher_.reset();
    alert_repo_.reset();
    event_repo_.reset();
    if (db_) {
      (void)db_->close();
      db_.reset();
    }
  }

  json channel_document(const std::string& server_base) {
    json document;
    document["site"] = {{"name", "Integration Site"}, {"timezone", "UTC"}};
    document["schedules"] = json::array();
    document["alert_channels"] = {
        {"telegram_security",
         {{"type", "telegram"},
          {"bot_token_secret", "TOKEN"},
          {"chat_id", "-1001"},
          {"min_severity", "low"},
          {"attach_snapshot", true},
          {"send_clip_followup", true},
          {"notify_on_close", false},
          {"max_attempts", 3}}},
        {"telegram_bad",
         {{"type", "telegram"},
          {"bot_token_secret", "BADTOKEN"},
          {"chat_id", "1"},
          {"min_severity", "low"},
          {"attach_snapshot", true},
          {"max_attempts", 3}}},
        {"webhook_erp",
         {{"type", "webhook"},
          {"url", server_base + "/hook"},
          {"secret", "s3cret"},
          {"min_severity", "low"},
          {"attach_snapshot", true},
          {"send_clip_followup", false},
          {"notify_on_close", true},
          {"include_snapshot_base64", true},
          {"headers", {{"X-Custom", "v1"}}},
          {"max_attempts", 4}}}};
    document["cameras"] = json::array({json{
        {"id", "cam_1"},
        {"rules",
         json::array({json{{"id", "r_alerts"},
                           {"notify", json::array({"telegram_security", "webhook_erp"})}},
                      json{{"id", "r_retry"},
                           {"notify", json::array({"webhook_erp"})}},
                      json{{"id", "r_bad_auth"},
                           {"notify", json::array({"telegram_bad"})}}})}}});
    return document;
  }

  void build_dispatcher(const std::string& server_base) {
    auto parsed = parse_alert_runtime_config(channel_document(server_base), env_from({}));
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    AlertDispatcherOptions options;
    options.site_name = parsed.value().site_name;
    options.site_timezone = parsed.value().site_timezone;
    options.data_dir = data_dir_;
    options.config = std::move(parsed.value());
    options.alert_repo = alert_repo_.get();
    options.event_repo = event_repo_.get();
    options.background = false;
    options.telegram_api_base = server_base;
    dispatcher_ = std::make_unique<AlertDispatcher>(std::move(options));
    ASSERT_TRUE(dispatcher_->start().ok());
  }

  EventRecord make_event(const std::string& id, const std::string& rule_id) {
    EventRecord event;
    event.id = id;
    event.camera_id = "cam_1";
    event.zone_id = "bay";
    event.rule_id = rule_id;
    event.rule_name = "Night intrusion";
    event.rule_type = "zone_presence";
    event.severity = "high";
    event.reason = "person in zone";
    event.started_at_utc = "2026-01-01T12:00:00.000Z";
    event.started_at_local = "2026-01-01T12:00:00.000+00:00";
    event.subjects_json = R"([{"track_id":7,"class":"person"}])";
    event.metrics_json = R"({"dwell_seconds":3.0})";
    event.snapshot_path = "snapshots/2026/01/01/" + id + ".jpg";
    event.clip_path = "clips/2026/01/01/" + id + ".mp4";
    event.clip_status = "ready";
    event.created_at_utc = event.started_at_utc;
    event.updated_at_utc = event.started_at_utc;
    return event;
  }

  void add_event(const std::string& id, const std::string& rule_id) {
    const EventRecord event = make_event(id, rule_id);
    ASSERT_TRUE(event_repo_->insert(event).ok());
    write_binary(data_dir_ / *event.snapshot_path, std::string("\xFF\xD8\xFF\xE0", 4) +
                                                       "JPEGDATA-" + id);
    write_binary(data_dir_ / *event.clip_path, "MP4DATA-" + id);
  }

  TempDir dir_;
  std::filesystem::path data_dir_;
  std::filesystem::path db_path_;
  std::unique_ptr<Database> db_;
  std::unique_ptr<EventRepo> event_repo_;
  std::unique_ptr<AlertRepo> alert_repo_;
  std::unique_ptr<AlertDispatcher> dispatcher_;
};

}  // namespace

TEST_F(AlertHttpIntegrationTest, DeliversTelegramPhotosVideosAndSignedWebhooks) {
  MockServer server;
  build_dispatcher(server.base_url());
  add_event("evt_http", "r_alerts");

  // 1. Confirmation: Telegram sendPhoto + signed webhook alert.
  dispatcher_->on_event_confirmed("evt_http");
  ASSERT_EQ(dispatcher_->dispatch_once(), 2);
  auto requests = server.requests();
  ASSERT_EQ(requests.size(), 2U);

  const CapturedRequest* webhook = nullptr;
  const CapturedRequest* telegram_photo = nullptr;
  for (const auto& request : requests) {
    if (request.path == "/hook") {
      webhook = &request;
    } else if (request.path.find("/sendPhoto") != std::string::npos) {
      telegram_photo = &request;
    }
  }
  ASSERT_NE(telegram_photo, nullptr);
  EXPECT_EQ(telegram_photo->path, "/botTOKEN/sendPhoto");
  ASSERT_TRUE(telegram_photo->file.has_value());
  EXPECT_EQ(telegram_photo->file->filename, "evt_http.jpg");
  EXPECT_EQ(telegram_photo->file->content_type, "image/jpeg");
  EXPECT_NE(telegram_photo->file->content.find("JPEGDATA-evt_http"), std::string::npos);
  EXPECT_EQ(telegram_photo->fields.at("chat_id"), "-1001");
  EXPECT_NE(telegram_photo->fields.at("caption").find("[high] Night intrusion at cam_1"),
            std::string::npos);

  ASSERT_NE(webhook, nullptr);
  EXPECT_EQ(header_or_empty(*webhook, "X-Custom"), "v1");
  EXPECT_EQ(header_or_empty(*webhook, "X-SafeSentinel-Event"), "evt_http");
  EXPECT_EQ(header_or_empty(*webhook, "X-SafeSentinel-Purpose"), "alert");
  const std::string timestamp = header_or_empty(*webhook, "X-SafeSentinel-Timestamp");
  ASSERT_FALSE(timestamp.empty());
  EXPECT_EQ(header_or_empty(*webhook, "X-SafeSentinel-Signature"),
            build_webhook_signature("s3cret", timestamp, webhook->body));
  const json payload = json::parse(webhook->body);
  EXPECT_EQ(payload.at("event_id"), "evt_http");
  EXPECT_EQ(payload.at("site"), "Integration Site");
  EXPECT_EQ(payload.at("evidence").at("snapshot"), "snapshots/2026/01/01/evt_http.jpg");
  const std::string snapshot_bytes = "\xFF\xD8\xFF\xE0" + std::string("JPEGDATA-evt_http");
  EXPECT_EQ(payload.at("evidence").at("snapshot_base64").get<std::string>(),
            sentinel::alert::base64_encode(snapshot_bytes));

  auto rows = alert_repo_->list_by_event("evt_http");
  ASSERT_TRUE(rows.ok());
  ASSERT_EQ(rows.value().size(), 2U);
  for (const AlertRecord& row : rows.value()) {
    EXPECT_EQ(row.status, "sent");
    EXPECT_EQ(row.attempts, 1);
  }
  auto event = event_repo_->get("evt_http");
  ASSERT_TRUE(event.ok() && event.value().has_value());
  EXPECT_TRUE(event.value()->notified);

  // 2. Clip ready follow-up: Telegram sendVideo (after the 1 msg/s window).
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  dispatcher_->on_clip_ready("evt_http");
  ASSERT_EQ(dispatcher_->dispatch_once(), 1);
  requests = server.requests();
  ASSERT_EQ(requests.size(), 3U);
  const CapturedRequest& video = requests.back();
  EXPECT_EQ(video.path, "/botTOKEN/sendVideo");
  ASSERT_TRUE(video.file.has_value());
  EXPECT_EQ(video.file->filename, "evt_http.mp4");
  EXPECT_EQ(video.file->content_type, "video/mp4");
  EXPECT_NE(video.file->content.find("MP4DATA-evt_http"), std::string::npos);
  EXPECT_NE(video.fields.at("caption").find("Clip ready:"), std::string::npos);

  // 3. Event closed follow-up: webhook only (Telegram notify_on_close=false).
  dispatcher_->on_event_closed("evt_http");
  ASSERT_EQ(dispatcher_->dispatch_once(), 1);
  requests = server.requests();
  ASSERT_EQ(requests.size(), 4U);
  const CapturedRequest& closed = requests.back();
  EXPECT_EQ(closed.path, "/hook");
  EXPECT_EQ(header_or_empty(closed, "X-SafeSentinel-Purpose"), "event_closed");
  EXPECT_EQ(json::parse(closed.body).at("purpose"), "event_closed");
}

TEST_F(AlertHttpIntegrationTest, RetriesAfterRealRetryAfterAndFailsPermanentlyOnAuthError) {
  MockServer server;
  int webhook_calls = 0;
  int bad_auth_calls = 0;
  server.respond = [&](const httplib::Request& req, httplib::Response& res) {
    if (req.path == "/hook") {
      ++webhook_calls;
      if (webhook_calls == 1) {
        res.status = 429;
        res.set_header("Retry-After", "1");
        res.set_content("slow down", "text/plain");
        return;
      }
      res.status = 200;
      res.set_content(R"({"ok":true})", "application/json");
      return;
    }
    if (req.path.rfind("/botBADTOKEN/", 0) == 0) {
      ++bad_auth_calls;
      res.status = 401;
      res.set_content(R"({"ok":false,"error_code":401,"description":"Unauthorized"})",
                      "application/json");
    }
  };
  build_dispatcher(server.base_url());

  add_event("evt_retry", "r_retry");
  dispatcher_->on_event_confirmed("evt_retry");
  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  auto rows = alert_repo_->list_by_event("evt_retry");
  ASSERT_TRUE(rows.ok() && rows.value().size() == 1U);
  EXPECT_EQ(rows.value()[0].status, "failed_retryable");
  EXPECT_EQ(rows.value()[0].attempts, 1);
  EXPECT_EQ(rows.value()[0].http_status, 429);
  // Retry-After: 1 was honored (next attempt ~1s later, not the 5s backoff).
  ASSERT_TRUE(rows.value()[0].next_attempt_at_utc.has_value());
  const auto next_ms = sentinel::core::parse_utc_ms(*rows.value()[0].next_attempt_at_utc);
  ASSERT_TRUE(next_ms.ok());
  const std::int64_t sent_ms = sentinel::core::utc_now_ms();
  EXPECT_LE(next_ms.value() - sent_ms, 3000);
  EXPECT_GE(next_ms.value() - sent_ms, -1000);

  // Not due yet right away.
  EXPECT_EQ(dispatcher_->dispatch_once(), 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));
  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  rows = alert_repo_->list_by_event("evt_retry");
  EXPECT_EQ(rows.value()[0].status, "sent");
  EXPECT_EQ(rows.value()[0].attempts, 2);
  EXPECT_EQ(webhook_calls, 2);

  // Invalid Telegram token -> failed_permanent after a single attempt.
  add_event("evt_unauthorized", "r_bad_auth");
  dispatcher_->on_event_confirmed("evt_unauthorized");
  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  rows = alert_repo_->list_by_event("evt_unauthorized");
  ASSERT_TRUE(rows.ok() && rows.value().size() == 1U);
  EXPECT_EQ(rows.value()[0].status, "failed_permanent");
  EXPECT_EQ(rows.value()[0].attempts, 1);
  EXPECT_EQ(rows.value()[0].http_status, 401);
  EXPECT_EQ(bad_auth_calls, 1);
  EXPECT_EQ(dispatcher_->dispatch_once(), 0);
}
