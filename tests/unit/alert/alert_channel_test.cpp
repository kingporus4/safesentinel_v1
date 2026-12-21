#include "alert/alert_channel.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <vector>

#include <nlohmann/json.hpp>

#include "alert/alert_payload.hpp"
#include "store/alert_repo.hpp"
#include "store/event_repo.hpp"

namespace {

using nlohmann::json;
using sentinel::alert::AlertChannelConfig;
using sentinel::alert::AlertPurpose;
using sentinel::alert::AlertSendOutcome;
using sentinel::alert::build_webhook_signature;
using sentinel::alert::ChannelSendContext;
using sentinel::alert::ChannelType;
using sentinel::alert::classify_http_response;
using sentinel::alert::HttpRequest;
using sentinel::alert::HttpResponse;
using sentinel::alert::IHttpClient;
using sentinel::alert::send_alert;
using sentinel::store::AlertRecord;
using sentinel::store::EventRecord;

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

class FakeHttpClient final : public IHttpClient {
 public:
  HttpResponse send(const HttpRequest& request) override {
    requests.push_back(request);
    return response;
  }

  HttpResponse response;
  std::vector<HttpRequest> requests;
};

EventRecord make_event() {
  EventRecord event;
  event.id = "evt_1";
  event.camera_id = "cam_1";
  event.zone_id = "bay";
  event.rule_id = "r1";
  event.rule_name = "Night intrusion";
  event.rule_type = "zone_presence";
  event.severity = "high";
  event.reason = "person in bay";
  event.started_at_utc = "2026-01-01T00:00:00.000Z";
  event.started_at_local = "2026-01-01T05:30:00.000+05:30";
  event.subjects_json = R"([{"track_id":7,"class":"person"}])";
  event.metrics_json = R"({"dwell_seconds":3.0})";
  event.snapshot_path = "snapshots/2026/01/01/evt_1.jpg";
  event.clip_path = "clips/2026/01/01/evt_1.mp4";
  event.clip_status = "ready";
  event.created_at_utc = event.started_at_utc;
  event.updated_at_utc = event.started_at_utc;
  return event;
}

AlertRecord make_alert(std::string channel_id, AlertPurpose purpose = AlertPurpose::alert) {
  AlertRecord alert;
  alert.event_id = "evt_1";
  alert.channel_id = std::move(channel_id);
  alert.purpose = std::string(sentinel::alert::to_string(purpose));
  return alert;
}

AlertChannelConfig telegram_config() {
  AlertChannelConfig channel;
  channel.id = "telegram_security";
  channel.type = ChannelType::telegram;
  channel.bot_token = "123:TOKEN";
  channel.chat_id = "-1001";
  channel.attach_snapshot = true;
  channel.timeout_seconds = 7;
  channel.resolved = true;
  return channel;
}

AlertChannelConfig webhook_config() {
  AlertChannelConfig channel;
  channel.id = "webhook_erp";
  channel.type = ChannelType::webhook;
  channel.url = "https://erp.example.test/hook?token=secret";
  channel.secret = "s3cret";
  channel.public_base_url = "https://sentinel.example.test";
  channel.include_snapshot_base64 = true;
  channel.headers["X-Custom"] = "value";
  channel.timeout_seconds = 5;
  channel.resolved = true;
  return channel;
}

void write_file(const std::filesystem::path& path, std::string_view data) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream stream(path, std::ios::binary);
  stream.write(data.data(), static_cast<std::streamsize>(data.size()));
}

bool has_header(const HttpRequest& request, std::string_view name, std::string_view value) {
  for (const auto& [header_name, header_value] : request.headers) {
    if (header_name == name && header_value == value) {
      return true;
    }
  }
  return false;
}

std::string header_value(const HttpRequest& request, std::string_view name) {
  for (const auto& [header_name, header_value] : request.headers) {
    if (header_name == name) {
      return header_value;
    }
  }
  return {};
}

}  // namespace

TEST(AlertChannelTest, ClassifiesTransportAndHttpResponses) {
  HttpResponse transport_error;
  transport_error.transport_ok = false;
  transport_error.error = "connection refused";
  auto outcome = classify_http_response(transport_error, true);
  EXPECT_EQ(outcome.kind, AlertSendOutcome::Kind::retryable);
  EXPECT_EQ(outcome.error, "connection refused");

  HttpResponse ok;
  ok.transport_ok = true;
  ok.status = 200;
  ok.body = R"({"ok":true,"result":{}})";
  EXPECT_EQ(classify_http_response(ok, true).kind, AlertSendOutcome::Kind::sent);
  EXPECT_EQ(classify_http_response(ok, false).kind, AlertSendOutcome::Kind::sent);

  HttpResponse no_content;
  no_content.transport_ok = true;
  no_content.status = 204;
  EXPECT_EQ(classify_http_response(no_content, false).kind, AlertSendOutcome::Kind::sent);

  // Telegram business error delivered with HTTP 200.
  HttpResponse chat_not_found;
  chat_not_found.transport_ok = true;
  chat_not_found.status = 200;
  chat_not_found.body =
      R"({"ok":false,"error_code":400,"description":"Bad Request: chat not found"})";
  outcome = classify_http_response(chat_not_found, true);
  EXPECT_EQ(outcome.kind, AlertSendOutcome::Kind::permanent);
  EXPECT_EQ(outcome.http_status, 400);
  EXPECT_NE(outcome.error.find("chat not found"), std::string::npos);

  HttpResponse too_many;
  too_many.transport_ok = true;
  too_many.status = 200;
  too_many.body =
      R"({"ok":false,"error_code":429,"description":"Too Many Requests","parameters":{"retry_after":7}})";
  outcome = classify_http_response(too_many, true);
  EXPECT_EQ(outcome.kind, AlertSendOutcome::Kind::retryable);
  ASSERT_TRUE(outcome.retry_after_seconds.has_value());
  EXPECT_EQ(*outcome.retry_after_seconds, 7);

  HttpResponse rate_limited;
  rate_limited.transport_ok = true;
  rate_limited.status = 429;
  rate_limited.retry_after = "12";
  outcome = classify_http_response(rate_limited, false);
  EXPECT_EQ(outcome.kind, AlertSendOutcome::Kind::retryable);
  ASSERT_TRUE(outcome.retry_after_seconds.has_value());
  EXPECT_EQ(*outcome.retry_after_seconds, 12);

  HttpResponse server_error;
  server_error.transport_ok = true;
  server_error.status = 503;
  server_error.body = "Service Unavailable";
  outcome = classify_http_response(server_error, false);
  EXPECT_EQ(outcome.kind, AlertSendOutcome::Kind::retryable);
  EXPECT_EQ(outcome.http_status, 503);

  for (const int status : {400, 401, 403, 404, 410, 302}) {
    HttpResponse permanent;
    permanent.transport_ok = true;
    permanent.status = status;
    permanent.body = "nope";
    EXPECT_EQ(classify_http_response(permanent, false).kind, AlertSendOutcome::Kind::permanent)
        << status;
  }
  HttpResponse request_timeout;
  request_timeout.transport_ok = true;
  request_timeout.status = 408;
  EXPECT_EQ(classify_http_response(request_timeout, false).kind,
            AlertSendOutcome::Kind::retryable);
}

TEST(AlertChannelTest, SendsTelegramPhotoMultipartWithCaption) {
  const TempDir dir("alert_tg_photo");
  write_file(dir.path() / "snapshots/2026/01/01/evt_1.jpg", "JPEGDATA");
  FakeHttpClient http;
  http.response.transport_ok = true;
  http.response.status = 200;
  http.response.body = R"({"ok":true})";

  ChannelSendContext context;
  context.channel = telegram_config();
  context.data_dir = dir.path();
  context.site_name = "Test Site";
  context.site_timezone = "UTC";
  context.http = &http;

  const AlertSendOutcome outcome = send_alert(context, make_alert("telegram_security"),
                                             make_event());
  ASSERT_EQ(outcome.kind, AlertSendOutcome::Kind::sent);
  ASSERT_EQ(http.requests.size(), 1U);
  const HttpRequest& request = http.requests[0];
  EXPECT_EQ(request.url, "https://api.telegram.org/bot123:TOKEN/sendPhoto");
  EXPECT_EQ(request.timeout_ms, 7000);
  const std::string content_type = header_value(request, "Content-Type");
  EXPECT_EQ(content_type.rfind("multipart/form-data; boundary=", 0), 0U);
  const std::string boundary = content_type.substr(std::string("multipart/form-data; boundary=").size());
  EXPECT_NE(request.body.find("--" + boundary + "\r\n"), std::string::npos);
  EXPECT_NE(request.body.find("name=\"chat_id\"\r\n\r\n-1001\r\n"), std::string::npos);
  EXPECT_NE(request.body.find("name=\"caption\"\r\n\r\n"), std::string::npos);
  EXPECT_NE(request.body.find("[high] Night intrusion at cam_1 (Test Site)"), std::string::npos);
  EXPECT_NE(request.body.find("name=\"photo\"; filename=\"evt_1.jpg\""), std::string::npos);
  EXPECT_NE(request.body.find("Content-Type: image/jpeg\r\n\r\nJPEGDATA\r\n"), std::string::npos);
  EXPECT_NE(request.body.find("--" + boundary + "--\r\n"), std::string::npos);
}

TEST(AlertChannelTest, FallsBackToTelegramSendMessageWhenSnapshotMissingOrDetached) {
  const TempDir dir("alert_tg_text");
  FakeHttpClient http;
  http.response.transport_ok = true;
  http.response.status = 200;
  http.response.body = R"({"ok":true})";

  ChannelSendContext context;
  context.channel = telegram_config();
  context.data_dir = dir.path();
  context.site_name = "Test Site";
  context.site_timezone = "UTC";
  context.http = &http;

  // Snapshot file does not exist -> text-only fallback.
  ASSERT_EQ(send_alert(context, make_alert("telegram_security"), make_event()).kind,
            AlertSendOutcome::Kind::sent);
  ASSERT_EQ(http.requests.size(), 1U);
  EXPECT_EQ(http.requests[0].url, "https://api.telegram.org/bot123:TOKEN/sendMessage");
  EXPECT_EQ(header_value(http.requests[0], "Content-Type"), "application/json");
  const json body = json::parse(http.requests[0].body);
  EXPECT_EQ(body.at("chat_id"), "-1001");
  EXPECT_NE(body.at("text").get<std::string>().find("[high] Night intrusion at cam_1"),
            std::string::npos);
  EXPECT_TRUE(body.at("disable_web_page_preview").get<bool>());

  // attach_snapshot=false -> text-only even when the snapshot exists.
  write_file(dir.path() / "snapshots/2026/01/01/evt_1.jpg", "JPEGDATA");
  context.channel.attach_snapshot = false;
  ASSERT_EQ(send_alert(context, make_alert("telegram_security"), make_event()).kind,
            AlertSendOutcome::Kind::sent);
  ASSERT_EQ(http.requests.size(), 2U);
  EXPECT_EQ(http.requests[1].url, "https://api.telegram.org/bot123:TOKEN/sendMessage");

  // Custom template is rendered into the message.
  context.channel.message_template = "RULE={rule} EVENT={event_id}";
  ASSERT_EQ(send_alert(context, make_alert("telegram_security"), make_event()).kind,
            AlertSendOutcome::Kind::sent);
  const json custom = json::parse(http.requests.back().body);
  EXPECT_EQ(custom.at("text"), "RULE=Night intrusion EVENT=evt_1");
}

TEST(AlertChannelTest, SendsTelegramClipFollowupWithSendVideo) {
  const TempDir dir("alert_tg_video");
  write_file(dir.path() / "clips/2026/01/01/evt_1.mp4", "MP4DATA");
  FakeHttpClient http;
  http.response.transport_ok = true;
  http.response.status = 200;
  http.response.body = R"({"ok":true})";
  ChannelSendContext context;
  context.channel = telegram_config();
  context.data_dir = dir.path();
  context.site_name = "Test Site";
  context.site_timezone = "UTC";
  context.http = &http;
  context.telegram_api_base = "http://127.0.0.1:9000/";

  const AlertSendOutcome outcome =
      send_alert(context, make_alert("telegram_security", AlertPurpose::clip_ready), make_event());
  ASSERT_EQ(outcome.kind, AlertSendOutcome::Kind::sent);
  ASSERT_EQ(http.requests.size(), 1U);
  const HttpRequest& request = http.requests[0];
  EXPECT_EQ(request.url, "http://127.0.0.1:9000/bot123:TOKEN/sendVideo");
  EXPECT_NE(request.body.find("name=\"video\"; filename=\"evt_1.mp4\""), std::string::npos);
  EXPECT_NE(request.body.find("Content-Type: video/mp4\r\n\r\nMP4DATA\r\n"), std::string::npos);
  EXPECT_NE(request.body.find("Clip ready:"), std::string::npos);

  // Missing clip file is a permanent error (no HTTP request).
  EventRecord no_clip = make_event();
  no_clip.clip_path.reset();
  const AlertSendOutcome failed =
      send_alert(context, make_alert("telegram_security", AlertPurpose::clip_ready), no_clip);
  EXPECT_EQ(failed.kind, AlertSendOutcome::Kind::permanent);
  EXPECT_EQ(http.requests.size(), 1U);
}

TEST(AlertChannelTest, UnresolvedChannelFailsPermanentlyWithoutRequest) {
  FakeHttpClient http;
  ChannelSendContext context;
  context.channel = telegram_config();
  context.channel.resolved = false;
  context.channel.resolution_error = "environment variable TOKEN_ENV is not set";
  context.http = &http;
  const AlertSendOutcome outcome = send_alert(context, make_alert("telegram_security"),
                                              make_event());
  EXPECT_EQ(outcome.kind, AlertSendOutcome::Kind::permanent);
  EXPECT_NE(outcome.error.find("TOKEN_ENV"), std::string::npos);
  EXPECT_TRUE(http.requests.empty());
}

TEST(AlertChannelTest, SendsSignedWebhookPayloadWithOptionalSnapshot) {
  const TempDir dir("alert_webhook");
  write_file(dir.path() / "snapshots/2026/01/01/evt_1.jpg", "JPEGDATA");
  FakeHttpClient http;
  http.response.transport_ok = true;
  http.response.status = 200;
  http.response.body = R"({"accepted":true})";

  ChannelSendContext context;
  context.channel = webhook_config();
  context.data_dir = dir.path();
  context.site_name = "Test Site";
  context.site_timezone = "UTC";
  context.http = &http;

  const AlertSendOutcome outcome =
      send_alert(context, make_alert("webhook_erp"), make_event());
  ASSERT_EQ(outcome.kind, AlertSendOutcome::Kind::sent);
  ASSERT_EQ(http.requests.size(), 1U);
  const HttpRequest& request = http.requests[0];
  EXPECT_EQ(request.url, "https://erp.example.test/hook?token=secret");
  EXPECT_EQ(request.timeout_ms, 5000);
  EXPECT_TRUE(has_header(request, "Content-Type", "application/json"));
  EXPECT_TRUE(has_header(request, "X-Custom", "value"));
  EXPECT_TRUE(has_header(request, "X-SafeSentinel-Event", "evt_1"));
  EXPECT_TRUE(has_header(request, "X-SafeSentinel-Purpose", "alert"));
  const std::string timestamp = header_value(request, "X-SafeSentinel-Timestamp");
  ASSERT_FALSE(timestamp.empty());
  for (const char ch : timestamp) {
    EXPECT_TRUE(ch >= '0' && ch <= '9');
  }
  EXPECT_EQ(header_value(request, "X-SafeSentinel-Signature"),
            build_webhook_signature("s3cret", timestamp, request.body));

  const json payload = json::parse(request.body);
  EXPECT_EQ(payload.at("event_id"), "evt_1");
  EXPECT_EQ(payload.at("purpose"), "alert");
  EXPECT_EQ(payload.at("site"), "Test Site");
  EXPECT_EQ(payload.at("severity"), "high");
  EXPECT_EQ(payload.at("evidence").at("snapshot_url"),
            "https://sentinel.example.test/snapshots/2026/01/01/evt_1.jpg");
  EXPECT_EQ(payload.at("evidence").at("clip_url"),
            "https://sentinel.example.test/clips/2026/01/01/evt_1.mp4");
  EXPECT_EQ(payload.at("evidence").at("snapshot_base64"), "SlBFR0RBVEE=");

  // include_snapshot_base64=false omits the embedded snapshot.
  context.channel.include_snapshot_base64 = false;
  ASSERT_EQ(send_alert(context, make_alert("webhook_erp"), make_event()).kind,
            AlertSendOutcome::Kind::sent);
  const json second = json::parse(http.requests.back().body);
  EXPECT_FALSE(second.at("evidence").contains("snapshot_base64"));
}
