#include "verify/verification_service.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "store/event_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"
#include "verify/http_verifier.hpp"

namespace {

using nlohmann::json;
using sentinel::store::Database;
using sentinel::store::EventRecord;
using sentinel::store::EventRepo;
using sentinel::store::migrate;
using sentinel::verify::OpenAiCompatibleVerifier;
using sentinel::verify::OpenAiVerifierOptions;
using sentinel::verify::Verdict;
using sentinel::verify::VerificationConfig;
using sentinel::verify::VerificationMode;
using sentinel::verify::VerificationRequest;
using sentinel::verify::VerificationResult;
using sentinel::verify::VerificationService;
using sentinel::verify::VerificationServiceOptions;
using sentinel::verify::IVerifier;

class TempDb {
 public:
  explicit TempDb(const std::string& tag) {
    std::random_device device;
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("sentinel_verify_" + tag + "_" + std::to_string(stamp) + "_" +
             std::to_string(device()) + ".db");
    auto opened = Database::open(path_);
    if (!opened) {
      throw std::runtime_error(opened.error().describe());
    }
    db_ = std::make_unique<Database>(std::move(opened.value()));
    if (!migrate(*db_)) {
      throw std::runtime_error("cannot migrate test database");
    }
  }
  ~TempDb() {
    if (db_) {
      (void)db_->close();
    }
    std::error_code ec;
    for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
      std::filesystem::remove(path_.string() + suffix, ec);
    }
  }
  TempDb(const TempDb&) = delete;
  TempDb& operator=(const TempDb&) = delete;
  Database& db() { return *db_; }
  const std::filesystem::path& db_path() const { return path_; }

 private:
  std::filesystem::path path_;
  std::unique_ptr<Database> db_;
};

class FakeVerifier final : public IVerifier {
 public:
  VerificationResult next;
  bool blocking = false;
  std::atomic<int> calls{0};
  std::mutex mutex;
  std::condition_variable cv;
  bool released = false;

  VerificationResult verify(const VerificationRequest&) override {
    ++calls;
    if (blocking) {
      std::unique_lock<std::mutex> lock(mutex);
      cv.wait(lock, [this] { return released; });
    }
    return next;
  }
  void release() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      released = true;
    }
    cv.notify_all();
  }
};

class FakeHttpClient final : public sentinel::alert::IHttpClient {
 public:
  sentinel::alert::HttpResponse response;
  int last_timeout_ms = 0;
  sentinel::alert::HttpResponse send(const sentinel::alert::HttpRequest& request) override {
    last_timeout_ms = request.timeout_ms;
    return response;
  }
};

void insert_event(EventRepo& repo, const std::string& id, const std::string& camera_id,
                  const std::string& severity) {
  EventRecord record;
  record.id = id;
  record.camera_id = camera_id;
  record.zone_id = "bay";
  record.rule_id = "r_rule";
  record.rule_name = "Test rule";
  record.rule_type = "zone_presence";
  record.severity = severity;
  record.reason = "test";
  record.started_at_utc = "2026-12-21T10:00:00.000Z";
  record.created_at_utc = "2026-12-21T10:00:00.000Z";
  record.updated_at_utc = "2026-12-21T10:00:00.000Z";
  const auto inserted = repo.insert(record);
  ASSERT_TRUE(inserted.ok()) << inserted.error().describe();
}

std::optional<EventRecord> wait_for_verification(EventRepo& repo, const std::string& id) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto fetched = repo.get(id);
    if (fetched.ok() && fetched.value().has_value() &&
        fetched.value()->verification_json.has_value()) {
      return fetched.value();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return std::nullopt;
}

json verification_json(const EventRecord& record) {
  if (!record.verification_json.has_value()) {
    return json::object();
  }
  return json::parse(*record.verification_json);
}

VerificationServiceOptions base_options(EventRepo& repo, std::unique_ptr<IVerifier> verifier) {
  VerificationServiceOptions options;
  options.event_repo = &repo;
  options.verifier = std::move(verifier);
  options.site_timezone = "UTC";
  return options;
}

TEST(VerificationServiceTest, ModeOffAndBelowSeverityNeverVerify) {
  TempDb temp("off");
  EventRepo repo(temp.db());
  insert_event(repo, "evt_low", "cam_1", "low");
  insert_event(repo, "evt_high", "cam_1", "high");

  auto fake = std::make_unique<FakeVerifier>();
  FakeVerifier* raw = fake.get();
  raw->next = {Verdict::confirm, "ok", 0.9};
  VerificationServiceOptions options = base_options(repo, std::move(fake));
  options.config.mode = VerificationMode::off;
  VerificationService service(std::move(options));
  ASSERT_TRUE(service.start().ok());
  EXPECT_FALSE(service.enabled_for("critical"));
  EXPECT_FALSE(service.submit("evt_high", "cam_1", "Rule", "high", ""));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(raw->calls.load(), 0);
  EXPECT_FALSE(repo.get("evt_high").value()->verification_json.has_value());

  VerificationConfig async_config;
  async_config.mode = VerificationMode::async;
  async_config.min_severity = "high";
  service.reconfigure(async_config, "UTC");
  EXPECT_TRUE(service.enabled_for("high"));
  EXPECT_FALSE(service.enabled_for("low"));
  EXPECT_FALSE(service.submit("evt_low", "cam_1", "Rule", "low", ""));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_FALSE(repo.get("evt_low").value()->verification_json.has_value());

  EXPECT_FALSE(service.submit("evt_high", "cam_1", "Rule", "high", ""));
  const auto verified = wait_for_verification(repo, "evt_high");
  ASSERT_TRUE(verified.has_value());
  const json stored = verification_json(*verified);
  EXPECT_EQ(stored.at("state"), "verified");
  EXPECT_EQ(stored.at("verdict"), "confirm");
  EXPECT_EQ(stored.at("reason"), "ok");
  EXPECT_DOUBLE_EQ(stored.at("confidence").get<double>(), 0.9);
  EXPECT_EQ(stored.at("mode"), "async");
  EXPECT_EQ(raw->calls.load(), 1);
  service.stop();
}

TEST(VerificationServiceTest, AsyncWithoutEndpointFailsOpenAndStoresUnverified) {
  TempDb temp("noendpoint");
  EventRepo repo(temp.db());
  insert_event(repo, "evt_1", "cam_1", "high");

  VerificationServiceOptions options;
  options.event_repo = &repo;
  options.config.mode = VerificationMode::async;
  options.config.endpoint_url.clear();
  VerificationService service(std::move(options));
  ASSERT_TRUE(service.start().ok());
  EXPECT_FALSE(service.available());
  EXPECT_FALSE(service.enabled_for("high"));
  EXPECT_FALSE(service.submit("evt_1", "cam_1", "Rule", "high", ""));
  const auto fetched = repo.get("evt_1");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  ASSERT_TRUE(fetched.value()->verification_json.has_value());
  const json stored = verification_json(*fetched.value());
  EXPECT_EQ(stored.at("state"), "unverified");
  EXPECT_EQ(stored.at("verdict"), "unsure");
  EXPECT_NE(stored.at("reason").get<std::string>().find("not configured"), std::string::npos);
  service.stop();
}

TEST(VerificationServiceTest, GatedHoldsAlertCallbackUntilVerificationCompletes) {
  TempDb temp("gated");
  EventRepo repo(temp.db());
  insert_event(repo, "evt_gated", "cam_1", "critical");

  auto fake = std::make_unique<FakeVerifier>();
  FakeVerifier* raw = fake.get();
  raw->blocking = true;
  raw->next = {Verdict::reject, "looks harmless", 0.8};
  VerificationServiceOptions options = base_options(repo, std::move(fake));
  options.config.mode = VerificationMode::gated;
  options.config.endpoint_url = "http://127.0.0.1:9/v1/chat/completions";
  std::mutex callback_mutex;
  std::condition_variable callback_cv;
  std::vector<std::string> callbacks;
  options.on_gated_ready = [&](const std::string& event_id) {
    {
      std::lock_guard<std::mutex> lock(callback_mutex);
      callbacks.push_back(event_id);
    }
    callback_cv.notify_all();
  };
  VerificationService service(std::move(options));
  ASSERT_TRUE(service.start().ok());

  // submit returns true: the caller must not notify immediately.
  EXPECT_TRUE(service.submit("evt_gated", "cam_1", "Rule", "critical", ""));
  // Wait until the worker is inside verify().
  const auto call_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (raw->calls.load() == 0 && std::chrono::steady_clock::now() < call_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_EQ(raw->calls.load(), 1);
  {
    std::unique_lock<std::mutex> lock(callback_mutex);
    EXPECT_TRUE(callbacks.empty());
  }
  raw->release();
  {
    std::unique_lock<std::mutex> lock(callback_mutex);
    ASSERT_TRUE(callback_cv.wait_for(lock, std::chrono::seconds(2),
                                     [&] { return !callbacks.empty(); }));
    EXPECT_EQ(callbacks.front(), "evt_gated");
  }
  const auto fetched = repo.get("evt_gated");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  ASSERT_TRUE(fetched.value()->verification_json.has_value());
  const json stored = verification_json(*fetched.value());
  EXPECT_EQ(stored.at("state"), "rejected");
  EXPECT_EQ(stored.at("verdict"), "reject");
  EXPECT_EQ(stored.at("reason"), "looks harmless");
  EXPECT_EQ(stored.at("mode"), "gated");
  service.stop();
}

TEST(VerificationServiceTest, GatedTimeoutIsBoundedByMaxWaitAndFailsOpen) {
  TempDb temp("timeout");
  EventRepo repo(temp.db());
  insert_event(repo, "evt_timeout", "cam_1", "high");

  const std::filesystem::path data_dir =
      temp.db_path().parent_path() / (temp.db_path().stem().string() + "_data");
  std::filesystem::create_directories(data_dir / "snapshots");
  {
    std::ofstream snapshot(data_dir / "snapshots" / "evt_timeout.jpg", std::ios::binary);
    snapshot << "abc";
  }

  auto http = std::make_unique<FakeHttpClient>();
  FakeHttpClient* raw_http = http.get();
  raw_http->response.transport_ok = false;
  raw_http->response.error = "operation timed out";
  OpenAiVerifierOptions verifier_options;
  verifier_options.endpoint_url = "http://127.0.0.1:9/v1/chat/completions";
  verifier_options.prompt_template = "Check {rule_name}";
  verifier_options.http_client = std::move(http);
  auto verifier = std::make_unique<OpenAiCompatibleVerifier>(std::move(verifier_options));
  VerificationServiceOptions options = base_options(repo, std::move(verifier));
  options.data_dir = data_dir;
  options.config.mode = VerificationMode::gated;
  options.config.timeout_seconds = 8.0;
  options.config.max_wait_ms = 400;
  options.config.endpoint_url = "http://127.0.0.1:9/v1/chat/completions";
  std::atomic<int> callbacks{0};
  options.on_gated_ready = [&](const std::string&) { ++callbacks; };
  VerificationService service(std::move(options));
  ASSERT_TRUE(service.start().ok());

  EXPECT_TRUE(service.submit("evt_timeout", "cam_1", "Rule", "high",
                             "snapshots/evt_timeout.jpg"));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (callbacks.load() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(callbacks.load(), 1);
  EXPECT_EQ(raw_http->last_timeout_ms, 400);
  const auto fetched = repo.get("evt_timeout");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  ASSERT_TRUE(fetched.value()->verification_json.has_value());
  const json stored = verification_json(*fetched.value());
  EXPECT_EQ(stored.at("state"), "unverified");
  EXPECT_NE(stored.at("reason").get<std::string>().find("timed out"), std::string::npos);
  service.stop();
}

TEST(VerificationServiceTest, EnforcesPerCameraMinuteAndGlobalDailyRateLimits) {
  TempDb temp("ratelimit");
  EventRepo repo(temp.db());
  insert_event(repo, "evt_1", "cam_1", "high");
  insert_event(repo, "evt_2", "cam_1", "high");
  insert_event(repo, "evt_3", "cam_1", "high");
  insert_event(repo, "evt_4", "cam_2", "high");

  auto fake = std::make_unique<FakeVerifier>();
  FakeVerifier* raw = fake.get();
  raw->next = {Verdict::confirm, "verified", 0.7};
  VerificationServiceOptions options = base_options(repo, std::move(fake));
  options.config.mode = VerificationMode::async;
  options.config.endpoint_url = "http://127.0.0.1:9/v1/chat/completions";
  options.config.max_per_camera_per_minute = 1;
  options.config.max_per_day = 10;
  VerificationService service(std::move(options));
  ASSERT_TRUE(service.start().ok());

  EXPECT_FALSE(service.submit("evt_1", "cam_1", "Rule", "high", ""));
  ASSERT_TRUE(wait_for_verification(repo, "evt_1").has_value());
  EXPECT_FALSE(service.submit("evt_2", "cam_1", "Rule", "high", ""));
  const auto limited = repo.get("evt_2");
  ASSERT_TRUE(limited.ok() && limited.value().has_value());
  ASSERT_TRUE(limited.value()->verification_json.has_value());
  const json limited_json = verification_json(*limited.value());
  EXPECT_EQ(limited_json.at("state"), "unverified");
  EXPECT_EQ(limited_json.at("reason"), "rate_limited_camera");
  EXPECT_EQ(raw->calls.load(), 1);

  // Reset counters via reconfigure; only the global daily cap remains.
  VerificationConfig config = service.config();
  config.max_per_camera_per_minute = 0;
  config.max_per_day = 1;
  service.reconfigure(config, "UTC");
  EXPECT_FALSE(service.submit("evt_3", "cam_1", "Rule", "high", ""));
  ASSERT_TRUE(wait_for_verification(repo, "evt_3").has_value());
  EXPECT_FALSE(service.submit("evt_4", "cam_2", "Rule", "high", ""));
  const auto day_limited = repo.get("evt_4");
  ASSERT_TRUE(day_limited.ok() && day_limited.value().has_value());
  ASSERT_TRUE(day_limited.value()->verification_json.has_value());
  EXPECT_EQ(verification_json(*day_limited.value()).at("reason"), "rate_limited_day");
  EXPECT_EQ(raw->calls.load(), 2);
  service.stop();
}

}  // namespace
