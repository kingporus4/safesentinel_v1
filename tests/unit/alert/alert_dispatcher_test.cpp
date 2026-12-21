#include "alert/alert_dispatcher.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "alert/alert_channel.hpp"
#include "alert/alert_config.hpp"
#include "alert/alert_payload.hpp"
#include "core/metrics.hpp"
#include "core/time.hpp"
#include "store/alert_repo.hpp"
#include "store/event_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"
#include "store/system_event_repo.hpp"

namespace {

using nlohmann::json;
using sentinel::alert::AlertDispatcher;
using sentinel::alert::AlertDispatcherOptions;
using sentinel::alert::HttpRequest;
using sentinel::alert::HttpResponse;
using sentinel::alert::IHttpClient;
using sentinel::alert::parse_alert_runtime_config;
using sentinel::core::MetricsRegistry;
using sentinel::store::AlertRecord;
using sentinel::store::AlertRepo;
using sentinel::store::Database;
using sentinel::store::EventRecord;
using sentinel::store::EventRepo;
using sentinel::store::migrate;
using sentinel::store::SystemEventRepo;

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

class FakeHttp final : public IHttpClient {
 public:
  HttpResponse send(const HttpRequest& request) override {
    requests.push_back(request);
    if (handler) {
      return handler(request);
    }
    return response;
  }

  HttpResponse response;
  std::function<HttpResponse(const HttpRequest&)> handler;
  std::vector<HttpRequest> requests;
};

json base_document() {
  json document;
  document["site"] = {{"name", "Test Site"}, {"timezone", "UTC"}};
  document["schedules"] = json::array({json{
      {"id", "quiet_hours"},
      {"timezone", "UTC"},
      {"days", json::array({"mon", "tue", "wed", "thu", "fri", "sat", "sun"})},
      {"windows", json::array({json{{"start", "22:00"}, {"end", "06:00"}}})}}});
  document["alert_channels"] = {
      {"tg",
       {{"type", "telegram"},
        {"bot_token_secret", "TOKEN"},
        {"chat_id", "-1001"},
        {"min_severity", "medium"},
        {"notify_on_close", true},
        {"send_clip_followup", true},
        {"attach_snapshot", false},
        {"max_attempts", 8}}},
      {"hook",
       {{"type", "webhook"},
        {"url_env", "HOOK_URL"},
        {"secret_env", "HOOK_SECRET"},
        {"min_severity", "high"},
        {"max_attempts", 8}}},
      {"quiet_tg",
       {{"type", "telegram"},
        {"bot_token_secret", "TOKEN"},
        {"chat_id", "-1002"},
        {"min_severity", "low"},
        {"quiet_hours_schedule", "quiet_hours"},
        {"attach_snapshot", false}}},
      {"hook_short",
       {{"type", "webhook"},
        {"url_env", "HOOK_URL"},
        {"secret_env", "HOOK_SECRET"},
        {"min_severity", "low"},
        {"max_attempts", 2}}}};
  document["cameras"] = json::array(
      {json{{"id", "cam_1"},
            {"rules", json::array({json{{"id", "r_all"},
                                        {"notify", json::array({"tg", "hook", "quiet_tg"})}},
                                   json{{"id", "r_none"}, {"notify", json::array()}},
                                   json{{"id", "r_hook"},
                                        {"notify", json::array({"hook"})}},
                                   json{{"id", "r_hook_short"},
                                        {"notify", json::array({"hook_short"})}},
                                   json{{"id", "r_tg"}, {"notify", json::array({"tg"})}},
                                   json{{"id", "r_flood"},
                                        {"notify", json::array({"hook"})},
                                        {"max_alerts_per_hour", 2}},
                                   json{{"id", "r_short"},
                                        {"notify", json::array({"hook_short"})}}})}}});
  return document;
}

std::function<std::string(std::string_view)> env_from(std::map<std::string, std::string> values) {
  return [values = std::move(values)](std::string_view name) {
    const auto it = values.find(std::string(name));
    return it == values.end() ? std::string{} : it->second;
  };
}

class AlertDispatcherTest : public ::testing::Test {
 protected:
  AlertDispatcherTest()
      : dir_("alert_dispatcher"),
        data_dir_(dir_.path() / "data"),
        db_path_(dir_.path() / "sentinel.db") {}

  void SetUp() override {
    std::filesystem::create_directories(data_dir_ / "snapshots");
    std::filesystem::create_directories(data_dir_ / "clips");
    auto opened = Database::open(db_path_);
    ASSERT_TRUE(opened.ok()) << opened.error().describe();
    db_ = std::make_unique<Database>(std::move(opened.value()));
    auto migrated = migrate(*db_);
    ASSERT_TRUE(migrated.ok()) << migrated.error().describe();
    event_repo_ = std::make_unique<EventRepo>(*db_);
    alert_repo_ = std::make_unique<AlertRepo>(*db_);
    system_repo_ = std::make_unique<SystemEventRepo>(*db_);
  }

  void TearDown() override {
    dispatcher_.reset();
    alert_repo_.reset();
    event_repo_.reset();
    system_repo_.reset();
    if (db_) {
      (void)db_->close();
      db_.reset();
    }
  }

  void build_dispatcher(const json& document = base_document()) {
    auto parsed = parse_alert_runtime_config(document, env_from({
                                                             {"HOOK_URL",
                                                              "http://127.0.0.1:1/hook?token=x"},
                                                             {"HOOK_SECRET", "secret"},
                                                         }));
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    AlertDispatcherOptions options;
    options.site_name = parsed.value().site_name;
    options.site_timezone = parsed.value().site_timezone;
    options.data_dir = data_dir_;
    options.config = std::move(parsed.value());
    options.alert_repo = alert_repo_.get();
    options.event_repo = event_repo_.get();
    options.system_event_repo = system_repo_.get();
    options.metrics = &metrics_;
    options.background = false;
    auto fake = std::make_unique<FakeHttp>();
    http_ = fake.get();
    options.http_client = std::move(fake);
    options.now_utc_ms = [this] { return now_ms_; };
    options.mono_ms = [this] { return mono_ms_; };
    dispatcher_ = std::make_unique<AlertDispatcher>(std::move(options));
    ASSERT_TRUE(dispatcher_->start().ok());
  }

  void add_event(const std::string& id, const std::string& rule_id, const std::string& severity,
                 const std::string& started_utc) {
    EventRecord event;
    event.id = id;
    event.camera_id = "cam_1";
    event.rule_id = rule_id;
    event.rule_name = "Rule " + rule_id;
    event.rule_type = "zone_presence";
    event.severity = severity;
    event.reason = "reason";
    event.started_at_utc = started_utc;
    event.created_at_utc = started_utc;
    event.updated_at_utc = started_utc;
    ASSERT_TRUE(event_repo_->insert(event).ok());
  }

  std::vector<AlertRecord> alerts_for(const std::string& event_id) {
    auto rows = alert_repo_->list_by_event(event_id);
    if (!rows) {
      ADD_FAILURE() << rows.error().describe();
      return {};
    }
    return rows.value();
  }

  const AlertRecord* find_alert(const std::vector<AlertRecord>& rows, const std::string& channel,
                                const std::string& purpose) {
    for (const AlertRecord& row : rows) {
      if (row.channel_id == channel && row.purpose == purpose) {
        return &row;
      }
    }
    return nullptr;
  }

  TempDir dir_;
  std::filesystem::path data_dir_;
  std::filesystem::path db_path_;
  std::unique_ptr<Database> db_;
  std::unique_ptr<EventRepo> event_repo_;
  std::unique_ptr<AlertRepo> alert_repo_;
  std::unique_ptr<SystemEventRepo> system_repo_;
  MetricsRegistry metrics_;
  FakeHttp* http_ = nullptr;
  std::unique_ptr<AlertDispatcher> dispatcher_;
  std::int64_t now_ms_ = kNoonMs;
  std::int64_t mono_ms_ = 0;
};

}  // namespace

TEST_F(AlertDispatcherTest, EnqueuesBySeverityNotifyAndLifecycleWithIdempotency) {
  build_dispatcher();
  http_->response.transport_ok = true;
  http_->response.status = 200;

  add_event("evt_high", "r_all", "high", "2026-01-01T12:00:00.000Z");
  add_event("evt_medium", "r_all", "medium", "2026-01-01T12:00:00.000Z");
  add_event("evt_low", "r_all", "low", "2026-01-01T12:00:00.000Z");
  add_event("evt_none", "r_none", "critical", "2026-01-01T12:00:00.000Z");

  dispatcher_->on_event_confirmed("evt_high");
  auto rows = alerts_for("evt_high");
  ASSERT_EQ(rows.size(), 3U);
  const AlertRecord* tg = find_alert(rows, "tg", "alert");
  ASSERT_NE(tg, nullptr);
  EXPECT_EQ(tg->status, "pending");
  EXPECT_EQ(tg->idempotency_key, "evt_high:tg:alert");
  EXPECT_EQ(tg->destination, "-1001");
  EXPECT_EQ(tg->max_attempts, 8);
  EXPECT_EQ(tg->next_attempt_at_utc, "2026-01-01T12:00:00.000Z");
  EXPECT_NE(tg->payload_summary.value_or("").find("high zone_presence"), std::string::npos);
  const AlertRecord* hook = find_alert(rows, "hook", "alert");
  ASSERT_NE(hook, nullptr);
  EXPECT_EQ(hook->destination, "http://127.0.0.1:1/hook");  // query string stripped
  EXPECT_NE(find_alert(rows, "quiet_tg", "alert"), nullptr);

  // Repeating the confirmation hook is idempotent (key = event:channel:purpose).
  dispatcher_->on_event_confirmed("evt_high");
  EXPECT_EQ(alerts_for("evt_high").size(), 3U);

  // Medium: tg + quiet_tg (hook requires high).
  dispatcher_->on_event_confirmed("evt_medium");
  rows = alerts_for("evt_medium");
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_NE(find_alert(rows, "tg", "alert"), nullptr);
  EXPECT_NE(find_alert(rows, "quiet_tg", "alert"), nullptr);
  EXPECT_EQ(find_alert(rows, "hook", "alert"), nullptr);

  // Low: only quiet_tg (min severity low).
  dispatcher_->on_event_confirmed("evt_low");
  rows = alerts_for("evt_low");
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows[0].channel_id, "quiet_tg");
  EXPECT_EQ(rows[0].status, "pending");

  // Unbound rule: no rows.
  dispatcher_->on_event_confirmed("evt_none");
  EXPECT_TRUE(alerts_for("evt_none").empty());

  // Close follow-up only for notify_on_close channels (tg).
  dispatcher_->on_event_closed("evt_high");
  rows = alerts_for("evt_high");
  const AlertRecord* closed = find_alert(rows, "tg", "event_closed");
  ASSERT_NE(closed, nullptr);
  EXPECT_EQ(closed->idempotency_key, "evt_high:tg:event_closed");
  EXPECT_EQ(rows.size(), 4U);

  // Clip-ready follow-up only for send_clip_followup channels (tg).
  dispatcher_->on_clip_ready("evt_high");
  rows = alerts_for("evt_high");
  const AlertRecord* clip = find_alert(rows, "tg", "clip_ready");
  ASSERT_NE(clip, nullptr);
  EXPECT_EQ(clip->idempotency_key, "evt_high:tg:clip_ready");
  EXPECT_EQ(rows.size(), 5U);
}

TEST_F(AlertDispatcherTest, QuietHoursSuppressNonCriticalOnly) {
  build_dispatcher();
  add_event("evt_night_medium", "r_all", "medium", "2026-01-01T23:00:00.000Z");
  add_event("evt_night_critical", "r_all", "critical", "2026-01-01T23:00:00.000Z");
  add_event("evt_day_low", "r_all", "low", "2026-01-01T12:00:00.000Z");

  dispatcher_->on_event_confirmed("evt_night_medium");
  auto rows = alerts_for("evt_night_medium");
  const AlertRecord* quiet = find_alert(rows, "quiet_tg", "alert");
  ASSERT_NE(quiet, nullptr);
  EXPECT_EQ(quiet->status, "suppressed");
  EXPECT_EQ(quiet->last_error, "quiet_hours");
  EXPECT_FALSE(quiet->next_attempt_at_utc.has_value());
  ASSERT_NE(find_alert(rows, "tg", "alert"), nullptr);
  EXPECT_EQ(find_alert(rows, "tg", "alert")->status, "pending");

  dispatcher_->on_event_confirmed("evt_night_critical");
  rows = alerts_for("evt_night_critical");
  quiet = find_alert(rows, "quiet_tg", "alert");
  ASSERT_NE(quiet, nullptr);
  EXPECT_EQ(quiet->status, "pending");  // critical always delivered

  dispatcher_->on_event_confirmed("evt_day_low");
  rows = alerts_for("evt_day_low");
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows[0].status, "pending");
}

TEST_F(AlertDispatcherTest, DispatchDeliversWebhooksAndTelegramWithRateLimit) {
  build_dispatcher();
  http_->response.transport_ok = true;
  http_->response.status = 200;
  http_->response.body = R"({"ok":true})";
  add_event("evt_1", "r_all", "high", "2026-01-01T12:00:00.000Z");
  dispatcher_->on_event_confirmed("evt_1");

  // First pass: one Telegram (global 1 msg/s) + one webhook.
  EXPECT_EQ(dispatcher_->dispatch_once(), 2);
  auto rows = alerts_for("evt_1");
  const AlertRecord* tg = find_alert(rows, "tg", "alert");
  const AlertRecord* hook = find_alert(rows, "hook", "alert");
  const AlertRecord* quiet = find_alert(rows, "quiet_tg", "alert");
  ASSERT_NE(tg, nullptr);
  ASSERT_NE(hook, nullptr);
  ASSERT_NE(quiet, nullptr);
  EXPECT_EQ(tg->status, "sent");
  EXPECT_EQ(tg->attempts, 1);
  EXPECT_EQ(tg->http_status, 200);
  EXPECT_EQ(tg->sent_at_utc, "2026-01-01T12:00:00.000Z");
  EXPECT_EQ(hook->status, "sent");
  EXPECT_EQ(quiet->status, "pending");  // rate-limited; stays in the outbox
  EXPECT_EQ(metrics_.counter("alerts_sent_total", {{"channel_id", "tg"}}), 1);
  EXPECT_EQ(metrics_.counter("alerts_sent_total", {{"channel_id", "hook"}}), 1);

  auto fetched = event_repo_->get("evt_1");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_TRUE(fetched.value()->notified);

  ASSERT_EQ(http_->requests.size(), 2U);
  EXPECT_EQ(http_->requests[0].url, "https://api.telegram.org/botTOKEN/sendMessage");
  EXPECT_EQ(http_->requests[1].url, "http://127.0.0.1:1/hook?token=x");
  bool saw_signature = false;
  bool saw_timestamp = false;
  for (const auto& [name, value] : http_->requests[1].headers) {
    if (name == "X-SafeSentinel-Signature") {
      saw_signature = !value.empty();
    }
    if (name == "X-SafeSentinel-Timestamp") {
      saw_timestamp = !value.empty();
    }
  }
  EXPECT_TRUE(saw_signature);
  EXPECT_TRUE(saw_timestamp);

  // Within the same second the remaining Telegram row is not sent.
  mono_ms_ += 500;
  EXPECT_EQ(dispatcher_->dispatch_once(), 0);
  EXPECT_EQ(alerts_for("evt_1")[2].status, "pending");

  mono_ms_ = 1000;
  now_ms_ += 1000;
  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  rows = alerts_for("evt_1");
  EXPECT_EQ(find_alert(rows, "quiet_tg", "alert")->status, "sent");
  EXPECT_EQ(metrics_.gauge("alerts_outbox_pending").value_or(-1.0), 0.0);
}

TEST_F(AlertDispatcherTest, RetryBackoffHonorsScheduleAndRetryAfter) {
  build_dispatcher();
  http_->response.transport_ok = false;
  http_->response.error = "connect timeout";
  add_event("evt_r", "r_hook", "high", "2026-01-01T12:00:00.000Z");
  dispatcher_->on_event_confirmed("evt_r");

  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  auto rows = alerts_for("evt_r");
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows[0].status, "failed_retryable");
  EXPECT_EQ(rows[0].attempts, 1);
  EXPECT_EQ(rows[0].last_error, "connect timeout");
  EXPECT_EQ(rows[0].next_attempt_at_utc, "2026-01-01T12:00:01.000Z");  // backoff 1s

  // Not due yet.
  EXPECT_EQ(dispatcher_->dispatch_once(), 0);

  // Attempt 2 fails -> backoff 5s.
  now_ms_ += 1000;
  http_->response.error = "HTTP 503";
  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  rows = alerts_for("evt_r");
  EXPECT_EQ(rows[0].attempts, 2);
  EXPECT_EQ(rows[0].status, "failed_retryable");
  EXPECT_EQ(rows[0].next_attempt_at_utc, "2026-01-01T12:00:06.000Z");

  // Attempt 3 gets 429 with Retry-After: 30 -> next attempt in 30s, not 30s backoff.
  now_ms_ += 5000;
  http_->response.transport_ok = true;
  http_->response.status = 429;
  http_->response.retry_after = "30";
  http_->response.body = "slow down";
  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  rows = alerts_for("evt_r");
  EXPECT_EQ(rows[0].attempts, 3);
  EXPECT_EQ(rows[0].status, "failed_retryable");
  EXPECT_EQ(rows[0].next_attempt_at_utc, "2026-01-01T12:00:36.000Z");
  EXPECT_EQ(rows[0].http_status, 429);

  // Attempt 4 succeeds.
  now_ms_ += 30'000;
  http_->response.status = 200;
  http_->response.retry_after.reset();
  http_->response.body = "ok";
  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  rows = alerts_for("evt_r");
  EXPECT_EQ(rows[0].status, "sent");
  EXPECT_EQ(rows[0].attempts, 4);
  EXPECT_FALSE(rows[0].next_attempt_at_utc.has_value());
  EXPECT_EQ(rows[0].sent_at_utc, "2026-01-01T12:00:36.000Z");
  EXPECT_EQ(rows[0].last_error.has_value(), false);
}

TEST_F(AlertDispatcherTest, ExhaustedRetriesAndPermanentErrorsStopDelivery) {
  build_dispatcher();
  http_->response.transport_ok = true;
  http_->response.status = 500;
  http_->response.body = "boom";
  add_event("evt_short", "r_short", "low", "2026-01-01T12:00:00.000Z");
  dispatcher_->on_event_confirmed("evt_short");

  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  auto rows = alerts_for("evt_short");
  EXPECT_EQ(rows[0].status, "failed_retryable");
  EXPECT_EQ(rows[0].attempts, 1);
  now_ms_ += 1000;
  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  rows = alerts_for("evt_short");
  EXPECT_EQ(rows[0].status, "failed_permanent");  // max_attempts = 2 reached
  EXPECT_EQ(rows[0].attempts, 2);
  EXPECT_FALSE(rows[0].next_attempt_at_utc.has_value());
  EXPECT_EQ(metrics_.counter("alerts_failed_total", {{"channel_id", "hook_short"}}), 2);
  now_ms_ += 3600'000;
  EXPECT_EQ(dispatcher_->dispatch_once(), 0);

  const auto system_events = system_repo_->list_recent(10);
  ASSERT_TRUE(system_events.ok());
  bool saw_permanent = false;
  for (const auto& record : system_events.value()) {
    if (record.code == "alert_failed_permanent") {
      saw_permanent = true;
      EXPECT_EQ(record.component, "alert");
    }
  }
  EXPECT_TRUE(saw_permanent);

  // Permanent Telegram business error (HTTP 200 + ok=false) is not retried.
  http_->response.status = 200;
  http_->response.body =
      R"({"ok":false,"error_code":400,"description":"Bad Request: chat not found"})";
  add_event("evt_tg_perm", "r_tg", "high", "2026-01-01T12:00:00.000Z");
  dispatcher_->on_event_confirmed("evt_tg_perm");
  mono_ms_ += 1000;
  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  rows = alerts_for("evt_tg_perm");
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows[0].status, "failed_permanent");
  EXPECT_EQ(rows[0].attempts, 1);
  EXPECT_EQ(rows[0].http_status, 400);
  EXPECT_NE(rows[0].last_error.value_or("").find("chat not found"), std::string::npos);
  auto event = event_repo_->get("evt_tg_perm");
  ASSERT_TRUE(event.ok() && event.value().has_value());
  EXPECT_FALSE(event.value()->notified);
}

TEST_F(AlertDispatcherTest, FloodControlSuppressesExcessAlerts) {
  build_dispatcher();
  http_->response.transport_ok = true;
  http_->response.status = 200;

  for (int i = 1; i <= 4; ++i) {
    const std::string id = "evt_f" + std::to_string(i);
    add_event(id, "r_flood", "high", "2026-01-01T12:00:00.000Z");
    dispatcher_->on_event_confirmed(id);
    if (i <= 2) {
      EXPECT_EQ(dispatcher_->dispatch_once(), 1);
    }
  }
  const auto first = alerts_for("evt_f1");
  ASSERT_EQ(first.size(), 1U);
  EXPECT_EQ(first[0].status, "sent");
  const auto second = alerts_for("evt_f2");
  EXPECT_EQ(second[0].status, "sent");
  const auto third = alerts_for("evt_f3");
  ASSERT_EQ(third.size(), 1U);
  EXPECT_EQ(third[0].status, "suppressed");
  EXPECT_EQ(third[0].last_error, "flood_control");
  const auto fourth = alerts_for("evt_f4");
  ASSERT_EQ(fourth.size(), 1U);
  EXPECT_EQ(fourth[0].status, "suppressed");
  EXPECT_EQ(metrics_.counter("alerts_suppressed_flood"), 2);
  auto event3 = event_repo_->get("evt_f3");
  ASSERT_TRUE(event3.ok() && event3.value().has_value());
  EXPECT_FALSE(event3.value()->notified);  // event retained, notification suppressed

  // After the one-hour window the next event is delivered again.
  now_ms_ += 3'600'001;
  add_event("evt_f5", "r_flood", "high", "2026-01-01T13:00:01.000Z");
  dispatcher_->on_event_confirmed("evt_f5");
  const auto fifth = alerts_for("evt_f5");
  ASSERT_EQ(fifth.size(), 1U);
  EXPECT_EQ(fifth[0].status, "pending");
  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  EXPECT_EQ(alerts_for("evt_f5")[0].status, "sent");
}

TEST_F(AlertDispatcherTest, PurgesOldOutboxRows) {
  build_dispatcher();
  http_->response.transport_ok = true;
  http_->response.status = 200;
  add_event("evt_old", "r_tg", "high", "2026-01-01T12:00:00.000Z");
  dispatcher_->on_event_confirmed("evt_old");
  EXPECT_EQ(dispatcher_->dispatch_once(), 1);
  EXPECT_EQ(alerts_for("evt_old").size(), 1U);

  now_ms_ += 91LL * 86'400'000LL;
  dispatcher_->purge_old_rows();
  EXPECT_TRUE(alerts_for("evt_old").empty());
}

TEST_F(AlertDispatcherTest, ClipReadyAndClosedHooksRequireFlags) {
  build_dispatcher();
  add_event("evt_flags", "r_all", "high", "2026-01-01T12:00:00.000Z");
  dispatcher_->on_clip_ready("evt_flags");
  auto rows = alerts_for("evt_flags");
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows[0].channel_id, "tg");
  EXPECT_EQ(rows[0].purpose, "clip_ready");

  add_event("evt_flags2", "r_hook", "high", "2026-01-01T12:00:00.000Z");
  dispatcher_->on_event_closed("evt_flags2");  // hook has notify_on_close=false (default)
  EXPECT_TRUE(alerts_for("evt_flags2").empty());
  dispatcher_->on_clip_ready("evt_flags2");  // hook has send_clip_followup=false
  EXPECT_TRUE(alerts_for("evt_flags2").empty());
}
