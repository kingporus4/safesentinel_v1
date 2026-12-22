#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "api/zip_archive.hpp"
#include "api_test_support.hpp"
#include "app/runtime.hpp"

namespace {

using api_test::HttpSession;
using api_test::Reply;
using nlohmann::json;
using sentinel::app::Runtime;
using sentinel::app::RuntimeOptions;

constexpr const char* kSetupToken = "setup-token-test";
constexpr const char* kAdminPassword = "Admin-pass-123";

class ApiMediaSystemTest : public ::testing::Test {
 protected:
  ApiMediaSystemTest() : dir_("api_media") {}

  void SetUp() override {
    data_dir_ = dir_.path() / "data";
    config_path_ = dir_.path() / "site.json";
    webhook_ = std::make_unique<api_test::MockWebhook>();
    document_ = api_test::make_api_test_document(webhook_->url());
    api_test::write_file(config_path_, document_.dump(2));
    api_test::seed_database(data_dir_);
    RuntimeOptions options;
    options.config_path = config_path_;
    options.data_dir = data_dir_;
    options.console_logging = false;
    options.media_child_executable = SENTINEL_MEDIA_CHILD_EXE;
    options.env_lookup = [](std::string_view name) -> std::string {
      if (name == "SAFE_SENTINEL_SETUP_TOKEN") {
        return kSetupToken;
      }
      return {};
    };
    options.http_enabled = true;
    options.bind_address = "127.0.0.1";
    options.http_port = 0;
    options.web_root = api_test::repo_web_root();
    runtime_ = std::make_unique<Runtime>(std::move(options));
    std::string error;
    int exit_code = -1;
    ASSERT_TRUE(runtime_->start(error, exit_code)) << error;
    port_ = runtime_->http_port();
    ASSERT_GT(port_, 0);
  }

  void TearDown() override {
    if (runtime_) {
      runtime_->stop();
    }
    runtime_.reset();
    webhook_.reset();
  }

  HttpSession create_session() {
    HttpSession session("127.0.0.1", port_);
    const Reply setup = session.setup(kSetupToken, "admin", kAdminPassword);
    EXPECT_EQ(setup.status, 201) << setup.body;
    const Reply login = session.login("admin", kAdminPassword);
    EXPECT_EQ(login.status, 200) << login.body;
    return session;
  }

  void create_guard(HttpSession& admin, const std::string& username = "guard1",
                    const std::string& password = "Guard-pass-123") {
    const Reply created = admin.post("/api/users", json{{"username", username},
                                                       {"password", password},
                                                       {"role", "operator"}});
    ASSERT_EQ(created.status, 201) << created.body;
  }

  api_test::TempDir dir_;
  std::filesystem::path data_dir_;
  std::filesystem::path config_path_;
  json document_;
  std::unique_ptr<api_test::MockWebhook> webhook_;
  std::unique_ptr<Runtime> runtime_;
  int port_ = 0;
};

TEST_F(ApiMediaSystemTest, EventsEvidenceSnapshotClipAndRangeStreaming) {
  HttpSession admin = create_session();

  const Reply listed = admin.get("/api/events");
  ASSERT_EQ(listed.status, 200) << listed.body;
  EXPECT_EQ(listed.json_body().at("total"), 4);
  ASSERT_EQ(listed.json_body().at("events").size(), 4U);
  EXPECT_EQ(listed.json_body().at("events")[0].at("event_id"), "evt_alpha");
  EXPECT_EQ(listed.json_body().at("events")[0].at("camera_name"), "Gate Camera");
  EXPECT_EQ(listed.json_body().at("events")[0].at("zone_name"), "Loading Bay 2");
  EXPECT_EQ(listed.json_body().at("events")[0].at("snapshot_url"),
            "/api/events/evt_alpha/snapshot");
  EXPECT_EQ(listed.json_body().at("events")[0].at("clip_url"), "/api/events/evt_alpha/clip");

  // Filters and pagination.
  const Reply high = admin.get("/api/events?severity=high&limit=1&offset=0");
  ASSERT_EQ(high.status, 200);
  EXPECT_EQ(high.json_body().at("total"), 2);
  ASSERT_EQ(high.json_body().at("events").size(), 1U);
  EXPECT_EQ(high.json_body().at("events")[0].at("event_id"), "evt_alpha");
  const Reply high_page2 = admin.get("/api/events?severity=high&limit=1&offset=1");
  ASSERT_EQ(high_page2.status, 200);
  EXPECT_EQ(high_page2.json_body().at("events")[0].at("event_id"), "evt_evil");
  const Reply confirmed = admin.get("/api/events?status=confirmed");
  ASSERT_EQ(confirmed.status, 200);
  EXPECT_EQ(confirmed.json_body().at("total"), 2);  // evt_beta + evt_evil
  const Reply unreviewed = admin.get("/api/events?status=unreviewed");
  ASSERT_EQ(unreviewed.status, 200);
  EXPECT_EQ(unreviewed.json_body().at("total"), 2);  // evt_alpha + evt_gamma
  const Reply camera_filter = admin.get("/api/events?camera=cam_1&rule=r_after_hours_bay2");
  ASSERT_EQ(camera_filter.status, 200);
  EXPECT_EQ(camera_filter.json_body().at("total"), 4);
  EXPECT_EQ(admin.get("/api/events?status=bogus").status, 400);
  EXPECT_EQ(admin.get("/api/events?from=not-a-date").status, 400);
  const std::int64_t now = sentinel::core::utc_now_ms();
  const std::string from = sentinel::core::format_utc_ms(now - 4 * 3600'000LL);
  const Reply window = admin.get("/api/events?from=" + from);
  ASSERT_EQ(window.status, 200);
  EXPECT_EQ(window.json_body().at("total"), 2);  // evt_alpha + evt_beta

  // Detail + feedback list.
  const Reply detail = admin.get("/api/events/evt_alpha");
  ASSERT_EQ(detail.status, 200) << detail.body;
  const json event = detail.json_body();
  EXPECT_EQ(event.at("event_id"), "evt_alpha");
  EXPECT_EQ(event.at("rule_name"), "After-hours intrusion in Loading Bay 2");
  EXPECT_EQ(event.at("evidence").at("clip_status"), "ready");
  EXPECT_EQ(event.at("evidence").at("snapshot"), "snapshots/2026/01/01/evt_alpha.jpg");
  ASSERT_TRUE(event.at("feedback").is_array());
  EXPECT_TRUE(event.at("feedback").empty());
  EXPECT_EQ(admin.get("/api/events/missing_event").status, 404);

  // Stats.
  const Reply stats = admin.get("/api/events/stats?days=7");
  ASSERT_EQ(stats.status, 200) << stats.body;
  EXPECT_EQ(stats.json_body().at("total"), 4);
  ASSERT_EQ(stats.json_body().at("by_day").size(), 7U);
  EXPECT_EQ(stats.json_body().at("by_severity").at("high"), 2);
  EXPECT_EQ(admin.get("/api/events/stats?days=0").json_body().at("by_day").size(), 1U);

  // Snapshot bytes and path traversal protection.
  const Reply snapshot = admin.get("/api/events/evt_alpha/snapshot");
  ASSERT_EQ(snapshot.status, 200) << snapshot.body;
  EXPECT_EQ(snapshot.header("Content-Type"), "image/jpeg");
  EXPECT_EQ(snapshot.body,
            std::string("\xFF\xD8\xFF\xE0", 4) + "SNAPSHOT-DATA");
  EXPECT_EQ(admin.get("/api/events/evt_evil/snapshot").status, 404);
  EXPECT_EQ(admin.get("/api/events/evt_beta/snapshot").status, 404);
  EXPECT_EQ(admin.get("/api/events/missing/snapshot").status, 404);

  // Clip bytes and HTTP Range support for <video> seeking.
  const Reply clip = admin.get("/api/events/evt_alpha/clip");
  ASSERT_EQ(clip.status, 200) << clip.body;
  EXPECT_EQ(clip.header("Content-Type"), "video/mp4");
  const std::string expected_clip = std::string("MP4CLIP-0123456789", 19) + std::string(200, 'x');
  EXPECT_EQ(clip.body, expected_clip);
  EXPECT_EQ(admin.get("/api/events/evt_beta/clip").status, 404);

  httplib::Headers range_headers;
  range_headers.emplace("Cookie", "safe_sentinel_session=" + admin.session_cookie);
  range_headers.emplace("Range", "bytes=0-4");
  const auto range_result =
      admin.client().Get("/api/events/evt_alpha/clip", range_headers);
  ASSERT_TRUE(static_cast<bool>(range_result)) << httplib::to_string(range_result.error());
  EXPECT_EQ(range_result->status, 206);
  EXPECT_EQ(range_result->body, "MP4CL");
  EXPECT_EQ(range_result->get_header_value("Content-Range"), "bytes 0-4/219");
  EXPECT_EQ(range_result->get_header_value("Accept-Ranges"), "bytes");
}

TEST_F(ApiMediaSystemTest, GuardCopilotOverviewAckFeedbackAndShiftSummary) {
  HttpSession admin = create_session();
  create_guard(admin);
  HttpSession guard("127.0.0.1", port_);
  ASSERT_EQ(guard.login("guard1", "Guard-pass-123").status, 200);

  const Reply overview = guard.get("/api/guard/overview");
  ASSERT_EQ(overview.status, 200) << overview.body;
  const json data = overview.json_body();
  EXPECT_EQ(data.at("site_name"), "API Test Site");
  EXPECT_FALSE(data.at("all_clear").get<bool>());
  EXPECT_EQ(data.at("unresolved_count"), 1);
  EXPECT_TRUE(data.at("shift").is_null());  // no shifts configured -> fallback window
  const json& guard_ui = data.at("guard_ui");
  EXPECT_TRUE(guard_ui.at("sound_enabled_default").get<bool>());
  EXPECT_DOUBLE_EQ(guard_ui.at("chime_volume").get<double>(), 0.3);
  EXPECT_TRUE(guard_ui.at("autoplay_clip").get<bool>());
  EXPECT_EQ(guard_ui.at("clip_preview_seconds"), 10);
  EXPECT_TRUE(guard_ui.at("show_offline_notices").get<bool>());
  ASSERT_EQ(data.at("alerts").size(), 1U);
  const json& card = data.at("alerts")[0];
  EXPECT_EQ(card.at("event_id"), "evt_alpha");
  EXPECT_EQ(card.at("subtitle"), "Gate Camera");
  const std::string title = card.at("title").get<std::string>();
  const std::string why = card.at("why").get<std::string>();
  EXPECT_EQ(title.rfind("Person near Loading Bay 2 (", 0), 0U) << title;
  EXPECT_TRUE(title.find(" AM)") != std::string::npos || title.find(" PM)") != std::string::npos)
      << title;
  EXPECT_NE(why.find("stayed in Loading Bay 2 for more than 3 seconds"), std::string::npos)
      << why;
  for (const std::string& forbidden :
       {std::string("#"), std::string("track"), std::string("z_"), std::string("dfine"),
        std::string("tiny_contract"), std::string("score")}) {
    EXPECT_EQ(title.find(forbidden), std::string::npos) << forbidden;
    EXPECT_EQ(why.find(forbidden), std::string::npos) << forbidden;
  }
  EXPECT_EQ(card.at("snapshot_url"), "/api/events/evt_alpha/snapshot");
  EXPECT_EQ(card.at("clip_url"), "/api/events/evt_alpha/clip");
  EXPECT_TRUE(card.at("has_snapshot").get<bool>());
  EXPECT_TRUE(card.at("has_clip").get<bool>());

  // One-tap "Checked / Handled" action.
  const Reply checked = guard.post("/api/events/evt_alpha/ack", json{{"action", "checked"}});
  ASSERT_EQ(checked.status, 200) << checked.body;
  EXPECT_EQ(checked.json_body().at("operator_status"), "confirmed");
  EXPECT_EQ(checked.json_body().at("acknowledged_by"), "guard1");
  const Reply clear = guard.get("/api/guard/overview");
  ASSERT_EQ(clear.status, 200);
  EXPECT_TRUE(clear.json_body().at("all_clear").get<bool>());
  EXPECT_EQ(clear.json_body().at("unresolved_count"), 0);
  EXPECT_TRUE(clear.json_body().at("alerts").empty());

  // "Authorized / Ignore" with reason preset and note.
  const Reply authorized = guard.post(
      "/api/events/evt_alpha/ack",
      json{{"action", "authorized"}, {"reason_code", "Known staff"}, {"note", "Night supervisor"}});
  ASSERT_EQ(authorized.status, 200) << authorized.body;
  EXPECT_EQ(authorized.json_body().at("operator_status"), "authorized");
  EXPECT_EQ(guard.post("/api/events/evt_alpha/ack", json{{"action", "nonsense"}}).status, 422);
  EXPECT_EQ(guard.post("/api/events/missing/ack", json{{"action", "checked"}}).status, 404);

  // Detailed verdict on another event.
  const Reply ignored = guard.post("/api/events/evt_beta/feedback",
                                   json{{"verdict", "false_positive"}, {"note", "wind"}});
  ASSERT_EQ(ignored.status, 200) << ignored.body;
  EXPECT_EQ(ignored.json_body().at("operator_status"), "false_positive");
  EXPECT_EQ(guard.post("/api/events/evt_beta/feedback", json{{"verdict", "maybe"}}).status, 422);

  // Detail exposes the feedback history.
  const Reply detail = guard.get("/api/events/evt_alpha");
  ASSERT_EQ(detail.status, 200);
  const json feedback = detail.json_body().at("feedback");
  ASSERT_EQ(feedback.size(), 2U);
  EXPECT_EQ(feedback[0].at("verdict"), "confirmed");
  EXPECT_EQ(feedback[1].at("verdict"), "authorized");
  EXPECT_EQ(feedback[1].at("note"), "Known staff: Night supervisor");
  EXPECT_EQ(feedback[1].at("actor"), "guard1");

  // Shift summary (fallback 12h window without configured shifts).
  const Reply summary = guard.get("/api/guard/shift-summary");
  ASSERT_EQ(summary.status, 200) << summary.body;
  const json report = summary.json_body();
  EXPECT_TRUE(report.at("shift").is_null());
  EXPECT_EQ(report.at("counts").at("total"), 2);
  EXPECT_EQ(report.at("counts").at("authorized"), 1);
  EXPECT_EQ(report.at("counts").at("ignored"), 1);
  EXPECT_EQ(report.at("counts").at("unreviewed"), 0);
  EXPECT_TRUE(report.at("unresolved_items").empty());
  ASSERT_FALSE(report.at("by_rule").empty());
  EXPECT_EQ(report.at("by_rule")[0].at("rule_id"), "r_after_hours_bay2");
  EXPECT_EQ(report.at("by_rule")[0].at("count"), 2);
}

TEST_F(ApiMediaSystemTest, AlertsOutboxTestSendAndRetry) {
  HttpSession admin = create_session();
  const Reply outbox = admin.get("/api/alerts/outbox");
  ASSERT_EQ(outbox.status, 200) << outbox.body;
  ASSERT_GE(outbox.json_body().at("alerts").size(), 1U);
  const json first = outbox.json_body().at("alerts")[0];
  EXPECT_EQ(first.at("event_id"), "evt_alpha");
  EXPECT_EQ(first.at("channel_id"), "webhook_erp");
  EXPECT_EQ(first.at("status"), "pending");
  const std::int64_t alert_id = first.at("id").get<std::int64_t>();
  EXPECT_EQ(admin.get("/api/alerts/outbox?status=sent").json_body().at("alerts").size(), 0U);
  EXPECT_FALSE(admin.get("/api/alerts/outbox?channel_id=webhook_erp")
                   .json_body()
                   .at("alerts")
                   .empty());
  EXPECT_GE(outbox.json_body().at("pending").get<int>(), 1);

  // Test send through the configured webhook mock server.
  const Reply test_sent = admin.post("/api/alerts/test", json{{"channel_id", "webhook_erp"}});
  ASSERT_EQ(test_sent.status, 200) << test_sent.body;
  EXPECT_TRUE(test_sent.json_body().at("ok").get<bool>());
  EXPECT_EQ(test_sent.json_body().at("status"), "sent");
  EXPECT_EQ(test_sent.json_body().at("http_status"), 200);
  ASSERT_TRUE(webhook_->wait_for_count(1, std::chrono::seconds(3)));
  const auto captured = webhook_->requests();
  ASSERT_EQ(captured.size(), 1U);
  const json payload = json::parse(captured[0].body);
  EXPECT_EQ(payload.at("rule_name"), "Safe Sentinel test alert");
  EXPECT_NE(payload.at("event_id").get<std::string>().rfind("test-", 0), std::string::npos);

  const Reply test_missing =
      admin.post("/api/alerts/test", json{{"channel_id", "not_configured"}});
  ASSERT_EQ(test_missing.status, 200);
  EXPECT_FALSE(test_missing.json_body().at("ok").get<bool>());
  EXPECT_EQ(test_missing.json_body().at("status"), "permanent");
  EXPECT_NE(test_missing.json_body().at("error").get<std::string>().find("not configured"),
            std::string::npos);

  // Manual retry requeues a row.
  const Reply retry = admin.request("POST", "/api/alerts/" + std::to_string(alert_id) + "/retry",
                                    {}, "application/json", true, true);
  ASSERT_EQ(retry.status, 200) << retry.body;
  EXPECT_EQ(retry.json_body().at("status"), "pending");
  EXPECT_EQ(admin.request("POST", "/api/alerts/99999/retry", {}, "application/json", true, true)
                .status,
            404);
}

TEST_F(ApiMediaSystemTest, CamerasSnapshotTestPreviewAndBaselineEndpoints) {
  HttpSession admin = create_session();

  const Reply cameras = admin.get("/api/cameras");
  ASSERT_EQ(cameras.status, 200) << cameras.body;
  ASSERT_EQ(cameras.json_body().at("cameras").size(), 1U);
  const json camera = cameras.json_body().at("cameras")[0];
  EXPECT_EQ(camera.at("id"), "cam_1");
  EXPECT_EQ(camera.at("name"), "Gate Camera");
  EXPECT_FALSE(camera.at("enabled").get<bool>());
  EXPECT_TRUE(camera.at("stream").at("has_url").get<bool>());
  EXPECT_EQ(camera.at("zone_count"), 1);
  EXPECT_EQ(camera.at("rule_count"), 1);
  // The literal stream URL is never returned by the API.
  EXPECT_EQ(cameras.body.find("sample_160x90_10fps.mp4"), std::string::npos);
  EXPECT_EQ(admin.get("/api/cameras/missing/health").status, 404);
  EXPECT_EQ(admin.get("/api/cameras/cam_1/health").status, 200);
  EXPECT_EQ(admin.get("/api/cameras/cam_1/preview.jpg").status, 404);

  // Camera snapshot capture (zone editor background) through the media child.
  const Reply snapshot =
      admin.request("POST", "/api/cameras/cam_1/snapshot", {}, "application/json", true, true);
  ASSERT_EQ(snapshot.status, 200) << snapshot.body;
  EXPECT_EQ(snapshot.header("Content-Type"), "image/jpeg");
  ASSERT_GE(snapshot.body.size(), 100U);
  EXPECT_EQ(static_cast<unsigned char>(snapshot.body[0]), 0xFFU);
  EXPECT_EQ(static_cast<unsigned char>(snapshot.body[1]), 0xD8U);

  // Connection test: file URL succeeds and returns a JPEG snapshot.
  const Reply test_ok =
      admin.post("/api/cameras/test", json{{"url", api_test::fixture_video_path().string()},
                                            {"width", 320},
                                            {"height", 180},
                                            {"timeout_seconds", 10.0}});
  ASSERT_EQ(test_ok.status, 200) << test_ok.body;
  EXPECT_TRUE(test_ok.json_body().at("ok").get<bool>());
  EXPECT_EQ(test_ok.json_body().at("width"), 320);
  EXPECT_EQ(test_ok.json_body().at("height"), 180);
  const std::string encoded = test_ok.json_body().at("snapshot_base64").get<std::string>();
  ASSERT_GT(encoded.size(), 100U);
  EXPECT_EQ(encoded.rfind("/9j/", 0), 0U);

  // Connection test: unreachable RTSP URL returns ok=false without throwing.
  const Reply test_fail = admin.post(
      "/api/cameras/test",
      json{{"url", "rtsp://127.0.0.1:1/nope"}, {"timeout_seconds", 1.0}});
  ASSERT_EQ(test_fail.status, 200) << test_fail.body;
  EXPECT_FALSE(test_fail.json_body().at("ok").get<bool>());
  EXPECT_FALSE(test_fail.json_body().at("error").get<std::string>().empty());
  EXPECT_EQ(admin.post("/api/cameras/test", json{{"url", ""}}).status, 422);

  // Baseline coverage / reset.
  const Reply coverage = admin.get("/api/baseline/coverage");
  ASSERT_EQ(coverage.status, 200) << coverage.body;
  const json coverage_body = coverage.json_body();
  EXPECT_TRUE(coverage_body.at("enabled").get<bool>());
  ASSERT_TRUE(coverage_body.at("coverage").is_array());
  EXPECT_GE(coverage_body.at("summary").at("entries").get<int>(), 1);
  EXPECT_GE(coverage_body.at("summary").at("disabled").get<int>(), 1);
  bool saw_configured_bucket = false;
  for (const auto& entry : coverage_body.at("coverage")) {
    if (entry.at("camera_id") == "cam_1" && entry.at("zone_id") == "loading_bay_2" &&
        entry.at("class_name") == "person") {
      saw_configured_bucket = true;
      // The fixture camera is disabled, so its profile is reported as disabled.
      EXPECT_EQ(entry.at("state"), "disabled");
      EXPECT_EQ(entry.at("warmup_days"), 7);
      EXPECT_EQ(entry.at("buckets_expected"), 168);
      EXPECT_EQ(entry.at("buckets"), 0);
      EXPECT_EQ(entry.at("buckets_warmed"), 0);
      EXPECT_DOUBLE_EQ(entry.at("coverage").get<double>(), 0.0);
      EXPECT_FALSE(entry.at("zone_hash").get<std::string>().empty());
    }
  }
  EXPECT_TRUE(saw_configured_bucket);
  EXPECT_DOUBLE_EQ(coverage_body.at("coverage_ratio").get<double>(), 0.0);
  EXPECT_EQ(admin.post("/api/baseline/reset", json{{"scope", "bogus"}}).status, 422);
  EXPECT_EQ(admin.post("/api/baseline/reset", json{{"scope", "camera"}}).status, 422);
  EXPECT_EQ(admin.post("/api/baseline/reset", json{{"scope", "zone"}}).status, 422);
  const Reply reset = admin.post("/api/baseline/reset", json{{"scope", "all"}});
  ASSERT_EQ(reset.status, 200) << reset.body;
  EXPECT_TRUE(reset.json_body().at("ok").get<bool>());
  EXPECT_EQ(reset.json_body().at("scope"), "all");
  EXPECT_TRUE(reset.json_body().at("reset").contains("stats_rows"));
  const Reply camera_reset =
      admin.post("/api/baseline/reset", json{{"scope", "camera"}, {"camera_id", "cam_1"}});
  ASSERT_EQ(camera_reset.status, 200) << camera_reset.body;
  EXPECT_EQ(camera_reset.json_body().at("camera_id"), "cam_1");
}

TEST_F(ApiMediaSystemTest, SystemHealthLogsDiagnosticsBackupAndRestore) {
  HttpSession admin = create_session();
  const Reply health = admin.get("/api/system/health");
  ASSERT_EQ(health.status, 200) << health.body;
  const json health_body = health.json_body();
  EXPECT_EQ(health_body.at("status"), "ok");
  EXPECT_TRUE(health_body.at("components").at("database").at("ok").get<bool>());
  EXPECT_TRUE(health_body.at("components").at("config").at("ok").get<bool>());
  EXPECT_GE(health_body.at("components").at("config").at("version").get<int>(), 1);
  EXPECT_TRUE(health_body.at("components").at("http").at("ok").get<bool>());
  EXPECT_EQ(health_body.at("components").at("cameras").at("total"), 0);
  EXPECT_TRUE(health_body.at("components").at("evidence").at("codec_chain").is_array());
  EXPECT_FALSE(health_body.at("components").at("evidence").at("codec_chain").empty());
  EXPECT_GE(health_body.at("components").at("alerts").at("outbox_pending").get<int>(), 1);
  EXPECT_EQ(health_body.at("components").at("verification").at("mode"), "off");
  EXPECT_FALSE(health_body.at("components").at("verification").at("available").get<bool>());
  EXPECT_TRUE(health_body.at("components").at("system").contains("rss_mb"));
  EXPECT_GE(health_body.at("components").at("system").at("rss_mb").get<double>(), 0.0);
  EXPECT_GE(health_body.at("components").at("system").at("cpu_percent").get<double>(), 0.0);
  EXPECT_GT(health_body.at("components").at("system").at("db_size_bytes").get<std::uint64_t>(),
            0U);
  EXPECT_TRUE(health_body.contains("metrics"));

  // System notices are surfaced via the API and redacted diagnostics bundle.
  const Reply notices = admin.get("/api/system/events?limit=10");
  ASSERT_EQ(notices.status, 200) << notices.body;
  const json notices_body = notices.json_body();
  ASSERT_GE(notices_body.at("events").size(), 1U);
  bool saw_seeded_notice = false;
  for (const auto& event : notices_body.at("events")) {
    if (event.value("code", "") == "disk_warn") {
      saw_seeded_notice = true;
      EXPECT_EQ(event.value("level", ""), "warn");
      EXPECT_EQ(event.value("component", ""), "evidence");
    }
  }
  EXPECT_TRUE(saw_seeded_notice);
  EXPECT_EQ(admin.get("/api/system/events?level=bogus").status, 400);

  EXPECT_EQ(admin.get("/api/metrics").status, 200);
  EXPECT_TRUE(admin.get("/api/metrics").json_body().at("metrics").is_object());

  // Logs tail with level filter.
  const Reply logs = admin.get("/api/system/logs?limit=20");
  ASSERT_EQ(logs.status, 200) << logs.body;
  EXPECT_TRUE(logs.json_body().at("lines").is_array());
  EXPECT_LE(logs.json_body().at("lines").size(), 20U);
  EXPECT_EQ(admin.get("/api/system/logs?level=not-a-level").status, 400);
  const Reply warn_logs = admin.get("/api/system/logs?limit=50&level=warn");
  ASSERT_EQ(warn_logs.status, 200);
  const json warn_body = warn_logs.json_body();
  for (const auto& line : warn_body.at("lines")) {
    const std::string level = line.value("level", "");
    EXPECT_TRUE(level == "warn" || level == "warning" || level == "error" ||
                level == "critical")
        << level;
  }

  // Version endpoint.
  const Reply version = admin.get("/api/system/version");
  ASSERT_EQ(version.status, 200) << version.body;
  EXPECT_NE(version.json_body().at("version").get<std::string>().find("0.1.0"),
            std::string::npos);
  EXPECT_EQ(version.json_body().at("name"), "Safe Sentinel");
  ASSERT_FALSE(version.json_body().at("models").empty());
  EXPECT_EQ(version.json_body().at("models")[0].at("id"), "tiny_contract");
  EXPECT_TRUE(version.json_body().at("models")[0].at("active").get<bool>());
  EXPECT_FALSE(version.json_body().at("licenses").empty());

  // Diagnostics bundle (redacted, no secrets, no clip bytes).
  const Reply diagnostics = admin.get("/api/system/diagnostics");
  ASSERT_EQ(diagnostics.status, 200) << diagnostics.body;
  EXPECT_EQ(diagnostics.header("Content-Type"), "application/zip");
  EXPECT_NE(diagnostics.header("Content-Disposition").find("attachment"), std::string::npos);
  const auto diagnostic_entries = sentinel::api::read_zip(diagnostics.body);
  ASSERT_TRUE(diagnostic_entries.ok()) << diagnostic_entries.error().describe();
  std::map<std::string, std::string> by_name;
  for (const auto& entry : diagnostic_entries.value()) {
    by_name[entry.name] = entry.data;
  }
  for (const char* required : {"config.json", "version.json", "health.json", "metrics.json",
                               "events.json", "system_events.json", "models.json",
                               "logs/sentinel.log"}) {
    EXPECT_NE(by_name.find(required), by_name.end()) << required;
  }
  EXPECT_EQ(by_name.at("config.json").find("super-secret-value"), std::string::npos);
  EXPECT_NE(by_name.at("config.json").find("***REDACTED***"), std::string::npos);
  const json events_meta = json::parse(by_name.at("events.json"));
  ASSERT_TRUE(events_meta.is_array());
  bool saw_alpha = false;
  for (const auto& item : events_meta) {
    if (item.value("event_id", "") == "evt_alpha") {
      saw_alpha = true;
      EXPECT_FALSE(item.contains("snapshot_base64"));
    }
  }
  EXPECT_TRUE(saw_alpha);
  EXPECT_EQ(diagnostics.body.find("SNAPSHOT-DATA"), std::string::npos);
  EXPECT_EQ(diagnostics.body.find("MP4CLIP"), std::string::npos);

  // Online backup archive.
  const Reply backup =
      admin.request("POST", "/api/system/backup", {}, "application/json", true, true);
  ASSERT_EQ(backup.status, 200) << backup.body;
  EXPECT_EQ(backup.header("Content-Type"), "application/zip");
  EXPECT_NE(backup.header("Content-Disposition").find("attachment"), std::string::npos);
  const auto backup_entries = sentinel::api::read_zip(backup.body);
  ASSERT_TRUE(backup_entries.ok()) << backup_entries.error().describe();
  std::map<std::string, std::string> backup_by_name;
  for (const auto& entry : backup_entries.value()) {
    backup_by_name[entry.name] = entry.data;
  }
  ASSERT_NE(backup_by_name.find("sentinel.db"), backup_by_name.end());
  EXPECT_EQ(backup_by_name.at("sentinel.db").rfind("SQLite format 3", 0), 0U);
  ASSERT_NE(backup_by_name.find("configs/sentinel.json"), backup_by_name.end());
  const json backed_config = json::parse(backup_by_name.at("configs/sentinel.json"));
  EXPECT_EQ(backed_config.at("site").at("name"), "API Test Site");
  EXPECT_EQ(backup_by_name.at("configs/sentinel.json").find("super-secret-value"),
            std::string::npos);
  EXPECT_NE(backup_by_name.find("backup_meta.json"), backup_by_name.end());
  bool archive_saved = false;
  for (const auto& entry : std::filesystem::directory_iterator(data_dir_ / "backup")) {
    if (entry.path().extension() == ".zip") {
      archive_saved = true;
      EXPECT_GT(std::filesystem::file_size(entry.path()), 1000U);
    }
  }
  EXPECT_TRUE(archive_saved);

  // Restore: dry-run validation accepts the archive, live restore is refused.
  const Reply dry_run = admin.request("POST", "/api/system/restore?dry_run=1", backup.body,
                                      "application/zip", true, true);
  ASSERT_EQ(dry_run.status, 200) << dry_run.body;
  const json dry_run_body = dry_run.json_body();
  EXPECT_TRUE(dry_run_body.at("dry_run").get<bool>());
  bool saw_db_file = false;
  for (const auto& file : dry_run_body.at("files")) {
    saw_db_file = saw_db_file || file == "sentinel.db";
  }
  EXPECT_TRUE(saw_db_file);
  const Reply live_restore = admin.request("POST", "/api/system/restore?dry_run=0", backup.body,
                                           "application/zip", true, true);
  EXPECT_EQ(live_restore.status, 409);
  const Reply garbage =
      admin.request("POST", "/api/system/restore", "not a zip", "application/zip", true, true);
  EXPECT_EQ(garbage.status, 422);
}

TEST_F(ApiMediaSystemTest, VerificationHookDegradesSafelyWhenEndpointAbsent) {
  HttpSession admin = create_session();
  const json base_health = admin.get("/api/system/health").json_body();
  EXPECT_EQ(base_health.at("components").at("verification").at("mode"), "off");
  EXPECT_FALSE(base_health.at("components").at("verification").at("available").get<bool>());

  json document = document_;
  document["verification"] = json{{"mode", "async"},
                                  {"endpoint_url_env", "SAFE_SENTINEL_VLM_URL"},
                                  {"min_severity", "high"},
                                  {"max_per_camera_per_minute", 1},
                                  {"max_per_day", 10}};
  const Reply applied = admin.post("/api/config/apply", document);
  ASSERT_EQ(applied.status, 200) << applied.body;
  const json health = admin.get("/api/system/health").json_body();
  EXPECT_EQ(health.at("components").at("verification").at("mode"), "async");
  EXPECT_FALSE(health.at("components").at("verification").at("available").get<bool>());
  EXPECT_EQ(health.at("components").at("verification").at("min_severity"), "high");

  // Invalid verification mode is rejected by semantic validation + schema.
  document["verification"]["mode"] = "always";
  const Reply rejected = admin.post("/api/config/apply", document);
  EXPECT_EQ(rejected.status, 422) << rejected.body;
}

TEST_F(ApiMediaSystemTest, LiveOverviewAndNotificationsForViewers) {
  HttpSession admin = create_session();
  const Reply created = admin.post(
      "/api/users", json{{"username", "watch"}, {"password", "Watch-pass-123"}, {"role", "viewer"}});
  ASSERT_EQ(created.status, 201) << created.body;
  HttpSession viewer("127.0.0.1", port_);
  const Reply login = viewer.login("watch", "Watch-pass-123");
  ASSERT_EQ(login.status, 200) << login.body;

  const Reply overview = viewer.get("/api/live/overview");
  ASSERT_EQ(overview.status, 200) << overview.body;
  const json live_body = overview.json_body();
  ASSERT_TRUE(live_body.contains("camera_list"));
  EXPECT_TRUE(live_body.at("camera_list").is_array());
  EXPECT_TRUE(live_body.at("all_clear").is_boolean());
  ASSERT_FALSE(live_body.at("alerts").empty());

  const Reply notifications = viewer.get("/api/notifications");
  ASSERT_EQ(notifications.status, 200) << notifications.body;
  const json notifications_body = notifications.json_body();
  ASSERT_GE(notifications_body.at("count").get<int>(), 1);
  const json alerts = notifications_body.at("alerts");
  ASSERT_FALSE(alerts.empty());
  EXPECT_TRUE(alerts.at(0).contains("detected"));
  EXPECT_TRUE(alerts.at(0).contains("snapshot_url"));
  EXPECT_TRUE(alerts.at(0).contains("why"));
  EXPECT_EQ(viewer.get("/api/guard/overview").status, 403);
}

}  // namespace
