#include "api/guard_presenter.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>
#include <system_error>

#include "core/time.hpp"
#include "store/event_repo.hpp"
#include "store/health_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"

namespace {

using nlohmann::json;
using sentinel::api::build_guard_overview;
using sentinel::api::build_guard_shift_summary;
using sentinel::api::current_shift_json;
using sentinel::api::format_plain_time;
using sentinel::core::format_utc_ms;
using sentinel::core::parse_utc_ms;
using sentinel::store::CameraHealthRow;
using sentinel::store::Database;
using sentinel::store::EventRepo;
using sentinel::store::HealthRepo;
using sentinel::store::migrate;

constexpr std::int64_t kNowMs = 1'767'268'800'000;  // 2026-01-01T12:00:00Z

class TempDbPath {
 public:
  explicit TempDbPath(const std::string& tag) {
    std::random_device device;
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() / ("sentinel_" + tag + "_" +
                                                      std::to_string(stamp) + "_" +
                                                      std::to_string(device()) + ".db");
  }
  ~TempDbPath() {
    std::error_code ec;
    for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
      std::filesystem::remove(path_.string() + suffix, ec);
    }
  }
  TempDbPath(const TempDbPath&) = delete;
  TempDbPath& operator=(const TempDbPath&) = delete;
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

json make_rule(const std::string& id, const std::string& type, const std::string& name,
               json target_classes = json::array(), json params = json::object(),
               const std::string& schedule = "always") {
  return json{{"id", id},
              {"name", name},
              {"type", type},
              {"target_classes", std::move(target_classes)},
              {"params", std::move(params)},
              {"schedule", schedule}};
}

json make_document() {
  json document;
  document["site"] = json{{"name", "Yard Site"}, {"timezone", "UTC"}};
  document["runtime"] = json{{"evidence", json{{"disk_warn_ratio", 0.80}}},
                             {"guard_ui", json{{"show_offline_notices", true},
                                               {"chime_volume", 0.4},
                                               {"autoplay_clip", false},
                                               {"clip_preview_seconds", 8}}},
                             {"baseline", json{{"enabled", true}}}};
  document["cameras"] = json::array({json{
      {"id", "cam_1"},
      {"name", "Gate Camera"},
      {"enabled", true},
      {"zones", json::array({json{{"id", "bay"}, {"name", "Loading Bay 2"}},
                             json{{"id", "lane"}, {"name", "Gate Lane"}}})},
      {"rules", json::array({
                    make_rule("r_presence", "zone_presence",
                              "After-hours intrusion in Loading Bay 2", json::array({"person"}),
                              json{{"min_dwell_seconds", 3}}, "night_22_0530"),
                    make_rule("r_idle", "stationary", "Unscheduled truck idling",
                              json::array({"truck"}), json{{"min_dwell_seconds", 600}}),
                    make_rule("r_wrong", "wrong_direction", "Wrong-way vehicle",
                              json::array({"car"})),
                    make_rule("r_prox", "proximity", "People too close"), 
                    make_rule("r_crowd", "crowding", "Crowd gathered"),
                    make_rule("r_line", "line_crossing", "Line crossing",
                              json::array({"person"})),
                    make_rule("r_base", "baseline_anomaly", "Unusual activity"),
                })}}});
  return document;
}

class GuardPresenterTest : public ::testing::Test {
 protected:
  GuardPresenterTest() : db_path_("guard_presenter") {}

  void SetUp() override {
    auto opened = Database::open(db_path_.path());
    ASSERT_TRUE(opened.ok()) << opened.error().describe();
    db_ = std::make_unique<Database>(std::move(opened.value()));
    ASSERT_TRUE(migrate(*db_).ok());
    events_ = std::make_unique<EventRepo>(*db_);
    health_ = std::make_unique<HealthRepo>(*db_);
  }

  void TearDown() override {
    events_.reset();
    health_.reset();
    if (db_) {
      (void)db_->close();
      db_.reset();
    }
  }

  void add_event(const std::string& id, const std::string& rule_id, const std::string& rule_type,
                 const std::string& rule_name, const std::string& zone_id,
                 std::int64_t started_ms, const std::string& operator_status = "unreviewed") {
    sentinel::store::EventRecord event;
    event.id = id;
    event.camera_id = "cam_1";
    event.zone_id = zone_id;
    event.rule_id = rule_id;
    event.rule_name = rule_name;
    event.rule_type = rule_type;
    event.severity = "high";
    event.event_state = "closed";
    event.started_at_utc = format_utc_ms(started_ms);
    event.closed_at_utc = format_utc_ms(started_ms + 1000);
    event.created_at_utc = event.started_at_utc;
    event.updated_at_utc = event.started_at_utc;
    ASSERT_TRUE(events_->insert(event).ok());
    if (operator_status != "unreviewed") {
      ASSERT_TRUE(events_
                      ->set_operator_status(id, operator_status, event.started_at_utc, "guard",
                                            event.started_at_utc)
                      .ok());
    }
  }

  TempDbPath db_path_;
  std::unique_ptr<Database> db_;
  std::unique_ptr<EventRepo> events_;
  std::unique_ptr<HealthRepo> health_;
};

}  // namespace

TEST(GuardPlainTimeTest, FormatsLocalTwelveHourClock) {
  EXPECT_EQ(format_plain_time("2026-12-21T02:44:03.212Z", "Asia/Kolkata"), "8:14 AM");
  EXPECT_EQ(format_plain_time("2026-01-01T12:00:00.000Z", "UTC"), "12:00 PM");
  EXPECT_EQ(format_plain_time("2026-01-01T00:05:00.000Z", "UTC"), "12:05 AM");
  EXPECT_EQ(format_plain_time("2026-01-01T23:59:00.000Z", "UTC"), "11:59 PM");
  EXPECT_EQ(format_plain_time("not-a-time", "UTC"), "not-a-time");
}

TEST_F(GuardPresenterTest, BuildsPlainLanguageCardsForEveryRuleType) {
  const json document = make_document();
  const std::int64_t started = kNowMs - 90 * 60'000LL;  // 10:30 AM UTC
  add_event("e_presence", "r_presence", "zone_presence",
            "After-hours intrusion in Loading Bay 2", "bay", started);
  add_event("e_idle", "r_idle", "stationary", "Unscheduled truck idling", "bay", started);
  add_event("e_wrong", "r_wrong", "wrong_direction", "Wrong-way vehicle", "lane", started);
  add_event("e_prox", "r_prox", "proximity", "People too close", "bay", started);
  add_event("e_crowd", "r_crowd", "crowding", "Crowd gathered", "lane", started);
  add_event("e_line", "r_line", "line_crossing", "Line crossing", "lane", started);
  add_event("e_base", "r_base", "baseline_anomaly", "Unusual activity", "bay", started);

  const json overview =
      build_guard_overview(document, *events_, *health_, kNowMs, std::nullopt);
  EXPECT_EQ(overview.at("site_name"), "Yard Site");
  EXPECT_FALSE(overview.at("all_clear").get<bool>());
  EXPECT_EQ(overview.at("unresolved_count"), 7);
  const json& guard_ui = overview.at("guard_ui");
  EXPECT_DOUBLE_EQ(guard_ui.at("chime_volume").get<double>(), 0.4);
  EXPECT_FALSE(guard_ui.at("autoplay_clip").get<bool>());
  EXPECT_EQ(guard_ui.at("clip_preview_seconds"), 8);
  EXPECT_TRUE(guard_ui.at("sound_enabled_default").get<bool>());

  auto find_card = [&overview](const std::string& event_id) -> json {
    for (const auto& card : overview.at("alerts")) {
      if (card.at("event_id") == event_id) {
        return card;
      }
    }
    return json::object();
  };
  {
    const json card = find_card("e_presence");
    EXPECT_EQ(card.at("title"), "Person near Loading Bay 2 (10:30 AM)");
    EXPECT_EQ(card.at("why"),
              "Person stayed in Loading Bay 2 for more than 3 seconds during its scheduled "
              "hours.");
    EXPECT_EQ(card.at("detected"), "Person");
    EXPECT_EQ(card.at("subtitle"), "Gate Camera");
  }
  {
    const json card = find_card("e_idle");
    EXPECT_EQ(card.at("title"), "Truck parked in Loading Bay 2 (10:30 AM)");
    EXPECT_EQ(card.at("why"),
              "Truck stayed in Loading Bay 2 for more than 10 minutes without moving.");
  }
  {
    const json card = find_card("e_wrong");
    EXPECT_EQ(card.at("title"), "Car going the wrong way near Gate Lane (10:30 AM)");
    EXPECT_EQ(card.at("why"),
              "Car moved against the allowed direction in Gate Lane.");
  }
  EXPECT_EQ(find_card("e_prox").at("title"), "People close together near Loading Bay 2 (10:30 AM)");
  EXPECT_EQ(find_card("e_crowd").at("title"), "Group gathered near Gate Lane (10:30 AM)");
  EXPECT_EQ(find_card("e_line").at("title"), "Person crossed Gate Lane (10:30 AM)");
  EXPECT_EQ(find_card("e_base").at("title"), "Unusual activity near Loading Bay 2 (10:30 AM)");

  // Cards never leak technical identifiers or model jargon.
  for (const auto& card : overview.at("alerts")) {
    const std::string text =
        card.at("title").get<std::string>() + " " + card.at("why").get<std::string>();
    for (const std::string& forbidden :
         {std::string("#"), std::string("track_id"), std::string("z_score"), std::string("dfine"),
          std::string("score")}) {
      EXPECT_EQ(text.find(forbidden), std::string::npos) << text;
    }
  }
}

TEST_F(GuardPresenterTest, BuildsPlainNoticesForOfflineCamerasAndStorage) {
  json document = make_document();
  CameraHealthRow row;
  row.camera_id = "cam_1";
  row.state = "failed";
  row.last_error = "rtsp://admin:secret@10.0.0.9/live unreachable";
  row.updated_at_utc = format_utc_ms(kNowMs);
  ASSERT_TRUE(health_->upsert(row).ok());

  json overview = build_guard_overview(document, *events_, *health_, kNowMs, 0.85);
  EXPECT_EQ(overview.at("cameras").at("total"), 1);
  EXPECT_EQ(overview.at("cameras").at("online"), 0);
  EXPECT_EQ(overview.at("cameras").at("offline"), 1);
  ASSERT_EQ(overview.at("notices").size(), 2U);
  bool saw_camera_notice = false;
  bool saw_storage_notice = false;
  for (const auto& notice : overview.at("notices")) {
    const std::string message = notice.at("message").get<std::string>();
    if (message == "Camera Gate Camera is offline — check with IT") {
      saw_camera_notice = true;
    }
    if (message == "Storage is getting full — notify admin") {
      saw_storage_notice = true;
    }
  }
  EXPECT_TRUE(saw_camera_notice);
  EXPECT_TRUE(saw_storage_notice);

  // Storage below the warning threshold produces no storage notice.
  overview = build_guard_overview(document, *events_, *health_, kNowMs, 0.50);
  EXPECT_EQ(overview.at("notices").size(), 1U);

  // Offline camera notices can be disabled via runtime.guard_ui.
  document["runtime"]["guard_ui"]["show_offline_notices"] = false;
  overview = build_guard_overview(document, *events_, *health_, kNowMs, std::nullopt);
  EXPECT_TRUE(overview.at("notices").empty());

  // Streaming cameras count as online and are quiet.
  row.state = "streaming";
  ASSERT_TRUE(health_->upsert(row).ok());
  overview = build_guard_overview(document, *events_, *health_, kNowMs, std::nullopt);
  EXPECT_EQ(overview.at("cameras").at("online"), 1);
  EXPECT_TRUE(overview.at("notices").empty());
  EXPECT_TRUE(overview.at("all_clear").get<bool>());
}

TEST_F(GuardPresenterTest, ShiftWindowsAndSummaryHandleOvernightShifts) {
  json document = make_document();
  document["site"]["shifts"] = json::array({
      json{{"id", "day"}, {"name", "Day Shift"}, {"start", "06:00"}, {"end", "18:00"}},
      json{{"id", "night"}, {"name", "Night Shift"}, {"start", "18:00"}, {"end", "06:00"}},
  });

  // Day shift at 12:00 UTC.
  const json day = current_shift_json(document, kNowMs).value();
  EXPECT_EQ(day.at("id"), "day");
  EXPECT_EQ(day.at("start_utc"), "2026-01-01T06:00:00.000Z");
  EXPECT_EQ(day.at("end_utc"), "2026-01-01T18:00:00.000Z");

  // Night shift at 02:30 UTC on 2026-01-02: started previous day 18:00.
  const std::int64_t night_now = parse_utc_ms("2026-01-02T02:30:00.000Z").value();
  const json night = current_shift_json(document, night_now).value();
  EXPECT_EQ(night.at("id"), "night");
  EXPECT_EQ(night.at("start_utc"), "2026-01-01T18:00:00.000Z");
  EXPECT_EQ(night.at("end_utc"), "2026-01-02T06:00:00.000Z");

  // Summary counts only events inside the current shift window.
  const std::int64_t day_start = parse_utc_ms("2026-01-01T06:00:00.000Z").value();
  add_event("in_checked", "r_presence", "zone_presence", "Rule", "bay", day_start + 3600'000LL,
            "confirmed");
  add_event("in_authorized", "r_presence", "zone_presence", "Rule", "bay",
            day_start + 7200'000LL, "authorized");
  add_event("in_ignored", "r_idle", "stationary", "Idle", "bay", day_start + 8000'000LL,
            "false_positive");
  add_event("in_unreviewed", "r_line", "line_crossing", "Line", "lane", day_start + 9000'000LL);
  add_event("before_shift", "r_presence", "zone_presence", "Rule", "bay", day_start - 3600'000LL);

  const json summary = build_guard_shift_summary(document, *events_, kNowMs);
  EXPECT_EQ(summary.at("shift").at("id"), "day");
  EXPECT_EQ(summary.at("counts").at("total"), 4);
  EXPECT_EQ(summary.at("counts").at("checked"), 1);
  EXPECT_EQ(summary.at("counts").at("authorized"), 1);
  EXPECT_EQ(summary.at("counts").at("ignored"), 1);
  EXPECT_EQ(summary.at("counts").at("unreviewed"), 1);
  EXPECT_EQ(summary.at("unresolved_items").size(), 1U);
  EXPECT_EQ(summary.at("unresolved_items")[0].at("event_id"), "in_unreviewed");
  bool saw_presence = false;
  for (const auto& entry : summary.at("by_rule")) {
    if (entry.at("rule_id") == "r_presence") {
      saw_presence = true;
      EXPECT_EQ(entry.at("count"), 2);
    }
  }
  EXPECT_TRUE(saw_presence);

  // Without configured shifts, the fallback window is the last 12 hours.
  document["site"].erase("shifts");
  EXPECT_FALSE(current_shift_json(document, kNowMs).has_value());
  const json fallback = build_guard_shift_summary(document, *events_, kNowMs);
  EXPECT_TRUE(fallback.at("shift").is_null());
  // All five events are within the fallback 12-hour window ending at 12:00 UTC.
  EXPECT_EQ(fallback.at("counts").at("total"), 5);
}

TEST_F(GuardPresenterTest, WildcardRulesUseDetectedClassAndNotificationsList) {
  json document = make_document();
  document["cameras"][0]["rules"].push_back(
      make_rule("r_any", "zone_presence", "Watch area", json::array({"*"}),
                json{{"min_dwell_seconds", 0}}));
  const std::int64_t started = kNowMs - 90 * 60'000LL;  // 10:30 AM UTC
  sentinel::store::EventRecord event;
  event.id = "e_any";
  event.camera_id = "cam_1";
  event.zone_id = "bay";
  event.rule_id = "r_any";
  event.rule_name = "Watch area";
  event.rule_type = "zone_presence";
  event.severity = "high";
  event.event_state = "closed";
  event.started_at_utc = format_utc_ms(started);
  event.closed_at_utc = format_utc_ms(started + 10'000);
  event.created_at_utc = event.started_at_utc;
  event.updated_at_utc = event.started_at_utc;
  event.subjects_json = R"json([{"track_id":4,"class_name":"car","confidence":0.9}])json";
  ASSERT_TRUE(events_->insert(event).ok());

  const json overview = build_guard_overview(document, *events_, *health_, kNowMs, std::nullopt);
  ASSERT_EQ(overview.at("alerts").size(), 1U);
  const json& card = overview.at("alerts").at(0);
  EXPECT_EQ(card.at("title"), "Car near Loading Bay 2 (10:30 AM)");
  EXPECT_EQ(card.at("detected"), "Car");
  EXPECT_NE(card.at("why").get<std::string>().find("Car was seen in Loading Bay 2"),
            std::string::npos);
  ASSERT_FALSE(overview.at("camera_list").empty());
  EXPECT_EQ(overview.at("camera_list").at(0).at("id"), "cam_1");

  const json notifications = sentinel::api::build_notifications(document, *events_, kNowMs);
  EXPECT_EQ(notifications.at("count"), 1);
  ASSERT_EQ(notifications.at("alerts").size(), 1U);
  EXPECT_EQ(notifications.at("alerts").at(0).at("event_id"), "e_any");
  EXPECT_EQ(notifications.at("alerts").at(0).at("detected"), "Car");
}
